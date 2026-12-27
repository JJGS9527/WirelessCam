// Test aid: decodes a video with Windows' own decoders (Media Foundation).
#pragma once

#include <string>

namespace media {

struct MfCheckResult {
  bool ok = false;
  std::string error;
  int videoFrames = 0;
  int audioSamples = 0;  // MF samples (blocks of sound)
  double lastVideoSeconds = 0;
};

MfCheckResult mfCheck(const std::wstring& path);

}  // namespace media
