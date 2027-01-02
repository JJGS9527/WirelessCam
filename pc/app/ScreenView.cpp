#include "app/ScreenPanel.h"
#include "app/AppModel.h"
#include "app/DemoScene.h"
#include "media/Player.h"
#include "media/Thumbnails.h"
#include "ui/Window.h"

#include <cmath>
#include <shellapi.h>

namespace app {
using namespace ui;
namespace {
constexpr Color backdrop=Color::rgb(0x1b1d1f);
constexpr Color orange=Color::rgb(0xff7143);
constexpr Color well=Color::rgb(0x101214);
constexpr Color border=Color::rgb(0x393c3f);
Rect fit(Rect area, screen::Size size) {
  if (size.w<=0 || size.h<=0 || area.empty()) return {};
  float k=std::min(area.w/size.w,area.h/size.h);
  return {area.cx()-size.w*k*.5f,area.cy()-size.h*k*.5f,size.w*k,size.h*k};
}
Rect frameRect(Rect r, screen::Frame view) {
  float w=r.w/float(view.z), h=r.h/float(view.z);
  return {r.x+float(view.x)*r.w-w*.5f,r.y+float(view.y)*r.h-h*.5f,w,h};
}
}

void ScreenPanel::paint(Canvas& c) {
  Rect b=bounds();
  narrow_=b.w<1080;
  hits_.clear();
  hitClip_=b;
  sourceList_=historyList_=image_=imageArea_=settingsArea_=graphArea_={};
  c.fillRect(b,backdrop);
  c.hline(b.x,b.r(),b.y,theme::line);
  updateBitmap(c);
  if (editing_ && take_) drawEditor(c,b);
  else drawSetup(c,b);
  c.hline(b.x,b.r(),b.b()-1,theme::line);
  drawOverlay(c,b);
}
void ScreenPanel::drawOverlay(Canvas& c, Rect b) {
  if (job_ || loading_) {
    hits_.clear();
    hitClip_=b;
    c.fillRect(b,kBlack.withAlpha(.64f));
    Rect box{b.cx()-174,b.cy()-57,348,114};
    c.fillRound(box,6,theme::header);
    c.strokeRound(box,6,theme::line);
    bool cancelling=job_ ? job_->cancel.load() : loading_->cancel.load();
    auto label=cancelling ? L"正在取消…" : loading_ ? L"正在读取原片和鼠标轨迹…" :
               append_ ? L"正在生成时间线片段" : L"正在导出运镜成片";
    title(c,{box.x+20,box.y+11,260,31},label);
    if (job_) {
      auto p=clampf(job_->progress.load(),0,1);
      c.text(fmt(L"%d%%",int(p*100)),{box.r()-70,box.y+11,50,31},theme::fontBold,theme::text,Align::End);
      c.fillRound({box.x+20,box.y+49,308,4},2,theme::track);
      c.fillRound({box.x+20,box.y+49,308*p,4},2,orange);
    }
    c.text(L"原片和运镜曲线会保留",{box.x+20,box.y+70,205,27},theme::fontSmall,theme::dim);
    button(c,{box.r()-100,box.y+70,80,27},L"取消",Icon::Close,[this]{
      if (job_) job_->cancel=true;
      if (loading_) loading_->cancel=true;
    },false,!cancelling);
  } else if (hoverStart_<0 && !held_ && !recording()) {
    auto h=find(mouse_);
    if (h && !h->hint.empty()) {
      float w=std::min(b.w-12,Graphics::get().measure(h->hint,theme::fontSmall).w+20);
      Rect r{clampf(mouse_.x+12,b.x+5,b.r()-w-5),mouse_.y+20,w,26};
      if (r.b()>b.b()-4) r.y=mouse_.y-33;
      c.fillRound(r,4,Color::rgb(0x111316,.98f));
      c.strokeRound(r,4,theme::track);
      c.text(h->hint,r.inset(Insets::xy(7,0)),theme::fontSmall,theme::text,Align::Center);
    }
  }
}
void ScreenPanel::drawTabs(Canvas& c, Rect r) {
  c.hline(r.x,r.r(),r.b()-1,theme::line);
  tabs(c,{r.x+6,r.y,180,r.h},{L"录制准备",L"曲线编辑"},editing_?1:0,
       [this](int i){setEdit(i==1);},false,!recording());
  if (editing_) {
    Rect choice{r.r()-158,r.cy()-11,148,22};
    if (!narrow_) {
      button(c,{choice.x,choice.y,60,22},L"原片",Icon::None,[this]{original_=true;},original_);
      button(c,{choice.x+62,choice.y,86,22},L"运镜效果",Icon::None,[this]{original_=false;},!original_);
    } else {
      button(c,{r.r()-116,r.cy()-11,105,22},L"录制片段",Icon::Media,[this]{media();});
    }
    if (r.w>575) c.text(L"输出  "+outputText(),{r.x+192,r.y,r.w-363,r.h},theme::fontSmall,theme::dim,Align::End);
  } else {
    auto label=writing_ ? (stopping_ ? L"正在保存" : live_.active ? L"正在录制" : L"正在启动") :
        starting_ ? L"准备录制" : model_.demo ? L"演示" : live_.active ? L"就绪" : rec_ ? L"获取画面" : L"待选源";
    c.fillCircle({r.r()-76,r.cy()},3.8f,recording() ? theme::rec : live_.active ? theme::ok : theme::track);
    c.text(label,{r.r()-64,r.y,62,r.h},theme::fontSmall,theme::text);
    if (narrow_ && !recording())
      button(c,{r.r()-203,r.cy()-11,104,22},history_.empty() ? L"打开录屏" : L"录制历史",Icon::Media,[this]{media();});
  }
}
void ScreenPanel::clearBitmap() {
  bitmap_.Reset();
  texture_.Reset();
  uploaded_.reset();
}
void ScreenPanel::updateBitmap(Canvas& c) {
  auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
             D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE));
  if (!editing_) {
    const auto& frame=live_.preview;
    if (!frame || frame==uploaded_) return;
    if (bitmap_ && uploaded_ && frame->size.w==uploaded_->size.w && frame->size.h==uploaded_->size.h &&
        SUCCEEDED(bitmap_->CopyFromMemory(nullptr,frame->pixels.data(),frame->size.w*4))) {
      uploaded_=frame;
      return;
    }
    bitmap_.Reset();
    if (SUCCEEDED(c.dc()->CreateBitmap(D2D1::SizeU(frame->size.w,frame->size.h),frame->pixels.data(),
                                       frame->size.w*4,props,&bitmap_))) uploaded_=frame;
  } else if (player_) {
    media::PlayFrame info;
    auto tex=player_->acquire(&info);
    if (!tex) return;
    displayed_=info.time;
    if (texture_==tex && bitmap_ && graphicsId_==info.generation) return;
    ComPtr<IDXGISurface> surface;
    ComPtr<ID2D1Bitmap1> next;
    if (SUCCEEDED(tex.As(&surface)) && SUCCEEDED(c.dc()->CreateBitmapFromDxgiSurface(surface.Get(),&props,&next))) {
      texture_=tex;
      bitmap_=next;
      graphicsId_=info.generation;
    }
  } else displayed_=pos_;
}
void ScreenPanel::drawThumb(Canvas& c, Rect r, const std::wstring& file, double seconds, bool film) {
  c.fillRect(r,well);
  if (model_.demo) drawDemoScene(c,r,2,seconds);
  else if (!thumbs_.draw(c,file,seconds,r,film))
    c.icon(Icon::Viewer,{r.cx()-8,r.cy()-8,16,16},theme::track);
}

