#include "app/TimelinePanel.h"
#include "app/DemoScene.h"

#include "app/Dialogs.h"
#include "app/Editor.h"
#include "ui/Window.h"

#include <algorithm>
#include <cmath>

namespace app {

using namespace ui;

namespace {
constexpr Color red = Color::rgb(0xf44242);
constexpr Color gold = Color::rgb(0xffc950);
constexpr Color blue = Color::rgb(0x94c4f4);
constexpr Color green = Color::rgb(0x80e8a6);
constexpr Color teal = Color::rgb(0x70d6c1);
constexpr float kHead = 120, kRuler = 29, kMarks = 29, kScroll = 15;
constexpr double kPad = 24;

struct Tracks {
  Rect ruler, marks, picture, main, phone, scroll;
  explicit Tracks(Rect b) {
    float x = b.x + kHead, w = std::max(1.f, b.w - kHead);
    float h = std::max(3.f, b.h - kRuler - kMarks - kScroll), v = std::round(h * 0.46f);
    float a = (h - v) * 0.5f;
    ruler = {x, b.y, w, kRuler};
    marks = {x, ruler.b(), w, kMarks};
    picture = {x, marks.b(), w, v};
    main = {x, picture.b(), w, a};
    phone = {x, main.b(), w, a};
    scroll = {x, phone.b(), w, kScroll};
  }
};

// mm:ss.xxx, hh:mm:ss.xxx or an absolute number of seconds. Reject partial numbers.
bool parseTime(std::wstring text, double& out) {
  if (text.empty() || text.find_first_not_of(L"0123456789.:") != std::wstring::npos) return false;
  size_t a = 0;
  out = 0;
  for (int part = 0; part < 3; ++part) {
    size_t end = text.find(L':', a);
    auto token = text.substr(a, end - a);
    if (token.empty() || (end != std::wstring::npos && token.find(L'.') != std::wstring::npos)) return false;
    wchar_t* tail = nullptr;
    double v = wcstod(token.c_str(), &tail);
    if (*tail || !std::isfinite(v) || (part && v >= 60)) return false;
    out = out * 60 + v;
    if (end == std::wstring::npos) return true;
    a = end + 1;
  }
  return false;
}
}  // namespace

class TimelineView : public Widget {
 public:
  TimelineView(Model& model, Editor& editor, media::Thumbnails& thumbs, TimelinePanel& panel)
      : m_(model), editor_(editor), thumbs_(thumbs), panel_(panel) {}

  void fit() {
    zoomed_ = false;
    scroll_ = 0;
    pps_ = fitScale();
    lastWidth_ = bounds().w;
    fitLength_ = m_.timelineLength();
    invalidate();
  }

  void zoomBy(double factor) {
    auto r = tracks().ruler;
    float px = xOf(m_.playhead);
    zoom(factor, px < r.x || px >= r.r() ? r.cx() : px);
  }

  bool cancelDrag() {
    if (mode_ == Mode::None) return false;
    if (mode_ == Mode::Seek) editor_.finishScrub();
    if (editor_.dragging()) editor_.endDrag(true);
    mode_ = Mode::None;
    slot_ = -1;
    invalidate();
    return true;
  }

  int mediaDrop(Point p, bool finish) {
    auto rows = tracks();
    auto r = rows.ruler;
    int slot = -1;
    if (mode_ == Mode::None && p.x >= r.x - 5 && p.x < r.r() && p.y >= r.y &&
        p.y < rows.scroll.y && editor_.canEdit(true) && !editor_.importing()) {
      slot = insertionSlot(p.x);
      mouse_ = p;
    }
    mediaSlot_ = finish ? -1 : slot;
    invalidate();
    return slot;
  }

