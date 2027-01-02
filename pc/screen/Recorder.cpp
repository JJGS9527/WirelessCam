#include "screen/Recorder.h"
#include "screen/Sound.h"
#include "ui/Base.h"
#include <windows.h>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#pragma warning(push,0)
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#pragma warning(pop)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <utility>

namespace screen {
namespace {
using namespace winrt::Windows::Graphics;
using namespace winrt::Windows::Graphics::Capture;
using Direct3D = winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
using Access = ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
using ui::nowSeconds;

RECT area(HWND w) {
  RECT r{};
  if(FAILED(DwmGetWindowAttribute(w,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof r))) GetWindowRect(w,&r);
  return r;
}
bool usable(HWND hwnd) {
  DWORD hidden=0;
  return IsWindowVisible(hwnd) && !IsIconic(hwnd) &&
      (FAILED(DwmGetWindowAttribute(hwnd,DWMWA_CLOAKED,&hidden,sizeof hidden)) || !hidden);
}
BOOL CALLBACK findWindow(HWND hwnd,LPARAM param) {
  DWORD pid=0;
  GetWindowThreadProcessId(hwnd,&pid);
  if(!pid || pid==GetCurrentProcessId() || hwnd==GetShellWindow() || !usable(hwnd) ||
      (GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOOLWINDOW))return TRUE;
  auto r=area(hwnd);
  if(r.right-r.left<64 || r.bottom-r.top<64)return TRUE;
  wchar_t name[384]{};
  if(!GetWindowTextW(hwnd,name,384))return TRUE;
  reinterpret_cast<std::vector<Source>*>(param)->push_back({Kind::Window,name,hwnd,pid,nullptr,r});
  return TRUE;
}
BOOL CALLBACK findMonitor(HMONITOR monitor,HDC,LPRECT,LPARAM param) {
  MONITORINFO mi{sizeof mi};
  if(!GetMonitorInfoW(monitor,&mi))return TRUE;
  auto r=mi.rcMonitor;
  auto& list=*reinterpret_cast<std::vector<Source>*>(param);
  auto label=ui::fmt(L"显示器 %d    %d × %d%s",int(list.size()+1),r.right-r.left,r.bottom-r.top,
                     (mi.dwFlags&MONITORINFOF_PRIMARY)?L"   主屏":L"");
  list.push_back({Kind::Display,label,nullptr,0,monitor,r,{0,0,r.right-r.left,r.bottom-r.top}});
  return TRUE;
}

struct Apartment {
  Apartment(){winrt::init_apartment(winrt::apartment_type::multi_threaded);}
  ~Apartment(){winrt::uninit_apartment();}
};
// On recent Windows builds, opt out of throttling capture to a lower rate.
// Builds with an older SDK, and machines without this interface, keep the
// platform's default. A 30 Hz preview does not need a high-rate session.
template<class Session>
void requestRefreshes(const Session& session) {
  using Interval=winrt::Windows::Foundation::TimeSpan;
  if constexpr(requires {session.MinUpdateInterval(Interval{});}) {
    try{session.MinUpdateInterval(Interval{});}catch(const winrt::hresult_error&){}
  }
}
class Grabber {
 public:
  Grabber(Texture& gpu,const Source& src,int fps) {
    if(!src.current()) throw Failure{L"录制源不可用，请恢复窗口后重新选择。"};
    if(!GraphicsCaptureSession::IsSupported()) throw Failure{L"此设备未提供 Windows 图形捕获。"};
    auto interop=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
    auto iid=winrt::guid_of<GraphicsCaptureItem>();
    if(src.window) winrt::check_hresult(interop->CreateForWindow(src.window,iid,winrt::put_abi(item_)));
    else winrt::check_hresult(interop->CreateForMonitor(src.monitor,iid,winrt::put_abi(item_)));
    ComPtr<IDXGIDevice> dx;
    winrt::check_hresult(gpu.device.As(&dx));
    winrt::com_ptr<::IInspectable> inspectable;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dx.Get(),inspectable.put()));
    direct_=inspectable.as<Direct3D>();
    auto size=item_.Size();
    original={size.Width,size.Height};
    int w=size.Width&~1,h=size.Height&~1;
    if(src.kind==Kind::Region) {
      x=src.region.left; y=src.region.top;
      w=src.size().w; h=src.size().h;
      if(x<0 || y<0 || x+w>size.Width || y+h>size.Height)throw Failure{L"区域超出屏幕范围，请重新选择。"};
    }
    if(w<32||h<32) throw Failure{L"请选取至少 32 × 32 的录制区域。"};
    dimensions={w,h};
    gpu.allocate(dimensions);
    pool_=Direct3D11CaptureFramePool::CreateFreeThreaded(direct_,
      winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,3,size);
    session_=pool_.CreateCaptureSession(item_);
    // Keep the system capture indicator. Only the pointer is separate so
    // its appearance and visibility can be edited after recording.
    try{session_.IsCursorCaptureEnabled(false);}
    catch(const winrt::hresult_no_interface&){
      throw Failure{L"此版本的 Windows 不支持单独捕获鼠标，请先更新系统。"};
    }
    if(fps>=60)requestRefreshes(session_);
    session_.StartCapture();
  }
  ~Grabber(){close();}
  void close() {
    try{if(session_)session_.Close();}catch(...){}
    try{if(pool_)pool_.Close();}catch(...){}
    session_=nullptr;
    pool_=nullptr;
  }
  bool update(Texture& gpu, int fps=0) {
    auto frame=pool_.TryGetNextFrame();
    if(!frame)return false;
    for(int i=0;i<3;++i) {
      // WGC sometimes delivers two adjacent refreshes together. Keep the
      // second one queued for the next slot instead of immediately dropping
      // the first. Drain stale frames on faster monitors to bound latency.
      if(fps>=60) {
        double age=nowSeconds()-frame.SystemRelativeTime().count()*1e-7;
        if(age>=0 && age<.034)break;
      }
      auto fresh=pool_.TryGetNextFrame();
      if(!fresh)break;
      ++skipped;
      frame.Close();
      frame=std::move(fresh);
    }
    auto dim=frame.ContentSize();
    if(dim.Width!=original.w || dim.Height!=original.h)
      throw Failure{L"来源尺寸变化，录制已结束。请重新选择窗口。"};
    auto access=frame.Surface().as<Access>();
    ComPtr<ID3D11Texture2D> picture;
    winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(&picture)));
    gpu.copy(picture.Get(),x,y);
    frame.Close();
    return true;
  }
  Size dimensions{},original{};
  int64_t skipped=0;
  int x=0,y=0;
 private:
  Direct3D direct_{nullptr};
  GraphicsCaptureItem item_{nullptr};
  Direct3D11CaptureFramePool pool_{nullptr};
  GraphicsCaptureSession session_{nullptr};
};

