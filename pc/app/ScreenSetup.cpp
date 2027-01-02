#include "app/ScreenPanel.h"
#include "app/AppModel.h"
#include "app/DemoScene.h"
#include "ui/Window.h"

#include <cmath>

namespace app {
using namespace ui;
namespace {
constexpr Color orange=Color::rgb(0xff7443);
constexpr Color green=Color::rgb(0x50b860);
constexpr Color divider=Color::rgb(0x3e4144);
constexpr Color input=Color::rgb(0x232528);
constexpr Color deep=Color::rgb(0x141618);
const std::vector<std::wstring> kinds={L"全屏",L"窗口",L"区域"};
const std::vector<std::wstring> outputs={L"自动适配",L"原始尺寸",L"2160p 以内",L"1440p 以内",
                                         L"1080p 以内",L"720p 以内",L"原片一半"};
void screenIcon(Canvas& c, Rect r, screen::Kind kind) {
  float s=std::min(r.w*.66f,r.h*1.25f);
  Rect b{r.cx()-.5f*s,r.cy()-.32f*s,s,s*.6f};
  c.fillRound(b,2,theme::panel2);
  c.strokeRound(b,2,theme::dim,1);
  if (kind==screen::Kind::Window) {
    c.hline(b.x,b.r(),b.y+6,theme::dim);
    for (int i=0;i<3;++i) c.fillCircle({b.x+4+4*i,b.y+3},1,theme::dim);
  } else {
    c.line({b.cx(),b.b()},{b.cx(),b.b()+4},theme::dim);
    c.hline(b.cx()-7,b.cx()+7,b.b()+4,theme::dim);
    if (kind==screen::Kind::Region) c.strokeRect(b.inset(6),orange);
  }
}
}

void ScreenPanel::drawSetup(Canvas& c, Rect b) {
  float left=!narrow_ && showList_ ? clampf(std::floor(b.w*.207f),223,365) : 0;
  float right=!narrow_ && showSide_ ? clampf(std::floor(b.w*.245f),285,425) : 0;
  if (left) {
    drawSource(c,{b.x,b.y,left,b.h});
    c.vline(b.x+left,b.y,b.b(),divider);
  }
  if (right) {
    drawSettings(c,{b.r()-right,b.y,right,b.h},false);
    c.vline(b.r()-right,b.y,b.b(),divider);
  }
  Rect center{b.x+left,b.y,b.w-left-right,b.h};
  drawTabs(c,{center.x,center.y,center.w,36});
  float pad=narrow_ ? 12.f : 11.f;
  float history=narrow_ ? 0 : clampf(center.h*.19f,92,159);
  float bar=narrow_ ? 62.f : 57.f;
  float h=center.h-bar-history-36-12-31;
  if (narrow_) h=std::min((center.w-24)*.5625f,std::max(148.f,center.h-501));
  Rect view{center.x+pad,center.y+45,center.w-pad*2,h};
  drawView(c,view);
  if (narrow_) {
    Rect sources{center.x+pad,view.b()+7,center.w-pad*2,38};
    drawSourcesBar(c,sources);
    auto audioH=72.f;
    auto settingsH=std::max(120.f,center.b()-bar-audioH-sources.b()-3);
    drawSettings(c,{center.x+4,sources.b()+2,center.w-8,settingsH},true);
    drawAudio(c,{center.x+5,center.b()-bar-audioH,center.w-10,audioH});
  } else {
    Rect data{view.x+5,view.b()+1,view.w-10,30};
    auto s=sourceSize();
    auto a=source_>=0 ? fmt(L"原始画面     %d × %d",s.w,s.h) : L"原始画面     —";
    auto output=fmt(L"输出     %s     %d fps",outputText().c_str(),draft().outputFps());
    if (kind_==screen::Kind::Region && !writing_ && source_>=0) a=fmt(L"框选区域     %d × %d",s.w,s.h);
    c.text(a,{data.x,data.y,data.w*.49f,data.h},theme::fontSmall,theme::text);
    c.vline(data.cx(),data.y+9,data.b()-9,divider);
    c.text(output,{data.cx(),data.y,data.w*.5f,data.h},theme::fontSmall,theme::text,Align::End);
  }
  drawCaptureBar(c,{center.x+pad,center.b()-history-bar,center.w-pad*2,bar});
  if (history) drawHistory(c,{center.x+5,center.b()-history,center.w-10,history},false);
}
void ScreenPanel::drawSourcesBar(Canvas& c, Rect r) {
  float w=r.w*.45f;
  bool enabled=!recording();
  tabs(c,{r.x,r.cy()-14,w,28},kinds,int(kind_),[this](int i){changeKind(i);},true,enabled);
  c.vline(r.x+w+11,r.y+7,r.b()-7,divider);
  bool filter=kind_==screen::Kind::Window && !model_.demo;
  Rect pick{r.x+w+22,r.cy()-13,r.w-w-(filter?80.f:52.f),26};
  if (filter) {
    Rect search{r.r()-56,r.cy()-12,26,24};
    button(c,search,L"",Icon::None,[this]{filterWindows();},!filter_.empty(),enabled,L"按窗口名筛选  Ctrl+F");
    c.strokeCircle({search.cx()-1.5f,search.cy()-1.5f},5,theme::text,1.4f);
    c.line({search.cx()+2,search.cy()+2},{search.cx()+7,search.cy()+7},theme::text,1.5f);
  }
  auto name=source_>=0 ? request_.source.name : kind_==screen::Kind::Window ? L"选择窗口" : L"选择显示器";
  field(c,pick,name,[this,pick]{pickSource(pick);},enabled);
  button(c,{r.r()-27,r.cy()-12,25,24},L"",Icon::Reset,[this]{refreshSources();},false,enabled,L"刷新录制源");
}
void ScreenPanel::pickSource(Rect box) {
  if (recording()) return;
  if (source_<0) refreshSources();
  if (sources_.empty()) return tell(L"没有找到可录制的窗口，请恢复窗口后刷新。");
  std::vector<std::wstring> names;
  for (auto& s:sources_) names.push_back(s.name);
  popup(box,std::move(names),source_,[this](int index){choose(index);});
}
void ScreenPanel::drawSource(Canvas& c, Rect r) {
  title(c,{r.x+14,r.y,r.w-104,39},filter_.empty() ? L"录制源" : L"筛选结果");
  if (kind_==screen::Kind::Window && !model_.demo)
    button(c,{r.r()-98,r.y+8,53,22},L"筛选",Icon::None,[this]{filterWindows();},!filter_.empty(),!recording(),L"按窗口标题筛选  Ctrl+F");
  button(c,{r.r()-41,r.y+7,29,24},L"",Icon::Reset,[this]{refreshSources();},false,!recording(),L"刷新可见窗口和显示器");
  tabs(c,{r.x+13,r.y+41,r.w-26,29},kinds,int(kind_),[this](int i){changeKind(i);},true,!recording());
  float audioH=clampf(r.h*.35f,169,245);
  Rect area{r.x+9,r.y+82,r.w-18,r.h-86-audioH};
  float row=clampf(area.w*.32f,65,95);
  int rows=std::max(1,int(area.h/row));
  sourceList_=area;
  sourceOffset_=std::clamp(sourceOffset_,0,std::max(0,int(sources_.size())-rows));
  hitClip_=area;
  c.pushClip(area);
  if (sources_.empty()) c.textWrapped(filter_.empty() ? L"没有可用的录制源，请打开或恢复窗口后刷新。" :
      L"没有匹配的窗口。请点击筛选，更换关键词或清空筛选。",area.inset(16),theme::fontSmall,theme::dim);
  for (int i=sourceOffset_; i<int(sources_.size()) && i<=sourceOffset_+rows;++i) {
    auto& s=sources_[i];
    Rect a{area.x+1,area.y+(i-sourceOffset_)*row+1,area.w-5,row-6};
    bool selected=i==source_;
    if (selected || hot(a)) c.fillRound(a,3,theme::barActive);
    else c.hline(a.x+5,a.r()-5,a.b()+1,theme::lineSoft);
    Rect thumb{a.x+6,a.y+7,a.w*.43f,a.h-14};
    c.fillRound(thumb,3,deep);
    if (selected && model_.demo) drawDemoScene(c,thumb,2,4.7);
    else if (selected && bitmap_ && live_.preview) {
      auto dim=live_.preview->size;
      float k=std::min(thumb.w/dim.w,thumb.h/dim.h);
      c.bitmap(bitmap_.Get(),{thumb.cx()-k*dim.w*.5f,thumb.cy()-k*dim.h*.5f,dim.w*k,dim.h*k});
    } else screenIcon(c,thumb,kind_);
    float x=thumb.r()+9;
    c.text(s.name,{x,a.cy()-21,a.r()-x-5,24},Font{13,500},theme::text);
    auto sz=s.size();
    if (selected) sz=sourceSize();
    c.icon(s.kind==screen::Kind::Window ? Icon::Layout : Icon::Viewer,{x,a.cy()+7,13,13},theme::dim);
    c.text(fmt(L"%d × %d",sz.w,sz.h),{x+18,a.cy()+3,a.r()-x-21,20},theme::fontTiny,theme::dim);
    if (selected) c.strokeRound(a,3,orange,1.5f);
    if (!recording()) hit(a,[this,i]{choose(i);},s.name);
  }
  if (int(sources_.size())>rows) {
    float h=area.h*rows/sources_.size();
    c.fillRound({area.r()-2,area.y+sourceOffset_*area.h/sources_.size(),2,h},1,theme::track);
  } else if (source_>=0 && !writing_ && (kind_==screen::Kind::Region || kind_==screen::Kind::Display)) {
    Rect note{area.x+7,area.y+sources_.size()*row+10,area.w-14,54};
    if (kind_==screen::Kind::Region) {
      c.textWrapped(L"在预览中拖动框选录制范围。按住 Shift 拖动可移动选区。",note,theme::fontSmall,theme::dim);
      button(c,{note.x,note.b(),89,24},L"重置范围",Icon::Reset,[this]{choose(source_);},false,!recording());
    } else c.textWrapped(docked_ ? L"全屏会录到 Codex，请在倒计时期间最小化它。" :
           hidden_ ? L"录制时会自动隐藏本窗口。" : L"请最小化本窗口，避免画面嵌套。",note,theme::fontSmall,theme::dim);
  }
  c.popClip();
  hitClip_=bounds();
  drawAudio(c,{r.x,r.b()-audioH,r.w,audioH});
}

void ScreenPanel::drawAudio(Canvas& c, Rect r) {
  bool compact=r.h<105;
  c.hline(r.x+6,r.r()-6,r.y,divider);
  r=r.inset({15,2,15,4});
  if (!compact) {
    title(c,{r.x,r.y,r.w,34},L"音频输入");
    r=r.inset({0,35,0,17});
    c.hline(r.x,r.r(),r.y,divider);
  }
  float h=std::min(76.f,r.h*.5f);
  for (int i=0;i<2;++i) {
    Rect row{r.x,r.y+i*h,r.w,h};
    float cy=row.y+(compact ? h*.5f : h*.28f);
    bool on=i ? request_.mic : request_.system;
    float peak=i ? live_.mic : live_.system;
    c.icon(i ? Icon::Mixer : Icon::Viewer,{row.x,cy-7,15,15},theme::text);
    toggle(c,{row.x+23,cy-12,row.w-23,24},i ? L"麦克风" : L"系统声音",on,[this,i]{
      if (i) request_.mic=!request_.mic;
      else request_.system=!request_.system;
    },!recording(),green);
    Rect bar=compact ? Rect{row.x+108,cy-4,row.w-163,8} : Rect{row.x+3,row.y+h*.64f,row.w-6,8};
    float level=clampf(std::sqrt(peak),0,1);
    int steps=int(bar.w/5);
    for (int n=0;n<steps;++n) {
      auto color=n>steps*.93 ? theme::rec : n>steps*.8 ? theme::warn : Color::rgb(0x62d563);
      c.fillRect({bar.x+n*5,bar.y,3.6f,8},on && n<level*steps ? color : on ? theme::track : theme::lineSoft);
    }
    if (!compact && !i) c.hline(r.x,r.r(),row.b(),divider);
  }
  if (!compact) {
    auto note=writing_ ? (request_.system && request_.mic ? L"混音、系统声音、麦克风分别保留" :
         request_.system || request_.mic ? L"正在录制默认音频设备" : L"静音录制") : L"开始录制后显示实时电平";
    c.text(note,{r.x,r.y+2*h,r.w,18},theme::fontTiny,theme::dim);
  }
}

void ScreenPanel::drawCaptureBar(Canvas& c, Rect r) {
  c.hline(r.x,r.r(),r.y,divider);
  float width=std::min(r.w-16,476.f);
  float x=r.cx()-width*.5f;
  float y=r.cy()-16;
  Rect buttonRect{x,y,width*.409f,32};
  bool can=recording() || (source_>=0 && live_.active) || model_.demo;
  auto color=hot(buttonRect) && can ? Color::rgb(0xfa493f) : Color::rgb(0xdb3831);
  c.fillRound(buttonRect,5,can ? color : Color::rgb(0x823635));
  std::wstring label=starting_ ? L"取消倒计时" : stopping_ ? L"正在保存" : writing_ ? L"停止录制" : L"开始录制";
  float mark=buttonRect.cx()-float(label.size())*7-6;
  if (recording()) c.fillRound({mark-5,r.cy()-5,10,10},1,kWhite);
  else c.fillCircle({mark,r.cy()},5.8f,can ? kWhite : theme::dim);
  c.text(label,{x+17,y,buttonRect.w-17,32},Font{14,600},can ? kWhite : theme::text,Align::Center);
  if (!stopping_) hit(buttonRect,[this]{record();},recording() ? L"停止并保存录屏" :
      can ? L"开始录制（F9）" : L"请选择一个可用的窗口或显示器");
  Rect counter{buttonRect.r()+width*.045f,y+3,width*.28f,26};
  if (writing_) c.text(live_.hotkey ? L"Ctrl + Alt + F9" : L"按 Esc 停录",counter,theme::fontSmall,theme::dim,Align::Center);
  else {
    int index=countdown_==3 ? 1 : countdown_==5 ? 2 : countdown_==10 ? 3 : 0;
    select(c,counter,{L"无倒计时",L"倒计时 3 秒",L"倒计时 5 秒",L"倒计时 10 秒"},index,[this](int i){
      constexpr int times[]={0,3,5,10};
      countdown_=times[i];
    },!starting_);
  }
  float split=counter.r()+width*.04f;
  c.vline(split,r.cy()-10,r.cy()+10,theme::line);
  int t=int(live_.elapsed);
  auto time=fmt(L"%02d:%02d:%02d",t/3600,(t/60)%60,t%60);
  c.text(time,{split,r.y,x+width-split,r.h},Font{width<420 ? 14.f : 16.f,500,true},
         writing_ ? theme::rec : theme::text,Align::Center);
}

void ScreenPanel::drawSettings(Canvas& c, Rect r, bool compact) {
  bool enabled=!recording();
  auto& s=settings();
  bool editing=editing_;
  if (editing) {
    button(c,{r.r()-34,r.y+5,27,25},L"",Icon::Close,[this]{settingsOpen_=false;},false,true,L"返回关键帧");
    if (compact) button(c,{r.r()-162,r.y+5,120,25},L"应用并生成",Icon::Reset,[this]{regenerate(false);settingsOpen_=false;},true);
  }
  c.hline(r.x+8,r.r()-8,r.y+34,divider);
  float tabsWidth=editing ? (compact ? r.w-178 : r.w-45) : r.w-16;
  tabs(c,{r.x+8,r.y,tabsWidth,35},{L"运镜",L"鼠标",L"录制"},tab_,
        [this](int i){tab_=i;settingsScroll_=0;});
  float footer=editing && !compact ? 42.f : 0.f;
  Rect area{r.x+4,r.y+36,r.w-8,r.h-37-footer};
  if (area.empty()) return;
  settingsArea_=area;
  c.pushClip(area);
  hitClip_=area;
  float pad=compact ? 10.f : 12.f;
  float x=area.x+pad,w=area.w-2*pad,y=area.y+5-settingsScroll_;
  float h=compact ? 30.f : clampf(r.h*.061f,31,43);
  auto row=[&](float height) {
    Rect a{x,y,w,height};
    y+=height;
    return a;
  };
  auto rule=[&]{
    auto a=row(compact?6.f:13.f);
    c.hline(a.x,a.r(),a.cy(),divider);
  };
  auto slide=[&](const wchar_t* label,double screen::Settings::*key,double lo,double hi,int dec=2,const wchar_t* unit=L" s"){
    slider(c,row(h),label,key,lo,hi,dec,unit);
  };
  auto flag=[&](const wchar_t* label,bool screen::Settings::*key) {
    toggle(c,row(h),label,s.*key,[this,key]{change([&]{settings().*key=!(settings().*key);});},enabled);
  };
  auto choice=[&](const wchar_t* key,std::vector<std::wstring> names,int current,Choice set,bool allow=true){
    auto a=row(h);
    c.text(key,{x,y-h,88,h},theme::fontSmall,theme::text);
    select(c,{a.x+86,a.cy()-11.5f,w-86,23},std::move(names),current,std::move(set),enabled && allow);
  };
  int fps=request_.fps==24 ? 0 : request_.fps==30 ? 1 : 2;
  auto setRate=[this](int i){request_.fps=i==0?24:i==1?30:60;};
  auto setCodec=[this](int i){request_.hevc=i==1;};
  auto setOutput=[this](int i){change([&]{settings().output=i;});};
  if (compact && !editing && tab_==0) {
    Rect a=row(31);
    float each=(a.w-20)/3;
    auto labels=outputs;
    if (source_>=0) labels[s.output]=outputText();
    select(c,{x,a.cy()-11.5f,each,23},labels,s.output,setOutput,enabled);
    select(c,{x+each+10,a.cy()-11.5f,each,23},{L"24 fps",L"30 fps",L"60 fps"},fps,setRate,enabled);
    select(c,{x+each*2+20,a.cy()-11.5f,each,23},{L"H.264",L"H.265 / HEVC"},request_.hevc?1:0,setCodec,enabled);
    rule();
  }
  if (tab_==0) {
    auto top=row(compact ? 32.f : 39.f);
    if (!compact) c.fillRound(top,4,theme::barActive);
    Point p{x+16,top.cy()};
    c.strokeCircle(p,7.2f,theme::text,1.2f);
    c.strokeCircle(p,2.4f,theme::text,1);
    for (int n:{-1,1}) {
      c.line({p.x+n*5,p.y},{p.x+n*10,p.y},theme::text,1.2f);
      c.line({p.x,p.y+n*5},{p.x,p.y+n*10},theme::text,1.2f);
    }
    bool presetFits=top.w>=232;
    toggle(c,top.inset({35,0,presetFits ? 109.f : 8.f,0}),L"智能跟随",s.follow,
           [this]{change([this]{settings().follow=!settings().follow;});},enabled);
    auto preset=presetFits ? Rect{top.r()-99,top.cy()-12,93,24} : row(29).inset(2);
    button(c,preset,L"一键平滑",Icon::Reset,[this]{
      change([this]{
        const screen::Settings defaults;
        auto& opt=settings();
        opt.follow=true;
        opt.smooth=defaults.smooth;
        opt.delay=defaults.delay;
        opt.advance=defaults.advance;
        opt.rampIn=defaults.rampIn;
        opt.rampOut=defaults.rampOut;
        opt.smoothOutput=true;
        if (editing_) take_->generate();
      });
      tell(editing_ ? L"已平滑运镜并保留手动帧和锁定帧，可按 Ctrl+Z 撤销。" : L"已应用平滑运镜，原片帧率与输出尺寸不变。");
    },false,enabled,L"应用平滑跟随、缓入缓出和 60 帧运镜，保留自定倍率与手动关键帧");
    if (!compact) title(c,row(34),L"跟随设置");
    slide(L"点击放大",&screen::Settings::zoom,1,6,2,L"×");
    slide(L"平滑度",&screen::Settings::smooth,0,1,0,L"%");
    slide(L"跟随延迟",&screen::Settings::delay,0,2);
    slide(L"停留时间",&screen::Settings::hold,.1,10);
    rule();
    auto mode=row(h);
    float len=std::min(126.f,w*.5f);
    toggle(c,{x,mode.y,len,h},L"画质优先",s.quality,[this]{change([this]{settings().quality=!settings().quality;});},enabled);
    double cap=editing_ && take_ ? take_->limit() : draft().limit();
    bool have=editing_ || source_>=0;
    auto label=!have ? L"按选源计算" : s.quality ? fmt(L"不插值上限  %.2f×",cap) : L"可插值至 6.00×";
    c.text(label,{x+len+3,mode.y,w-len-3,h},Font{11.5f},
           have && s.follow && cap<s.zoom-.001 ? theme::warn : theme::dim,Align::End);
    if (!compact && !editing_) {
      rule();
      title(c,row(32),L"录制参数");
      choice(L"输出尺寸",outputs,s.output,setOutput);
      choice(L"帧率",{L"24 fps",L"30 fps",L"60 fps"},fps,setRate);
      choice(L"原片编码",{L"H.264",L"H.265 / HEVC"},request_.hevc?1:0,setCodec);
    }
    rule();
    flag(L"鼠标移动时主动跟随",&screen::Settings::onMove);
    slide(L"回到全景",&screen::Settings::idle,.1,15);
    slide(L"安全区域",&screen::Settings::safe,0,1,0,L"%");
    slide(L"提前聚焦",&screen::Settings::advance,0,1);
    slide(L"推近时间",&screen::Settings::rampIn,.03,5);
    slide(L"拉远时间",&screen::Settings::rampOut,.03,5);
    c.textWrapped(editing ? L"调整跟随参数后点击「应用并生成」。将保留手动调整和锁定的关键帧。" :
       L"平移、拖动与点击轨迹单独保存。录制结束后可逐帧调整运镜。",row(50),theme::fontSmall,theme::dim);
  } else if (tab_==1) {
    flag(L"显示鼠标指针",&screen::Settings::pointer);
    slide(L"指针大小",&screen::Settings::size,.5,5,2,L"×");
    slide(L"不透明度",&screen::Settings::opacity,0,1,0,L"%");
    slide(L"指针平滑",&screen::Settings::smoothing,0,1,0,L"%");
    slide(L"静止隐藏",&screen::Settings::hide,0,10);
    flag(L"阴影",&screen::Settings::shadow);
    flag(L"光圈",&screen::Settings::halo);
    slide(L"轨迹拖尾",&screen::Settings::trail,0,1,0,L"%");
    rule();
    flag(L"点击波纹",&screen::Settings::ripple);
    flag(L"按下时收缩",&screen::Settings::pulse);
    choice(L"高亮颜色",{L"琥珀黄",L"天蓝",L"珊瑚红",L"薄荷绿"},s.color,
             [this](int i){change([&]{settings().color=i;});});
    slide(L"波纹大小",&screen::Settings::ringSize,.25,4,2,L"×");
    slide(L"波纹时长",&screen::Settings::ringTime,.1,2);
    slide(L"点击音量",&screen::Settings::clickGain,0,1,0,L"%");
    c.textWrapped(L"静止隐藏设为 0 表示始终显示。导出时可叠加点击提示音。",row(47),theme::fontSmall,theme::dim);
  } else {
    auto size=sourceSize();
    auto format=editing_ ? take_->fps : request_.fps;
    auto info=[&](const wchar_t* key,std::wstring value){
      auto a=row(h);
      c.text(key,{a.x,a.y,86,h},theme::fontSmall,theme::dim);
      c.text(value,{a.x+86,a.y,a.w-86,h},theme::fontSmall,theme::text,Align::End);
    };
    title(c,row(30),L"录屏原片");
    info(L"原始尺寸",size.w>0 ? fmt(L"%d × %d",size.w,size.h) : L"等待选源");
    if (editing_) {
      info(L"帧率",fmt(L"%d fps",format));
      info(L"音频",take_->system ? take_->mic ? L"系统 + 麦克风" : L"系统声音" : take_->mic ? L"麦克风" : L"无");
    } else {
      choice(L"录制帧率",{L"24 fps",L"30 fps",L"60 fps"},fps,setRate);
      choice(L"原片编码",{L"H.264",L"H.265 / HEVC"},request_.hevc?1:0,setCodec);
      if (writing_) info(L"编码器",live_.codec);
    }
    rule();
    title(c,row(30),L"运镜成片");
    choice(L"输出尺寸",outputs,s.output,setOutput);
    flag(L"画质优先 · 不插值放大",&screen::Settings::quality);
    if (format==30) flag(L"平滑运镜 · 60 fps 成片",&screen::Settings::smoothOutput);
    info(L"实际输出",outputText());
    int delivery=editing_ ? take_->outputFps() : draft().outputFps();
    info(L"成片编码",fmt(L"H.264   ·   %d fps",delivery));
    if (format==30 && s.smoothOutput)
      c.textWrapped(L"每秒计算 60 次运镜和指针位置，原片画面仍为 30 帧。",row(45),theme::fontSmall,theme::dim);
    c.textWrapped(L"原片始终以选中范围的真实像素录制。自动尺寸会为运镜预留裁切空间。选择原始尺寸并开启画质优先时，最大倍率是 1×。",
                  row(compact?61.f:84.f),theme::fontSmall,theme::dim);
  }
  settingsMax_=std::max(0.f,y+settingsScroll_+6-area.b());
  if (settingsScroll_>settingsMax_) { settingsScroll_=settingsMax_; animate(); }
  if (settingsMax_>0) {
    float thumb=std::max(20.f,area.h*area.h/(area.h+settingsMax_));
    float at=(area.h-thumb)*settingsScroll_/settingsMax_;
    Rect strip{area.r()-7,area.y,9,area.h};
    c.fillRound({area.r()-3,area.y+at,3,thumb},1,hot(strip) ? theme::dim : theme::track);
    auto scroll=[this,area,thumb](const Event& e){
      settingsScroll_=clampf((e.pos.y-area.y-thumb*.5f)/(area.h-thumb),0,1)*settingsMax_;
    };
    gesture(strip,scroll,scroll,{},Cursor::SizeNS);
  }
  hitClip_=bounds();
  c.popClip();
  if (footer) {
    Rect bottom{r.x+12,r.b()-36,r.w-24,27};
    button(c,bottom,tab_==0 ? L"应用并生成" : L"返回关键帧",tab_==0 ? Icon::Reset : Icon::Check,[this]{
      if (tab_==0) regenerate(false);
      settingsOpen_=false;
    },true);
  }
}
}  // namespace app
