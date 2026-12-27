// The timeline's sound: the clips' main sound tracks one after another, 48 kHz stereo, with a
// 5 ms fade at discontinuous joins so cuts do not click. Used by the export and by the playback.
#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

struct AVFormatContext;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwrContext;

namespace media {

struct SoundClip {
  std::wstring path;
  int stream = -1;          // the sound track; -1: the clip is silent
  double videoStart = 0;    // seconds of the file's first frame (sound times are measured from it)
  double in = 0;            // where the clip starts in the file (seconds from the first frame)
  int64_t samples = 0;      // how long it is on the timeline, in samples at 48 kHz
  float gain = 1;
};

class SoundReader {
 public:
  static constexpr int kRate = 48000;
  explicit SoundReader(std::vector<SoundClip> clips);
  ~SoundReader();
  SoundReader(const SoundReader&) = delete;
  SoundReader& operator=(const SoundReader&) = delete;

  // Continue from this sample of the timeline.
  void seek(int64_t sample);
  // Up to n samples per channel; fewer only at the end of the timeline.
  size_t read(float* l, float* r, size_t n);
  int64_t total() const { return total_; }

 private:
  void close();
  void open(int clip, int64_t offset);
  void take(const AVFrame* f);
  void receive();
  void decodeMore();

  std::vector<SoundClip> clips_;
  std::vector<int64_t> starts_;
  int64_t total_ = 0;
  int clip_ = -1;
  int64_t pos_ = 0;  // sample within the clip
  AVFormatContext* ic_ = nullptr;
  AVCodecContext* dec_ = nullptr;
  SwrContext* swr_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVPacket* pkt_ = nullptr;
  std::deque<float> l_, r_;
  std::vector<float> tmpL_, tmpR_;
  int64_t skip_ = 0;
  double target_ = 0;  // file seconds where the clip's output starts (in + offset)
  bool started_ = false, ended_ = true;
};

}  // namespace media