Sample location(const Source& source,const Grabber& cap,double t,HWND controls) {
  CURSORINFO info{sizeof info};
  Sample outside{t,.5f,.5f,Action::Leave};
  if(!GetCursorInfo(&info) || !(info.flags&CURSOR_SHOWING))return outside;
  POINT pt=info.ptScreenPos;
  auto hit=GetAncestor(WindowFromPoint(pt),GA_ROOT);
  if(controls && hit==controls)return outside;
  RECT bounds=source.bounds;
  if(source.window) {
    if(hit!=source.window)return outside;
    bounds=area(source.window);
  }
  // Never keep coordinates outside the selected surface.
  double x=double(pt.x-bounds.left)*cap.original.w/std::max(1L,bounds.right-bounds.left)-cap.x;
  double y=double(pt.y-bounds.top)*cap.original.h/std::max(1L,bounds.bottom-bounds.top)-cap.y;
  if(x<0 || x>=cap.dimensions.w || y<0 || y>=cap.dimensions.h)return outside;
  return {t,static_cast<float>(x/cap.dimensions.w),static_cast<float>(y/cap.dimensions.h)};
}

// The visible stop control and raw mouse registration share the lifetime of
// a recording. No input registration or audio device exists in preview mode.
class Indicator {
 public:
  Indicator(const Source& source,const Grabber& grab,Events& events,std::atomic<bool>& stop)
      :source_(source),grab_(grab),events_(events),stop_(stop) {}
  void open() {
    auto instance=GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc=proc;
    cls.hInstance=instance;
    cls.lpszClassName=L"WirelessCam.ScreenStop";
    cls.hCursor=LoadCursorW(nullptr,IDC_HAND);
    if(!RegisterClassW(&cls) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)throw Failure{L"无法启动录屏指示器。"};
    MONITORINFO mi{sizeof mi};
    auto monitor=source_.window?MonitorFromWindow(source_.window,MONITOR_DEFAULTTONEAREST):source_.monitor;
    GetMonitorInfoW(monitor,&mi);
    auto r=mi.rcWork;
    int x=r.right-268,y=r.top+12;
    if(source_.kind==Kind::Region && source_.region.top<56 && source_.region.right>r.right-r.left-268)
      y=r.bottom-46;
    handle=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOPMOST|WS_EX_TOOLWINDOW,cls.lpszClassName,
                  L"无线相机 · 停止录屏",WS_POPUP,x,y,256,35,nullptr,nullptr,instance,this);
    if(!handle)throw Failure{L"无法创建录屏停止按钮。"};
    SetWindowDisplayAffinity(handle,WDA_EXCLUDEFROMCAPTURE);
    hotkey=RegisterHotKey(handle,17,MOD_ALT|MOD_CONTROL|MOD_NOREPEAT,VK_F9)!=FALSE;
    RAWINPUTDEVICE mouse{1,2,RIDEV_INPUTSINK,handle};
    if(!RegisterRawInputDevices(&mouse,1,sizeof mouse))throw Failure{L"无法接收录制区域的鼠标事件。"};
    registered_=true;
    ShowWindow(handle,SW_SHOWNOACTIVATE);
    UpdateWindow(handle);
  }
  ~Indicator(){
    if(registered_){
      RAWINPUTDEVICE device{1,2,RIDEV_REMOVE,nullptr};
      RegisterRawInputDevices(&device,1,sizeof device);
    }
    if(hotkey)UnregisterHotKey(handle,17);
    if(handle)DestroyWindow(handle);
  }
  void sample(double t,USHORT flags=0,SHORT delta=0) {
    auto p=location(source_,grab_,t,handle);
    if(p.action==Action::Leave){
      if(current.action!=Action::Leave)events_.push_back(p);
      current=p;
      down_=false;
      return;
    }
    if(flags&(RI_MOUSE_LEFT_BUTTON_DOWN|RI_MOUSE_RIGHT_BUTTON_DOWN|RI_MOUSE_MIDDLE_BUTTON_DOWN)) {
      down_=true;
      p.action=(flags&RI_MOUSE_RIGHT_BUTTON_DOWN)?Action::Right:
               (flags&RI_MOUSE_MIDDLE_BUTTON_DOWN)?Action::Middle:Action::Left;
      if(p.action==Action::Left && previous_.action==Action::Left &&
         t-previous_.t<GetDoubleClickTime()*.001 &&
         std::abs(p.x-previous_.x)*grab_.dimensions.w<6 && std::abs(p.y-previous_.y)*grab_.dimensions.h<6)
        p.action=Action::Double;
      previous_=p;
    } else if(flags&(RI_MOUSE_LEFT_BUTTON_UP|RI_MOUSE_RIGHT_BUTTON_UP|RI_MOUSE_MIDDLE_BUTTON_UP)) {
      p.action=Action::Up; down_=false;
    } else if(flags&(RI_MOUSE_WHEEL|RI_MOUSE_HWHEEL)) {
      p.action=Action::Wheel;p.delta=delta;
    } else {
      if(current.action!=Action::Leave && p.x==current.x && p.y==current.y)return;
      if(down_)p.action=Action::Drag;
    }
    current=p;
    events_.push_back(p);
  }
  void tick(double t) {
    if(int(t)!=elapsed_){
      elapsed_=int(t); InvalidateRect(handle,nullptr,FALSE);
    }
    if(t-last_>=1./120 || last_<0){sample(t);last_=t;}
    if(events_.size()>7'900'000 || t>=86399) throw Failure{L"录屏达到单个片段上限。"};
  }
  double start=0;
  Sample current{0,.5f,.5f,Action::Leave};
  bool hotkey=false;
  HWND handle=nullptr;
 private:
  static LRESULT CALLBACK proc(HWND h,UINT msg,WPARAM wp,LPARAM lp) {
    auto self=reinterpret_cast<Indicator*>(GetWindowLongPtrW(h,GWLP_USERDATA));
    if(msg==WM_NCCREATE) {
      self=static_cast<Indicator*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
      SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
    }
    if(!self)return DefWindowProcW(h,msg,wp,lp);
    if(msg==WM_LBUTTONUP || msg==WM_CLOSE || msg==WM_HOTKEY) {self->stop_=true;return 0;}
    if(msg==WM_INPUT && self->start>0) {
      RAWINPUT raw{};UINT n=sizeof raw;
      if(GetRawInputData(reinterpret_cast<HRAWINPUT>(lp),RID_INPUT,&raw,&n,sizeof(RAWINPUTHEADER))==sizeof raw &&
         raw.header.dwType==RIM_TYPEMOUSE && raw.data.mouse.usButtonFlags) {
        try {self->sample(nowSeconds()-self->start,raw.data.mouse.usButtonFlags,
                  static_cast<SHORT>(raw.data.mouse.usButtonData));} catch (...) {self->stop_=true;}
      }
    }
    if(msg==WM_PAINT) {
      PAINTSTRUCT ps{};
      auto dc=BeginPaint(h,&ps);
      RECT r{};GetClientRect(h,&r);
      auto bg=CreateSolidBrush(RGB(43,44,47));
      FillRect(dc,&r,bg);DeleteObject(bg);
      SetBkMode(dc,TRANSPARENT);
      auto red=CreateSolidBrush(RGB(247,76,66));RECT dot{11,11,24,24};
      FillRect(dc,&dot,red);DeleteObject(red);
      SetTextColor(dc,RGB(250,250,250));
      r.left=33;
      int time=std::max(0,self->elapsed_);
      auto line=ui::fmt(L"%02d:%02d   停止录屏   %s",time/60,time%60,self->hotkey?L"Ctrl+Alt+F9":L"");
      auto old=SelectObject(dc,GetStockObject(DEFAULT_GUI_FONT));
      DrawTextW(dc,line.c_str(),-1,&r,DT_VCENTER|DT_SINGLELINE|DT_LEFT);
      SelectObject(dc,old);
      EndPaint(h,&ps);return 0;
    }
    return DefWindowProcW(h,msg,wp,lp);
  }
  const Source& source_;
  const Grabber& grab_;
  Events& events_;
  std::atomic<bool>& stop_;
  Sample previous_{};
  bool registered_=false,down_=false;
  double last_=-1;
  int elapsed_=-1;
};

