#include "app/PreviewPanel.h"
#include "app/PromptPanel.h"
#include "app/DemoScene.h"
#include "app/Editor.h"
#include "app/Dialogs.h"
#include "media/Player.h"
#include "media/PreviewDecoder.h"
#include "ui/Window.h"
#include "wcam_core.h"

#include <algorithm>
#include <cmath>

namespace app {

using namespace ui;

namespace {

// The preview and source monitors use the same seek path as the time ruler.
class PositionSlider final : public Slider {
 public:
  PositionSlider(Model& model, Editor& editor)
      : Slider(0.f, 1.f, 0.f, [&model, &editor](float v) {
          editor.seek(model.framePosition(v * model.timelineLength()), true);
        }), editor_(editor) {}

  bool onMouseDown(const MouseEvent& e) override {
    if (e.button != 0) return false;
    if (editor_.playing()) editor_.pause();
    return Slider::onMouseDown(e);
  }
  void onMouseUp(const MouseEvent& e) override {
    if (!e.cancelled) setFromX(e.pos.x);
    editor_.finishScrub();
  }

 private:
  Editor& editor_;
};

std::wstring zoomText(double z) {
  return fmt(L"%.2f×", z);
}

std::wstring lensText(double z) {
  if (std::abs(z - std::round(z)) < .005) return fmt(L"%.0f×", z);
  return std::abs(z * 10 - std::round(z * 10)) < .005 ? fmt(L"%.1f×", z) : zoomText(z);
}

// A detent is one hundredth even at long focal lengths. Keep fractional
// detents so precision trackpads move by the same amount as a mouse wheel.
template <class Base>
class ZoomWheel : public Base {
 public:
  using Base::Base;
  std::function<void(int)> nudge;
  bool onWheel(const MouseEvent& e) override {
    if (e.horizontal || e.ctrl || !nudge) return false;
    partial_ += e.wheel;
    const int steps = static_cast<int>(std::trunc(partial_));
    partial_ -= steps;
    if (steps) nudge(steps);
    return true;
  }

 private:
  float partial_ = 0;
};

const Caps& shownCaps(const Model& m) {
  static const Caps sample = Caps::sample();
  return m.caps.valid ? m.caps : sample;
}

void overlayText(Canvas& c, std::wstring_view text, Point at, bool alignRight, Color fg) {
  Size s = Graphics::get().measure(text, theme::fontSmall);
  Rect r{alignRight ? at.x - s.w - 16 : at.x, at.y, s.w + 16, 20};
  c.fillRound(r, 4, Color::rgb(0x000000, 0.55f));
  c.text(text, r, theme::fontSmall, fg, Align::Center);
}

// The compact dock has no space for a second track. Dragging the
// readout scrubs the zoom, while a click still opens numeric entry.
class ZoomReadout final : public ZoomWheel<Button> {
 public:
  using ZoomWheel<Button>::ZoomWheel;
  bool onMouseDown(const MouseEvent& e) override {
    start_ = last_ = e.pos.x;
    dragging_ = false;
    return Button::onMouseDown(e);
  }
  void onMouseMove(const MouseEvent& e) override {
    if (!pressed() || !nudge || (!dragging_ && std::abs(e.pos.x - start_) < 4)) return;
    dragging_ = true;
    const int steps = static_cast<int>((e.pos.x - last_) / 2);
    if (steps) {
      last_ += steps * 2.f;
      nudge(steps);
    }
  }
  void onMouseUp(const MouseEvent& e) override {
    if (!dragging_) Button::onMouseUp(e);
    dragging_ = false;
  }
 private:
  float start_ = 0, last_ = 0;
  bool dragging_ = false;
};

// How far the phone's picture is turned clockwise on screen.
int displayRotation(const Model& m) {
  if (m.demo) return m.settings.outputAngle(std::max(0, m.settings.rotation));
  int r = m.connected() ? m.status.rotation : m.previewRotation;
  r = ((r % 360) + 360) % 360;
  return r == 90 || r == 180 || r == 270 ? r : 0;
}

// A point in the picture as shown (0..1) -> the same point in the picture as the phone encodes it.
Point toUnrotated(Point d, int rot) {
  switch (rot) {
    case 90: return {d.y, 1 - d.x};
    case 180: return {1 - d.x, 1 - d.y};
    case 270: return {1 - d.y, d.x};
    default: return d;
  }
}

Point toDisplayed(Point u, int rot) {
  switch (rot) {
    case 90: return {1 - u.y, u.x};
    case 180: return {1 - u.x, 1 - u.y};
    case 270: return {u.y, 1 - u.x};
    default: return u;
  }
}

// Gives every child the whole area (the picture with the connection overlay above it).
class Stack : public Widget {
 public:
  void layout() override {
    for (const auto& c : children()) c->setBounds(bounds());
  }
  bool acceptsMouse() const override { return false; }
};

}  // namespace

// The video picture with its overlays. Click to focus, double click for autofocus again.
class VideoView : public Widget {
 public:
  VideoView(Model& m, media::PreviewDecoder* decoder, Editor& editor, PreviewPanel& panel)
      : model_(m), decoder_(decoder), editor_(editor) {
    if (!editor_.sourceOnly()) {
      prompt_ = add<TeleprompterView>(m.prompt, TeleprompterView::Style::Overlay);
      prompt_->setVisible(false);
      prompt_->onChanged = [&panel](bool persist) { if (panel.onPromptChange) panel.onPromptChange(persist); };
    }
  }

  double latencySeconds() const { return latency_; }
  double displayedTime() const { return displayedTime_; }
  bool showingVideo() const { return showing_; }
  int frameWidth() const { return frameW_; }
  int frameHeight() const { return frameH_; }

