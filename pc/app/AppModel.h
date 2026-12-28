// State shown by the panels: the phone's capabilities, settings and status (from its events),
// the connection, files, timeline and teleprompter. With --demo the "phone" is simulated by
// DemoPhone and the lists start with sample data (used by the UI test scripts).
#pragma once

#include "app/Json.h"
#include "media/MediaInfo.h"
#include "media/Exporter.h"
#include "ui/Base.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace app {

struct Marker {
  double srcTime = 0;  // seconds in this instance of the source, independent of timeline order
  std::wstring text;
};

using media::AudioSource;

// A part of a video on the timeline. Takes lie one after another (Model::layout); a recording
// starts as one take of its whole file, editing cuts it into parts.
struct Take {
  double start = 0;      // seconds on the timeline
  double length = 0;     // seconds on the timeline
  double in = 0;         // where the part starts in its file (seconds from the file's first frame)
  double srcLength = 0;  // the whole file (0: not known yet)
  int number = 1;        // shown as 第 N 段 (its place on the timeline)
  bool live = false;     // still recording
  std::string file;      // name on the phone
  std::string sourceId;  // originating phone installation, empty for local imports and old projects
  std::wstring path;     // the video on the PC, once it is there
  std::shared_ptr<const media::MediaInfo> info;  // its frames and format, once read
  std::vector<float> pcWave, phoneWave;  // live/demo only. Edited files share MediaInfo's waves.
  std::vector<Marker> markers;
  AudioSource audio = AudioSource::Main;
  int volume = 100;  // percent, applied only to this take's selected track
  std::wstring error;
  double out() const { return in + length; }
  const std::vector<float>& wave(bool phone) const {
    if (info) return phone ? info->phoneWave : info->pcWave;
    return phone ? phoneWave : pcWave;
  }
  bool hasPhoneAudio() const { return info ? info->phoneAudio >= 0 : !phoneWave.empty(); }
  bool contains(const Marker& m) const { return m.srcTime >= in && m.srcTime < out(); }
};

enum class FileKind { Video, Photo };
bool supportedMedia(const std::wstring& path, FileKind* kind = nullptr);
enum class FileState { Recording, OnPhone, Transferring, Aligning, Merged, Saved, Failed };

struct FileItem {
  std::wstring name;
  std::wstring meta;
  FileKind kind = FileKind::Video;
  FileState state = FileState::Saved;
  float progress = 0;  // 0..1 for Transferring / Aligning
  int take = -1;       // index into Model::takes while recording
  bool simulated = false;  // demo: transfer and merge are simulated
  std::string phoneFile;
  std::string job;    // the transfer it belongs to (Transfers), if any
  std::wstring path;  // the file on the PC, once it is there
  std::wstring note;  // shown instead of the usual state text (errors, "等待连接手机")
  bool projectSource = false;  // referenced by the timeline, outside the recording folder
};

struct PromptState {
  std::vector<std::wstring> paragraphs;
  std::wstring originalText;
  std::vector<std::vector<uint8_t>> wordInteriors;
  unsigned revision = 0;
  float fontSize = 21;
  double progress = 0;  // shared position in the text, independent of wrapping
  bool playing = false;
  float speed = 0.45f;  // slider position 0..1
  bool autoStart = true;
  bool overlay = false;
  float overlayY = 0;  // fraction of the free vertical travel inside the live monitor
  bool overlayVisible = false;  // only the visible overlay advances the clock when mirrored
  bool poppedOut = false;
  bool editing = false;
  double lastTick = 0;
  void toggleScroll();
  float charsPerSecond() const;  // reading speed for the slider position
  std::wstring speedText() const;
  std::wstring joined() const;
  void setText(const std::wstring& text);
};

struct VideoOptionCap {
  int width = 0, height = 0;
  std::string codec;
  std::vector<int> fps;
};

// What the phone supports (welcome.capabilities).
struct Caps {
  std::vector<VideoOptionCap> videoOptions;
  std::vector<std::pair<int, int>> photoSizes;
  int isoMin = 50, isoMax = 6400;
  int64_t shutterMinNs = 100'000, shutterMaxNs = 500'000'000;
  int evMin = -4, evMax = 4;
  double evStep = 0.5;
  double minFocusDiopters = 10;
  double maxZoom = 10;
  double wideZoom = 0;  // 0 = no ultra-wide lens
  double teleZoom = 0;  // 0 = no telephoto lens
  bool hasFlash = false, hasTorch = false;
  // Missing flags on 0.2.x Android devices retain their original controls.
  bool manualFocus = true, tapFocus = true, manualExposure = true, manualWB = true;
  bool focusPosition = false;  // 0 (near) to 1 (far), no calibrated distance on iPhone
  bool lockFraming = false;
  bool canFrameMode = false;
  std::vector<std::string> frameRatios;
  bool canSwitchCamera = false, frontCamera = false;
  bool canPhotoDuringRecording = true;
  int maxVideoPhotoFps = 0;  // No further photo restriction in video mode unless advertised.
  std::vector<std::string> wbPresets;
  int kelvinMin = 2500, kelvinMax = 10000;
  bool hasStabilization = false;
  bool canFlip = false;  // the phone app can mirror the picture (0.2.1 and later)
  bool canFaceShape = false;  // offline face mesh (phone 0.2.4 and later)
  bool canBeauty = false;  // the phone processes both video outputs (0.2.3 and later)
  bool valid = false;

