#include "app/Editor.h"

#include "media/Exporter.h"
#include "media/Player.h"
#include "ui/Base.h"

#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace app {

namespace {

using Microsoft::WRL::ComPtr;

bool exists(const std::wstring& p) { return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring fileName(const std::wstring& p) {
  size_t s = p.find_last_of(L"\\/");
  return s == std::wstring::npos ? p : p.substr(s + 1);
}

std::wstring stamp() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  return ui::fmt(L"%04d%02d%02d_%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}

bool askSavePath(HWND owner, const std::wstring& folder, const std::wstring& name, std::wstring* out) {
  ComPtr<IFileSaveDialog> d;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
  COMDLG_FILTERSPEC types[] = {{L"MP4 视频", L"*.mp4"}};
  d->SetFileTypes(1, types);
  d->SetDefaultExtension(L"mp4");
  d->SetTitle(L"导出视频");
  d->SetFileName(name.c_str());
  ComPtr<IShellItem> f;
  if (!folder.empty() && SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&f)))) d->SetFolder(f.Get());
  DWORD opts = 0;
  d->GetOptions(&opts);
  d->SetOptions(opts | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
  if (FAILED(d->Show(owner))) return false;
  ComPtr<IShellItem> item;
  if (FAILED(d->GetResult(&item))) return false;
  PWSTR p = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) || !p) return false;
  *out = p;
  CoTaskMemFree(p);
  return true;
}

}  // namespace

Editor::Editor(Model& model, HWND hwnd, UINT message, std::wstring dataDir, Role role)
    : model_(model), hwnd_(hwnd), message_(message), dataDir_(std::move(dataDir)), role_(role) {
  worker_ = std::thread([this] { workLoop(); });
}