  // The picture's rectangle: as large as fits, with the shown (turned) aspect ratio.
  Rect frame() const {
    Rect b = bounds();
    double w = 16, h = 9;
    if (model_.previewMode == 0) {
      if (model_.demo) {
        // A synthetic frame is painted immediately when the button changes,
        // before the simulated phone acknowledges the new preview format.
        const auto shape = model_.settings.codedSize(model_.settings.mode == "photo" ? 960 : 1280, 720);
        w = shape.first;
        h = shape.second;
      } else {
        w = frameW_ > 0 ? frameW_ : model_.previewWidth;
        h = frameH_ > 0 ? frameH_ : model_.previewHeight;
      }
      if (w <= 0 || h <= 0) w = 16, h = 9;
      int rot = displayRotation(model_);
      if (rot == 90 || rot == 270) std::swap(w, h);
    } else if (!model_.demo && playW_ > 0 && playH_ > 0) {
      w = playW_;
      h = playH_;
      if (playRot_ == 90 || playRot_ == 270) std::swap(w, h);
    }
    double aspect = w / h;
    float fw = b.w, fh = static_cast<float>(fw / aspect);
    if (fh > b.h) {
      fh = b.h;
      fw = static_cast<float>(fh * aspect);
    }
    return {b.cx() - fw * 0.5f, b.cy() - fh * 0.5f, fw, fh};
  }

  Cursor cursor() const override {
    if (model_.previewMode != 0) return Cursor::Hand;
    return model_.connected() ? Cursor::Cross : Cursor::Arrow;
  }

  void dropFrames() {
    bitmaps_.clear();
    showing_ = false;
    frameW_ = frameH_ = 0;
    lastPts_ = -1;
    latency_ = 0;
  }

  void paint(Canvas& c) override {
    Rect b = bounds();
    c.fillRect(b, kBlack);
    c.pushLayer(1.f, &b, 0);
    bool live = model_.previewMode == 0;
    ID2D1Bitmap1* bmp = live && model_.connected() && decoder_ ? currentBitmap(c) : nullptr;
    showing_ = bmp != nullptr;
    ID2D1Bitmap1* play = !live && editor_.player() && takeHasFile() ? playerBitmap(c) : nullptr;
    Rect f = c.snap(frame());
    bool standIn = model_.demo && (model_.connected() || !live);
    if (bmp) {
      drawVideo(c, bmp, f, displayRotation(model_));
    } else if (play) {
      drawVideo(c, play, f, playRot_);
    } else if (standIn) {
      paintStandIn(c, f);
    } else {
      c.fillRadial(b, 0, {b.cx(), b.y + b.h * 0.35f}, b.w * 0.8f, b.h * 0.9f,
                   {{0, Color::rgb(0x1d2128)}, {1, Color::rgb(0x0c0d10)}});
    }

    bool picture = bmp || play || standIn;
    // The script is a monitor child, outside the video transform and all capture/export paths.
    if (prompt_) {
      const bool show = picture && b.w >= 128 && b.h >= 64 && model_.showPromptOverlay();
      model_.prompt.overlayVisible = show;
      prompt_->setVisible(show);
      if (show) prompt_->placeOverlay(b, f);
    }
    displayedTime_ = bmp ? lastPts_ / 1.e6 : play ? playbackTime_ : -1.;
    if (live && model_.grid && picture) {
      Color g = Color::rgb(0xffffff, 0.18f);
      for (int i = 1; i < 3; ++i) {
        c.vline(f.x + f.w * i / 3.f, f.y, f.b(), g);
        c.hline(f.x, f.r(), f.y + f.h * i / 3.f, g);
      }
    }

    if (!live) {
      paintPlayback(c, f);
    } else if (model_.connected() && !model_.cameraError.empty()) {
      c.text(model_.cameraError, f, theme::fontBase, theme::warn, Align::Center, Align::Center);
    } else if (model_.connected()) {
      paintLive(c, f, picture);
    }

    double flash = nowSeconds() - model_.photoFlashAt;
    if (flash >= 0 && flash < 0.35) {
      c.fillRect(f, Color::rgb(0xffffff, static_cast<float>(0.75 * (1 - flash / 0.35))));
      animate();
    }
    c.popLayer();
  }

  bool onMouseDown(const MouseEvent& e) override {
    if (e.button != 0) return false;
    Rect f = frame();
    if (!f.contains(e.pos)) return true;
    if (model_.previewMode != 0) {
      if (editor_.sourceOnly() && !model_.files.empty() && model_.files.front().kind == FileKind::Photo) return true;
      editor_.togglePlay();
      invalidate();
      return true;
    }
    if (!model_.cameraReady()) return true;
    if (!model_.caps.tapFocus) {
      if (window()) window()->toast(L"当前镜头不支持点击对焦。");
      return true;
    }
    if (e.clicks >= 2) {
      model_.hasFocusPoint = false;
      model_.resetFocus();
      if (window()) window()->toast(L"已恢复连续自动对焦");
      invalidate();
      return true;
    }
    if (model_.status.lens == "wide") {
      if (window()) window()->toast(L"超广角镜头是固定焦距，不能点击对焦。");
      return true;
    }
    int rot = displayRotation(model_);
    Point shown{clampf((e.pos.x - f.x) / f.w, 0, 1), clampf((e.pos.y - f.y) / f.h, 0, 1)};
    Point p = toUnrotated(shown, rot);
    const auto& st = model_.status;
    if (!model_.settings.containsImage(p, st.sourceRotation, st.frameInputWidth, st.frameInputHeight)) {
      if (window()) window()->toast(L"黑边区域无法对焦，请点画面内的主体");
      return true;
    }
    model_.hasFocusPoint = true;
    model_.focusPoint = p;
    model_.focusAt = nowSeconds();
    model_.tapFocus(p);
    invalidate();
    return true;
  }

 private:
  struct CachedBitmap {
    ComPtr<ID3D11Texture2D> texture;
    unsigned generation;
    ComPtr<ID2D1Bitmap1> bitmap;
  };

  // The decoder's newest frame as a Direct2D bitmap on the same GPU texture (no copy).
  ID2D1Bitmap1* currentBitmap(Canvas& c) {
    media::FrameInfo info;
    ComPtr<ID3D11Texture2D> tex = decoder_->acquire(&info);
    if (!tex) return nullptr;
    frameW_ = info.width;
    frameH_ = info.height;
    if (info.ptsUs != lastPts_) {
      lastPts_ = info.ptsUs;
      if (info.capturePcNs > 0) {
        // From the moment the phone's sensor captured the frame to now (it is being drawn).
        double lat = static_cast<double>(wcam_now_ns() - info.capturePcNs) / 1e9;
        if (lat > 0 && lat < 10) latency_ = latency_ <= 0 ? lat : latency_ * 0.9 + lat * 0.1;
      }
    }
    for (const auto& e : bitmaps_) {
      if (e.texture.Get() == tex.Get() && e.generation == info.generation) return e.bitmap.Get();
    }
    std::erase_if(bitmaps_, [&](const CachedBitmap& e) { return e.generation != info.generation; });
    ComPtr<IDXGISurface> surface;
    if (FAILED(tex.As(&surface))) return nullptr;
    auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                                         D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    ComPtr<ID2D1Bitmap1> bmp;
    HRESULT hr = c.dc()->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bmp);
    if (FAILED(hr)) {
      log(fmt(L"Preview: CreateBitmapFromDxgiSurface failed 0x%08X", static_cast<unsigned>(hr)));
      return nullptr;
    }
    bitmaps_.push_back({tex, info.generation, bmp});
    if (bitmaps_.size() > 6) bitmaps_.erase(bitmaps_.begin());
    return bitmaps_.back().bitmap.Get();
  }

