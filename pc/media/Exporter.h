// Export the selected clip or full timeline to MP4. The first clip determines the display
// canvas. Use each clip's selected audio track and gain to render stereo AAC.
//
// H.264: frames are copied as they are. A clip that does not start on a keyframe has its frames
// from the cut to the next keyframe (under a second) re-encoded on the PC; those frames get their
// own parameter sets, renumbered so both sets fit in the one track (Rust core, h264.rs).
// H.265, and clips that cannot be copied (other encoder settings): all their frames are re-encoded.
// The result is checked (lengths, frame count, decoding at every join) before it gets its name.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace media {

enum class AudioSource { Main, Phone, Mute };

struct ExportClip {
  std::wstring path;       // a video on the PC (a merged recording)
  double in = 0, out = 0;  // seconds from its first frame; snapped to frame boundaries
  AudioSource audio = AudioSource::Main;
  float gain = 1;
};

struct ExportResult {
  bool ok = false;
  std::wstring message;  // Chinese, for the user, when it did not work
  double seconds = 0;    // length of the new video
  int64_t bytes = 0;
  int copiedFrames = 0, encodedFrames = 0;
  std::string encoder;   // what re-encoded frames (empty: nothing was re-encoded)
};

ExportResult exportVideo(const std::vector<ExportClip>& clips, const std::wstring& output,
                         const std::function<void(float)>& progress, const std::atomic<bool>& cancel);

}  // namespace media
