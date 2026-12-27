#include "app/CoreLink.h"

#include "media/PreviewDecoder.h"
#include "ui/Base.h"
#include "wcam_core.h"

namespace app {

CoreLink::~CoreLink() { stop(); }

bool CoreLink::start(const std::wstring& dataDir, HWND hwnd, UINT notifyMsg, media::PreviewDecoder* decoder) {
  hwnd_ = hwnd;
  msg_ = notifyMsg;
  decoder_ = decoder;
  std::string dir = ui::narrow(dataDir);
  core_ = wcam_core_start(reinterpret_cast<const uint8_t*>(dir.data()), dir.size(), this, &CoreLink::wake,
                          &CoreLink::video);
  if (!core_) ui::log(L"Core: failed to start");
  return core_ != nullptr;
}

void CoreLink::stop() {
  if (core_) {
    wcam_core_stop(core_);
    core_ = nullptr;
  }
}

void CoreLink::command(const std::string& json) {
  if (core_) wcam_core_command(core_, reinterpret_cast<const uint8_t*>(json.data()), json.size());
}

void CoreLink::send(const std::string& phoneMessage) {
  command(json::Object().add("cmd", "send").raw("msg", phoneMessage).str());
}

void CoreLink::pump(const std::function<void(const json::Value&)>& onEvent) {
  // Cleared first: an event queued from now on posts a new wake-up.
  wakePosted_ = false;
  if (!core_) return;
  // A bounded batch per call keeps the UI responsive; the rest comes with the next wake-up.
  for (int n = 0; n < 300; ++n) {
    WcamStr s{};
    if (!wcam_core_next_event(core_, &s)) return;
    std::string_view text(reinterpret_cast<const char*>(s.ptr), s.len);
    bool ok = false;
    json::Value v = json::Value::parse(text, &ok);
    if (!ok) ui::log(L"Core: bad event " + ui::widen(text));
    wcam_str_free(s);
    if (ok) onEvent(v);
  }
  wake(this);
}

std::array<float, 4> CoreLink::micLevels() const {
  std::array<float, 4> out{-100, -100, -100, -100};
  if (core_) wcam_core_mic_levels(core_, out.data());
  return out;
}

void CoreLink::wake(void* user) {
  auto* self = static_cast<CoreLink*>(user);
  if (!self->wakePosted_.exchange(true)) PostMessageW(self->hwnd_, self->msg_, 0, 0);
}

void CoreLink::video(void* user, const uint8_t* data, size_t len, int64_t ptsUs, int64_t capturePcNs, uint32_t flags) {
  auto* self = static_cast<CoreLink*>(user);
  if (self->decoder_) self->decoder_->push(data, len, ptsUs, capturePcNs, (flags & 1) != 0);
}

}  // namespace app
