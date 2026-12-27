// Puts a recording together: the phone's video (copied as it is) with the PC microphone's sound
// lined up to it (Rust core: wcam_align, wcam_render) and encoded as AAC, in a new MP4.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace media {

struct MergeInput {
  std::wstring phoneVideo;  // the MP4 from the phone (with the phone's own sound track)
  std::wstring pcAudio;     // the PC recording (WAV, timing in pcAudio + ".json")
  std::wstring output;      // the MP4 to write
  int64_t t0MonoNs = 0;     // phone MONOTONIC time of the video's time 0
  int64_t fallbackT0PcNs = 0;  // PC clock when the phone said it started (if the clock sync is missing)
  std::vector<std::array<int64_t, 3>> clock;  // clock sync while recording: PC ns, offset ns, round trip ns
  double learnedLagMs = 0;  // what the sound said about the clock model in earlier takes (wcam_align)
};

struct MergeResult {
  bool ok = false;
  std::wstring message;    // Chinese, for the user, when it did not work
  std::string alignment;   // wcam_align's result (JSON)
  double seconds = 0;      // video length
  int64_t bytes = 0;       // output size
  std::vector<float> pcWave, phoneWave;  // 10 values a second, 0..1, for the timeline
  double pcMissingS = 0;        // video seconds the PC recording does not cover (silent there)
  bool phoneTrackKept = false;  // the phone's own sound is in the file too (second track, not the default)
};

// Runs on the calling thread (a worker). progress(0..1) is called now and then; `cancel` stops it.
MergeResult merge(const MergeInput& in, const std::function<void(float)>& progress, const std::atomic<bool>& cancel);

// Peaks of a sound file's audio track, 10 a second (0..1), for files kept as they came from the
// phone. Empty when it has no sound.
std::vector<float> soundWave(const std::wstring& path, double* seconds);

}  // namespace media