  bool takeHasFile() const {
    int i = model_.takeAt(model_.playhead);
    return i >= 0 && model_.takes[i].info && !model_.takes[i].live;
  }

  ID2D1Bitmap1* playerBitmap(Canvas& c) {
    media::PlayFrame info;
    ComPtr<ID3D11Texture2D> tex = editor_.player()->acquire(&info);
    if (!tex) return nullptr;
    playW_ = info.width;
    playH_ = info.height;
    playRot_ = info.rotation;
    playbackTime_ = info.time;
    for (const auto& e : playBitmaps_) {
      if (e.texture.Get() == tex.Get() && e.generation == info.generation) return e.bitmap.Get();
    }
    std::erase_if(playBitmaps_, [&](const CachedBitmap& e) { return e.generation != info.generation; });
    ComPtr<IDXGISurface> surface;
    if (FAILED(tex.As(&surface))) return nullptr;
    auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                                         D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    ComPtr<ID2D1Bitmap1> bmp;
    if (FAILED(c.dc()->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bmp))) return nullptr;
    playBitmaps_.push_back({tex, info.generation, bmp});
    if (playBitmaps_.size() > 8) playBitmaps_.erase(playBitmaps_.begin());
    return playBitmaps_.back().bitmap.Get();
  }

  void drawVideo(Canvas& c, ID2D1Bitmap1* bmp, const Rect& f, int rot) {
    Point center{f.cx(), f.cy()};
    // Draw the picture as encoded into a rectangle that, turned around the centre, covers f.
    bool swap = rot == 90 || rot == 270;
    Rect u = swap ? Rect{center.x - f.h * 0.5f, center.y - f.w * 0.5f, f.h, f.w} : f;
    if (rot != 0) c.pushTransform(D2D1::Matrix3x2F::Rotation(static_cast<float>(rot), {center.x, center.y}));
    c.bitmap(bmp, u);
    if (rot != 0) c.popTransform();
  }

  void paintStandIn(Canvas& c, const Rect& f) {
    if (model_.previewMode == 0) {
      auto& s = model_.settings;
      float z = std::clamp(static_cast<float>(s.zoom), 1.f, 4.f);
      float sx = s.flip == "horizontal" ? -z : z;
      float sy = s.flip == "vertical" ? -z : z;
      const int pose = std::max(0, s.rotation);
      float w = static_cast<float>(s.mode == "photo" ? s.photoWidth : s.videoWidth);
      float h = static_cast<float>(s.mode == "photo" ? s.photoHeight : s.videoHeight);
      if (pose % 180) std::swap(w, h);
      w = std::max(w, 1.f);
      h = std::max(h, 1.f);
      float scale = s.frameFit == "fit" ? std::min(f.w / w, f.h / h) : std::max(f.w / w, f.h / h);
      Rect scene{f.cx() - w * scale / 2, f.cy() - h * scale / 2, w * scale, h * scale};
      c.pushClip(s.frameFit == "fit" ? scene : f);
      c.pushTransform(D2D1::Matrix3x2F::Scale(sx, sy, {f.cx(), f.cy()}));
      drawDemoScene(c, scene, 0, model_.recording() ? model_.recordSeconds() : 10);
      c.popTransform();
      c.popClip();
      return;
    }
    int i = model_.takeAt(model_.playhead);
    if (i < 0) return;
    const auto& t = model_.takes[i];
    int variant = editor_.sourceOnly() ? std::max(0, model_.selectedFile) : (t.file == "20261225_162817.mp4" ? 1 : 0);
    drawDemoScene(c, f, variant, t.in + model_.playhead - t.start);
  }

  void paintLive(Canvas& c, const Rect& picRect, bool picture) {
    const PhoneSettings& s = model_.settings;
    if (!picture) {
      c.text(L"正在等待手机的画面…", picRect, theme::fontBase, theme::dim, Align::Center, Align::Center);
    }
    // Labels go in the corners of the picture; next to a narrow (upright) picture they use the
    // whole view so they do not cover each other or the picture.
    Rect f = picRect.w < bounds().w * 0.75f ? bounds() : picRect;
    if (model_.recording()) {
      double secs = model_.recordSeconds();
      std::wstring t = L"REC " + clockText(secs);
      if (secs < 3600) t = L"REC 00:" + clockText(secs);
      Size ts = Graphics::get().measure(t, theme::fontSmall);
      Rect r{f.x + 10, f.y + 10, ts.w + 30, 20};
      c.fillRound(r, 4, Color::rgb(0x000000, 0.55f));
      c.fillCircle({r.x + 12, r.cy()}, 4, theme::rec);
      c.text(t, {r.x + 21, r.y, ts.w + 2, r.h}, theme::fontSmall, kWhite);
    }
    const std::string& lens = model_.status.lens;
    const wchar_t* lensName = lens == "wide" ? L"超广角" : lens == "tele" ? L"长焦" : lens == "front" ? L"前置" : L"主摄";
    std::wstring info = zoomText(s.zoom) + L" " + lensName + L" · ";
    const auto& st = model_.status;
    std::wstring actual = s.mode == "video" && st.hasSize() ? fmt(L"%d×%d", st.recordWidth, st.recordHeight) : L"";
    if (s.mode == "photo") {
      info += s.frameRatio == "native" ? fmt(L"拍照 %d×%d", s.photoWidth, s.photoHeight) : L"拍照";
    } else if (!actual.empty()) {
      info += actual + fmt(L" · %d 帧", s.fps);
    } else if (s.frameMode == "auto") {
      info += s.formatText();
    } else {
      info += fmt(L"%d 帧", s.fps);
    }
    if (s.flip == "horizontal") info += L" · 左右翻转";
    if (s.flip == "vertical") info += L" · 上下翻转";
    std::wstring shape;
    if (s.frameMode != "auto") {
      shape = s.frameRatio == "1:1" ? L"方形" : s.frameMode == "portrait" ? L"竖屏" : L"横屏";
      if (s.frameRatio != "native") shape += L" " + widen(s.frameRatio);
      shape += s.frameFit == "fit" ? L" · 留边" : L" · 裁满";
      info = shape + L" · " + info;
    }
    const float margin = picRect.x - f.x;
    const bool compactPicture = picRect.h < 188.f;
    if (compactPicture && margin > 86) {
      info = s.frameRatio != "native" ? widen(s.frameRatio) + (s.frameFit == "fit" ? L" · 留边" : L" · 裁满")
                                      : zoomText(s.zoom);
    }
    float room = compactPicture && margin > 86 ? margin - 24.f : f.w - (model_.recording() ? 155.f : 36.f);
    if (!actual.empty() && (compactPicture || Graphics::get().measure(info, theme::fontSmall).w > room)) {
      info = s.frameRatio == "native" ? actual : widen(s.frameRatio) + L" · " + actual;
      if (Graphics::get().measure(info, theme::fontSmall).w > room) info = actual;
    }
    if (Graphics::get().measure(info, theme::fontSmall).w > room)
      info = shape.empty() ? zoomText(s.zoom) + L" " + lensName : shape;
    if (Graphics::get().measure(info, theme::fontSmall).w <= room)
      overlayText(c, info, {f.r() - 10, f.y + 10}, true, Color::rgb(0xdfe6f0));

    double now = nowSeconds();
    bool showFocus = model_.hasFocusPoint && (s.focusMode != "continuous" || now - model_.focusAt < 1.5);
    if (showFocus) {
      Point d = toDisplayed(model_.focusPoint, displayRotation(model_));
      float size = std::min(picRect.w, picRect.h) * 0.22f;
      Point p{picRect.x + d.x * picRect.w, picRect.y + d.y * picRect.h};
      Rect box{p.x - size * 0.5f, p.y - size * 0.5f, size, size};
      const std::string& af = model_.status.afState;
      std::wstring label = L"对焦已锁定";
      Color color = Color::rgb(0xffd60a);
      if (s.focusMode == "manual") {
        label = L"测光点";
      } else if (now - model_.focusAt < 0.3 || af == "scanning") {
        label = L"正在对焦…";
        color = Color::rgb(0xffffff);
      } else if (af == "failed") {
        label = L"没有对上焦";
        color = Color::rgb(0xff9f43);
      }
      c.strokeRound(box, 3, color, 2);
      Rect lr{box.cx() - 70, box.b() + 4, 140, 16};
      if (prompt_ && prompt_->visible() && prompt_->bounds().intersects(lr)) {
        // A tap through the script still needs visible focus feedback.
        const Rect strip = prompt_->bounds();
        lr.y = strip.b() + 3 + lr.h <= f.b() ? strip.b() + 3 : strip.y - lr.h - 3;
      }
      c.text(label, {lr.x + 1, lr.y + 1, lr.w, lr.h}, theme::fontTiny, Color::rgb(0x000000, 0.8f), Align::Center);
      c.text(label, lr, theme::fontTiny, color, Align::Center);
      if (now - model_.focusAt < 0.35) animate();  // switch from "正在对焦" on time
    }
    if (!model_.caps.tapFocus || compactPicture) return;
    const wchar_t* hint = lens == "wide" ? L"超广角镜头不能对焦 · 双击恢复自动对焦" : L"点击画面对焦 · 双击恢复自动对焦";
    overlayText(c, hint, {f.x + 10, f.b() - 30}, false, Color::rgb(0xc9d1dc));
  }

  void paintPlayback(Canvas& c, const Rect& f) {
    // Keep the viewer free of labels when a frame is available. Source and time
    // information belongs in the monitor header and the transport bar.
    int ti = model_.takeAt(model_.playhead);
    std::wstring status;
    if (ti < 0) {
      status = editor_.sourceOnly() ? L"在媒体池中选择视频或照片" : L"时间线上还没有视频";
    } else if (!model_.demo) {
      const Take& t = model_.takes[ti];
      if (!t.error.empty()) status = t.error;
      else if (t.live) status = L"这一段正在录制";
      else if (t.path.empty()) status = L"这一段还没传到电脑，传完、合成好以后就能播放";
      else if (!t.info) status = L"正在读取视频…";
    }
    if (status.empty()) return;
    c.fillRect(f, Color::rgb(0x15171b));
    c.textWrapped(status, f.inset(12), theme::fontBase, theme::dim, Align::Center);
  }

  TeleprompterView* prompt_ = nullptr;
  Model& model_;
  media::PreviewDecoder* decoder_;
  Editor& editor_;
  std::vector<CachedBitmap> bitmaps_;
  std::vector<CachedBitmap> playBitmaps_;
  int playW_ = 0, playH_ = 0, playRot_ = 0;
  int frameW_ = 0, frameH_ = 0;
  int64_t lastPts_ = -1;
  double playbackTime_ = -1, displayedTime_ = -1;
  double latency_ = 0;
  bool showing_ = false;
};