  void paint(Canvas& c) override {
    auto rows = tracks();
    Rect r = rows.ruler, b = bounds();
    double length = m_.timelineLength();
    if (mode_ == Mode::None) {
      // Keep the ruler steady when nudging a cut, refit after a substantial removal.
      bool refit = length > fitLength_ + 1e-3 || length < fitLength_ * 0.9;
      if (fitLength_ < 0 || (m_.takes.empty() && (fitLength_ != 0 || lastWidth_ != b.w || zoomed_)) ||
          (!zoomed_ && !m_.recording() && (b.w != lastWidth_ || refit))) fit();
      if (zoomed_ && !m_.recording()) pps_ = std::max(pps_, fitScale());
      clampScroll();
      if (m_.recording() || m_.playing || lastHead_ != m_.playhead || lastWidth_ != b.w) follow();
    }
    lastHead_ = m_.playhead;
    lastWidth_ = b.w;

    c.fillRect({b.x, b.y, kHead, b.h}, Color::rgb(0x252628));
    c.fillRect({r.x, b.y, r.w, b.h}, Color::rgb(0x18191a));
    c.fillRect(r, Color::rgb(0x303133));
    c.fillRect(rows.marks, Color::rgb(0x1f2022));
    c.vline(r.x, b.y, b.b(), theme::line);
    for (auto lane : {rows.marks, rows.picture, rows.main, rows.phone, rows.scroll})
      c.hline(b.x, b.r(), lane.y, theme::line);
    c.text(clockText(m_.playhead, true), {b.x + 4, b.y, kHead - 8, kRuler}, theme::timecode, theme::text, Align::Center);
    auto laneName = [&](Rect lane, const wchar_t* code, const wchar_t* name, Color color) {
      Rect badge{b.x + 10, lane.cy() - 9, 24, 18};
      c.fillRound(badge, 2, {color.r, color.g, color.b, 0.15f});
      c.text(code, badge, Font{10, 600}, color, Align::Center);
      c.text(name, {badge.r() + 7, lane.y, kHead - 44, lane.h}, theme::fontSmall, theme::text);
    };
    laneName(rows.marks, L"M", L"标记  ＋", gold);
    laneName(rows.picture, L"V1", L"画面", blue);
    laneName(rows.main, L"A1", L"主音轨", green);
    laneName(rows.phone, L"A2", L"手机原声", teal);

    c.pushClip({r.x, b.y, r.w, rows.scroll.y - b.y});
    paintRuler(c, rows);
    marks_.clear();
    if (m_.takes.empty()) {
      if (mediaSlot_ < 0) c.text(L"从媒体池拖入视频，或按 Ctrl+O 打开", rows.picture, theme::fontBase, theme::dim, Align::Center);
    } else {
      int first = m_.takeAt(scroll_);
      for (int i = first; i >= 0 && i < static_cast<int>(m_.takes.size()); ++i) {
        const auto& t = m_.takes[i];
        if (xOf(t.start) >= r.r()) break;
        paintTake(c, rows, t, i);
        for (const auto& mark : t.markers) {
          if (!t.contains(mark)) continue;
          double time = t.start + (mark.srcTime - t.in);
          float x = xOf(time);
          if (x < r.x - 1 || x > r.r()) continue;
          auto w = std::min(142.f, Graphics::get().measure(mark.text, theme::fontTiny).w + 17);
          marks_.push_back({{x, rows.marks.cy() - 9, w, 18}, time, mark.text, i});
        }
      }
      paintMarkers(c, rows);
    }
    if (mediaSlot_ >= 0 || (mode_ == Mode::Move && slot_ >= 0)) {
      float x = std::clamp(xOf(slotTime(mediaSlot_ >= 0 ? mediaSlot_ : slot_)), r.x + 2, r.r() - 2);
      c.fillRound({x - 2, rows.picture.y + 1, 4, rows.phone.b() - rows.picture.y - 2}, 2, blue);
      c.fillCircle({x, rows.picture.y + 3}, 4, blue);
      if (mediaSlot_ >= 0 || (take_ >= 0 && take_ < static_cast<int>(m_.takes.size()))) {
        Rect tag{std::clamp(mouse_.x - 52, r.x, r.r() - 104), rows.picture.cy() - 13, 104, 26};
        c.fillRound(tag, 5, theme::accent);
        int target = slot_ > take_ ? slot_ : slot_ + 1;
        auto label = mediaSlot_ >= 0 ? fmt(L"插入第 %d 段", mediaSlot_ + 1) : fmt(L"移到第 %d 段", target);
        c.text(label, tag, theme::fontSmall, kWhite, Align::Center);
      }
    }
    float x = xOf(m_.playhead);
    if (mode_ == Mode::Seek && !m_.takes.empty()) {
      const auto& take = m_.takes[m_.takeAt(m_.playhead)];
      double src = std::clamp(take.in + m_.playhead - take.start, take.in, std::max(take.in, take.out() - 1e-4));
      std::wstring text = precision_ ? L"逐帧" : L"Ctrl 拖动逐帧";
      if (take.info) text += fmt(L"  ·  素材第 %d 帧", take.info->frameAt(src) + 1);
      float w = Graphics::get().measure(text, theme::fontTiny).w + 18;
      float left = x + 12 + w <= r.r() ? x + 12 : x - 12 - w;
      Rect tip{std::clamp(left, r.x, std::max(r.x, r.r() - w)), rows.marks.cy() - 10, w, 20};
      c.fillRound(tip, 4, Color::rgb(0x373d48));
      c.text(text, tip, theme::fontTiny, precision_ ? blue : kWhite, Align::Center);
    }
    if (hovered() && mode_ == Mode::None && mouse_.x >= r.x && mouse_.y < rows.scroll.y &&
        std::abs(x - mouse_.x) > 10 && tOf(mouse_.x) <= length) {
      c.vline(mouse_.x, r.b() - 7, rows.phone.b(), Color::rgb(0xffffff, 0.38f));
      Rect tip{std::clamp(mouse_.x - 40, r.x, r.r() - 80), r.y + 1, 80, 19};
      c.fillRound(tip, 4, Color::rgb(0x373d48));
      c.text(clockText(m_.framePosition(tOf(mouse_.x)), true), tip, theme::fontTiny, kWhite, Align::Center);
    }
    c.popClip();
    // Draw outside the content clip so the whole pentagon is visible at time zero.
    if (x >= r.x - 0.5f && x <= r.r() + 0.5f) paintHead(c, rows, x);
    Rect bar = thumb(rows);
    c.fillRound({r.x, bar.y, r.w, bar.h}, bar.h / 2, Color::rgb(0x242527));
    c.fillRound(bar, bar.h / 2, mode_ == Mode::Scroll ? blue :
                (hovered() && rows.scroll.contains(mouse_) ? Color::rgb(0x828487) : Color::rgb(0x535457)));
  }

  Cursor cursor() const override {
    if (trimming()) return Cursor::SizeWE;
    if (mode_ != Mode::None) return Cursor::Hand;
    if (overHead(mouse_)) return Cursor::Hand;
    if (mouse_.x < tracks().ruler.x) return mouse_.y < tracks().picture.y ? Cursor::Hand : Cursor::Arrow;
    auto h = hit(mouse_);
    return h.kind == Mode::In || h.kind == Mode::Out ? Cursor::SizeWE : Cursor::Hand;
  }

