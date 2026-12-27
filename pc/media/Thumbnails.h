// Visible filmstrip tiles and file covers share a bounded cache. FFmpeg stays on the worker;
// bitmap creation, eviction and painting all happen on the UI thread.
#pragma once

#include "ui/Gfx.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace media {

class Thumbnails {
 public:
  explicit Thumbnails(std::function<void()> notify);
  ~Thumbnails();
  bool draw(ui::Canvas& c, const std::wstring& path, double seconds, ui::Rect dest, bool timeline = false);
  void receive();
  void clear();
  size_t ready() const;

 private:
  struct Key {
    std::wstring path;
    int64_t us;
    unsigned revision;
    auto operator<=>(const Key&) const = default;
  };
  struct Result {
    Key key;
    int w = 0, h = 0;
    std::vector<uint32_t> pixels;
  };
  struct Entry {
    ui::ComPtr<ID2D1Bitmap1> bitmap;
    Result data;
    uint64_t used = 0;
  };
  void work();
  std::function<void()> notify_;
  std::map<Key, Entry> cache_;
  std::set<Key> pending_;
  uint64_t use_ = 0;
  unsigned revision_ = 0;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Key> queue_, covers_;
  std::vector<Result> done_;
  std::atomic<bool> quit_{false};
  std::thread worker_;
};

}  // namespace media