// Shown over the picture while no phone is connected: what is going on, the phones that were
// found (with a connect button) and manual entry of an address.
class ConnectOverlay : public Box {
 public:
  ConnectOverlay(Model& m, PreviewPanel& panel) : Box(Dir::Column, 10.f, Insets::all(24)), model_(m), panel_(panel) {
    justify = Align::Center;
  }

  void rebuild() {
    std::wstring title, message;
    bool anyOnline = false;
    for (const auto& p : model_.phones) anyOnline = anyOnline || p.online;
    switch (model_.conn) {
      case ConnState::Connecting:
        title = L"正在连接手机…";
        message = widen(model_.connIp);
        break;
      case ConnState::Idle:
        title = L"已断开连接";
        message = model_.connMessage.empty() ? std::wstring(L"可以在下面重新连接手机。") : model_.connMessage;
        break;
      default:
        if (anyOnline) {
          title = L"找到手机";
          message = L"点“连接”。第一次连接时，要输入手机上显示的 6 位配对码。";
        } else {
          title = L"正在查找手机…";
          message = L"请在手机上打开“无线相机”，连接相同 Wi‑Fi。已配对的新版手机会自动重连。";
        }
        if (!model_.connMessage.empty()) message = model_.connMessage + L"\n" + message;
        break;
    }
    std::wstring sig = fmt(L"%d|", static_cast<int>(model_.conn)) + title + L"|" + message;
    for (const auto& p : model_.phones) {
      sig += fmt(L"|%s,%s,%d,%d", widen(p.ip).c_str(), widen(p.name).c_str(), p.online ? 1 : 0, p.paired ? 1 : 0);
    }
    if (sig == signature_) return;
    signature_ = sig;

    clearChildren();
    auto* t = add<Label>(title, Font{17, 600}, theme::text);
    t->align = Align::Center;
    t->lp.fixed = 26;
    auto* m = add<Label>(message, theme::fontBase, theme::dim);
    m->align = Align::Center;
    m->wrap = true;

    std::vector<FoundPhone> list = model_.phones;
    std::stable_sort(list.begin(), list.end(), [](const FoundPhone& a, const FoundPhone& b) { return a.online && !b.online; });
    bool busy = model_.conn == ConnState::Connecting;
    if (!list.empty()) add<Spacer>(0.f)->lp.fixed = 4;
    for (const auto& p : list) {
      auto row = std::make_unique<Box>(Dir::Row, 10.f, Insets{14, 0, 10, 0});
      row->background = theme::panel2;
      row->border = theme::line;
      row->radius = 6;
      row->lp.fixed = 50;
      row->lp.crossSize = 420;
      row->lp.cross = Align::Center;
      Color dot = p.online ? theme::ok : Color::rgb(0x6b7079);
      auto* d = row->add<Label>(L"●", theme::fontSmall, dot);
      d->lp.fixed = 10;
      auto text = std::make_unique<Box>(Dir::Column, 1.f);
      text->lp.flex = 1;
      text->lp.crossSize = 36;
      text->add<Label>(phoneName(p.name), theme::fontBold, theme::text)->lp.fixed = 18;
      std::wstring detail = widen(p.ip) + L" · ";
      detail += p.online ? (p.paired ? L"已配对" : L"还没有配对") : L"上次地址 · 等待上线";
      text->add<Label>(detail, theme::fontTiny, theme::dim)->lp.fixed = 16;
      row->addChild(std::move(text));
      if (!p.online && p.paired) {
        auto* forget = row->add<Button>(L"忘记", [this, ip = p.ip] {
          if (panel_.onForgetPhone) panel_.onForgetPhone(ip);
        });
        forget->flat = true;
        forget->textColor = theme::dim;
        forget->tooltip = L"不再自动连接这台手机，下次连接要重新输入配对码";
      }
      auto* connect = row->add<Button>(p.online ? L"连接" : L"重找", [this, p] {
        if (panel_.onConnectPhone) panel_.onConnectPhone(p);
      });
      if (!p.online) connect->tooltip = L"重新查找这台已配对的手机，地址变化后也能识别新版手机端";
      connect->setOn(p.online);
      connect->padX = 16;
      connect->lp.crossSize = 28;
      connect->setEnabled(!busy);
      addChild(std::move(row));
    }
    auto bottom = std::make_unique<Box>(Dir::Row);
    bottom->justify = Align::Center;
    bottom->lp.fixed = 30;
    auto* manual = bottom->add<Button>(busy ? L"取消连接" : L"手动输入地址…", [this, busy] {
      if (busy) {
        if (panel_.onCancelConnect) panel_.onCancelConnect();
      } else if (panel_.onManualAddress) panel_.onManualAddress();
    });
    manual->flat = true;
    manual->textColor = Color::rgb(0x8fb8ff);
    manual->tooltip = busy ? L"取消当前请求并停止自动连接" : L"找不到手机时，输入手机上显示的地址";
    addChild(std::move(bottom));
    requestLayout();
    invalidate();
  }

