// A screen take keeps the complete video, relative pointer events and camera
// instructions separate. All times use the raw clip's media clock in seconds.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace screen {
enum class Action : uint8_t { Move, Left, Right, Double, Drag, Up, Wheel, Leave, Middle };
struct Sample {
  double t = 0;
  float x = .5f, y = .5f;
  Action action = Action::Move;
  int delta = 0;  // signed wheel units
};
using Events = std::vector<Sample>;
bool click(Action action);
enum Lane { Zoom, X, Y, PointerScale, Opacity, LaneCount };
enum class Ease { Linear, Smooth, Bezier };
struct Key {
  double t = 0, v = 0;
  Ease ease = Ease::Smooth;
  bool locked = false;
  // X controls are fractions of the adjoining segment. Y offsets are in
  // value units. Both tangents stay attached when a key is moved.
  double inX = 1./3, inY = 0, outX = 1./3, outY = 0;
  bool manual = false;
  bool operator==(const Key&) const = default;
};
using Curve = std::vector<Key>;
struct Settings {
  bool follow = true, onMove = true, quality = true;
  double zoom = 1.5, smooth = .8, delay = .15, hold = 1.8;
  double rampIn = .76, rampOut = .90, advance = .42, safe = .60, idle = 3;
  int output = 0;  // 0 automatic, 1 source, 2 2160p, 3 1440p, 4 1080p, 5 720p, 6 half
  bool pointer = true, ripple = true, shadow = true, pulse = true, halo = false;
  double size = 1.35, opacity = 1, smoothing = .18, hide = 0, trail = 0;
  double ringSize = 1, ringTime = .45, clickGain = 0;
  int color = 0;
  bool smoothOutput = true; // Evaluate motion at 60 Hz on a 30 fps source.
  bool operator==(const Settings&) const = default;
};
// Device choices and audio consent are session-only. A stored preset may
// never implicitly select a capture target or open a microphone.
struct Preferences {
  Settings settings;
  int fps=60;
  bool hevc=false;
  int countdown=3;
  bool operator==(const Preferences&) const = default;
  bool save(const std::wstring& path) const;
  void load(const std::wstring& path);
};
struct Size { int w, h; };
struct Frame { double z = 1, x = .5, y = .5; };
struct Pointer {
  double x = 0, y = 0, scale = 1, alpha = 0, ripple = -1;
  double hitX = 0, hitY = 0;
  Action action = Action::Move;
};
struct Edit {
  Settings settings;
  std::array<Curve, LaneCount> lanes;
  std::array<bool, LaneCount> enabled{true,true,true,true,true};
  bool operator==(const Edit&) const = default;
};
struct Take {
  std::wstring path;  // original MP4. No path is read from the sidecar.
  Size source{0,0};
  int fps = 30;
  double duration = 0;
  bool system = false, mic = false;
  // Explicit scheduling gaps are distinct from Windows not providing a new
  // picture (e.g. a stationary document). Neither changes the media clock.
  int64_t lateFrames = 0, staticFrames = 0;
  int64_t skippedFrames = 0;  // older WGC pictures discarded before encoding
  std::shared_ptr<const Events> events;
  Edit edit;

  Size output() const;
  int outputFps() const { return fps==30 && edit.settings.smoothOutput ? 60 : fps; }
  double limit() const;
  double value(int lane, double t) const;
  Frame at(double t) const;
  Pointer cursor(double t) const;
  double snap(double t) const;
  int pin(int lane, double at);
  // Regenerate just the selected time range and keep manual and locked keys.
  void generate(double begin = 0, double end = -1, bool replaceManual = false);
  bool save() const;
  bool load(const std::wstring& original, std::wstring& error);
};
// Causal counterpart to the offline planner. Uses the same movement triggers,
// framing and dead zone, without looking ahead at future mouse samples.
class LiveCamera {
 public:
  Frame update(const Take& take,double time);
  Frame preview(const Take& draft,const Sample& pointer,double dt);
 private:
  struct Axis {
    double pos=.5, velocity=0, target=.5, acceleration=0;
    void advance(double dt,double omega);
  };
  Axis x_,y_,zoom_{0,0,0};
  Sample origin_{0,.5f,.5f,Action::Leave};
  bool dragging_=false;
  size_t consumed_=0;
  double until_=0,last_=0,holdPointUntil_=0;
};

double evaluate(const Curve& curve, double t, double fallback);
int nearest(const Curve& curve, double t);
int insert(Curve& curve, Key key, double tolerance = .00001);
Frame clampFrame(Frame frame, double limit);
bool saveEvents(const std::wstring& original, const Events& events);
std::wstring sidecar(const std::wstring& video);
}  // namespace screen
