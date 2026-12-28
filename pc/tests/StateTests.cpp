// Local integration tests. All core commands go to a vector, never to a phone.
#include "app/AppModel.h"
#include "app/PromptLayout.h"
#include "app/Transfers.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using json::Object;
using json::Value;
using app::Model;
using app::Transfers;
using app::Take;

namespace {

void check(bool condition, const char* description) {
  if (!condition) throw std::runtime_error(description);
}

void promptTests() {
  auto display = [](std::wstring_view text, float width) {
    std::vector<DWRITE_CLUSTER_METRICS> glyphs;
    for (size_t i = 0; i < text.size();) {
      DWRITE_CLUSTER_METRICS g{};
      g.length = (text[i] >= 0xd800 && text[i] < 0xdc00) ? 2 : 1;
      g.width = 1;
      g.canWrapLineAfter = 1;
      glyphs.push_back(g);
      i += g.length;
    }
    auto result = app::wrapPrompt(text, glyphs, width);
    if (result.empty()) result = text;
    auto recovered = result;
    std::erase(recovered, L'\n');
    check(recovered == text, "soft wrapping changed prompt contents");
    return result;
  };
  check(display(L"大家好。开拍吗？开始吧！", 60) == L"大家好。\n开拍吗？\n开始吧！",
        "short sentences were merged");
  check(display(L"他说：“开始吗？！”真的……好。", 36) == L"他说：“开始吗？！”\n真的……\n好。",
        "quotes or repeated stops left behind");
  check(display(L"放大到1.25倍。比例16:9！版本v0.2.7。", 16) ==
        L"放大到1.25倍。\n比例16:9！\n版本v0.2.7。", "decimal or ratio separated");
  check(display(L"Visit example.com. Ask Dr. Chen! OK?", 25) ==
        L"Visit example.com. \nAsk Dr. Chen! \nOK?", "English sentence breaks");
  check(display(L"看着镜头，慢慢读下去。", 7) == L"看着镜头，\n慢慢读下去。",
        "wrong break inside long sentence");
  check(display(L"看着镜头，慢慢读下去。", 12) == L"看着镜头，慢慢读下去。",
        "unneeded break at comma");
  check(display(L"一二三四五六七八。", 8) == L"一二三四\n五六七八。",
        "unbalanced wrap left one punctuation mark");
  const auto mixed = display(L"用16:9拍摄1.25倍画面。", 7);
  check(mixed.find(L"16:9") != mixed.npos && mixed.find(L"1.25") != mixed.npos,
        "broke numeric token on narrow screen");
  check(display(L"你🎥好！", 1).find(L"🎥") != std::wstring::npos, "split a surrogate pair");
  app::PromptState prompt;
  const std::wstring draft = L"  第一段。第二句！ \r\n\r\n　最后一行。\n";
  prompt.setText(draft);
  check(prompt.joined() == draft && prompt.paragraphs.size() == 2 &&
        prompt.paragraphs[0] == L"第一段。第二句！", "raw draft or manual paragraph break lost");
  std::cout << "PASS prompt sentences, punctuation, balanced lines, clusters and original draft\n";
}

struct Run {
  fs::path data, media;
  Model model{false};
  std::vector<Value> commands;
  std::unique_ptr<Transfers> jobs;
  bool saveAllowed = true;
  explicit Run(const fs::path& folder) : data(folder / "data"), media(folder / "media") {
    fs::create_directories(data);
    fs::create_directories(media);
    jobs = std::make_unique<Transfers>(model, media.wstring(), data.wstring(), [this](const std::string& command) {
      commands.push_back(Value::parse(command));
    }, nullptr, 0);
    jobs->onSaveTimeline = [this] { return saveAllowed; };
    jobs->resume();
  }