Editor::~Editor() {
  if (player_) player_->pause();
  exportCancel_ = true;
  {
    std::lock_guard lk(mutex_);
    quit_ = true;
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
  if (exportThread_.joinable()) exportThread_.join();
  if (dragging_) model_.cancelEdit(true);
  if (!model_.demo && !sourceOnly() && (model_.editVersion != savedVersion_ || savedPosition_ != model_.playhead ||
                      savedSelection_ != model_.selectedTake)) save();
  player_.reset();
}

void Editor::createPlayer(ID3D11Device* device, ID2D1Multithread* lock, std::function<void()> onFrame) {
  player_ = std::make_unique<media::Player>(device, lock, std::move(onFrame));
}

void Editor::switchPlayerTo(Editor& target) {
  finishScrub();
  if (playing()) pause();
  target.player_ = std::move(player_);
  target.syncedVersion_ = -1;
  target.syncPlayer();
}

void Editor::openSource(Take take) {
  if (!sourceOnly()) return;
  if (playing()) pause();
  {
    std::lock_guard lk(mutex_);
    queue_.clear();
    asked_.clear();
    done_.clear();
  }
  infos_.clear();
  model_.takes.clear();
  model_.playhead = 0;
  if (!take.path.empty() || !take.file.empty()) model_.takes.push_back(std::move(take));
  model_.selectedTake = model_.takes.empty() ? -1 : 0;
  model_.edited();
  tick();
}

// ---- background reading

void Editor::request(const std::wstring& path, bool waves) {
  std::wstring key = path + (waves ? L"|w" : L"");
  std::lock_guard lk(mutex_);
  if (!asked_.insert(key).second) return;
  if (waves) queue_.emplace_back(path, true);
  else {
    // Make every clip playable before spending time decoding the waveforms.
    auto at = std::find_if(queue_.begin(), queue_.end(), [](const auto& job) { return job.second; });
    queue_.emplace(at, path, false);
  }
  cv_.notify_all();
}

void Editor::retryMissing() {
  // An unplugged disk may have come back. Re-probe each path once and let
  // apply() update every cut from it, keeping the current undo history.
  std::set<std::wstring> retry;
  bool changed = false;
  for (auto& t : model_.takes) {
    if (t.path.empty()) continue;
    if (!exists(t.path)) {
      if (!t.error.empty()) continue;
      infos_.erase(t.path);
      t.info.reset();
      t.error = L"找不到素材，选中片段后点“重新关联”。";
      changed = true;
    } else if (!t.error.empty()) retry.insert(t.path);
  }
  if (changed) {
    model_.edited();
    if (onChanged) onChanged();
  }
  for (const auto& path : retry) {
    infos_.erase(path);
    {
      std::lock_guard lk(mutex_);
      asked_.erase(path);
      asked_.erase(path + L"|w");
    }
    request(path, false);
    request(path, true);
  }
}

void Editor::workLoop() {
  for (;;) {
    std::pair<std::wstring, bool> job;
    {
      std::unique_lock lk(mutex_);
      cv_.wait(lk, [&] { return quit_ || !queue_.empty(); });
      if (quit_) return;
      job = queue_.front();
      queue_.pop_front();
    }
    auto info = std::make_shared<media::MediaInfo>(media::probe(job.first, job.second, &quit_));
    if (quit_) return;
    {
      std::lock_guard lk(mutex_);
      done_.emplace_back(job.first, info);
    }
    PostMessageW(hwnd_, message_, 0, 0);
  }
}

void Editor::apply(const std::wstring& path, const std::shared_ptr<const media::MediaInfo>& info) {
  auto prior = infos_.find(path);
  if (!info->ok && prior != infos_.end() && prior->second->ok) return;
  infos_[path] = info;
  bool edited = false, visible = false;
  for (auto& t : model_.takes) {
    if (t.path != path) continue;
    visible = true;
    if (!info->ok) {
      if (!t.info && t.error != info->error) {
        t.error = info->error;
        edited = true;
      }
      continue;
    }
    // Adding a waveform to an already playable take must not restart the playback clock.
    edited |= !t.info;
    t.info = info;
    t.error.clear();
    double end = info->duration;
    bool whole = t.in == 0 && (t.srcLength <= 0 || std::abs(t.srcLength - t.length) < 1e-6);
    double in = info->nearestBoundary(t.in);
    double out = whole ? end : info->nearestBoundary(t.out());
    if (in >= end || out <= in) {
      t.error = L"原文件长度已改变，这一段超出了素材范围。";
      t.info.reset();
      continue;
    }
    if (t.in != in || std::abs(t.length - (out - in)) > 1e-8 || t.srcLength != end) edited = true;
    t.srcLength = end;
    t.in = in;
    t.length = out - in;
    if (t.audio == AudioSource::Phone && info->phoneAudio < 0) {
      t.audio = AudioSource::Main;
      edited = true;
    }
  }
  if (edited) model_.edited();
  if (visible && onChanged) onChanged();
}

void Editor::onMessage() {
  std::vector<std::pair<std::wstring, std::shared_ptr<const media::MediaInfo>>> done;
  std::unique_ptr<media::ExportResult> result;
  {
    std::lock_guard lk(mutex_);
    done.swap(done_);
    result = std::move(exportResult_);
  }
  for (const auto& [path, info] : done) {
    if (sourceOnly() && (model_.takes.empty() || path != model_.takes.front().path)) continue;
    apply(path, info);
  }
  if (result) {
    if (exportThread_.joinable()) exportThread_.join();
    exporting_ = false;
    if (result->ok) {
      std::wstring how = result->encodedFrames == 0 ? std::wstring(L"画面全部原样复制")
                         : result->copiedFrames == 0
                             ? std::wstring(L"画面全部重新压缩")
                             : ui::fmt(L"剪切点附近重新压缩了 %d 帧，其余原样复制", result->encodedFrames);
      toast(ui::fmt(L"已导出 %s（%s，%s）。", fileName(exportPath_).c_str(), clockText(result->seconds).c_str(), how.c_str()));
      if (onExported) onExported(exportPath_, result->seconds);
    } else if (exportCancel_) {
      toast(L"已取消导出。");
    } else {
      toast(L"导出失败：" + result->message);
    }
    if (onChanged) onChanged();
  }
}

// ---- keeping things in step

void Editor::syncPlayer() {
  if (!player_ || model_.editVersion == syncedVersion_) return;
  syncedVersion_ = model_.editVersion;
  std::vector<media::PlayClip> clips;
  for (const auto& t : model_.takes) {
    media::PlayClip c;
    c.in = t.in;
    c.out = t.in + t.length;
    if (!t.live && !t.path.empty() && t.info && t.info->ok) {
      c.path = t.path;
      c.frames = std::shared_ptr<const std::vector<double>>(t.info, &t.info->frames);
      c.keys = std::shared_ptr<const std::vector<uint8_t>>(t.info, &t.info->keys);
      c.rotation = t.info->rotation;
      c.sound = t.audio == AudioSource::Mute ? -1 : t.audio == AudioSource::Phone ? t.info->phoneAudio : t.info->pcAudio;
      c.gain = t.volume / 100.f;
      c.videoStart = static_cast<double>(t.info->firstPts) * t.info->tbNum / t.info->tbDen;
      c.firstPts = t.info->firstPts;
    }
    clips.push_back(std::move(c));
  }
  bool was = model_.playing;
  player_->setClips(std::move(clips), model_.playhead);
  if (was) player_->play(speed_);
}

void Editor::tick() {
  if (!batch_.empty() && canEdit(true)) finishImport();
  // An undo or a second instance of a file may have been created before the waveform arrived.
  for (const auto& t : model_.takes) {
    if (t.path.empty() || !t.error.empty()) continue;
    auto it = infos_.find(t.path);
    if (it != infos_.end()) {
      if (t.info != it->second) apply(t.path, it->second);
    } else if (!t.info) {
      request(t.path, false);
      if (!sourceOnly()) request(t.path, true);
    }
  }
  syncPlayer();
  if (player_) {
    bool p = player_->playing();
    player_->enableScrubCache(!sourceOnly() && !p && !dragging_ && !exporting_ && !model_.recording() &&
                             model_.previewMode == 1 && !model_.takes.empty(), model_.playhead);
    if (p) model_.playhead = player_->position();
    if (model_.playing != p) {
      model_.playing = p;
      if (!p) model_.playhead = player_->position();
      if (onChanged) onChanged();
    }
  }
  if (sourceOnly()) return;
  bool positionChanged = !model_.playing && (savedPosition_ != model_.playhead || savedSelection_ != model_.selectedTake);
  double elapsed = ui::nowSeconds() - lastSave_;
  if (!model_.demo && !dragging_ && !scrubbing_ && (!saveFailed_ || elapsed >= 5) &&
      (model_.editVersion != savedVersion_ || (positionChanged && elapsed >= 1))) save();
}

bool Editor::saveNow() {
  if (sourceOnly() || model_.demo || dragging_) return false;
  if (saveFailed_ || savedVersion_ != model_.editVersion || savedPosition_ != model_.playhead ||
      savedSelection_ != model_.selectedTake) save();
  return !saveFailed_;
}

void Editor::save() {
  if (sourceOnly()) return;
  lastSave_ = ui::nowSeconds();
  std::string list = "[";
  bool first = true;
  for (const auto& t : model_.takes) {
    if (!first) list += ",";
    first = false;
    std::string marks = "[";
    for (const auto& m : t.markers) {
      if (marks.size() > 1) marks += ",";
      marks += json::Object().add("srcTime", m.srcTime).add("text", ui::narrow(m.text)).str();
    }
    marks += "]";
    list += json::Object()
                .add("file", t.file)
                .add("sourceId", t.sourceId)
                .add("path", ui::narrow(t.path))
                .add("in", t.in)
                .add("length", t.live ? std::max(0.001, t.length) : t.length)
                .add("srcLength", t.srcLength)
                .add("audio", t.audio == AudioSource::Phone ? "phone" : t.audio == AudioSource::Mute ? "mute" : "main")
                .add("volume", t.volume)
                .raw("markers", marks)
                .str();
  }
  list += "]";
  std::string media = "[";
  for (const auto& path : model_.mediaPaths) {
    if (media.size() > 1) media += ",";
    media += json::quote(path);
  }
  auto text = json::Object().add("version", 2).add("playhead", model_.playhead).add("selection", model_.selectedTake)
                            .raw("media", media + "]").raw("takes", list).str();
  if (!json::saveState(dataDir_ + L"\\timeline.json", text)) {
    if (!saveFailed_) toast(L"时间线保存失败，请检查磁盘空间和文件夹权限。将自动重试。");
    saveFailed_ = true;
    return;
  }
  saveFailed_ = false;
  savedPosition_ = model_.playhead;
  savedSelection_ = model_.selectedTake;
  savedVersion_ = model_.editVersion;
}

void Editor::load() {
  bool recovered = false;
  auto v = json::loadState(dataDir_ + L"\\timeline.json", "takes", recovered);
  if (recovered) toast(v.isObject() ? L"上次的时间线损坏，已从备份恢复。" : L"时间线无法读取，原文件已保留。");
  if (!v.isObject()) {
    savedVersion_ = model_.editVersion;
    return;
  }
  std::vector<Take> takes;
  for (const auto& o : v["takes"].items()) {
    Take t;
    t.file = o["file"].str();
    t.sourceId = o["sourceId"].str();
    t.path = o["path"].wstr();
    t.in = o["in"].num();
    t.length = o["length"].num();
    t.srcLength = o["srcLength"].num();
    if (t.in < 0 || t.length <= 0 || t.out() > 1e8 || (t.path.empty() && t.file.empty())) continue;
    if (!t.path.empty() && !exists(t.path)) t.error = L"找不到素材，选中片段后点“重新关联”。";
    auto audio = o["audio"].str();
    t.volume = std::clamp(o["volume"].i(100), 0, 200);
    t.audio = audio == "phone" ? AudioSource::Phone : audio == "mute" ? AudioSource::Mute : AudioSource::Main;
    for (const auto& m : o["markers"].items()) {
      if (m["srcTime"].num(-1) >= 0 && !m["text"].str().empty()) t.markers.push_back({m["srcTime"].num(), m["text"].wstr()});
    }
    takes.push_back(std::move(t));
  }
  model_.takes = std::move(takes);
  model_.mediaPaths.clear();
  for (const auto& entry : v["media"].items()) {
    auto path = entry.wstr();
    if (supportedMedia(path) && std::filesystem::path(path).is_absolute()) model_.mediaPaths.push_back(std::move(path));
  }
  model_.playhead = v["playhead"].num();
  model_.selectedTake = std::max(-1, v["selection"].i(-1));
  model_.edited();
  savedPosition_ = model_.playhead;
  savedSelection_ = model_.selectedTake;
  savedVersion_ = recovered ? -1 : model_.editVersion;
  for (const auto& t : model_.takes) {
    if (!t.path.empty() && t.error.empty()) request(t.path, false);
  }
  for (const auto& t : model_.takes) {
    if (!t.path.empty() && t.error.empty()) request(t.path, true);
  }
}

// ---- playback

bool Editor::playing() { return player_ ? player_->playing() : model_.playing; }

void Editor::togglePlay() {
  if (playing()) {
    pause();
    return;
  }
  if (model_.takes.empty() || dragging_ || scrubbing_ || model_.timelineLength() <= 0) return;
  if (model_.playhead >= model_.timelineLength() - 1e-6) seek(0);
  if (player_) {
    syncPlayer();
    player_->play(speed_);
  }
  model_.playing = true;
  if (onChanged) onChanged();
}

void Editor::pause() {
  if (player_) {
    player_->pause();
    model_.playhead = player_->position();
  }
  model_.playing = false;
  if (onChanged) onChanged();
}

void Editor::seek(double t, bool scrub) {
  if (scrub && playing()) pause();
  t = std::clamp(t, 0.0, model_.timelineLength());
  if (scrub && scrubbing_ && t == model_.playhead) return;
  model_.playhead = t;
  scrubbing_ = scrub;
  if (player_) {
    syncPlayer();
    player_->seek(model_.playhead, scrub);
  }
  if (onChanged) onChanged();
}

void Editor::finishScrub() {
  if (scrubbing_) seek(model_.playhead);
}

void Editor::stepFrames(int n, bool scrub) {
  if (model_.takes.empty() || n == 0) return;
  if (playing()) pause();
  double t = model_.playhead;
  for (int k = 0; k < std::abs(n); ++k) {
    int i = model_.takeAt(t);
    if (i < 0) break;
    const Take& tk = model_.takes[static_cast<size_t>(i)];
    double src = tk.in + std::clamp(t - tk.start, 0.0, tk.length);
    double f = std::max(tk.in, model_.frameStart(tk, src));
    if (n < 0 && t >= model_.timelineLength() - 1e-6) {
      t = tk.start + std::max(0.0, model_.frameStart(tk, tk.out() - 1e-4) - tk.in);
    } else if (n > 0) {
      double next = f + model_.frameDuration(tk, f);
      t = next >= tk.out() - 1e-4 ? tk.start + tk.length : tk.start + (next - tk.in);
      t = std::min(t, model_.timelineLength());
    } else if (f > tk.in + 1e-4) {
      t = tk.start + (std::max(tk.in, model_.frameStart(tk, f - 1e-4)) - tk.in);
    } else if (i > 0) {
      const Take& p = model_.takes[static_cast<size_t>(i) - 1];
      t = p.start + (std::max(p.in, model_.frameStart(p, p.out() - 1e-4)) - p.in);
    }
  }
  seek(t, scrub);
}

void Editor::jumpSeconds(int seconds) {
  if (playing()) pause();
  seek(model_.framePosition(model_.playhead + seconds));
}

void Editor::jumpMarker(int direction) {
  if (playing()) pause();
  double distance = 1e20, target = -1;
  int index = -1;
  for (const auto& t : model_.takes) {
    for (const auto& m : t.markers) {
      if (!t.contains(m)) continue;
      double at = t.start + (m.srcTime - t.in);
      double d = (at - model_.playhead) * direction;
      if (d > 1e-5 && d < distance) {
        distance = d;
        target = at;
        index = t.number - 1;
      }
    }
  }
  if (index < 0) return toast(direction > 0 ? L"后面没有标记。" : L"前面没有标记。");
  model_.selectedTake = index;
  seek(target);
}

void Editor::jumpClip(int dir) {
  int i = model_.takeAt(model_.playhead);
  if (i < 0) return;
  const Take& t = model_.takes[static_cast<size_t>(i)];
  if (dir > 0) {
    seek(i + 1 < static_cast<int>(model_.takes.size()) ? model_.takes[static_cast<size_t>(i) + 1].start : model_.timelineLength());
  } else {
    // At the start of a clip already: the one before.
    seek(model_.playhead - t.start < 1e-5 && i > 0 ? model_.takes[static_cast<size_t>(i) - 1].start : t.start);
  }
}

void Editor::setSpeed(float s) {
  speed_ = s;
  model_.playSpeed = s;
  if (player_ && player_->playing()) player_->play(s);
}

// ---- editing

bool Editor::canEdit(bool quiet) {
  if (dragging_ || scrubbing_) return false;
  if (model_.recording()) {
    if (!quiet) toast(L"录像时不能剪辑，停止录像后再剪。");
    return false;
  }
  if (exporting_) {
    if (!quiet) toast(L"正在导出，导出完再剪辑。");
    return false;
  }
  return true;
}

bool Editor::split() {
  if (!canEdit()) return false;
  if (playing()) pause();
  model_.beginEdit();
  if (!model_.split(model_.playhead)) {
    model_.cancelEdit();
    toast(L"把播放头放到一段的中间，再分割。");
    return false;
  }
  model_.commitEdit();
  if (onChanged) onChanged();
  return true;
}

bool Editor::removeSelected() {
  if (!canEdit()) return false;
  int i = model_.selectedTake;
  if (i < 0 || i >= static_cast<int>(model_.takes.size())) {
    toast(L"先在时间线上点一下要删除的那一段。");
    return false;
  }
  if (playing()) pause();
  model_.beginEdit();
  if (!model_.removeTake(i)) {
    model_.cancelEdit();
    return false;
  }
  model_.commitEdit();
  if (onChanged) onChanged();
  return true;
}

void Editor::beginDrag() {
  if (!canEdit()) return;
  if (playing()) pause();
  model_.beginEdit();
  dragging_ = true;
  dragChanged_ = false;
}

void Editor::endDrag(bool cancel) {
  if (!dragging_) return;
  dragging_ = false;
  if (cancel) {
    model_.cancelEdit(true);
  } else if (dragChanged_) {
    model_.commitEdit();
  } else {
    model_.cancelEdit();
  }
  if (onChanged) onChanged();
}

bool Editor::dragTrim(int take, double in, double out) {
  if (!dragging_ || !model_.trim(take, in, out)) return false;
  dragChanged_ = true;
  if (onChanged) onChanged();
  return true;
}

bool Editor::dragMove(int from, int to) {
  if (!dragging_ || !model_.moveTake(from, to)) return false;
  dragChanged_ = true;
  if (onChanged) onChanged();
  return true;
}

bool Editor::duplicate() {
  int i = model_.selectedTake;
  if (!canEdit() || i < 0) return false;
  if (playing()) pause();
  model_.beginEdit();
  Take copy = model_.takes[i];
  model_.takes.insert(model_.takes.begin() + i + 1, std::move(copy));
  model_.selectedTake = i + 1;
  model_.edited();
  model_.playhead = model_.takes[i + 1].start;
  model_.commitEdit();
  seek(model_.playhead);
  return true;
}

bool Editor::trimToHead(bool left) {
  if (!canEdit()) return false;
  if (playing()) pause();
  if (!model_.canSplit(model_.playhead)) {
    toast(L"把播放头移到要修剪的片段中间。");
    return false;
  }
  int i = model_.takeAt(model_.playhead);
  const auto& k = model_.takes[i];
  double cut = model_.framePosition(model_.playhead) - k.start + k.in;
  model_.beginEdit();
  if (!model_.trim(i, left ? cut : k.in, left ? k.out() : cut)) {
    model_.cancelEdit();
    return false;
  }
  model_.selectedTake = i;
  model_.commitEdit();
  seek(left ? k.start : k.start + std::max(0.0, model_.frameStart(k, k.out() - 1e-4) - k.in));
  return true;
}

bool Editor::adjustRange(bool left, int direction) {
  int i = model_.selectedTake;
  if (!canEdit() || i < 0 || i >= static_cast<int>(model_.takes.size())) return false;
  const auto& t = model_.takes[i];
  if (t.live || (!model_.demo && !t.info) || t.srcLength <= 0) return false;
  double in = t.in, out = t.out();
  if (direction == 0) {
    in = 0;
    out = t.srcLength;
  } else {
    double& edge = left ? in : out;
    if (direction < 0) edge = model_.frameStart(t, std::max(0., edge - 1e-4));
    else edge += model_.frameDuration(t, edge);
  }
  if (playing()) pause();
  model_.beginEdit();
  if (!model_.trim(i, in, out)) {
    model_.cancelEdit();
    return false;
  }
  model_.commitEdit();
  seek(t.start + (left || !direction ? 0. : std::max(0., model_.frameStart(t, t.out() - 1e-4) - t.in)));
  return true;
}

bool Editor::setAudio(AudioSource source) {
  int i = model_.selectedTake;
  if (!canEdit() || i < 0) return false;
  auto& t = model_.takes[i];
  if (source == AudioSource::Phone && !t.hasPhoneAudio()) {
    toast(L"这一段没有独立的手机音轨。");
    return false;
  }
  if (source == t.audio) return true;
  model_.beginEdit();
  t.audio = source;
  model_.edited();
  model_.commitEdit();
  syncPlayer();
  if (onChanged) onChanged();
  return true;
}

bool Editor::setVolume(int percent) {
  int i = model_.selectedTake;
  if (!canEdit() || i < 0 || i >= static_cast<int>(model_.takes.size())) return false;
  auto& t = model_.takes[i];
  percent = std::clamp(percent, 0, 200);
  if (t.volume == percent) return true;
  model_.beginEdit();
  t.volume = percent;
  model_.edited();
  model_.commitEdit();
  syncPlayer();
  if (onChanged) onChanged();
  return true;
}

bool Editor::setMarker(int take, double srcTime, const std::wstring& text) {
  if (!canEdit() || take < 0 || take >= static_cast<int>(model_.takes.size())) return false;
  auto& t = model_.takes[take];
  if (srcTime < t.in || srcTime >= t.out()) return false;
  auto& list = t.markers;
  auto it = std::find_if(list.begin(), list.end(), [srcTime](const auto& m) { return std::abs(m.srcTime - srcTime) < 1e-5; });
  if (it == list.end() ? text.empty() : it->text == text) return false;
  model_.beginEdit();
  if (it == list.end()) list.push_back({srcTime, text});
  else if (text.empty()) list.erase(it);
  else it->text = text;
  std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.srcTime < b.srcTime; });
  model_.selectedTake = take;
  model_.edited();
  model_.commitEdit();
  if (onChanged) onChanged();
  return true;
}

