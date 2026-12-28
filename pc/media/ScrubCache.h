// Paused timeline only. Keep a bounded window of independently decodable
// pictures in RAM so a distant seek need not decode a full 4K GOP.
#pragma once

#include <functional>
#include <memory>
#include <vector>

struct AVFrame;

namespace media {
struct PlayClip;

class ScrubCache {
 public:
  ScrubCache();
  ~ScrubCache();
  void reset(const std::vector<PlayClip>& clips, double at);
  void enable(bool enabled, double at = 0);
  void focus(double at);
  bool contains(const PlayClip& clip, int index) const;
  // Only called on the player's video thread. Always returns the requested
  // source frame or a miss, never a neighbouring picture.
  bool read(const PlayClip& clip, int index, AVFrame* frame);
  bool jump(const PlayClip& clip, int index, AVFrame* frame, const std::function<bool()>& cancel);
  void endJump();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace media