void ScreenPanel::drawGuide(Canvas& c, Rect r, screen::Frame view) {
  Rect box=frameRect(r,view);
  bool region=!editing_ && !writing_ && kind_==screen::Kind::Region;
  if (region) {
    auto& src=request_.source;
    auto& a=src.region;
    float w=float(std::max(1L,src.bounds.right-src.bounds.left));
    float h=float(std::max(1L,src.bounds.bottom-src.bounds.top));
    box={r.x+r.w*a.left/w,r.y+r.h*a.top/h,r.w*(a.right-a.left)/w,r.h*(a.bottom-a.top)/h};
  }
  auto shade=kBlack.withAlpha(.34f);
  c.fillRect({r.x,r.y,r.w,box.y-r.y},shade);
  c.fillRect({r.x,box.b(),r.w,r.b()-box.b()},shade);
  c.fillRect({r.x,box.y,box.x-r.x,box.h},shade);
  c.fillRect({box.r(),box.y,r.r()-box.r(),box.h},shade);
  c.strokeRect(box.inset(1),orange,1.65f);
  float t=std::min(11.f,std::min(box.w,box.h)*.22f);
  for (int i:{-1,1}) for (int j:{-1,1}) {
    Point p{(i<0 ? box.x+1.5f : box.r()-1.5f),(j<0 ? box.y+1.5f : box.b()-1.5f)};
    c.line(p,{p.x-t*i,p.y},orange,3);
    c.line(p,{p.x,p.y-t*j},orange,3);
  }
  if (!editing_ && r.w>215) {
    auto size=sourceSize();
    auto text=region ? fmt(L"%d × %d",size.w,size.h) : fmt(L"%.2f×",view.z);
    Rect tag{std::min(box.x+6,r.r()-(region ? 106.f : 62.f)),std::min(r.b()-27,box.y+6),region ? 100.f : 56.f,21};
    c.fillRound(tag,3,kBlack.withAlpha(.76f));
    c.text(text,tag,theme::fontSmall,kWhite,Align::Center);
  }
}

