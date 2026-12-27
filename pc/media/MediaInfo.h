// What the editor needs to know about a video file: its frames (for frame-exact cuts), its
// format (what the export can copy) and its sound waves (for the timeline).
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace media {

struct MediaInfo {
  bool ok = false;
  std::wstring error;  // Chinese, for the user, when !ok
  std::string codec;   // "h264", "hevc", ...
  int width = 0, height = 0;  // as coded
  int rotation = 0;    // clockwise degrees that show the picture upright: 0, 90, 180, 270
  double fps = 30;     // nominal frame rate
  double duration = 0;  // seconds of picture, from the start of the first frame
  int64_t bitrate = 0;  // picture bits per second
  bool bFrames = false;
  std::vector<double> frames;  // start of each frame, seconds from the first frame, ascending
  std::vector<uint8_t> keys;   // per frame: 1 = keyframe
  std::vector<uint8_t> extradata;  // the codec's parameter sets (avcC / hvcC)
  int64_t firstPts = 0;            // the first frame's timestamp, in the video stream's time base
  int tbNum = 1, tbDen = 90000;    // the video stream's time base
  int pcAudio = -1;     // stream index of the main sound (the PC microphone in merged files)
  int phoneAudio = -1;  // stream index of the phone's own sound (second track), or -1
  std::vector<float> pcWave, phoneWave;  // levels 0..1, 10 a second, from the first frame

  int frameCount() const { return static_cast<int>(frames.size()); }
  // Index of the frame shown at time t (the last one that starts at or before t).
  int frameAt(double t) const;
  // Start of frame i; the end of the picture for i == frameCount().
  double frameTime(int i) const;
  // The frame boundary nearest to t (0 .. duration).
  double nearestBoundary(double t) const;
};

// Reads a file's index (quick: nothing is decoded). waves: also decodes the sound tracks for the
// timeline's waves (about a second for ten minutes of sound).
MediaInfo probe(const std::wstring& path, bool waves, const std::atomic<bool>* stop = nullptr);

}  // namespace media