 private:
  Model& model_;
  PreviewPanel& panel_;
  std::wstring signature_;
};

namespace {

class ShutterButton : public Widget {
 public:
  explicit ShutterButton(std::function<void()> onClick) : onClick_(std::move(onClick)) {
    tooltip = L"拍照（回车）";
  }
  Size measure(float) override { return {36, 36}; }
  void paint(Canvas& c) override {
    Point p{bounds().cx(), bounds().cy()};
    Color fill = pressed() ? Color::rgb(0x2c2f35) : hovered() ? Color::rgb(0x4a4f57) : Color::rgb(0x3a3e45);
    c.fillCircle(p, 17, fill);
    c.strokeCircle(p, 18, Color::rgb(0xd8dbe0), 2);
  }
  bool onMouseDown(const MouseEvent& e) override { return e.button == 0; }
  void onMouseUp(const MouseEvent& e) override {
    if (bounds().contains(e.pos) && onClick_) onClick_();
  }
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  std::function<void()> onClick_;
};

class RecordButton : public Widget {
 public:
  RecordButton(Model& m, std::function<void()> onClick) : model_(m), onClick_(std::move(onClick)) {
    tooltip = L"开始/停止录像（空格）";
  }
  Size measure(float) override { return {40, 40}; }
  void paint(Canvas& c) override {
    Point p{bounds().cx(), bounds().cy()};
    if (hovered()) c.fillCircle(p, 19, Color::rgb(0xffffff, 0.06f));
    c.strokeCircle(p, 20, Color::rgb(0xd8dbe0), 3);
    Color red = pressed() ? Color::rgb(0xb83a3e) : theme::rec;
    if (model_.recording()) {
      c.fillRound({p.x - 8, p.y - 8, 16, 16}, 3, red);
    } else {
      c.fillCircle(p, 13, red);
    }
  }
  bool onMouseDown(const MouseEvent& e) override { return e.button == 0; }
  void onMouseUp(const MouseEvent& e) override {
    if (bounds().contains(e.pos) && onClick_) onClick_();
  }
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  Model& model_;
  std::function<void()> onClick_;
};

}  // namespace

