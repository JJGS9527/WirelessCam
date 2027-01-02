// Wireless camera, PC app: controls the phone's camera over Wi-Fi (see docs/).
//   WirelessCam.exe                 connects to the phone
//   WirelessCam.exe --demo          a pretend phone, for trying the UI and for the UI tests
//   WirelessCam.exe --demo-iphone   start directly on the simulated iPhone, without hardware
//   WirelessCam.exe --offline       local editing only, no discovery, microphone or transfers
//   WirelessCam.exe --screen        open screen recording, no capture until explicitly selected
//   WirelessCam.exe --panel         Codex side panel, local editing until live mode is selected
//   --media-dir dir                 folder of recordings to list in offline mode
//   --script file --out dir         runs a UI test script (pc/tests); --size WxH sets the window
//   --data-dir dir                  paired phones and the chosen microphone are kept there instead
//                                   of %LOCALAPPDATA%\WirelessCam (tests)
//   --export out.mp4 file:in:out... test aid: exports these clips (seconds, from each file's first
//                                   frame) without a window; writes out.mp4.result.json, exit code 0/1
//   --mfcheck file.mp4              test aid: decodes it with Windows' own decoders (the system player's);
//                                   writes file.mp4.mf.json
#include "app/Json.h"
#include "app/CodexPanel.h"
#include "app/MainWindow.h"
#include "app/Script.h"
#include "media/Exporter.h"
#include "media/MfCheck.h"
#include "ui/Gfx.h"
#include "wcam_core.h"

#include <objbase.h>
#include <shellapi.h>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <vector>

namespace {

// The live and offline views edit the same documents. Hold this handle until all
// background workers have stopped and the last autosave has completed.
struct SessionLock {
  HANDLE handle = INVALID_HANDLE_VALUE;
  ~SessionLock() {
    if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
  }
  bool open(const std::wstring& folder) {
    if (folder.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (ec) return false;
    auto path = std::filesystem::path(folder) / L".session.lock";
    handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_HIDDEN, nullptr);
    return handle != INVALID_HANDLE_VALUE;
  }
};

// --export: "path:in:out" (the path may contain a drive colon, so the numbers are taken from the end).
int runExport(const std::wstring& out, const std::vector<std::wstring>& specs) {
  std::vector<media::ExportClip> clips;
  for (const auto& s : specs) {
    size_t b = s.rfind(L':'), a = b == std::wstring::npos || b == 0 ? std::wstring::npos : s.rfind(L':', b - 1);
    if (a == std::wstring::npos) return 2;
    clips.push_back({s.substr(0, a), _wtof(s.substr(a + 1, b - a - 1).c_str()), _wtof(s.substr(b + 1).c_str())});
  }
  std::atomic<bool> cancel{false};
  media::ExportResult r = media::exportVideo(clips, out, {}, cancel);
  std::string text = json::Object()
                         .add("ok", r.ok)
                         .add("message", ui::narrow(r.message))
                         .add("seconds", r.seconds)
                         .add("bytes", r.bytes)
                         .add("copied", r.copiedFrames)
                         .add("encoded", r.encodedFrames)
                         .add("encoder", r.encoder)
                         .str();
  FILE* f = nullptr;
  if (_wfopen_s(&f, (out + L".result.json").c_str(), L"wb") == 0 && f) {
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
  }
  return r.ok ? 0 : 1;
}

int runMfCheck(const std::wstring& path) {
  media::MfCheckResult r = media::mfCheck(path);
  std::string text = json::Object()
                         .add("ok", r.ok)
                         .add("error", r.error)
                         .add("videoFrames", r.videoFrames)
                         .add("audioSamples", r.audioSamples)
                         .add("lastVideoSeconds", r.lastVideoSeconds)
                         .str();
  FILE* f = nullptr;
  if (_wfopen_s(&f, (path + L".mf.json").c_str(), L"wb") == 0 && f) {
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
  }
  return r.ok ? 0 : 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

  std::wstring script, outDir, dataDir, exportOut, mfCheckFile, mediaDir;
  std::vector<std::wstring> exportClips;
  float width = 0, height = 0;
  bool demo = false, demoIPhone = false, offline = false, panel = false, screen = false;
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; i < argc; ++i) {
    std::wstring a = argv[i];
    if (a == L"--script" && i + 1 < argc) {
      script = argv[++i];
    } else if (a == L"--out" && i + 1 < argc) {
      outDir = argv[++i];
    } else if (a == L"--size" && i + 1 < argc) {
      swscanf_s(argv[++i], L"%fx%f", &width, &height);
    } else if (a == L"--demo" || a == L"--demo-iphone") {
      demo = true;
      demoIPhone = a == L"--demo-iphone";
    } else if (a == L"--screen") {
      screen = true;
      offline = true;
    } else if (a == L"--panel") {
      panel = true;
    } else if (a == L"--offline") {
      offline = true;
    } else if (a == L"--media-dir" && i + 1 < argc) {
      mediaDir = argv[++i];
    } else if (a == L"--data-dir" && i + 1 < argc) {
      dataDir = argv[++i];
    } else if (a == L"--mfcheck" && i + 1 < argc) {
      mfCheckFile = argv[++i];
    } else if (a == L"--export" && i + 1 < argc) {
      exportOut = argv[++i];
      while (i + 1 < argc && std::wstring(argv[i + 1]).rfind(L"--", 0) != 0) exportClips.push_back(argv[++i]);
    }
  }
  LocalFree(argv);