  bool onMouseDown(const MouseEvent& event) override {
    if (event.button != 0 || mode_ != Mode::None) return false;
    mouse_ = event.pos;
    auto rows = tracks();
    bool handle = overHead(mouse_, event.ctrl);
    if (mouse_.x < rows.ruler.x && !handle) {
      if (mouse_.y < rows.ruler.b()) panel_.goTo();
      else if (mouse_.y < rows.marks.b()) panel_.marker();
      return true;
    }
    if (m_.takes.empty()) return true;
    if (rows.scroll.contains(mouse_)) {
      auto bar = thumb(rows);
      mode_ = Mode::Scroll;
      downX_ = bar.contains(mouse_) ? mouse_.x - bar.x : bar.w / 2;
      scrollTo(mouse_.x);
      return true;
    }
    if (m_.recording()) {
      window()->toast(L"停止录制后可以回放和剪辑。");
      return true;
    }
    panel_.onPreview();
    if (editor_.playing()) editor_.pause();
    downX_ = mouse_.x;
    dragScroll_ = scroll_;
    precision_ = event.ctrl;
    stepX_ = downX_;
    if (handle) {
      if (mouse_.y >= rows.picture.y) {
        int take = hit(mouse_).take;
        if (take >= 0) m_.selectedTake = take;
      }
      mode_ = Mode::Seek;
      grabOffset_ = mouse_.x - xOf(m_.playhead);
      return true;
    }
    if (rows.marks.contains(mouse_)) {
      for (const auto& mark : marks_) {
        if (!mark.rect.contains(mouse_)) continue;
        m_.selectedTake = mark.take;
        editor_.seek(mark.time);
        if (event.clicks == 2) panel_.marker();
        return true;
      }
      if (event.clicks == 2) {
        scrub(mouse_.x);
        panel_.marker();
        return true;
      }
    }
    auto h = hit(mouse_);
    take_ = h.take;
    if (h.kind == Mode::In || h.kind == Mode::Out) {
      if (!editor_.canEdit()) return true;
      editor_.beginDrag();
      m_.selectedTake = take_;
      const auto& t = m_.takes[take_];
      originalIn_ = t.in;
      originalOut_ = t.out();
      mode_ = h.kind;
      showEdge();
      return true;
    }
    grabOffset_ = 0;
    mode_ = h.kind;
    if (mode_ == Mode::Press) m_.selectedTake = take_;
    scrub(mouse_.x);
    return true;
  }

  void onMouseMove(const MouseEvent& event) override {
    float previousX = mouse_.x;
    mouse_ = event.pos;
    if (mode_ == Mode::None) return invalidate();
    if (mode_ == Mode::Scroll) return scrollTo(mouse_.x);
    if (mode_ == Mode::Press && std::abs(mouse_.x - downX_) >= 2.999f) {
      if (m_.takes.size() == 1 || precision_) {
        mode_ = Mode::Seek;
      } else if (std::abs(mouse_.x - downX_) > 7 && editor_.canEdit(true)) {
        mode_ = Mode::Move;
        editor_.beginDrag();
      }
    }
    auto r = tracks().ruler;
    if (mode_ == Mode::Seek) {
      // A fitted timeline can have many source frames per pixel. Ctrl moves
      // relative to the grab point, counting real VFR frames across cuts.
      if (precision_ != event.ctrl) {
        precision_ = event.ctrl;
        stepX_ = previousX;
        grabOffset_ = previousX - xOf(m_.playhead);
      }
      if (precision_) {
        constexpr float step = 3.f;
        // Normalized panel coordinates can round 3 DIPs to 2.99998 at a
        // non-integer grab point. Keep the residual, tolerating only float noise.
        float dx = mouse_.x - stepX_;
        int frames = static_cast<int>((dx + std::copysign(.001f, dx)) / step);
        if (frames) {
          editor_.stepFrames(frames, true);
          stepX_ += frames * step;
          if (xOf(m_.playhead) < r.x || xOf(m_.playhead) > r.r()) follow();
        }
        return invalidate();
      }
    }
    if (mode_ != Mode::Press && maxScroll() > 0) {
      if (mouse_.x < r.x) scroll_ -= std::min(32.f, r.x - mouse_.x) / pps_;
      if (mouse_.x > r.r()) scroll_ += std::min(32.f, mouse_.x - r.r()) / pps_;
      clampScroll();
    }
    if (trimming()) {
      double dt = (mouse_.x - downX_) / pps_ + scroll_ - dragScroll_;
      editor_.dragTrim(take_, originalIn_ + (mode_ == Mode::In ? dt : 0), originalOut_ + (mode_ == Mode::Out ? dt : 0));
      showEdge();
    } else if (mode_ == Mode::Move) {
      slot_ = insertionSlot(mouse_.x);
    } else if (mode_ == Mode::Seek) {
      scrub(mouse_.x - grabOffset_, panel_.snapping() && !event.shift);
    }
    invalidate();
  }

  void onMouseUp(const MouseEvent& event) override {
    if (event.cancelled) {
      cancelDrag();
      return;
    }
    if (mode_ == Mode::Seek) {
      // A browser or Windows can coalesce the last move into button-up.
      if (event.pos.x != mouse_.x) onMouseMove(event);
      editor_.finishScrub();
    }
    if (mode_ == Mode::Move && slot_ >= 0) editor_.dragMove(take_, slot_ > take_ ? slot_ - 1 : slot_);
    if (editor_.dragging()) editor_.endDrag();
    if (mode_ == Mode::Move || trimming()) follow();
    mode_ = Mode::None;
    slot_ = -1;
    invalidate();
  }