PreviewPanel::PreviewPanel(Model& model, media::PreviewDecoder* decoder, Editor& editor)
    : Panel(2, L"时间线监看"), model_(model), decoder_(decoder), editor_(editor) {
  if (editor.sourceOnly()) title()->setText(L"源监看器");
  title()->setVisible(model.offline);
  modeSwitch_ = header()->add<Segmented>(std::vector<std::wstring>{L"投屏", L"时间线预览"}, 0, [this](int i) { setMode(i); });
  modeSwitch_->setVisible(!model.offline);
  source_ = header()->add<Label>(L"", theme::fontSmall, theme::text);
  source_->lp.flex = 1;
  info_ = header()->add<Label>(L"", theme::fontSmall, theme::dim);
  info_->align = Align::End;
  info_->lp.flex = 1.15f;  // changing text only repaints, never moves the layout
  promptButton_ = header()->add<Button>(L"叠加提词", [this] { if (onTogglePrompt) onTogglePrompt(); });
  promptButton_->padX = 5;
  promptButton_->tooltip = L"在投屏画面上显示提词（P），不写入成片";

  auto body = std::make_unique<Box>(Box::Dir::Column, 8.f, Insets::all(8));
  auto stack = std::make_unique<Stack>();
  stack->lp.flex = 1;
  video_ = stack->add<VideoView>(model_, decoder_, editor_, *this);
  auto connections = std::make_unique<ConnectOverlay>(model_, *this);
  overlay_ = connections.get();
  stack->add<ScrollView>(std::move(connections));
  body->addChild(std::move(stack));

  // Live view bar: lens, zoom, photo, record, grid, shortcut hint.
  auto live = std::make_unique<Box>(Box::Dir::Row, 8.f);
  live->lp.fixed = 46;
  lens_ = live->add<Segmented>(std::vector<std::wstring>{L"1x"}, 0, [this](int i) {
    if (i >= 0 && i < static_cast<int>(lensZooms_.size())) setZoom(lensZooms_[i]);
  });
  lens_->tooltip = L"切换镜头：超广角 / 主摄 / 长焦";
  zoomLabel_ = live->add<Label>(L"变焦", theme::fontSmall, theme::dim);
  auto nudge = [this](int steps) {
    if (model_.cameraReady()) setZoom(model_.settings.zoom + steps * .01);
  };
  auto* track = live->add<ZoomWheel<Slider>>(0.f, 1.f, 0.f, [this](float v) {
    setZoom(zoomMin_ * std::pow(zoomMax_ / zoomMin_, static_cast<double>(v)));
  });
  track->nudge = nudge;
  zoom_ = track;
  zoom_->tooltip = L"拖动快速变焦，滚轮每格微调 0.01×";
  zoom_->lp.flex = 1;
  zoom_->lp.minSize = 40;
  zoomDown_ = live->add<Button>(L"−", [nudge] { nudge(-1); });
  zoomDown_->tooltip = L"减小变焦 0.01×";
  auto* value = live->add<ZoomReadout>(L"1.00×", [this] { enterZoom(); });
  value->nudge = nudge;
  zoomText_ = value;
  zoomText_->tooltip = L"输入变焦倍率 · 点击输入，横拖或滚轮按 0.01× 调节";
  zoomText_->padX = 2;
  zoomText_->lp.fixed = 54;
  zoomUp_ = live->add<Button>(L"+", [nudge] { nudge(1); });
  zoomUp_->tooltip = L"增大变焦 0.01×";
  for (auto* button : {zoomDown_, zoomUp_}) {
    button->padX = 1;
    button->lp.fixed = 23;
    button->font = Font{15, 500};
  }
  shutter_ = live->add<ShutterButton>([this] {
    if (onPhoto) onPhoto();
  });
  record_ = live->add<RecordButton>(model_, [this] {
    if (onRecord) onRecord();
  });
  grid_ = live->add<Button>(L"网格", [this] {
    model_.grid = !model_.grid;
    grid_->setOn(model_.grid);
    invalidate();
  });
  grid_->setOn(model_.grid);
  grid_->tooltip = L"显示三分线";
  hint_ = live->add<Label>(L"空格 录像\n回车 拍照", theme::fontTiny, theme::dim);
  hint_->valign = Align::Center;
  hint_->lp.shrink = 1;
  liveBar_ = static_cast<Box*>(body->addChild(std::move(live)));

  // Playback bar: transport, position, time, speed.
  auto play = std::make_unique<Box>(Box::Dir::Row, 6.f);
  play->lp.fixed = 46;
  play->add<Button>(Icon::SkipBack, [this] { editor_.jumpClip(-1); })->tooltip = L"回到这一段开头（↑）";
  play->add<Button>(Icon::Rewind, [this] { editor_.stepFrames(-1); })->tooltip = L"上一帧（←）";
  play_ = play->add<Button>(Icon::Play, [this] { editor_.togglePlay(); });
  play_->textColor = theme::text;
  play_->tooltip = L"播放/暂停（空格）";
  play->add<Button>(Icon::FastForward, [this] { editor_.stepFrames(1); })->tooltip = L"下一帧（→）";
  play->add<Button>(Icon::SkipForward, [this] { editor_.jumpClip(1); })->tooltip = L"下一段（↓）";
  for (const auto& child : play->children()) {
    if (auto* button = dynamic_cast<Button*>(child.get())) {
      button->flat = true;
      button->iconSize = button == play_ ? 18.f : 16.f;
      button->padX = 5;
    }
  }
  position_ = play->add<PositionSlider>(model_, editor_);
  position_->lp.flex = 1;
  position_->lp.minSize = 40;
  if (editor_.sourceOnly()) {
    position_->trackPainter = [this](Canvas& c, const Rect& track) {
      c.fillRound(track, 1.5f, theme::press);
      const float a = track.x + markIn_ * track.w, b = track.x + markOut_ * track.w;
      c.fillRect({a, track.y, std::max(c.px(), b - a), track.h}, Color::rgb(0x9da1a6));
      if (markIn_ <= 0 && markOut_ >= 1) return;
      for (float x : {a, b}) {
        c.fillRect({x - 1, track.y - 5, 2, track.h + 10}, theme::accent);
        c.fillRect({x == a ? x : x - 5, track.y - 5, 5, 2}, theme::accent);
      }
    };
  }
  timeText_ = play->add<Label>(L"00:00.00 / 00:00", theme::timeSmall, theme::text);
  speed_ = play->add<Segmented>(std::vector<std::wstring>{L"0.5x", L"1x", L"2x"}, 1, [this](int i) {
    const float s[] = {0.5f, 1.f, 2.f};
    editor_.setSpeed(s[i]);
  });
  speed_->tooltip = L"播放速度";
  playBar_ = static_cast<Box*>(body->addChild(std::move(play)));
  playBar_->setVisible(false);

  setBody(std::move(body));
  syncFromModel();
  setMode(model_.previewMode);
}