// A normal Windows message wait may round a 1 ms timeout up to a whole
// scheduler tick. Use a per-recording high-resolution timer, so that we can
// wake on both a frame deadline and incoming input without a spin loop or a
// global change to timer resolution.
class FrameClock {
 public:
  FrameClock() : timer_(CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                               TIMER_MODIFY_STATE|SYNCHRONIZE)) {}
  ~FrameClock(){if(timer_)CloseHandle(timer_);}
  void wait(double until) {
    auto delay=std::min(until-nowSeconds(),.005);
    if(delay<=0)return;
    LARGE_INTEGER due{};
    due.QuadPart=-std::max<int64_t>(1,std::llround(delay*1e7));
    if(timer_ && SetWaitableTimerEx(timer_,&due,0,nullptr,nullptr,nullptr,0)) {
      MsgWaitForMultipleObjectsEx(1,&timer_,50,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
    } else {
      MsgWaitForMultipleObjectsEx(0,nullptr,DWORD(std::ceil(delay*1000)),QS_ALLINPUT,MWMO_INPUTAVAILABLE);
    }
  }
 private:
  HANDLE timer_=nullptr;
};

class Mixer {
 public:
  Mixer(bool system,bool mic):system_(system),mic_(mic) {
    if(system) speakers_.open(true);
    if(mic) voice_.open(false);
  }
  void start(double t) {
    if(system_)speakers_.start(t);
    if(mic_)voice_.start(t);
  }
  void poll() {
    if(system_) systemPeak=std::max(systemPeak*.975f,speakers_.poll());
    if(mic_) micPeak=std::max(micPeak*.975f,voice_.poll());
  }
  void feed(Writer& video,int rate,bool final=false) {
    if(!system_&&!mic_)return;
    // Allow for the normal WASAPI endpoint delay. Missing loopback buffers
    // (e.g. while the PC is silent) become timed silence, never stale audio.
    auto total=std::llround(48000.*video.frames()/rate)-(final?0:4800);
    while(samples_<total) {
      int count=int(std::min<int64_t>(1024,total-samples_));
      if(count<1024&&!final)break;
      Stereo a{},b{};
      if(system_)speakers_.read(a,count);
      if(mic_)voice_.read(b,count);
      if(system_ && mic_) {
        video.audio(1,a.l,a.r,count);
        video.audio(2,b.l,b.r,count);
        for(int i=0;i<count;++i){
          a.l[i]=std::clamp(a.l[i]*.7f+b.l[i]*.85f,-1.f,1.f);
          a.r[i]=std::clamp(a.r[i]*.7f+b.r[i]*.85f,-1.f,1.f);
        }
      }
      auto& active=system_?a:b;
      video.audio(0,active.l,active.r,count);
      samples_+=count;
    }
  }
  float systemPeak=0,micPeak=0;
 private:
  Sound speakers_,voice_;
  bool system_,mic_;
  int64_t samples_=0;
};
}  // namespace