  bool onWheel(const MouseEvent& e) override {
    if (mode_ != Mode::None || m_.takes.empty()) return true;
    if (e.ctrl) zoom(std::pow(1.25, std::clamp(e.wheel, -8.f, 8.f)), e.pos.x);
    else {
      scroll_ += (e.horizontal ? 1 : -1) * e.wheel * 80 / pps_;
      clampScroll();
    }
    invalidate();
    return true;
  }

 private:
  enum class Mode { None, Seek, Scroll, Press, Move, In, Out };
  struct Hit { Mode kind = Mode::Seek; int take = -1; };
  struct Mark { Rect rect; double time; std::wstring text; int take; };

  Tracks tracks() const { return Tracks(bounds()); }
  float xOf(double t) const { return bounds().x + kHead + static_cast<float>((t - scroll_) * pps_); }
  double tOf(float x) const { return scroll_ + (x - (bounds().x + kHead)) / pps_; }
  bool trimming() const { return mode_ == Mode::In || mode_ == Mode::Out; }

  bool overHead(Point p, bool ctrl = false) const {
    auto rows = tracks();
    float x = xOf(m_.playhead);
    if (m_.takes.empty() || x < rows.ruler.x - .5f || x > rows.ruler.r() + .5f) return false;
    if (p.y < rows.ruler.b()) return std::abs(p.x - x) <= 10;
    if (p.y < rows.picture.y || p.y >= rows.scroll.y || std::abs(p.x - x) > 3) return false;
    // The trim handles keep priority at a cut. Ctrl always grabs the stem.
    auto h = hit(p);
    return ctrl || (h.kind != Mode::In && h.kind != Mode::Out);
  }

  void scrub(float x, bool magnet = false) {
    double time = std::clamp(tOf(x), 0.0, m_.timelineLength());
    if (magnet && !m_.takes.empty()) {
        // At fit zoom a single pixel can cover several frames. Keep a marker
        // between integer mouse positions reachable, without trapping the head
        // for many pixels on either side. Ctrl bypasses magnets entirely.
      const auto& take = m_.takes[m_.takeAt(time)];
      double src = take.in + time - take.start;
        float best = std::clamp(static_cast<float>(pps_ * m_.frameDuration(take, src) * 0.75), .501f, 6.f);
      auto trySnap = [&](double at) {
        float distance = std::abs(x - xOf(at));
        if (distance < best) { time = at; best = distance; }
      };
      int i = m_.takeAt(time);
      if (i >= 0) {
        auto& t = m_.takes[i];
        trySnap(t.start);
        trySnap(t.start + t.length);
      }
      for (const auto& mark : marks_) trySnap(mark.time);
    }
    editor_.seek(m_.framePosition(time), mode_ == Mode::Seek);
  }

  void showEdge() {
    if (take_ < 0 || take_ >= static_cast<int>(m_.takes.size())) return;
    const auto& t = m_.takes[take_];
    editor_.seek(mode_ == Mode::In ? t.start : t.start + std::max(0.0, m_.frameStart(t, t.out() - 1e-4) - t.in));
  }

  Hit hit(Point p) const {
    auto rows = tracks();
    if (p.x < rows.picture.x || p.y < rows.picture.y || p.y >= rows.scroll.y) return {};
    int i = m_.takeAt(tOf(p.x));
    if (i < 0) return {};
    const auto& t = m_.takes[i];
    float start = xOf(t.start), end = xOf(t.start + t.length);
    float edge = std::min(6.f, (end - start) / 3);
    if (t.live || p.x > end + 1) return {};
    if (m_.demo || t.info) {
      if (p.x < start + edge) return {Mode::In, i};
      if (p.x >= end - edge) return {Mode::Out, i};
    }
    return {Mode::Press, i};
  }

  int insertionSlot(float x) const {
    double time = tOf(x);
    int at = m_.takeAt(time);
    if (at < 0) return 0;
    return at + (time >= m_.takes[at].start + m_.takes[at].length / 2 ? 1 : 0);
  }

  double slotTime(int i) const {
    return i >= static_cast<int>(m_.takes.size()) ? m_.timelineLength() : m_.takes[i].start;
  }

  double fitScale() const {
    double length = m_.takes.empty() ? 60 : std::max(0.1, m_.timelineLength());
    return std::max(1.e-6, (tracks().ruler.w - kPad) / length);
  }

  double maxScroll() const { return std::max(0.0, m_.timelineLength() - (tracks().ruler.w - kPad) / pps_); }
  void clampScroll() { scroll_ = std::clamp(scroll_, 0.0, maxScroll()); }

  void zoom(double factor, float anchor) {
    if (m_.takes.empty()) return;
    auto r = tracks().ruler;
    anchor = std::clamp(anchor, r.x, r.r());
    double time = tOf(anchor), lo = fitScale();
    pps_ = std::clamp(pps_ * factor, lo, std::max(lo, 2400.0));
    zoomed_ = pps_ > lo + 1e-6;
    scroll_ = time - (anchor - r.x) / pps_;
    clampScroll();
    invalidate();
  }

  void follow() {
    auto r = tracks().ruler;
    double at = m_.recording() ? m_.timelineLength() : m_.playhead;
    float x = xOf(at);
    if (x < r.x + 10 || x > r.r() - 12)
      scroll_ = at - (m_.recording() ? r.w - 32 : r.w * 0.25) / pps_;
    clampScroll();
  }

  Rect thumb(const Tracks& rows) const {
    Rect s = rows.scroll;
    double max = maxScroll();
    float w = max <= 0 ? s.w : std::max(32.f, static_cast<float>(s.w * s.w / (s.w + max * pps_)));
    float x = max > 0 ? static_cast<float>(scroll_ / max) * (s.w - w) : 0;
    return {s.x + x, s.cy() - 3, w, 6};
  }

