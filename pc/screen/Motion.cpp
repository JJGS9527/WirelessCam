#include "screen/Motion.h"
#include "app/Json.h"
#include "ui/Base.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>

namespace screen {
namespace {
double cubic(double a, double b, double c, double d, double m) {
  double n = 1-m;
  return a*n*n*n + 3*b*m*n*n + 3*c*m*m*n + d*m*m*m;
}

double normalized(double x) { return std::clamp(x, 0., 1.); }
double parameter(const Key& a,const Key& b,double f) {
  if (f<=0 || f>=1 || a.ease!=Ease::Bezier ||
      (a.outX==1./3 && b.inX==1./3)) return normalized(f);
  double lo=0,hi=1;
  for (int j=0;j<32;++j) {
    double m=(lo+hi)*.5;
    if (cubic(0,a.outX,1-b.inX,1,m)<f) lo=m; else hi=m;
  }
  return (lo+hi)*.5;
}
auto after(const Events& events, double t) {
  return std::upper_bound(events.begin(), events.end(), t,
                          [](double t0, const Sample& p) { return t0 < p.t; });
}

Sample position(const Events& events, double t) {
  auto next = after(events, t);
  if (next == events.begin()) return {t,.5f,.5f,Action::Leave};
  Sample p = *std::prev(next);
  if (p.action == Action::Leave || next == events.end() ||
      next->action == Action::Leave || next->t - p.t > .15) return p;
  float f = static_cast<float>((t-p.t) / std::max(.000001, next->t-p.t));
  p.x = std::lerp(p.x, next->x, f);
  p.y = std::lerp(p.y, next->y, f);
  return p;
}

bool activates(const Sample& p,const Settings& s,Sample& origin,bool& dragging) {
  if (p.action==Action::Leave) {origin=p;dragging=false;return false;}
  if (click(p.action)) dragging=true;
  if (p.action==Action::Up) dragging=false;
  if (origin.action==Action::Leave) origin=p;
  bool moved=std::hypot(p.x-origin.x,p.y-origin.y)>=.035;
  if (!click(p.action) && !(s.onMove && moved) && p.action!=Action::Drag) return false;
  origin=p;
  return true;
}

struct Focus {
  double start, end;
  Sample target;
};

// Build a single plateau for a burst of clicks or a drag. Ignore tiny jitter
// and scroll ticks. Movement alone can start a shot after a deliberate pan.
std::vector<Focus> focusSpans(const Events& e, const Settings& s) {
  std::vector<Focus> result;
  Sample anchor{0,.5f,.5f,Action::Leave};
  bool dragging = false;
  for (auto p : e) {
    if (activates(p,s,anchor,dragging)) {
      double start = std::max(0.,p.t-(click(p.action) ? s.advance : 0));
      double end = p.t + (click(p.action) ? s.hold : s.idle);
      if (result.empty() || start > result.back().end + s.rampOut) {
        result.push_back({start,std::max(start+s.rampIn,end),p});
      } else {
        auto& current = result.back();
        current.end = std::max(current.end,end);
        if (click(p.action) && !click(current.target.action) && p.t-current.start < .4) current.target = p;
      }
    } else if (!result.empty() && p.t <= result.back().end + .12 &&
               (dragging || p.action == Action::Up || p.action == Action::Wheel)) {
      result.back().end = std::max(result.back().end,p.t+s.hold);
    }
  }
  return result;
}

// Express a crop as a fraction of the available travel, from the left/top
// edge (0) to the opposite edge (1). Zooming with a fixed anchor keeps the
// subject still, including when the crop touches a screen edge.
double anchorFor(double center,double zoom) {
  return zoom<=1 ? .5 : normalized((center*zoom-.5)/(zoom-1));
}
double centerFor(double anchor,double zoom) {
  return .5+(anchor-.5)*(1-1/zoom);
}
double followTarget(double previous,double p,double z,double safe) {
  double radius=safe*.5/z;
  return anchorFor(std::clamp(centerFor(previous,z),p-radius,p+radius),z);
}

// Four centred moving averages approximate a Gaussian with zero phase lag.
// The replicated endpoints keep a held composition stationary. Runtime is
// linear even on long takes and independent of the selected smoothing time.
double filterRadius(double sigma) {
  return (std::sqrt(1+3*sigma*sigma)-1)*.5;
}
void glide(std::vector<double>& a,double sigma) {
  if (a.size()<2) return;
  std::vector<double> temp(a.size());
  int n=int(a.size());
  double r=filterRadius(sigma);
  for(int pass=0;pass<4;++pass) {
    int radius=int(std::floor(r+(pass+.5)*.25));
    if (!radius) continue;
    double sum=0;
    for(int i=-radius;i<=radius;++i) sum+=a[std::clamp(i,0,n-1)];
    for(int i=0;i<n;++i) {
      temp[i]=normalized(sum/(2*radius+1));
      sum+=a[std::min(n-1,i+radius+1)]-a[std::max(0,i-radius)];
    }
    a.swap(temp);
  }
}

// A speed constraint at one instant must not turn into a single-frame snap.
// Distribute the correction over both the approach and the exit, with zero
// velocity and acceleration at the outer ends. Scale by the remaining room
// to the edge, so the adjusted curve itself stays inside the source.
void keepVisible(std::vector<double>& a,int i,double p,double z,int radius,double margin) {
  if (z<=1.000001) return;
  double lo=normalized((p*z-1+margin)/(z-1)),hi=normalized((p*z-margin)/(z-1));
  double delta=std::clamp(a[i],lo,hi)-a[i];
  if (std::abs(delta)<1e-7) return;
  double edge=delta>0 ? 1. : 0.;
  double blend=delta/(edge-a[i]);
  for(int j=std::max(0,i-radius);j<=std::min(int(a.size())-1,i+radius);++j) {
    double u=double(j-i)/radius, w=1-u*u;
    a[j]+=blend*w*w*w*(edge-a[j]);
  }
}

// Fit the actual time-parametrized cubic, not a polyline later given unrelated
// handles. Neighbouring segments share the derivative at each knot. Measure
// error in source pixels so small text doesn't wobble at high resolution.
struct CameraPath {
  double start;
  int rate;
  std::vector<double> v;
  double time(int i) const { return (std::round(start*rate)+i)/rate; }
  double slope(int i) const {
    if (i==0 || i+1==int(v.size())) return 0;
    double left=v[i]-v[i-1],right=v[i+1]-v[i];
    if (left*right<=0) return 0;
    return std::copysign(std::min({std::abs((left+right)*.5),
                                   3*std::abs(left),3*std::abs(right)}),left);
  }
  void fit(Curve& out,int a,int b,double error,int depth=0) const {
    if (b<=a) return;
    double length=b-a,up=slope(a)*length/3,down=-slope(b)*length/3;
    int split=a;
    for(int i=a+1;i<b;++i) {
      double estimate=cubic(v[a],v[a]+up,v[b]+down,v[b],(i-a)/length);
      double diff=std::abs(v[i]-estimate);
      if (diff>error) {error=diff;split=i;}
    }
    if (split!=a) {
      if (depth>=12) split=a+(b-a)/2;
      fit(out,a,split,tolerance,depth+1);
      fit(out,split,b,tolerance,depth+1);
      return;
    }
    out.back().outY=up;
    Key k{time(b),v[b],Ease::Bezier};
    k.inY=down;
    out.push_back(k);
  }
  double tolerance;
  void append(Curve& out) const {
    if (v.empty()) return;
    insert(out,{time(0),v.front(),Ease::Bezier});
    fit(out,0,int(v.size())-1,tolerance);
  }
};

// When a pointer crosses the entire screen in a few frames, a smooth
// translation alone cannot keep both ends visible. Compute the least zoom
// reduction required at each point, then widen that interval by the filter
// support *before* smoothing. Every filtered value still satisfies the bound.
void widenForSweep(std::vector<double>& reduction,int rate,double smoothing) {
  double sigma=(.085+.115*smoothing)*rate;
  int radius=int(std::ceil(4*filterRadius(sigma)+.08*rate));
  std::deque<std::pair<int,double>> peaks;
  int right=0,n=int(reduction.size());
  for(int i=0;i<n;++i) {
    while (right<n && right<=i+radius) {
      while (!peaks.empty() && peaks.back().second<=reduction[right]) peaks.pop_back();
      peaks.emplace_back(right,reduction[right]);
      ++right;
    }
    while (peaks.front().first<i-radius) peaks.pop_front();
    reduction[i]=peaks.front().second;
  }
  glide(reduction,sigma);
}

void planPan(const Events& events,const Settings& s,const Focus& shot,
             double start,double finish,double maxZoom,int rate,
             Size size,std::array<Curve,3>& lanes) {
  int count=int(std::llround((finish-start)*rate))+1;
  std::vector<double> zoom(count),reduction;
  const double first=std::round(start*rate);
  for (int i=0;i<count;++i) zoom[i]=evaluate(lanes[Zoom],(first+i)/rate,1);
  std::array<std::vector<double>,2> travel;
  for(int axis:{X,Y}) {
    auto coord=[axis](const Sample& e){return axis==X ? e.x : e.y;};
    CameraPath path{start,rate,std::vector<double>(count),.16/std::max(1,axis==X ? size.w : size.h)};
    auto& a=path.v;
    double target=anchorFor(coord(shot.target),maxZoom);
    auto hit=after(events,start);
    for(int i=0;i<count;++i) {
      double t=path.time(i);
      while (hit!=events.end() && hit->t<=finish+s.advance &&
             (!click(hit->action) || hit->t<t-std::max(.12,s.delay))) ++hit;
      if (hit!=events.end() && hit->t<=t+s.advance) {
        target=anchorFor(coord(*hit),maxZoom);
      } else if (t>=shot.target.t+s.delay) {
        auto p=position(events,t-s.delay);
        if (p.action!=Action::Leave) target=followTarget(target,coord(p),maxZoom,s.safe);
      }
      a[i]=target;
    }
    glide(a,(.065+.21*s.smooth)*rate);
    // Plan ahead for rapid sweeps instead of clipping each frame to the
    // pointer. Include event times between frames, particularly short clicks.
    for(int pass=0;pass<4;++pass) {
      // Relax the margin for edge drags before resorting to a wider view.
      double seconds=pass<2 ? .24+.34*s.smooth : .18+.125*s.smooth;
      double margin=pass<2 ? .035 : .005;
      int radius=std::max(2,int(std::round(seconds*rate)));
      for(int j=0;j<count;++j) {
        int i=pass%2 ? count-1-j : j;
        auto p=position(events,path.time(i));
        if (p.action!=Action::Leave) keepVisible(a,i,coord(p),zoom[i],radius,margin);
      }
      for(auto e=after(events,start);e!=events.end() && e->t<=finish;++e) {
        if (!click(e->action)) continue;
        int i=std::clamp(int(std::lround((e->t-start)*rate)),0,count-1);
        keepVisible(a,i,coord(*e),zoom[i],radius,margin);
      }
    }
    auto guard=[&](int i,double p) {
      // Pointer in the cropped view = p + (p - anchor) * (zoom - 1).
      double travelNeeded=std::abs(p-a[i])*(zoom[i]-1);
      double room=p<a[i] ? p : 1-p;
      if (travelNeeded<=room+.0001) return;
      if (reduction.empty()) reduction.resize(count);
      double allowed=(room-std::min(.012,.25*room))/travelNeeded;
      reduction[i]=std::max(reduction[i],1-allowed);
    };
    // Limit tracking speed in viewport widths/heights per second. A very
    // fast move should show more context rather than force a whip pan.
    double maxSpeed=1.2+2*(1-s.smooth);
    for(int i=0;i<count;++i) {
      if (i) {
        double speed=std::abs(a[i]-a[i-1])*rate*(zoom[i]-1);
        if (speed>maxSpeed) {
          if (reduction.empty()) reduction.resize(count);
          reduction[i]=std::max(reduction[i],1-maxSpeed/speed);
        }
      }
      auto p=position(events,path.time(i));
      if (p.action!=Action::Leave) guard(i,coord(p));
    }
    for(auto e=after(events,start);e!=events.end() && e->t<=finish;++e) {
      if (!click(e->action)) continue;
      int i=std::clamp(int(std::floor((e->t-start)*rate)),0,count-1);
      guard(i,coord(*e)); guard(std::min(i+1,count-1),coord(*e));
    }
    travel[axis-X]=std::move(a);
  }
  if (!reduction.empty()) {
    widenForSweep(reduction,rate,s.smooth);
    for(int i=0;i<count;++i) zoom[i]=std::pow(zoom[i],1-normalized(reduction[i]));
    auto& curve=lanes[Zoom];
    while (!curve.empty() && curve.back().t>=start-.00001) curve.pop_back();
    CameraPath revised{start,rate,std::move(zoom),.20/std::max(1,size.w)};
    revised.append(curve);
    zoom=std::move(revised.v);
  }
  for(int axis:{X,Y}) {
    CameraPath path{start,rate,std::move(travel[axis-X]),.16/std::max(1,axis==X ? size.w : size.h)};
    for(int i=0;i<count;++i) path.v[i]=centerFor(path.v[i],zoom[i]);
    path.append(lanes[axis]);
  }
}
}  // namespace

bool click(Action a) {
  return a == Action::Left || a == Action::Right || a == Action::Middle || a == Action::Double;
}

void LiveCamera::Axis::advance(double dt,double omega) {
  // Three cascaded low-pass stages, integrated analytically for arbitrary
  // refresh intervals. Retargeting preserves both velocity and acceleration.
  double d=pos-target, k=velocity+omega*d;
  double a=acceleration+omega*(velocity+k);
  double p=d+(k+.5*a*dt)*dt, v=k+a*dt, decay=std::exp(-omega*dt);
  pos=target+p*decay;
  velocity=(v-omega*p)*decay;
  acceleration=(a-omega*(2*v-omega*p))*decay;
}

Frame LiveCamera::preview(const Take& draft,const Sample& pointer,double dt) {
  const auto& s=draft.edit.settings;
  double z=s.follow ? std::min(s.zoom,draft.limit()) : 1.;
  if (pointer.action!=Action::Leave) {
    x_.target=anchorFor(pointer.x,z);
    y_.target=anchorFor(pointer.y,z);
  }
  double omega=7./(.15+.45*s.smooth);
  x_.advance(dt,omega); y_.advance(dt,omega);
  return {z,centerFor(normalized(x_.pos),z),centerFor(normalized(y_.pos),z)};
}

Frame LiveCamera::update(const Take& take,double time) {
  const auto& s=take.edit.settings;
  double z=std::min(s.zoom,take.limit());
  if (!s.follow || z<=1.000001 || !take.events) return {};
  double dt=std::max(0.,time-last_);
  last_=time;
  const auto& events=*take.events;
  for(;consumed_<events.size() && events[consumed_].t<=time;++consumed_) {
    const auto& e=events[consumed_];
    if (activates(e,s,origin_,dragging_)) {
      if (click(e.action) || e.t>=until_) {
        x_.target=anchorFor(e.x,z);
        y_.target=anchorFor(e.y,z);
        holdPointUntil_=e.t+s.delay;
        if (zoom_.pos<.0001) {
          x_.pos=x_.target; y_.pos=y_.target;
          x_.velocity=y_.velocity=x_.acceleration=y_.acceleration=0;
        }
      }
      until_=std::max(until_,e.t+std::max(s.rampIn,click(e.action)?s.hold:s.idle));
    } else if (until_>0 && e.t<=until_+.12 &&
               (dragging_ || e.action==Action::Up || e.action==Action::Wheel)) {
      until_=std::max(until_,e.t+s.hold);
    }
  }
  if (time>=holdPointUntil_ && time<until_) {
    auto p=position(events,time-s.delay);
    if (p.action!=Action::Leave) {
      x_.target=followTarget(x_.target,p.x,z,s.safe);
      y_.target=followTarget(y_.target,p.y,z,s.safe);
    }
    // Do not wait for the delay when a fast pointer is about to exit.
    auto now=position(events,time);
    if (now.action!=Action::Leave) {
      x_.target=followTarget(x_.target,now.x,z,.9);
      y_.target=followTarget(y_.target,now.y,z,.9);
    }
  }
  double omega=6.2/(.16+.58*s.smooth);
  x_.advance(dt,omega); y_.advance(dt,omega);
  zoom_.target=time<until_ ? 1 : 0;
  zoom_.advance(dt,6.6/(time<until_ ? s.rampIn : s.rampOut));
  double progress=normalized(zoom_.pos);
  double scale=std::pow(z,progress);
  return {scale,centerFor(normalized(x_.pos),scale),centerFor(normalized(y_.pos),scale)};
}

int nearest(const Curve& c, double t) {
  if (c.empty()) return -1;
  auto i = std::lower_bound(c.begin(),c.end(),t,[](const Key& k,double time) {return k.t < time;});
  if (i == c.end() || (i != c.begin() && t-std::prev(i)->t <= i->t-t)) --i;
  return static_cast<int>(i-c.begin());
}

int insert(Curve& c, Key key, double tolerance) {
  int i = nearest(c,key.t);
  if (i >= 0 && std::abs(c[i].t-key.t) <= tolerance) {
    if (!c[i].locked) c[i] = key;
    return i;
  }
  if (i < 0 || c[i].t < key.t) ++i;
  c.insert(c.begin()+i,key);
  return i;
}

static double sampleCurve(const Curve& c,double t,double fallback,double cap) {
  if (c.empty()) return fallback;
  if (t <= c.front().t) return std::min(cap,c.front().v);
  if (t >= c.back().t) return std::min(cap,c.back().v);
  auto i = std::upper_bound(c.begin(),c.end(),t,[](double time,const Key& k) { return time < k.t; });
  Key a = *std::prev(i), b = *i;
  // A manual key can exceed a newly selected output's native zoom limit.
  // Ease towards the reachable endpoint instead of slamming into a hard cap.
  // Only adjust the sampled copies, leaving all user handles intact.
  if (a.v>cap) {a.v=cap;a.outY=0;}
  if (b.v>cap) {b.v=cap;b.inY=0;}
  if (a.v==b.v && (a.ease!=Ease::Bezier || (!a.outY && !b.inY))) return a.v;
  double f = normalized((t-a.t)/(b.t-a.t));
  // Each key chooses interpolation for the segment to its right. The next
  // key cannot silently turn a linear segment into a cubic one.
  if (a.ease == Ease::Linear) return std::lerp(a.v,b.v,f);
  if (a.ease == Ease::Smooth) return std::lerp(a.v,b.v,f*f*(3-2*f));
  if (f == 0) return a.v;
  // Parameterize in time, not by the Bezier parameter. This makes moving
  // either handle horizontally change the speed, without reversing time.
  double m=parameter(a,b,f);
  return cubic(a.v,a.v+a.outY,b.v+b.inY,b.v,m);
}

double evaluate(const Curve& c,double t,double fallback) {
  return sampleCurve(c,t,fallback,std::numeric_limits<double>::infinity());
}

Size Take::output() const {
  const auto& s = edit.settings;
  double k=1;
  if (s.output == 0) {
    k=std::min(1.,1080./std::max(1,std::min(source.w,source.h)));
    if (s.quality && s.follow) k=std::min(k,1./std::max(1.,s.zoom));
  } else if (s.output == 6) k=.5;
  else if (s.output >= 2 && s.output <= 5) {
    constexpr int target[]{2160,1440,1080,720};
    k=std::min(1.,static_cast<double>(target[s.output-2])/std::max(1,std::min(source.w,source.h)));
  }
  return {std::max(2,int(source.w*k+1e-6)&~1),std::max(2,int(source.h*k+1e-6)&~1)};
}

double Take::limit() const {
  if (!edit.settings.quality) return 6;
  auto o=output();
  return std::clamp(std::min(double(source.w)/o.w,double(source.h)/o.h),1.,6.);
}

Frame clampFrame(Frame f, double limit) {
  f.z = std::clamp(f.z,1.,std::max(1.,limit));
  double half=.5/f.z;
  f.x=std::clamp(f.x,half,1-half);
  f.y=std::clamp(f.y,half,1-half);
  return f;
}

double Take::snap(double t) const {
  double rate=std::max(1,fps);
  return std::clamp(std::round(t*rate)/rate,0.,std::max(0.,duration-1/rate));
}
double Take::value(int lane, double t) const {
  double base[]{1,.5,.5,edit.settings.size,edit.settings.opacity};
  if (lane<0 || lane>=LaneCount) return 0;
  if (!edit.enabled[lane]) return base[lane];
  if (lane==Zoom) {
    double cap=limit();
    return std::clamp(sampleCurve(edit.lanes[lane],t,base[lane],cap),1.,cap);
  }
  double v=evaluate(edit.lanes[lane],t,base[lane]);
  return lane==PointerScale ? std::clamp(v,.5,5.) : normalized(v);
}
Frame Take::at(double t) const {
  return clampFrame({value(Zoom,t),value(X,t),value(Y,t)},limit());
}

Pointer Take::cursor(double t) const {
  Pointer r;
  const auto& s=edit.settings;
  if (!s.pointer || !events || events->empty() || t<0) return r;
  const auto& data=*events;
  auto p=position(data,t);
  if (p.action == Action::Leave) return r;
  r.x=p.x; r.y=p.y;
  r.scale=value(PointerScale,t);
  r.alpha=value(Opacity,t);
  if (s.hide>0) r.alpha*=normalized((s.hide+.18-(t-p.t))/.18);
  // Keep clicks anchored to the actual point, even with smoothing enabled.
  bool nearClick=false;
  auto i=after(data,t);
  while (i!=data.begin()) {
    const auto& q=*--i;
    if (t-q.t>std::max(s.ringTime,.28) || q.action==Action::Leave) break;
    if (!click(q.action)) continue;
    double age=t-q.t;
    nearClick=age<.1;
    if (s.ripple && age<s.ringTime) {
      r.hitX=q.x; r.hitY=q.y; r.ripple=age/s.ringTime; r.action=q.action;
    }
    if (s.pulse && age<.22) r.scale*=1-.22*std::sin(3.14159265*age/.22);
    break;
  }
  if (!nearClick && s.smoothing>.001) {
    double dx=0,dy=0,weight=0;
    for (int j=-3;j<=3;++j) {
      auto point=position(data,t+j*.027*s.smoothing);
      if (point.action==Action::Leave) continue;
      double w=4-std::abs(j);
      dx+=point.x*w; dy+=point.y*w; weight+=w;
    }
    if (weight) {r.x=dx/weight;r.y=dy/weight;}
  }
  return r;
}

namespace {
// Restrict a segment to [start.t,finish.t], retaining the handles on the
// outside. The first and last derivatives give the handles of the subcurve.
void section(const Key& a,const Key& b,Key& start,Key& finish) {
  double first=start.t,last=finish.t;
  start.ease=Ease::Bezier;
  start.outX=finish.inX=1./3;
  if (a.ease==Ease::Linear) {
    start.outY=(finish.v-start.v)/3;
    finish.inY=-start.outY;
    return;
  }
  double duration=b.t-a.t;
  double u=parameter(a,b,(first-a.t)/duration);
  double v=parameter(a,b,(last-a.t)/duration);
  auto derivative=[](double p0,double p1,double p2,double p3,double t) {
    return (p1-p0)*(1-t)*(1-t)+2*(p2-p1)*t*(1-t)+(p3-p2)*t*t;
  };
  auto dy=[&](double t){
    double out=a.ease==Ease::Bezier ? a.outY : 0;
    double in=a.ease==Ease::Bezier ? b.inY : 0;
    return derivative(a.v,a.v+out,b.v+in,b.v,t)*(v-u);
  };
  if (a.ease==Ease::Bezier) {
    double factor=(v-u)*duration/(last-first);
    start.outX=std::clamp(derivative(0,a.outX,1-b.inX,1,u)*factor,0.,1.);
    finish.inX=std::clamp(derivative(0,a.outX,1-b.inX,1,v)*factor,0.,1.);
  }
  start.outY=dy(u);
  finish.inY=-dy(v);
}

// Fit a minimum-jerk progression in log zoom. Equal optical speeds feel
// consistent at different magnifications. Both velocity and acceleration
// approach zero at rest. The resulting Bezier keys stay on the frame grid.
void zoomRamp(Curve& out,double start,double end,double from,double to,int rate,double last) {
  if (start>=last || end<=start) return;
  int n=int(std::lround((end-start)*rate));
  int pieces=n>=5 ? 5 : 1;
  double logRange=std::log(to/from);
  double previousSpeed=0;
  for(int part=1;part<=pieces;++part) {
    int i=int(std::lround(double(n)*part/pieces));
    double t=i==n ? end : start+double(i)/rate;
    if (t<=out.back().t+.000001) continue;
    double p=double(i)/n;
    Key k{t,to,Ease::Bezier};
    double speed=0;
    if (i!=n) {
      double fraction=p*p*p*(10+p*(6*p-15));
      k.v=from*std::exp(fraction*logRange);
      speed=k.v*logRange*30*p*p*(1-p)*(1-p);
    }
    double span=(t-out.back().t)/(end-start);
    out.back().outY=previousSpeed*span/3;
    k.inY=-speed*span/3;
    if (t>last+.000001) {
      auto a=out.back();
      if (last-a.t<.000001) break;
      double u=(last-a.t)/(t-a.t);
      Key cut{last,cubic(a.v,a.v+a.outY,k.v+k.inY,k.v,u),Ease::Bezier};
      section(a,k,out.back(),cut);
      out.push_back(cut);
      break;
    }
    out.push_back(k);
    previousSpeed=speed;
    if (t>=last-.000001) break;
  }
}

// A cut through a cubic needs more than a key with the boundary value. Moving
// its endpoint changes the *entire* adjacent interval. Reparameterize the old
// portion as a smaller cubic, with one additional sample next to the outside
// key. That leaves even locked tangents byte-for-byte intact and preserves
// every outside video frame without baking a dense curve.
void protectBoundary(Curve& keep,const Curve& old,double at,bool left,double dt,double fallback) {
  int i=nearest(old,at);
  if (i>=0 && std::abs(old[i].t-at)<dt*.5) return;
  Key pin{at,evaluate(old,at,fallback),Ease::Bezier};
  auto next=std::upper_bound(old.begin(),old.end(),at,[](double t,const Key& k){return t<k.t;});
  if (next==old.begin() || next==old.end()) {insert(keep,pin);return;}
  auto& a=*std::prev(next);
  auto& b=*next;
  if (a.v==b.v && (a.ease!=Ease::Bezier || (a.outY==0 && b.inY==0))) {
    insert(keep,pin);
    return;
  }
  double first=left ? a.t+dt : at;
  double last=left ? at : b.t-dt;
  if (last-first<dt*.5) {insert(keep,pin);return;}
  Key start{first,evaluate(old,first,fallback),Ease::Bezier};
  Key finish{last,evaluate(old,last,fallback),Ease::Bezier};
  section(a,b,start,finish);
  insert(keep,start);
  insert(keep,finish);
}
}  // namespace

int Take::pin(int lane,double at) {
  if (lane<0 || lane>=LaneCount) return -1;
  at=snap(at);
  const double dt=1./std::max(1,fps);
  auto& c=edit.lanes[lane];
  int i=nearest(c,at);
  if (i>=0 && std::abs(c[i].t-at)<.5*dt) return i;
  edit.enabled[lane]=true;
  Key k{at,value(lane,at),Ease::Bezier};
  k.manual=true;
  auto next=std::upper_bound(c.begin(),c.end(),at,[](double t,const Key& key){return t<key.t;});
  if (next!=c.begin() && next!=c.end()) {
    const Key a=*std::prev(next),b=*next;
    if (a.ease==Ease::Linear) k.ease=Ease::Linear;
    else if (a.v!=b.v || (a.ease==Ease::Bezier && (a.outY || b.inY))) {
      // Adding a point or locking the current frame should not change the
      // motion. Use a one-frame guard only if the neighbour is immutable.
      auto point=[&](double t){return Key{t,evaluate(c,t,k.v),Ease::Bezier};};
      k.v=evaluate(c,at,k.v);
      auto left=a.locked ? point(a.t+dt) : a;
      auto right=b.locked ? point(b.t-dt) : b;
      if (at-left.t>.5*dt) {
        section(a,b,left,k);
        insert(c,left);
      }
      if (right.t-at>.5*dt) {
        section(a,b,k,right);
        insert(c,right);
      }
    }
  }
  return insert(c,k);
}

void Take::generate(double begin, double end, bool replaceManual) {
  const auto& s=edit.settings;
  double last=snap(duration);
  begin=snap(begin);
  end=end<0 ? last : snap(end);
  if (begin>end) std::swap(begin,end);
  double maxZoom=std::min(s.zoom,limit());
  std::array<Curve,3> lane;
  for (int a=0;a<3;++a) lane[a].push_back({0,a==Zoom?1.:.5,Ease::Bezier});
  if (s.follow && events && !events->empty() && maxZoom>1.000001) {
    const auto groups=focusSpans(*events,s);
    int rate=std::max(1,fps);
    for (auto& shot:groups) {
      // Leave the ramp times on the original clock. Stopping during a
      // transition should truncate its cubic, never rush it to the endpoint.
      auto rounded=[rate](double t){return std::round(t*rate)/rate;};
      double start=rounded(shot.start), peak=std::max(rounded(start+1./rate),rounded(shot.start+s.rampIn));
      // A hand-placed peak close to the automatic one defines the timing
      // of the entire approach. Inserting it between two fast-moving handles
      // would compress all remaining travel into the preceding frame.
      const auto& previous=edit.lanes[Zoom];
      double reach=std::min(.35,(peak-start)*.45);
      double closest=reach+1e-6,chosen=peak;
      auto key=std::lower_bound(previous.begin(),previous.end(),peak-reach,
                                [](const Key& k,double t){return k.t<t;});
      for (;key!=previous.end() && key->t<=peak+reach;++key) {
        if (!(key->locked || (key->manual && !replaceManual)) || key->t>shot.end ||
            std::abs(std::min(key->v,limit())-maxZoom)>1e-5 || std::abs(key->inY)>1e-6) continue;
        double distance=std::abs(key->t-peak);
        if (distance<closest) {chosen=rounded(key->t);closest=distance;}
      }
      peak=chosen;
      double hold=std::max(peak,rounded(shot.end));
      double finish=std::max(rounded(hold+1./rate),rounded(shot.end+s.rampOut));
      if (start>=last) break;
      insert(lane[Zoom],{start,1,Ease::Bezier});
      zoomRamp(lane[Zoom],start,peak,1,maxZoom,rate,last);
      if (hold>peak && peak<last) insert(lane[Zoom],{std::min(last,hold),maxZoom,Ease::Bezier});
      zoomRamp(lane[Zoom],hold,finish,maxZoom,1,rate,last);
      finish=std::min(last,finish);
      if (finish<=start) break;
      planPan(*events,s,shot,start,finish,maxZoom,rate,source,lane);
    }
  }
  for (int a=0;a<3;++a) {
    auto& dest=edit.lanes[a];
    if (lane[a].back().t<last-.00001) insert(lane[a],{last,evaluate(lane[a],last,a? .5:1.),Ease::Bezier});
    Curve preserved;
    double dt=1./std::max(1,fps);
    for (const auto& k:dest)
      if (k.locked || (k.manual && !replaceManual) ||
          (begin>0 && k.t<begin+dt*.5) || (end<last && k.t>end-dt*.5)) preserved.push_back(k);
    if (begin>0) protectBoundary(preserved,dest,begin,true,dt,a==Zoom?1.:.5);
    if (end<last) protectBoundary(preserved,dest,end,false,dt,a==Zoom?1.:.5);
    // No automatic key can replace a manual one at the same frame. Outside
    // the selection existing keys and their incoming/outgoing handles survive.
    Curve rebuilt;
    for (auto& k:lane[a]) {
      if (k.t<begin || k.t>end) continue;
      int i=nearest(preserved,k.t);
      if (i<0 || std::abs(preserved[i].t-k.t)>.5/std::max(1,fps)) rebuilt.push_back(k);
    }
    auto oldSize=rebuilt.size();
    rebuilt.insert(rebuilt.end(),preserved.begin(),preserved.end());
    std::inplace_merge(rebuilt.begin(),rebuilt.begin()+oldSize,rebuilt.end(),
                       [](const Key& l,const Key& r){return l.t<r.t;});
    dest=std::move(rebuilt);
  }
}

std::wstring sidecar(const std::wstring& video) {return video+L".screen.json";}

// Events are immutable and shared across undo snapshots. A compact binary
// representation avoids parsing a multi-hour recording into millions of JSON values.
namespace {
struct DiskEvent { uint64_t us; uint16_t x,y; int16_t wheel; uint8_t action, reserved; };
static_assert(sizeof(DiskEvent)==16);
constexpr char magic[]="WCMOUSE1";
constexpr size_t maxEvents=8'000'000;
std::shared_ptr<Events> loadEvents(const std::wstring& path) {
  auto events=std::make_shared<Events>();
  std::ifstream in(std::filesystem::path(path+L".mouse"),std::ios::binary|std::ios::ate);
  if (!in) return {};
  auto bytes=static_cast<int64_t>(in.tellg())-8;
  if (bytes<0 || bytes%16 || bytes/16>maxEvents) return {};
  in.seekg(0);
  char id[8]{};
  if (!in.read(id,8) || std::string_view(id,8)!=magic) return {};
  events->reserve(static_cast<size_t>(bytes/16));
  for (int64_t k=0;k<bytes;k+=16) {
    DiskEvent d{};
    if (!in.read(reinterpret_cast<char*>(&d),16) || d.action>static_cast<int>(Action::Middle)) return {};
    Sample e{d.us/1e6,d.x/65535.f,d.y/65535.f,static_cast<Action>(d.action),d.wheel};
    if (!events->empty() && e.t<events->back().t) return {};
    events->push_back(e);
  }
  return events;
}

std::string precise(double v) {
  char buf[48];
  auto end=std::to_chars(buf,buf+sizeof buf,v);
  return {buf,end.ptr};
}

std::string encodeKeys(const Curve& c) {
  std::string v="[";
  for (const auto& k:c) {
    if (v.size()>1) v+=',';
    v+="["+precise(k.t)+","+precise(k.v)+","+std::to_string(static_cast<int>(k.ease))+
       ","+json::boolean(k.locked)+","+precise(k.inX)+","+precise(k.inY)+","+
       precise(k.outX)+","+precise(k.outY)+","+json::boolean(k.manual)+"]";
  }
  return v+"]";
}
}  // namespace

bool saveEvents(const std::wstring& original, const Events& events) {
  if (events.size()>maxEvents) return false;
  std::string data;
  data.reserve(8+16*events.size());
  data.append(magic,8);
  for (auto& e:events) {
    DiskEvent d{static_cast<uint64_t>(std::llround(e.t*1e6)),
                static_cast<uint16_t>(std::lround(normalized(e.x)*65535)),
                static_cast<uint16_t>(std::lround(normalized(e.y)*65535)),
                static_cast<int16_t>(std::clamp(e.delta,-32768,32767)),static_cast<uint8_t>(e.action),0};
    data.append(reinterpret_cast<const char*>(&d),16);
  }
  return json::saveState(original+L".mouse",data);
}

namespace {
void saveSettings(json::Object& obj,const Settings& s) {
  obj.add("follow",s.follow).add("onMove",s.onMove).add("quality",s.quality).add("smoothOutput",s.smoothOutput)
     .add("zoom",s.zoom).add("smooth",s.smooth).add("delay",s.delay).add("hold",s.hold)
     .add("rampIn",s.rampIn).add("rampOut",s.rampOut).add("advance",s.advance).add("safe",s.safe)
     .add("idle",s.idle).add("output",s.output).add("pointer",s.pointer).add("ripple",s.ripple)
     .add("shadow",s.shadow).add("pulse",s.pulse).add("halo",s.halo).add("size",s.size)
     .add("opacity",s.opacity).add("smoothing",s.smoothing).add("hide",s.hide).add("trail",s.trail)
     .add("ringSize",s.ringSize).add("ringTime",s.ringTime).add("clickGain",s.clickGain).add("color",s.color);
}
void readSettings(const json::Value& v,Settings& s) {
  auto read=[&](const char* key,double& field,double lo,double hi){field=std::clamp(v[key].num(field),lo,hi);};
  s.follow=v["follow"].b(true); s.onMove=v["onMove"].b(true); s.quality=v["quality"].b(true);
  s.smoothOutput=v["smoothOutput"].b(true);
  s.pointer=v["pointer"].b(true); s.ripple=v["ripple"].b(true); s.shadow=v["shadow"].b(true);
  s.pulse=v["pulse"].b(true); s.halo=v["halo"].b(false);
  s.output=std::clamp(v["output"].i(),0,6);
  s.color=std::clamp(v["color"].i(),0,3);
  read("zoom",s.zoom,1,6);read("smooth",s.smooth,0,1);read("delay",s.delay,0,2);
  read("hold",s.hold,.1,10);read("idle",s.idle,.1,15);read("safe",s.safe,0,1);
  read("rampIn",s.rampIn,.03,5);read("rampOut",s.rampOut,.03,5);read("advance",s.advance,0,1);
  read("size",s.size,.5,5);read("opacity",s.opacity,0,1);read("smoothing",s.smoothing,0,1);
  read("hide",s.hide,0,10);read("trail",s.trail,0,1);read("clickGain",s.clickGain,0,1);
  read("ringSize",s.ringSize,.25,4);read("ringTime",s.ringTime,.1,2);
}
}  // namespace

bool Preferences::save(const std::wstring& path) const {
  json::Object obj;
  saveSettings(obj,settings);
  obj.add("fps",fps).add("hevc",hevc).add("countdown",countdown);
  return json::saveState(path,json::Object().raw("profiles","["+obj.str()+"]").str());
}
void Preferences::load(const std::wstring& path) {
  bool recovered=false;
  auto root=json::loadState(path,"profiles",recovered);
  const auto& profile=root["profiles"][0];
  if (!profile.isObject()) return;
  readSettings(profile,settings);
  int rate=profile["fps"].i();
  fps=rate==24 || rate==60 ? rate : 30;
  hevc=profile["hevc"].b();
  int delay=profile["countdown"].i(3);
  countdown=delay==0 || delay==5 || delay==10 ? delay : 3;
}

bool Take::save() const {
  if (path.empty() || source.w<=0 || source.h<=0 || duration<=0) return false;
  auto obj=json::Object().add("screenVersion",1).add("width",source.w).add("height",source.h)
      .add("fps",fps).raw("duration",precise(duration)).add("system",system).add("mic",mic);
  obj.add("lateFrames",lateFrames).add("staticFrames",staticFrames).add("skippedFrames",skippedFrames);
  saveSettings(obj,edit.settings);
  std::string curves="[";
  for (int i=0;i<LaneCount;++i) {
    if (i) curves+=',';
    curves+=json::Object().add("enabled",edit.enabled[i]).raw("keys",encodeKeys(edit.lanes[i])).str();
  }
  obj.raw("curves",curves+"]");
  return json::saveState(sidecar(path),obj.str());
}

bool Take::load(const std::wstring& original, std::wstring& error) {
  Take temp;
  bool recovered=false;
  auto v=json::loadState(sidecar(original),"curves",recovered);
  error=L"录屏工程损坏或版本不兼容，原片仍可单独打开。";
  if (v["screenVersion"].i()!=1 || v["curves"].size()!=LaneCount) return false;
  temp.path=original;
  temp.source={v["width"].i(),v["height"].i()};
  temp.fps=v["fps"].i();
  temp.duration=v["duration"].num();
  if (temp.source.w<2 || temp.source.h<2 || temp.source.w>16384 || temp.source.h>16384 ||
      temp.fps<1 || temp.fps>240 || temp.duration<=0 || temp.duration>86400) return false;
  temp.system=v["system"].b(); temp.mic=v["mic"].b();
  temp.lateFrames=v["lateFrames"].i64();
  temp.staticFrames=v["staticFrames"].i64();
  temp.skippedFrames=v["skippedFrames"].i64();
  readSettings(v,temp.edit.settings);
  for (int i=0;i<LaneCount;++i) {
    const auto& lane=v["curves"][i];
    temp.edit.enabled[i]=lane["enabled"].b(true);
    if (!lane["keys"].isArray()) return false;
    auto& c=temp.edit.lanes[i];
    for (const auto& data:lane["keys"].items()) {
      Key k;
      k.t=data[0].num(-1); k.v=data[1].num(-100);
      // Splitting a manually overshooting cubic may produce a point beyond
      // the visible range. Clamp the evaluated value, retain the actual knot.
      if (!std::isfinite(k.t) || !std::isfinite(k.v) || k.t<0 || k.t>temp.duration+.0001 ||
          (!c.empty() && k.t<=c.back().t) || k.v< -12 || k.v>18 || !data.isArray() || data.size()!=9) return false;
      k.ease=static_cast<Ease>(std::clamp(data[2].i(),0,2)); k.locked=data[3].b();
      k.inX=normalized(data[4].num(1./3)); k.inY=std::clamp(data[5].num(),-6.,6.);
      k.outX=normalized(data[6].num(1./3)); k.outY=std::clamp(data[7].num(),-6.,6.);
      k.manual=data[8].b();
      c.push_back(k);
    }
  }
  temp.events=loadEvents(original);
  if (!temp.events) {error=L"找不到匹配的鼠标事件文件。原片和曲线仍保留。";return false;}
  *this=std::move(temp);
  error=recovered ? L"已从备份恢复运镜曲线。" : L"";
  return true;
}
}  // namespace screen
