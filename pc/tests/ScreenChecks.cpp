// Opt-in integration test. Never selects the desktop, other windows or audio
// devices. --capture-own-window uses the native mouse inside the test card.
#include "screen/Recorder.h"
#include "media/MediaInfo.h"
#include "media/SoundReader.h"
#include "app/DemoScene.h"
#include "ui/Window.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace {
using namespace screen;
namespace fs=std::filesystem;
void check(bool passed,const char* why){if(!passed)throw std::runtime_error(why);}
// Check the jitter, click and zoom transitions in pixels on the delivery
// clock. Bounds and key counts alone cannot detect a one-frame camera jump.
void motionTests() {
  Take t;
  t.source={2560,1380}; t.fps=30; t.duration=6.;
  t.edit.settings.hold=3.;
  check(t.outputFps()==60 && t.output().w==1706 && t.output().h==920,"native 1.5x output");
  t.edit.settings.smoothOutput=false;
  check(t.outputFps()==30,"optional native cadence");
  t.edit.settings.smoothOutput=true;
  auto points=std::make_shared<Events>();
  t.events=points;
  LiveCamera guide;
  std::vector<Frame> live;
  for(int i=0;i<360;++i) {
    double time=i/60.;
    if (i<60) points->push_back({time,i%2 ? .41f : .42f,.47f});
    if (i==60 || i==61) points->push_back({time,.41f,.47f,i==60?Action::Left:Action::Up});
    if (i==173) points->push_back({time,.53f,.52f});
    if (i==180 || i==181) points->push_back({time,.61f,.65f,i==180?Action::Left:Action::Up});
    auto f=guide.update(t,time);
    if (i<60) check(f.z==1,"jitter must not zoom the live guide");
    live.push_back(f);
  }
  check(live[145].z>1.49 && live[245].x>.58,"live follow response");
  Key manual{1.24,1.5,Ease::Bezier,false};
  manual.t=t.snap(manual.t);manual.manual=true;
  insert(t.edit.lanes[Zoom],manual);
  for (int output:{0,4}) {
    t.edit.settings.output=output;
    t.generate();
    auto& zoom=t.edit.lanes[Zoom];
    check(zoom[nearest(zoom,manual.t)]==manual,"manual peak stays editable");
    auto size=t.output();
    if (output==4) check(size.w==2002 && size.h==1080 && t.limit()<1.28,"high detail limit");
    double worst=0,monitor=0;
    auto accel=[&](Frame a,Frame b,Frame c) {
      double x=(a.x+c.x-2*b.x)*size.w*b.z;
      double y=(a.y+c.y-2*b.y)*size.h*b.z;
      return std::hypot(x,y,(a.z+c.z-2*b.z)*size.w*.5/b.z);
    };
    for(int i=1;i<359;++i) {
      worst=std::max(worst,accel(t.at((i-1)/60.),t.at(i/60.),t.at((i+1)/60.)));
      monitor=std::max(monitor,accel(live[i-1],live[i],live[i+1]));
    }
    check(worst<3.5 && monitor<6,"bounded acceleration through clicks and zooms");
    check(t.at(2.55).x>t.at(2.).x && t.at(3.65).x>.57,"anticipate, travel and settle");
    auto saved=t.edit;
    t.generate();
    check(saved==t.edit,"automatic motion must be repeatable");
    std::printf("PASS %d x %d delivery, max acceleration %.2f px/frame^2, monitor %.2f\n",
                size.w,size.h,worst,monitor);
  }
}

