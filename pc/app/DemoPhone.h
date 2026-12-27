// A pretend phone and core for --demo (UI tests): answers the same commands with the same events
// as the real phone app and the Rust core, without a network, a camera or a microphone.
// Pairing code of the pretend phone: 123456. Its address: 192.0.2.227.
#pragma once

#include "app/AppModel.h"

#include <array>
#include <functional>
#include <string>

namespace app {

class DemoPhone {
 public:
  // emit receives events as JSON text, delivered asynchronously like real ones.
  explicit DemoPhone(std::function<void(const std::string&)> emit);
  ~DemoPhone();
  DemoPhone(const DemoPhone&) = delete;
  DemoPhone& operator=(const DemoPhone&) = delete;

  void start();                              // starts connected, like the demo model
  void handle(const std::string& message);   // a phone command (docs/protocol.md)
  void command(const std::string& command);  // a core command (wcam_core.h)
  std::array<float, 4> micLevels();          // speech-like levels in dBFS

  static constexpr const char* kIp = "192.0.2.227";
  static constexpr const char* kPin = "123456";

 private:
  void later(std::string event, double seconds = 0.03);
  void status();
  void phones();
  void micDevices();
  Caps capabilities() const;
  std::string welcome() const;

  std::function<void(const std::string&)> emit_;
  PhoneSettings s_;
  bool iphone_ = false;
  bool front_ = false;
  bool connected_ = true;
  bool paired_ = true;
  bool recording_ = false;
  double recordStart_ = 0;
  std::string recFile_;
  double focusUntil_ = 0;
  std::string af_ = "focused";
  int tick_ = 0;
  std::string mic_;
  unsigned seed_ = 11;
  float speech_ = -60;
  double nextSyllable_ = 0;
};

}  // namespace app
