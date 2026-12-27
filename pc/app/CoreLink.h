// The Rust core (phone connection, microphone) as seen from the UI thread.
#pragma once

#include "app/Json.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <functional>
#include <string>

struct WcamCore;

namespace media {
class PreviewDecoder;
}

namespace app {

class CoreLink {
 public:
  CoreLink() = default;
  ~CoreLink();
  CoreLink(const CoreLink&) = delete;
  CoreLink& operator=(const CoreLink&) = delete;

  // Events wake the UI with `notifyMsg` posted to `hwnd`; preview frames go to `decoder`.
  bool start(const std::wstring& dataDir, HWND hwnd, UINT notifyMsg, media::PreviewDecoder* decoder);
  void stop();
  bool running() const { return core_ != nullptr; }

  void command(const std::string& json);
  void send(const std::string& phoneMessage);  // a phone command, see docs/protocol.md
  // UI thread: handles all waiting events.
  void pump(const std::function<void(const json::Value&)>& onEvent);
  std::array<float, 4> micLevels() const;  // peak L/R, RMS L/R in dBFS

 private:
  static void wake(void* user);
  static void video(void* user, const uint8_t* data, size_t len, int64_t ptsUs, int64_t capturePcNs, uint32_t flags);

  WcamCore* core_ = nullptr;
  HWND hwnd_ = nullptr;
  UINT msg_ = 0;
  media::PreviewDecoder* decoder_ = nullptr;
  std::atomic<bool> wakePosted_{false};
};

}  // namespace app
