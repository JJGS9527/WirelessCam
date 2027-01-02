#include "app/MainWindow.h"
#include <tuple>
#include "app/Editor.h"

#include "app/ControlPanel.h"
#include "app/ClipPanel.h"
#include "app/DemoPhone.h"
#include "app/Dialogs.h"
#include "app/FilesPanel.h"
#include "app/MeterPanel.h"
#include "app/PreviewPanel.h"
#include "app/SourceMonitor.h"
#include "app/PromptPanel.h"
#include "app/TimelinePanel.h"
#include "app/Transfers.h"
#include "app/Workspace.h"
#include "app/ScreenPanel.h"
#include "media/PreviewDecoder.h"
#include "media/Player.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>

namespace app {

using namespace ui;

namespace {

class SidePanels : public Widget {
 public:
  void layout() override {
    for (const auto& c : children()) c->setBounds(bounds());
  }
  bool acceptsMouse() const override { return false; }
};

bool isDir(const std::wstring& p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// Check the target (or the parent for a new folder) without leaving a probe file behind.
bool canStoreMedia(const std::wstring& dir) {
  const std::wstring folder = dir + L"\\录制文件";
  bool exists = isDir(folder);
  HANDLE h = CreateFileW(exists ? folder.c_str() : dir.c_str(),
                         exists ? FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY : FILE_ADD_SUBDIRECTORY,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  CloseHandle(h);
  return true;
}

bool validIpv4(const std::wstring& s) {
  int parts = 0;
  size_t i = 0;
  while (i <= s.size()) {
    size_t dot = s.find(L'.', i);
    if (dot == std::wstring::npos) dot = s.size();
    std::wstring part = s.substr(i, dot - i);
    if (part.empty() || part.size() > 3 || (part.size() > 1 && part[0] == L'0') ||
        part.find_first_not_of(L"0123456789") != std::wstring::npos || _wtoi(part.c_str()) > 255) return false;
    ++parts;
    i = dot + 1;
  }
  return parts == 4;
}

}  // namespace

std::wstring defaultSaveFolder() {
  wchar_t buf[MAX_PATH * 4];
  DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
  if (!n || n >= std::size(buf)) return appDataFolder() + L"\\录制文件";
  std::wstring exeDir(buf, n);
  exeDir = exeDir.substr(0, exeDir.find_last_of(L'\\'));
  if (exeDir.size() > 1 && exeDir[1] == L':') exeDir[0] = static_cast<wchar_t>(towupper(exeDir[0]));
  for (std::wstring dir = exeDir; dir.size() > 3;) {
    if (isDir(dir + L"\\android") && isDir(dir + L"\\pc") &&
        GetFileAttributesW((dir + L"\\pc\\CMakeLists.txt").c_str()) != INVALID_FILE_ATTRIBUTES) {
      exeDir = dir;
      break;
    }
    size_t slash = dir.find_last_of(L'\\');
    if (slash == std::wstring::npos) break;
    dir = dir.substr(0, slash);
  }
  if (canStoreMedia(exeDir)) return exeDir + L"\\录制文件";
  // A system-wide installation can be read-only for standard users.
  PWSTR base = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &base))) {
    const std::wstring videos(base);
    CoTaskMemFree(base);
    if (canStoreMedia(videos)) return videos + L"\\录制文件";
  }
  return appDataFolder() + L"\\录制文件";
}

std::wstring appDataFolder() {
  PWSTR base = nullptr;
  std::wstring p;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) {
    p = std::wstring(base) + L"\\WirelessCam";
    CoTaskMemFree(base);
    CreateDirectoryW(p.c_str(), nullptr);
  }
  return p;
}