bool Editor::relink(const std::wstring& path) {
  int i = model_.selectedTake;
  if (!canEdit() || i < 0 || model_.takes[i].error.empty()) return false;
  auto old = model_.takes[i].path;
  auto info = std::make_shared<media::MediaInfo>(media::probe(path, false));
  if (!info->ok) {
    toast(info->error);
    return false;
  }
  for (const auto& t : model_.takes) {
    if (t.path == old && (t.out() > info->duration + 0.001 || t.in >= info->duration ||
                          info->nearestBoundary(t.in) >= info->nearestBoundary(t.out()))) {
      toast(L"所选视频太短，不能覆盖原来的剪辑范围。");
      return false;
    }
  }
  if (playing()) pause();
  model_.beginEdit();
  for (auto& t : model_.takes) {
    if (t.path != old) continue;
    t.path = path;
    t.file = ui::narrow(fileName(path));
    t.info.reset();
    t.error.clear();
  }
  for (auto& media : model_.mediaPaths) if (!_wcsicmp(media.c_str(), old.c_str())) media = path;
  apply(path, info);
  model_.commitEdit();
  {
    std::lock_guard lk(mutex_);
    asked_.erase(path + L"|w");
  }
  request(path, true);
  toast(L"已重新关联：" + fileName(path));
  return true;
}

