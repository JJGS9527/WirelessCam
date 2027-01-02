#include "app/Script.h"
#include "app/ClipPanel.h"
#include "app/ControlPanel.h"
#include "app/FilesPanel.h"
#include "app/MeterPanel.h"
#include "app/PromptPanel.h"
#include "app/ScreenPanel.h"
#include "app/PreviewPanel.h"
#include "app/TimelinePanel.h"
#include "app/Workspace.h"
#include "app/SourceMonitor.h"

#include <shlobj.h>

#include <fstream>
#include <filesystem>
#include <sstream>

namespace app {

using namespace ui;

namespace {

template <class T>
T* visibleControl(Widget* parent) {
  if (!parent || !parent->visible()) return nullptr;
  if (auto* found = dynamic_cast<T*>(parent)) return found;
  for (auto& child : parent->children())
    if (auto* found = visibleControl<T>(child.get())) return found;
  return nullptr;
}

void matchingTips(Widget* parent, const std::wstring& prefix, std::vector<Widget*>& out) {
  if (!parent || !parent->visible() || !parent->enabled()) return;
  if (parent->tooltip.starts_with(prefix)) out.push_back(parent);
  for (auto& child : parent->children()) matchingTips(child.get(), prefix, out);
}

UINT keyCode(std::wstring name) {
  for (auto& ch : name) ch = static_cast<wchar_t>(towupper(ch));
  struct Named {
    const wchar_t* name;
    UINT vk;
  };
  static const Named names[] = {
      {L"SPACE", VK_SPACE}, {L"ENTER", VK_RETURN}, {L"RETURN", VK_RETURN}, {L"ESC", VK_ESCAPE},
      {L"ESCAPE", VK_ESCAPE}, {L"TAB", VK_TAB}, {L"BACK", VK_BACK}, {L"BACKSPACE", VK_BACK},
      {L"DELETE", VK_DELETE}, {L"DEL", VK_DELETE}, {L"LEFT", VK_LEFT}, {L"RIGHT", VK_RIGHT},
      {L"UP", VK_UP}, {L"DOWN", VK_DOWN}, {L"HOME", VK_HOME}, {L"END", VK_END},
      {L"PGUP", VK_PRIOR}, {L"PGDN", VK_NEXT},
  };
  for (const auto& n : names) {
    if (name == n.name) return n.vk;
  }
  if (name.size() == 1 && ((name[0] >= L'A' && name[0] <= L'Z') || (name[0] >= L'0' && name[0] <= L'9'))) {
    return name[0];
  }
  if (name.size() >= 2 && name[0] == L'F') {
    int f = _wtoi(name.c_str() + 1);
    if (f >= 1 && f <= 12) return VK_F1 + static_cast<UINT>(f - 1);
  }
  return 0;
}

}  // namespace

ScriptRunner::ScriptRunner(MainWindow& main, std::wstring scriptPath, std::wstring outDir)
    : main_(main), outDir_(std::move(outDir)) {
  if (outDir_.empty()) outDir_ = L".";
  scriptDir_ = std::filesystem::path(scriptPath).parent_path().wstring();
  SHCreateDirectoryExW(nullptr, outDir_.c_str(), nullptr);
  _wfopen_s(&log_, (outDir_ + L"\\script.log").c_str(), L"wb");
  std::ifstream in(scriptPath, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  std::wstring text = widen(ss.str());
  if (!text.empty() && text[0] == 0xfeff) text.erase(0, 1);
  std::wstringstream lines(text);
  std::wstring line;
  while (std::getline(lines, line)) {
    while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
    lines_.push_back(line);
  }
  if (!in) {
    write(L"ERROR cannot read script " + scriptPath);
    ++failures_;
  }
}

ScriptRunner::~ScriptRunner() {
  App::get().cancelTimers(this);
  if (log_) fclose(log_);
}

void ScriptRunner::write(const std::wstring& line) {
  if (!log_) return;
  std::string s = narrow(line) + "\n";
  fwrite(s.data(), 1, s.size(), log_);
  fflush(log_);
}

void ScriptRunner::start() {
  main_.window().lockRealInput(true);
  App::get().setTimer(0.4, [this] { step(); }, false, this);
}

void ScriptRunner::step() {
  while (next_ < lines_.size()) {
    std::wstring line = lines_[next_++];
    size_t first = line.find_first_not_of(L" \t");
    if (first == std::wstring::npos || line[first] == L'#') continue;
    double wait = 0.08;
    bool ok = run(line.substr(first), &wait);
    if (deadline_ > 0) {
      --next_;
      App::get().setTimer(wait, [this] { step(); }, false, this);
      return;
    }
    write((ok ? L"ok    " : L"FAIL  ") + line.substr(first));
    if (!ok) ++failures_;
    if (wait < 0) return;  // quit
    App::get().setTimer(wait, [this] { step(); }, false, this);
    return;
  }
  write(fmt(L"SCRIPT_DONE failures=%d", failures_));
  App::get().quit(failures_ == 0 ? 0 : 3);
}

bool ScriptRunner::run(const std::wstring& line, double* waitSeconds) {
  std::wstringstream in(line);
  std::wstring cmd;
  in >> cmd;
  Window& w = main_.window();
  // An occluded test window can go several commands without a DXGI frame.
  // Layout and the video overlay's visibility are resolved while painting.
  // Sample the current UI before assertions and tooltip-based hit testing.
  if (cmd == L"expect" || cmd == L"tap") w.renderFrame();
  auto rest = [&] {
    std::wstring r;
    std::getline(in, r);
    size_t a = r.find_first_not_of(L' ');
    return a == std::wstring::npos ? std::wstring() : r.substr(a);
  };
  if (cmd == L"size") {
    float sw = 0, sh = 0;
    in >> sw >> sh;
    w.setClientSize(sw, sh);
    *waitSeconds = 0.4;
    return sw > 0 && sh > 0;
  }
  // Click through the normal hit-test path, locating an enabled, visible control by
  // its unique tooltip prefix. This also checks that it fits within the viewport.
  if (cmd == L"tap" || cmd == L"aim" || cmd == L"hover-tip") {
    float fraction = .5f;
    if (cmd == L"aim" && (!(in >> fraction) || fraction < 0 || fraction > 1)) return false;
    std::wstring prefix = rest();
    if (prefix.empty() || w.modalOpen()) return false;
    std::vector<Widget*> matches;
    matchingTips(w.root(), prefix, matches);
    if (matches.size() != 1) {
      write(fmt(L"      %zu matching controls", matches.size()));
      return false;
    }
    auto r = matches.front()->bounds();
    Point p{r.x + r.w * fraction, r.cy()};
    write(fmt(L"      hit %.1f %.1f", p.x, p.y));
    if (w.root()->hitTest(p) != matches.front()) return false;
    w.injectMouse(WM_MOUSEMOVE, p);
    if (cmd != L"hover-tip") {
      w.injectMouse(WM_LBUTTONDOWN, p);
      w.injectMouse(WM_LBUTTONUP, p);
    }
    return true;
  }
  if (cmd == L"move" || cmd == L"click" || cmd == L"dblclick" || cmd == L"down" || cmd == L"up") {
    float x = 0, y = 0;
    in >> x >> y;
    Point p{x, y};
    if (cmd == L"move") w.injectMouse(WM_MOUSEMOVE, p);
    if (cmd == L"down") w.injectMouse(WM_LBUTTONDOWN, p);
    if (cmd == L"up") w.injectMouse(WM_LBUTTONUP, p);
    int clicks = cmd == L"click" ? 1 : cmd == L"dblclick" ? 2 : 0;
    for (int i = 0; i < clicks; ++i) {
      w.injectMouse(WM_LBUTTONDOWN, p);
      w.injectMouse(WM_LBUTTONUP, p);
    }
    return true;
  }
  if (cmd == L"drag") {
    float x1, y1, x2, y2;
    in >> x1 >> y1 >> x2 >> y2;
    std::wstring mod;
    in >> mod;
    auto drag=[&](UINT msg,Point p) { w.injectMouse(msg,p,0,mod==L"ctrl",mod==L"shift"); };
    drag(WM_LBUTTONDOWN, {x1, y1});
    for (int i = 1; i <= 10; ++i) {
      float t = i / 10.f;
      drag(WM_MOUSEMOVE, {x1 + (x2 - x1) * t, y1 + (y2 - y1) * t});
    }
    drag(WM_LBUTTONUP, {x2, y2});
    return true;
  }
  if (cmd == L"wheel" || cmd == L"hwheel") {
    float x, y, n;
    in >> x >> y >> n;
    std::wstring mod;
    in >> mod;
    w.injectMouse(WM_MOUSEMOVE, {x, y});
    w.injectMouse(cmd == L"wheel" ? WM_MOUSEWHEEL : WM_MOUSEHWHEEL, {x, y}, n, mod == L"ctrl", mod == L"shift");
    *waitSeconds = 0.3;  // let smooth scrolling settle
    return true;
  }
  if (cmd == L"key") {
    std::wstring spec;
    in >> spec;
    bool ctrl = false, shift = false, alt = false;
    for (;;) {
      if (spec.rfind(L"ctrl+", 0) == 0) {
        ctrl = true;
        spec.erase(0, 5);
      } else if (spec.rfind(L"shift+", 0) == 0) {
        shift = true;
        spec.erase(0, 6);
      } else if (spec.rfind(L"alt+", 0) == 0) {
        alt = true;
        spec.erase(0, 4);
      } else {
        break;
      }
    }
    UINT vk = keyCode(spec);
    if (!vk) return false;
    w.injectKey(vk, ctrl, shift, alt);
    return true;
  }
  if (cmd == L"type") {
    for (wchar_t ch : rest()) w.injectText({&ch, 1});
    return true;
  }
  if (cmd == L"ime") {
    w.injectImeCommit(rest());
    return true;
  }
  if (cmd == L"imecomp") {  // composition string still being typed, e.g. "imecomp 2 ni'hao"
    int cursor = 0;
    in >> cursor;
    std::wstring s = rest();
    w.injectImeComposition(s, cursor);
    return true;
  }
  if (cmd == L"wait") {
    double ms = 0;
    in >> ms;
    *waitSeconds = ms / 1000.0;
    return true;
  }
  if (cmd == L"wait-export" || cmd == L"wait-import" || cmd == L"wait-thumbnails" || cmd == L"wait-playhead" ||
      cmd == L"wait-source" || cmd == L"wait-ready" || cmd == L"wait-wave") {
    double target = 1;
    in >> target;
    const auto& m = main_.model();
    bool pending = main_.exporting();
    if (cmd == L"wait-import") pending = main_.importing();
    if (cmd == L"wait-source") {
      auto* source = visibleControl<SourceMonitor>(w.root());
      pending = !source || !source->ready();
    }
    if (cmd == L"wait-thumbnails") pending = main_.readyThumbnails() < target;
    if (cmd == L"wait-playhead") pending = m.playhead < target;
    if (cmd == L"wait-wave" || cmd == L"wait-ready") {
      auto n = static_cast<size_t>(std::max(1.0, target));
      pending = n > m.takes.size() ||
                (cmd == L"wait-wave" ? m.takes[n - 1].wave(false).empty() : !m.takes[n - 1].info);
    }
    if (pending) {
      if (deadline_ == 0) deadline_ = nowSeconds() + (cmd == L"wait-export" ? 240 : 60);
      if (nowSeconds() < deadline_) {
        *waitSeconds = cmd == L"wait-playhead" ? 0.04 : 0.2;
        return true;
      }
    }
    deadline_ = 0;
    return !pending;
  }
  if (cmd == L"shot" || cmd == L"popout-shot") {
    std::wstring name;
    in >> name;
    Window* target = cmd == L"shot" ? &w : main_.promptWindow();
    if (!target) return false;
    return target->saveScreenshot(outDir_ + L"\\" + name + L".png");
  }
  if (cmd == L"log") {
    write(L"log   " + rest());
    return true;
  }
  if (cmd == L"expect") {  // e.g. "expect takes 3", "expect len2 4.5 0.05": timeline state (step 5)
    std::wstring key;
    double want = 0, tol = 0.05;
    in >> key >> want;
    if (!(in >> tol)) tol = 0.05;
    const Model& m = main_.model();
    double got = 0;
    auto take = [&](size_t prefix) {
      int i = _wtoi(key.c_str() + prefix) - 1;
      return i >= 0 && i < static_cast<int>(m.takes.size()) ? &m.takes[static_cast<size_t>(i)] : nullptr;
    };
    if (key == L"takes") {
      got = static_cast<double>(m.takes.size());
    } else if (key == L"length") {
      got = m.timelineLength();
    } else if (key == L"playhead") {
      got = m.playhead;
    } else if (key == L"selected") {
      got = m.selectedTake + 1;
    } else if (key == L"playing") {
      got = m.playing ? 1 : 0;
    } else if (key == L"speed") {
      got = m.playSpeed;
    } else if (key == L"mode") {
      got = m.previewMode;
    } else if (key == L"page") {
      auto* ws = visibleControl<Workspace>(w.root());
      got = ws ? static_cast<int>(ws->page()) + 1 : 0;
    } else if (key == L"screenWidth" || key == L"screenHeight" || key == L"screenEdit" || key == L"screenRecording") {
      auto* screen=visibleControl<ScreenPanel>(w.root());
      if (!screen) return false;
      auto size=screen->sourceSize();
      got=key==L"screenWidth" ? size.w : key==L"screenHeight" ? size.h :
          key==L"screenEdit" ? int(screen->editing()) : int(screen->recording());
    } else if (key == L"layout") {
      // Media, prompter, inspector, meters, from left to right in the toolbar.
      got = (visibleControl<FilesPanel>(w.root()) ? 1000 : 0)
          + (visibleControl<PromptPanel>(w.root()) ? 100 : 0)
          + (visibleControl<ControlPanel>(w.root()) || visibleControl<ClipPanel>(w.root()) ||
             visibleControl<DeliveryPanel>(w.root()) ? 10 : 0)
          + (visibleControl<MeterPanel>(w.root()) ? 1 : 0);
    } else if (key == L"sourceIn" || key == L"sourceOut" || key == L"sourceHead" || key == L"sourcePhoto" ||
               key == L"sourcePlaying") {
      auto* source = visibleControl<SourceMonitor>(w.root());
      if (!source) return false;
      got = key == L"sourceIn" ? source->in() : key == L"sourceOut" ? source->out() :
            key == L"sourcePhoto" ? source->photo() : key == L"sourcePlaying" ? source->source().playing :
            source->source().playhead;
    } else if (key == L"gridView") {
      auto* files = visibleControl<FilesPanel>(w.root());
      if (!files) return false;
      got = files->gridView() ? 1 : 0;
    } else if (key == L"snap" || key == L"timelineY") {
      auto* timeline = visibleControl<TimelinePanel>(w.root());
      if (!timeline) return false;
      got = key == L"snap" ? (timeline->snapping() ? 1 : 0) : timeline->bounds().y;
    } else if (key == L"connected") {
      got = m.connected() ? 1 : 0;
    } else if (key == L"thumbnails") {
      got = static_cast<double>(main_.readyThumbnails());
      write(fmt(L"      thumbnails = %.0f (expected at least %.0f)", got, want));
      return got >= want;
    } else if (key == L"exporting") {
      got = main_.exporting() ? 1 : 0;
    } else if (key == L"recording") {
      got = m.recording() ? 1 : 0;
    } else if (key == L"iphone") {
      got = m.caps.focusPosition && m.caps.canSwitchCamera ? 1 : 0;
    } else if (key == L"livePicture") {
      got = !m.demo && m.previewMode == 0 && m.cameraReady() && main_.displayedTime() > 0 ? 1 : 0;
    } else if (key == L"phoneZoom100") {
      got = std::round(m.status.zoom * 100);
    } else if (key == L"zoom100") {
      got = std::round(m.settings.zoom * 100);
    } else if (key == L"decodedWidth" || key == L"decodedHeight") {
      auto* panel = visibleControl<PreviewPanel>(w.root());
      if (!panel) return false;
      auto [width, height] = panel->decodedSize();
      got = key == L"decodedWidth" ? width : height;
    } else if (key == L"recordWidth") {
      got = m.status.recordWidth;
    } else if (key == L"recordHeight") {
      got = m.status.recordHeight;
    } else if (key == L"frameInputWidth") {
      got = m.status.frameInputWidth;
    } else if (key == L"frameInputHeight") {
      got = m.status.frameInputHeight;
    } else if (key == L"previewWidth") {
      got = m.previewWidth;
    } else if (key == L"previewHeight") {
      got = m.previewHeight;
    } else if (key == L"ratio") {
      got = m.settings.frameRatio == "1:1" ? 11 : m.settings.frameRatio == "4:3" ? 43 :
            m.settings.frameRatio == "3:4" ? 34 : m.settings.frameRatio == "16:9" ? 169 :
            m.settings.frameRatio == "9:16" ? 916 : 0;
    } else if (key == L"framing") {
      got = m.caps.canFrameMode ? (m.settings.frameMode == "portrait" ? 2 : m.settings.frameMode == "landscape" ? 1 : 0) : -1;
    } else if (key == L"frameFit") {
      got = m.settings.frameFit == "fit" ? 1 : 0;
    } else if (key == L"angle") {
      got = m.status.rotation;
    } else if (key == L"pose") {
      got = m.status.sourceRotation;
    } else if (key == L"frontCamera") {
      got = m.caps.frontCamera ? 1 : 0;
    } else if (key == L"canPhoto") {
      got = m.canPhoto() ? 1 : 0;
    } else if (key == L"manualFocus") {
      got = m.caps.manualFocus ? 1 : 0;
    } else if (key == L"hasTorch") {
      got = m.caps.hasTorch ? 1 : 0;
    } else if (key == L"cameraReady") {
      got = m.cameraReady() ? 1 : 0;
    } else if (key == L"focusPoint") {
      got = m.hasFocusPoint ? 1 : 0;
    } else if (key == L"draft") {
      got = m.prompt.editing ? 1 : 0;
    } else if (key == L"promptOverlay") {
      got = m.prompt.overlay ? 1 : 0;
    } else if (key == L"promptOverlayVisible") {
      got = m.prompt.overlayVisible ? 1 : 0;
    } else if (key == L"promptProgress") {
      got = m.prompt.progress;
    } else if (key == L"promptOverlayY") {
      got = m.prompt.overlayY;
    } else if (key == L"promptPlaying") {
      got = m.prompt.playing ? 1 : 0;
    } else if (key == L"paragraphs") {
      got = static_cast<double>(m.prompt.paragraphs.size());
    } else if (key == L"fontSize") {
      got = m.prompt.fontSize;
    } else if (key == L"dialog") {
      got = w.modalOpen() ? 1 : 0;
    } else if (key == L"selectedFile") {
      got = m.selectedFile + 1;
    } else if (key == L"pool") {
      got = static_cast<double>(m.files.size());
    } else if (key == L"external") {
      for (const auto& f : m.files) if (f.projectSource) ++got;
    } else if (key == L"markers") {
      for (const auto& t : m.takes) {
        for (const auto& mark : t.markers) if (t.contains(mark)) ++got;
      }
    } else if (key.rfind(L"audio", 0) == 0 && take(5)) {
      got = static_cast<int>(take(5)->audio);
    } else if (key.rfind(L"ready", 0) == 0 && take(5)) {
      got = take(5)->info && take(5)->info->ok ? 1 : 0;
    } else if (key.rfind(L"missing", 0) == 0 && take(7)) {
      got = take(7)->error.empty() ? 0 : 1;
    } else if (key.rfind(L"volume", 0) == 0 && take(6)) {
      got = take(6)->volume;
    } else if (key.rfind(L"wave", 0) == 0 && take(4)) {
      got = take(4)->wave(false).empty() ? 0 : 1;
    } else if (key.rfind(L"live", 0) == 0 && take(4)) {
      got = take(4)->live ? 1 : 0;
    } else if (key.rfind(L"in", 0) == 0 && take(2)) {
      got = take(2)->in;
    } else if (key.rfind(L"len", 0) == 0 && take(3)) {
      got = take(3)->length;
    } else if (key.rfind(L"start", 0) == 0 && take(5)) {
      got = take(5)->start;
    } else {
      write(L"expect: unknown key " + key);
      return false;
    }
    write(fmt(L"      %s = %.3f (expected %.3f)", key.c_str(), got, want));
    return std::abs(got - want) <= tol;
  }
  if (cmd == L"event") {  // an event as if it came from the core, e.g. event {"type":"phones",...}
    return main_.injectEvent(narrow(rest()));
  }
  if (cmd == L"video" || cmd == L"relink") return main_.openVideo(rest(), cmd == L"relink");
  if (cmd == L"drop") {
    std::wistringstream paths(rest());
    std::vector<std::wstring> files;
    for (std::wstring p; std::getline(paths, p, L'|');) if (!p.empty()) files.push_back(p);
    return w.onDropFiles && w.onDropFiles(files);
  }
  if (cmd == L"openscript" || cmd == L"openscript-fails") {  // same path as the 打开 button
    bool ok = main_.openScript((std::filesystem::path(scriptDir_) / rest()).wstring());
    return cmd == L"openscript" ? ok : !ok;
  }
  if (cmd == L"quit") {
    write(fmt(L"SCRIPT_DONE failures=%d", failures_));
    App::get().quit(failures_ == 0 ? 0 : 3);
    *waitSeconds = -1;
    return true;
  }
  return false;
}

}  // namespace app
