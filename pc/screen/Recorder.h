#pragma once
#include "screen/Motion.h"
#include "screen/Texture.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace screen {
enum class Kind { Display, Window, Region };
struct Source {
  Kind kind = Kind::Window;
  std::wstring name;
  HWND window = nullptr;
  DWORD pid = 0;
  HMONITOR monitor = nullptr;
  RECT bounds{};  // physical desktop pixels, may be negative
  RECT region{};  // physical pixels relative to the monitor
  Size size() const;
  bool current() const;
};
std::vector<Source> sources(Kind kind);
std::wstring uniqueVideo(const std::wstring& directory, bool rendered);
struct Request {
  Source source;
  std::wstring path;  // empty for a preview-only session
  Settings settings;
  int fps=60;
  bool hevc=false, system=false, mic=false;
  bool suppressFeedback=false; // framing still when the app itself cannot be excluded
};
struct State {
  std::shared_ptr<const Preview> preview;
  double elapsed=0;
  int64_t frames=0, duplicates=0;
  float system=0,mic=0;
  Sample pointer{0,.5f,.5f,Action::Leave};
  Pointer styled;
  Frame camera;
  std::wstring codec;
  bool active=false, hotkey=false;
};
class Recorder {
 public:
  explicit Recorder(Request request);
  ~Recorder();
  void stop();
  bool finished()const {return done_.load();}
  State snapshot()const;
  // Read the result after finished() only.
  std::shared_ptr<Take> recorded;
  std::wstring error;
 private:
  void capture();
  void run();
  Request request_;
  mutable std::mutex mutex_;
  State state_;
  std::atomic<bool> stop_{false},done_{false};
  std::thread worker_;
};
}  // namespace screen
