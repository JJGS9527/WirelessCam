#include "app/ScreenPanel.h"
#include "app/AppModel.h"
#include "media/MediaInfo.h"

#include <algorithm>
#include <cmath>

namespace app {
using namespace ui;
namespace {
constexpr Color line=Color::rgb(0x3c3f42);
constexpr Color fine=Color::rgb(0x2b2e31);
constexpr Color orange=Color::rgb(0xff8436);
constexpr Color red=Color::rgb(0xff383a);
constexpr Color trackColors[]{orange,Color::rgb(0x46d3e3),Color::rgb(0xc988f2),
                              Color::rgb(0xffcc52),Color::rgb(0x75dbb4)};
constexpr const wchar_t* laneName[]={L"缩放",L"位置 X",L"位置 Y",L"指针大小",L"不透明度"};
bool multiple(int lane){return lane==screen::Zoom || lane==screen::PointerScale;}
std::wstring formatValue(int lane,double value){
  return multiple(lane) ? fmt(L"%.2f×",value) : fmt(L"%.1f%%",100*value);
}
}

void ScreenPanel::drawEditor(Canvas& c, Rect b) {
  float left=!narrow_ && showList_ ? clampf(std::floor(b.w*.205f),219,360) : 0;
  float right=!narrow_ ? clampf(std::floor(b.w*.242f),270,388) : 0;
  float upper=narrow_ ? std::min(std::max(245.f,b.h-302),std::min(608.f,(b.w-22)*.5625f+211))
                       : std::max(301.f,std::min(b.h*.55f,b.h-260));
  float controls=narrow_ ? 129.f : 0;
  if (settingsOpen_ && narrow_) controls=std::min(207.f,upper-192);
  if (left) {
    float historyHeight=clampf(upper*.57f,124,upper-88);
    Rect area{b.x,b.y,left,historyHeight};
    drawHistory(c,area,true);
    c.hline(b.x,b.x+left,area.b(),line);
    title(c,{b.x+14,area.b(),left-25,26},L"原始画面");
    drawView(c,{b.x+16,area.b()+27,left-32,upper-historyHeight-36},true);
    c.vline(b.x+left,b.y,b.y+upper,line);
  }
  Rect main{b.x+left,b.y,b.w-left-right,upper-controls};
  drawTabs(c,{main.x,main.y,main.w,33});
  drawView(c,{main.x+11,main.y+38,main.w-22,main.h-76});
  drawTransport(c,{main.x+8,main.b()-36,main.w-16,34});
  Rect inspector=narrow_ ? Rect{b.x,main.b(),b.w,controls} : Rect{b.r()-right,b.y,right,upper};
  if (narrow_) c.hline(b.x+9,b.r()-9,main.b(),line);
  else c.vline(inspector.x,b.y,b.y+upper,line);
  if (settingsOpen_) drawSettings(c,inspector,narrow_);
  else drawInspector(c,inspector);
  drawGraph(c,{b.x,b.y+upper,b.w,b.h-upper});
}

void ScreenPanel::drawTransport(Canvas& c, Rect r) {
  float y=r.cy();
  auto transport=[&](Icon icon,Command command,std::wstring hint) {
    button(c,{r.x,y-13,26,26},L"",icon,std::move(command),false,true,std::move(hint));
    r.x+=29; r.w-=29;
  };
  transport(Icon::SkipBack,[this]{seek(0);},L"跳到开头   Home");
  transport(Icon::Rewind,[this]{step(-1);},L"后退一帧   ←");
  transport(playing()?Icon::Pause:Icon::Play,[this]{play();},L"播放 / 暂停   空格");
  transport(Icon::FastForward,[this]{step(1);},L"前进一帧   →");
  transport(Icon::SkipForward,[this]{seek(duration());},L"跳到末帧   End");
  if (narrow_) {
    button(c,{r.r()-147,y-11,59,22},L"原片",Icon::None,[this]{original_=true;},original_);
    button(c,{r.r()-86,y-11,82,22},L"运镜效果",Icon::None,[this]{original_=false;},!original_);
    r.w-=156;
  }
  auto timer=clockText(pos_,true)+L"  /  "+clockText(duration(),true);
  float width=std::min(r.w-12,std::max(130.f,Graphics::get().measure(timer,theme::fontSmall).w+8));
  c.text(timer,{r.r()-width-2,r.y,width,r.h},theme::fontSmall,theme::text,Align::End);
  if (r.w<width+56) return;
  Rect scrub{r.x+8,y-9,r.w-width-25,18};
  float head=scrub.x+scrub.w*float(pos_/duration());
  c.fillRound({scrub.x,y-1.5f,scrub.w,3},1.5f,theme::track);
  c.fillRound({scrub.x,y-1.5f,head-scrub.x,3},1.5f,orange);
  c.fillCircle({head,y},4.8f,kWhite);
  auto update=[this,scrub](const Event& e){seek(duration()*(e.pos.x-scrub.x)/scrub.w,true);};
  gesture(scrub,[this,update](const Event& e){initialTime_=pos_;update(e);},update,
          [this](const Event& e){seek(e.cancelled?initialTime_:pos_);},Cursor::SizeWE);
}
void ScreenPanel::drawTime(Canvas& c, Rect r) {
  float fieldWidth=r.w*.64f;
  int i=selected();
  bool locked=i>=0 && take_->edit.lanes[lane_][i].locked;
  c.text(L"时间",{r.x,r.y,r.w-fieldWidth,r.h},theme::fontSmall,theme::text);
  field(c,{r.r()-fieldWidth,r.cy()-10.5f,fieldWidth,21},clockText(pos_,true),
      [this]{
        number(selected()>=0 ? L"移动关键帧  ·  秒" : L"定位到  ·  秒",pos_,0,take_->snap(duration()),4,
           [this](double t){keyTime(t);});
      },!locked);
}
void ScreenPanel::drawKeyField(Canvas& c, Rect r, int lane) {
  double value=take_->value(lane,pos_);
  bool scale=multiple(lane);
  int i=screen::nearest(take_->edit.lanes[lane],pos_);
  bool locked=i>=0 && std::abs(take_->edit.lanes[lane][i].t-pos_)<.5/take_->fps &&
              take_->edit.lanes[lane][i].locked;
  float width=r.w*.64f;
  Rect label{r.x,r.y,r.w-width-3,r.h};
  c.text(laneName[lane],label,theme::fontSmall,lane_==lane ? trackColors[lane] : theme::text);
  hit(label,[this,lane]{lane_=lane;});
  field(c,{r.r()-width,r.cy()-10.5f,width,21},formatValue(lane,value),[this,lane,scale,value]{
    lane_=lane;
    double low=lane==screen::Zoom ? 1 : lane==screen::PointerScale ? .5 : 0;
    number(std::wstring(laneName[lane])+(scale?L"   ×":L"   %"),scale ? value : value*100,
            low,scale ? limit(lane) : 100,scale ? 2 : 1,
            [this,lane,scale](double v){change([&]{keyValue(lane,scale ? v : v/100);});});
  },!locked);
}

void ScreenPanel::drawEase(Canvas& c, Rect r) {
  int index=selected();
  auto* key=index>=0 ? &take_->edit.lanes[lane_][index] : nullptr;
  bool enabled=!key || !key->locked;
  auto style=key ? key->ease : screen::Ease::Smooth;
  constexpr const wchar_t* labels[]={L"线性",L"缓入缓出",L"贝塞尔"};
  for (int i=0;i<3;++i) {
    bool on=int(style)==i && key;
    float w=(r.w-14)/3;
    Rect box{r.x+i*(w+7),r.y,w,r.h};
    auto color=on ? orange : enabled ? theme::text : theme::dim;
    c.fillRound(box,3,enabled && hot(box) ? theme::hover : theme::barActive);
    c.strokeRound(box,3,on ? orange : theme::line,on ? 1.4f : 1.f);
    bool detail=r.h>=36;
    if (detail) {
      float height=std::min(13.f,r.h-27);
      float x=box.cx()-11,y=box.cy()-8+height*.5f;
      Point prev{x,y};
      for (int n=1;n<=22;++n) {
        double f=n/22.;
        double rel=i==0 ? f : i==1 ? f*f*(3-2*f) : 1-std::pow(1-f,3);
        Point p{x+n,y-height*float(rel)};
        c.line(prev,p,color,1.35f);
        prev=p;
      }
      c.fillCircle({x,y},2.2f,color);
      c.fillCircle(prev,2.2f,color);
    }
    c.text(labels[i],{box.x,box.y+(detail ? box.h-19 : 0),box.w,detail ? 18.f : box.h},
           theme::fontSmall,color,Align::Center);
    if (enabled) hit(box,[this,i]{interpolation(static_cast<screen::Ease>(i));},
         i==2 ? L"拖动关键帧两侧的圆形手柄调整速度" : L"设置此关键帧的插值方式");
  }
}

void ScreenPanel::drawInspector(Canvas& c, Rect r) {
  r=r.inset(Insets::xy(14,5));
  int selectedIndex=selected();
  bool locked=selectedIndex>=0 && take_->edit.lanes[lane_][selectedIndex].locked;
  Rect fields=r,ops=r;
  auto nav=[&](Rect bar){
    float center=bar.cx();
    float gap=std::min(58.f,bar.w*.28f);
    c.fillRound({center-gap-20,bar.cy()-11,2*gap+40,22},3,theme::barActive);
    button(c,{center-gap-15,bar.cy()-11,30,22},L"",Icon::SkipBack,[this]{jump(-1);},false,true,L"上一个关键帧   ↑");
    button(c,{center+gap-15,bar.cy()-11,30,22},L"",Icon::SkipForward,[this]{jump(1);},false,true,L"下一个关键帧   ↓");
    diamond(c,{center,bar.cy()},6,orange,selectedIndex>=0 ? orange : theme::chrome);
    hit({center-16,bar.cy()-11,32,22},[this]{addKey();},L"在当前帧添加关键帧   K");
  };
  if (narrow_) {
    float w=std::floor((r.w-32)*.45f);
    fields={r.x,r.y,w,r.h};
    ops={fields.r()+32,r.y,r.w-w-32,r.h};
    c.vline(fields.r()+16,r.y+3,r.b()-3,line);
    nav({ops.x,ops.y,ops.w,24});
    ops=ops.inset({0,29,0,0});
  } else {
    title(c,{r.x,r.y,r.w-105,24},L"关键帧");
    button(c,{r.r()-103,r.y+1,103,22},L"运镜参数",Icon::Inspector,[this]{inspector();});
    c.hline(r.x,r.r(),r.y+27,line);
    nav({r.x,r.y+31,r.w,24});
    float fh=clampf((r.h-165)*.9f,95,150);
    fields={r.x,r.y+60,r.w,fh};
    ops={r.x,fields.b()+6,r.w,r.b()-fields.b()-6};
    c.hline(r.x,r.r(),ops.y,line);
    if (ops.h>=99) {
      title(c,{ops.x,ops.y,ops.w,26},L"插值方式");
      ops=ops.inset({0,27,0,0});
    } else ops=ops.inset({0,6,0,0});
  }
  float slot=fields.h/(pointerLanes_?3.f:4.f);
  drawTime(c,{fields.x,fields.y,fields.w,slot});
  for (int i=0;i<(pointerLanes_?2:3);++i)
    drawKeyField(c,{fields.x,fields.y+slot*(i+1),fields.w,slot},pointerLanes_ ? screen::PointerScale+i : i);
  float easeH=clampf(ops.h-36,24,57);
  drawEase(c,{ops.x,ops.y,ops.w,easeH});
  float y=ops.y+easeH+7, w=(ops.w-9)*.5f;
  button(c,{ops.x,y,w,25},locked?L"解锁此帧":L"锁定此帧",Icon::None,[this]{lockKey();},locked,true,L"锁定当前关键帧   L");
  if (narrow_) button(c,{ops.x+w+9,y,w,25},L"运镜参数",Icon::Inspector,[this]{inspector();});
  else button(c,{ops.x+w+9,y,w,25},L"局部重算",Icon::Reset,[this]{regenerate(true);},false,true,
              L"重算选区，未选择时重算播放头前后各 2 秒");
}

void ScreenPanel::drawGraphToolbar(Canvas& c, Rect r) {
  c.fillRect(r,theme::chrome);
  c.hline(r.x,r.r(),r.y,line);
  c.hline(r.x,r.r(),r.b()-1,line);
  bool has=selected()>=0;
  auto mode=pointerLanes_ ? L"鼠标曲线" : L"运镜曲线";
  Rect selectBox{r.x+10,r.cy()-12,99,24};
  field(c,selectBox,mode,[this,selectBox]{
    popup(selectBox,{L"运镜曲线",L"鼠标曲线"},pointerLanes_?1:0,[this](int i){
      pointerLanes_=i==1;
      lane_=pointerLanes_?screen::PointerScale:screen::Zoom;
    });
  });
  float x=selectBox.r()+10,y=r.cy();
  auto icon=[&](Icon i,Command fn,std::wstring hint,bool on=false,bool enabled=true){
    button(c,{x,y-12,28,24},L"",i,std::move(fn),on,enabled,std::move(hint));
    x+=32;
  };
  icon(Icon::Undo,[this]{undo(false);},L"撤销  Ctrl+Z",false,!past_.empty());
  icon(Icon::Redo,[this]{undo(true);},L"重做  Ctrl+Y",false,!future_.empty());
  c.vline(x,y-8,y+8,line);
  x+=6;
  if (hot({x,y-12,28,24})) c.fillRound({x,y-12,28,24},3,theme::hover);
  diamond(c,{x+14,y},6.7f,has ? orange : theme::text,has ? orange : theme::chrome);
  if (!has) c.fillCircle({x+14,y},1.6f,theme::text);
  hit({x,y-12,28,24},[this]{addKey();},L"添加关键帧   K");
  x+=32;
  icon(Icon::Trash,[this]{delKey();},L"删除关键帧   Delete",false,has && !take_->edit.lanes[lane_][selected()].locked);
  icon(Icon::Snap,[this]{snap_=!snap_;},L"吸附到点击或相邻轨道关键帧   N",snap_);
  icon(Icon::Fit,[this]{fitTime();},L"显示全部   F");
  c.vline(x,y-8,y+8,line);
  x+=6;
  icon(Icon::Minus,[this]{graphZoom(.7,graph_.x(pos_));},L"缩小标尺   −");
  icon(Icon::Plus,[this]{graphZoom(1.4,graph_.x(pos_));},L"放大标尺   +");
  if (rangeA_>=0 || rangeB_>=0) {
    auto label=(rangeA_>=0 ? clockText(rangeA_,true) : L"—")+L" – "+(rangeB_>=0 ? clockText(rangeB_,true) : L"—");
    float width=narrow_ ? r.r()-x-116 : r.r()-x-351;
    c.text(label,{x+4,r.y,width-31,r.h},theme::fontTiny,orange,Align::End);
    button(c,{x+width-24,y-10,20,20},L"",Icon::Close,[this]{clearSelection();},false,true,L"取消选区   Esc");
  } else if (r.w>=1240) {
    c.text(L"双击添加  ·  Shift 拖选区间  ·  滚轮缩放",{x+9,r.y,r.r()-x-373,r.h},theme::fontSmall,theme::dim);
  }
  if (narrow_) {
    button(c,{r.r()-104,y-12,93,24},L"重置",Icon::Reset,[this]{regenerate(false,true);},false,true,L"恢复自动曲线，保留锁定帧");
  } else {
    button(c,{r.r()-343,y-12,111,24},L"自动生成",Icon::Gear,[this]{regenerate(false);},false,true,
        L"从鼠标轨迹重新生成，保留手动和锁定帧");
    button(c,{r.r()-221,y-12,86,24},L"重置",Icon::Reset,[this]{regenerate(false,true);},false,true,
        L"重置自动运镜和鼠标曲线，保留锁定帧");
    button(c,{r.r()-124,y-12,112,24},L"加入时间线",Icon::Timeline,[this]{render(true);},true,
           canExport(),L"生成独立的成片，追加至现有时间线");
  }
}
void ScreenPanel::drawGraphFooter(Canvas& c, Rect r) {
  c.hline(r.x+11,r.r()-11,r.y,line);
  float w=(r.w-48)/3,y=r.cy()-14;
  button(c,{r.x+12,y,w,28},L"自动生成",Icon::Gear,[this]{regenerate(false);},false,true,
         L"根据鼠标轨迹生成运镜，保留手动和锁定帧");
  button(c,{r.x+24+w,y,w,28},L"局部重算",Icon::Reset,[this]{regenerate(true);},false,true,
         L"重算选区，未选择时重算播放头前后各 2 秒");
  button(c,{r.x+36+2*w,y,w,28},L"加入时间线",Icon::Timeline,[this]{render(true);},true,
         canExport(),L"生成独立的成片，追加至现有时间线");
}
void ScreenPanel::drawGraph(Canvas& c, Rect r) {
  auto& g=graph_;
  float bar=35;
  float bottom=narrow_ ? 47.f : 0.f;
  float labelWidth=narrow_ ? 128.f : clampf(r.w*.157f,158,225);
  float x=r.x+labelWidth,w=r.w-labelWidth-18;
  float y=r.y+bar;
  bool wave=!narrow_ || r.h>343;
  float ruler=clampf(r.h*.108f,25,33),film=clampf(r.h*.112f,22,38),events=clampf(r.h*.079f,18,26);
  float audio=wave ? 24.f : 0.f;
  g.start=from_;
  g.span=std::max(.0001,span_);
  g.pointer=pointerLanes_;
  g.maxZoom=std::clamp(std::ceil(take_->limit()*2)/2.,2.,6.);
  g.ruler={x,y,w,ruler};
  g.film={x,g.ruler.b(),w,film};
  g.events={x,g.film.b(),w,events};
  g.wave={x,r.b()-bottom-audio,w,audio};
  g.plot={x,g.events.b(),w,std::max(5.f,g.wave.y-g.events.b())};
  graphArea_={r.x,y,r.w,r.h-bar-bottom};
  c.fillRect(graphArea_,Color::rgb(0x191b1d));
  drawGraphToolbar(c,{r.x,r.y,r.w,bar});
  if (narrow_) drawGraphFooter(c,{r.x,r.b()-bottom,r.w,bottom});
  c.fillRect(g.plot,Color::rgb(0x202225));
  c.fillRect(g.film,Color::rgb(0x101316));
  c.fillRect(g.events,Color::rgb(0x181a1c));
  auto track=[&](Rect a,const wchar_t* id,const wchar_t* name,Color color){
    Rect badge{r.x+12,a.cy()-8,25,16};
    c.fillRound(badge,3,color);
    c.text(id,badge,Font{11,600},kWhite,Align::Center);
    c.text(name,{badge.r()+9,a.y,labelWidth-52,a.h},theme::fontSmall,theme::text);
  };
  track(g.film,L"V1",L"录屏",Color::rgb(0x355671));
  c.text(L"鼠标事件",{r.x+14,g.events.y,labelWidth-28,g.events.h},theme::fontSmall,theme::text);
  if (wave) {
    c.fillRect(g.wave,Color::rgb(0x14241f));
    track(g.wave,L"A1",take_->system ? take_->mic ? L"混音" : L"系统声音" :
          take_->mic ? L"麦克风" : settings().clickGain>0 ? L"点击提示" : L"无音频",Color::rgb(0x305846));
  }
  c.vline(x,y,g.wave.b(),line);
  double minStep=g.span*(narrow_ ? 54 : 81)/w;
  double unit=std::pow(10.,std::floor(std::log10(minStep)));
  double step=unit*(minStep/unit<=1 ? 1 : minStep/unit<=2 ? 2 : minStep/unit<=5 ? 5 : 10);
  step=std::max(1./take_->fps,step);
  for (double t=std::floor(g.start/step)*step;t<=g.start+g.span+1e-7;t+=step) {
    auto at=g.x(t);
    if (at>=x-.1f) {
      auto label=clockText(t,step<1);
      if (step<.1) label=fmt(L"%.3f",t);
      c.text(label,{std::min(at-38,r.r()-76),y,76,ruler-7},theme::fontTiny,theme::text,Align::Center);
      c.vline(at,g.ruler.b()-9,g.ruler.b(),theme::dim);
      c.vline(at,g.plot.y,g.plot.b(),theme::lineSoft);
    }
    for (int i=1;i<5;++i) {
      float tick=g.x(t+step*i/5);
      if (tick>x && tick<g.plot.r()) c.vline(tick,g.ruler.b()-4,g.ruler.b(),theme::track);
    }
  }
  c.pushClip({x,g.film.y,w,g.wave.b()-g.film.y});
  float tileWidth=std::max(43.f,film*1.86f);
  for (float col=x;col<g.film.r()-.1f;col+=tileWidth) {
    double t=g.time(col);
    drawThumb(c,{col,g.film.y+2,tileWidth,film-4},take_->path,t,true);
  }
  if (wave && info_ && !info_->pcWave.empty()) {
    auto& samples=info_->pcWave;
    for (float a=x;a<x+w;a+=2) {
      int n=std::max(0,int(g.time(a)*10));
      int end=std::min(int(samples.size()),std::max(n+1,int(g.time(a+2)*10)));
      float level=0;
      for (int j=n;j<end;++j) level=std::max(level,samples[j]);
      float h=std::max(1.f,level*10);
      c.vline(a,g.wave.cy()-h,g.wave.cy()+h,theme::ok);
    }
  } else if (wave) c.hline(x,x+w,g.wave.cy(),Color::rgb(0x335246));
  if (take_->events) {
    const auto& samples=*take_->events;
    auto it=std::lower_bound(samples.begin(),samples.end(),g.start,[](const screen::Sample& e,double t){return e.t<t;});
    float last=x-12;
    for (;it!=samples.end() && it->t<=g.start+g.span;++it) {
      if (it->action==screen::Action::Leave || it->action==screen::Action::Move || it->action==screen::Action::Up) continue;
      float pos=g.x(it->t);
      if (screen::click(it->action)) {
        Color color=it->action==screen::Action::Right ? orange : Color::rgb(0xfecb35);
        c.strokeCircle({pos,g.events.cy()},5.6f,color,1.35f);
        c.fillCircle({pos,g.events.cy()},2.8f,color);
        if (it->action==screen::Action::Double) c.strokeCircle({pos,g.events.cy()},7.6f,color,1);
        if (wave && settings().clickGain>0) c.vline(pos,g.wave.y+4,g.wave.b()-4,color);
      } else if (pos>last+2) {
        last=pos;
        c.vline(pos,g.events.cy()-2,g.events.cy()+2,it->action==screen::Action::Wheel ? theme::dim : trackColors[1]);
      }
    }
  }
  c.popClip();
  for (float v:{g.film.y,g.events.y,g.plot.y,g.wave.y}) c.hline(r.x,r.r(),v,line);
  c.pushClip({r.x,g.plot.y,r.w,g.plot.h});
  drawLanes(c,r);
  c.popClip();
  if (rangeA_>=0 || rangeB_>=0) {
    float a=clampf(g.x(rangeA_<0 ? 0 : rangeA_),x,x+w);
    float b=clampf(g.x(rangeB_<0 ? duration() : rangeB_),x,x+w);
    if (a>b) std::swap(a,b);
    c.fillRect({a,g.film.y,b-a,g.wave.b()-g.film.y},theme::accent.withAlpha(.10f));
    for (float boundary:{a,b}) c.vline(boundary,g.film.y,g.wave.b(),orange);
  }
  if (pos_>=g.start-.0001 && pos_<=g.start+g.span+.0001) {
    float head=g.x(pos_),tip=g.film.y+5;
    c.line({head,tip-2},{head,g.wave.b()-1},red,1.35f);
    path(c,{{head-7,tip-15},{head+7,tip-15},{head+7,tip-6},{head,tip},{head-7,tip-6}},red);
    c.hline(head-3.5f,head+3.5f,tip-11,kWhite);
    c.hline(head-3.5f,head+3.5f,tip-8,kWhite);
  }
  gesture({x-4,y,w+10,graphArea_.h},[this](const Event& e){graphMouse(e);},
          [this](const Event& e){graphDrag(e);},[this](const Event& e){graphUp(e);},Cursor::Cross,
          L"拖动预览，双击添加关键帧，Shift 拖选，Ctrl 拖动平移标尺");
}

void ScreenPanel::drawLanes(Canvas& c, Rect r) {
  const auto& g=graph_;
  int begin=pointerLanes_ ? screen::PointerScale : screen::Zoom;
  int end=pointerLanes_ ? screen::LaneCount : screen::PointerScale;
  for (int a=begin;a<end;++a) {
    auto row=g.row(a);
    bool enabled=take_->edit.enabled[a];
    auto color=enabled ? trackColors[a] : theme::track;
    auto& keys=take_->edit.lanes[a];
    int i=a==lane_ ? selected() : -1;
    Rect label{r.x,row.y,row.x-r.x,row.h};
    if (a==lane_) c.fillRect(label,color.withAlpha(.10f));
    if (a!=begin) c.hline(r.x,r.r(),row.y,line);
    Rect eye{label.x+6,label.cy()-10,20,20};
    c.fillEllipse({eye.cx(),eye.cy()},6.6f,4.2f,enabled ? theme::text : theme::track);
    c.fillCircle({eye.cx(),eye.cy()},3.1f,theme::chrome);
    if (enabled) c.fillCircle({eye.cx(),eye.cy()},1.3f,theme::text);
    else c.line({eye.cx()-5,eye.cy()+6},{eye.cx()+5,eye.cy()-6},theme::dim,1.2f);
    c.fillRound({eye.r()+3,label.cy()-4,8,8},1.5f,color);
    auto text=formatValue(a,take_->value(a,pos_));
    float size=narrow_ ? 10.5f : 12.f;
    c.text(laneName[a],{eye.r()+8+9,label.y,57,label.h},Font{size,500},theme::text);
    c.text(text,{label.r()-64,label.y,55,label.h},Font{size},enabled ? kWhite : theme::dim,Align::End);
    hit(label,[this,a]{lane_=a;},L"选择轨道");
    hit(eye,[this,a]{change([&]{take_->edit.enabled[a]=!take_->edit.enabled[a];});},
        enabled ? L"临时停用此曲线" : L"启用此曲线");
    c.hline(row.x,row.r(),row.cy(),fine);
    if (row.h>50) {
      c.hline(row.x,row.r(),row.y+row.h*.25f,fine);
      c.hline(row.x,row.r(),row.y+row.h*.75f,fine);
    }
    if (a==screen::Zoom && !narrow_) {
      c.text(fmt(L"%.1f×",g.maxZoom),{label.r()-49,label.y+1,40,14},theme::fontTiny,theme::dim,Align::End);
      c.text(L"1.0×",{label.r()-49,label.b()-15,40,14},theme::fontTiny,theme::dim,Align::End);
    }
    c.pushClip({row.x-5,row.y,row.w+11,row.h});
    ComPtr<ID2D1PathGeometry> stroke;
    ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(Graphics::get().d2d()->CreatePathGeometry(&stroke)) && SUCCEEDED(stroke->Open(&sink))) {
      sink->BeginFigure({row.x,g.y(a,take_->value(a,g.start))},D2D1_FIGURE_BEGIN_HOLLOW);
      for (float px=row.x+1;px<=row.r()+1;px+=1.5f) {
        auto x=std::min(px,row.r());
        sink->AddLine({x,g.y(a,take_->value(a,g.time(x)))});
      }
      sink->EndFigure(D2D1_FIGURE_END_OPEN);
      if (SUCCEEDED(sink->Close())) c.strokeGeometry(stroke.Get(),color,a==lane_?1.9f:1.45f);
    }
    if (enabled) {
      if (i>=0 && keys[i].ease==screen::Ease::Bezier && !keys[i].locked) {
        Point p{g.x(keys[i].t),g.y(a,keys[i].v)};
        for (bool incoming:{true,false}) {
          if (incoming ? i<=0 || keys[i-1].ease!=screen::Ease::Bezier : i+1>=int(keys.size())) continue;
          Point q=g.handle(a,keys,i,incoming);
          if (std::abs(q.x-p.x)<7) continue;
          c.line(p,q,color,1.15f);
          c.fillCircle(q,3.75f,color);
          c.fillCircle(q,1.9f,kWhite);
        }
      }
      auto it=std::lower_bound(keys.begin(),keys.end(),g.start-.001,[](const auto& k,double t){return k.t<t;});
      float last=row.x-15;
      for (;it!=keys.end() && it->t<=g.start+g.span+.001;++it) {
        auto x=g.x(it->t);
        bool selected=i==int(it-keys.begin());
        if (x-last<3 && !selected && !it->manual && !it->locked) continue;
        last=x;
        Point p{x,g.y(a,std::clamp(it->v,a==screen::Zoom ? 1. : a==screen::PointerScale ? .5 : 0.,limit(a)))};
        if (it->locked) {
          c.fillRound({x-4.5f,p.y-4.5f,9,9},2,color);
          c.strokeRound({x-3,p.y-8,6,7},2,color,1.4f);
          c.fillCircle(p,1.5f,theme::chrome);
        } else diamond(c,p,selected ? 7.f : it->manual ? 5.6f : 4.7f,color,selected ? kWhite : it->manual ? color : kWhite);
      }
    }
    c.popClip();
  }
}
}  // namespace app