void PreviewPanel::layout() {
  const bool compact = bounds().w < 570;
  const bool shortList = compact || bounds().h < 370;
  overlay_->pad = Insets::all(shortList ? 8.f : 24.f);
  overlay_->gap = shortList ? 5.f : 10.f;
  hint_->setVisible(!compact);
  zoomLabel_->setVisible(!compact);
  zoom_->setVisible(bounds().w >= 396);
  if (bounds().w < 396) {
    lens_->lp.flex = 1;
    lens_->padX = 3;
  } else {
    lens_->lp.flex = 0;
    lens_->padX = compact ? 6.f : 10.f;
  }
  grid_->padX = compact ? 4.f : 9.f;
  grid_->setVisible(bounds().w >= 330);
  zoomDown_->lp.fixed = zoomUp_->lp.fixed = bounds().w < 350 ? 19.f : 23.f;
  liveBar_->gap = compact ? 4.f : 8.f;
  playBar_->gap = compact ? 2.f : 6.f;
  playBar_->lp.fixed = compact ? 32.f : 46.f;
  // Reserve a stable width: a changing readout must not move the slider
  // beneath the pointer while it is captured.
  timeText_->lp.fixed = compact ? 76.f : (model_.timelineLength() >= 3600 ? 148.f : 112.f);
  speed_->padX = compact ? 5.f : 10.f;
  Panel::layout();
}

void PreviewPanel::setMode(int mode) {
  if (model_.recording() && !model_.offline) mode = 0;
  if (model_.offline) mode = 1;
  source_->setVisible(mode == 1);
  promptButton_->setVisible(mode == 0 && !editor_.sourceOnly());
  if (mode != 0) model_.prompt.overlayVisible = false;
  model_.previewMode = mode;
  if (mode == 0 && editor_.playing()) editor_.pause();
  if (mode == 0) model_.playing = false;
  modeSwitch_->setSelected(mode);
  liveBar_->setVisible(mode == 0);
  playBar_->setVisible(mode == 1 && !photo_);
  connectionChanged();
  updateInfo();
  if (onModeChanged) onModeChanged();
}

int PreviewPanel::lensIndex(double zoom) const {
  int best = 0;
  for (int i = 0; i < static_cast<int>(lensZooms_.size()); ++i) {
    if (zoom + 0.01 >= lensZooms_[i]) best = i;
  }
  return best;
}

void PreviewPanel::enterZoom() {
  if (!window() || !model_.cameraReady()) return;
  InputDialogOptions input;
  input.title = L"精确变焦";
  input.message = fmt(L"可输入 %.2f× 至 %.2f×，精确到 0.01×", zoomMin_, zoomMax_);
  input.initial = fmt(L"%.2f", model_.settings.zoom);
  input.maxLength = 8;
  input.allowChar = [](wchar_t c) { return (c >= L'0' && c <= L'9') || c == L'.' || c == L'。'; };
  showInputDialog(*window(), input, [this](const std::wstring& raw, std::wstring& error) {
    std::wstring text = raw;
    std::replace(text.begin(), text.end(), L'。', L'.');
    const auto dot = text.find(L'.');
    wchar_t* end = nullptr;
    const double n = std::wcstod(text.c_str(), &end);
    if (!model_.cameraReady()) { error = L"请先连接手机"; return false; }
    if (end == text.c_str() || *end || !std::isfinite(n) ||
        (dot != std::wstring::npos && text.length() - dot > 3)) {
      error = L"请输入数字，最多保留两位小数";
      return false;
    }
    if (n < zoomMin_ || n > zoomMax_) {
      error = fmt(L"当前镜头支持 %.2f× 至 %.2f×", zoomMin_, zoomMax_);
      return false;
    }
    setZoom(n);
    return true;
  });
}

void PreviewPanel::setZoom(double zoom) {
  zoom = std::clamp(std::round(zoom * 100) / 100, zoomMin_, zoomMax_);
  model_.set("zoom", json::number(zoom));
  lens_->setSelected(lensIndex(zoom));
  if (!zoom_->pressed()) zoom_->setValue(zoomMax_ > zoomMin_ ? static_cast<float>(std::log(zoom / zoomMin_) / std::log(zoomMax_ / zoomMin_)) : 0.f);
  zoomText_->setText(zoomText(zoom));
  updateEnabled();
  invalidate();
  if (onSettingsChanged) onSettingsChanged();
}

void PreviewPanel::syncFromModel() {
  const Caps& caps = shownCaps(model_);
  lensZooms_.clear();
  std::vector<std::wstring> items;
  if (caps.wideZoom > 0 && caps.wideZoom < 0.99) {
    lensZooms_.push_back(caps.wideZoom);
    items.push_back(lensText(caps.wideZoom));
  }
  lensZooms_.push_back(1.0);
  items.push_back(L"1×");
  if (caps.teleZoom > 1.01) {
    lensZooms_.push_back(caps.teleZoom);
    items.push_back(lensText(caps.teleZoom));
  }
  zoomMin_ = lensZooms_.front();
  zoomMax_ = std::max(caps.maxZoom, lensZooms_.back());
  double zoom = std::clamp(model_.settings.zoom, zoomMin_, zoomMax_);
  lens_->setItems(items, lensIndex(zoom));
  lens_->tooltip = items.size() > 1 ? L"切换镜头：超广角 / 主摄 / 长焦" : L"恢复 1x 变焦";
  if (!zoom_->pressed()) zoom_->setValue(zoomMax_ > zoomMin_ ? static_cast<float>(std::log(zoom / zoomMin_) / std::log(zoomMax_ / zoomMin_)) : 0.f);
  zoomText_->setText(zoomText(zoom));
  grid_->setOn(model_.grid);
  modeSwitch_->setSelected(model_.previewMode);
  if (model_.settings.focusMode == "continuous" && nowSeconds() - model_.focusAt > 1.5) model_.hasFocusPoint = false;
  updateEnabled();
  invalidate();
}