bool Editor::undo() {
  if (!canEdit()) return false;
  if (playing()) pause();
  if (!model_.undo()) {
    toast(L"没有可以撤销的操作。");
    return false;
  }
  if (onChanged) onChanged();
  return true;
}

bool Editor::redo() {
  if (!canEdit()) return false;
  if (playing()) pause();
  if (!model_.redo()) {
    toast(L"没有可以重做的操作。");
    return false;
  }
  if (onChanged) onChanged();
  return true;
}

std::wstring Editor::importMedia(const std::vector<std::wstring>& paths) {
  if (sourceOnly() || model_.demo || !canEdit()) return {};
  // Keep references only. Files already in the recording folder are discovered automatically.
  auto less = [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; };
  std::set<std::wstring, decltype(less)> seen(less);
  seen.insert(model_.mediaPaths.begin(), model_.mediaPaths.end());
  for (const auto& f : model_.files) if (!f.projectSource && !f.path.empty()) seen.insert(f.path);
  std::vector<std::wstring> additions;
  std::wstring first;
  int skipped = 0;
  for (const auto& raw : paths) {
    std::error_code ec;
    auto path = std::filesystem::absolute(raw, ec).lexically_normal().wstring();
    if (ec || !supportedMedia(path) || !std::filesystem::is_regular_file(path, ec)) {
      ++skipped;
      continue;
    }
    if (first.empty()) first = path;
    if (seen.insert(path).second) additions.push_back(std::move(path));
  }
  if (first.empty()) {
    toast(L"请选择 MP4、MOV、M4V、JPG 或 PNG 素材。");
    return {};
  }
  if (!additions.empty()) {
    model_.beginEdit();
    model_.mediaPaths.insert(model_.mediaPaths.begin(), additions.begin(), additions.end());
    model_.edited();
    model_.commitEdit();
  }
  std::wstring note = additions.empty() ? L"素材已在媒体池中。" :
                      ui::fmt(L"已导入 %d 项素材，选好范围后按回车加入时间线。", static_cast<int>(additions.size()));
  if (skipped) note += ui::fmt(L"已跳过 %d 项。", skipped);
  toast(note);
  return first;
}