  void fromJson(const json::Value& v);
  static Caps sample();  // what the HONOR V30 reported (docs/step1-camera-capabilities.md)
  std::vector<std::pair<int, int>> videoSizes() const;  // smallest first
  std::vector<std::string> codecs(int w, int h) const;
  std::vector<int> fps(int w, int h, const std::string& codec) const;
};

// The phone's settings (docs/protocol.md "设置").
struct PhoneSettings {
  std::string mode = "video";
  double zoom = 1;
  std::string focusMode = "continuous";
  double focusDistance = 0;  // Diopters or a normalized lens position, per Caps.
  std::string exposureMode = "auto";
  int evIndex = 0;
  bool aeLock = false;
  int iso = 400;
  int64_t shutterNs = 16'666'667;
  std::string wbMode = "auto";
  int wbKelvin = 5000;
  bool awbLock = false;
  bool torch = false;
  std::string photoFlash = "off";
  int videoWidth = 1920, videoHeight = 1080, fps = 30;
  std::string codec = "h264";
  int bitrate = 0;  // 0 = automatic
  bool stabilization = false;
  int photoWidth = 7296, photoHeight = 5472;
  int rotation = -1;  // source correction, -1 = gravity
  std::string frameMode = "auto", frameFit = "fill", frameRatio = "native";
  std::pair<int, int> codedSize(int w, int h) const;
  int outputAngle(int source) const {
    return frameMode == "landscape" ? 0 : frameMode == "portrait" ? 90 : source;
  }
  // Input coordinates are normalized in the unrotated preview, as sent to the phone.
  bool containsImage(ui::Point at, int source, int inputW = 0, int inputH = 0) const;
  std::string flip = "none";  // mirrored by the phone (preview, videos, photos): none / horizontal / vertical
  bool beautyEnabled = false;
  int beautySmooth = 38, beautyBright = 20, beautyRosy = 12;
  int beautySlim = 0, beautyEyes = 0, beautyNose = 0, beautyChin = 0;
  bool shapeAdjusted() const { return beautySlim || beautyEyes || beautyNose || beautyChin; }
  bool beautyAvailable() const { return mode == "video" && fps < 120; }

  void merge(const json::Value& v);
  std::string toJson() const;
  int autoBitrate() const;  // what the phone uses when bitrate is 0
  std::wstring formatText() const;  // "1080p 30 帧 · H.264"
};

struct PhoneStatus {
  int iso = 0;
  int64_t exposureNs = 0;
  double focusDistance = 0;
  std::string afState, aeState;
  std::string lens = "main";  // wide / main / tele
  double zoom = 1;
  double fps = 0;
  std::string faceStatus = "off";
  int faceInferenceMs = 0;
  int rotation = 0, sourceRotation = -1;
  // Input uses sensor axes. The other sizes use the displayed MP4 orientation.
  int frameInputWidth = 0, frameInputHeight = 0, recordWidth = 0, recordHeight = 0;
  int sampleWidth = 0, sampleHeight = 0, imageWidth = 0, imageHeight = 0;
  void clearSizes();
  bool hasSize() const { return recordWidth > 0 && recordHeight > 0; }
  bool recording = false;
  int64_t recordUs = 0, recordBytes = 0;
  std::string recordFile;
  void merge(const json::Value& v);
};

struct DeviceInfo {
  std::string model, manufacturer, app, ip;
  int battery = -1;
  bool charging = false;
  double tempC = 0;
  int thermal = 0;
  int64_t freeBytes = -1;
};

struct FoundPhone {
  std::string ip, name, version;
  bool online = false, paired = false;
};

enum class ConnState { Searching, Connecting, Connected, Idle };

// Friendly name of a phone model: "OXF-AN00" -> "荣耀 V30".
std::wstring phoneName(const std::string& model);

class Model {
 public:
  explicit Model(bool demo);
  ~Model();
  Model(const Model&) = delete;
  Model& operator=(const Model&) = delete;
  const bool demo;
  bool offline = false;

  // ---- connection
  ConnState conn = ConnState::Searching;
  std::string connIp;
  std::wstring connMessage;
  std::wstring cameraError;
  std::string sourceId;
  std::vector<FoundPhone> phones;
  DeviceInfo device;
  double rttMs = -1;
  bool connected() const { return conn == ConnState::Connected; }
  bool cameraReady() const { return connected() && cameraError.empty(); }
  std::wstring deviceName() const { return phoneName(device.model); }