void PreviewPanel::updateEnabled() {
  bool on = model_.cameraReady();
  lens_->setEnabled(on);
  zoom_->setEnabled(on && zoomMax_ > zoomMin_);
  zoomText_->setEnabled(on && zoomMax_ > zoomMin_);
  zoomDown_->setEnabled(on && model_.settings.zoom > zoomMin_ + .0001);
  zoomUp_->setEnabled(on && model_.settings.zoom < zoomMax_ - .0001);
  const bool canPhoto = model_.canPhoto();
  shutter_->setEnabled(canPhoto);
  shutter_->tooltip = canPhoto ? L"拍照（回车）" :
                       model_.recording() ? L"请先停止录制再拍照" : on ? L"请切到拍照模式" : L"请先连接手机";
  bool canRecord = on && (model_.settings.mode == "video" || model_.recording());
  record_->setEnabled(canRecord);
  std::wstring shortcuts;
  if (canRecord) shortcuts = model_.recording() ? L"空格 停录" : L"空格 录像";
  if (canPhoto) shortcuts += canRecord ? L"\n回车 拍照" : L"回车 拍照";
  hint_->setText(shortcuts);
  record_->tooltip = model_.settings.mode == "photo" ? L"拍照模式下不能录像" : L"开始/停止录像（空格）";
}

void PreviewPanel::connectionChanged() {
  if (!model_.cameraReady()) model_.prompt.overlayVisible = false;
  bool show = !model_.connected() && model_.previewMode == 0;
  overlay_->parent()->setVisible(show);
  if (show) overlay_->rebuild();
  if (!model_.connected()) video_->dropFrames();
  updateEnabled();
  updateInfo();
  invalidate();
}

void PreviewPanel::statusChanged() {
  updateEnabled();
  video_->invalidate();
}

double PreviewPanel::displayedTime() const { return video_->displayedTime(); }

std::pair<int, int> PreviewPanel::decodedSize() const {
  if (!video_->showingVideo()) return {0, 0};
  return {video_->frameWidth(), video_->frameHeight()};
}

void PreviewPanel::frameReady() {
  if (model_.previewMode == 0) video_->invalidate();
}

void PreviewPanel::setSourceRange(double in, double out) {
  auto total = model_.timelineLength();
  float a = total > 0 ? clampf(static_cast<float>(in / total), 0, 1) : 0;
  float b = total > 0 ? clampf(static_cast<float>(out / total), a, 1) : 1;
  if (a == markIn_ && b == markOut_) return;
  markIn_ = a;
  markOut_ = b;
  position_->invalidate();
}

void PreviewPanel::setSourceKind(bool photo) {
  photo_ = photo;
  playBar_->setVisible(!photo);
  updateInfo();
  video_->invalidate();
}

void PreviewPanel::updateInfo() {
  std::wstring text;
  if (model_.previewMode == 1) {
    int i = model_.takeAt(model_.playhead);
    displayedTake_ = i;
    if (i >= 0) {
      const auto& t = model_.takes[i];
      std::wstring file = t.path.empty() ? widen(t.file) : t.path.substr(t.path.find_last_of(L"\\/") + 1);
      source_->setText(editor_.sourceOnly() ? file : fmt(L"片段 %02d  ·  ", i + 1) + file);
      source_->tooltip = t.path.empty() ? file : t.path;
      if (t.info) {
        bool rotate = t.info->rotation % 180 != 0;
        text = fmt(L"%d×%d · %.2f 帧/秒 · ", rotate ? t.info->height : t.info->width,
                   rotate ? t.info->width : t.info->height, t.info->fps);
      } else if (model_.demo) text = L"示例回放 · ";
      if (photo_) text = t.info ? fmt(L"%d×%d · 照片", t.info->width, t.info->height) : L"照片";
      else if (!model_.demo && !t.info) text = t.error.empty() ? L"正在读取…" : L"素材不可用";
      else if (editor_.player() && !editor_.player()->soundWorks()) text += L"未找到扬声器";
      else if (t.audio == AudioSource::Mute) text += L"静音";
      else if (t.info && t.info->pcAudio < 0) text += L"无音频";
      else text += t.audio == AudioSource::Phone ? L"手机原声" : L"主音轨";
    } else {
      source_->setText(L"");
      source_->tooltip.clear();
    }
  } else if (model_.demo) {
    text = L"演示模式 · 模拟的手机画面";
  } else if (!model_.connected()) {
    text = L"未连接手机";
  } else if (!model_.cameraReady()) {
    text = L"手机已连接 · 相机不可用";
  } else if (!video_->showingVideo() || !decoder_) {
    text = L"正在等待画面…";
  } else {
    media::PreviewDecoder::Stats s = decoder_->stats();
    bool portrait = displayRotation(model_) % 180 != 0;
    text = fmt(L"预览 %d×%d · %.0f 帧/秒", portrait ? video_->frameHeight() : video_->frameWidth(),
               portrait ? video_->frameWidth() : video_->frameHeight(), s.fps);
    if (video_->latencySeconds() > 0) text += fmt(L" · 延迟 %.2f 秒", video_->latencySeconds());
    if (!s.hardware) text += L" · 软件解码";
  }
  info_->setText(text);
}

void PreviewPanel::paint(Canvas& c) {
  promptButton_->setOn(model_.prompt.overlay);
  Panel::paint(c);
  // Timeline playback runs in real time while this panel is painted.
  double& last = lastPlay_;
  double now = nowSeconds();
  if (model_.previewMode == 1 && model_.playing) {
    if (editor_.player()) {
      editor_.tick();
    } else {
      if (last > 0) model_.playhead += std::min(0.1, now - last) * model_.playSpeed;
      double end = model_.timelineLength();
      if (model_.playhead >= end) {
        model_.playhead = end;
        model_.playing = false;
      }
    }
    animate();
    if (onPlayheadMoved) onPlayheadMoved();
  }
  last = model_.playing ? now : 0;

  if (model_.previewMode == 1 && displayedTake_ != model_.takeAt(model_.playhead)) updateInfo();
  play_->setIcon(model_.playing ? Icon::Pause : Icon::Play);
  double total = model_.timelineLength();
  play_->setEnabled(total > 0);
  position_->setEnabled(total > 0);
  if (!position_->pressed()) position_->setValue(total > 0 ? static_cast<float>(model_.playhead / total) : 0.f);
  auto nowText = clockText(model_.playhead, true);
  auto full = nowText + L" / " + clockText(total);
  timeText_->setText(bounds().w < 570 ? nowText : full);
  timeText_->tooltip = full;
}

}  // namespace app
