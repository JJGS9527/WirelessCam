#include "app/AppModel.h"

#include "ui/Window.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

namespace app {

bool supportedMedia(const std::wstring& path, FileKind* kind) {
  const auto dot = path.find_last_of(L'.');
  if (dot == std::wstring::npos || path.find(L'\0') != std::wstring::npos) return false;
  const auto* ext = path.c_str() + dot;
  bool video = !_wcsicmp(ext, L".mp4") || !_wcsicmp(ext, L".mov") || !_wcsicmp(ext, L".m4v");
  bool photo = !_wcsicmp(ext, L".jpg") || !_wcsicmp(ext, L".jpeg") || !_wcsicmp(ext, L".png");
  if (!video && !photo) return false;
  if (kind) *kind = video ? FileKind::Video : FileKind::Photo;
  return true;
}

namespace {

float rnd(unsigned& seed) {
  seed = static_cast<unsigned>((static_cast<unsigned long long>(seed) * 16807ULL) % 2147483647ULL);
  return static_cast<float>(seed) / 2147483647.f;
}

const wchar_t* kSampleScript[] = {
    L"大家好，欢迎来到我的频道。",
    L"今天想和大家聊一聊，怎样用一部手机拍出画质清楚、声音干净的口播视频。",
    L"很多人的问题不在画面，而在声音：手机离嘴太远，录出来空空的，还带着回声。",
    L"我的办法是用手机拍画面，用电脑上的麦克风收声，最后再把两者对齐合成。",
    L"下面我分三步讲。第一步，摆放手机：手机放在正前方，镜头和眼睛差不多高，离人一米五左右。",
    L"第二步，摆放麦克风：麦克风离嘴二三十厘米，稍微偏一点，避免喷麦。",
    L"第三步，开始录制：在电脑上按空格开始录像，提词器会跟着滚动，读完再按一次空格停止。",
    L"录完以后，视频会自动从手机传到电脑，和电脑录的声音对齐合成。",
    L"好，今天就讲到这里，我们下期再见。",
};

std::wstring resolutionShort(int w, int h) {
  if (w == 1280 && h == 720) return L"720p";
  if (w == 1920 && h == 1080) return L"1080p";
  if (w == 3840 && h == 2160) return L"4K";
  return ui::fmt(L"%d×%d", w, h);
}

std::wstring fileNameOf(const std::string& file, const wchar_t* fallbackExt) {
  if (!file.empty()) return ui::widen(file);
  SYSTEMTIME t;
  GetLocalTime(&t);
  return ui::fmt(L"%04d%02d%02d_%02d%02d%02d%s", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, fallbackExt);
}

}  // namespace

std::wstring clockText(double seconds, bool hundredths) {
  if (seconds < 0) seconds = 0;
  auto total = static_cast<long long>(seconds);
  int h = static_cast<int>(total / 3600), m = static_cast<int>(total / 60 % 60), s = static_cast<int>(total % 60);
  int cs = static_cast<int>((seconds - std::floor(seconds)) * 100);
  std::wstring base = h > 0 ? ui::fmt(L"%d:%02d:%02d", h, m, s) : ui::fmt(L"%02d:%02d", m, s);
  return hundredths ? base + ui::fmt(L".%02d", cs) : base;
}

std::wstring sizeText(int64_t bytes) {
  double b = static_cast<double>(std::max<int64_t>(0, bytes));
  if (b >= 1e9) return ui::fmt(L"%.1f GB", b / 1e9);
  if (b >= 1e6) return ui::fmt(L"%.0f MB", b / 1e6);
  return ui::fmt(L"%.0f KB", std::max(1.0, b / 1e3));
}

std::vector<float> sampleWave(size_t count, float scale, unsigned& seed) {
  std::vector<float> out;
  out.reserve(count);
  float env = 0.3f;
  for (size_t i = 0; i < count; ++i) {
    env = std::clamp(env + (rnd(seed) - 0.5f) * 0.25f, 0.05f, 0.95f);
    float speech = (i / 23) % 5 == 4 ? 0.08f : 1.f;
    out.push_back(std::clamp(env * speech * scale * (0.4f + rnd(seed) * 0.6f) * 0.92f, 0.04f, 1.f));
  }
  return out;
}

std::wstring phoneName(const std::string& model) {
  if (model == "OXF-AN00") return L"荣耀 V30";
  if (model == "OXF-AN10") return L"荣耀 V30 PRO";
  if (model.empty()) return L"手机";
  return ui::widen(model);
}

// ---------------------------------------------------------------------------------------------

float PromptState::charsPerSecond() const { return 1.5f * std::pow(2.f, speed * 3.f); }

void PromptState::toggleScroll() {
  if (editing) return;
  playing = !playing;
  if (playing && progress >= 1) progress = 0;
  lastTick = 0;
}

std::wstring PromptState::speedText() const {
  float cps = charsPerSecond();
  return cps < 9.95f ? ui::fmt(L"%.1f 字/秒", cps) : ui::fmt(L"%.0f 字/秒", cps);
}

std::wstring PromptState::joined() const {
  if (revision) return originalText;
  std::wstring out;
  for (const auto& p : paragraphs) {
    if (!out.empty()) out += L'\n';
    out += p;
  }
  return out;
}

void PromptState::setText(const std::wstring& text) {
  ++revision;
  originalText = text;
  wordInteriors.clear();
  lastTick = 0;
  paragraphs.clear();
  size_t start = 0;
  while (start <= text.size()) {
    size_t end = text.find_first_of(L"\r\n\u2028\u2029", start);
    if (end == std::wstring::npos) end = text.size();
    std::wstring line = text.substr(start, end - start);
    size_t a = line.find_first_not_of(L" \t\u3000");
    if (a != std::wstring::npos) {
      size_t b = line.find_last_not_of(L" \t\u3000");
      paragraphs.push_back(line.substr(a, b - a + 1));
    }
    start = end + 1;
  }
  progress = 0;
}

// ---------------------------------------------------------------------------------------------

void Caps::fromJson(const json::Value& v) {
  videoOptions.clear();
  for (const auto& o : v["videoOptions"].items()) {
    VideoOptionCap c;
    c.width = o["width"].i();
    c.height = o["height"].i();
    c.codec = o["codec"].str();
    for (const auto& f : o["fps"].items()) c.fps.push_back(f.i());
    if (c.width > 0 && c.height > 0 && !c.fps.empty()) videoOptions.push_back(std::move(c));
  }
  photoSizes.clear();
  for (const auto& p : v["photoSizes"].items()) photoSizes.emplace_back(p["width"].i(), p["height"].i());
  isoMin = v["isoMin"].i(isoMin);
  isoMax = std::max(isoMin + 1, v["isoMax"].i(isoMax));
  shutterMinNs = v["shutterMinNs"].i64(shutterMinNs);
  shutterMaxNs = std::max(shutterMinNs + 1, v["shutterMaxNs"].i64(shutterMaxNs));
  evMin = v["evMin"].i(evMin);
  evMax = std::max(evMin, v["evMax"].i(evMax));
  evStep = v["evStep"].num(evStep);
  minFocusDiopters = std::max(0.1, v["minFocusDiopters"].num(minFocusDiopters));
  maxZoom = std::max(1.0, v["maxZoom"].num(maxZoom));
  wideZoom = v["wideZoom"].num(0);
  teleZoom = v["teleZoom"].num(0);
  hasFlash = v["hasFlash"].b(false);
  hasTorch = v["hasTorch"].b(hasFlash);
  manualFocus = v["canManualFocus"].b(true);
  tapFocus = v["canTapFocus"].b(true);
  manualExposure = v["canManualExposure"].b(true);
  manualWB = v["canManualWB"].b(true);
  focusPosition = v["focusUnit"].str() == "position";
  lockFraming = v["lockFraming"].b(false);
  canFrameMode = v["canFrameMode"].b(false);
  frameRatios.clear();
  if (canFrameMode) {
    for (const auto& r : v["frameRatios"].items()) if (r.isString()) frameRatios.push_back(r.str());
  }
  canSwitchCamera = v["canSwitchCamera"].b(false);
  frontCamera = v["frontCamera"].b(false);
  canPhotoDuringRecording = v["canPhotoDuringRecording"].b(true);
  maxVideoPhotoFps = v["maxVideoPhotoFps"].i(0);
  wbPresets.clear();
  for (const auto& w : v["wbPresets"].items()) wbPresets.push_back(w.str());
  kelvinMin = v["kelvinMin"].i(kelvinMin);
  kelvinMax = std::max(kelvinMin + 100, v["kelvinMax"].i(kelvinMax));
  hasStabilization = v["hasStabilization"].b(false);
  canFlip = v["canFlip"].b(false);
  canBeauty = v["canBeauty"].b(false);
  canFaceShape = canBeauty && v["canFaceShape"].b(false);
  valid = true;
}

Caps Caps::sample() {
  Caps c;
  c.videoOptions = {{1280, 720, "h264", {24, 25, 30, 60}},          {1280, 720, "hevc", {24, 25, 30, 60}},
                    {1920, 1080, "h264", {24, 25, 30, 60, 120}},    {1920, 1080, "hevc", {24, 25, 30, 60, 120}},
                    {3840, 2160, "h264", {24, 25, 30}},             {3840, 2160, "hevc", {24, 25, 30, 60}}};
  c.photoSizes = {{7296, 5472}, {3648, 2736}, {3840, 2160}};
  c.isoMin = 100;
  c.isoMax = 1600;
  c.shutterMinNs = 1'000'000;
  c.shutterMaxNs = 40'000'000;
  c.evMin = -4;
  c.evMax = 4;
  c.evStep = 0.5;
  c.minFocusDiopters = 10;
  c.maxZoom = 10;
  c.wideZoom = 0.6;
  c.teleZoom = 3;
  c.hasFlash = true;
  c.wbPresets = {"incandescent", "fluorescent", "daylight", "cloudy"};
  c.kelvinMin = 2500;
  c.kelvinMax = 10000;
  c.hasStabilization = true;
  c.canFlip = true;
  c.canFrameMode = c.lockFraming = true;
  c.frameRatios = {"16:9", "9:16", "1:1", "4:3", "3:4"};
  c.maxVideoPhotoFps = 30;
  c.hasTorch = c.hasFlash;
  c.canBeauty = true;
  c.canFaceShape = true;
  c.valid = true;
  return c;
}

std::vector<std::pair<int, int>> Caps::videoSizes() const {
  std::vector<std::pair<int, int>> out;
  for (const auto& o : videoOptions) {
    std::pair<int, int> s{o.width, o.height};
    if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
  }
  std::sort(out.begin(), out.end(), [](auto a, auto b) { return a.first * a.second < b.first * b.second; });
  return out;
}

std::vector<std::string> Caps::codecs(int w, int h) const {
  std::vector<std::string> out;
  for (const auto& o : videoOptions) {
    if (o.width == w && o.height == h && std::find(out.begin(), out.end(), o.codec) == out.end()) out.push_back(o.codec);
  }
  // H.264 first (plays everywhere), then the rest in the phone's order.
  std::stable_sort(out.begin(), out.end(),
                   [](const std::string& a, const std::string& b) { return a == "h264" && b != "h264"; });
  return out;
}

std::vector<int> Caps::fps(int w, int h, const std::string& codec) const {
  for (const auto& o : videoOptions) {
    if (o.width == w && o.height == h && o.codec == codec) return o.fps;
  }
  return {};
}

// ---------------------------------------------------------------------------------------------

std::pair<int, int> PhoneSettings::codedSize(int w, int h) const {
  if (w <= 0 || h <= 0 || frameRatio == "native") return {w, h};
  const bool wide = frameRatio == "16:9" || frameRatio == "9:16";
  const int x = frameRatio == "1:1" ? 1 : wide ? 16 : 4;
  const int y = frameRatio == "1:1" ? 1 : wide ? 9 : 3;
  const int units = std::min(w / x, h / y) / 2 * 2;
  return {x * units, y * units};
}

bool PhoneSettings::containsImage(ui::Point at, int source, int inputW, int inputH) const {
  if (at.x < 0 || at.y < 0 || at.x > 1 || at.y > 1) return false;
  if (source < 0 || frameFit != "fit") return true;
  int width = mode == "photo" ? photoWidth : videoWidth;
  int height = mode == "photo" ? photoHeight : videoHeight;
  auto [w, h] = codedSize(width, height);
  if (w <= 0 || h <= 0) return true;
  if (inputW > 0 && inputH > 0) {
    width = inputW;
    height = inputH;
  }
  if ((source - outputAngle(source)) % 180) std::swap(width, height);
  const double x = (double(width) / height) / (double(w) / h);
  return 2 * std::abs(at.x - .5) <= std::min(1., x) + 1e-6 &&
         2 * std::abs(at.y - .5) <= std::min(1., 1. / x) + 1e-6;
}

void PhoneSettings::merge(const json::Value& v) {
  auto str = [&](const char* k, std::string& out) {
    if (v[k].isString()) out = v[k].str();
  };
  auto num = [&](const char* k, double& out) {
    if (v[k].isNumber()) out = v[k].num();
  };
  auto i32 = [&](const char* k, int& out) {
    if (v[k].isNumber()) out = v[k].i();
  };
  auto boolean = [&](const char* k, bool& out) {
    if (v[k].type() == json::Value::Type::Bool) out = v[k].b();
  };
  str("mode", mode);
  num("zoom", zoom);
  str("focusMode", focusMode);
  num("focusDistance", focusDistance);
  str("exposureMode", exposureMode);
  i32("evIndex", evIndex);
  boolean("aeLock", aeLock);
  i32("iso", iso);
  if (v["shutterNs"].isNumber()) shutterNs = v["shutterNs"].i64();
  str("wbMode", wbMode);
  i32("wbKelvin", wbKelvin);
  boolean("awbLock", awbLock);
  boolean("torch", torch);
  str("photoFlash", photoFlash);
  i32("videoWidth", videoWidth);
  i32("videoHeight", videoHeight);
  i32("fps", fps);
  str("codec", codec);
  i32("bitrate", bitrate);
  boolean("stabilization", stabilization);
  i32("photoWidth", photoWidth);
  i32("photoHeight", photoHeight);
  i32("rotation", rotation);
  str("frameMode", frameMode);
  str("frameFit", frameFit);
  str("frameRatio", frameRatio);
  if (frameRatio == "3:4" || frameRatio == "9:16") frameMode = "portrait";
  else if (frameRatio == "4:3" || frameRatio == "16:9" || frameRatio == "1:1") frameMode = "landscape";
  else frameRatio = "native";
  if (frameMode != "landscape" && frameMode != "portrait") frameMode = "auto";
  if (frameFit != "fit") frameFit = "fill";
  str("flip", flip);
  boolean("beautyEnabled", beautyEnabled);
  i32("beautySmooth", beautySmooth);
  i32("beautyBright", beautyBright);
  i32("beautyRosy", beautyRosy);
  i32("beautySlim", beautySlim);
  i32("beautyEyes", beautyEyes);
  i32("beautyNose", beautyNose);
  i32("beautyChin", beautyChin);
  beautySlim = std::clamp(beautySlim, 0, 100);
  beautyEyes = std::clamp(beautyEyes, 0, 100);
  beautyNose = std::clamp(beautyNose, 0, 100);
  beautyChin = std::clamp(beautyChin, -100, 100);
  beautySmooth = std::clamp(beautySmooth, 0, 100);
  beautyBright = std::clamp(beautyBright, 0, 100);
  beautyRosy = std::clamp(beautyRosy, 0, 100);
}

std::string PhoneSettings::toJson() const {
  return json::Object()
      .add("mode", mode)
      .add("zoom", zoom)
      .add("focusMode", focusMode)
      .add("focusDistance", focusDistance)
      .add("exposureMode", exposureMode)
      .add("evIndex", evIndex)
      .add("aeLock", aeLock)
      .add("iso", iso)
      .add("shutterNs", shutterNs)
      .add("wbMode", wbMode)
      .add("wbKelvin", wbKelvin)
      .add("awbLock", awbLock)
      .add("torch", torch)
      .add("photoFlash", photoFlash)
      .add("videoWidth", videoWidth)
      .add("videoHeight", videoHeight)
      .add("fps", fps)
      .add("codec", codec)
      .add("bitrate", bitrate)
      .add("stabilization", stabilization)
      .add("photoWidth", photoWidth)
      .add("photoHeight", photoHeight)
      .add("rotation", rotation)
      .add("frameMode", frameMode)
      .add("frameFit", frameFit)
      .add("frameRatio", frameRatio)
      .add("flip", flip)
      .add("beautyEnabled", beautyEnabled)
      .add("beautySmooth", beautySmooth)
      .add("beautyBright", beautyBright)
      .add("beautyRosy", beautyRosy)
      .add("beautySlim", beautySlim)
      .add("beautyEyes", beautyEyes)
      .add("beautyNose", beautyNose)
      .add("beautyChin", beautyChin)
      .str();
}

int PhoneSettings::autoBitrate() const {
  long long pixels = static_cast<long long>(videoWidth) * videoHeight;
  double base = pixels >= 3840LL * 2160 ? 50e6 : pixels >= 1920LL * 1080 ? 16e6 : 8e6;
  double fpsFactor = fps >= 120 ? 2.5 : fps >= 60 ? 1.5 : 1.0;
  return static_cast<int>(base * fpsFactor * (codec == "hevc" ? 0.7 : 1.0));
}

std::wstring PhoneSettings::formatText() const {
  return resolutionShort(videoWidth, videoHeight) +
         ui::fmt(L" %d 帧 · %s", fps, codec == "hevc" ? L"H.265" : L"H.264");
}

void PhoneStatus::clearSizes() {
  frameInputWidth = frameInputHeight = recordWidth = recordHeight = 0;
  sampleWidth = sampleHeight = imageWidth = imageHeight = 0;
}

void PhoneStatus::merge(const json::Value& v) {
  if (v["type"].str() == "status" || v.has("recordWidth")) {
    clearSizes();
    auto pixels = [&](const char* key) { return std::clamp(v[key].i(), 0, 65535); };
    frameInputWidth = pixels("frameInputWidth");
    frameInputHeight = pixels("frameInputHeight");
    recordWidth = pixels("recordWidth");
    recordHeight = pixels("recordHeight");
    sampleWidth = pixels("sampleWidth");
    sampleHeight = pixels("sampleHeight");
    imageWidth = pixels("imageWidth");
    imageHeight = pixels("imageHeight");
  }
  if (v["iso"].isNumber()) iso = v["iso"].i();
  if (v["exposureNs"].isNumber()) exposureNs = v["exposureNs"].i64();
  if (v["focusDistance"].isNumber()) focusDistance = v["focusDistance"].num();
  if (v["afState"].isString()) afState = v["afState"].str();
  if (v["aeState"].isString()) aeState = v["aeState"].str();
  if (v["lens"].isString()) lens = v["lens"].str();
  if (v["zoom"].isNumber()) zoom = v["zoom"].num();
  if (v["fps"].isNumber()) fps = v["fps"].num();
  if (v["faceStatus"].isString()) faceStatus = v["faceStatus"].str();
  if (v["faceInferenceMs"].isNumber()) faceInferenceMs = std::max(0, v["faceInferenceMs"].i());
  if (v["rotation"].isNumber()) rotation = v["rotation"].i();
  if (v["sourceRotation"].isNumber()) sourceRotation = v["sourceRotation"].i();
  if (v.has("recording")) recording = v["recording"].b();
  recordUs = recording ? v["recordUs"].i64(recordUs) : 0;
  recordBytes = recording ? v["recordBytes"].i64(recordBytes) : 0;
  if (!recording) recordFile.clear();
  else if (v["recordFile"].isString()) recordFile = v["recordFile"].str();
}

// ---------------------------------------------------------------------------------------------

Model::Model(bool isDemo) : demo(isDemo) {
  for (const wchar_t* p : kSampleScript) prompt.paragraphs.emplace_back(p);
  if (demo) loadSample();
}

Model::~Model() { ui::App::get().cancelTimers(this); }

void Model::loadSample() {
  caps = Caps::sample();
  conn = ConnState::Connected;
  connIp = "192.0.2.227";
  device.model = "OXF-AN00";
  device.ip = connIp;
  device.battery = 45;
  device.tempC = 34;
  device.freeBytes = 5'000'000'000LL;
  rttMs = 4;
  settings.videoWidth = 3840;
  settings.videoHeight = 2160;
  settings.focusMode = "auto";
  hasFocusPoint = true;
  focusPoint = {0.525f, 0.285f};
  playhead = 72.4;
  files = {
      {L"20261225_163505.mp4", L"03:00 · 4K 30 帧 · 544 MB", FileKind::Video, FileState::Merged, 0},
      {L"20261225_162817.mp4", L"00:09 · 1080p 30 帧 · 16 MB", FileKind::Video, FileState::Aligning, 0.6f},
      {L"20261225_162444.jpg", L"3840×2160 · 1.2 MB", FileKind::Photo, FileState::Saved, 0},
      {L"20261225_162745.mp4", L"00:06 · 1080p 30 帧 · 11 MB", FileKind::Video, FileState::Transferring, 0.35f},
      {L"20261225_161002.jpg", L"7296×5472 · 4.6 MB", FileKind::Photo, FileState::Saved, 0},
  };
  Take t1;
  t1.length = t1.srcLength = 180;
  t1.file = "20261225_163505.mp4";
  t1.pcWave = sampleWave(1800, 1.f, seed_);
  t1.phoneWave = sampleWave(1800, 0.5f, seed_);
  Take t2;
  t2.length = t2.srcLength = 9;
  t2.file = "20261225_162817.mp4";
  t2.pcWave = sampleWave(90, 1.f, seed_);
  t2.phoneWave = sampleWave(90, 0.5f, seed_);
  t1.markers = {{42, L"拍照"}, {65, L"切换 0.6x"}, {118, L"ISO 800"}};
  takes = {t1, t2};
  layout();
}

double Model::timelineLength() const {
  return takes.empty() ? 0.0 : takes.back().start + takes.back().length;
}

// ---- editing

void Model::layout() {
  double t = 0;
  int n = 1;
  for (auto& k : takes) {
    k.start = t;
    k.number = n++;
    t += std::max(0.0, k.length);
  }
  if (selectedTake >= static_cast<int>(takes.size())) selectedTake = static_cast<int>(takes.size()) - 1;
}

void Model::edited() {
  layout();
  ++editVersion;
  playhead = std::clamp(playhead, 0.0, timelineLength());
}

int Model::takeAt(double t) const {
  if (takes.empty()) return -1;
  auto it = std::upper_bound(takes.begin(), takes.end(), t + 1e-6, [](double v, const Take& k) { return v < k.start; });
  return std::max(0, static_cast<int>(it - takes.begin()) - 1);
}

double Model::frameStart(const Take& t, double src) const {
  if (t.info && !t.info->frames.empty()) return t.info->frameTime(t.info->frameAt(src));
  return std::floor(src * 30 + 1e-6) / 30;
}

double Model::nearestBoundary(const Take& t, double src) const {
  if (t.info && !t.info->frames.empty()) return t.info->nearestBoundary(src);
  double end = t.srcLength > 0 ? t.srcLength : t.in + t.length;
  return std::clamp(std::round(src * 30) / 30, 0.0, end);
}

double Model::frameDuration(const Take& t, double src) const {
  if (t.info && !t.info->frames.empty()) {
    int i = t.info->frameAt(src);
    return std::max(1e-3, t.info->frameTime(i + 1) - t.info->frameTime(i));
  }
  return 1.0 / 30;
}

double Model::framePosition(double t) const {
  int i = takeAt(t);
  if (i < 0 || t <= 0) return 0;
  if (t >= timelineLength() - 1e-6) return timelineLength();
  const auto& k = takes[i];
  return k.start + std::max(0.0, frameStart(k, k.in + t - k.start) - k.in);
}

bool Model::canSplit(double t) const {
  int i = takeAt(t);
  if (i < 0) return false;
  const auto& k = takes[i];
  if (k.live || (!demo && !k.info)) return false;
  double at = framePosition(t) - k.start;
  return at > 1e-6 && at < k.length - 1e-6;
}

void Model::attachRecording(const std::string& file, const std::wstring& path, double seconds, const std::string& source) {
  if (file.empty() || path.empty()) return;
  auto resolve = [&](std::vector<Take>& list) {
    bool changed = false;
    for (auto& k : list) {
      // A manually imported file can have the very same base name.
      if (k.file != file || !k.path.empty()) continue;
      if (!k.sourceId.empty() && !source.empty() && k.sourceId != source) continue;
      k.live = false;
      k.path = path;
      k.error.clear();
      k.pcWave = {};
      if (seconds > 0) {
        bool whole = k.in == 0 && (k.srcLength <= 0 || std::abs(k.length - k.srcLength) < 1e-6);
        if (whole) k.length = seconds;
        k.srcLength = seconds;
      }
      changed = true;
    }
    return changed;
  };
  if (resolve(takes)) edited();
  for (auto& h : undo_) resolve(h.takes);
  for (auto& h : redo_) resolve(h.takes);
  if (before_) resolve(before_->takes);
}

void Model::beginEdit() { before_ = std::make_unique<EditState>(EditState{takes, selectedTake, playhead, mediaPaths}); }

void Model::commitEdit() {
  if (!before_) return;
  undo_.push_back(std::move(*before_));
  before_.reset();
  if (undo_.size() > 100) undo_.erase(undo_.begin());
  redo_.clear();
}

void Model::restoreEdit(EditState state) {
  takes = std::move(state.takes);
  mediaPaths = std::move(state.mediaPaths);
  selectedTake = state.selected;
  playhead = state.playhead;
  edited();
}

void Model::cancelEdit(bool restore) {
  if (restore && before_) restoreEdit(std::move(*before_));
  before_.reset();
}

bool Model::undo() {
  if (undo_.empty() || before_) return false;
  redo_.push_back({std::move(takes), selectedTake, playhead, std::move(mediaPaths)});
  restoreEdit(std::move(undo_.back()));
  undo_.pop_back();
  return true;
}

bool Model::redo() {
  if (redo_.empty() || before_) return false;
  undo_.push_back({std::move(takes), selectedTake, playhead, std::move(mediaPaths)});
  restoreEdit(std::move(redo_.back()));
  redo_.pop_back();
  return true;
}

bool Model::split(double t) {
  if (!canSplit(t)) return false;
  int i = takeAt(t);
  Take& k = takes[i];
  double at = frameStart(k, k.in + (t - k.start));
  Take right = k;
  right.in = at;
  right.length = k.out() - at;
  k.length = at - k.in;
  std::erase_if(k.markers, [at](const auto& m) { return m.srcTime >= at; });
  std::erase_if(right.markers, [at](const auto& m) { return m.srcTime < at; });
  playhead = k.start + k.length;
  takes.insert(takes.begin() + i + 1, std::move(right));
  selectedTake = i + 1;
  edited();
  return true;
}

bool Model::removeTake(int i) {
  if (i < 0 || i >= static_cast<int>(takes.size()) || takes[static_cast<size_t>(i)].live) return false;
  const auto& k = takes[i];
  if (playhead >= k.start) playhead = std::max(k.start, playhead - k.length);
  takes.erase(takes.begin() + i);
  selectedTake = takes.empty() ? -1 : std::min(i, static_cast<int>(takes.size()) - 1);
  edited();
  return true;
}

bool Model::trim(int i, double in, double out) {
  if (i < 0 || i >= static_cast<int>(takes.size()) || takes[static_cast<size_t>(i)].live) return false;
  Take& k = takes[static_cast<size_t>(i)];
  if (!demo && !k.info) return false;
  double end = k.srcLength > 0 ? k.srcLength : k.out();
  bool fromLeft = std::abs(out - k.out()) < 1e-6;
  in = nearestBoundary(k, std::clamp(in, 0.0, end));
  out = nearestBoundary(k, std::clamp(out, 0.0, end));
  // Large pointer jumps must clamp to one actual frame, not leave a random previous length.
  if (out <= in + 1e-6) {
    if (fromLeft) in = std::max(0.0, frameStart(k, out - 1e-4));
    else out = std::min(end, in + frameDuration(k, in));
  }
  if (out <= in + 1e-6) return false;
  if (std::abs(in - k.in) < 1e-6 && std::abs(out - k.out()) < 1e-6) return false;
  k.in = in;
  k.length = out - in;
  edited();
  return true;
}

bool Model::moveTake(int from, int to) {
  int n = static_cast<int>(takes.size());
  if (from < 0 || from >= n || to < 0 || to >= n || from == to) return false;
  double offset = std::clamp(playhead - takes[from].start, 0.0, takes[from].length);
  Take k = std::move(takes[static_cast<size_t>(from)]);
  takes.erase(takes.begin() + from);
  takes.insert(takes.begin() + to, std::move(k));
  selectedTake = to;
  edited();
  playhead = takes[to].start + offset;
  return true;
}

double Model::recordSeconds() const {
  if (!status.recording) return 0;
  double since = std::clamp(ui::nowSeconds() - recordUsAt_, 0.0, 0.5);
  return static_cast<double>(status.recordUs) / 1e6 + since;
}

// ---- commands

void Model::set(const std::string& key, const std::string& valueJson) {
  setMany({{key, valueJson}});
}

void Model::setMany(const std::vector<std::pair<std::string, std::string>>& values) {
  json::Object local;
  double now = ui::nowSeconds();
  for (const auto& [k, v] : values) {
    if (k == "frameMode" || k == "frameFit" || k == "frameRatio" || k == "rotation" || k == "flip") hasFocusPoint = false;
    if (k == "frameMode" || k == "frameFit" || k == "frameRatio" || k == "rotation" || k == "mode" ||
        k == "videoWidth" || k == "videoHeight" || k == "fps" || k == "codec") status.clearSizes();
    pending_[k] = v;
    localChangeAt_[k] = now;
    local.raw(k, v);
  }
  settings.merge(json::Value::parse(local.str()));
  double wait = lastSend_ + 0.08 - now;
  if (values.size() > 1 || wait <= 0) {
    flush();
  } else if (!flushTimer_) {
    flushTimer_ = ui::App::get().setTimer(
        wait,
        [this] {
          flushTimer_ = 0;
          flush();
        },
        false, this);
  }
}

void Model::flush() {
  if (pending_.empty()) return;
  if (!send || !connected()) {
    pending_.clear();
    return;
  }
  json::Object s;
  for (const auto& [k, v] : pending_) s.raw(k, v);
  pending_.clear();
  lastSend_ = ui::nowSeconds();
  send(json::Object().add("type", "set").raw("settings", s.str()).str());
}

void Model::selectDemoPhone(bool iphone) {
  if (!demo || !send || !cameraReady() || recording()) return;
  flush();
  hasFocusPoint = false;
  send(json::Object().add("type", "demoProfile").add("iphone", iphone).str());
}

void Model::switchCamera(bool front) {
  if (!send || !cameraReady() || recording() || !caps.canSwitchCamera || caps.frontCamera == front) return;
  flush();
  send(json::Object().add("type", "switchCamera").raw("front", json::boolean(front)).str());
}

void Model::tapFocus(ui::Point p) {
  if (!caps.tapFocus) return;
  if (send) send(json::Object().add("type", "tapFocus").add("x", static_cast<double>(p.x)).add("y", static_cast<double>(p.y)).str());
}

void Model::resetFocus() {
  if (send) send(R"({"type":"resetFocus"})");
}

void Model::photo() {
  if (send) send(R"({"type":"photo"})");
}

void Model::startRecording() {
  // Preserve the last slider value or effect toggle even when the user
  // immediately presses Record inside the settings throttle window.
  flush();
  if (send) send(R"({"type":"recordStart"})");
}

void Model::stopRecording() {
  if (send) send(R"({"type":"recordStop"})");
}

void Model::requestKeyframe() {
  if (send) send(R"({"type":"keyframe"})");
}

// ---- events

bool Model::onPhoneEvent(const json::Value& ev) {
  const std::string& type = ev["type"].str();
  double now = ui::nowSeconds();
  if (type == "connected") {
    pending_.clear();
    localChangeAt_.clear();
    cameraError = ev["cameraError"].wstr();
    sourceId = ev["sourceId"].str();
    caps = Caps{};
    caps.fromJson(ev["capabilities"]);
    settings = PhoneSettings{};
    settings.merge(ev["settings"]);
    const json::Value& pf = ev["previewFormat"];
    previewWidth = pf["width"].i(1280);
    previewHeight = pf["height"].i(720);
    previewRotation = pf["rotation"].i(0);
    device = DeviceInfo{};
    device.model = ev["device"]["model"].str();
    device.manufacturer = ev["device"]["manufacturer"].str();
    device.app = ev["device"]["app"].str();
    device.ip = ev["ip"].str();
    status = PhoneStatus{};
    status.recording = ev["recording"].b();
    status.recordFile = ev["recordFile"].str();
    recordUsAt_ = now;
    if (status.recording && !status.recordFile.empty() && !takes.empty() &&
        takes.back().file == status.recordFile && takes.back().path.empty() &&
        (takes.back().sourceId.empty() || takes.back().sourceId == sourceId)) {
      takes.back().live = true;
      edited();
    }
    status.rotation = previewRotation;
    status.sourceRotation = pf["sourceRotation"].i(-1);
    hasFocusPoint = false;
    conn = ConnState::Connected;
    connIp = ev["ip"].str();
    connMessage.clear();
    return false;
  }
  if (type == "connState") {
    const std::string& s = ev["state"].str();
    conn = s == "connected" ? ConnState::Connected : s == "connecting" ? ConnState::Connecting
         : s == "idle"      ? ConnState::Idle      : ConnState::Searching;
    if (!ev["ip"].str().empty()) connIp = ev["ip"].str();
    if (!ev["message"].str().empty()) connMessage = ev["message"].wstr();
    return false;
  }
  if (type == "phones") {
    phones.clear();
    for (const auto& p : ev["phones"].items()) {
      phones.push_back({p["ip"].str(), p["name"].str(), p["version"].str(), p["online"].b(), p["paired"].b()});
    }
    return false;
  }
  if (type == "error") {
    const auto& code = ev["code"].str();
    // Process a rejected format immediately even if it came back while the
    // corresponding local update is still inside the normal slider debounce.
    if (code == "busy" || code == "format" || code == "setting" || code == "beauty") {
      for (const char* key : {"frameMode", "frameFit", "frameRatio", "rotation", "flip", "beautyEnabled",
                              "mode", "videoWidth", "videoHeight", "photoWidth", "photoHeight", "fps", "codec",
                              "bitrate", "stabilization"}) {
        localChangeAt_.erase(key);
        pending_.erase(key);
      }
    }
  }
  if (type == "settings") {
    // A phone may renegotiate the available controls after changing lenses or formats.
    const bool refresh = !ev["capabilities"]["videoOptions"].items().empty();
    if (refresh) {
      if (caps.frontCamera != ev["capabilities"]["frontCamera"].b(false)) hasFocusPoint = false;
      caps = Caps{};
      caps.fromJson(ev["capabilities"]);
    }
    // Keep values the user changed in the last half second: the phone's answer may be older
    // (a slider that is being dragged would otherwise jump back).
    json::Object kept;
    for (const auto& [k, v] : ev["settings"].members()) {
      auto it = localChangeAt_.find(k);
      bool recent = (it != localChangeAt_.end() && now - it->second <= 0.5) || pending_.count(k) > 0;
      // An exact acknowledgement releases the debounce immediately. A subsequent
      // nudge on the phone must not be ignored just because the PC was used first.
      if (recent && pending_.count(k) == 0 &&
          ((k == "zoom" && std::abs(v.num() - settings.zoom) < 1e-6) ||
           (k == "frameMode" && v.str() == settings.frameMode) ||
           (k == "frameRatio" && v.str() == settings.frameRatio) ||
           (k == "frameFit" && v.str() == settings.frameFit) ||
           (k == "rotation" && v.i(-2) == settings.rotation))) {
        localChangeAt_.erase(k);
        recent = false;
      }
      if (!recent || (refresh && pending_.count(k) == 0)) kept.raw(k, v.dump());
    }
    const auto before = settings;
    settings.merge(json::Value::parse(kept.str()));
    if (settings.frameMode != before.frameMode || settings.frameFit != before.frameFit ||
        settings.frameRatio != before.frameRatio || settings.flip != before.flip || settings.rotation != before.rotation) hasFocusPoint = false;
    return false;
  }
  if (type == "status") {
    int source = status.sourceRotation;
    status.merge(ev);
    if (source >= 0 && status.sourceRotation != source) hasFocusPoint = false;
    if (status.recording) {
      recordUsAt_ = now;
      // The phone continued the recording while the connection was interrupted.
      if (!takes.empty() && !status.recordFile.empty() && takes.back().file == status.recordFile &&
          takes.back().path.empty() && !takes.back().live &&
          (takes.back().sourceId.empty() || takes.back().sourceId == sourceId)) {
        takes.back().live = true;
        edited();
      }
    }
    return false;
  }
  if (type == "device") {
    device.battery = ev["battery"].i(device.battery);
    device.charging = ev["charging"].b(device.charging);
    device.tempC = ev["batteryTempC"].num(device.tempC);
    device.thermal = ev["thermal"].i(device.thermal);
    device.freeBytes = ev["freeBytes"].i64(device.freeBytes);
    if (!ev["ip"].str().empty()) device.ip = ev["ip"].str();
    return false;
  }
  if (type == "previewFormat") {
    status.clearSizes();
    previewWidth = ev["width"].i(previewWidth);
    previewHeight = ev["height"].i(previewHeight);
    previewRotation = ev["rotation"].i(previewRotation);
    status.rotation = previewRotation;
    status.sourceRotation = ev["sourceRotation"].i(status.sourceRotation);
    return false;
  }
  if (type == "clock") {
    if (ev["rttNs"].isNumber()) rttMs = static_cast<double>(ev["rttNs"].i64()) / 1e6;
    return false;
  }
  if (type == "photoTaken") {
    photoFlashAt = now;
    FileItem f;
    f.name = fileNameOf(ev["file"].str(), L".jpg");
    f.meta = ui::fmt(L"%d×%d · ", ev["width"].i(), ev["height"].i()) + sizeText(ev["bytes"].i64());
    f.kind = FileKind::Photo;
    f.state = demo ? FileState::Transferring : FileState::OnPhone;
    f.simulated = demo;
    f.phoneFile = ev["file"].str();
    if (status.recording && !takes.empty() && takes.back().live) {
      takes.back().markers.push_back({recordSeconds(), L"拍照"});
      ++editVersion;
    }
    if (!demo) return false;  // the real file list comes from Transfers
    size_t at = !files.empty() && files.front().state == FileState::Recording ? 1 : 0;
    files.insert(files.begin() + static_cast<long long>(at), f);
    if (selectedFile >= static_cast<int>(at)) ++selectedFile;
    return true;
  }
  if (type == "recordStarted") {
    // A new take goes at the end of the timeline, right after the last one.
    if (ev["file"].str().empty()) return false;
    if (!takes.empty() && takes.back().file == ev["file"].str() && takes.back().path.empty() &&
        takes.back().sourceId == sourceId) return false;
    beginEdit();
    Take t;
    t.live = true;
    t.sourceId = sourceId;
    t.file = ev["file"].str();
    takes.push_back(t);
    selectedTake = static_cast<int>(takes.size()) - 1;
    edited();
    commitEdit();
    playhead = timelineLength();
    status.recording = true;
    status.recordFile = t.file;
    status.recordUs = 0;
    recordUsAt_ = now;
    if (prompt.autoStart && !prompt.editing) {
      if (prompt.progress >= 1) prompt.progress = 0;
      prompt.playing = true;
      prompt.lastTick = 0;
    }
    if (!demo) return false;  // the real file list comes from Transfers
    FileItem f;
    f.name = ui::fmt(L"第 %d 段（录制中）", takes.back().number);
    f.meta = L"00:00 · " + settings.formatText() + L" · 手机上";
    f.state = FileState::Recording;
    f.take = static_cast<int>(takes.size()) - 1;
    f.phoneFile = t.file;
    files.insert(files.begin(), f);
    ++selectedFile;
    return true;
  }
  if (type == "recordFinished") {
    if (!status.recordFile.empty() && ev["file"].str() != status.recordFile) return false;
    double secs = std::max(0.1, static_cast<double>(ev["durationUs"].i64()) / 1e6);
    status.recording = false;
    status.recordFile.clear();
    status.recordUs = 0;
    lastTakeEnd_ = now;
    for (auto& t : takes) {
      if (!t.path.empty() || t.file != ev["file"].str() || (!t.sourceId.empty() && t.sourceId != sourceId)) continue;
      t.live = false;
      t.length = t.srcLength = secs;
      if (demo) {
        // The pretend phone's own microphone: a quieter copy of the PC track.
        t.phoneWave.clear();
        for (float v : t.pcWave) t.phoneWave.push_back(std::clamp(v * 0.5f * (0.8f + rnd(seed_) * 0.4f), 0.04f, 1.f));
      }
    }
    edited();
    if (previewMode == 0) playhead = timelineLength();
    if (prompt.autoStart) prompt.playing = false;
    if (!demo) return false;  // the real file list comes from Transfers
    std::wstring res = ui::fmt(L"%d×%d", ev["width"].i(), ev["height"].i());
    if (ev["width"].i() == 1920) res = L"1080p";
    if (ev["width"].i() == 3840) res = L"4K";
    if (ev["width"].i() == 1280) res = L"720p";
    for (auto& f : files) {
      if (f.state != FileState::Recording) continue;
      f.name = fileNameOf(ev["file"].str(), L".mp4");
      f.meta = clockText(secs) + L" · " + res + ui::fmt(L" %d 帧 · ", ev["fps"].i(30)) + sizeText(ev["bytes"].i64());
      f.state = demo ? FileState::Transferring : FileState::OnPhone;
      f.simulated = demo;
      f.progress = 0;
      f.take = -1;
      f.phoneFile = ev["file"].str();
    }
    return true;
  }
  if (type == "disconnected") {
    pending_.clear();
    localChangeAt_.clear();
    hasFocusPoint = false;
    conn = ev["byUser"].b() || ev["bye"].b() ? ConnState::Idle : ConnState::Searching;
    cameraError.clear();
    // The user knows why when they disconnected themselves.
    connMessage = ev["byUser"].b() ? std::wstring() : ev["message"].wstr();
    if (status.recording) {
      // The phone keeps recording on its own; the timeline can no longer follow it.
      for (auto& t : takes) {
        if (!t.live) continue;
        t.live = false;
        t.length = std::max(0.001, t.length);
      }
      edited();
      if (prompt.autoStart) prompt.playing = false;
    }
    status = PhoneStatus{};
    rttMs = -1;
    return false;
  }
  return false;
}

// ---- periodic

void Model::tick(const float* micPeakDb) {
  double now = ui::nowSeconds();
  double dt = lastTick_ > 0 ? std::min(0.25, now - lastTick_) : 0;
  lastTick_ = now;
  if (status.recording && !takes.empty() && takes.back().live) {
    Take& t = takes.back();
    t.length = std::max(t.length, recordSeconds());
    if (previewMode == 0) playhead = timelineLength();
    auto want = static_cast<size_t>(t.length * 10);
    while (t.pcWave.size() < want) {
      if (micPeakDb) {
        t.pcWave.push_back(std::clamp((*micPeakDb + 60.f) / 60.f, 0.04f, 1.f));
      } else {
        auto more = sampleWave(1, 1.f, seed_);
        t.pcWave.push_back(more[0]);
      }
    }
    for (auto& f : files) {
      if (f.state == FileState::Recording) f.meta = clockText(t.length) + L" · " + settings.formatText() + L" · 手机上";
    }
  }
  advanceTransfers(dt);
}

void Model::advanceTransfers(double dt) {
  for (auto& f : files) {
    if (!f.simulated) continue;
    if (f.state == FileState::Transferring) {
      f.progress += static_cast<float>(dt / (f.kind == FileKind::Photo ? 0.8 : 3.0));
      if (f.progress >= 1) {
        f.progress = 0;
        f.state = f.kind == FileKind::Photo ? FileState::Saved : FileState::Aligning;
      }
    } else if (f.state == FileState::Aligning) {
      f.progress += static_cast<float>(dt / 2.0);
      if (f.progress >= 1) {
        f.progress = 1;
        f.state = FileState::Merged;
      }
    }
  }
}

bool Model::busy() const {
  if (status.recording) return true;
  for (const auto& f : files) {
    if (f.simulated && (f.state == FileState::Transferring || f.state == FileState::Aligning)) return true;
  }
  return false;
}

}  // namespace app