void ScreenPanel::drawView(Canvas& c, Rect r, bool map) {
  if (r.empty()) return;
  c.fillRound(r,3,well);
  c.strokeRound(r,3,border);
  c.pushClip(r.inset(1));
  auto size=sourceSize();
  if (kind_==screen::Kind::Region && !writing_ && !editing_) {
    auto& b=request_.source.bounds;
    size={int(b.right-b.left),int(b.bottom-b.top)};
  }
  Rect pic=fit(r.inset(1),size);
  bool example=model_.demo && !pic.empty();
  if (!map) {
    imageArea_=r;
    image_=pic;
  }
  if ((!bitmap_ && !example) || pic.empty()) {
    float x=r.cx(),y=r.cy()-22;
    if (r.h>130) {
      c.strokeRound({x-26,y-18,52,33},4,theme::dim,1.6f);
      c.line({x,y+15},{x,y+21},theme::dim,1.6f);
      c.line({x-12,y+21},{x+12,y+21},theme::dim,1.6f);
      c.fillCircle({x+22,y-14},7,well);
      c.fillCircle({x+22,y-14},4.6f,theme::rec);
    } else y-=32;
    std::wstring label=editing_ ? L"正在解码原片…" :
        writing_ && !hidden_ && kind_!=screen::Kind::Window ? L"录屏中，已隐藏画面以避免重复嵌套" :
        stopping_ ? L"正在保存原片和鼠标轨迹…" : writing_ ? L"正在启动编码器…" :
        rec_ ? L"正在连接录制源…" : !issue_.empty() ? issue_ : L"选择录制源以预览";
    c.text(label,{r.x+8,y+31,r.w-16,22},theme::fontBold,theme::text,Align::Center);
    if (!rec_ && !editing_ && !writing_ && r.h>155) {
      std::wstring hint=kind_==screen::Kind::Region ? L"选择显示器后，在这里拖出录制范围" :
        narrow_ || !showList_ ? L"点击下方按钮选择屏幕或窗口" : L"点击左侧的窗口或显示器，开始前可检查取景";
      c.text(hint,{r.x+12,y+55,r.w-24,22},theme::fontSmall,theme::dim,Align::Center);
      if (narrow_ || !showList_) button(c,{x-56,y+87,112,26},L"选择录制源",Icon::Viewer,
          [this,r]{showList_=true;pickSource({r.cx()-157,r.cy()+65,314,26});},true);
    }
  } else {
    // During playback the video clock may advance between decoded pictures.
    // Keep paused frame stepping and delayed seeks locked to the actual image.
    double motionTime=editing_ && take_ && playing() && std::abs(pos_-displayed_)<2./take_->fps
                      ? pos_ : displayed_;
    auto f=editing_ && take_ ? take_->at(motionTime) : writing_ ? live_.camera : screen::Frame{};
    if (example) {
      auto cursor=take_->cursor(editing_?pos_:6.28);
      auto view=editing_ && !original_ && !map ? f : screen::Frame{};
      float k=float(view.z);
      Rect canvas{pic.cx()-float(view.x)*pic.w*k,pic.cy()-float(view.y)*pic.h*k,pic.w*k,pic.h*k};
      c.pushClip(pic);
      drawDemoScene(c,canvas,2,editing_ ? pos_ : 4.7);
      if (!map && editing_ && !original_)
        screen::drawPointer(c.dc(),d2dRect(pic),view,cursor,settings(),take_.get(),pos_);
      c.popClip();
    } else if (editing_ && take_) {
      screen::drawScene(c.dc(),bitmap_.Get(),d2dRect(pic),*take_,motionTime,original_ || map);
    } else {
      c.bitmap(bitmap_.Get(),pic);
    }
    if (map) drawGuide(c,pic,f);
    else if (!editing_) {
      if (!writing_) f=example ? screen::clampFrame({settings().follow ? settings().zoom : 1.,.59,.5},
                                                     draft().limit()) : live_.camera;
      if (settings().follow || (kind_==screen::Kind::Region && !writing_)) drawGuide(c,pic,f);
      auto pointer=live_.styled;
      if (!writing_) {
        if (example) pointer=take_->cursor(6.28);
        else if (live_.pointer.action!=screen::Action::Leave)
          pointer={live_.pointer.x,live_.pointer.y,settings().size,settings().opacity};
        if (example) {pointer.scale=settings().size;pointer.alpha=settings().opacity;}
      }
      screen::drawPointer(c.dc(),d2dRect(pic),{},pointer,settings());
      if (kind_==screen::Kind::Region && !recording()) {
        gesture(pic,[this](const Event& e){previewDown(e);},[this](const Event& e){previewDrag(e);},
            [this](const Event& e){previewUp(e);},Cursor::Cross,L"拖动框选区域，按住 Shift 拖动可平移选区");
      }
      if (!hidden_ && !model_.demo && kind_!=screen::Kind::Window && !recording() && r.w>300) {
        Rect strip{r.x+7,r.b()-32,r.w-14,25};
        c.fillRound(strip,4,kBlack.withAlpha(.82f));
        auto note=docked_ ? L"取景快照  ·  录制前请移开或最小化 Codex" :
                           L"取景快照  ·  请在录制前最小化本窗口";
        c.text(note,strip.inset({8,0,74,0}),theme::fontSmall,kWhite);
        button(c,{strip.r()-71,strip.y+2,68,21},L"刷新",Icon::Reset,[this]{
          endPreview();
          preview();
        },false,true,L"刷新快照，保留已框选的范围");
      }
    } else {
      Rect badge{pic.r()-70,pic.y+7,62,22};
      c.fillRound(badge,3,kBlack.withAlpha(.72f));
      c.text(original_ ? L"原片" : fmt(L"%.2f×",f.z),badge,theme::fontSmall,kWhite,Align::Center);
      if (!original_)
        gesture(pic,[this](const Event& e){previewDown(e);},[this](const Event& e){previewDrag(e);},
                [this](const Event& e){previewUp(e);},Cursor::SizeWE,
                L"拖动画面调整位置，滚轮调整缩放，按住 Ctrl 以 0.01× 为步长");
    }
  }
  if (starting_ && !map) {
    c.fillRect(r,kBlack.withAlpha(.48f));
    c.text(std::to_wstring(std::max(1,int(std::ceil(deadline_-nowSeconds())))),r,Font{56,600},kWhite,Align::Center);
  }
  c.popClip();
}

