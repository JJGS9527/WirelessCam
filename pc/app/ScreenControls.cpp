#include "app/ScreenPanel.h"
#include "app/Dialogs.h"

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace app {
using namespace ui;
namespace {
constexpr Color tile = Color::rgb(0x242629);
constexpr Color edge = Color::rgb(0x4c5054);
constexpr Color active = Color::rgb(0xff7845);
}

void ScreenPanel::hit(Rect r, Command tap, std::wstring hint) {
  r=r.intersect(hitClip_);
  if (!r.empty()) hits_.push_back({r,std::move(tap),{},{},{},Cursor::Hand,std::move(hint)});
}
void ScreenPanel::gesture(Rect r, Gesture begin, Gesture move, Gesture end, Cursor cursor, std::wstring hint) {
  r=r.intersect(hitClip_);
  if (!r.empty()) hits_.push_back({r,{},std::move(begin),std::move(move),std::move(end),cursor,std::move(hint)});
}
const ScreenPanel::Hit* ScreenPanel::find(Point p) const {
  for (auto it=hits_.rbegin(); it!=hits_.rend(); ++it)
    if (it->box.contains(p)) return &*it;
  return nullptr;
}
bool ScreenPanel::hot(Rect r) const { return r.contains(mouse_) && hitClip_.contains(mouse_); }
Cursor ScreenPanel::cursor() const {
  if (held_) return held_->cursor;
  auto h=find(mouse_);
  return h ? h->cursor : Cursor::Arrow;
}
bool ScreenPanel::onMouseDown(const Event& e) {
  if (e.button!=0 || held_) return false;
  mouse_=e.pos;
  hoverStart_=0;
  auto h=find(mouse_);
  if (!h) return false;
  held_=*h;
  if (held_->begin) held_->begin(e);
  invalidate();
  return true;
}
void ScreenPanel::onMouseMove(const Event& e) {
  mouse_=e.pos;
  if (held_ && held_->drag) held_->drag(e);
  hoverStart_=held_ ? 0 : nowSeconds();
  invalidate();
}
void ScreenPanel::onMouseUp(const Event& e) {
  if (!held_) return;
  auto h=std::move(*held_);
  held_.reset();
  if (h.end) h.end(e);
  else if (!e.cancelled && h.tap && h.box.contains(e.pos)) h.tap();
  hoverStart_=nowSeconds();
  invalidate();
}
void ScreenPanel::onMouseLeave() {
  hoverStart_=0;
  mouse_={-1,-1};
  invalidate();
}
bool ScreenPanel::onWheel(const Event& e) {
  if (held_ || loading_ || job_) return true;
  if (graphArea_.contains(e.pos) && editing_ && take_) {
    if (e.shift || e.horizontal) {
      from_=std::clamp(from_-span_*.11*e.wheel,0.,std::max(0.,duration()-span_));
    } else graphZoom(std::pow(1.25,e.wheel),e.pos.x);
  } else if (settingsArea_.contains(e.pos)) {
    settingsScroll_=clampf(settingsScroll_-36*e.wheel,0,settingsMax_);
  } else if (historyList_.contains(e.pos)) {
    historyOffset_=std::clamp(historyOffset_+(e.wheel<0?1:-1),0,std::max(0,int(history_.size())-1));
  } else if (sourceList_.contains(e.pos)) {
    sourceOffset_=std::clamp(sourceOffset_+(e.wheel<0?1:-1),0,std::max(0,int(sources_.size())-1));
  } else if (image_.contains(e.pos) && editing_ && take_ && !original_) {
    pause();
    change([&]{
      lane_=screen::Zoom; pointerLanes_=false;
      keyValue(lane_,take_->value(lane_,pos_)+e.wheel*(e.ctrl?.01:.05));
    });
  } else return false;
  invalidate();
  return true;
}

void ScreenPanel::popup(Rect box, std::vector<std::wstring> names, int index, Choice pick) {
  if (names.empty() || !window()) return;
  auto ws=window()->clientSize();
  int limit=std::max(4,std::min(16,int((ws.h-16)/PopupList::kItemHeight)-2));
  int page=std::max(0,index)/limit;
  int first=page*limit, count=std::min(limit,int(names.size())-first);
  if (count<1) return;
  int offset=first ? 1 : 0;
  std::vector<std::wstring> items;
  if (offset) items.emplace_back(L"↑   上一页");
  items.insert(items.end(),names.begin()+first,names.begin()+first+count);
  if (first+count<int(names.size())) items.emplace_back(L"↓   下一页");
  float height=float(items.size())*PopupList::kItemHeight+2*PopupList::kPad;
  float width=std::min(ws.w-10,std::max(144.f,box.w));
  Rect frame{clampf(box.x,4,ws.w-width-4),box.b()+2,width,height};
  if (frame.b()>ws.h-4) frame.y=std::max(4.f,box.y-height-2);
  auto list=std::make_unique<PopupList>(std::move(items),index<0 ? -1 : index-first+offset,
      [this,box,names=std::move(names),first,count,offset,pick=std::move(pick)](int i){
        i-=offset;
        if (i<0 || i>=count) popup(box,names,first+i,pick);
        else pick(first+i);
        invalidate();
      },theme::fontSmall);
  list->setBounds(frame);
  window()->openPopup(std::move(list));
}
void ScreenPanel::number(std::wstring titleText, double value, double low, double high,
                         int decimals, SetValue set) {
  if (high<low+.00000001) {
    tell(L"当前范围无法调整，请检查输出尺寸、画质上限或相邻关键帧。");
    return;
  }
  pause();
  InputDialogOptions options;
  options.title=std::move(titleText);
  options.initial=fmt(L"%.*f",decimals,value);
  options.message=fmt(L"可输入 %.*f 至 %.*f",decimals,low,decimals,high);
  options.allowChar=[](wchar_t ch){return (ch>=L'0' && ch<=L'9') || ch==L'.' || ch==L'-';};
  options.maxLength=14;
  showInputDialog(*window(),options,[this,low,high,decimals,set=std::move(set)](const std::wstring& text,std::wstring& error) {
    wchar_t* end=nullptr;
    double value=std::wcstod(text.c_str(),&end);
    if (!std::isfinite(value) || end==text.c_str() || *end || value<low-1e-6 || value>high+1e-6) {
      error=L"请输入范围内的数字。";
      return false;
    }
    double k=std::pow(10.,decimals);
    set(std::clamp(std::round(value*k)/k,low,high));
    invalidate();
    return true;
  });
}

void ScreenPanel::button(Canvas& c, Rect r, std::wstring_view text, Icon icon, Command tap,
                         bool on, bool enabled, std::wstring hint) {
  bool over=enabled && hot(r);
  auto color=!enabled ? theme::dim.fade(.48f) : on ? active : over ? kWhite : theme::text;
  bool plain=text.empty();
  if (!plain || over || on) {
    c.fillRound(r,3,over ? theme::hover : on ? active.withAlpha(.09f) : tile);
    if (!plain) c.strokeRound(r,3,on ? active : over ? theme::dim : edge);
  }
  if (icon!=Icon::None) {
    float x=plain ? r.cx()-7 : r.cx()-std::min(r.w*.5f-5,(20+float(text.size())*12)*.5f);
    c.icon(icon,{x,r.cy()-7,14,14},color);
  }
  if (!plain) {
    float pad=icon==Icon::None ? 0.f : 17.f;
    c.text(text,{r.x+pad,r.y,r.w-pad,r.h},theme::fontSmall,color,Align::Center);
  }
  if (enabled) hit(r,std::move(tap),std::move(hint));
}
void ScreenPanel::field(Canvas& c, Rect r, std::wstring_view value, Command tap, bool enabled, bool arrow) {
  bool over=enabled && hot(r);
  c.fillRound(r,3,over ? theme::barActive : Color::rgb(0x1e2022));
  c.strokeRound(r,3,over ? theme::accent : edge);
  auto fg=enabled ? theme::text : theme::dim;
  c.text(value,r.inset({8,0,arrow ? 21.f : 5.f,0}),theme::fontSmall,fg);
  if (arrow) c.icon(Icon::Chevron,{r.r()-17,r.cy()-5.5f,11,11},fg);
  if (enabled) hit(r,std::move(tap));
}
void ScreenPanel::select(Canvas& c, Rect r, std::vector<std::wstring> items, int index, Choice change, bool enabled) {
  std::wstring label=index>=0 && index<int(items.size()) ? items[index] : L"选择…";
  field(c,r,label,[this,r,items=std::move(items),index,change=std::move(change)]{popup(r,items,index,change);},enabled);
}
void ScreenPanel::tabs(Canvas& c, Rect r, const std::vector<std::wstring>& names, int index,
                       Choice pick, bool segmented, bool enabled) {
  if (segmented) {
    c.fillRound(r,4,theme::barActive);
    c.strokeRound(r,4,theme::lineSoft);
  }
  float width=r.w/std::max(1,int(names.size()));
  for (int i=0;i<int(names.size());++i) {
    Rect a{r.x+i*width,r.y,width,r.h};
    bool on=i==index;
    auto text=on ? kWhite : enabled ? theme::text : theme::dim;
    if (segmented && on) c.fillRound(a.inset(1),3,theme::hover);
    else if (enabled && hot(a)) c.fillRound(a.inset(1),3,theme::lineSoft);
    c.text(names[i],a,on ? theme::fontBold : Font{13},text,Align::Center);
    if (on) c.fillRound({a.x+5,a.b()-2.5f,a.w-10,2.5f},1,active);
    if (enabled) hit(a,[pick,i]{pick(i);});
  }
}
void ScreenPanel::toggle(Canvas& c, Rect r, std::wstring_view label, bool on, Command tap, bool enabled, Color color) {
  float w=31, h=16;
  c.text(label,{r.x,r.y,r.w-w-5,r.h},Font{13},enabled ? theme::text : theme::dim);
  Rect box{r.r()-w,r.cy()-h*.5f,w,h};
  c.fillRound(box,h*.5f,(on ? color : theme::track).fade(enabled ? 1.f : .65f));
  c.fillCircle({on ? box.r()-8 : box.x+8,r.cy()},6.6f,kWhite.fade(enabled ? 1.f : .7f));
  if (enabled && hot(r)) c.strokeRound(box.inset(-1),9,kWhite.withAlpha(.58f));
  if (enabled) hit(r,std::move(tap));
}
void ScreenPanel::slider(Canvas& c, Rect r, std::wstring label, double screen::Settings::* member,
                         double low, double high, int decimals, std::wstring unit) {
  double factor=unit==L"%" ? 100 : 1;
  auto value=settings().*member;
  bool enabled=!recording();
  float left=std::min(85.f,std::max(69.f,r.w*.26f));
  float x=r.x+left,y=r.cy(),w=std::max(10.f,r.w-left-85);
  Rect bar{x-5,r.y,w+10,r.h};
  Rect input{r.r()-72,y-11,72,22};
  auto pos=x+w*clampf(float((value-low)/(high-low)),0,1);
  c.text(label,{r.x,r.y,left-3,r.h},theme::fontSmall,theme::text);
  c.fillRound({x,y-1.5f,w,3},1.5f,theme::track);
  c.fillRound({x,y-1.5f,pos-x,3},1.5f,active);
  c.fillCircle({pos,y},enabled && hot(bar) ? 5.4f : 4.4f,kWhite);
  auto fmtValue=fmt(L"%.*f%s",decimals,value*factor,unit.c_str());
  field(c,input,fmtValue,[=,this]{
    number(label+L"   "+unit,value*factor,low*factor,high*factor,decimals,[=,this](double v) {
      change([&]{settings().*member=v/factor;});
    });
  },enabled,false);
  if (!enabled) return;
  auto set=[=,this](const Event& e){
    double raw=std::lerp(low,high,double(clampf((e.pos.x-x)/w,0,1)));
    double k=std::pow(10.,decimals)*factor;
    settings().*member=std::clamp(std::round(raw*k)/k,low,high);
    invalidate();
  };
  gesture(bar,[this,set](const Event& e){beginEdit();set(e);},set,
    [=,this](const Event& e){if (!e.cancelled) set(e); else settings().*member=value;commit(e.cancelled);},Cursor::SizeWE);
}
void ScreenPanel::diamond(Canvas& c, Point p, float size, Color color, Color fill) {
  path(c,{{p.x,p.y-size},{p.x+size,p.y},{p.x,p.y+size},{p.x-size,p.y}},color);
  size-=1.45f;
  if (size>0 && fill.a>0) path(c,{{p.x,p.y-size},{p.x+size,p.y},{p.x,p.y+size},{p.x-size,p.y}},fill);
}
void ScreenPanel::path(Canvas& c, const std::vector<Point>& p, Color color) {
  if (p.size()<3) return;
  ComPtr<ID2D1PathGeometry> shape;
  ComPtr<ID2D1GeometrySink> sink;
  if (FAILED(Graphics::get().d2d()->CreatePathGeometry(&shape)) || FAILED(shape->Open(&sink))) return;
  sink->BeginFigure({p.front().x,p.front().y},D2D1_FIGURE_BEGIN_FILLED);
  for (size_t i=1;i<p.size();++i) sink->AddLine({p[i].x,p[i].y});
  sink->EndFigure(D2D1_FIGURE_END_CLOSED);
  if (SUCCEEDED(sink->Close())) c.fillGeometry(shape.Get(),color);
}
void ScreenPanel::title(Canvas& c, Rect r, std::wstring_view label) {
  c.text(label,r,theme::fontBold,kWhite);
}
}  // namespace app