bool Editor::removeMedia(const std::wstring& path) {
  if (sourceOnly() || model_.demo || !canEdit() || path.empty()) return false;
  auto same = [&](const std::wstring& p) { return !_wcsicmp(p.c_str(), path.c_str()); };
  if (std::any_of(model_.takes.begin(), model_.takes.end(), [&](const auto& t) { return same(t.path); })) {
    toast(L"时间线仍在使用这项素材。请先移除相关片段。");
    return false;
  }
  if (std::none_of(model_.mediaPaths.begin(), model_.mediaPaths.end(), same)) {
    toast(L"录制目录中的文件由媒体池自动列出。");
    return false;
  }
  model_.beginEdit();
  std::erase_if(model_.mediaPaths, same);
  model_.edited();
  model_.commitEdit();
  toast(L"已从媒体池移除，原文件保留。");
  return true;
}

bool Editor::addFiles(const std::vector<std::wstring>& paths, int slot) {
  if (paths.empty() || !canEdit()) return false;
  if (!batch_.empty()) {
    toast(L"正在读取上一批素材，请稍后再试。");
    return false;
  }
  batch_ = paths;
  batchSlot_ = slot;
  for (const auto& path : batch_) {
    auto it = infos_.find(path);
    if (it != infos_.end() && it->second->ok) continue;
    if (it != infos_.end()) infos_.erase(it);
    {
      std::lock_guard lk(mutex_);
      asked_.erase(path);
    }
    request(path, false);
  }
  toast(ui::fmt(L"正在读取 %d 个视频…", static_cast<int>(paths.size())));
  return true;
}