void ScreenPanel::drawHistory(Canvas& c, Rect r, bool vertical) {
  if (r.empty()) return;
  c.hline(r.x,r.r(),r.y,theme::line);
  title(c,{r.x+13,r.y,r.w-150,31},vertical ? L"录制片段" : L"录制历史");
  if (!model_.demo) button(c,{r.r()-130,r.y+4,62,22},L"打开录屏",Icon::None,[this]{
    if (onOpen) onOpen();
  },false,!recording(),L"打开其他目录的录屏原片  Ctrl+O");
  if (!model_.demo) button(c,{r.r()-66,r.y+3,26,24},L"",Icon::Reset,[this]{scan();},false,!recording(),L"刷新录屏列表");
  button(c,{r.r()-36,r.y+3,26,24},L"",Icon::Folder,[this]{
    std::error_code ec;
    auto dir=folder();
    std::filesystem::create_directories(dir,ec);
    if (ec || INT_PTR(ShellExecuteW(window()->hwnd(),L"open",dir.c_str(),nullptr,nullptr,SW_SHOWNORMAL))<=32)
      tell(L"无法打开录屏文件夹。");
  },false,!model_.demo && !recording(),L"打开录屏文件夹");
  historyList_=r.inset({9,31,9,8});
  auto area=historyList_;
  if (history_.empty()) {
    c.text(L"录制完成后，可在这里重新编辑运镜",area,theme::fontSmall,theme::dim,Align::Center);
    return;
  }
  float h=vertical ? clampf(area.h/3,45,69) : area.h;
  float w=vertical ? area.w : h*1.88f;
  int show=std::max(1,int((vertical ? area.h : area.w)/(vertical ? h : w+7)));
  historyOffset_=std::clamp(historyOffset_,0,std::max(0,int(history_.size())-show));
  c.pushClip(area);
  hitClip_=area;
  for (int n=0;n<=show && n+historyOffset_<int(history_.size());++n) {
    auto& file=history_[historyOffset_+n];
    Rect a{area.x+(vertical ? 0 : n*(w+7)),area.y+(vertical ? n*h : 0),w,h-3};
    bool selected=take_ && take_->path==file;
    if (selected || hot(a)) c.fillRound(a.inset(1),3,theme::barActive);
    Rect thumb=a.inset(4);
    if (vertical) thumb.w=std::min(thumb.h*1.78f,area.w*.39f);
    drawThumb(c,thumb,file);
    if (vertical) {
      float x=thumb.r()+10;
      auto name=Path(file).stem().wstring();
      std::wstring subtitle=selected ? clockText(take_->duration,true) : L"打开录屏";
      if (name.starts_with(L"录屏_") && name.size()>=18) {
        if (!selected) subtitle=name.substr(3,4)+L" / "+name.substr(7,2)+L" / "+name.substr(9,2);
        name=L"录屏  "+name.substr(12,2)+L":"+name.substr(14,2)+L":"+name.substr(16,2);
      }
      c.text(name,{x,a.cy()-18,a.r()-x-6,19},theme::fontSmall,kWhite);
      c.text(subtitle,{x,a.cy()+1,a.r()-x-6,17},theme::fontTiny,theme::dim);
    } else {
      auto name=Path(file).stem().wstring();
      if (name.starts_with(L"录屏_") && name.size()>=18) name=name.substr(12,2)+L":"+name.substr(14,2)+L":"+name.substr(16,2);
      Rect tag{thumb.r()-67,thumb.b()-21,64,18};
      c.fillRound(tag,2,kBlack.withAlpha(.76f));
      c.text(selected ? clockText(take_->duration) : name,tag,theme::fontTiny,kWhite,Align::Center);
    }
    if (selected || hot(a)) c.strokeRound(a.inset(1),3,selected ? orange : theme::dim,1.2f);
    if (!recording()) hit(a,[this,file]{load(file);},Path(file).filename().wstring());
  }
  c.popClip();
  hitClip_=bounds();
}
}  // namespace app