  if (!mfCheckFile.empty()) {
    int code = runMfCheck(mfCheckFile);
    CoUninitialize();
    return code;
  }
  if (!exportOut.empty()) {
    ui::log(L"Start (core " + ui::widen(wcam_core_version()) + L") export test");
    int code = runExport(exportOut, exportClips);
    CoUninitialize();
    return code;
  }

  SessionLock session;
  if (!demo || panel) {
    std::error_code ec;
    if (dataDir.empty()) dataDir = app::appDataFolder();
    if (!dataDir.empty()) dataDir = std::filesystem::absolute(dataDir, ec).wstring();
    if (!ec && !mediaDir.empty()) mediaDir = std::filesystem::absolute(mediaDir, ec).wstring();
    SetLastError(ERROR_SUCCESS);
    if (ec || !session.open(dataDir)) {
      std::wstring reason = GetLastError() == ERROR_SHARING_VIOLATION
          ? L"这个工程已经打开。请先关闭原来的无线相机窗口，再切换模式。"
          : L"无法写入工程目录，请检查路径和文件夹权限。";
      ui::log(reason);
      if (script.empty() && !panel) MessageBoxW(nullptr, reason.c_str(), L"无线相机", MB_ICONWARNING);
      CoUninitialize();
      return 4;
    }
  }
  ui::log(L"Start (core " + ui::widen(wcam_core_version()) + L")" + (demo ? L" demo" : L""));
  std::wstring error;
  if (!ui::Graphics::get().init(&error)) {
    ui::log(L"Graphics init failed: " + error);
    MessageBoxW(nullptr, error.c_str(), L"无线相机", MB_ICONERROR);
    CoUninitialize();
    return 1;
  }

  int code = 0;
  if (panel) {
    code = app::runCodexPanel(dataDir, mediaDir, demo, demoIPhone, screen);
  } else {
    app::MainWindow main(demo, dataDir, offline && !demo, mediaDir);
    if (screen) main.showScreen();
    main.show();
    if (demoIPhone) main.model().selectDemoPhone(true);
    if (width > 0 && height > 0) main.window().setClientSize(width, height);
    std::unique_ptr<app::ScriptRunner> runner;
    if (!script.empty()) {
      runner = std::make_unique<app::ScriptRunner>(main, script, outDir);
      runner->start();
    }
    code = ui::App::get().run();
  }
  ui::log(ui::fmt(L"Exit %d", code));
  ui::Graphics::get().shutdown();
  CoUninitialize();
  return code;
}
