#pragma once
#include <memory>

namespace screen {
struct Stereo {
  float l[1024]{}, r[1024]{};
};

// WASAPI shared mode, Windows default input/output. Only active between
// explicit start and stop. A silent endpoint advances by the recording clock.
class Sound {
 public:
  Sound();
  ~Sound();
  void open(bool loopback);
  void start(double clock);
  float poll();
  void read(Stereo& out,int count);
 private:
  struct Capture;
  std::unique_ptr<Capture> impl_;
};
}  // namespace screen