  void scrollTo(float x) {
    auto rows = tracks();
    scroll_ = maxScroll() * (x - rows.scroll.x - downX_) / std::max(1.f, rows.scroll.w - thumb(rows).w);
    clampScroll();
    invalidate();
  }
  void paintHead(Canvas& c, const Tracks& rows, float x) {
    // A physical-pixel aligned stem and a five-sided tab, both centred on the same frame.
    float px = c.snap(x), top = c.snap(rows.ruler.y + 3);
    if (!head_) {
      ComPtr<ID2D1PathGeometry> g;
      ComPtr<ID2D1GeometrySink> s;
      if (SUCCEEDED(Graphics::get().d2d()->CreatePathGeometry(&g)) && SUCCEEDED(g->Open(&s))) {
        s->BeginFigure({-8, 0}, D2D1_FIGURE_BEGIN_FILLED);
        s->AddLine({8, 0});
        s->AddLine({8, 11});
        s->AddLine({0, 18});
        s->AddLine({-8, 11});
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(s->Close())) head_ = g;
      }
    }
    bool active = mode_ == Mode::Seek || (hovered() && overHead(mouse_));
    Color tint = active ? Color::rgb(0xff6a5e) : red;
    float bottom = rows.scroll.y;
    float half = c.px();
    c.fillRect({px - 2 * half, top + 15, 4 * half, bottom - top - 15}, Color::rgb(0x080a0e, 0.7f));
    c.fillRect({px - half, top + 15, 2 * half, bottom - top - 15}, tint);
    if (!head_) return;
    c.pushTransform(D2D1::Matrix3x2F::Translation(px, top));
    c.strokeGeometry(head_.Get(), Color::rgb(0x0f1014, 0.85f), 2.6f);
    c.fillGeometry(head_.Get(), tint);
    c.strokeGeometry(head_.Get(), Color::rgb(0xff9590), c.px());
    c.hline(-4, 4, 5, Color::rgb(0xffffff, 0.95f));
    c.hline(-4, 4, 8, Color::rgb(0xffffff, 0.95f));
    c.popTransform();
  }

  void paintRuler(Canvas& c, const Tracks& rows) {
    auto r = rows.ruler;
    double major = 0.05;
    for (double s : {0.05, 0.1, 0.2, 0.5, 1., 2., 5., 10., 15., 30., 60., 120., 300., 600., 1200., 1800., 3600.}) {
      major = s;
      if (major * pps_ >= 78) break;
    }
    while (major * pps_ < 78) major *= 2;
    int divisions = major == 15 || major == 30 || major == 60 ? 6 : 5;
    double minor = major / divisions;
    int64_t first = static_cast<int64_t>(std::floor(scroll_ / minor));
    double right = tOf(r.r());
    float head = xOf(m_.playhead);
    for (int64_t i = first; i * minor <= right; ++i) {
      double time = i * minor;
      float x = xOf(time);
      bool label = i % divisions == 0;
      c.vline(x, r.b() - (label ? 9 : 4), r.b(), label ? Color::rgb(0x737b8b) : Color::rgb(0x414752));
      if (!label) continue;
      c.vline(x, rows.marks.y, rows.scroll.y, Color::rgb(0xffffff, 0.046f));
      auto text = clockText(time, major < 1);
      float w = std::ceil(Graphics::get().measure(text, theme::fontTiny).w) + 2;
      float tx = x + 4;
      if (head >= tx - 10 && head < tx + w + 10) {
        if (head > x + 10) continue;
        tx = head + 12;
      }
      if (tx + w < r.r()) c.text(text, {tx, r.y + 2, w, 15}, theme::fontTiny, Color::rgb(0xa7b0bf));
    }
  }

  void paintMarkers(Canvas& c, const Tracks& rows) {
    for (size_t i = 0; i < marks_.size(); ++i) {
      auto& mark = marks_[i];
      Rect& r = mark.rect;
      float next = i + 1 < marks_.size() ? marks_[i + 1].rect.x : rows.marks.r();
      r.w = std::max(1.f, std::min(r.w, next - r.x - 3));
      c.vline(r.x, r.b(), rows.phone.b() - 3, Color::rgb(0xffcd6d, 0.36f));
      c.fillRound(r, 3, hovered() && r.contains(mouse_) ? Color::rgb(0x62491f) : Color::rgb(0x423520));
      c.fillRound({r.x, r.y, 2, r.h}, 1, gold);
      if (r.w >= 22) c.text(mark.text, {r.x + 6, r.y, r.w - 9, r.h}, theme::fontTiny, gold);
    }
  }

