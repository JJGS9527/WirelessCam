#include "app/ScreenPanel.h"
#include "app/AppModel.h"

#include <algorithm>
#include <cmath>

namespace app {
using namespace ui;
namespace {
double minimum(int lane) {
  return lane==screen::Zoom ? 1. : lane==screen::PointerScale ? .5 : 0.;
}
}

void ScreenPanel::beginEdit() {
  if (!editing_ || !take_ || before_) return;
  pause();
  before_.emplace(Revision{take_->edit,pos_,lane_});
}
void ScreenPanel::commit(bool cancel) {
  if (!before_) { invalidate(); return; }
  auto previous=std::move(*before_);
  before_.reset();
  if (cancel) {
    take_->edit=std::move(previous.edit);
    lane_=previous.lane;
    pointerLanes_=lane_>=screen::PointerScale;
    seek(previous.pos);
  } else if (!(take_->edit==previous.edit)) {
    past_.push_back(std::move(previous));
    // Bound undo memory on long captures while keeping a full drag a single edit.
    size_t keys=0;
    for (auto& lane:take_->edit.lanes) keys+=lane.size();
    size_t keep=std::clamp<size_t>(240000/std::max<size_t>(keys,1),2,80);
    if (past_.size()>keep) past_.erase(past_.begin(),past_.end()-keep);
    future_.clear();
    dirty_=!model_.demo;
    saveAt_=nowSeconds()+.55;
  }
  invalidate();
}
void ScreenPanel::change(const Command& action) {
  beginEdit();
  action();
  commit();
}
void ScreenPanel::undo(bool redo) {
  auto& src=redo ? future_ : past_;
  if (!take_ || src.empty() || before_) return;
  pause();
  auto& dst=redo ? past_ : future_;
  dst.push_back({std::move(take_->edit),pos_,lane_});
  auto rev=std::move(src.back());
  src.pop_back();
  take_->edit=std::move(rev.edit);
  lane_=rev.lane;
  pointerLanes_=lane_>=screen::PointerScale;
  dirty_=!model_.demo;
  saveAt_=nowSeconds()+.4;
  seek(rev.pos);
}
void ScreenPanel::clearSelection() {
  rangeA_=rangeB_=-1;
}
void ScreenPanel::regenerate(bool local, bool reset) {
  if (!editing_ || !take_) return;
  double start=0,end=duration();
  if (local) {
    if (rangeA_>=0 && rangeB_>=0) {
      start=std::min(rangeA_,rangeB_);
      end=std::max(rangeA_,rangeB_);
    } else {
      start=std::max(0.,pos_-2);
      end=std::min(duration(),pos_+2);
    }
    if (end-start<1./take_->fps) return tell(L"请按住 Shift 拖选至少两帧。");
  }
  change([&]{
    take_->generate(start,end,reset);
    if (reset) {
      take_->edit.enabled.fill(true);
      for (auto a:{screen::PointerScale,screen::Opacity})
        std::erase_if(take_->edit.lanes[a],[](const screen::Key& k){return !k.locked;});
    }
  });
  if (local) tell(L"已重算 "+clockText(start,true)+L" – "+clockText(end,true)+L"，手动帧和锁定帧已保留。");
  else tell(reset ? L"已重置未锁定的曲线，可用 Ctrl+Z 撤销。" : L"已从鼠标轨迹生成运镜，手动帧和锁定帧已保留。");
}
int ScreenPanel::selected() const {
  if (!take_ || !editing_) return -1;
  auto& curve=take_->edit.lanes[lane_];
  int i=screen::nearest(curve,pos_);
  return i>=0 && std::abs(curve[i].t-pos_)<.5/take_->fps ? i : -1;
}
double ScreenPanel::limit(int lane) const {
  if (lane==screen::Zoom) return take_->limit();
  if (lane==screen::PointerScale) return 5.;
  return 1.;
}
void ScreenPanel::keyValue(int lane, double value) {
  auto& curve=take_->edit.lanes[lane];
  double t=take_->snap(pos_);
  int i=screen::nearest(curve,t);
  bool existing=i>=0 && std::abs(curve[i].t-t)<.5/take_->fps;
  if (existing && curve[i].locked) return;
  screen::Key key=existing ? curve[i] : screen::Key{t,value,screen::Ease::Bezier};
  key.v=std::clamp(value,minimum(lane),limit(lane));
  key.manual=true;
  take_->edit.enabled[lane]=true;
  screen::insert(curve,key,.49/take_->fps);
}
void ScreenPanel::addKey() {
  if (selected()>=0) return tell(L"当前帧已有关键帧，可拖动菱形或点击右侧数值调整。");
  change([&]{take_->pin(lane_,pos_);});
}
void ScreenPanel::delKey() {
  int i=selected();
  if (i<0) return;
  auto& curve=take_->edit.lanes[lane_];
  if (curve[i].locked) return tell(L"请先解锁这个关键帧。");
  change([&]{curve.erase(curve.begin()+i);});
}
void ScreenPanel::lockKey() {
  change([&]{
    int i=take_->pin(lane_,pos_);
    if (i>=0) {
      auto& key=take_->edit.lanes[lane_][i];
      key.locked=!key.locked;
    }
  });
}
void ScreenPanel::jump(int direction) {
  pause();
  auto& c=take_->edit.lanes[lane_];
  if (direction>0) {
    auto it=std::upper_bound(c.begin(),c.end(),pos_+.5/take_->fps,
                            [](double t,const screen::Key& k){return t<k.t;});
    seek(it==c.end() ? duration() : it->t);
  } else {
    auto it=std::lower_bound(c.begin(),c.end(),pos_-.5/take_->fps,
                            [](const screen::Key& k,double t){return k.t<t;});
    seek(it==c.begin() ? 0 : std::prev(it)->t);
  }
}
void ScreenPanel::interpolation(screen::Ease ease) {
  change([&]{
    int i=take_->pin(lane_,pos_);
    if (i<0) return;
    auto& key=take_->edit.lanes[lane_][i];
    if (key.locked) return;
    key.ease=ease;
    key.manual=true;
  });
}
void ScreenPanel::keyTime(double seconds) {
  int i=selected();
  if (i<0) return seek(seconds);
  auto& curve=take_->edit.lanes[lane_];
  if (curve[i].locked) return;
  double dt=1./take_->fps;
  double start=i>0 ? curve[i-1].t+dt : 0;
  double end=i+1<int(curve.size()) ? curve[i+1].t-dt : take_->snap(duration());
  double t=take_->snap(seconds);
  if (t<start-1e-6 || t>end+1e-6) return tell(L"关键帧不能越过相邻关键帧。");
  change([&]{curve[i].t=t;curve[i].manual=true;seek(t);});
}

void ScreenPanel::previewDown(const Event& e) {
  origin_=e.pos;
  if (editing_) {
    beginEdit();
    initialFrame_=take_->at(pos_);
    drag_=Drag::Frame;
  } else if (kind_==screen::Kind::Region) {
    regionStart_=request_.source.region;
    drag_=e.shift ? Drag::Pan : Drag::Area;
  }
}
void ScreenPanel::previewDrag(const Event& e) {
  if (image_.empty()) return;
  double dx=(e.pos.x-origin_.x)/image_.w;
  double dy=(e.pos.y-origin_.y)/image_.h;
  if (drag_==Drag::Frame) {
    if (initialFrame_.z<=1.00001 || (std::abs(dx)<.0001 && std::abs(dy)<.0001)) return;
    auto f=initialFrame_;
    f.x-=dx/f.z; f.y-=dy/f.z;
    f=screen::clampFrame(f,take_->limit());
    keyValue(screen::X,f.x);
    keyValue(screen::Y,f.y);
    pointerLanes_=false;
    lane_=std::abs(dx)>std::abs(dy)?screen::X:screen::Y;
  } else if (!editing_ && (drag_==Drag::Area || drag_==Drag::Pan)) {
    auto b=request_.source.bounds;
    LONG w=(b.right-b.left)&~1L,h=(b.bottom-b.top)&~1L;
    if (w<64 || h<64) return;
    auto& r=request_.source.region;
    if (drag_==Drag::Pan) {
      LONG width=regionStart_.right-regionStart_.left, height=regionStart_.bottom-regionStart_.top;
      LONG x=std::clamp((regionStart_.left+std::lround(dx*w))&~1L,0L,w-width);
      LONG y=std::clamp((regionStart_.top+std::lround(dy*h))&~1L,0L,h-height);
      r={x,y,x+width,y+height};
    } else {
      auto axis=[](float a,float b,float start,float extent,LONG pixels) {
        auto quant=[=](float value){return std::clamp(std::lround((value-start)/extent*pixels)&~1L,0L,pixels);};
        LONG l=quant(std::min(a,b)),r=quant(std::max(a,b));
        l=std::min(l,pixels-64);
        return std::pair<LONG,LONG>{l,std::max(l+64,r)};
      };
      auto [x0,x1]=axis(origin_.x,e.pos.x,image_.x,image_.w,w);
      auto [y0,y1]=axis(origin_.y,e.pos.y,image_.y,image_.h,h);
      r={x0,y0,x1,y1};
    }
  }
  invalidate();
}
void ScreenPanel::previewUp(const Event& e) {
  if (drag_==Drag::Frame) {
    if (!e.cancelled && initialFrame_.z==1 && std::abs(origin_.x-e.pos.x)>5)
      tell(L"先放大画面再拖动。可滚动鼠标调节缩放。");
    commit(e.cancelled);
  } else if (e.cancelled || (drag_==Drag::Area && std::hypot(e.pos.x-origin_.x,e.pos.y-origin_.y)<4))
    request_.source.region=regionStart_;
  drag_=Drag::None;
  invalidate();
}

float ScreenPanel::Graph::x(double t) const {
  return plot.x+float((t-start)/span)*plot.w;
}
double ScreenPanel::Graph::time(float x) const {
  return start+span*(x-plot.x)/std::max(1.f,plot.w);
}
Rect ScreenPanel::Graph::row(int lane) const {
  if (pointer) {
    float h=plot.h*.5f;
    return {plot.x,plot.y+(lane==screen::Opacity?h:0),plot.w,h};
  }
  float center=plot.h*.46f, pos=(plot.h-center)*.5f;
  if (lane==screen::Zoom) return {plot.x,plot.y,plot.w,center};
  return {plot.x,plot.y+center+(lane==screen::Y?pos:0),plot.w,pos};
}
int ScreenPanel::Graph::laneAt(float y) const {
  if (pointer) return y<plot.cy()?screen::PointerScale:screen::Opacity;
  return y<row(screen::Zoom).b()?screen::Zoom:y<row(screen::X).b()?screen::X:screen::Y;
}
float ScreenPanel::Graph::y(int lane,double v) const {
  auto box=row(lane);
  float pad=std::min(6.f,box.h*.16f);
  double max=lane==screen::Zoom?maxZoom:lane==screen::PointerScale?5.:1.;
  return box.b()-pad-float((v-minimum(lane))/(max-minimum(lane)))*(box.h-2*pad);
}
double ScreenPanel::Graph::value(int lane,float py) const {
  auto a=row(lane);
  float pad=std::min(6.f,a.h*.16f);
  double max=lane==screen::Zoom?maxZoom:lane==screen::PointerScale?5.:1.;
  return std::lerp(minimum(lane),max,double((a.b()-pad-py)/std::max(1.f,a.h-2*pad)));
}
ScreenPanel::Point ScreenPanel::Graph::handle(int lane,const screen::Curve& keys,int i,bool incoming) const {
  const auto& k=keys[i];
  double t=std::lerp(k.t,keys[incoming?i-1:i+1].t,incoming?k.inX:k.outX);
  return {x(t),y(lane,k.v+(incoming?k.inY:k.outY))};
}
void ScreenPanel::graphZoom(double scale,float px) {
  if (!take_) return;
  double ratio=clampf((px-graph_.plot.x)/std::max(1.f,graph_.plot.w),0,1);
  double t=from_+span_*ratio;
  span_=std::clamp(span_/scale,std::min(duration(),6./take_->fps),duration());
  from_=std::clamp(t-ratio*span_,0.,std::max(0.,duration()-span_));
  invalidate();
}
void ScreenPanel::graphMouse(const Event& e) {
  pause();
  auto& g=graph_;
  origin_=e.pos;
  initialView_=from_;
  initialTime_=pos_;
  double t=take_->snap(g.time(e.pos.x));
  auto dist=[&](Point p){return std::hypot(p.x-e.pos.x,p.y-e.pos.y);};
  if (e.ctrl) { drag_=Drag::Pan; return; }
  if (e.shift) {
    drag_=Drag::Range;
    rangeA_=rangeB_=t;
    return;
  }
  if (g.plot.contains(e.pos)) {
    int i=selected();
    auto& prev=take_->edit.lanes[lane_];
    if (i>=0 && prev[i].ease==screen::Ease::Bezier && !prev[i].locked && take_->edit.enabled[lane_]) {
      for (bool incoming:{true,false}) {
        if (incoming ? i<=0 || prev[i-1].ease!=screen::Ease::Bezier : i+1>=int(prev.size())) continue;
        auto h=g.handle(lane_,prev,i,incoming);
        if (dist(h)<6.2f && std::abs(h.x-g.x(prev[i].t))>7) {
          keyIndex_=i;
          initialKey_=prev[i];
          beginEdit();
          drag_=incoming ? Drag::In : Drag::Out;
          return;
        }
      }
    }
    int lane=g.laneAt(e.pos.y);
    lane_=lane;
    auto& keys=take_->edit.lanes[lane];
    i=screen::nearest(keys,t);
    if (i>=0 && dist({g.x(keys[i].t),g.y(lane,std::clamp(keys[i].v,minimum(lane),limit(lane)))})<=8) {
      keyIndex_=i;
      initialKey_=keys[i];
      seek(keys[i].t);
      if (keys[i].locked) {tell(L"此关键帧已锁定，按 L 解锁。");return;}
      if (!take_->edit.enabled[lane]) return;
      beginEdit();
      drag_=Drag::Key;
      return;
    }
    if (e.clicks>=2) {
      seek(t);
      change([&]{keyValue(lane,g.value(lane,e.pos.y));});
      return;
    }
  }
  if (g.events.contains(e.pos) && take_->events) {
    double d=10.;
    const auto& events=*take_->events;
    auto it=std::lower_bound(events.begin(),events.end(),g.time(e.pos.x-10),[](const auto& p,double time){return p.t<time;});
    for (;it!=events.end() && g.x(it->t)<e.pos.x+10;++it) {
      double delta=std::abs(g.x(it->t)-e.pos.x);
      if (screen::click(it->action) && delta<d){t=it->t;d=delta;}
    }
    if (d<10.) {seek(std::ceil(t*take_->fps-1e-7)/take_->fps);return;}
  }
  drag_=Drag::Scrub;
  seek(t,true);
}
void ScreenPanel::graphDrag(const Event& e) {
  auto& g=graph_;
  float dx=e.pos.x-origin_.x,dy=e.pos.y-origin_.y;
  if (drag_==Drag::Pan) {
    from_=std::clamp(initialView_-dx*g.span/g.plot.w,0.,std::max(0.,duration()-g.span));
    return;
  }
  double t=take_->snap(g.time(e.pos.x));
  if (drag_==Drag::Range) {rangeB_=t;return;}
  if (drag_==Drag::Scrub) {seek(t,true);return;}
  auto& keys=take_->edit.lanes[lane_];
  if (!before_ || keyIndex_<0 || keyIndex_>=int(keys.size()) || std::hypot(dx,dy)<1.5f) return;
  auto& k=keys[keyIndex_];
  if (k.locked) return;
  if (drag_==Drag::Key) {
    double dt=1./take_->fps;
    double begin=keyIndex_>0 ? keys[keyIndex_-1].t+dt : 0;
    double end=keyIndex_+1<int(keys.size()) ? keys[keyIndex_+1].t-dt : take_->snap(duration());
    double time=initialKey_.t+dx*g.span/g.plot.w;
    if (snap_ && !e.shift) {
      double nearest=6.*g.span/g.plot.w,target=time;
      auto test=[&](double point){
        if (std::abs(point-time)<nearest) { nearest=std::abs(point-time);target=point; }
      };
      if (take_->events) {
        auto& events=*take_->events;
        auto it=std::lower_bound(events.begin(),events.end(),time-nearest,[](const auto& p,double t){return p.t<t;});
        for (;it!=events.end() && it->t<=time+nearest;++it) if (screen::click(it->action)) test(it->t);
      }
      for (int a=0;a<screen::LaneCount;++a) {
        if (a==lane_) continue;
        auto& other=take_->edit.lanes[a];
        int i=screen::nearest(other,time);
        if (i>=0) test(other[i].t);
      }
      time=target;
    }
    k.t=take_->snap(std::clamp(time,begin,std::max(begin,end)));
    double v=g.value(lane_,g.y(lane_,initialKey_.v)+dy);
    double step=lane_==screen::Zoom || lane_==screen::PointerScale ? 100. : 1000.;
    k.v=std::clamp(std::round(v*step)/step,minimum(lane_),limit(lane_));
    k.manual=true;
    if (std::abs(k.t-pos_)>.000001) seek(k.t,true);
  } else if (drag_==Drag::In || drag_==Drag::Out) {
    bool in=drag_==Drag::In;
    double length=keys[keyIndex_+(in?-1:1)].t-k.t;
    auto box=g.row(lane_);
    double x=std::clamp((g.time(e.pos.x)-k.t)/length,.01,.49);
    double y=g.value(lane_,clampf(e.pos.y,box.y+1,box.b()-1))-k.v;
    if (in) {k.inX=x;k.inY=y;}
    else {k.outX=x;k.outY=y;}
    k.manual=true;
  }
  invalidate();
}
void ScreenPanel::graphUp(const Event& e) {
  if (before_) commit(e.cancelled);
  if (drag_==Drag::Key || drag_==Drag::Scrub) seek(e.cancelled ? initialTime_ : pos_);
  if (drag_==Drag::Range && e.cancelled) clearSelection();
  if (drag_==Drag::Pan && e.cancelled) from_=initialView_;
  drag_=Drag::None;
  keyIndex_=-1;
  invalidate();
}
}  // namespace app