void curveTests(const fs::path& dir){
  Take m;
  m.path=(dir/L"curve-test.mp4").wstring();
  m.source={3840,2160};m.duration=11;m.fps=60;
  m.events=std::make_shared<Events>(Events{
      {0,.51f,.3f},{1,.15f,.6f,Action::Left},{1.07,.15f,.6f,Action::Up},
      {1.21,.15f,.6f,Action::Double},{1.3,.15f,.6f,Action::Up},
      {1.5,.2f,.5f,Action::Wheel,-120},{1.8,.87f,.48f,Action::Drag},{2,.99f,.1f,Action::Up},
      {8,.14f,.88f,Action::Right},{8.2,.15f,.87f,Action::Up},{9,.5f,.5f,Action::Leave}});
  m.generate();
  check(m.limit()==2 && m.output().w==1920,"quality limit");
  check(m.at(.94).z>1,"lead in");
  check(m.at(1.22).z>1.43 && m.at(1.9).z>1.49 && m.at(6).z==1,"merged burst");
  check(m.cursor(1.24).ripple>=0 && m.cursor(9.2).alpha==0,"pointer visibility");
  check(m.at(2.5).x>.55,"follow drag");
  {
    Take full=m;
    full.events=std::make_shared<Events>(Events{{.9,.65f,.6f,Action::Left},{.96,.65f,.6f,Action::Up}});
    full.generate();
    for(double end:{1.,3.}) {
      auto cut=full;
      cut.duration=end;
      cut.generate();
      for(int i=0;i<int(end*cut.fps);++i)
        check(std::abs(cut.at(i/60.).z-full.at(i/60.).z)<.000001,"no forced acceleration at stop");
    }
  }
  for(int i=0;i<660;++i) {
    auto f=m.at(i/60.);
    check(f.z>=1 && f.z<=2 && f.x>=.5/f.z && f.y>=.5/f.z && f.y<=1-.5/f.z &&
          f.x<=1-.5/f.z,"camera bounds");
  }
  auto& curve=m.edit.lanes[Zoom];
  Key locked{1.6,1.12,Ease::Bezier,true,.2,.18,.4,-.04,true};
  insert(curve,locked,.001);
  auto tail=curve.back();
  m.generate(.5,4.5,true);
  check(curve[nearest(curve,1.6)]==locked && tail==curve.back(),"selective regenerate");
  check(saveEvents(m.path,*m.events)&&m.save(),"serialize screen take");
  Take copy;std::wstring error;
  check(copy.load(m.path,error)&&copy.edit==m.edit && copy.events->size()==m.events->size(),"keyframe round trip");
  check(copy.events->at(5).delta==-120,"signed wheel");
  copy.edit.settings.output=1;
  check(copy.at(1.21).z==1,"protect native resolution");
  copy.edit.settings.quality=false;
  check(copy.at(1.21).z>1.4,"explicit upscaling");
  Curve bez{{0,1,Ease::Bezier},{1,2,Ease::Bezier}};
  check(std::abs(evaluate(bez,.5,0)-1.5)<.0001,"Bezier center");
  bez[0].outY=.8;bez[1].inX=.47;
  check(evaluate(bez,.5,0)>1.75,"Bezier handle effect");
  Curve mixed{{0,1,Ease::Linear},{1,2,Ease::Bezier}};
  check(std::abs(evaluate(mixed,.25,0)-1.25)<.000001,"outgoing linear segment");
  for(auto ease:{Ease::Linear,Ease::Smooth,Ease::Bezier}) {
    for (int mask=0;mask<4;++mask) {
      Take split=m;
      auto& path=split.edit.lanes[Zoom];
      path={{0,1.2,ease,bool(mask&1),.3,0,.43,.29,true},
            {5,1.6,Ease::Bezier,bool(mask&2),.21,-.21,.33,.19,true},
            {10,1.4,Ease::Bezier,false,.31,-.08}};
      auto old=path;
      for (double t:{1.45,2.2,1./60,5-1./60}) {
        int i=split.pin(Zoom,t);
        check(i>=0 && std::abs(path[i].t-t)<1e-7 && (path[i].manual || i==1 || std::abs(t-5)<.02),
              "pin at current frame");
      }
      for(int f=0;f<660;++f)
        check(std::abs(evaluate(path,f/60.,1)-evaluate(old,f/60.,1))<.000001,
              "inserting a key must preserve the original motion");
      for (auto& k:old) if(k.locked) check(path[nearest(path,k.t)]==k,"preserve locked handles when pinning");
    }
    Take local=m;
    auto& lane=local.edit.lanes[Zoom];
    lane={{0,1.1,ease,true,.3,0,.48,.67,true},{5,1.75,ease,false,.16,-.06,.37,-.3,false},
          {10,1.2,Ease::Bezier,true,.3,.09,.23,0,true}};
    auto original=local;
    local.generate(1.7,7.3,true);
    check(lane.front()==original.edit.lanes[Zoom].front() &&
          lane.back()==original.edit.lanes[Zoom].back(),"no tampering with pinned tangents");
    for(int j=0;j<660;++j) {
      if(j>=102 && j<=438)continue;
      double t=j/60.;
      check(std::abs(local.value(Zoom,t)-original.value(Zoom,t))<.000001,
            "unchanged frames outside a partial regenerate");
    }
    const auto count=lane.size();
    local.generate(1.7,7.3,true);
    check(lane.size()==count,"local regeneration is idempotent");
  }
  Take pan=m;
  pan.edit.settings.zoom=1.95;
  auto sweep=std::make_shared<Events>();
  for (int i=0;i<=180;++i) {
    float f=std::clamp((i-55)/58.f,0.f,1.f);
    sweep->push_back({i/60.,.08f+f*.84f,.84f-1.65f*f*(1-f),i==0?Action::Left:i==1?Action::Up:Action::Move});
  }
  pan.events=sweep;
  pan.generate();
  for (auto& p:*sweep) {
    auto f=pan.at(p.t);
    check(std::abs(p.x-f.x)*f.z<.501 && std::abs(p.y-f.y)*f.z<.501,"keep rapid pointer sweep visible");
  }
  // A rapid corner-to-corner motion cannot stay inside a fixed 2x crop
  // without a whip pan. Ease the shot wider for the sweep, then recover.
  for (int rate:{30,60}) {
    Take fast;
    fast.fps=rate;fast.source={2560,1440};fast.duration=6;
    fast.edit.settings.zoom=2;
    fast.edit.settings.hold=3;
    auto path=std::make_shared<Events>();
    for (int i=0;i<6*rate;++i) {
      double t=double(i)/rate;
      double u=std::clamp((t-2)/.28,0.,1.);
      float p=float(u*u*(3-2*u));
      int tap=int(std::round(2.28*rate));
      auto action=i==rate || i==tap ? Action::Left : i==rate+1 || i==tap+1 ? Action::Up : Action::Move;
      path->push_back({t,.05f+.90f*p,.15f+.72f*p,action});
    }
    fast.events=path;fast.generate();
    for (auto& p:*path) {
      auto f=fast.at(p.t);
      check(std::abs(p.x-f.x)*f.z<.501 && std::abs(p.y-f.y)*f.z<.501,"extreme sweep leaves viewport");
    }
    check(fast.at(2.15).z<1.95 && fast.at(4.5).z>1.99,"temporary wide framing on extreme sweep");
    double peak=0;
    for(int i=1;i<360;++i) {
      auto a=fast.at((i-1)/60.), b=fast.at(i/60.);
      peak=std::max(peak,std::abs(b.x-a.x)*b.z*60.);
    }
    check(peak<2.3,"extreme sweep pan speed");
  }
  Take hour=m;
  hour.path=(dir/L"long-test.mp4").wstring();
  hour.duration=42004.01666666667;
  hour.edit.lanes[Zoom]={{42000,1},{42000.+1./60,1.5},{42000.+2./60,2}};
  check(saveEvents(hour.path,*hour.events)&&hour.save()&&copy.load(hour.path,error)&&copy.edit==hour.edit,"precise frame time");
  Preferences preset{m.edit.settings,60,true,5};
  auto prefs=(dir/L"screen-settings.json").wstring();
  check(preset.save(prefs),"write preference");
  Preferences prefsCopy;prefsCopy.load(prefs);
  check(preset==prefsCopy,"preference round trip");
  // An interrupted write or a missing primary must not discard a valid backup.
  auto backupEdit=m.edit;
  m.edit.settings.color=3;
  check(m.save(),"create backup");
  std::ofstream(fs::path(sidecar(m.path)),std::ios::binary|std::ios::trunc)<<"{";
  check(copy.load(m.path,error) && !error.empty() && copy.edit==backupEdit,"restore damaged edit from backup");
  check(copy.save() && copy.load(m.path,error) && error.empty(),"persist recovered curves");
  std::ofstream(fs::path(m.path+L".mouse"),std::ios::binary|std::ios::trunc)<<"WCMOUSE1!";
  check(!copy.load(m.path,error) && !error.empty(),"refuse malformed mouse log");
  std::puts("PASS camera, cursor, bounds, local regeneration, Bezier handles, long recording persistence");
}

