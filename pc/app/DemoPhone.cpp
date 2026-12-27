#include "app/DemoPhone.h"

#include "ui/Window.h"

#include <windows.h>

#include <cmath>
#include <cstdio>

namespace app {

namespace {

std::string stamp(const char* prefix, const char* ext) {
  SYSTEMTIME t;
  GetLocalTime(&t);
  char buf[64];
  snprintf(buf, sizeof buf, "%s_%04d%02d%02d_%02d%02d%02d%s", prefix, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
           t.wSecond, ext);
  return buf;
}

float rnd(unsigned& seed) {
  seed = static_cast<unsigned>((static_cast<unsigned long long>(seed) * 16807ULL) % 2147483647ULL);
  return static_cast<float>(seed) / 2147483647.f;
}

template <class T, class F>
std::string list(const std::vector<T>& items, F item) {
  std::string out = "[";
  for (size_t i = 0; i < items.size(); ++i) {
    if (i) out += ",";
    out += item(items[i]);
  }
  return out + "]";
}

// capabilities as the phone sends them in welcome (docs/protocol.md).
std::string capsJson(const Caps& c) {
  std::string video = list(c.videoOptions, [](const VideoOptionCap& o) {
    return json::Object()
        .add("width", o.width)
        .add("height", o.height)
        .add("codec", o.codec)
        .raw("fps", list(o.fps, [](int f) { return std::to_string(f); }))
        .str();
  });
  std::string photo = list(c.photoSizes, [](const std::pair<int, int>& s) {
    return json::Object().add("width", s.first).add("height", s.second).str();
  });
  std::string wb = list(c.wbPresets, [](const std::string& w) { return json::quote(w); });
  return json::Object()
      .raw("videoOptions", video)
      .raw("photoSizes", photo)
      .add("isoMin", c.isoMin)
      .add("isoMax", c.isoMax)
      .add("shutterMinNs", c.shutterMinNs)
      .add("shutterMaxNs", c.shutterMaxNs)
      .add("evMin", c.evMin)
      .add("evMax", c.evMax)
      .add("evStep", c.evStep)
      .add("minFocusDiopters", c.minFocusDiopters)
      .add("maxZoom", c.maxZoom)
      .add("wideZoom", c.wideZoom)
      .add("teleZoom", c.teleZoom)
      .add("hasFlash", c.hasFlash)
      .add("hasTorch", c.hasTorch)
      .add("canSwitchCamera", c.canSwitchCamera)
      .add("frontCamera", c.frontCamera)
      .add("canPhotoDuringRecording", c.canPhotoDuringRecording)
      .add("maxVideoPhotoFps", c.maxVideoPhotoFps)
      .add("canManualFocus", c.manualFocus)
      .add("canTapFocus", c.tapFocus)
      .add("canManualExposure", c.manualExposure)
      .add("canManualWB", c.manualWB)
      .add("focusUnit", c.focusPosition ? "position" : "diopters")
      .add("lockFraming", c.lockFraming)
      .raw("wbPresets", wb)
      .add("kelvinMin", c.kelvinMin)
      .add("kelvinMax", c.kelvinMax)
      .add("hasStabilization", c.hasStabilization)
      .add("canFlip", c.canFlip)
      .add("canFrameMode", c.canFrameMode)
      .raw("frameRatios", list(c.frameRatios, [](const std::string& r) { return json::quote(r); }))
      .add("canBeauty", c.canBeauty)
      .add("canFaceShape", c.canFaceShape)
      .str();
}

std::string connState(const char* state, const std::string& ip) {
  return json::Object().add("type", "connState").add("state", state).add("ip", ip).add("message", "").str();
}

}  // namespace

DemoPhone::DemoPhone(std::function<void(const std::string&)> emit) : emit_(std::move(emit)) {
  s_.videoWidth = 3840;
  s_.videoHeight = 2160;
  s_.focusMode = "auto";
}

DemoPhone::~DemoPhone() { ui::App::get().cancelTimers(this); }

void DemoPhone::later(std::string event, double seconds) {
  ui::App::get().setTimer(
      seconds, [this, e = std::move(event)] { emit_(e); }, false, this);
}

void DemoPhone::start() {
  // The demo model already holds the sample capabilities; only the settings are sent.
  later(json::Object().add("type", "settings").raw("settings", s_.toJson()).str());
  micDevices();
  ui::App::get().setTimer(0.25, [this] { status(); }, true, this);
}

Caps DemoPhone::capabilities() const {
  auto c = Caps::sample();
  if (!iphone_) return c;
  // Deliberately different example lenses, not a promise about any iPhone model.
  c.focusPosition = c.canSwitchCamera = c.lockFraming = true;
  c.frontCamera = front_;
  c.canPhotoDuringRecording = false;
  c.maxVideoPhotoFps = 30;
  c.minFocusDiopters = 1;
  c.hasTorch = c.hasFlash = c.manualFocus = c.tapFocus = !front_;
  c.wideZoom = c.teleZoom = 0;
  c.maxZoom = front_ ? 3 : 8;
  c.photoSizes = {{4032, 3024}};
  c.isoMin = 32;
  c.isoMax = front_ ? 1600 : 3200;
  for (auto& option : c.videoOptions) {
    const int limit = option.width >= 3840 ? 30 : 60;
    std::erase_if(option.fps, [limit](int fps) { return fps > limit; });
  }
  return c;
}

static int sourceAngle(const PhoneSettings& s) { return s.rotation < 0 ? 0 : s.rotation; }

// The simulated camera has one landscape stream and no alternative sensor sizes.
static std::pair<int, int> demoSize(const PhoneSettings& s) {
  const int source = sourceAngle(s);
  auto [w,h] = s.codedSize(s.videoWidth, s.videoHeight);
  if (s.frameFit == "fit" || (source - s.outputAngle(source)) % 180 == 0) return {w,h};
  const int a = w == h ? 1 : w * 3 == h * 4 ? 4 : 16;
  const int b = w == h ? 1 : a == 4 ? 3 : 9;
  const int n = std::min(w / a, s.videoHeight / a) / 2 * 2;
  return {n * a, n * b};
}

static std::string previewFormat(const PhoneSettings& s) {
  const bool photo = s.mode == "photo";
  const auto [width, height] = s.codedSize(photo ? 960 : 1280, 720);
  return json::Object().add("type", "previewFormat").add("codec", "h264")
      .add("width", width).add("height", height)
      .add("sourceRotation", sourceAngle(s)).add("rotation", s.outputAngle(sourceAngle(s))).str();
}

std::string DemoPhone::welcome() const {
  return json::Object()
      .add("type", "connected")
      .add("ip", kIp)
      .raw("device", iphone_ ? R"({"model":"iPhone · 演示","manufacturer":"Apple","platform":"iOS","app":"0.2.6"})"
                             : R"({"model":"OXF-AN00","manufacturer":"HUAWEI","android":"10","sdk":29,"app":"0.2.6"})")
      .raw("capabilities", capsJson(capabilities()))
      .raw("settings", s_.toJson())
      .raw("previewFormat", previewFormat(s_))
      .add("recording", recording_)
      .str();
}

void DemoPhone::phones() {
  later(json::Object()
            .add("type", "phones")
            .raw("phones", "[" +
                               json::Object()
                                   .add("ip", kIp)
                                   .add("name", iphone_ ? "iPhone · 演示" : "OXF-AN00")
                                   .add("version", "0.2.6")
                                   .add("online", true)
                                   .add("paired", paired_)
                                   .str() +
                               "]")
            .str());
}

void DemoPhone::micDevices() {
  struct Mic {
    const char* id;
    const char* name;
  };
  const Mic mics[] = {{"demo-usb", "麦克风 (USB Audio Device)"}, {"demo-array", "麦克风阵列 (Realtek(R) Audio)"}};
  const Mic& active = mic_ == "demo-array" ? mics[1] : mics[0];
  std::string devices = "[";
  for (int i = 0; i < 2; ++i) {
    if (i) devices += ",";
    devices += json::Object().add("id", mics[i].id).add("name", mics[i].name).add("isDefault", i == 0).str();
  }
  devices += "]";
  later(json::Object()
            .add("type", "micDevices")
            .raw("devices", devices)
            .add("selected", mic_)
            .add("activeId", active.id)
            .add("activeName", active.name)
            .add("sampleRate", 48000)
            .add("channels", 2)
            .str());
}

std::array<float, 4> DemoPhone::micLevels() {
  double now = ui::nowSeconds();
  if (now >= nextSyllable_) {
    bool pause = rnd(seed_) < 0.12f;
    speech_ = pause ? -52.f - 6.f * rnd(seed_) : -24.f + 15.f * rnd(seed_);
    nextSyllable_ = now + (pause ? 0.35 + 0.5 * rnd(seed_) : 0.09 + 0.14 * rnd(seed_));
  }
  float peak = speech_ + (rnd(seed_) - 0.5f) * 3.f;
  return {peak, peak - 0.8f, peak - 9.f, peak - 9.8f};
}

void DemoPhone::status() {
  if (!connected_) return;
  double now = ui::nowSeconds();
  if (af_ == "scanning" && now >= focusUntil_) af_ = s_.focusMode == "auto" ? "locked" : "focused";
  bool manual = s_.exposureMode == "manual";
  json::Object st;
  st.add("type", "status")
      .add("iso", manual ? s_.iso : 320 + static_cast<int>(40 * std::sin(now)))
      .add("exposureNs", manual ? s_.shutterNs : static_cast<int64_t>(16'666'667))
      .add("frameDurationNs", static_cast<int64_t>(1e9 / s_.fps))
      .add("focusDistance", s_.focusMode == "manual" ? s_.focusDistance : 0.67)
      .add("afState", af_)
      .add("aeState", "converged")
      .add("lens", iphone_ ? (front_ ? "front" : "main") : (s_.zoom < 0.99 ? "wide" : s_.zoom >= 2.99 ? "tele" : "main"))
      .add("zoom", s_.zoom)
      .add("fps", iphone_ ? static_cast<double>(s_.fps) : 30.0)
      .add("sourceRotation", sourceAngle(s_))
      .add("rotation", s_.outputAngle(sourceAngle(s_)))
      .add("recording", recording_);
  if (s_.mode == "video") {
    auto [w, h] = demoSize(s_);
    if (s_.outputAngle(sourceAngle(s_)) % 180) std::swap(w, h);
    st.add("frameInputWidth", s_.videoWidth).add("frameInputHeight", s_.videoHeight)
        .add("recordWidth", w).add("recordHeight", h);
  }
  if (recording_) {
    auto us = static_cast<int64_t>((now - recordStart_) * 1e6);
    st.add("recordUs", us).add("recordBytes", static_cast<int64_t>(us / 1e6 * s_.autoBitrate() / 8)).add("recordFile", recFile_);
  }
  emit_(st.str());
  if (++tick_ % 4 == 0) {
    emit_(json::Object().add("type", "clock").add("rttNs", static_cast<int64_t>(4'000'000)).str());
  }
  if (tick_ % 8 == 0) {
    emit_(json::Object()
              .add("type", "device")
              .add("battery", 45)
              .add("charging", false)
              .add("batteryTempC", iphone_ ? 0.0 : 34.0)
              .add("thermal", 0)
              .add("freeBytes", static_cast<int64_t>(iphone_ ? -1LL : 5'000'000'000LL))
              .add("ip", kIp)
              .str());
  }
}

void DemoPhone::command(const std::string& text) {
  json::Value c = json::Value::parse(text);
  const std::string& cmd = c["cmd"].str();
  if (cmd == "send") {
    handle(c["msg"].dump());
  } else if (cmd == "disconnect") {
    if (!connected_) return;
    connected_ = false;
    recording_ = false;
    later(R"({"type":"disconnected","message":"已断开连接。","byUser":true})");
    later(connState("idle", ""), 0.04);
    phones();
  } else if (cmd == "connect") {
    std::string ip = c["ip"].str(), pin = c["pin"].str();
    later(connState("connecting", ip));
    if (ip != kIp) {
      later(json::Object()
                .add("type", "connectFailed")
                .add("ip", ip)
                .add("message", "连接超时：手机没有回应。请确认手机和电脑连的是同一个 Wi‑Fi。")
                .add("byUser", true)
                .str(),
            0.6);
      later(connState("searching", ""), 0.61);
      return;
    }
    if (!pin.empty() && pin != kPin) {
      later(json::Object()
                .add("type", "needPin")
                .add("ip", ip)
                .add("name", iphone_ ? "iPhone · 演示" : "OXF-AN00")
                .add("code", "auth")
                .add("message", "配对码不正确")
                .add("wrongPin", true)
                .str(),
            0.4);
      later(connState("searching", ""), 0.41);
      return;
    }
    if (pin.empty() && !paired_) {
      later(json::Object()
                .add("type", "needPin")
                .add("ip", ip)
                .add("name", iphone_ ? "iPhone · 演示" : "OXF-AN00")
                .add("code", "pin_required")
                .add("message", "需要输入手机上显示的配对码")
                .add("wrongPin", false)
                .str(),
            0.4);
      later(connState("searching", ""), 0.41);
      return;
    }
    paired_ = true;
    connected_ = true;
    later(welcome(), 0.4);
    later(connState("connected", ip), 0.41);
  } else if (cmd == "forget") {
    paired_ = false;
    phones();
  } else if (cmd == "micDevice") {
    mic_ = c["id"].str();
    micDevices();
  } else if (cmd == "micRefresh") {
    micDevices();
  } else if (cmd == "discover") {
    phones();
  }
}

void DemoPhone::handle(const std::string& message) {
  if (!connected_) {
    later(R"({"type":"error","code":"offline","message":"还没有连接手机。"})");
    return;
  }
  json::Value m = json::Value::parse(message);
  const std::string& type = m["type"].str();
  if (type == "demoProfile") {
    if (recording_) return;
    iphone_ = m["iphone"].b();
    front_ = false;
    s_ = PhoneSettings{};
    s_.videoWidth = iphone_ ? 1920 : 3840;
    s_.videoHeight = iphone_ ? 1080 : 2160;
    s_.focusMode = iphone_ ? "continuous" : "auto";
    s_.photoWidth = iphone_ ? 4032 : 7296;
    s_.photoHeight = iphone_ ? 3024 : 5472;
    af_ = "focused";
    later(welcome());
    phones();
  } else if (type == "switchCamera" && iphone_) {
    if (recording_) return;
    front_ = m["front"].b();
    s_.zoom = 1;
    s_.focusMode = "continuous";
    s_.exposureMode = s_.wbMode = "auto";
    s_.aeLock = s_.awbLock = s_.torch = false;
    s_.photoFlash = "off";
    af_ = "focused";
    later(json::Object().add("type", "settings").raw("settings", s_.toJson())
                          .raw("capabilities", capsJson(capabilities())).str());
  } else if (type == "set") {
    if (recording_ && (m["settings"].has("videoWidth") || m["settings"].has("fps") || m["settings"].has("codec") ||
                       m["settings"].has("frameRatio") || m["settings"].has("frameMode") || m["settings"].has("frameFit") ||
                       m["settings"].has("rotation") || m["settings"].has("stabilization") ||
                       m["settings"].has("mode") || m["settings"].has("bitrate") || m["settings"].has("flip") ||
                       (m["settings"].has("beautyEnabled") && m["settings"]["beautyEnabled"].b() != s_.beautyEnabled))) {
      later(R"({"type":"error","code":"busy","message":"请先停止录像再更改画幅、方向、格式、翻转、防抖或美颜开关"})");
      later(json::Object().add("type", "settings").raw("settings", s_.toJson()).str());
      return;
    }
    const auto before = previewFormat(s_);
    s_.merge(m["settings"]);
    if (before != previewFormat(s_)) later(previewFormat(s_));
    later(json::Object().add("type", "settings").raw("settings", s_.toJson()).str());
  } else if (type == "getSettings") {
    later(json::Object().add("type", "settings").raw("settings", s_.toJson()).str());
  } else if (type == "tapFocus") {
    af_ = "scanning";
    focusUntil_ = ui::nowSeconds() + 0.5;
    if (s_.focusMode == "continuous") {
      s_.focusMode = "auto";
      later(json::Object().add("type", "settings").raw("settings", s_.toJson()).str());
    }
  } else if (type == "resetFocus") {
    af_ = "focused";
    if (s_.focusMode == "auto") {
      s_.focusMode = "continuous";
      later(json::Object().add("type", "settings").raw("settings", s_.toJson()).str());
    }
  } else if (type == "photo") {
    if (iphone_ && (recording_ || (s_.mode == "video" && s_.fps > 30))) {
      later(R"({"type":"error","code":"photo","message":"请停录并切到拍照模式再拍照。"})");
      return;
    }
    if (recording_ && s_.fps >= 60) {
      later(R"({"type":"error","code":"photo","message":"60 帧及以上录像时不能拍照。"})");
      return;
    }
    const bool video = s_.mode == "video";
    int width = video ? s_.videoWidth : s_.photoWidth;
    int height = video ? s_.videoHeight : s_.photoHeight;
    int source = sourceAngle(s_);
    int angle = s_.outputAngle(source);
    auto [ow, oh] = s_.codedSize(width, height);
    if (source % 180) std::swap(width, height);
    if (angle % 180) std::swap(ow, oh);
    const double scale = s_.frameFit == "fill" ? std::min(double(width) / ow, double(height) / oh) : 1.;
    width = static_cast<int>(ow * scale);
    height = static_cast<int>(oh * scale);
    later(json::Object()
              .add("type", "photoTaken")
              .add("file", stamp("IMG", ".jpg"))
              .add("bytes", static_cast<int64_t>(video ? 1'300'000 : 4'800'000))
              .add("frameMode", s_.frameMode).add("frameFit", s_.frameFit).add("frameRatio", s_.frameRatio)
              .add("width", width).add("height", height)
              .str());
  } else if (type == "recordStart") {
    if (s_.mode != "video") {
      later(R"({"type":"error","code":"mode","message":"拍照模式下不能录像，请先切到录像模式。"})");
      return;
    }
    if (recording_) return;
    recording_ = true;
    recordStart_ = ui::nowSeconds();
    recFile_ = stamp("VID", ".mp4");
    later(json::Object()
              .add("type", "recordStarted")
              .add("file", recFile_)
              .add("frameMode", s_.frameMode).add("frameFit", s_.frameFit).add("frameRatio", s_.frameRatio)
              .add("sourceRotation", sourceAngle(s_)).add("rotation", s_.outputAngle(sourceAngle(s_)))
              .add("width", demoSize(s_).first)
              .add("height", demoSize(s_).second)
              .add("fps", s_.fps)
              .add("codec", s_.codec)
              .str());
  } else if (type == "recordStop") {
    if (!recording_) return;
    recording_ = false;
    auto us = static_cast<int64_t>((ui::nowSeconds() - recordStart_) * 1e6);
    later(json::Object()
              .add("type", "recordFinished")
              .add("file", recFile_)
              .add("frameMode", s_.frameMode).add("frameFit", s_.frameFit).add("frameRatio", s_.frameRatio)
              .add("sourceRotation", sourceAngle(s_)).add("rotation", s_.outputAngle(sourceAngle(s_)))
              .add("durationUs", us)
              .add("bytes", static_cast<int64_t>(us / 1e6 * s_.autoBitrate() / 8))
              .add("width", demoSize(s_).first)
              .add("height", demoSize(s_).second)
              .add("fps", s_.fps)
              .add("codec", s_.codec)
              .str());
  }
}

}  // namespace app
