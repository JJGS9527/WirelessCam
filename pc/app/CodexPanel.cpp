#include "app/CodexPanel.h"

#include "app/Json.h"
#include "app/MainWindow.h"
#include "app/ScreenPanel.h"
#include "app/SourceMonitor.h"
#include "ui/Window.h"
#include "wcam_core.h"

#include <bcrypt.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace app {
namespace {
using namespace ui;
constexpr UINT kTray = WM_APP + 219;
constexpr UINT kDesktop = 1, kAddress = 2, kExit = 3;

std::string randomKey() {
  BYTE data[32];
  if (BCryptGenRandom(nullptr, data, sizeof data, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
  constexpr char hex[] = "0123456789abcdef";
  std::string key;
  for (auto b : data) {
    key += hex[b >> 4];
    key += hex[b & 15];
  }
  return key;
}

const char* cursorName(Cursor cursor) {
  switch (cursor) {
    case Cursor::Hand: return "pointer";
    case Cursor::IBeam: return "text";
    case Cursor::SizeWE: return "ew-resize";
    case Cursor::SizeNS: return "ns-resize";
    case Cursor::Cross: return "crosshair";
    default: return "default";
  }
}

// Use the framework's input path. The browser has no OS-level mouse,
// keyboard, clipboard-reading, file path or application-launch API.
void dispatch(Window& w, const json::Value& e) {
  const auto& type = e[0].str();
  if (type == "cancel") return w.cancelPointer();
  if (type == "text") {
    if (w.textFocused() && e[1].isString()) w.injectImeCommit(e[1].wstr());
    return;
  }
  if (type == "key") {
    int key = e[1].i();
    bool ctrl = e[2].b(), shift = e[3].b();
    if (e[4].b() && (ctrl || (key != VK_LEFT && key != VK_RIGHT && key != VK_UP &&
                              key != VK_DOWN && key != VK_BACK && key != VK_DELETE))) return;
    if (ctrl && key == 'V') return;  // only accept text delivered by a user-initiated paste event
    if (key == VK_BACK || key == VK_TAB || key == VK_RETURN || key == VK_ESCAPE || key == VK_SPACE ||
        (key >= VK_PRIOR && key <= VK_DOWN) || key == VK_DELETE || (key >= '0' && key <= '9') ||
        (key >= 'A' && key <= 'Z') || key == VK_F1 || key == VK_F5 || key == VK_F9 ||
        key == VK_OEM_PLUS || key == VK_OEM_MINUS || key == VK_ADD || key == VK_SUBTRACT)
      w.injectKey(static_cast<UINT>(key), ctrl, shift);
    return;
  }
  if (!e[1].isNumber() || !e[2].isNumber()) return;
  const auto s = w.clientSize();
  const Point point{static_cast<float>(std::clamp(e[1].num(), -1., 2.) * s.w),
                    static_cast<float>(std::clamp(e[2].num(), -1., 2.) * s.h)};
  UINT msg = type == "move" ? WM_MOUSEMOVE : type == "down" ? WM_LBUTTONDOWN :
             type == "up" ? WM_LBUTTONUP : type == "wheel" ? WM_MOUSEWHEEL :
             type == "pan" ? WM_MOUSEHWHEEL : 0;
  if (msg) w.injectMouse(msg, point, static_cast<float>(std::clamp(e[5].num(), -8., 8.)), e[3].b(), e[4].b());
}

class PanelSession {
 public:
  PanelSession(const std::wstring& dir, const std::wstring& media)
      : dataDir_(dir), mediaDir_(media), sessionPath_(dir + L"\\panel-session.json") {}

  ~PanelSession() {
    App::get().cancelTimers(this);
    hideTray();
    if (published_) publish(false);
    wcam_panel_stop(server_);
  }

  int run(bool demo, bool demoIPhone, bool screen) {
    const auto key = randomKey();
    uint16_t port = 0;
    // Only time-sensitive, bounded workers get a small scheduling boost.
    // Keep file transfer, export, indexing and the process class unchanged.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    auto wake = +[](uint32_t thread) {
      static thread_local const BOOL raised = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
      (void)raised;
      PostThreadMessageW(thread, WM_NULL, 0, 0);
    };
    if (key.size() != 64 || !(server_ = wcam_panel_start(reinterpret_cast<const uint8_t*>(key.data()),
                                                        &port, wake, GetCurrentThreadId()))) {
      log(L"Panel: failed to bind a local port");
      return 5;
    }
    address_ = "http://127.0.0.1:" + std::to_string(port) + "/#" + key;
    start(demo ? "demo" : "offline");
    if (screen) main_->showScreen();
    if (demo && demoIPhone) main_->model().selectDemoPhone(true);
    if (!publish(true)) {
      log(L"Panel: session information could not be written");
      return 6;
    }
    published_ = true;
    return App::get().run([this] {
      // A frame and a mouse event may have woken the UI together. Bound the
      // batch so timers, decoder notifications and HWND messages keep running.
      for (int i = 0; i < 3 && poll(); ++i) {}
    });
  }

 private:
  bool publish(bool running) const {
    // This ephemeral capability is per process and is never saved to backups,
    // sent in the HTTP URL, or included in application logs or archives.
    auto text = json::Object().add("pid", static_cast<int>(GetCurrentProcessId()))
                    .add("url", running ? address_ : std::string()).str();
    FILE* f = nullptr;
    if (_wfopen_s(&f, sessionPath_.c_str(), L"wb") != 0 || !f) return false;
    auto n = fwrite(text.data(), 1, text.size(), f);
    return fclose(f) == 0 && n == text.size();
  }

  void hideTray() {
    if (tray_.hWnd) Shell_NotifyIconW(NIM_DELETE, &tray_);
    tray_ = {};
  }

  void start(const std::string& mode) {
    hideTray();
    main_.reset();
    main_ = std::make_unique<MainWindow>(mode == "demo", dataDir_, mode == "offline", mediaDir_);
    auto& w = main_->window();
    w.lockRealInput(true);
    auto previous = w.onAppMessage;
    w.onAppMessage = [this, previous](UINT msg, WPARAM wp, LPARAM lp) {
      if (msg == kTray) {
        if (lp == WM_LBUTTONUP || lp == WM_RBUTTONUP) showTray();
      } else if (previous) previous(msg, wp, lp);
    };
    tray_.cbSize = sizeof tray_;
    tray_.hWnd = w.hwnd();
    tray_.uID = 1;
    tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    tray_.uCallbackMessage = kTray;
    tray_.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    wcscpy_s(tray_.szTip, L"无线相机 · Codex 侧栏");
    Shell_NotifyIconW(NIM_ADD, &tray_);
    dock(true);
  }

  void dock(bool value) {
    if (main_->screen().recording()) return;
    auto& w = main_->window();
    w.cancelPointer();
    w.lockRealInput(value);
    main_->panelLayout(value);
    w.setPanelSize(value ? pixelWidth_ : 0, value ? pixelHeight_ : 0, value ? scale_ : 1.f);
    if (!value) {
      main_->show();
      SetForegroundWindow(w.hwnd());
    }
    fresh_ = true;
  }

  void showTray() {
    HWND hwnd = main_->window().hwnd();
    HMENU menu = CreatePopupMenu();
    bool here = main_->window().inPanel();
    if (here) AppendMenuW(menu, MF_STRING, kDesktop, L"切换到桌面窗口");
    else AppendMenuW(menu, MF_STRING, kDesktop, L"返回 Codex 侧栏");
    AppendMenuW(menu, MF_STRING, kAddress, L"复制本次本机面板地址");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kExit, L"退出无线相机");
    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    UINT id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
    if (id == kDesktop) dock(!here);
    if (id == kExit) main_->window().close();
    if (id != kAddress) return;
    auto text = widen(address_);
    size_t n = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!mem) return;
    void* data = GlobalLock(mem);
    if (!data) { GlobalFree(mem); return; }
    memcpy(data, text.c_str(), n);
    GlobalUnlock(mem);
    if (OpenClipboard(hwnd)) {
      EmptyClipboard();
      if (SetClipboardData(CF_UNICODETEXT, mem)) mem = nullptr;
      CloseClipboard();
    }
    if (mem) GlobalFree(mem);
  }