// Exercise the same GPU copy, crop and downsample path used for monitors,
// without selecting a real display or exposing an unrelated desktop.
void textureTest() {
  constexpr int width=1600,height=900;
  constexpr uint32_t tl=0xffcc0000,tr=0xff00bb00,bl=0xff0000aa,br=0xffccdd55;
  Source m;
  m.kind=Kind::Display;
  m.bounds={-width,-189,0,height-189};
  check(m.size().w==width && m.size().h==height,"negative monitor origin");
  m.kind=Kind::Region;
  m.region={380,202,1021,563};
  auto crop=m.size();
  check(crop.w==640 && crop.h==360,"even local crop");
  Texture gpu;
  std::vector<uint32_t> pixels(width*height,0xff111111);
  for(int y=0;y<crop.h;++y)for(int x=0;x<crop.w;++x)
    pixels[(y+m.region.top)*width+x+m.region.left]=y<180?(x<320?tl:tr):(x<320?bl:br);
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width=width;
  desc.Height=height;
  desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
  desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA data{pixels.data(),width*4,0};
  ComPtr<ID3D11Texture2D> input;
  check(SUCCEEDED(gpu.device->CreateTexture2D(&desc,&data,&input)),"fixture GPU texture");
  gpu.allocate({width,height});
  gpu.copy(input.Get(),0,0);
  auto full=gpu.preview();
  check(full->original.w==width && full->original.h==height &&
        full->size.w==1100 && full->size.h==618,"bounded preview with full-resolution original");
  for(int y:{246,485}) for(int x:{518,905}) {
    auto idx=size_t(y*full->size.h/height)*full->size.w+x*full->size.w/width;
    auto expect=pixels[y*width+x];
    for(int i=0;i<3;++i)check(std::abs(int(full->pixels[idx*4+i])-int((expect>>(i*8))&255))<4,"display colors");
  }
  gpu.allocate(crop);
  gpu.copy(input.Get(),m.region.left,m.region.top);
  auto result=gpu.preview();
  check(result->size.w==640 && result->size.h==360,"unscaled crop");
  for(int y=0;y<crop.h;++y)
    check(!std::memcmp(&result->pixels[y*crop.w*4],&pixels[(y+m.region.top)*width+m.region.left],crop.w*4),
          "exact crop and no surrounding pixels");
  for(int x:{-1,width-crop.w+1}) {
    bool failed=false;
    try{gpu.copy(input.Get(),x,0);}catch(const Failure&){failed=true;}
    check(failed,"refuse invalid crop");
  }
  std::puts("PASS D3D monitor, exact 640 x 360 crop, downsample colors, negative origin and bounds");
}

