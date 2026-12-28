// Plays the timeline (step 5): the clips' pictures one after another, decoded by the graphics card
// (D3D11VA, then the video processor scales and converts to BGRA textures the UI draws), and their
// main sound through the default speakers (WASAPI), which also gives the clock. Paused, seek()
// shows exactly the frame at a time (frame-exact editing).
#pragma once
#include "media/ScrubCache.h"

#include <d2d1_3.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct AVBufferRef;
struct AVCodecContext;
struct AVFormatContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace media {

using Microsoft::WRL::ComPtr;

struct PlayClip {
  std::wstring path;
  double in = 0, out = 0;  // seconds from the file's first frame (frame boundaries)
  std::shared_ptr<const std::vector<double>> frames;  // frame start times of the file (MediaInfo)
  std::shared_ptr<const std::vector<uint8_t>> keys;
  int rotation = 0;        // clockwise degrees to show it upright
  int sound = -1;          // stream index of the main sound, -1: none
  float gain = 1;
  double videoStart = 0;   // seconds of the file's first frame
  int64_t firstPts = 0;    // its timestamp in the video stream's time base
};

struct PlayFrame {
  int width = 0, height = 0;  // of the texture
  int rotation = 0;
  double time = 0;            // timeline seconds where this frame starts
  unsigned generation = 0;    // changes when the textures are recreated
};

class Player {
 public:
  Player(ID3D11Device* device, ID2D1Multithread* lock, std::function<void()> onFrame);
  ~Player();
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  // The timeline changed: playback pauses, the position stays (within the new length).
  void setClips(std::vector<PlayClip> clips, double position);
  void seek(double t, bool scrub = false);
  void enableScrubCache(bool enabled, double position) { cache_.enable(enabled, position); }
  void play(double speed);   // 0.5, 1, 2 (the sound is played faster or slower with it)
  void pause();
  bool playing();
  double position();         // timeline seconds; runs on while playing
  double length();
  // The frame for the current position (null until one is decoded). The texture is not
  // reused before the next acquire().
  ComPtr<ID3D11Texture2D> acquire(PlayFrame* info);
  bool showingProxy() const { return paintedPreview_.Get() != nullptr; }  // UI thread
  bool soundWorks() const { return soundOk_; }
  std::array<float, 4> takePeaks();  // stereo signal before the PC's volume control

 private:
  static constexpr int kSlots = 6;
  struct Slot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11VideoProcessorOutputView> view;
    double t = 0, end = 0;
    int rotation = 0, width = 0, height = 0;
    uint64_t epoch = 0;
    bool ready = false;
  };
  // Only the video thread writes cache entries. An aliasing weak_ptr ties a
  // picture to the probed source, even after a split, reorder or relink.
  struct ScrubEntry {
    Slot image;
    std::weak_ptr<const std::vector<double>> source;
    int index = -1;
    uint64_t used = 0;
  };

  // Video thread.
  void videoLoop();
  bool openClip(const PlayClip& clip);
  void closeClip();
  bool seekClip(double srcTime);
  int decodeNext();  // 1 frame in frame_, 0 end of file, -1 error
  bool output(Slot& slot, AVFrame* f, bool forScrub = false);
  bool ensureSlot(Slot& slot, int w, int h, bool forScrub);
  ScrubEntry* cached(const PlayClip& clip, int index);
  bool cacheFrame(const PlayClip& clip, int index);
  bool scrubFrame(const PlayClip& clip, double start, double from, uint64_t epoch, bool scrub, double delta);
  void warmBehind(const PlayClip& clip, int index, uint64_t epoch);
  bool decodeRange(const PlayClip& clip, int first, int last, uint64_t epoch, bool warm, bool coarse = false);
  bool ensureProcessor(int inW, int inH, int outW, int outH);
  bool convertHardware(AVFrame* f, Slot& s);
  bool convertSoftware(AVFrame* f, Slot& s);
  int freeSlot();
  void publish(int slot, double t, double end, int rotation, uint64_t epoch);

  // Sound thread.
  void soundLoop();
  void playSound(uint64_t epoch, double from, double speed);

  double positionLocked();
  int clipAt(double t) const;

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<ID3D11VideoDevice> videoDevice_;
  ComPtr<ID3D11VideoContext> videoContext_;
  ComPtr<ID3D11VideoContext1> videoContext1_;
  ComPtr<ID2D1Multithread> lock_;
  std::function<void()> onFrame_;

  // Shared, under mutex_.
  std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<PlayClip> clips_;
  std::vector<double> starts_;
  double total_ = 0;
  uint64_t epoch_ = 1;       // changes with every seek / play / pause / new clips
  uint64_t scrubStart_ = 0;
  bool scrubbing_ = false;
  double scrubDelta_ = 0;
  ComPtr<ID3D11Texture2D> preview_, paintedPreview_;
  PlayFrame previewInfo_;
  bool playing_ = false;
  double speed_ = 1;
  double basePos_ = 0;       // position when the epoch began
  double lastPos_ = 0;       // nondecreasing within one playback epoch
  int64_t baseQpc_ = 0;
  double soundSeconds_ = -1;  // sound played since the start of the epoch (-1: no sound clock)
  bool waitSound_ = false;    // playing, the sound has not started yet
  int64_t soundQpc_ = 0;
  float peaks_[2]{};
  uint64_t peakEpoch_ = 0;
  bool quit_ = false;
  Slot slots_[kSlots];
  int shown_ = -1;
  unsigned generation_ = 0;
  std::atomic<bool> soundOk_{true};

  // Video thread only.
  AVFormatContext* ic_ = nullptr;
  AVCodecContext* dec_ = nullptr;
  AVBufferRef* hwDevice_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVPacket* pkt_ = nullptr;
  SwsContext* sws_ = nullptr;
  std::vector<uint8_t> swBuffer_;
  std::wstring openPath_;
  int64_t firstPts_ = 0;
  int stream_ = -1;
  double lastSrc_ = -1;       // source time of the last decoded frame
  bool eof_ = false;
  bool forceSoftware_ = false;
  ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
  ComPtr<ID3D11VideoProcessor> vp_;
  int vpInW_ = 0, vpInH_ = 0, vpOutW_ = 0, vpOutH_ = 0;
  int outW_ = 0, outH_ = 0;
  ID3D11Texture2D* poolTexture_ = nullptr;
  std::map<std::pair<ID3D11Texture2D*, int>, ComPtr<ID3D11VideoProcessorInputView>> inputViews_;
  int colorKey_ = -1;
  std::array<ScrubEntry, 64> history_;  // at most 64 × 640 × 480 × 4 bytes
  uint64_t historyClock_ = 0;
  ScrubCache cache_;

  std::thread video_, sound_;
};

}  // namespace media