  void paintWave(Canvas& c, Rect r, const Take& take, bool phone, bool active, Color color) {
    const auto& wave = take.wave(phone);
    Color ink = color;
    if (!active) ink.a = 0.43f;
    Color bed = phone ? Color::rgb(0x17483e) : Color::rgb(0x194d32);
    c.fillRound(r, 2, active ? bed : mix(theme::field, bed, 0.42f));
    c.strokeRound(r, 2, {ink.r, ink.g, ink.b, active ? 0.5f : 0.17f});
    auto visible = r.intersect(c.clipRect());
    if (visible.w < 2) return;
    float cy = c.snap(r.cy()), amp = std::max(1.f, r.h * 0.5f - 4);
    c.hline(visible.x, visible.r(), cy, {ink.r, ink.g, ink.b, 0.26f});
    if (wave.empty() || take.length <= 0) {
      if (visible.w > 80) {
        const wchar_t* label = !take.error.empty() ? L"素材不可用" : !take.info ? L"等待音频" :
                               phone ? L"无第二音轨" : take.info->pcAudio < 0 ? L"无音频" : L"正在读取波形";
        c.text(label, visible, theme::fontTiny, theme::dim, Align::Center);
      }
      return;
    }
    float step = std::max(1.f, 2 * c.px());
    for (float x = visible.x + 1; x < visible.r() - 1; x += step) {
      double start = (take.in + (x - r.x) / r.w * take.length) * 10;
      double end = start + step / r.w * take.length * 10;
      size_t first = static_cast<size_t>(std::max(0.0, start));
      size_t last = std::min(wave.size(), static_cast<size_t>(std::ceil(end)));
      if (first >= wave.size()) break;
      float peak = 0;
      for (size_t k = first; k < last; ++k) peak = std::max(peak, wave[k]);
      float a = std::max(c.px(), std::min(peak, 1.f) * amp);
      c.fillRect({c.snap(x), cy - a, c.px(), 2 * a}, ink);
    }
  }

  void paintTake(Canvas& c, const Tracks& rows, const Take& t, int i) {
    float x = xOf(t.start), end = xOf(t.start + t.length);
    if (end < rows.ruler.x || x >= rows.ruler.r()) return;
    float width = std::max(c.px(), end - x - 1);
    bool selected = i == m_.selectedTake;
    bool pending = !m_.demo && !t.live && t.path.empty();
    bool missing = !t.error.empty();
    bool moving = mode_ == Mode::Move && take_ == i;
    Rect r{x + 0.5f, rows.picture.y + 4, width, rows.picture.h - 8};
    Rect a{r.x, rows.main.y + 4, width, rows.main.h - 8};
    Rect p{r.x, rows.phone.y + 4, width, rows.phone.h - 8};
    auto view = r.intersect(c.clipRect());
    if (moving) c.pushLayer(0.48f);
    Color base = t.live || missing ? Color::rgb(0x602c37) : pending ? Color::rgb(0x3a404c) : Color::rgb(0x2e6593);
    c.fillRound(r, 2, base);
    if (view.w >= 3 && r.h > 18) {
      const float band = std::min(20.f, r.h - 2), filmH = r.h - band;
      c.pushClip({view.x, r.y + band, view.w, filmH});
      if (t.info && !t.path.empty()) {
        bool rotated = t.info->rotation % 180 != 0;
        double ratio = static_cast<double>(t.info->width) / std::max(1, t.info->height);
        float tile = std::clamp(static_cast<float>(filmH * (rotated ? 1 / ratio : ratio)), 32.f, 164.f);
        int first = std::max(0, static_cast<int>((view.x - r.x) / tile));
        for (int k = first; r.x + k * tile < view.r(); ++k) {
          float left = r.x + k * tile;
          double target = t.in + (left - r.x) / pps_;
          int frame = t.info->frameAt(std::min(t.out() - 1e-4, target));
          // Prefer a nearby random-access frame, without ever sampling outside the cut.
          int key = frame;
          while (key > 0 && !t.info->keys[key]) --key;
          double at = t.info->frameTime(key);
          if (at < t.in || tile / pps_ < 0.8) at = t.info->frameTime(frame);
          thumbs_.draw(c, t.path, std::max(t.in, at), {left, r.y + band, tile, filmH}, true);
          c.vline(left, r.y + band, r.b(), Color::rgb(0x141820, 0.50f));
        }
      } else if (m_.demo && !t.live) {
        float tile = std::max(42.f, filmH * 16.f / 9.f);
        int first = std::max(0, static_cast<int>((view.x - r.x) / tile));
        for (int k = first; r.x + k * tile < view.r(); ++k) {
          float left = r.x + k * tile;
          double target = t.in + (left - r.x) / pps_;
          drawDemoScene(c, {left, r.y + band, tile, filmH}, t.file == "20261225_162817.mp4" ? 1 : 0, target);
          c.vline(left, r.y + band, r.b(), Color::rgb(0x121314, 0.48f));
        }
      } else {
        c.fillLinear(view, 0, {view.x, r.y}, {view.x, r.b()},
                     {{0, Color::rgb(0xffffff, 0.11f)}, {1, Color::rgb(0x0b0f1e, 0.30f)}});
        if (view.w > 58) {
          c.text(missing ? L"素材不可用" : pending ? L"等待传输" : t.live ? L"录制中" : L"示例画面",
                 {view.x, r.y + band, view.w, filmH}, theme::fontSmall, Color::rgb(0xffffff, 0.62f), Align::Center);
        }
      }
      c.popClip();
      if (view.w > 28) {
        auto name = t.path.empty() ? widen(t.file) : t.path.substr(t.path.find_last_of(L"\\/") + 1);
        std::wstring label = fmt(L"%02d   ", t.number) + clockText(t.length, t.length < 10);
        if (t.audio == AudioSource::Mute) label += L"   ·   静音";
        if (t.audio == AudioSource::Phone) label += L"   ·   手机原声";
        if (!name.empty()) label += L"   ·   " + name;
        c.text(label, {view.x + 7, r.y, view.w - 12, band}, theme::fontTiny, kWhite);
      }
    }
    paintWave(c, a, t, false, t.audio == AudioSource::Main, green);
    paintWave(c, p, t, true, t.audio == AudioSource::Phone, teal);
    Color border = t.live || missing ? red : selected ? Color::rgb(0xff7950) : Color::rgb(0x508ab7);
    c.strokeRound(r, 2, border, selected ? 2.f : 0.f);
    if (selected && !t.live && width > 15 && (m_.demo || t.info)) {
      for (float edge : {r.x, r.r() - 6}) {
        c.fillRound({edge, r.cy() - 13, 6, 26}, 2, border);
        c.vline(edge + 3, r.cy() - 7, r.cy() + 7, Color::rgb(0x512212));
      }
    }
    if (moving) c.popLayer();
  }