MainWindow::MainWindow(bool demo, const std::wstring& dataDir, bool offline, const std::wstring& mediaDir)
    : model_(demo) {
  model_.offline = offline;
  if (offline) model_.previewMode = 1;
  model_.saveFolder = offline && !mediaDir.empty() ? mediaDir : defaultSaveFolder();
  json::Value draft;
  bool draftRecovered = false;
  draftPath_ = dataDir + L"\\prompt.json";
  if (!demo) {
    draft = json::loadState(draftPath_, "documents", draftRecovered);
    if (draft["documents"][0].isString()) {
      auto& p = model_.prompt;
      p.setText(draft["documents"][0].wstr());
      p.speed = static_cast<float>(std::clamp(draft["speed"].num(p.speed), 0., 1.));
      p.fontSize = static_cast<float>(std::clamp(draft["fontSize"].num(p.fontSize), 12., 64.));
      p.autoStart = draft["autoStart"].b(p.autoStart);
      p.overlay = draft["overlay"].b(false);
      p.overlayY = static_cast<float>(std::clamp(draft["overlayY"].num(0), 0., 1.));
    }
  }

  Window::Options o;
  o.title = L"无线相机";
  o.width = 1600;
  o.height = 860;
  o.minWidth = 960;
  o.minHeight = 540;
  o.layoutWidth = 1280;
  o.layoutHeight = 720;
  o.maximized = true;
  window_ = std::make_unique<Window>(o);
  hwnd_ = window_->hwnd();

  ComPtr<ID2D1Multithread> lock;
  if (!demo) {
    // Direct2D's lock also guards the decoder's use of the shared Direct3D device context.
    Graphics::get().d2d()->QueryInterface(IID_PPV_ARGS(&lock));
    if (lock && !offline) {
      decoder_ = std::make_unique<media::PreviewDecoder>(Graphics::get().d3d(), lock.Get(), [this] {
        if (!framePosted_.exchange(true)) PostMessageW(hwnd_, kFrameMessage, 0, 0);
      });
    } else if (!lock) {
      log(L"Preview: no Direct2D multithread lock, live view disabled");
    }
  }

  editor_ = std::make_unique<Editor>(model_, hwnd_, kEditorMessage, dataDir);
  if (lock) {
    editor_->createPlayer(Graphics::get().d3d(), lock.Get(), [this] {
      if (!playPosted_.exchange(true)) PostMessageW(hwnd_, kPlayFrameMessage, 0, 0);
    });
  }

  auto root = std::make_unique<Workspace>(model_, *editor_);
  workspace_ = root.get();
  thumbs_ = std::make_unique<media::Thumbnails>([this] { PostMessageW(hwnd_, kThumbnailMessage, 0, 0); });
  files_ = root->add<FilesPanel>(model_, *thumbs_);
  auto* monitors = root->add<SidePanels>();
  preview_ = monitors->add<PreviewPanel>(model_, decoder_.get(), *editor_);
  source_ = monitors->add<SourceMonitor>(model_, *editor_, hwnd_, kSourceMessage);
  source_->onAppend = [this] { workspace_->select(Workspace::Page::Edit); };
  prompt_ = root->add<PromptPanel>(model_);
  auto* side = root->add<SidePanels>();
  controls_ = side->add<ControlPanel>(model_);
  clip_ = side->add<ClipPanel>(model_, *editor_);
  delivery_ = side->add<DeliveryPanel>(model_, *editor_);
  timeline_ = root->add<TimelinePanel>(model_, *editor_, *thumbs_);
  meters_ = root->add<MeterPanel>(model_);
  screen_ = root->add<ScreenPanel>(model_, *editor_, *thumbs_, dataDir);
  screen_->onOpen = [this] { chooseVideo(false); };
  screen_->onAppend = [this](const std::wstring& path) {
    workspace_->select(Workspace::Page::Edit);
    if (workspace_->page() != Workspace::Page::Edit || !editor_->addFiles({path}))
      window_->toast(L"成片已保存，未加入时间线。可从录屏目录的「成片」文件夹导入。");
  };
  workspace_->setPanels(files_, monitors, prompt_, side, timeline_, meters_, screen_);
  workspace_->changeMode = [this](int mode) { preview_->setMode(mode); };
  workspace_->save = [this] { saveNow(); };
  window_->setRoot(std::move(root));

  preview_->onRecord = [this] { record(); };
  preview_->onModeChanged = [this] { updateSidePanel(); };
  clip_->onImport = [this] { chooseVideo(false); };
  clip_->onRelink = [this] { chooseVideo(true); };
  preview_->onPhoto = [this] { photo(); };
  preview_->onSettingsChanged = [this] { controls_->syncFromModel(); };
  preview_->onPlayheadMoved = [this] { timeline_->invalidate(); };
  timeline_->onPreview = [this] {
    if (source_->active()) workspace_->select(Workspace::Page::Edit);
    if (!model_.recording() && model_.previewMode != 1) preview_->setMode(1);
  };
  timeline_->onRelink = [this] { chooseVideo(true); };
  files_->onSelection = [this] { source_->refresh(); };
  files_->onVideoDrag = [this](int i, Point p, bool finish) {
    int slot = timeline_->mediaDrop(p, finish);
    if (!finish || i < 0 || slot < 0 || i >= static_cast<int>(model_.files.size())) return;
    // SourceMonitor checks readiness and preserves the selected I/O range.
    // Do not fall back to a full clip while the media is still loading.
    if (source_->active()) source_->append(slot);
    else editor_->addFiles({model_.files[i].path}, slot);
  };
  files_->onRemove = [this] {
    int i = model_.selectedFile;
    if (i < 0 || i >= static_cast<int>(model_.files.size())) return;
    if (editor_->removeMedia(model_.files[i].path) && transfers_) transfers_->syncProjectFiles();
  };
  files_->onImport = [this] { chooseVideo(false); };
  if (!demo) {
    DragAcceptFiles(hwnd_, TRUE);
    window_->onDropFiles = [this](const std::vector<std::wstring>& paths) {
      if (screen_->visible()) return screen_->drop(paths);
      if (paths.size() == 1) {
        auto dot = paths.front().find_last_of(L'.');
        auto ext = dot == std::wstring::npos ? L"" : paths.front().substr(dot);
        if (!_wcsicmp(ext.c_str(), L".txt") || !_wcsicmp(ext.c_str(), L".docx"))
          return openScript(paths.front());
      }
      if (source_->active()) return importMedia(paths);
      std::vector<std::wstring> videos;
      for (const auto& path : paths) {
        FileKind kind;
        if (supportedMedia(path, &kind) && kind == FileKind::Video) videos.push_back(path);
      }
      if (videos.empty()) {
        window_->toast(L"可拖入 MP4、MOV、M4V 视频，或单独拖入 TXT、DOCX 提词稿。");
        return false;
      }
      return editor_->addFiles(videos);
    };
  }
  files_->onRefresh = [this] {
    thumbs_->clear();
    editor_->retryMissing();
    if (transfers_) transfers_->refresh();
    if (!source_->ready()) source_->refresh(true);
    files_->invalidate();
    timeline_->invalidate();
  };
  preview_->onConnectPhone = [this](const FoundPhone& p) { connectTo(p); };
  preview_->onManualAddress = [this] { askAddress(); };
  preview_->onCancelConnect = [this] { coreCommand(R"({"cmd":"disconnect"})"); };
  preview_->onForgetPhone = [this](const std::string& ip) {
    coreCommand(json::Object().add("cmd", "forget").add("ip", ip).str());
  };
  controls_->onSettingsChanged = [this] { preview_->syncFromModel(); };
  controls_->onDisconnect = [this] { coreCommand(R"({"cmd":"disconnect"})"); };
  meters_->onPickDevice = [this](const std::string& id) {
    coreCommand(json::Object().add("cmd", "micDevice").add("id", id).str());
  };
  files_->onOpenFile = [this](int i) {
    if (model_.demo) {
      if (model_.files[i].kind != FileKind::Video) return;
      preview_->setMode(1);
      window_->toast(L"在“时间线预览”里回放（示例）");
      return;
    }
    const FileItem& f = model_.files[i];
    if (f.state == FileState::Failed && f.projectSource) {
      for (int j = 0; j < static_cast<int>(model_.takes.size()); ++j) {
        if (model_.takes[j].path != f.path) continue;
        model_.selectedTake = j;
        timeline_->onPreview();
        chooseVideo(true);
        return;
      }
      window_->toast(L"请将素材放回原路径再按 F5，或移除引用后重新导入。");
    } else if (f.state == FileState::Failed && transfers_) {
      transfers_->retry(f.job);
    } else if (!f.path.empty() && supportedMedia(f.path)) {
      // Played or shown by the program Windows uses for this kind of file.
      ShellExecuteW(hwnd_, L"open", f.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else {
      window_->toast(L"这个文件还没有传到电脑上。");
    }
  };
  files_->onAddToTimeline = [this](int i) {
    if (source_->active()) return source_->append();
    if (i < 0 || i >= static_cast<int>(model_.files.size())) {
      window_->toast(L"先在列表里点一下要加入的视频。");
      return;
    }
    const FileItem& f = model_.files[static_cast<size_t>(i)];
    if (f.kind != FileKind::Video) {
      window_->toast(L"照片不能放进时间线。");
    } else if (model_.demo) {
      window_->toast(L"演示模式下的示例文件不能加入时间线。");
    } else if (f.path.empty() || f.state == FileState::Transferring || f.state == FileState::Aligning ||
               f.state == FileState::Failed) {
      window_->toast(L"这个视频还没有合成好。");
    } else {
      openVideo(f.path);
    }
  };
  editor_->onToast = [this](const std::wstring& m) { window_->toast(m, 3.5); };
  editor_->onImported = [this] { timeline_->onPreview(); };
  editor_->onChanged = [this] {
    updateSidePanel();
    timeline_->invalidate();
    preview_->invalidate();
  };
  editor_->onExported = [this](const std::wstring& path, double seconds) {
    if (transfers_) transfers_->noteExported(path, seconds);
  };
  prompt_->onPopOut = [this] { popOutPrompt(); };
  prompt_->onPopIn = [this] { popInPrompt(); };
  prompt_->onSave = [this] { saveNow(); };
  prompt_->onRefresh = [this] {
    preview_->invalidate();
    if (promptWindow_) promptWindow_->invalidate();
  };
  preview_->onTogglePrompt = [this] { prompt_->toggleOverlay(); };
  preview_->onPromptChange = [this](bool persist) { prompt_->refresh(persist); };
  window_->onShortcut = [this](const KeyEvent& e) { return shortcut(e); };
  window_->onCloseRequest = [this] {
    if (!screen_->closeRequest()) return false;
    if (!editor_->exporting()) return true;
    return MessageBoxW(hwnd_, L"导出还没有完成。要取消导出并退出吗？", L"无线相机",
                       MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES;
  };
  window_->onAppMessage = [this](UINT msg, WPARAM, LPARAM) {
    if (msg == kCoreMessage) {
      core_.pump([this](const json::Value& ev) { onEvent(ev); });
    } else if (msg == kFrameMessage) {
      framePosted_ = false;
      preview_->frameReady();
    } else if (msg == kMergeMessage && transfers_) {
      transfers_->mergeFinished();
    } else if (msg == kEditorMessage) {
      editor_->onMessage();
    } else if (msg == kSourceMessage) {
      source_->onMessage();
    } else if (msg == kPlayFrameMessage) {
      playPosted_ = false;
      if (source_->active()) source_->frameReady();
      else preview_->invalidate();
    } else if (msg == kThumbnailMessage) {
      thumbs_->receive();
      if (screen_->visible()) screen_->invalidate();
      timeline_->invalidate();
      files_->invalidate();
    }
  };

  if (demo) {
    demoPhone_ = std::make_unique<DemoPhone>([this](const std::string& e) { injectEvent(e); });
    model_.send = [this](const std::string& m) { demoPhone_->handle(m); };
    demoPhone_->start();
  } else {
    model_.send = [this](const std::string& m) { core_.send(m); };
    SHCreateDirectoryExW(nullptr, dataDir.c_str(), nullptr);
    if (!offline && !core_.start(dataDir, hwnd_, kCoreMessage, decoder_.get())) {
      window_->toast(L"内部错误：无法启动连接模块。", 6);
    }
    model_.files.clear();
    transfers_ = std::make_unique<Transfers>(
        model_, model_.saveFolder, dataDir, [this](const std::string& c) { core_.command(c); }, hwnd_, kMergeMessage);
    transfers_->onFilesChanged = [this] { files_->rebuild(); };
    transfers_->onProgress = [this] { files_->invalidate(); };
    transfers_->onMessage = [this](const std::wstring& m) { window_->toast(m, 4); };
    transfers_->onTakeUpdated = [this](const std::string&) { timeline_->invalidate(); };
    transfers_->onSaveTimeline = [this] { return editor_->saveNow(); };
    files_->rebuild();
    editor_->load();
    transfers_->syncProjectFiles();
    if (draft["documents"][0].isString()) {
      if (draft["editing"].b()) workspace_->showPrompt();
      prompt_->restoreDraft(draft["documents"][0].wstr(), draft["editing"].b(), draftRecovered);
    }
    if (draftRecovered) window_->toast(draft.isObject() ? L"已从备份恢复提词稿。" : L"提词稿无法读取，原文件已保留。", 5);
    if (!offline) transfers_->resume();
  }
  updateTitle();
  updateSidePanel();

  App::get().setTimer(0.1, [this] { tick(); }, true, this);
  App::get().setTimer(1.0 / 30, [this] { pollMic(); }, true, this);
}

MainWindow::~MainWindow() {
  App::get().cancelTimers(this);
  source_->activate(false);
  if (editor_->playing()) editor_->pause();
  if (!prompt_->saveDraft(draftPath_, true)) log(L"Prompt: unable to save on exit");
  // A merge in progress stops (it starts again next time); then no more events or frames: the
  // core, the decoder, the windows.
  transfers_.reset();
  core_.stop();
  demoPhone_.reset();
  model_.send = nullptr;
  decoder_.reset();
  if (promptWindow_) promptWindow_->onClosed = nullptr;
  promptWindow_.reset();
  editor_->onToast = [](const std::wstring& error) { ui::log(error); };
  window_.reset();
  thumbs_.reset();
  editor_.reset();
}

void MainWindow::show() { window_->show(); }

void MainWindow::panelLayout(bool value) {
  workspace_->setPanelLayout(value);
  files_->title()->setText(value ? L"素材库" : L"媒体池");
  preview_->title()->setText(value ? L"预览窗口" : L"时间线监看");
  if (value && promptWindow_) popInPrompt();
}

void MainWindow::showScreen() { workspace_->select(Workspace::Page::Screen); }

int MainWindow::currentPage() const { return static_cast<int>(workspace_->page()) + 1; }

double MainWindow::displayedTime() const {
  if (screen_->visible()) return screen_->displayedTime();
  return source_->active() && source_->ready() ? source_->displayedTime() : preview_->displayedTime();
}

bool MainWindow::displayedProxy() const {
  if (screen_->visible()) return false;
  const auto* player = source_->active() ? source_->transport().player() : editor_->player();
  return player && (source_->active() || model_.previewMode == 1) && player->showingProxy();
}

bool MainWindow::allowPanelSwitch() const {
  return !screen_->busy() && !model_.recording() && startAsked_ < 0 && !(transfers_ && transfers_->busy()) &&
         !editor_->dragging() && !editor_->scrubbing() && !source_->transport().scrubbing() &&
         !files_->dragging() && !exporting() && !importing();
}

bool MainWindow::injectEvent(const std::string& jsonText) {
  bool ok = false;
  json::Value v = json::Value::parse(jsonText, &ok);
  if (!ok || !v.isObject()) return false;
  onEvent(v);
  return true;
}

void MainWindow::coreCommand(const std::string& json) {
  if (demoPhone_) {
    demoPhone_->command(json);
  } else {
    core_.command(json);
  }
}

void MainWindow::repaintAll() {
  window_->invalidate();
  if (promptWindow_) promptWindow_->invalidate();
}

void MainWindow::onEvent(const json::Value& ev) {
  const std::string& type = ev["type"].str();
  if (type == "log") {
    log(L"Core: " + ev["message"].wstr());
    return;
  }
  bool wasRecording = model_.recording();
  const auto captureSize = [&]() {
    const auto& status = model_.status;
    return std::tuple(status.recordWidth, status.recordHeight, status.frameInputWidth, status.frameInputHeight,
                      status.sampleWidth, status.sampleHeight, status.imageWidth, status.imageHeight);
  };
  const auto oldSize = captureSize();
  if (model_.onPhoneEvent(ev)) files_->rebuild();
  if (transfers_) {
    if (type == "error" && transfers_->audioPending()) {
      const std::string& code = ev["code"].str();
      // The phone refused to start: the PC recording that began with the request goes.
      if (code == "mode" || code == "storage" || code == "record" || code == "busy" || code == "camera" || code == "format" || code == "offline") {
        transfers_->dropAudio();
      }
    }
    transfers_->onEvent(ev);
  }

  if (type == "connState" || type == "phones") {
    preview_->connectionChanged();
    controls_->statusChanged();
    updateTitle();
  } else if (type == "connected") {
    if (decoder_) decoder_->reset();
    if (model_.cameraReady()) model_.requestKeyframe();
    preview_->syncFromModel();
    preview_->connectionChanged();
    controls_->syncFromModel();
    controls_->statusChanged();
    updateTitle();
    if (!model_.cameraReady()) {
      window_->toast(model_.cameraError, 8);
    } else if (!model_.caps.canFlip) {
      // Before 0.2.1 the phone turned and squeezed the preview itself.
      window_->toast(L"手机上的无线相机版本太旧（" + widen(model_.device.app) + L"），画面方向会不对，请更新手机端。", 8);
    } else {
      window_->toast(model_.deviceName() + L" 已连接");
    }
    log(L"Connected to " + ev["ip"].wstr() + L" (" + widen(model_.device.model) + L", app " + widen(model_.device.app) + L")");
    repaintAll();
  } else if (type == "disconnected") {
    if (decoder_) decoder_->reset();
    startAsked_ = -10;
    preview_->connectionChanged();
    controls_->syncFromModel();
    controls_->statusChanged();
    updateTitle();
    if (!ev["byUser"].b()) window_->toast(ev["message"].wstr(), 4);
    log(L"Disconnected: " + ev["message"].wstr());
    repaintAll();
  } else if (type == "needPin") {
    std::wstring error;
    if (ev["wrongPin"].b()) {
      error = L"配对码不对，请再看一下手机屏幕。";
    } else if (ev["code"].str() == "auth") {
      error = L"手机上的配对已经重置，请重新输入配对码。";
    }
    askPin(ev["ip"].str(), ev["name"].str(), error);
  } else if (type == "connectFailed") {
    std::wstring m = ev["message"].wstr();
    if (!m.empty()) window_->toast(m, 4);
  } else if (type == "settings") {
    controls_->syncFromModel();
    preview_->syncFromModel();
  } else if (type == "status") {
    preview_->statusChanged();
    // Display the size immediately, without waiting for the device battery timer.
    if (captureSize() != oldSize) controls_->statusChanged();
    if (model_.recording() != wasRecording) {
      controls_->syncFromModel();
      timeline_->invalidate();
    }
  } else if (type == "device" || type == "clock") {
    controls_->statusChanged();
  } else if (type == "previewFormat") {
    if (captureSize() != oldSize) controls_->statusChanged();
    preview_->invalidate();
  } else if (type == "photoTaken") {
    preview_->invalidate();
    timeline_->invalidate();
  } else if (type == "recordStarted" || type == "recordFinished") {
    startAsked_ = -10;
    preview_->syncFromModel();
    controls_->syncFromModel();
    repaintAll();  // the teleprompter may start scrolling, the timeline has a new take
  } else if (type == "error") {
    startAsked_ = -10;
    std::wstring m = ev["message"].wstr();
    if (!m.empty()) window_->toast(m, 4);
    if (ev["code"].str() == "busy") controls_->syncFromModel();
  } else if (type == "micDevices") {
    micError_.clear();
    meters_->setDevices(ev);
  } else if (type == "micError") {
    std::wstring m = ev["message"].wstr();
    meters_->setError(m);
    if (m != micError_) {
      micError_ = m;
      log(L"Microphone: " + m);
    }
  }
}

void MainWindow::updateTitle() {
  std::wstring t = L"无线相机";
  if (model_.demo) {
    t += L" · 演示模式（模拟的手机，没有真正连接）";
  } else if (model_.offline) {
    t += L" · 离线剪辑";
  } else if (model_.connected()) {
    t += L" · 已连接 " + model_.deviceName() + L"（" + widen(model_.connIp) + L"）";
  } else if (model_.conn == ConnState::Connecting) {
    t += L" · 正在连接 " + widen(model_.connIp) + L"…";
  } else if (model_.conn == ConnState::Idle) {
    t += L" · 未连接";
  } else {
    t += L" · 正在查找手机…";
  }
  window_->setTitle(t);
}

void MainWindow::connectTo(const FoundPhone& p) {
  if (!p.paired && p.online) {
    askPin(p.ip, p.name, L"");  // the phone will ask for the code anyway
    return;
  }
  coreCommand(json::Object().add("cmd", "connect").add("ip", p.ip).add("pin", "").str());
}

void MainWindow::askPin(const std::string& ip, const std::string& name, const std::wstring& error) {
  if (window_->modalOpen()) window_->closePopup();  // the newer request replaces an open dialog
  InputDialogOptions o;
  o.title = L"输入配对码";
  o.message = L"请输入" + phoneName(name) + L"（" + widen(ip) + L"）上“无线相机”显示的 6 位配对码。";
  o.placeholder = L"6 位数字";
  o.okText = L"连接";
  o.error = error;
  o.digitsOnly = true;
  o.maxLength = 6;
  showInputDialog(*window_, o, [this, ip](const std::wstring& text, std::wstring& err) {
    if (text.size() != 6) {
      err = L"配对码是 6 位数字。";
      return false;
    }
    coreCommand(json::Object().add("cmd", "connect").add("ip", ip).add("pin", narrow(text)).str());
    return true;
  });
}

void MainWindow::askAddress() {
  InputDialogOptions o;
  o.title = L"手动输入手机地址";
  o.message = L"手机上“无线相机”的主界面会显示地址，例如 192.0.2.227。";
  o.placeholder = L"手机的 IPv4 地址";
  o.okText = L"连接";
  o.maxLength = 15;
  o.allowChar = [](wchar_t c) { return (c >= L'0' && c <= L'9') || c == L'.'; };
  if (!model_.connIp.empty()) o.initial = widen(model_.connIp);
  showInputDialog(*window_, o, [this](const std::wstring& text, std::wstring& err) {
    if (!validIpv4(text)) {
      err = L"地址的格式不对，应该像 192.0.2.227 这样。";
      return false;
    }
    coreCommand(json::Object().add("cmd", "connect").add("ip", narrow(text)).add("pin", "").str());
    return true;
  });
}

// Ten times a second: recording time and waveform, simulated transfers, header texts.
void MainWindow::updateSidePanel() {
  workspace_->sync();
  bool media = workspace_->page() == Workspace::Page::Media;
  files_->setMediaPage(media);
  source_->activate(media);
  preview_->setVisible(!media);
  bool editing = model_.previewMode == 1 && !model_.recording();
  bool deliver = editing && workspace_->delivery();
  controls_->setVisible(!editing);
  clip_->setVisible(editing && !deliver);
  delivery_->setVisible(deliver);
  if (deliver) delivery_->refresh();
  else if (editing) clip_->refresh();
}

void MainWindow::saveNow() {
  if (model_.demo) return window_->toast(L"演示模式不会保存到磁盘。");
  if (flushProject()) window_->toast(L"时间线和提词器已保存。");
}

bool MainWindow::flushProject() {
  if (model_.demo) return true;
  bool ok = editor_->saveNow();
  if (!screen_->save()) ok = false;
  return prompt_->saveDraft(draftPath_, true) && ok;
}

void MainWindow::tick() {
  ++ticks_;
  if (ticks_ % 5 == 0) prompt_->saveDraft(draftPath_, false);
  if (decoder_ && decoder_->takeKeyframeRequest() && model_.connected()) model_.requestKeyframe();
  if (startAsked_ > 0 && nowSeconds() - startAsked_ > 3) startAsked_ = -10;
  if (ticks_ % 5 == 0) preview_->updateInfo();
  if (transfers_ && !model_.offline) transfers_->tick();
  editor_->tick();
  if (transfers_ && !editor_->dragging()) transfers_->syncProjectFiles();
  source_->tick();
  updateSidePanel();
  float peak = micPeak_;
  micPeak_ = -100;
  if (!model_.busy()) return;
  model_.tick(&peak);
  files_->invalidate();
  preview_->invalidate();
  timeline_->invalidate();
}

void MainWindow::pollMic() {
  if (model_.offline || (model_.previewMode == 1 && !model_.recording())) {
    std::array<float, 4> levels{-100, -100, -100, -100};
    Editor& transport = source_->active() ? source_->transport() : *editor_;
    const Model& monitor = source_->active() ? source_->source() : model_;
    if (transport.player()) {
      levels = transport.player()->takePeaks();
    } else if (monitor.demo && monitor.playing) {
      // The demo has waveforms, but no player or output device.
      int i = monitor.takeAt(monitor.playhead);
      if (i >= 0) {
        const Take& t = monitor.takes[i];
        const auto& wave = t.wave(t.audio == AudioSource::Phone);
        size_t sample = static_cast<size_t>(std::max(0., t.in + monitor.playhead - t.start) * 10);
        if (t.audio != AudioSource::Mute && t.volume > 0 && sample < wave.size()) {
          levels[0] = levels[1] = 60.f * (wave[sample] - 1.f) + 20.f * std::log10(t.volume / 100.f);
        }
      }
    }
    meters_->setLevels(levels, true, source_->active());
    return;
  }
  std::array<float, 4> levels = demoPhone_ ? demoPhone_->micLevels() : core_.micLevels();
  micPeak_ = std::max({micPeak_, levels[0], levels[1]});
  meters_->setLevels(levels);
}

bool MainWindow::shortcut(const KeyEvent& e) {
  if (e.alt) return false;
  if (e.vk == VK_ESCAPE && (files_->cancelDrag() || timeline_->cancelDrag())) return true;
  if (editor_->dragging() || editor_->scrubbing() || source_->transport().scrubbing() || files_->dragging()) return true;
  if (e.vk == VK_F1) return showShortcuts(*window_, screen_->visible()), true;
  if (!e.ctrl && e.shift && e.vk >= '1' && e.vk <= '6') {
    if (!e.repeat) workspace_->select(static_cast<Workspace::Page>(e.vk - '1'));
    return true;
  }
  if (screen_->visible()) return screen_->shortcut(e);
  if (source_->active() && !e.ctrl && e.vk == VK_DELETE) {
    if (!e.repeat) files_->onRemove();
    return true;
  }
  if (source_->shortcut(e)) return true;
  const bool playback = model_.previewMode == 1;
  const bool editKey = e.ctrl ? e.vk == 'D' :
      (e.vk == 'S' || e.vk == 'Q' || e.vk == 'W' || e.vk == VK_DELETE || e.vk == VK_BACK ||
       (e.vk == 'M' && !model_.recording()));
  // A source or live picture has its own position. Don't apply destructive keys
  // to a different frame on the timeline or take a photo from the edit page.
  if (editKey && (source_->active() || !playback)) {
    if (!e.repeat) window_->toast(L"请先切到剪辑页（Shift+3）再编辑时间线。");
    return true;
  }
  if (e.ctrl) {
    // Undo and redo the timeline's edits.
    if (e.vk == 'Z' && !e.shift) return editor_->undo(), true;
    if (e.vk == 'Y' || (e.vk == 'Z' && e.shift)) return editor_->redo(), true;
    if (e.vk == 'O') return chooseVideo(false), true;
    if (e.vk == 'E') {
      if (!e.repeat) editor_->exportVideo(e.shift);
      return true;
    }
    if (e.vk == 'S') {
      if (!e.repeat) saveNow();
      return true;
    }
    if (e.vk == 'G') {
      if (source_->active()) timeline_->onPreview();
      timeline_->goTo();
      return true;
    }
    if (e.vk == 'D') {
      if (!e.repeat) editor_->duplicate();
      return true;
    }
    if (e.vk == '0') return timeline_->fit(), true;
    if (e.vk == VK_LEFT || e.vk == VK_RIGHT) {
      timeline_->onPreview();
      editor_->jumpMarker(e.vk == VK_LEFT ? -1 : 1);
      return true;
    }
    return false;
  }
  if (!playback && !e.shift && !e.alt && e.vk == 'P') {
    if (!e.repeat) prompt_->toggleOverlay();
    return true;
  }
  if (e.vk == VK_F5) return files_->onRefresh(), true;
  if (e.vk == 'N') {
    if (!e.repeat) timeline_->toggleSnap();
    return true;
  }
  if (e.vk == 'M') {
    if (!e.repeat) timeline_->marker();
    return true;
  }
  if (e.vk == VK_SPACE) {
    // Live view: record. Timeline preview: play and pause.
    if (!e.repeat) {
      if (playback) {
        editor_->togglePlay();
      } else {
        record();
      }
    }
    return true;
  }
  if (e.vk == VK_RETURN) {
    if (!e.repeat && !playback) photo();
    return true;
  }
  if (e.vk == 'S') {
    if (!e.repeat) editor_->split();
    return true;
  }
  if (e.vk == VK_DELETE || e.vk == VK_BACK) {
    if (!e.repeat) editor_->removeSelected();
    return true;
  }
  if (!playback) return false;
  switch (e.vk) {
    case 'Q': case 'W': if (!e.repeat) editor_->trimToHead(e.vk == 'Q'); return true;
    case VK_LEFT: e.shift ? editor_->jumpSeconds(-1) : editor_->stepFrames(-1); return true;
    case VK_RIGHT: e.shift ? editor_->jumpSeconds(1) : editor_->stepFrames(1); return true;
    case VK_UP: editor_->jumpClip(-1); return true;
    case VK_DOWN: editor_->jumpClip(1); return true;
    case VK_HOME: editor_->seek(0); return true;
    case VK_END: editor_->seek(model_.timelineLength()); return true;
    default: return false;
  }
}

void MainWindow::record() {
  if (model_.connected() && !model_.cameraReady()) return window_->toast(model_.cameraError);
  if (!model_.connected()) {
    window_->toast(L"还没有连接手机。");
    return;
  }
  // A second press before the phone confirmed the start stops it again.
  bool starting = startAsked_ > 0 && nowSeconds() - startAsked_ < 3;
  if (model_.recording() || starting) {
    startAsked_ = -10;
    model_.stopRecording();
    return;
  }
  if (model_.settings.mode != "video") {
    window_->toast(L"拍照模式下不能录像，请先在控制面板切到“录像”。");
    return;
  }
  startAsked_ = nowSeconds();
  // The PC microphone starts first, so its recording covers the whole video.
  if (transfers_) transfers_->startAudio();
  model_.startRecording();
}

void MainWindow::photo() {
  if (model_.connected() && !model_.cameraReady()) return window_->toast(model_.cameraError);
  if (!model_.connected()) {
    window_->toast(L"还没有连接手机。");
    return;
  }
  if (!model_.canPhoto()) {
    if (model_.recording()) window_->toast(model_.caps.canPhotoDuringRecording
        ? L"60 帧及以上录像时不能拍照。" : L"当前手机不支持录像时拍照，请先停止录制。");
    else window_->toast(L"当前帧率无法拍照，请切到拍照模式。");
    return;
  }
  model_.photo();
}

void MainWindow::popOutPrompt() {
  if (promptWindow_) {
    SetForegroundWindow(promptWindow_->hwnd());
    return;
  }
  Window::Options o;
  o.title = L"提词器 · 无线相机";
  o.width = 960;
  o.height = 600;
  o.minWidth = 400;
  o.minHeight = 260;
  o.owner = window_.get();
  o.quitOnClose = false;
  promptWindow_ = std::make_unique<Window>(o);
  auto root = std::make_unique<Box>(Box::Dir::Column);
  auto* view = root->add<TeleprompterView>(model_.prompt, TeleprompterView::Style::Popout);
  view->lp.flex = 1;
  view->onChanged = [this](bool persist) { prompt_->refresh(persist); };
  promptWindow_->setRoot(std::move(root));
  promptWindow_->onShortcut = [this](const KeyEvent& e) { return shortcut(e); };
  promptWindow_->onClosed = [this] {
    prompt_->setPoppedOut(false);
    // The native window is going away; delete our object once the message is handled.
    App::get().setTimer(0, [this] { promptWindow_.reset(); }, false, this);
    window_->invalidate();
  };
  prompt_->setPoppedOut(true);
  promptWindow_->show();
}

void MainWindow::popInPrompt() {
  if (promptWindow_) promptWindow_->close();
}

size_t MainWindow::readyThumbnails() const { return thumbs_->ready(); }
bool MainWindow::exporting() const { return editor_->exporting(); }
bool MainWindow::importing() const { return editor_->importing(); }

bool MainWindow::openVideo(const std::wstring& path, bool relink) {
  if (model_.demo) {
    window_->toast(L"请在正式模式中打开本地视频。");
    return false;
  }
  if (relink ? !editor_->relink(path) : !editor_->addFile(path)) return false;
  timeline_->onPreview();
  if (relink) thumbs_->clear();
  else editor_->seek(model_.takes.back().start);
  return true;
}

bool MainWindow::importMedia(const std::vector<std::wstring>& paths) {
  if (!transfers_) return false;
  auto first = editor_->importMedia(paths);
  if (first.empty()) return false;
  transfers_->syncProjectFiles();
  files_->selectPath(first);
  return true;
}

void MainWindow::chooseVideo(bool relink) {
  if (model_.demo) return window_->toast(L"请在正式模式中打开本地视频。");
  const bool screen = !relink && screen_->visible();
  if (screen ? screen_->busy() : !editor_->canEdit()) return;
  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
    return window_->toast(L"无法打开文件选择窗口。");
  const bool media = !relink && !screen && source_->active();
  COMDLG_FILTERSPEC types[] = {{screen ? L"录屏原片" : media ? L"视频和照片" : L"视频文件",
                              screen ? L"*.mp4" : media ? L"*.mp4;*.mov;*.m4v;*.jpg;*.jpeg;*.png" : L"*.mp4;*.mov;*.m4v"}};
  dialog->SetFileTypes(1, types);
  FILEOPENDIALOGOPTIONS options = 0;
  if (SUCCEEDED(dialog->GetOptions(&options)))
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | (relink || screen ? 0 : FOS_ALLOWMULTISELECT));
  dialog->SetTitle(screen ? L"打开录屏原片，继续编辑运镜" : relink ? L"重新关联原视频" :
                   media ? L"导入媒体池" : L"打开视频并加入时间线");
  if (FAILED(dialog->Show(hwnd_))) return;
  ComPtr<IShellItemArray> files;
  DWORD count = 0;
  if (FAILED(dialog->GetResults(&files)) || FAILED(files->GetCount(&count))) {
    window_->toast(L"无法读取所选文件。");
    return;
  }
  std::vector<std::wstring> paths;
  for (DWORD i = 0; i < count; ++i) {
    ComPtr<IShellItem> file;
    PWSTR path = nullptr;
    if (FAILED(files->GetItemAt(i, &file)) || FAILED(file->GetDisplayName(SIGDN_FILESYSPATH, &path))) continue;
    paths.emplace_back(path);
    CoTaskMemFree(path);
  }
  if (paths.empty()) return window_->toast(L"请选择本地视频文件。");
  if (screen) screen_->drop(paths);
  else if (relink) openVideo(paths.front(), true);
  else if (media) importMedia(paths);
  else editor_->addFiles(paths);
}

bool MainWindow::openScript(const std::wstring& path) {
  workspace_->showPrompt();
  return prompt_->openPath(path);
}

}  // namespace app