void Editor::finishImport() {
  for (const auto& path : batch_) if (!infos_.contains(path)) return;
  auto paths = std::move(batch_);
  batch_.clear();
  int end = static_cast<int>(model_.takes.size());
  int first = batchSlot_ < 0 ? end : std::min(end, batchSlot_);
  batchSlot_ = -1;
  int added = 0;
  std::wstring skipped;
  for (const auto& path : paths) {
    auto info = infos_.at(path);
    if (!info->ok) {
      ui::log(L"Import skipped: " + fileName(path) + L" " + info->error);
      if (skipped.empty()) skipped = fileName(path) + L"（" + info->error + L"）";
      continue;
    }
    if (!added) {
      if (playing()) pause();
      model_.beginEdit();
    }
    Take t;
    t.path = path;
    t.file = ui::narrow(fileName(path));
    t.info = info;
    t.length = t.srcLength = info->duration;
    model_.takes.insert(model_.takes.begin() + first + added, std::move(t));
    ++added;
    request(path, true);
  }
  if (added) {
    model_.selectedTake = first;
    model_.edited();
    model_.playhead = model_.takes[first].start;
    model_.commitEdit();
    if (onImported) onImported();
    seek(model_.playhead);
  }
  auto note = ui::fmt(L"已加入 %d 个视频", added);
  if (!skipped.empty())
    note += ui::fmt(L"，跳过 %d 个。", static_cast<int>(paths.size()) - added) + skipped;
  toast(note);
}