Size Source::size()const {
  auto r=kind==Kind::Region?region:bounds;
  return {int((r.right-r.left)&~1L),int((r.bottom-r.top)&~1L)};
}
bool Source::current()const {
  if(kind==Kind::Window) {
    DWORD p=0;
    return window && GetWindowThreadProcessId(window,&p) && p==pid && usable(window);
  }
  MONITORINFO info{sizeof info};
  return monitor && GetMonitorInfoW(monitor,&info) && EqualRect(&info.rcMonitor,&bounds);
}
std::vector<Source> sources(Kind kind) {
  std::vector<Source> list;
  if(kind==Kind::Window) EnumWindows(findWindow,reinterpret_cast<LPARAM>(&list));
  else EnumDisplayMonitors(nullptr,nullptr,findMonitor,reinterpret_cast<LPARAM>(&list));
  for(auto& item:list)item.kind=kind;
  return list;
}
std::wstring uniqueVideo(const std::wstring& folder,bool rendered) {
  namespace fs=std::filesystem;
  std::error_code ec;
  if(folder.empty())return {};
  fs::create_directories(folder,ec);
  if(ec)return {};
  SYSTEMTIME st{};GetLocalTime(&st);
  auto prefix=ui::fmt(L"%s_%04d%02d%02d_%02d%02d%02d_%03d",rendered?L"运镜":L"录屏",
                     st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond,st.wMilliseconds);
  for(int i=0;i<100;++i){
    auto base=prefix+(i?L"_"+std::to_wstring(i):L"")+L".mp4";
    auto path=(fs::path(folder)/base).wstring();
    if(!fs::exists(path,ec)&&!fs::exists(path+L".writing",ec)&&!fs::exists(path+L".mouse",ec)&&
        !fs::exists(sidecar(path),ec)&&!ec)return path;
  }
  return {};
}

