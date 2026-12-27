// Peaks per 0.1 s of a mono signal, scaled 0..1 on a dB scale like the meters (-60 dB = 0): the
// sound waves on the timeline. Used by the merge and by the file probe.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace media {

class WaveBuilder {
 public:
  explicit WaveBuilder(int rate) : per_(std::max(1, rate / 10)) {}
  void push(const float* s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
      peak_ = std::max(peak_, std::abs(s[i]));
      if (++count_ == per_) flush();
    }
  }
  // n samples of silence (before a track that starts late).
  void pushSilence(size_t n) {
    if (count_) {
      auto used = std::min(n, static_cast<size_t>(per_ - count_));
      count_ += static_cast<int>(used);
      n -= used;
      if (count_ == per_) flush();
    }
    if (!n) return;
    out_.insert(out_.end(), n / per_, 0.04f);
    count_ = static_cast<int>(n % per_);
  }
  std::vector<float> take() {
    if (count_ > 0) flush();
    return std::move(out_);
  }

 private:
  void flush() {
    float db = peak_ > 1e-5f ? 20.f * std::log10(peak_) : -100.f;
    out_.push_back(std::clamp((db + 60.f) / 60.f, 0.04f, 1.f));
    peak_ = 0;
    count_ = 0;
  }
  int per_;
  int count_ = 0;
  float peak_ = 0;
  std::vector<float> out_;
};

}  // namespace media