  Model& m_;
  Editor& editor_;
  media::Thumbnails& thumbs_;
  TimelinePanel& panel_;
  ComPtr<ID2D1PathGeometry> head_;
  std::vector<Mark> marks_;
  double pps_ = 1, scroll_ = 0, fitLength_ = -1, lastHead_ = -1;
  bool zoomed_ = false;
  float lastWidth_ = 0;
  Mode mode_ = Mode::None;
  Point mouse_{-1, -1};
  float downX_ = 0, grabOffset_ = 0, stepX_ = 0;
  bool precision_ = false;
  int take_ = -1, slot_ = -1, mediaSlot_ = -1;
  double originalIn_ = 0, originalOut_ = 0, dragScroll_ = 0;
};

TimelinePanel::TimelinePanel(Model& model, Editor& editor, media::Thumbnails& thumbs)
    : Panel(5, L"时间线"), model_(model), editor_(editor) {
  summary_ = header()->add<Label>(L"", theme::fontSmall, theme::dim);
  summary_->lp.shrink = 1;
  header()->add<Spacer>();
  undo_ = header()->add<Button>(Icon::Undo, [this] { editor_.undo(); });
  undo_->tooltip = L"撤销（Ctrl+Z）";
  redo_ = header()->add<Button>(Icon::Redo, [this] { editor_.redo(); });
  redo_->tooltip = L"重做（Ctrl+Y）";
  split_ = header()->add<Button>(Icon::Blade, [this] { editor_.split(); });
  split_->tooltip = L"在播放头处分割（S） · 剪掉段首（Q）或段尾（W）";
  delete_ = header()->add<Button>(Icon::Trash, [this] { editor_.removeSelected(); });
  delete_->tooltip = L"从时间线移除选中的片段（Delete），保留原文件";
  clear_ = header()->add<Button>(L"清空", [this] { editor_.clear(); });
  clear_->tooltip = L"清空时间线（可以撤销）";
  duplicate_ = header()->add<Button>(Icon::Copy, [this] { editor_.duplicate(); });
  duplicate_->tooltip = L"在后面插入所选片段的副本（Ctrl+D）";
  marker_ = header()->add<Button>(Icon::Marker, [this] { marker(); });
  marker_->tooltip = L"在播放头处添加或编辑标记（M），Ctrl+← / → 跳到相邻标记";
  snap_ = header()->add<Button>(Icon::Snap, [this] { toggleSnap(); });
  snap_->setOn(snapping_);
  snap_->tooltip = L"吸附到切点和标记（N），拖动时按 Shift 可临时关闭";
  marker_->textColor = gold;
  relink_ = header()->add<Button>(L"重新关联", [this] { if (onRelink) onRelink(); });
  relink_->tooltip = L"为所有使用此素材的片段重新选择视频文件";
  audio_ = header()->add<Segmented>(std::vector<std::wstring>{L"主音轨", L"手机", L"静音"}, 0, [this](int i) {
    editor_.setAudio(static_cast<AudioSource>(i));
    invalidate();
  });
  audio_->padX = 7;
  audio_->tooltip = L"所选片段的回放和导出声音。双轨录像的主音轨是电脑麦克风，手机是第二音轨";
  header()->add<Spacer>();
  time_ = header()->add<Label>(L"", theme::timeSmall, theme::text);
  time_->lp.shrink = 1;
  header()->add<Button>(Icon::Minus, [this] { view_->zoomBy(0.8); })->tooltip = L"缩小（Ctrl+滚轮）";
  header()->add<Button>(Icon::Plus, [this] { view_->zoomBy(1.25); })->tooltip = L"放大（Ctrl+滚轮）";
  header()->add<Button>(Icon::Fit, [this] { fit(); })->tooltip = L"显示整条时间线（Ctrl+0）";
  for (const auto& child : header()->children()) {
    if (auto* button = dynamic_cast<Button*>(child.get())) {
      button->flat = true;
      button->iconSize = 15;
      button->padX = 6;
    }
  }
  relink_->setIcon(Icon::Link);
  exportText_ = header()->add<Label>(L"", theme::fontSmall, theme::warn);
  cancel_ = header()->add<Button>(L"取消", [this] { editor_.cancelExport(); });
  cancel_->tooltip = L"取消导出";
  export_ = header()->add<Button>(L"导出视频", [this] { editor_.exportVideo(); });
  export_->setIcon(Icon::Export);
  export_->setOn(true);
  export_->tooltip = L"按时间线的片段顺序和声音设置导出 MP4（Ctrl+E）";
  relink_->setVisible(false);
  exportText_->setVisible(false);
  cancel_->setVisible(false);
  view_ = setBody(std::make_unique<TimelineView>(model_, editor_, thumbs, *this));
}

void TimelinePanel::fit() { view_->fit(); }
int TimelinePanel::mediaDrop(Point p, bool finish) { return view_->mediaDrop(p, finish); }
void TimelinePanel::toggleSnap() {
  snapping_ = !snapping_;
  snap_->setOn(snapping_);
  if (window()) window()->toast(snapping_ ? L"播放头吸附已开启" : L"播放头吸附已关闭", 1.2);
}
bool TimelinePanel::cancelDrag() { return view_->cancelDrag(); }