bool Editor::addFile(const std::wstring& path) {
  if (!canEdit()) return false;
  auto it = infos_.find(path);
  auto info = it != infos_.end() && it->second->ok ? it->second :
              std::make_shared<const media::MediaInfo>(media::probe(path, false));
  if (!info->ok) {
    toast(L"这个文件放不进时间线：" + info->error);
    return false;
  }
  Take t;
  t.path = path;
  t.info = info;
  return insertRange(t, 0, info->duration);
}

bool Editor::insertRange(const Take& source, double in, double out, int slot) {
  if (sourceOnly() || model_.demo || !canEdit() || !source.info || !source.info->ok) return false;
  auto info = source.info;
  const auto path = source.path;
  if (!exists(path)) {
    toast(L"找不到原文件，请刷新媒体池。");
    return false;
  }
  in = info->nearestBoundary(in);
  out = info->nearestBoundary(out);
  if (in >= out) return false;
  if (playing()) pause();
  // Keep the waveform if a cut from this source is already on the timeline.
  if (auto it = infos_.find(path); it != infos_.end() && it->second->ok &&
      it->second->frames == info->frames && it->second->duration == info->duration) info = it->second;
  Take t;
  t.path = path;
  t.file = ui::narrow(fileName(path));
  t.in = in;
  t.length = out - in;
  t.srcLength = info->duration;
  t.info = info;
  model_.beginEdit();
  int end = static_cast<int>(model_.takes.size());
  int first = slot < 0 ? end : std::min(slot, end);
  model_.takes.insert(model_.takes.begin() + first, std::move(t));
  model_.selectedTake = first;
  model_.edited();
  model_.playhead = model_.takes[first].start;
  model_.commitEdit();
  infos_[path] = info;
  request(path, true);
  toast(L"已加入时间线：" + fileName(path));
  if (onChanged) onChanged();
  return true;
}