  // ---- phone state
  Caps caps;
  PhoneSettings settings;
  PhoneStatus status;
  int previewWidth = 1280, previewHeight = 720, previewRotation = 0;

  // ---- phone commands; MainWindow connects `send` to the core (or to the demo phone)
  std::function<void(const std::string& message)> send;
  // Changes one setting (value as JSON text). Applied here at once; sent coalesced, at most
  // about 12 times a second, so dragging a slider does not flood the phone.
  void set(const std::string& key, const std::string& valueJson);
  void setMany(const std::vector<std::pair<std::string, std::string>>& values);
  void selectDemoPhone(bool iphone);
  void switchCamera(bool front);
  void tapFocus(ui::Point unrotated);
  void resetFocus();
  void photo();
  void startRecording();
  void stopRecording();
  void requestKeyframe();

  // ---- events from the phone; returns true when the file list changed
  bool onPhoneEvent(const json::Value& ev);

  // ---- UI state
  bool grid = true;
  bool hasFocusPoint = false;
  ui::Point focusPoint{0.5f, 0.5f};  // in the encoded (unrotated) picture, 0..1
  double focusAt = 0;
  int previewMode = 0;  // 0 live view, 1 timeline playback
  bool playing = false;
  float playSpeed = 1.f;
  double photoFlashAt = -10;
  bool recording() const { return status.recording; }
  bool canPhoto() const {
    if (!cameraReady() || (recording() && (!caps.canPhotoDuringRecording || settings.fps >= 60))) return false;
    return settings.mode == "photo" || caps.maxVideoPhotoFps <= 0 || settings.fps <= caps.maxVideoPhotoFps;
  }
  // Length of the running recording; between status events (4 a second) it runs on locally.
  double recordSeconds() const;

  PromptState prompt;
  bool showPromptOverlay() const {
    return prompt.overlay && previewMode == 0 && !offline && cameraReady() && settings.mode == "video" &&
           !prompt.editing && !prompt.paragraphs.empty();
  }
  std::vector<FileItem> files;
  std::vector<std::wstring> mediaPaths;  // explicit project imports, independent of timeline cuts
  int selectedFile = 0;
  std::vector<Take> takes;
  double playhead = 0;
  double timelineLength() const;

  // ---- editing (step 5). Every change keeps the takes one after another and bumps editVersion.
  int selectedTake = -1;
  int editVersion = 0;
  void layout();  // starts and numbers from the order; call after changing takes
  int takeAt(double t) const;  // the take under t (the last one at the very end), -1: none
  // Frame boundaries of a take's file (from its info; without it, 30 a second).
  double frameStart(const Take& t, double src) const;  // start of the frame shown at src
  double nearestBoundary(const Take& t, double src) const;
  double frameDuration(const Take& t, double src) const;
  double framePosition(double t) const;  // timeline time snapped to displayed frame, or end
  bool canSplit(double t) const;
  // Update pending takes, including those currently hidden by undo or deletion.
  void attachRecording(const std::string& file, const std::wstring& path, double seconds, const std::string& source);
  // Edits; false when there is nothing to do. For undo: beginEdit() before, then commitEdit()
  // when something changed or cancelEdit() when not.
  void beginEdit();
  void commitEdit();
  void cancelEdit(bool restore = false);
  bool undo();
  bool redo();
  bool canUndo() const { return !undo_.empty(); }
  bool canRedo() const { return !redo_.empty(); }
  bool split(double t);  // at the start of the frame shown at t
  bool removeTake(int i);
  bool trim(int i, double in, double out);  // file seconds, snapped to frames; one frame at least
  bool moveTake(int from, int to);          // to: index in the list without it
  void edited();                            // after a change: layout, version
  // Every 100 ms: grows the live take (with the PC microphone level), advances simulated
  // transfers. micPeakDb: current microphone peak, or null.
  void tick(const float* micPeakDb);
  bool busy() const;

  std::wstring saveFolder;

 private:
  void flush();
  void loadSample();
  void advanceTransfers(double dt);

  struct EditState {
    std::vector<Take> takes;
    int selected;
    double playhead;
    std::vector<std::wstring> mediaPaths;
  };
  void restoreEdit(EditState state);
  std::vector<EditState> undo_, redo_;
  std::unique_ptr<EditState> before_;
  std::map<std::string, std::string> pending_;
  std::map<std::string, double> localChangeAt_;
  double lastSend_ = 0;
  int flushTimer_ = 0;
  double lastTick_ = 0;
  double recordUsAt_ = 0;    // nowSeconds() when status.recordUs arrived
  double lastTakeEnd_ = -1;  // nowSeconds() when the previous take ended
  unsigned seed_ = 7;
};

std::wstring clockText(double seconds, bool hundredths = false);  // 01:12 or 01:12.40
std::vector<float> sampleWave(size_t count, float scale, unsigned& seed);
std::wstring sizeText(int64_t bytes);                               // "5.0 GB", "85 MB"

}  // namespace app