// Exercise audio tracks without opening any endpoint. Two disjoint pulses
// allow checking the selected mix as well as isolated AAC tracks after muxing.
void codecTest(const fs::path& dir,bool hevc) {
  Take t;
  t.path=(dir/(hevc ? L"多音轨-HEVC.mp4" : L"多音轨-AVC.mp4")).wstring();
  t.source={640,360};
  // Exercise native 24 Hz and the 30 -> 60 Hz motion compositor, including
  // the original sample clock and mixed audio in both cases.
  t.fps=hevc ? 24 : 30;
  t.duration=30./t.fps;
  t.system=t.mic=true;
  Writer writer;
  writer.open(t.path,t.source,t.fps,hevc,{"Mix","System","Microphone"});
  std::printf("encoder: %s\n",ui::narrow(writer.codec()).c_str());
  std::vector<uint32_t> frame(640*360,0xff325477);
  int sample=0;
  const int total=30*48000/t.fps;
  for(int k=0;k<30;++k) {
    if(k%2==0) {
      for(int y=0;y<360;++y) for(int x=0;x<640;++x)
        frame[y*640+x]=x<20*k ? 0xff6e99ac : 0xff325477;
      writer.bgra(reinterpret_cast<uint8_t*>(frame.data()),640*4);
    } else writer.repeat();
    while(sample+1024<=(k+1)*(48000/t.fps) || (k==29 && sample<total)) {
      int n=std::min(1024,total-sample);
      float mix[1024]{},a[1024]{},b[1024]{};
      for(int i=0;i<n;++i) {
        int q=sample+i;
        if(q>9600 && q<14400) a[i]=float(.20*std::sin(.24*q));
        if(q>38400 && q<43200) b[i]=float(.23*std::sin(.13*q));
        mix[i]=.70f*a[i]+.85f*b[i];
      }
      writer.audio(0,mix,mix,n);
      writer.audio(1,a,a,n);
      writer.audio(2,b,b,n);
      sample+=n;
    }
  }
  writer.finish();
  auto info=media::probe(t.path,true);
  check(info.ok && info.frameCount()==30 && info.pcAudio>0,"sample track metadata");
  auto verify=[&](const std::wstring& path,int index,int mask){
    media::SoundReader decoder({{path,index,0,0,total,1}});
    std::vector<float> l(total),r(total);
    check(decoder.read(l.data(),r.data(),total)==total,"track length");
    auto energy=[&](int from){double sum=0;for(int k=from;k<from+3000;++k)sum+=l[k]*l[k];return sum/3000;};
    auto ea=energy(10240),eb=energy(39000);
    check(((mask&1)?ea>.003:ea<.00001) && ((mask&2)?eb>.003:eb<.00001),"audio stream selection");
  };
  verify(t.path,1,3);
  verify(t.path,2,1);
  verify(t.path,3,2);
  t.events=std::make_shared<Events>(Events{{.25,.5f,.35f,Action::Left}});
  t.generate();
  Render job;
  job.run(t,(dir/(hevc ? L"混音-HEVC.mp4":L"混音-AVC.mp4")).wstring());
  if(!job.error.empty())std::printf("render: %s\n",ui::narrow(job.error).c_str());
  check(!job.result.empty(),"mix render output");
  auto delivered=media::probe(job.result,true);
  check(delivered.ok && delivered.frameCount()==30*(t.outputFps()/t.fps) &&
        std::abs(delivered.duration-t.duration)<.001,"motion cadence and duration");
  verify(job.result,1,3);
  std::puts("PASS synthetic system/mic tracks, mix, AAC timing and H.264 delivery");
}