Recorder::Recorder(Request r):request_(std::move(r)),worker_([this]{run();}){}
Recorder::~Recorder(){stop();if(worker_.joinable())worker_.join();}
void Recorder::stop(){stop_=true;}
State Recorder::snapshot()const {std::lock_guard lk(mutex_);return state_;}
void Recorder::run() {
  try {Apartment a;capture();}
  catch(const Failure& e){error=e.message;}
  catch(const winrt::hresult_error& e){
    error=ui::fmt(L"Windows 无法捕获所选内容（0x%08X）。请恢复窗口并检查录屏权限。",unsigned(e.code()));
  }catch(...){error=L"录屏资源不足或系统不支持该窗口。";}
  done_=true;
}

void Recorder::capture() {
  auto& r=request_;
  bool recording=!r.path.empty();
  Texture device;
  Grabber grab(device,r.source,recording ? r.fps : 30);
  double waitStart=nowSeconds();
  while(!grab.update(device)) {
    if(stop_)return;
    if(nowSeconds()-waitStart>4)throw Failure{L"录制源暂无画面。请确认窗口可见，且未启用内容保护。"};
    Sleep(8);
  }
  if(!recording) {
    // A window which contains our own panel cannot be excluded by setting
    // display affinity on the app's hidden HWND. Use one framing still only.
    bool still=r.suppressFeedback && !r.source.window;
    if(still)grab.close();
    bool fresh=true;
    std::shared_ptr<Preview> last;
    while(!stop_) {
      if(!r.source.current()) throw Failure{L"录制源不可用，请恢复窗口或重新选择。"};
      if(fresh || !last) last=device.preview();
      auto pointer=location(r.source,grab,0,nullptr);
      {
        std::lock_guard lk(mutex_);
        state_.preview=last;
        state_.pointer=pointer;
        state_.active=true;
      }
      for(int i=0;i<4 && !stop_;++i) Sleep(8);
      if(!stop_) fresh=!still && grab.update(device);
    }
    return;
  }
  if(stop_)return;
  Writer video;
  std::vector<std::string> tracks;
  if(r.system && r.mic)tracks={"Mix","System","Microphone"};
  else if(r.system || r.mic)tracks.emplace_back(r.system?"System":"Microphone");
  video.open(r.path,grab.dimensions,r.fps,r.hevc,tracks);
  auto take=std::make_shared<Take>();
  take->path=r.path;
  take->source=grab.dimensions;
  take->fps=r.fps;
  take->edit.settings=r.settings;
  take->system=r.system;take->mic=r.mic;
  auto events=std::make_shared<Events>();
  take->events=events;
  int64_t duplicates=0;
  {
    FrameClock clock;
    Mixer mixer(r.system,r.mic);
    Indicator badge(r.source,grab,*events,stop_);
    if(stop_)return;
    badge.open();
    grab.update(device);
    grab.skipped=0;
    double start=nowSeconds();
    badge.start=start;
    mixer.start(start);
    bool changed=true,refreshPreview=true;
    std::shared_ptr<Preview> lastPicture;
    double nextPreview=0,nextCheck=0,lastFresh=0;
    LiveCamera camera;
    try{
      while(!stop_) {
        MSG msg{};
        for(int i=0;i<128 && PeekMessageW(&msg,nullptr,0,0,PM_REMOVE);++i) {
          TranslateMessage(&msg);DispatchMessageW(&msg);
        }
        if(stop_)break;
        double t=nowSeconds()-start;
        if(t>=nextCheck) {
          if(!r.source.current())throw Failure{L"录制源已关闭或最小化，已自动停录。"};
          nextCheck=t+.05;
        }
        badge.tick(t);
        mixer.poll();
        auto due=static_cast<int64_t>(std::floor(t*r.fps));
        if(video.frames()<=due) {
          changed=grab.update(device,r.fps)||changed;
          // Briefly tolerate a late DWM delivery on a moving surface. Keep
          // servicing Windows input while waiting. A stationary surface
          // immediately returns to the normal low-wakeup path.
          double deadline=video.frames()/double(r.fps);
          if(!changed && t-lastFresh<.12 && t<deadline+.004) {
            clock.wait(start+std::min(deadline+.0045,t+.0009));
            continue;
          }
          if(changed)lastFresh=t;
          if(due-video.frames()>r.fps*2)throw Failure{L"编码跟不上采集速度，请降低帧率或录制分辨率。"};
          while(video.frames()<due && video.frames()>0){video.repeat();++duplicates;++take->lateFrames;}
          if(changed) {device.encode(video);changed=false;refreshPreview=true;}
          else {video.repeat();++duplicates;++take->staticFrames;}
          mixer.feed(video,r.fps);
        }
        // Decouple the inexpensive framing guide from the GPU readback.
        auto view=camera.update(*take,t);
        if(t>=nextPreview) {
          if(refreshPreview && (!r.suppressFeedback || r.source.window)){
            lastPicture=device.preview();
            refreshPreview=false;
          }
          // Skip expensive monitoring when a frame deadline has been missed.
          nextPreview=nowSeconds()-start-t>1./r.fps ? t+.12 : t+1./30-.001;
        }
        {
          std::lock_guard lk(mutex_);
          state_.elapsed=t;
          state_.codec=video.codec();
          state_.hotkey=badge.hotkey;
          state_.frames=video.frames();state_.duplicates=duplicates;
          state_.system=mixer.systemPeak;state_.mic=mixer.micPeak;
          state_.active=true;state_.preview=lastPicture;
          state_.pointer=badge.current;
          state_.styled=take->cursor(t);
          state_.camera=view;
        }
        // Keep the mouse message queue responsive between frame deadlines.
        clock.wait(start+std::min(video.frames()/double(r.fps),t+1./60));
      }
    }catch(const Failure& failure){error=failure.message;}
    catch(const winrt::hresult_error&){error=L"录制源已中断，已自动停录。";}
    if(!video.frames()){
      if(!error.empty())throw Failure{error};
      return;
    }
    try{ mixer.poll(); }catch(const Failure& e){error=e.message;}
    mixer.feed(video,r.fps,true);
  }
  video.finish();
  take->skippedFrames=grab.skipped;
  take->duration=video.frames()/double(r.fps);
  while(!events->empty() && events->back().t>take->duration)events->pop_back();
  if(!saveEvents(r.path,*events))throw Failure{L"鼠标事件保存失败，原片仍保存在 "+r.path};
  take->generate();
  if(!take->save())throw Failure{L"曲线保存失败，已保留录屏和独立事件文件。"};
  recorded=std::move(take);
}
}  // namespace screen