  const char* mode() const {
    return main_->model().demo ? "demo" : main_->model().offline ? "offline" : "live";
  }

  bool poll() {
    WcamStr raw{};
    const int kind = wcam_panel_read(server_, &raw);
    if (!kind) return false;
    const bool stream = kind == 2;
    auto req = json::Value::parse(std::string_view(reinterpret_cast<char*>(raw.ptr), raw.len));
    wcam_str_free(raw);
    bool quit = false;
    const std::string action = req["action"].str();
    std::string warning;
    if (action == "quit" || action == "demo" || action == "offline" || action == "live") {
      if (action == "live" && !req["confirmed"].b()) warning = "请先确认启用联机拍摄。";
      else if (!main_->allowPanelSwitch()) warning = "正在录制、传输或编辑，请完成当前操作后再切换。";
      else if (!main_->flushProject()) warning = "工程尚未保存，请检查磁盘空间和目录权限后重试。";
      else if (action == "quit") quit = true;
      else if (action != mode()) start(action);
    } else if (action == "desktop" || action == "panel") {
      dock(action == "panel");
    }

    auto& w = main_->window();
    std::vector<BYTE> jpeg;
    if (w.inPanel() && !quit && stream) {
      if (w.panelPixels([this](size_t size) { return wcam_panel_buffer(server_, size); },
                        frameWidth_, frameHeight_, fresh_ || req["forceFrame"].b())) fresh_ = false;
    } else if (w.inPanel() && !quit) {
      int width = std::clamp(req["w"].i(920), 612, 2048);
      int height = std::clamp(req["h"].i(980), width < 1280 ? 860 : 720, 1680);
      float scale = static_cast<float>(std::clamp(req["scale"].num(1), 1., 1.5));
      scale = std::min(scale, std::min(2304.f / width, 1920.f / height));
      int pw = static_cast<int>(std::ceil(width * scale)), ph = static_cast<int>(std::ceil(height * scale));
      if ((pw != pixelWidth_ || ph != pixelHeight_ || scale != scale_) && !w.popup()) {
        pixelWidth_ = pw;
        pixelHeight_ = ph;
        scale_ = scale;
        w.setPanelSize(pw, ph, scale);
        fresh_ = true;
      }
      if (req["fresh"].b()) {
        w.cancelPointer();
        fresh_ = true;
      }
      const auto& events = req["events"].items();
      if (action.empty() && events.size() <= 128) {
        if (!events.empty()) lastInput_ = nowSeconds();
        for (const auto& e : events) if (e.isArray()) dispatch(w, e);
      }
      if (!req["inputOnly"].b() && w.panelFrame(jpeg, fresh_ || req["forceFrame"].b())) fresh_ = false;
    }
    auto& m = main_->model();
    const auto& source = main_->source();
    const bool monitoring = source.active() && source.ready();
    const auto& screen = main_->screen();
    const bool playing = screen.visible() ? screen.playing() : monitoring ? source.source().playing : m.playing;
    const bool liveView = screen.visible() ? screen.live() : !monitoring && m.previewMode == 0 && m.connected();
    const bool moving = playing || liveView || screen.busy() || m.recording() || m.prompt.playing || nowSeconds() - lastInput_ < 0.6;
    auto meta = json::Object().add("mode", mode()).add("desktop", !w.inPanel())
        .add("stream", 1).add("seq", ++sequence_).add("moving", moving).add("liveView", liveView)
        .add("pw", frameWidth_).add("ph", frameHeight_).add("videoTime", main_->displayedTime())
        .add("videoProxy", main_->displayedProxy())
        .add("w", w.clientSize().w).add("h", w.clientSize().h)
        .add("cursor", cursorName(w.currentCursor())).add("text", w.textFocused())
        .add("recording", m.recording() || screen.recording()).add("connected", m.connected())
        .add("screenEdit", screen.visible() && screen.editing()).add("screenRecording", screen.recording())
        .add("screenTime", screen.time()).add("screenDuration", screen.duration())
        .add("screenFilteredWindow", screen.filteredWindow()).add("screenWindow", screen.chosenWindow())
        .add("screenZoom", screen.zoom())
        .add("promptOverlay", m.prompt.overlay).add("promptOverlayVisible", m.prompt.overlayVisible)
        .add("promptPlaying", m.prompt.playing).add("promptProgress", m.prompt.progress)
        .add("promptOverlayY", m.prompt.overlayY).add("promptEditing", m.prompt.editing)
        .add("canPhoto", m.canPhoto()).add("canSwitchCamera", m.caps.canSwitchCamera)
        .add("frontCamera", m.caps.frontCamera).add("manualFocus", m.caps.manualFocus)
        .add("hasTorch", m.caps.hasTorch)
        .add("canFrameMode", m.cameraReady() && m.caps.canFrameMode)
        .add("frameRatio", m.settings.frameRatio).add("zoom", m.settings.zoom)
        .add("frameMode", m.settings.frameMode).add("frameFit", m.settings.frameFit)
        .add("sourceRotation", m.status.sourceRotation).add("rotation", m.status.rotation)
        .add("previewWidth", m.previewWidth).add("previewHeight", m.previewHeight)
        .add("recordWidth", m.status.recordWidth).add("recordHeight", m.status.recordHeight)
        .add("frameInputWidth", m.status.frameInputWidth).add("frameInputHeight", m.status.frameInputHeight)
        .add("canBeauty", m.cameraReady() && m.caps.canBeauty && m.settings.beautyAvailable())
        .add("canFaceShape", m.cameraReady() && m.caps.canFaceShape && m.settings.beautyAvailable())
        .add("slim", m.settings.beautySlim).add("eyes", m.settings.beautyEyes)
        .add("nose", m.settings.beautyNose).add("chin", m.settings.beautyChin)
        .add("faceStatus", m.status.faceStatus).add("faceInferenceMs", m.status.faceInferenceMs)
        .add("beauty", m.settings.beautyEnabled).add("smooth", m.settings.beautySmooth)
        .add("bright", m.settings.beautyBright).add("rosy", m.settings.beautyRosy)
        .add("playing", playing).add("takes", static_cast<int>(m.takes.size()))
        .add("sourceReady", monitoring).add("sourceIn", monitoring ? source.in() : 0.)
        .add("sourceOut", monitoring ? source.out() : 0.)
        .add("sourceHead", monitoring ? source.source().playhead : 0.)
        .add("length", m.timelineLength()).add("time", m.playhead).add("selected", m.selectedTake)
        .add("page", main_->currentPage()).add("modal", w.modalOpen())
        .add("busy", main_->exporting() || main_->importing() || screen.busy())
        .add("warning", warning).add("quit", quit).str();
    wcam_panel_send(server_, reinterpret_cast<const uint8_t*>(meta.data()), meta.size(), jpeg.data(), jpeg.size());
    if (quit) w.close();
    return !quit;
  }

  const std::wstring dataDir_, mediaDir_, sessionPath_;
  std::string address_;
  std::unique_ptr<MainWindow> main_;
  WcamPanel* server_ = nullptr;
  int pixelWidth_ = 920, pixelHeight_ = 980;
  int frameWidth_ = 0, frameHeight_ = 0;
  int sequence_ = 0;
  double lastInput_ = 0;
  float scale_ = 1.f;
  bool fresh_ = true, published_ = false;
  NOTIFYICONDATAW tray_{};
};
}  // namespace

int runCodexPanel(const std::wstring& dataDir, const std::wstring& mediaDir, bool demo, bool demoIPhone, bool screen) {
  PanelSession panel(dataDir, mediaDir);
  return panel.run(demo, demoIPhone, screen);
}
}  // namespace app