void Editor::clear() {
  if (!canEdit() || model_.takes.empty()) return;
  if (playing()) pause();
  model_.beginEdit();
  model_.takes.clear();
  model_.selectedTake = -1;
  model_.edited();
  model_.commitEdit();
  toast(L"时间线已清空（可以撤销）。");
  if (onChanged) onChanged();
}

// ---- export

void Editor::exportVideo(bool selectedOnly) {
  if (importing()) return toast(L"请等待这批视频读取完成。");
  if (model_.recording() || dragging_) return toast(L"请先停止录像或完成拖动。");
  if (exporting_) {
    toast(L"正在导出。");
    return;
  }
  if (model_.demo) {
    toast(L"演示模式不能导出。");
    return;
  }
  if (model_.takes.empty()) {
    toast(L"时间线上没有内容。");
    return;
  }
  int only = selectedOnly ? model_.selectedTake : -1;
  if (selectedOnly && (only < 0 || only >= static_cast<int>(model_.takes.size())))
    return toast(L"请先在时间线上选择片段。");
  for (size_t i = 0; i < model_.takes.size(); ++i) {
    if (only >= 0 && only != static_cast<int>(i)) continue;
    const Take& t = model_.takes[i];
    if (t.live) {
      toast(L"录像结束后才能导出。");
      return;
    }
    if (t.path.empty()) {
      toast(ui::fmt(L"第 %d 段还没传到电脑，等它合成好再导出。", static_cast<int>(i) + 1));
      return;
    }
    if (!t.info) {
      toast(t.error.empty() ? L"还在读取视频文件，请稍等再导出。" : t.error);
      return;
    }
  }
  if (playing()) pause();
  std::wstring out;
  // Test aid: WCAM_EXPORT_TO=path exports there without asking (UI test scripts).
  wchar_t forced[MAX_PATH] = {};
  if (DWORD n = GetEnvironmentVariableW(L"WCAM_EXPORT_TO", forced, MAX_PATH); n > 0 && n < MAX_PATH) {
    out = forced;
  } else if (!askSavePath(hwnd_, model_.saveFolder,
                          (only < 0 ? std::wstring(L"导出_") : ui::fmt(L"片段_%02d_", only + 1)) + stamp() + L".mp4", &out)) {
    return;
  }
  for (const auto& path : model_.mediaPaths) {
    std::error_code ec;
    if (!_wcsicmp(path.c_str(), out.c_str()) || std::filesystem::equivalent(path, out, ec))
      return toast(L"不能覆盖媒体池正在使用的源文件，请选择其他文件名。");
  }
  // A single-clip export must not overwrite any other source in this project either.
  for (const auto& t : model_.takes) {
    if (t.path.empty()) continue;
    std::error_code ec;
    if (_wcsicmp(t.path.c_str(), out.c_str()) == 0 || std::filesystem::equivalent(t.path, out, ec))
      return toast(L"不能覆盖时间线正在使用的源视频，请选择其他文件名。");
  }
  startExport(out, only);
}

void Editor::startExport(const std::wstring& out, int only) {
  std::vector<media::ExportClip> clips;
  for (size_t i = 0; i < model_.takes.size(); ++i) {
    if (only >= 0 && only != static_cast<int>(i)) continue;
    const auto& t = model_.takes[i];
    clips.push_back({t.path, t.in, t.out(), t.audio, t.volume / 100.f});
  }
  exportPath_ = out;
  exportCancel_ = false;
  exportProgress_ = 0;
  exporting_ = true;
  if (exportThread_.joinable()) exportThread_.join();
  exportThread_ = std::thread([this, clips, out] {
    auto r = std::make_unique<media::ExportResult>(
        media::exportVideo(clips, out, [this](float p) { exportProgress_ = p; }, exportCancel_));
    {
      std::lock_guard lk(mutex_);
      exportResult_ = std::move(r);
    }
    PostMessageW(hwnd_, message_, 0, 0);
  });
  toast(L"开始导出：" + fileName(out));
  if (onChanged) onChanged();
}

void Editor::cancelExport() { exportCancel_ = true; }

}  // namespace app