// A self-contained Direct2D illustration with actual clickable controls.
class Card final:public ui::Widget {
 public:
  double start=ui::nowSeconds();
  unsigned paints=0;
  int clicks=0;
  void paint(ui::Canvas& c)override{
    using namespace ui;
    double t=std::max(0.,ui::nowSeconds()-start);
    ++paints;
    auto b=bounds();
    app::drawDemoScene(c,b,clicks%3,t*4);
    c.fillLinear(b,0,{0,b.b()*.55f},{0,b.b()},{{0,kTransparent},{1,Color::rgb(0x061924,.88f)}});
    float m=b.w*.057f;
    c.fillRound({m,m*.65f,190,30},6,Color::rgb(0x111820,.72f));
    c.fillCircle({m+15,m*.65f+15},4,Color::rgb(0xff7550));
    c.text(L"WIRELESSCAM   /   LIVE",{m+28,m*.65f,164,30},Font{12,600},kWhite);
    c.text(L"海岸日记",{m,b.h*.62f,b.w*.55f,b.h*.125f},Font{b.h*.085f,600},kWhite);
    c.text(L"COASTAL LIGHT     /     36° 27′ N",{m+4,b.h*.76f,b.w*.5f,32},Font{15,600},kWhite);
    for(int j=0;j<2;++j) {
      Rect button{b.w*(j?.707f:.055f),b.h*.844f,b.w*.233f,b.h*.083f};
      c.fillRound(button,6,j?Color::rgb(0xf26b46):Color::rgb(0x14242e,.95f));
      c.strokeRound(button,6,kWhite.withAlpha(.3f));
      c.text(j?L"切换光线   →":L"查看下一张   →",button,Font{b.h*.03f,600},kWhite,Align::Center);
    }
    c.fillRound({m,b.h*.96f,(b.w-2*m)*float(std::fmod(t,8.)/8),3},1,Color::rgb(0xff895f));
    c.text(fmt(L"%05.2f   /   %02d",t,clicks),{b.w-m-128,m*.65f,128,30},Font{15,600,true},kWhite,Align::End);
    animate();
  }
  bool onMouseDown(const ui::MouseEvent& e)override {
    if(e.button==0){++clicks;invalidate();}
    return true;
  }
};
struct MouseGuard{
  POINT orig{},last{};
  bool touched=false;
  MouseGuard(){GetCursorPos(&orig);}
  ~MouseGuard(){
    POINT p{};
    if(touched&&GetCursorPos(&p)&&p.x==last.x&&p.y==last.y)SetCursorPos(orig.x,orig.y);
  }
  bool move(HWND h,double x,double y,bool press) {
    RECT r{};GetClientRect(h,&r);
    POINT at{LONG(x*r.right),LONG(y*r.bottom)},p{};
    if(!ClientToScreen(h,&at) || !GetCursorPos(&p)){std::puts("cursor unavailable");return false;}
    if(WindowFromPoint(at)!=h){std::printf("fixture obscured or outside, visible=%d iconic=%d target %ld x %ld\n",IsWindowVisible(h),IsIconic(h),r.right,r.bottom);return false;}
    if(touched&&(p.x!=last.x || p.y!=last.y)){std::puts("pointer controlled externally");return false;}
    if(!SetCursorPos(at.x,at.y)){std::puts("test cursor unavailable");return false;}
    last=at;touched=true;
    if(press) {
      if(!GetCursorPos(&p)||p.x!=at.x||p.y!=at.y||WindowFromPoint(p)!=h)return false;
      INPUT pair[2]{};
      pair[0].type=pair[1].type=INPUT_MOUSE;
      pair[0].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;pair[1].mi.dwFlags=MOUSEEVENTF_LEFTUP;
      if(SendInput(2,pair,sizeof(INPUT))!=2)return false;
    }
    return true;
  }
};
int runWindow(const fs::path& dir,bool fixture,int rate,bool background) {
  auto& app=ui::App::get();
  ui::Window::Options opt;
  opt.title=L"WirelessCam 录屏测试画布";
  if (fixture) opt.title+=L"  "+dir.filename().wstring();
  opt.width=1280; opt.height=720;opt.minWidth=240;opt.minHeight=160;
  ui::Window w(opt);
  auto card=std::make_unique<Card>();
  auto canvas=card.get();
  w.setRoot(std::move(card));
  HWND hwnd=w.hwnd();
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&mi);
  auto r=mi.rcWork;
  int width=std::min(1536,int(std::min(r.right-r.left-20,(r.bottom-r.top-80)*16/9)))/32*32;
  int height=width*9/16;
  if(background) SetWindowLongPtrW(hwnd,GWL_EXSTYLE,WS_EX_NOACTIVATE|WS_EX_TRANSPARENT);
  else w.show();
  SetWindowLongPtrW(hwnd,GWL_STYLE,WS_POPUP|WS_VISIBLE);
  SetWindowPos(hwnd,background?HWND_BOTTOM:HWND_TOPMOST,(r.left+r.right-width)/2,(r.top+r.bottom-height)/2,width,height,
               SWP_FRAMECHANGED|SWP_SHOWWINDOW|(background?SWP_NOACTIVATE:0));
  UpdateWindow(hwnd);
  if(fixture){
    // A second process drives the real app UI. Only this fixture ever moves
    // the mouse, and only when explicitly armed inside a new test directory.
    std::ofstream(dir/L"ready")<<"fixture";
    auto trigger=dir/L"drive-mouse";
    double start=-1;
    bool first=false,second=false,done=false;
    std::unique_ptr<MouseGuard> input;
    auto watch=app.setTimer(.05,[&]{
      if(fs::exists(dir/L"close"))return app.quit();
      if(!background && start<0 && fs::exists(trigger)){
        start=ui::nowSeconds();
        input=std::make_unique<MouseGuard>();
      }
    },true);
    auto drive=app.setTimer(1./90,[&]{
      if(!input || done || background)return;
      double t=ui::nowSeconds()-start;
      if(t>=6.8){
        done=true;
        input.reset();
        std::ofstream(dir/L"completed")<<canvas->clicks;
        return;
      }
      double f=std::clamp((t-1.9)/1.5,0.,1.);
      f=f*f*(3-2*f);
      bool press=false;
      if(t>.8 && !first)press=first=true;
      else if(t>3.6 && !second)press=second=true;
      if(!input->move(hwnd,.172+f*.65,.884-.38*4*f*(1-f),press)){
        done=true;input.reset();
        std::ofstream(dir/L"interrupted")<<"mouse moved";
      }
    },true);
    app.setTimer(100,[&]{app.quit();});
    int rc=app.run();
    std::printf("test card: %u paints, %.2f paints/sec\n",canvas->paints,canvas->paints/(ui::nowSeconds()-canvas->start));
    app.cancelTimer(watch);
    app.cancelTimer(drive);
    return rc;
  }
  MouseGuard pointer;
  auto before=ui::nowSeconds();
  std::unique_ptr<Recorder> rec;
  bool first=false,second=false,interrupted=false;
  double origin=-1;
  std::shared_ptr<Take> result;
  auto id=app.setTimer(1./90,[&]{
    double wall=ui::nowSeconds()-before;
    if(!rec && wall>.6){
      GetWindowRect(hwnd,&r);
      Request request;
      request.source={Kind::Window,opt.title,hwnd,GetCurrentProcessId(),nullptr,r};
      request.path=uniqueVideo(dir.wstring(),false);
      request.fps=rate;
      request.settings.onMove=true;
      request.settings.halo=true;
      request.settings.zoom=1.6;
      request.settings.idle=1.65;
      request.settings.hold=1.65;
      request.settings.clickGain=.35;
      rec=std::make_unique<Recorder>(request);
    }
    if(!rec)return;
    if(rec->finished()) {
      result=rec->recorded;
      if(!rec->error.empty())std::printf("capture: %s\n",ui::narrow(rec->error).c_str());
      std::printf("fixture clicks %d\n",canvas->clicks);
      return app.quit(result&&!interrupted?0:7);
    }
    if(wall>20){rec->stop();interrupted=true;return;}
    auto sample=rec->snapshot();
    if(!sample.active||interrupted)return;
    if(origin<0)origin=ui::nowSeconds()-sample.elapsed;
    double t=ui::nowSeconds()-origin;
    if(t>=7.9) {rec->stop();return;}
    double f=std::clamp((t-2.25)/1.55,0.,1.);
    f=f*f*(3-2*f);
    bool hit=false;
    if(t>.9&&!first){hit=first=true;}
    else if(t>4.1&&!second){hit=second=true;}
    if(!pointer.move(hwnd,.172+f*.65,.884-.38*4*f*(1-f),hit)){
      std::puts("Pointer moved by another app or the window was obscured. Stopping the test.");
      interrupted=true;rec->stop();
    }
  },true);
  int rc=app.run();
  app.cancelTimer(id);
  ShowWindow(hwnd,SW_HIDE);
  rec.reset();
  if(rc||!result)return rc?rc:7;
  auto raw=media::probe(result->path,false);
  int clicks=0;
  for(auto& ev:*result->events)if(screen::click(ev.action))++clicks;
  std::printf("WGC %d x %d, %d frames, %.3f s, %zu cursor events, %d clicks, %zu zoom knots\n",
      raw.width,raw.height,raw.frameCount(),raw.duration,result->events->size(),clicks,result->edit.lanes[Zoom].size());
  check(raw.ok && raw.duration>7 && raw.frameCount()==std::llround(result->duration*rate),"raw frame count");
  check(clicks==2 && result->events->size()>=12,"real mouse events");
  check(result->at(1.6).x<.48 && result->at(4.75).x>.52,"follow both real clicks");
  Take copy;
  std::wstring error;
  check(copy.load(result->path,error)&&copy.edit==result->edit,"actual screen take reload");
  Render renderer;
  renderer.run(copy,(dir/L"自动运镜.mp4").wstring());
  if(!renderer.error.empty())std::printf("%s\n",ui::narrow(renderer.error).c_str());
  check(!renderer.result.empty(),"render");
  auto video=media::probe(renderer.result,true);
  std::printf("render %d x %d, %d frames, %.3f s, AAC track %d\n",video.width,video.height,
              video.frameCount(),video.duration,video.pcAudio);
  check(video.ok && video.frameCount()==raw.frameCount()*(copy.outputFps()/copy.fps) && video.width==copy.output().w && video.pcAudio>=0,
        "render timing, crop and click audio");
  std::puts("PASS actual Windows Graphics Capture, input, project reload and render");
  return 0;
}
}
int wmain(int argc,wchar_t** argv) {
  if(argc<2 || argc>4)return 2;
  try {
    auto folder=fs::absolute(argv[1]);
    if(!fs::create_directories(folder))throw std::runtime_error("Use a new test folder.");
    if(argc==4 && (std::wstring(argv[2])==L"--motion" || std::wstring(argv[2])==L"--smooth")) {
      // Re-plan an existing take read-only, writing the result to the fresh test directory.
      Take t;
      std::wstring error;
      check(t.load(fs::absolute(argv[3]).wstring(),error) && t.events && !t.events->empty(),"load take");
      t.generate();
      auto analysis=t;
      analysis.path=(folder/L"camera.mp4").wstring();
      check(saveEvents(analysis.path,*t.events)&&analysis.save(),"save motion analysis");
      if(std::wstring(argv[2])==L"--smooth") {
        Render render;
        render.run(t,(folder/L"glide.mp4").wstring());
        if(!render.error.empty())std::printf("%s\n",ui::narrow(render.error).c_str());
        check(!render.result.empty(),"render take");
      }
      return 0;
    }
    motionTests();
    curveTests(folder);
    if(argc==2)return 0;
    if(std::wstring(argv[2])==L"--codecs") {
      textureTest();
      codecTest(folder,false);
      if(argc==4 && std::wstring(argv[3])==L"--hevc")codecTest(folder,true);
      return 0;
    }
    bool background=std::wstring(argv[2])==L"--fixture-background";
    bool fixture=background || std::wstring(argv[2])==L"--fixture";
    if(!fixture && std::wstring(argv[2])!=L"--capture-own-window")return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    std::wstring err;
    if(!ui::Graphics::get().init(&err))return 3;
    int result=runWindow(folder,fixture,argc==4&&std::wstring(argv[3])==L"60"?60:30,background);
    ui::Graphics::get().shutdown();
    CoUninitialize();
    return result;
  } catch(const screen::Failure& e) {std::printf("FAIL %s\n",ui::narrow(e.message).c_str()); return 1;}
    catch(const std::exception& e) {std::printf("FAIL %s\n",e.what()); return 1;}
}
