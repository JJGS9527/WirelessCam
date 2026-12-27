#include "app/Transfers.h"

#include "media/Merger.h"
#include "ui/Window.h"
#include "wcam_core.h"

#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <set>

namespace app {

namespace {

std::wstring stampNow() {
  SYSTEMTIME t;
  GetLocalTime(&t);
  return ui::fmt(L"%04d%02d%02d_%02d%02d%02d_%03d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
}

int64_t nowMs() {
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  int64_t t = (static_cast<int64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
  return t / 10000 - 11644473600000LL;
}

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

int64_t fileBytes(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if (path.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) ||
      (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return -1;
  ULARGE_INTEGER bytes{};
  bytes.LowPart = a.nFileSizeLow;
  bytes.HighPart = a.nFileSizeHigh;
  return static_cast<int64_t>(bytes.QuadPart);
}

bool validMediaName(const std::string& name) {
  return !name.empty() && name.find_first_of("\\/:*?\"<>|") == std::string::npos &&
         name.find('\0') == std::string::npos && (name.ends_with(".mp4") || name.ends_with(".jpg"));
}

void removeFile(const std::wstring& p) {
  if (!p.empty()) DeleteFileW(p.c_str());
}

// Test aid: WCAM_KEEP_WORK=1 leaves the downloaded original and the PC recording in .work after a
// merge, so the sync of the result can be checked against the phone's own sound afterwards.
bool keepWork() {
  wchar_t v[4] = {};
  return GetEnvironmentVariableW(L"WCAM_KEEP_WORK", v, 4) == 1 && v[0] == L'1';
}

std::wstring lower(std::wstring s) {
  for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
  return s;
}

bool endsWith(const std::string& s, const char* tail) {
  size_t n = strlen(tail);
  return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

std::string baseName(const std::string& file) {
  size_t dot = file.find_last_of('.');
  return dot == std::string::npos ? file : file.substr(0, dot);
}

std::string sidecarOf(const std::string& file) { return baseName(file) + ".json"; }

std::wstring resolution(int w, int h) {
  int hi = std::max(w, h), lo = std::min(w, h);  // portrait videos count the same
  if (hi == 3840 && lo == 2160) return L"4K";
  if (hi == 1920 && lo == 1080) return L"1080p";
  if (hi == 1280 && lo == 720) return L"720p";
  return ui::fmt(L"%d×%d", w, h);
}

const char* stageName(Job::Stage s) {
  switch (s) {
    case Job::Stage::Recording: return "recording";
    case Job::Stage::Download: return "download";
    case Job::Stage::Merge: return "merge";
    case Job::Stage::Delete: return "delete";
    case Job::Stage::Failed: return "failed";
  }
  return "download";
}

Job::Stage stageOf(const std::string& s) {
  if (s == "recording") return Job::Stage::Recording;
  if (s == "merge") return Job::Stage::Merge;
  if (s == "delete") return Job::Stage::Delete;
  if (s == "failed") return Job::Stage::Failed;
  return Job::Stage::Download;
}

}  // namespace

Transfers::Transfers(Model& model, std::wstring saveFolder, std::wstring dataDir, std::function<void(const std::string&)> command,
                     HWND hwnd, UINT doneMsg)
    : model_(model),
      saveFolder_(std::move(saveFolder)),
      dataDir_(std::move(dataDir)),
      command_(std::move(command)),
      hwnd_(hwnd),
      doneMsg_(doneMsg) {
  SHCreateDirectoryExW(nullptr, saveFolder_.c_str(), nullptr);
  std::wstring work = workDir();
  if (!model_.offline && !exists(work)) {
    CreateDirectoryW(work.c_str(), nullptr);
    SetFileAttributesW(work.c_str(), FILE_ATTRIBUTE_HIDDEN);
  }
  if (!model_.offline) load();
  rebuildFiles();
}

Transfers::~Transfers() {
  ui::App::get().cancelTimers(this);
  cancel_ = true;
  if (mergeThread_.joinable()) mergeThread_.join();
  // A merge that was cut off starts again next time.
  for (auto& j : jobs_) j->running = false;
  save();
}

std::wstring Transfers::workDir() const { return saveFolder_ + L"\\.work"; }

double Transfers::learnedLag() const {
  // Three takes at least, so one odd match cannot move it.
  if (lagHistory_.size() < 3) return 0;
  std::vector<double> v = lagHistory_;
  std::sort(v.begin(), v.end());
  size_t n = v.size();
  return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

bool Transfers::fromConnectedPhone(const Job& job) const {
  return connected_ && (job.sourceId.empty() || sourceId_ == job.sourceId);
}

Job* Transfers::find(const std::string& file) {
  for (auto& j : jobs_) {
    if (j->file == file) return j.get();
  }
  return nullptr;
}

bool Transfers::busy() const {
  for (const auto& j : jobs_) {
    if (j->running) return true;
  }
  return false;
}

std::wstring Transfers::finalPath(const std::wstring& name) const {
  std::wstring p = saveFolder_ + L"\\" + name;
  if (!exists(p)) return p;
  size_t dot = name.find_last_of(L'.');
  std::wstring base = dot == std::wstring::npos ? name : name.substr(0, dot);
  std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot);
  for (int i = 2;; ++i) {
    p = saveFolder_ + L"\\" + base + ui::fmt(L" (%d)", i) + ext;
    if (!exists(p)) return p;
  }
}

// ---- persistence

bool Transfers::save() {
  if (model_.offline) return false;
  std::string list = "[";
  for (size_t i = 0; i < jobs_.size(); ++i) {
    const Job& j = *jobs_[i];
    std::string clock = "[";
    for (size_t k = 0; k < j.clock.size(); ++k) {
      if (k) clock += ",";
      clock += "[" + std::to_string(j.clock[k][0]) + "," + std::to_string(j.clock[k][1]) + "," + std::to_string(j.clock[k][2]) + "]";
    }
    clock += "]";
    if (i) list += ",";
    list += json::Object()
                .add("file", j.file)
                .add("sourceId", j.sourceId)
                .add("outputBytes", j.outputBytes)
                .add("kind", j.kind == Job::Kind::Photo ? "photo" : "video")
                .add("stage", stageName(j.stage))
                .add("wav", ui::narrow(j.wav))
                .add("audioId", j.audioId)
                .add("audioDone", j.audioDone)
                .add("haveInfo", j.haveInfo)
                .add("t0MonoNs", j.t0MonoNs)
                .add("durationUs", j.durationUs)
                .add("bytes", j.bytes)
                .add("width", j.width)
                .add("height", j.height)
                .add("fps", j.fps)
                .add("codec", j.codec)
                .add("fallbackT0PcNs", j.fallbackT0PcNs)
                .raw("clock", clock)
                .add("downloaded", ui::narrow(j.downloaded))
                .add("output", ui::narrow(j.output))
                .add("sidecarDeleted", j.sidecarDeleted)
                .add("fileDeleted", j.fileDeleted)
                .add("error", ui::narrow(j.error))
                .add("createdMs", j.createdMs)
                .str();
  }
  list += "]";
  std::string lib = "{";
  bool first = true;
  for (const auto& [name, v] : library_) {
    if (!first) lib += ",";
    first = false;
    lib += json::quote(name) + ":" + v.dump();
  }
  lib += "}";
  std::string lags = "[";
  for (size_t i = 0; i < lagHistory_.size(); ++i) lags += (i ? "," : "") + ui::narrow(ui::fmt(L"%.2f", lagHistory_[i]));
  lags += "]";
  std::string text = json::Object().raw("jobs", list).raw("library", lib).raw("lagHistory", lags).str();
  bool ok = json::saveState(dataDir_ + L"\\jobs.json", text);
  if (!ok && !saveFailed_ && onMessage) onMessage(L"传输进度保存失败，请检查磁盘空间和权限。已暂停清理手机原件。");
  saveFailed_ = !ok;
  if (!ok) retrySaveAt_ = ui::nowSeconds() + 5;
  return ok;
}

void Transfers::load() {
  json::Value v = json::loadState(dataDir_ + L"\\jobs.json", "jobs", recovered_);
  for (const auto& [name, meta] : v["library"].members()) library_[name] = meta;
  for (const auto& x : v["lagHistory"].items()) lagHistory_.push_back(x.num());
  for (const auto& o : v["jobs"].items()) {
    auto j = std::make_unique<Job>();
    j->file = o["file"].str();
    if (!validMediaName(j->file)) continue;
    j->sourceId = o["sourceId"].str();
    j->outputBytes = o["outputBytes"].i64();
    j->kind = o["kind"].str() == "photo" ? Job::Kind::Photo : Job::Kind::Video;
    j->stage = stageOf(o["stage"].str());
    j->wav = o["wav"].wstr();
    j->audioId = o["audioId"].str();
    j->audioDone = o["audioDone"].b(true);
    j->haveInfo = o["haveInfo"].b();
    j->t0MonoNs = o["t0MonoNs"].i64();
    j->durationUs = o["durationUs"].i64();
    j->bytes = o["bytes"].i64();
    j->width = o["width"].i();
    j->height = o["height"].i();
    j->fps = o["fps"].i();
    j->codec = o["codec"].str();
    j->fallbackT0PcNs = o["fallbackT0PcNs"].i64();
    for (const auto& c : o["clock"].items()) j->clock.push_back({c[0].i64(), c[1].i64(), c[2].i64()});
    j->downloaded = o["downloaded"].wstr();
    j->output = o["output"].wstr();
    j->sidecarDeleted = o["sidecarDeleted"].b();
    j->fileDeleted = o["fileDeleted"].b();
    j->error = o["error"].wstr();
    j->createdMs = o["createdMs"].i64();
    if (j->stage == Job::Stage::Recording) {
      // The app stopped while recording: the PC recording was closed then; the phone's sidecar
      // says when the video started.
      j->stage = Job::Stage::Download;
    }
    // audioRecorded events cannot arrive from a previous process.
    j->audioDone = true;
    if (!j->wav.empty() && !exists(j->wav) && j->stage != Job::Stage::Delete) j->wav.clear();
    if (j->stage == Job::Stage::Merge && j->wav.empty()) {
      j->stage = Job::Stage::Failed;
      j->error = L"没有找到电脑录音，重试将保留手机原声";
    }
    if (j->stage == Job::Stage::Delete && (fileBytes(j->output) <= 0 ||
        (j->outputBytes > 0 && fileBytes(j->output) != j->outputBytes))) {
      j->stage = Job::Stage::Failed;
      j->error = L"电脑上的成品丢失或大小改变，已保留手机原件";
    }
    jobs_.push_back(std::move(j));
  }
}

void Transfers::resume() {
  if (recovered_ && onMessage) onMessage(L"上次传输记录不完整，已尝试从备份恢复。");
  for (const auto& j : jobs_) {
    if (j->stage == Job::Stage::Delete && j->kind == Job::Kind::Video)
      model_.attachRecording(j->file, j->output, static_cast<double>(j->durationUs) / 1e6, j->sourceId);
  }
  next();
}

void Transfers::rememberFile(const std::wstring& name, const json::Object& meta) {
  library_[ui::narrow(name)] = json::Value::parse(meta.str());
}

// ---- the file list

void Transfers::rebuildFiles() {
  std::vector<FileItem> items;
  std::vector<const Job*> order;
  for (const auto& j : jobs_) order.push_back(j.get());
  std::stable_sort(order.begin(), order.end(), [](const Job* a, const Job* b) { return a->createdMs > b->createdMs; });
  for (const Job* j : order) {
    FileItem f;
    f.name = ui::widen(j->file);
    f.kind = j->kind == Job::Kind::Photo ? FileKind::Photo : FileKind::Video;
    f.job = j->file;
    f.phoneFile = j->file;
    f.progress = j->progress;
    std::wstring size = j->bytes > 0 ? sizeText(j->bytes) : std::wstring();
    if (f.kind == FileKind::Video) {
      f.meta = j->haveInfo ? clockText(static_cast<double>(j->durationUs) / 1e6) + L" · " + resolution(j->width, j->height) +
                                 ui::fmt(L" %d 帧", j->fps) + (size.empty() ? L"" : L" · " + size)
                           : (size.empty() ? std::wstring(L"视频") : size);
      if (j->wav.empty() && j->stage != Job::Stage::Recording) f.meta += L" · 没有电脑录音";
    } else {
      f.meta = size.empty() ? std::wstring(L"照片") : size;
    }
    switch (j->stage) {
      case Job::Stage::Recording:
        f.state = FileState::Recording;
        f.meta = L"00:00 · " + model_.settings.formatText() + L" · 手机上";
        for (size_t t = 0; t < model_.takes.size(); ++t) {
          if (model_.takes[t].file == j->file) {
            f.take = static_cast<int>(t);
            f.name = ui::fmt(L"第 %d 段（录制中）", model_.takes[t].number);
          }
        }
        break;
      case Job::Stage::Download:
        f.state = j->running ? FileState::Transferring : FileState::OnPhone;
        if (!j->running) f.note = !connected_ ? L"在手机上 · 等待连接手机" : !j->error.empty() ? L"等待重试：" + j->error : L"在手机上 · 等待传输";
        if (connected_ && !fromConnectedPhone(*j)) f.note = L"请连接录制此文件的手机继续传输";
        break;
      case Job::Stage::Merge:
        f.state = FileState::Aligning;
        if (!j->running) f.note = L"等待对齐声音";
        break;
      case Job::Stage::Delete:
        f.state = f.kind == FileKind::Video && !j->wav.empty() ? FileState::Merged : FileState::Saved;
        f.path = j->output;
        break;
      case Job::Stage::Failed:
        f.state = FileState::Failed;
        f.note = L"出错：" + j->error + L"（双击重试）";
        break;
    }
    items.push_back(std::move(f));
  }

  // Finished files in the save folder, newest first.
  struct Found {
    std::wstring name;
    FILETIME time;
    int64_t size;
  };
  std::vector<Found> found;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((saveFolder_ + L"\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
      std::wstring n = fd.cFileName;
      if (!supportedMedia(n)) continue;
      found.push_back({n, fd.ftLastWriteTime, (static_cast<int64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return CompareFileTime(&a.time, &b.time) > 0; });
  for (const auto& x : found) {
    FileItem f;
    f.name = x.name;
    f.path = saveFolder_ + L"\\" + x.name;
    // A job waiting for phone cleanup already has a row for its local file.
    if (std::any_of(items.begin(), items.end(), [&](const FileItem& item) { return !item.job.empty() && item.path == f.path; }))
      continue;
    supportedMedia(x.name, &f.kind);
    auto it = library_.find(ui::narrow(x.name));
    if (it != library_.end()) {
      const json::Value& m = it->second;
      if (f.kind == FileKind::Video) {
        f.meta = clockText(m["seconds"].num()) + L" · " + resolution(m["width"].i(), m["height"].i()) + ui::fmt(L" %d 帧 · ", m["fps"].i()) +
                 sizeText(x.size);
        if (m["exported"].b()) {
          f.note = L"已导出";
        } else if (m["sound"].str() == "phone") {
          f.meta += L" · 手机录音";
        } else if (m["pcMissing"].num() > 0.5) {
          f.note = ui::fmt(L"已合成 · 电脑录音缺 %.0f 秒", std::ceil(m["pcMissing"].num())) +
                   (m["phoneTrack"].b() || m["sound"].str() == "pc+phone" ? L"，手机音轨完整" : L"");
        }
      } else {
        f.meta = m["width"].i() > 0 ? ui::fmt(L"%d×%d · ", m["width"].i(), m["height"].i()) + sizeText(x.size) : sizeText(x.size);
      }
      f.state = m["sound"].str() == "pc" || m["sound"].str() == "pc+phone" ? FileState::Merged : FileState::Saved;
    } else {
      SYSTEMTIME st, lt;
      FileTimeToSystemTime(&x.time, &st);
      SystemTimeToTzSpecificLocalTime(nullptr, &st, &lt);
      f.meta = ui::fmt(L"%d-%02d-%02d %02d:%02d · ", lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute) + sizeText(x.size);
      f.state = FileState::Saved;
    }
    items.push_back(std::move(f));
  }
  setFileList(std::move(items));
}

void Transfers::syncProjectFiles() {
  if (projectVersion_ == model_.editVersion) return;
  std::vector<FileItem> items;
  for (const auto& f : model_.files) if (!f.projectSource) items.push_back(f);
  setFileList(std::move(items), true);
}

void Transfers::setFileList(std::vector<FileItem> items, bool sourcesOnly) {
  // Resolve sources by full path. A split/duplicate still has only one bin entry,
  // while two cameras can legitimately use the same basename in different folders.
  std::set<std::wstring> seen;
  for (const auto& f : items) if (!f.path.empty()) seen.insert(lower(f.path));
  std::map<std::wstring, const Take*> referenced;
  for (const auto& take : model_.takes) {
    if (!take.path.empty()) referenced.emplace(lower(take.path), &take);
  }
  std::map<std::wstring, const FileItem*> previous;
  if (sourcesOnly) {
    for (const auto& f : model_.files) if (f.projectSource) previous.emplace(lower(f.path), &f);
  }
  std::vector<FileItem> extra;
  auto include = [&](const std::wstring& path) {
    FileItem f;
    auto key = lower(path);
    if (!supportedMedia(path, &f.kind) || !seen.insert(key).second) return;
    f.projectSource = true;
    f.path = path;
    f.name = path.substr(path.find_last_of(L"\\/") + 1);
    f.note = L"项目素材";
    if (auto it = referenced.find(key); it != referenced.end()) {
      const auto& t = *it->second;
      f.meta = clockText(t.srcLength) + L" · ";
      if (t.info) {
        bool rotated = t.info->rotation % 180 != 0;
        f.meta += resolution(rotated ? t.info->height : t.info->width, rotated ? t.info->width : t.info->height)
                  + ui::fmt(L" %.2f 帧", t.info->fps);
      } else if (t.error.empty()) {
        f.meta += L"正在读取";
      } else {
        f.meta += L"素材不可用";
        f.state = FileState::Failed;
        f.note = L"双击重新关联";
      }
    } else if (auto old = previous.find(key); old != previous.end() && old->second->state != FileState::Failed) {
      // A timeline edit must not cause a disk scan of the rest of the bin.
      f.meta = old->second->meta;
    } else {
      int64_t bytes = fileBytes(path);
      if (bytes <= 0) {
        f.state = FileState::Failed;
        f.note = L"文件缺失 · F5 重试";
      }
      f.meta = bytes > 0 ? sizeText(bytes) : L"素材不可用";
    }
    extra.push_back(std::move(f));
  };
  for (const auto& path : model_.mediaPaths) include(path);
  for (const auto& t : model_.takes) include(t.path);
  projectVersion_ = model_.editVersion;
  if (sourcesOnly && model_.files.size() == items.size() + extra.size()) {
    // A gain or marker change should not disrupt keyboard/mouse focus in the bin.
    auto next = extra.begin();
    for (const auto& item : model_.files) {
      if (!item.projectSource) continue;
      if (next == extra.end() || item.path != next->path || item.meta != next->meta || item.state != next->state) break;
      ++next;
    }
    if (next == extra.end()) return;
  }
  auto at = std::find_if(items.begin(), items.end(), [](const auto& item) { return item.job.empty(); });
  items.insert(at, std::make_move_iterator(extra.begin()), std::make_move_iterator(extra.end()));
  // Preserve the selection across transfer progress, refresh and edit history changes.
  int selected = -1;
  if (model_.selectedFile >= 0 && model_.selectedFile < static_cast<int>(model_.files.size())) {
    const auto& old = model_.files[model_.selectedFile];
    for (size_t i = 0; i < items.size(); ++i) {
      if ((!old.job.empty() && items[i].job == old.job) ||
          (!old.path.empty() && !_wcsicmp(items[i].path.c_str(), old.path.c_str()))) {
        selected = static_cast<int>(i);
        break;
      }
    }
  }
  model_.files = std::move(items);
  model_.selectedFile = model_.files.empty() ? -1 : std::max(0, selected);
  if (onFilesChanged) onFilesChanged();
}

void Transfers::updateProgress(const Job& j) {
  for (auto& f : model_.files) {
    if (f.job == j.file) f.progress = j.progress;
  }
  if (onProgress) onProgress();
}

// ---- recording

void Transfers::startAudio() {
  if (!pendingAudio_.empty()) dropAudio();
  std::wstring stamp = stampNow();
  pendingDone_ = false;
  pendingAudio_ = "a" + ui::narrow(stamp);
  pendingWav_ = workDir() + L"\\audio_" + stamp + L".wav";
  pendingAt_ = ui::nowSeconds();
  command_(json::Object().add("cmd", "recordAudio").add("id", pendingAudio_).add("path", ui::narrow(pendingWav_)).str());
}

void Transfers::dropAudio() {
  if (pendingAudio_.empty()) return;
  if (pendingDone_) {
    if (!pendingWav_.empty()) {
      removeFile(pendingWav_);
      removeFile(pendingWav_ + L".json");
    }
  } else {
    // Removed after audioRecorded, once the file is closed.
    droppedWavs_[pendingAudio_] = pendingWav_;
    command_(json::Object().add("cmd", "stopAudio").add("id", pendingAudio_).str());
  }
  pendingAudio_.clear();
  pendingWav_.clear();
}

// ---- events

void Transfers::onEvent(const json::Value& ev) {
  const std::string& type = ev["type"].str();
  if (type == "connected") {
    connected_ = true;
    sourceId_ = ev["sourceId"].str();
    connectionId_ = ev["connectionId"].i64();
    phoneRecording_ = ev["recording"].b();
    for (auto& j : jobs_) {
      if (j->sourceId.empty()) j->sourceId = sourceId_;
      if (j->stage == Job::Stage::Recording &&
          (!fromConnectedPhone(*j) || !phoneRecording_ ||
           (!ev["recordFile"].str().empty() && ev["recordFile"].str() != j->file))) {
        // It ended while the PC was away: stop the PC recording, the sidecar has the details.
        if (!j->audioDone) command_(json::Object().add("cmd", "stopAudio").add("id", j->audioId).str());
        j->stage = Job::Stage::Download;
        j->haveInfo = false;
      }
      if (!j->running) j->retryAt = 0;
    }
    command_(json::Object().add("cmd", "listFiles").add("connectionId", connectionId_).str());
    save();
    rebuildFiles();
    next();
  } else if (type == "disconnected") {
    connected_ = false;
    recentClock_.clear();
    rebuildFiles();
  } else if (type == "status") {
    bool was = phoneRecording_;
    phoneRecording_ = ev["recording"].b(phoneRecording_);
    if (was && !phoneRecording_) next();
  } else if (type == "clock") {
    if (!ev["atNs"].isNumber()) return;
    std::array<int64_t, 3> s{ev["atNs"].i64(), ev["sampleOffsetNs"].i64(), ev["rttNs"].i64()};
    recentClock_.push_back(s);
    if (recentClock_.size() > 60) recentClock_.erase(recentClock_.begin());
    for (auto& j : jobs_) {
      if (j->stage == Job::Stage::Recording) j->clock.push_back(s);
    }
  } else if (type == "recordStarted") {
    phoneRecording_ = true;
    std::string file = ev["file"].str();
    if (!validMediaName(file) || find(file)) return;
    auto j = std::make_unique<Job>();
    j->file = file;
    j->sourceId = sourceId_;
    j->kind = Job::Kind::Video;
    j->stage = Job::Stage::Recording;
    j->wav = pendingWav_;
    j->audioId = pendingAudio_;
    j->audioDone = pendingAudio_.empty() || pendingDone_;
    j->t0MonoNs = ev["t0MonoNs"].i64();
    j->width = ev["width"].i();
    j->height = ev["height"].i();
    j->fps = ev["fps"].i();
    j->codec = ev["codec"].str();
    j->fallbackT0PcNs = wcam_now_ns();
    j->clock = recentClock_;
    j->createdMs = nowMs();
    pendingAudio_.clear();
    pendingWav_.clear();
    jobs_.push_back(std::move(j));
    save();
    rebuildFiles();
  } else if (type == "recordFinished") {
    phoneRecording_ = false;
    std::string file = ev["file"].str();
    if (!validMediaName(file)) return;
    Job* j = find(file);
    if (j && (!fromConnectedPhone(*j) || j->stage != Job::Stage::Recording)) return;
    if (!j) {
      auto nj = std::make_unique<Job>();
      nj->file = file;
      nj->sourceId = sourceId_;
      nj->createdMs = nowMs();
      j = nj.get();
      jobs_.push_back(std::move(nj));
    }
    j->haveInfo = true;
    j->t0MonoNs = ev["t0MonoNs"].i64(j->t0MonoNs);
    j->durationUs = ev["durationUs"].i64();
    j->bytes = ev["bytes"].i64();
    j->width = ev["width"].i(j->width);
    j->height = ev["height"].i(j->height);
    j->fps = ev["fps"].i(j->fps);
    j->codec = ev["codec"].str().empty() ? j->codec : ev["codec"].str();
    if (j->stage == Job::Stage::Recording) j->stage = Job::Stage::Download;
    if (!j->audioDone) {
      // A little more PC sound than video does no harm (it is trimmed) and covers the end.
      std::string id = j->audioId;
      ui::App::get().setTimer(
          0.4, [this, id] { command_(json::Object().add("cmd", "stopAudio").add("id", id).str()); }, false, this);
    }
    save();
    rebuildFiles();
    next();
  } else if (type == "audioRecorded") {
    std::string id = ev["id"].str();
    if (id.empty()) return;
    if (id == pendingAudio_) {
      pendingDone_ = true;
      if (ev["frames"].i64() <= 0 && !pendingWav_.empty()) {
        removeFile(pendingWav_);
        removeFile(pendingWav_ + L".json");
        pendingWav_.clear();
        if (onMessage) onMessage(L"电脑麦克风不可用，本段将保留手机原声。");
      }
      return;
    }
    auto dropped = droppedWavs_.find(id);
    if (dropped != droppedWavs_.end()) {
      removeFile(dropped->second);
      removeFile(dropped->second + L".json");
      droppedWavs_.erase(dropped);
      return;
    }
    for (auto& j : jobs_) {
      if (j->audioId != id || j->audioDone) continue;
      j->audioDone = true;
      std::wstring error = ev["error"].wstr();
      if (!error.empty()) ui::log(L"PC recording for " + ui::widen(j->file) + L": " + error);
      if (ev["frames"].i64() == 0) {
        removeFile(j->wav);
        removeFile(j->wav + L".json");
        j->wav.clear();
        if (j->stage == Job::Stage::Merge && !j->running && !j->downloaded.empty()) finishWithoutMerge(*j);
        if (onMessage) onMessage(L"电脑没有录到声音，" + ui::widen(j->file) + L" 会保留手机录的声音。");
      }
      save();
      rebuildFiles();
      next();
    }
  } else if (type == "photoTaken") {
    std::string file = ev["file"].str();
    if (!validMediaName(file) || find(file)) return;
    auto j = std::make_unique<Job>();
    j->file = file;
    j->sourceId = sourceId_;
    j->kind = Job::Kind::Photo;
    j->stage = Job::Stage::Download;
    j->bytes = ev["bytes"].i64();
    j->width = ev["width"].i();
    j->height = ev["height"].i();
    j->createdMs = nowMs();
    jobs_.push_back(std::move(j));
    save();
    rebuildFiles();
    next();
  } else if (type == "download") {
    std::string file = ev["file"].str();
    const std::string& state = ev["state"].str();
    // A sidecar belongs to the video with the same name.
    bool sidecar = endsWith(file, ".json");
    Job* j = nullptr;
    for (auto& x : jobs_) {
      if (x->file == file || (sidecar && sidecarOf(x->file) == file)) j = x.get();
    }
    if (state == "progress") {
      if (j && !sidecar && ev["total"].i64() > 0) {
        j->progress = static_cast<float>(static_cast<double>(ev["bytes"].i64()) / static_cast<double>(ev["total"].i64()));
        if (j->bytes <= 0) j->bytes = ev["total"].i64();
        updateProgress(*j);
      }
      return;
    }
    if (file.empty() || file != downloading_) return;
    downloading_.clear();
    if (!j) {
      next();
      return;
    }
    j->running = false;
    if (state == "done") {
      std::wstring path = ev["path"].wstr();
      j->error.clear();
      j->attempts = 0;
      if (sidecar) {
        readSidecar(*j, path);
        removeFile(path);
      } else {
        auto actual = fileBytes(path);
        if (actual <= 0 || (ev["bytes"].i64() > 0 && actual != ev["bytes"].i64()) ||
            (j->kind == Job::Kind::Video && j->bytes > 0 && actual != j->bytes)) {
          fail(*j, L"下载的文件大小不完整，已保留手机原件", false);
          next();
          return;
        }
        j->downloaded = path;
        j->progress = 0;
        if (j->kind == Job::Kind::Video && !j->wav.empty()) {
          j->stage = Job::Stage::Merge;
        } else {
          finishWithoutMerge(*j);
        }
      }
      save();
      rebuildFiles();
      next();
      return;
    }
    // failed
    bool retry = ev["retry"].b();
    std::wstring message = ev["message"].wstr();
    if (sidecar && !retry) {
      // No sidecar on the phone: line up from when the PC saw the recording start.
      j->haveInfo = true;
      save();
      next();
      return;
    }
    if (retry && ++j->attempts < 30) {
      j->error = message;
      j->retryAt = ui::nowSeconds() + 3;
      rebuildFiles();
    } else {
      fail(*j, message, false);
    }
  } else if (type == "deleted") {
    std::string file = ev["file"].str();
    for (auto& jp : jobs_) {
      Job& j = *jp;
      bool isFile = j.file == file, isSidecar = j.kind == Job::Kind::Video && sidecarOf(j.file) == file;
      if (!isFile && !isSidecar) continue;
      if (!ev["ok"].b()) {
        if (ev["retry"].b() && ++j.attempts < 30) {
          j.running = false;
          j.retryAt = ui::nowSeconds() + 3;
          return;
        }
        // The copy on the PC is fine; only the phone keeps its original.
        if (onMessage) onMessage(L"手机上的原文件没有删掉：" + ev["message"].wstr());
        j.fileDeleted = j.sidecarDeleted = true;
      }
      if (isFile) j.fileDeleted = true;
      if (isSidecar) j.sidecarDeleted = true;
      if (j.fileDeleted && (j.sidecarDeleted || j.kind == Job::Kind::Photo)) {
        done(j);
      } else {
        save();
      }
      return;
    }
  } else if (type == "phoneFiles") {
    if (!connected_ || ev["connectionId"].i64(connectionId_) != connectionId_ || !ev["error"].str().empty()) return;
    std::vector<std::string> names;
    for (const auto& f : ev["files"].items()) names.push_back(f["name"].str());
    for (const auto& f : ev["files"].items()) {
      std::string name = f["name"].str();
      if (!validMediaName(name) || f["busy"].b() || find(name)) continue;
      bool video = endsWith(name, ".mp4"), photo = endsWith(name, ".jpg");
      if (!video && !photo) continue;
      // Recorded while the PC was not connected (or left over): copied as it is.
      auto j = std::make_unique<Job>();
      j->file = name;
      j->sourceId = sourceId_;
      j->kind = video ? Job::Kind::Video : Job::Kind::Photo;
      j->stage = Job::Stage::Download;
      j->bytes = f["size"].i64();
      j->haveInfo = true;  // nothing to line up
      j->sidecarDeleted = std::find(names.begin(), names.end(), sidecarOf(name)) == names.end();
      j->createdMs = f["modified"].i64(nowMs());
      ui::log(L"Phone file without a PC recording: " + ui::widen(name));
      jobs_.push_back(std::move(j));
    }
    save();
    rebuildFiles();
    next();
  }
}

void Transfers::readSidecar(Job& j, const std::wstring& path) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  std::string text;
  if (f != INVALID_HANDLE_VALUE) {
    char buf[16384];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof buf, &got, nullptr) && got > 0) text.append(buf, got);
    CloseHandle(f);
  }
  json::Value v = json::Value::parse(text);
  j.haveInfo = true;
  if (!v.isObject()) return;
  j.t0MonoNs = v["t0MonoNs"].i64(j.t0MonoNs);
  j.durationUs = v["durationUs"].i64(j.durationUs);
  j.bytes = v["bytes"].i64(j.bytes);
  j.width = v["width"].i(j.width);
  j.height = v["height"].i(j.height);
  j.fps = v["fps"].i(j.fps);
  if (!v["codec"].str().empty()) j.codec = v["codec"].str();
}

// ---- steps

void Transfers::tick() {
  double now = ui::nowSeconds();
  if (retrySaveAt_ > 0 && now >= retrySaveAt_) {
    retrySaveAt_ = 0;
    if (save()) next();
  }
  if (!merging_.empty()) {
    if (Job* j = find(merging_)) {
      float p = mergeProgress_;
      if (std::abs(p - j->progress) > 0.004f) {
        j->progress = p;
        updateProgress(*j);
      }
    }
  }
  // The phone did not start recording within a few seconds: no take for that PC recording.
  if (!pendingAudio_.empty() && now - pendingAt_ > 6) dropAudio();
  for (const auto& j : jobs_) {
    if (!j->running && j->retryAt > 0 && now >= j->retryAt) {
      j->retryAt = 0;
      next();
      break;
    }
  }
}

void Transfers::next() {
  double now = ui::nowSeconds();
  // Putting together needs no phone.
  if (merging_.empty()) {
    for (auto& j : jobs_) {
      if (j->stage == Job::Stage::Merge && !j->running && j->audioDone && j->haveInfo && now >= j->retryAt) {
        startMerge(*j);
        break;
      }
    }
  }
  if (!connected_) return;
  // One download at a time, oldest first.
  if (downloading_.empty()) {
    for (auto& j : jobs_) {
      if (j->stage != Job::Stage::Download || !fromConnectedPhone(*j) || j->running || now < j->retryAt ||
          (phoneRecording_ && !j->haveInfo)) continue;
      startDownload(*j);
      break;
    }
  }
  for (auto& j : jobs_) {
    if (j->stage != Job::Stage::Delete || !fromConnectedPhone(*j) || j->running || now < j->retryAt || saveFailed_) continue;
    int64_t bytes = fileBytes(j->output);
    if (bytes <= 0 || (j->outputBytes > 0 && bytes != j->outputBytes)) {
      fail(*j, L"电脑上的成品丢失或大小改变，已保留手机原件", false);
      continue;
    }
    if (j->kind == Job::Kind::Video && onSaveTimeline && !onSaveTimeline()) {
      retrySaveAt_ = now + 5;
      continue;
    }
    j->running = true;
    if (!j->fileDeleted) command_(json::Object().add("cmd", "deleteFile").add("file", j->file).add("connectionId", connectionId_).str());
    if (j->kind == Job::Kind::Video && !j->sidecarDeleted) {
      command_(json::Object().add("cmd", "deleteFile").add("file", sidecarOf(j->file)).add("connectionId", connectionId_).str());
    }
  }
}

void Transfers::startDownload(Job& j) {
  // A video with a PC recording but no details yet: its sidecar first.
  if (j.kind == Job::Kind::Video && !j.wav.empty() && !j.haveInfo) {
    std::string sc = sidecarOf(j.file);
    downloading_ = sc;
    j.running = true;
    command_(json::Object().add("cmd", "download").add("file", sc).add("connectionId", connectionId_)
                           .add("dest", ui::narrow(workDir() + L"\\" + ui::widen(sc))).str());
    return;
  }
  ULARGE_INTEGER freeBytes{};
  if (GetDiskFreeSpaceExW(saveFolder_.c_str(), &freeBytes, nullptr, nullptr)) {
    // The download, and as much again for the merged file.
    auto need = static_cast<ULONGLONG>(std::max<int64_t>(j.bytes, 0) * (j.kind == Job::Kind::Video ? 2 : 1)) + 200'000'000ULL;
    if (freeBytes.QuadPart < need) {
      fail(j, L"电脑磁盘空间不够了（需要约 " + sizeText(static_cast<int64_t>(need)) + L"）", false);
      return;
    }
  }
  downloading_ = j.file;
  j.running = true;
  j.progress = 0;
  command_(json::Object().add("cmd", "download").add("file", j.file).add("connectionId", connectionId_)
                         .add("dest", ui::narrow(workDir() + L"\\" + ui::widen(j.file))).str());
  rebuildFiles();
}

void Transfers::startMerge(Job& j) {
  if (mergeThread_.joinable()) mergeThread_.join();
  j.running = true;
  j.progress = 0;
  merging_ = j.file;
  mergeProgress_ = 0;
  std::wstring base = ui::widen(baseName(j.file));
  j.output = workDir() + L"\\" + base + L".merging.mp4";
  media::MergeInput in;
  in.phoneVideo = j.downloaded;
  in.pcAudio = j.wav;
  in.output = j.output;
  in.t0MonoNs = j.t0MonoNs;
  in.fallbackT0PcNs = j.fallbackT0PcNs;
  in.clock = j.clock;
  in.learnedLagMs = learnedLag();
  {
    std::lock_guard lk(mergeMutex_);
    mergeDone_ = false;
    mergeResult_.reset();
  }
  ui::log(L"Merging " + ui::widen(j.file));
  mergeThread_ = std::thread([this, in] {
    auto r = std::make_unique<media::MergeResult>(media::merge(in, [this](float p) { mergeProgress_ = p; }, cancel_));
    {
      std::lock_guard lk(mergeMutex_);
      mergeResult_ = std::move(r);
      mergeDone_ = true;
    }
    if (!cancel_) PostMessageW(hwnd_, doneMsg_, 0, 0);
  });
  rebuildFiles();
}

void Transfers::mergeFinished() {
  std::unique_ptr<media::MergeResult> r;
  {
    std::lock_guard lk(mergeMutex_);
    if (!mergeDone_) return;
    r = std::move(mergeResult_);
    mergeDone_ = false;
  }
  if (mergeThread_.joinable()) mergeThread_.join();
  std::string file = merging_;
  merging_.clear();
  Job* j = find(file);
  if (!j || !r) {
    next();
    return;
  }
  j->running = false;
  if (!r->ok) {
    fail(*j, r->message, false);
    next();
    return;
  }
  std::wstring dest = finalPath(ui::widen(file));
  if (!MoveFileExW(j->output.c_str(), dest.c_str(), MOVEFILE_COPY_ALLOWED)) {
    fail(*j, L"无法把合成好的视频放进保存文件夹。", false);
    next();
    return;
  }
  j->output = dest;
  json::Value al = json::Value::parse(r->alignment);
  ui::log(ui::fmt(L"Merged %s: %.1f s, %s, lag %.1f ms (learned %.1f), drift %.1f ppm, %d/%d windows", ui::widen(file).c_str(),
                  r->seconds, al["method"].wstr().c_str(), al["lagMs"].num(), al["learnedMs"].num(), al["driftPpm"].num(),
                  al["used"].i(), al["windows"].i()));
  // Lined up by sound on top of the clock: remember what the clock model missed.
  if (al["clockBased"].b() && al["used"].i() > 0) {
    lagHistory_.push_back(al["lagMs"].num());
    if (lagHistory_.size() > 7) lagHistory_.erase(lagHistory_.begin());
  }
  rememberFile(dest.substr(dest.find_last_of(L'\\') + 1), json::Object()
                                                                .add("seconds", r->seconds)
                                                                .add("width", j->width)
                                                                .add("height", j->height)
                                                                .add("fps", j->fps)
                                                                .add("codec", j->codec)
                                                                .add("sound", "pc")
                                                                .add("phoneTrack", r->phoneTrackKept)
                                                                .add("pcMissing", r->pcMissingS)
                                                                .add("align", al["method"].str()));
  // The pieces are no longer needed: the video is in the new file, the sound too.
  if (!keepWork()) {
    removeFile(j->downloaded);
    removeFile(j->wav);
    removeFile(j->wav + L".json");
  }
  j->downloaded.clear();
  model_.attachRecording(file, dest, r->seconds, j->sourceId);
  if (onTakeUpdated) onTakeUpdated(file);
  if (onMessage) {
    if (r->pcMissingS > 0.5) {
      onMessage(ui::widen(file) + ui::fmt(L" 已合成，但电脑录音缺了 %.0f 秒（那里没有电脑的声音）", std::ceil(r->pcMissingS)) +
                (r->phoneTrackKept ? L"；手机录的声音完整地存在第二条音轨里。" : L"。"));
    } else {
      onMessage(ui::widen(file) + L" 已合成好，电脑录的声音已经对齐。");
    }
  }
  startDelete(*j);
}

void Transfers::finishWithoutMerge(Job& j) {
  if (j.kind == Job::Kind::Video) {
    auto info = media::probe(j.downloaded, false);
    if (!info.ok || info.frameCount() == 0) {
      j.downloaded.clear();
      fail(j, L"视频无法读取，已保留手机原件，可重新下载", false);
      return;
    }
    j.durationUs = std::llround(info.duration * 1e6);
    j.width = info.width;
    j.height = info.height;
    j.fps = static_cast<int>(std::lround(info.fps));
  }
  std::wstring dest = finalPath(ui::widen(j.file));
  if (!MoveFileExW(j.downloaded.c_str(), dest.c_str(), MOVEFILE_COPY_ALLOWED)) {
    fail(j, L"无法把文件放进保存文件夹。", false);
    return;
  }
  j.output = dest;
  j.downloaded.clear();
  json::Object meta;
  if (j.kind == Job::Kind::Video) {
    meta.add("seconds", static_cast<double>(j.durationUs) / 1e6).add("width", j.width).add("height", j.height).add("fps", j.fps).add("sound", "phone");
  } else {
    meta.add("width", j.width).add("height", j.height).add("sound", "none");
  }
  if (j.kind == Job::Kind::Video) {
    model_.attachRecording(j.file, dest, static_cast<double>(j.durationUs) / 1e6, j.sourceId);
    if (onTakeUpdated) onTakeUpdated(j.file);
  }
  rememberFile(dest.substr(dest.find_last_of(L'\\') + 1), meta);
  startDelete(j);
}

void Transfers::startDelete(Job& j) {
  j.outputBytes = fileBytes(j.output);
  j.stage = Job::Stage::Delete;
  j.running = false;
  j.attempts = 0;
  j.retryAt = 0;
  save();
  rebuildFiles();
  next();
}

void Transfers::fail(Job& j, std::wstring message, bool retry) {
  j.running = false;
  j.error = std::move(message);
  if (retry) {
    j.retryAt = ui::nowSeconds() + 3;
  } else {
    j.stage = Job::Stage::Failed;
    ui::log(L"Transfer of " + ui::widen(j.file) + L" failed: " + j.error);
  }
  save();
  rebuildFiles();
}

void Transfers::done(Job& j) {
  std::string file = j.file;
  std::erase_if(jobs_, [&](const std::unique_ptr<Job>& x) { return x->file == file; });
  save();
  rebuildFiles();
  next();
}

void Transfers::noteExported(const std::wstring& path, double seconds) {
  size_t slash = path.find_last_of(L'\\');
  if (slash == std::wstring::npos || lower(path.substr(0, slash)) != lower(saveFolder_)) return;
  media::MediaInfo info = media::probe(path, false);
  rememberFile(path.substr(slash + 1), json::Object()
                                         .add("seconds", seconds)
                                         .add("width", info.width)
                                         .add("height", info.height)
                                         .add("fps", static_cast<int>(std::lround(info.fps)))
                                         .add("codec", info.codec)
                                         .add("sound", "pc")
                                         .add("exported", true));
  save();
  rebuildFiles();
}

void Transfers::retry(const std::string& file) {
  Job* j = find(file);
  if (!j || j->stage != Job::Stage::Failed) return;
  j->error.clear();
  j->attempts = 0;
  j->retryAt = 0;
  if (!j->wav.empty() && !exists(j->wav)) j->wav.clear();
  if (!j->downloaded.empty() && exists(j->downloaded)) {
    j->stage = j->kind == Job::Kind::Video && !j->wav.empty() ? Job::Stage::Merge : Job::Stage::Download;
    if (j->stage == Job::Stage::Download) {
      finishWithoutMerge(*j);
      return;
    }
  } else if (fileBytes(j->output) > 0 && (j->outputBytes <= 0 || fileBytes(j->output) == j->outputBytes) &&
             j->output.find(L"\\.work\\") == std::wstring::npos) {
    j->stage = Job::Stage::Delete;
  } else {
    // Keep any modified local file. finalPath will choose a fresh name on success.
    j->downloaded.clear();
    j->output.clear();
    j->outputBytes = 0;
    j->stage = Job::Stage::Download;
  }
  save();
  rebuildFiles();
  next();
}

}  // namespace app