void TimelinePanel::marker() {
  if (model_.recording()) {
    if (model_.takes.empty() || !model_.takes.back().live) return;
    auto& take = model_.takes.back();
    double at = std::max(0., model_.recordSeconds());
    if (!take.markers.empty() && at - take.markers.back().srcTime < 0.1) return;
    take.length = std::max(take.length, at + 0.001);
    take.markers.push_back({at, fmt(L"标记 %d", static_cast<int>(take.markers.size()) + 1)});
    model_.edited();
    window()->toast(L"已标记 " + clockText(take.start + at, true));
    invalidate();
    return;
  }
  if (!editor_.canEdit() || model_.takes.empty()) return;
  onPreview();
  if (editor_.playing()) editor_.pause();
  int i = model_.takeAt(model_.playhead);
  const auto& t = model_.takes[i];
  if (!model_.demo && !t.info) return window()->toast(L"请等待视频读取完成。");
  double src = std::clamp(t.in + (model_.playhead - t.start), t.in, std::max(t.in, t.out() - 1e-4));
  double frame = std::max(t.in, model_.frameStart(t, src));
  InputDialogOptions o;
  for (const auto& m : t.markers) {
    if (t.contains(m) && std::abs(model_.frameStart(t, m.srcTime) - frame) < 1e-5) {
      o.initial = m.text;
      frame = m.srcTime;
      break;
    }
  }
  bool edit = !o.initial.empty();
  o.title = edit ? L"编辑标记" : L"添加标记";
  o.message = clockText(t.start + (frame - t.in), true) + (edit ? L"  ·  清空名称并确定可删除标记" : L"  ·  标记会跟随当前片段");
  o.placeholder = L"例如：重录这一句";
  o.maxLength = 36;
  showInputDialog(*window(), o, [this, i, frame, edit](const std::wstring& text, std::wstring& error) {
    size_t first = text.find_first_not_of(L" \t　");
    if (!edit && first == std::wstring::npos) {
      error = L"请输入标记名称。";
      return false;
    }
    std::wstring name = first == std::wstring::npos ? L"" : text.substr(first, text.find_last_not_of(L" \t　") - first + 1);
    editor_.setMarker(i, frame, name);
    return true;
  });
}

void TimelinePanel::goTo() {
  if (model_.takes.empty() || model_.recording()) return;
  onPreview();
  if (editor_.playing()) editor_.pause();
  InputDialogOptions o;
  o.title = L"跳转到时间";
  o.message = L"输入秒数或时:分:秒，支持小数。总时长 " + clockText(model_.timelineLength(), true);
  o.initial = clockText(model_.playhead, true);
  o.maxLength = 18;
  o.okText = L"跳转";
  showInputDialog(*window(), o, [this](const std::wstring& text, std::wstring& error) {
    double t = 0;
    if (!parseTime(text, t) || t > model_.timelineLength() + 1e-6) {
      error = L"请输入时间线范围内的时间，例如 01:23.50。";
      return false;
    }
    editor_.seek(model_.framePosition(t));
    return true;
  });
}

void TimelinePanel::layout() {
  const float width = bounds().w;
  header()->gap = width < 704 ? 3.f : 6.f;
  title()->setVisible(width >= 555);
  export_->setText(width < 704 ? L"" : L"导出视频");
  audio_->padX = width < 555 ? 4.f : 7.f;
  summary_->setVisible(width >= 964);
  time_->setVisible(width >= 902);
  clear_->setVisible(width >= 600);
  Panel::layout();
}

void TimelinePanel::paint(Canvas& c) {
  const float width = bounds().w;
  double total = model_.timelineLength();
  summary_->setText(fmt(L"01   ·   %d 段", static_cast<int>(model_.takes.size())));
  time_->setText(clockText(model_.playhead, true) + L" / " + clockText(total, true));
  bool busy = model_.recording() || editor_.exporting();
  bool any = !model_.takes.empty();
  const Take* selected = model_.selectedTake < 0 || model_.selectedTake >= static_cast<int>(model_.takes.size())
                             ? nullptr : &model_.takes[model_.selectedTake];
  undo_->setEnabled(!busy && model_.canUndo());
  redo_->setEnabled(!busy && model_.canRedo());
  split_->setEnabled(!busy && model_.canSplit(model_.playhead));
  delete_->setEnabled(!busy && selected);
  clear_->setEnabled(!busy && any);
  marker_->setEnabled(any && (!busy || (model_.recording() && model_.takes.back().live)));
  marker_->tooltip = model_.recording() ? L"在正在录制的片段上快速打点（M），停录后可改名" :
                                         L"在播放头处添加或编辑标记（M），Ctrl+← / → 跳到相邻标记";
  duplicate_->setEnabled(!busy && selected);
  bool relink = selected && !selected->error.empty();
  relink_->setVisible(relink);
  relink_->setEnabled(!busy);
  audio_->setVisible(!relink);
  audio_->setEnabled(!busy && selected && (model_.demo || selected->info));
  audio_->setSelected(selected ? static_cast<int>(selected->audio) : -1);
  bool exporting = editor_.exporting();
  export_->setVisible(!exporting);
  cancel_->setVisible(exporting);
  exportText_->setVisible(exporting && width >= 625);
  if (exporting) {
    exportText_->setText(fmt(L"正在导出 %d%%", static_cast<int>(editor_.exportProgress() * 100)));
    animate();
  }
  export_->setEnabled(any && !model_.recording() && !model_.demo);
  Panel::paint(c);
}

}  // namespace app
