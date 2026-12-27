// Decodes the phone's H.264 preview stream with FFmpeg on its own thread.
// Hardware path: D3D11VA decoding into GPU textures, then the D3D11 video processor converts
// each frame to a BGRA texture the UI draws directly (no copies through system memory).
// Fallback: software decoding, conversion with swscale and an upload to the same textures.
#pragma once

#include <d2d1_3.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct AVCodecContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace media {

using Microsoft::WRL::ComPtr;

struct FrameInfo {
  int width = 0, height = 0;
  int64_t ptsUs = 0;
  int64_t capturePcNs = 0;  // when the phone captured it, on the PC clock (0 = not known yet)
  int64_t readyPcNs = 0;    // when it was decoded
  bool hardware = false;
  unsigned generation = 0;  // changes when the output textures are recreated
};

class PreviewDecoder {
 public:
  // lock: Direct2D's multithread lock; held around every use of the shared immediate context.
  // onFrame: called on the decoder thread whenever a new frame is ready.
  PreviewDecoder(ID3D11Device* device, ID2D1Multithread* lock, std::function<void()> onFrame);
  ~PreviewDecoder();
  PreviewDecoder(const PreviewDecoder&) = delete;
  PreviewDecoder& operator=(const PreviewDecoder&) = delete;

  // Any thread: one access unit (Annex-B, keyframes carry SPS/PPS).
  void push(const uint8_t* data, size_t len, int64_t ptsUs, int64_t capturePcNs, bool keyframe);
  // Forget the stream (new connection): the next frame shown comes from the next keyframe.
  void reset();

  // UI thread: the newest frame. The texture stays untouched until the next acquire().
  ComPtr<ID3D11Texture2D> acquire(FrameInfo* info);
  bool hasFrame();
  // True once after data was dropped; the app then asks the phone for a keyframe.
  bool takeKeyframeRequest() { return keyframeRequest_.exchange(false); }

  struct Stats {
    double fps = 0;
    double decodeMs = 0;
    bool hardware = false;
    int64_t frames = 0;
    int64_t dropped = 0;
  };
  Stats stats();

 private:
  struct Packet {
    std::vector<uint8_t> data;
    int64_t ptsUs;
    int64_t capturePcNs;
    bool key;
  };
  struct Slot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11VideoProcessorOutputView> view;
    FrameInfo info;
  };

  void run();
  bool openDecoder();
  void closeDecoder();
  bool initHardware();
  void decode(Packet& p);
  void present(AVFrame* f);
  bool presentHardware(AVFrame* f, int slot);
  bool presentSoftware(AVFrame* f, int slot);
  bool ensureOutputs(int w, int h);
  bool ensureProcessor(int w, int h);
  int pickSlot();
  void publish(int slot, const FrameInfo& info);

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<ID3D11VideoDevice> videoDevice_;
  ComPtr<ID3D11VideoContext> videoContext_;
  ComPtr<ID2D1Multithread> lock_;
  std::function<void()> onFrame_;

  std::thread thread_;
  std::mutex queueMutex_;
  std::condition_variable queueCv_;
  std::deque<Packet> queue_;
  bool quit_ = false;
  bool resetRequested_ = false;
  std::atomic<bool> keyframeRequest_{false};
  std::atomic<bool> dropUntilKey_{false};

  // Decoder thread only.
  AVCodecContext* codec_ = nullptr;
  AVBufferRef* hwDevice_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVPacket* packet_ = nullptr;
  SwsContext* sws_ = nullptr;
  std::vector<uint8_t> swBuffer_;
  bool forceSoftware_ = false;
  int hwErrors_ = 0;
  bool waitKey_ = true;
  std::deque<std::pair<int64_t, int64_t>> captureTimes_;  // pts -> capture time
  ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
  ComPtr<ID3D11VideoProcessor> vp_;
  int vpWidth_ = 0, vpHeight_ = 0;
  int colorKey_ = -1;
  ID3D11Texture2D* poolTexture_ = nullptr;
  std::map<std::pair<ID3D11Texture2D*, int>, ComPtr<ID3D11VideoProcessorInputView>> inputViews_;
  int outWidth_ = 0, outHeight_ = 0;
  bool loggedFormat_ = false;

  // Shared with the UI thread.
  std::mutex slotMutex_;
  Slot slots_[3];
  int published_ = -1;
  int acquired_ = -1;
  unsigned generation_ = 0;

  std::mutex statsMutex_;
  Stats stats_;
  std::deque<int64_t> frameTimes_;
  double decodeMsAvg_ = 0;
};

}  // namespace media