  void event(const std::string& text) {
    auto ev = Value::parse(text);
    check(ev.isObject(), "invalid fixture");
    model.onPhoneEvent(ev);
    jobs->onEvent(ev);
  }
  void connect(const std::string& id, int session) {
    event(Object().add("type", "connected").add("sourceId", id).add("connectionId", session).str());
  }
  void start(const std::string& name) {
    event(Object().add("type", "recordStarted").add("file", name).str());
  }
  void finish(const std::string& name, int64_t size) {
    event(Object().add("type", "recordFinished").add("file", name).add("durationUs", 3000000).add("bytes", size).str());
  }
  int count(const std::string& name) const {
    return static_cast<int>(std::count_if(commands.begin(), commands.end(),
        [&](const Value& v) { return v["cmd"].str() == name; }));
  }
  void download(const fs::path& source, bool corrupt = false) {
    auto it = std::find_if(commands.rbegin(), commands.rend(), [](const Value& v) { return v["cmd"].str() == "download"; });
    check(it != commands.rend(), "missing download request");
    fs::path temp = (*it)["dest"].wstr();
    check(temp.parent_path() == media / ".work", "download must stay under .work");
    if (corrupt) std::ofstream(temp, std::ios::binary) << "bad";
    else fs::copy_file(source, temp);
    event(Object().add("type", "download").add("state", "done").add("file", (*it)["file"].str())
          .add("path", ui::narrow(temp.wstring())).add("bytes", static_cast<int64_t>(fs::file_size(temp))).str());
  }
};

void framingTests() {
  Model m(false);
  std::vector<Value> msgs;
  m.send = [&](const std::string& data) { msgs.emplace_back(Value::parse(data)); };
  auto event = [&](const char* data) { m.onPhoneEvent(Value::parse(data)); };
  event(R"({"type":"connected","capabilities":{"canFrameMode":true,"frameRatios":["1:1","4:3","3:4"],"lockFraming":true},"settings":{"frameRatio":"3:4","frameFit":"fit","zoom":1.01},"previewFormat":{"width":960,"height":720,"rotation":90,"sourceRotation":0}})");
  check(m.caps.canFrameMode && m.caps.frameRatios.size() == 3 && m.caps.lockFraming, "ratio capabilities");
  check(m.settings.frameMode == "portrait" && m.status.rotation == 90 && m.status.sourceRotation == 0,
        "preview orientation from welcome");
  check(m.settings.codedSize(1920,1080) == std::pair(1440,1080) &&
        m.settings.codedSize(3840,2160) == std::pair(2880,2160), "coded 3:4 sizes");
  check(!m.settings.containsImage({.1f,.5f},0) && m.settings.containsImage({.5f,.1f},0), "portrait letterbox");
  event(R"({"type":"status","sourceRotation":0,"rotation":90,"frameInputWidth":3648,"frameInputHeight":2736,"sampleWidth":3648,"sampleHeight":2736,"recordWidth":2160,"recordHeight":2880,"imageWidth":2160,"imageHeight":1620})");
  check(m.status.hasSize() && m.status.recordHeight == 2880 && m.status.recordWidth == 2160 &&
        m.status.imageHeight == 1620 && m.status.sampleHeight == 2736, "display size and active image");
  check(!m.settings.containsImage({.24f,.5f},0) &&
        m.settings.containsImage({.24f,.5f},0,m.status.frameInputWidth,m.status.frameInputHeight), "use actual input for bars");
  m.hasFocusPoint = true;
  m.setMany({{"frameMode",R"("landscape")"}, {"frameRatio", R"("1:1")"}, {"rotation","-1"}, {"zoom","1.02"}});
  auto settings = Value::parse(m.settings.toJson());
  check(!m.status.hasSize() && !m.hasFocusPoint && settings["zoom"].num() == 1.02 && settings["frameRatio"].str() == "1:1" &&
        m.settings.codedSize(1920,1080) == std::pair(1080,1080), "zoom and square");
  check(msgs.size() == 1 && msgs[0]["settings"]["frameRatio"].str() == "1:1", "atomic framing request");
  event(R"({"type":"previewFormat","width":720,"height":720,"rotation":0,"sourceRotation":90})");
  check(m.status.rotation == 0 && m.status.sourceRotation == 90 && m.previewWidth == 720, "live format refresh");
  event(R"({"type":"settings","settings":{"zoom":1.02,"frameMode":"landscape","frameRatio":"1:1"}})");
  event(R"({"type":"settings","settings":{"zoom":1.03}})");
  check(m.settings.zoom == 1.03, "phone-side nudge right after PC acknowledgement");
  check(!m.settings.containsImage({.1f,.5f},90) && !m.settings.containsImage({.5f,.1f},0) &&
        m.settings.containsImage({.5f,.5f},90), "bars along either axis");
  m.setMany({{"frameMode", R"("portrait")"}, {"frameRatio", R"("3:4")"}});
  event(R"({"type":"error","code":"format"})");
  event(R"({"type":"settings","settings":{"frameMode":"landscape","frameRatio":"1:1"}})");
  check(m.settings.frameRatio == "1:1" && m.settings.frameMode == "landscape", "format rollback");
  event(R"({"type":"connected","capabilities":{"canFlip":true},"settings":{"rotation":270}})");
  check(!m.caps.canFrameMode && m.caps.frameRatios.empty() && m.settings.frameRatio == "native" &&
        m.settings.frameMode == "auto" && m.settings.rotation == 270, "legacy phone");
  std::cout << "PASS  ratios, black margins, exact zoom, preview rotation and old phone reconnect\n";
}

void beautyTests() {
  Model m(false);
  std::vector<Value> messages;
  m.send = [&](const std::string& message) { messages.push_back(Value::parse(message)); };
  auto event = [&](const char* payload) { m.onPhoneEvent(Value::parse(payload)); };
  event(R"({"type":"connected","capabilities":{"canBeauty":true},"settings":{"beautySmooth":-1,"beautyBright":123}})");
  check(m.caps.canBeauty && !m.settings.beautyEnabled && m.settings.beautyAvailable(), "beauty handshake");
  check(m.settings.beautySmooth == 0 && m.settings.beautyBright == 100, "clamp incoming beauty settings");
  m.setMany({{"beautyEnabled", "true"}, {"beautySmooth", "38"}, {"beautyBright", "20"}, {"beautyRosy", "12"}});
  m.set("beautyBright", "41");
  m.startRecording();
  check(messages.size() == 3 && messages[0]["settings"]["beautyEnabled"].b() &&
        messages[1]["type"].str() == "set" && messages[1]["settings"]["beautyBright"].i() == 41 &&
        messages[2]["type"].str() == "recordStart", "last slider update must precede recordStart");
  event(R"({"type":"error","code":"beauty"})");
  event(R"({"type":"settings","settings":{"beautyEnabled":false}})");
  check(!m.settings.beautyEnabled, "respect the camera fallback immediately");
  m.set("beautyEnabled", "true");
  event(R"({"type":"error","code":"busy"})");
  event(R"({"type":"settings","settings":{"beautyEnabled":false}})");
  check(!m.settings.beautyEnabled, "reject a toggle during recording");
  event(R"({"type":"settings","settings":{"fps":120}})");
  check(!m.settings.beautyAvailable(), "high speed mode should bypass beauty");
  event(R"({"type":"settings","settings":{"fps":30,"mode":"photo"}})");
  check(!m.settings.beautyAvailable(), "still image mode should bypass beauty");
  event(R"({"type":"connected","capabilities":{},"settings":{}})");
  check(!m.caps.canBeauty && !m.settings.beautyEnabled && m.settings.beautyBright == 20,
        "old phones cannot inherit capabilities or strength from the previous connection");
  event(R"({"type":"connected","capabilities":{"canBeauty":true,"canFaceShape":true},"settings":{"beautySlim":105,"beautyEyes":-40,"beautyNose":41,"beautyChin":-180}})");
  check(m.caps.canFaceShape && m.settings.shapeAdjusted() && m.settings.beautySlim == 100 &&
        m.settings.beautyEyes == 0 && m.settings.beautyNose == 41 && m.settings.beautyChin == -100,
        "face shape limits and signed chin");
  event(R"({"type":"status","faceStatus":"tracking","faceInferenceMs":7})");
  check(m.status.faceStatus == "tracking" && m.status.faceInferenceMs == 7, "phone face tracking status");
  messages.clear();
  m.setMany({{"beautyEnabled", "true"}, {"beautyEyes", "52"}, {"beautyChin", "-35"}});
  m.set("beautyNose", "63");
  m.startRecording();
  const auto settings = Value::parse(m.settings.toJson());
  check(settings["beautyEyes"].i() == 52 && settings["beautyChin"].i() == -35 &&
        settings["beautySmooth"].i() == 38 && settings["beautyNose"].i() == 63 && settings["beautySlim"].i() == 100,
        "independent skin and face shape values");
  check(messages.size() == 3 && messages[0]["settings"]["beautyChin"].i() == -35 &&
        messages[1]["settings"]["beautyNose"].i() == 63 && messages[2]["type"].str() == "recordStart",
        "send face edits before recording");
  event(R"({"type":"connected","capabilities":{"canBeauty":true},"settings":{"beautySmooth":36}})");
  check(m.caps.canBeauty && !m.caps.canFaceShape && !m.settings.shapeAdjusted() && m.status.faceStatus == "off" &&
        m.settings.beautySmooth == 36, "reconnect to phone supporting skin only");
  event(R"({"type":"connected","sourceId":"test-ios","device":{"manufacturer":"Apple","model":"iPhone-135ACE","app":"0.2.4"},"capabilities":{"canManualFocus":false,"canTapFocus":false,"canManualExposure":false,"canManualWB":false,"hasTorch":true,"hasFlash":false,"focusUnit":"position","lockFraming":true,"canFlip":true,"canBeauty":true,"canFaceShape":true},"settings":{"beautyChin":-32,"focusDistance":0.7}})");
  check(m.caps.focusPosition && !m.caps.manualFocus && !m.caps.tapFocus && !m.caps.manualExposure &&
        !m.caps.manualWB && m.caps.hasTorch && !m.caps.hasFlash && m.caps.lockFraming &&
        m.caps.canFaceShape && m.settings.beautyChin == -32 && m.device.manufacturer == "Apple",
        "negotiate iOS lens capabilities");
  event(R"({"type":"settings","settings":{"focusDistance":0.45,"iso":200},"capabilities":{"videoOptions":[{"width":1920,"height":1080,"codec":"h264","fps":[30]}],"focusUnit":"position","canSwitchCamera":true,"canPhotoDuringRecording":false,"maxVideoPhotoFps":30,"isoMax":1600,"hasTorch":false,"canManualFocus":true}})");
  check(m.caps.focusPosition && m.caps.manualFocus && !m.caps.hasTorch && m.caps.isoMax == 1600 &&
        m.settings.focusDistance > 0.44 && m.settings.focusDistance < 0.46, "updated controls after lens switch");
  messages.clear();
  m.switchCamera(false);
  m.switchCamera(true);
  check(messages.size() == 1 && messages[0]["type"].str() == "switchCamera" && messages[0]["front"].b(),
        "request iPhone front camera");
  m.settings.fps = 60;
  check(!m.canPhoto(), "iOS high-rate video photo gate");
  m.settings.mode = "photo";
  check(m.canPhoto(), "native iOS photo mode");
  m.settings.mode = "video";
  m.settings.fps = 30;
  m.status.recording = true;
  check(!m.canPhoto(), "iOS recording photo gate");
  m.status.recording = false;
  check(m.canPhoto(), "iOS video standby still");
  event(R"({"type":"connected","capabilities":{"hasFlash":true,"minFocusDiopters":10},"settings":{}})");
  check(!m.caps.focusPosition && m.caps.manualFocus && m.caps.tapFocus && m.caps.manualExposure &&
        m.caps.manualWB && m.caps.hasTorch && !m.caps.lockFraming && !m.caps.canSwitchCamera && m.caps.canPhotoDuringRecording &&
        m.caps.maxVideoPhotoFps == 0 && !m.settings.shapeAdjusted(),
        "Android controls restored after iPhone");
  std::cout << "PASS  skin, independent facial controls, recording order, fallback and reconnect\n";
}

void transferTests(const fs::path& dir, const fs::path& sample) {
  const int64_t size = static_cast<int64_t>(fs::file_size(sample));
  const std::string name = "VID_test.mp4";
  {
    Run r(dir / "success");
    r.connect("phone-a", 8);
    r.jobs->startAudio();
    auto id = r.commands.back()["id"].str();
    check(!id.empty(), "microphone command missing");
    r.event(Object().add("type", "audioRecorded").add("id", id).add("frames", 0).str());
    r.start(name);
    r.start(name);
    check(r.model.recording() && r.model.takes.size() == 1, "duplicate start");
    r.model.takes[0].markers.push_back({0.4, L"现场标记"});
    r.finish(name, size);
    check(!r.model.recording() && r.count("download") == 1, "finish should download once");
    r.download(sample);
    check(r.count("deleteFile") == 2, "only a valid local video permits cleanup of the two remote files");
    check(r.commands.back()["connectionId"].i64() == 8, "wrong cleanup session");
    check(r.model.takes[0].path == (r.media / name).wstring(), "recording didn't reach the timeline");
    check(r.model.undo() && r.model.takes.empty(), "new recording not undoable");
    check(r.model.redo() && !r.model.takes[0].path.empty() && !r.model.takes[0].live &&
          r.model.takes[0].markers.size() == 1, "redo lost the completed file or marker");
    r.event(R"({"type":"deleted","file":"VID_test.json","ok":true})");
    r.event(R"({"type":"deleted","file":"VID_test.mp4","ok":true})");
    check(fs::file_size(r.media / name) == static_cast<uintmax_t>(size), "local output lost");
  }
  {
    Run r(dir / "corrupt");
    r.connect("phone-a", 1);
    r.start(name);
    r.finish(name, 3);
    r.download(sample, true);
    check(r.count("deleteFile") == 0 && !fs::exists(r.media / name), "invalid MP4 permitted cleanup");
  }
  {
    Run r(dir / "short");
    r.connect("phone-a", 1);
    r.start(name);
    r.finish(name, size + 1);
    r.download(sample);
    check(r.count("deleteFile") == 0 && !fs::exists(r.media / name), "truncated download permitted cleanup");
  }
  {
    Run r(dir / "resume");
    r.connect("phone-a", 1);
    r.start(name);
    r.event(R"({"type":"disconnected"})");
    check(!r.model.recording() && !r.model.takes[0].live, "disconnected take remained live");
    r.event(R"({"type":"connected","sourceId":"phone-a","connectionId":2,"recording":true,"recordFile":"VID_test.mp4"})");
    check(r.model.takes[0].live && !r.count("download"), "same recording did not resume");
    r.finish(name, size);
    r.saveAllowed = false;
    r.download(sample);
    check(fs::exists(r.media / name) && !r.count("deleteFile"), "cleanup without saving timeline");
  }
  {
    Run r(dir / "resume");
    r.connect("phone-b", 3);
    r.event(R"({"type":"phoneFiles","connectionId":2,"files":[{"name":"old.mp4","size":12}]})");
    check(!r.count("download") && !r.count("deleteFile"), "replayed work on the wrong phone");
    r.connect("phone-a", 4);
    check(r.count("deleteFile") == 2 && r.commands.back()["connectionId"].i64() == 4, "original job did not resume");
  }
  {
    std::ofstream(dir / "resume" / "media" / name, std::ios::binary | std::ios::trunc) << "modified";
    Run r(dir / "resume");
    r.connect("phone-a", 5);
    check(!r.count("deleteFile"), "changed output permitted cleanup");
    Take pending;
    pending.file = name;
    pending.sourceId = "phone-a";
    r.model.takes.push_back(pending);  // the last successful timeline save predates this transfer
    r.jobs->retry(name);
    check(r.count("download") == 1 && !r.count("deleteFile"), "retry did not request a new copy");
    r.download(sample);
    check(r.count("deleteFile") == 2 && fs::file_size(r.media / name) == 8,
          "retry overwrote the modified copy or failed to finish");
    check(!r.model.takes.empty() && fs::file_size(r.model.takes.front().path) == static_cast<uintmax_t>(size),
          "retry did not attach the new copy");
  }
  std::cout << "PASS transfers, microphone failure, interruption, ownership and cleanup guards\n";
}

void editTests() {
  Model m(false);
  auto info = std::make_shared<media::MediaInfo>();
  info->duration = 0.26;
  info->frames = {0, .018, .047, .103, .154, .203};
  info->ok = true;
  Take t;
  t.info = info;
  t.length = t.srcLength = info->duration;
  t.markers = {{0, L"开头"}, {.103, L"切点"}, {.203, L"末帧"}};
  m.takes = {t};
  m.selectedTake = 0;
  m.playhead = .104;
  m.edited();
  check(!m.canSplit(0) && !m.canSplit(.26), "cut on outer boundary");
  m.beginEdit();
  check(m.split(m.playhead), "split VFR");
  m.commitEdit();
  check(m.takes[0].markers.size() == 1 && m.takes[1].markers.size() == 2, "incorrect marker partition");
  check(m.takeAt(.103) == 1 && m.takeAt(.26) == 1, "join or end indexed incorrectly");
  check(m.undo() && m.takes.size() == 1 && m.playhead == .104 && m.selectedTake == 0, "incomplete undo");
  check(m.redo() && m.takes.size() == 2 && m.selectedTake == 1, "incomplete redo");
  m.beginEdit();
  check(m.trim(1, .26, .26) && std::abs(m.takes[1].length - .057) < 1e-6, "one-frame clamping");
  m.cancelEdit(true);
  check(std::abs(m.timelineLength() - .26) < 1e-7 && m.takes[1].markers.size() == 2, "cancelled trim persisted");
  check(m.moveTake(1, 0) && m.takes[0].markers.size() == 2 && m.takes[0].start == 0, "lost markers while reordering");
  std::cout << "PASS variable frame rate, cut, trim cancellation, markers, reorder, undo and redo\n";
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 3) return 2;  // sample MP4 and a new, empty test directory
  try {
    const fs::path dir = fs::absolute(argv[2]);
    check(fs::create_directories(dir), "use a new test directory");
    promptTests();
    editTests();
    beautyTests();
    framingTests();
    transferTests(dir, fs::absolute(argv[1]));
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAILED " << error.what() << '\n';
    return 1;
  }
}
