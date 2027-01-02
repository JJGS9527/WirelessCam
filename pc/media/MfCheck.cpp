// Test aid: decodes a video with Windows' own decoders (Media Foundation, what the system player
// uses) and counts the frames, to check that exported files play there too.
#include "media/MfCheck.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

namespace media {

MfCheckResult mfCheck(const std::wstring& path) {
  using Microsoft::WRL::ComPtr;
  MfCheckResult r;
  if (FAILED(MFStartup(MF_VERSION))) {
    r.error = "MFStartup failed";
    return r;
  }
  {
    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 1);
    attrs->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), attrs.Get(), &reader);
    if (FAILED(hr)) {
      r.error = "cannot open";
      MFShutdown();
      return r;
    }
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
    // A screen take can be video-only. Absence of a stream is valid. An
    // existing stream which fails to decode must still fail verification.
    const DWORD audio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    ComPtr<IMFMediaType> nativeAudio;
    hr = reader->GetNativeMediaType(audio, 0, &nativeAudio);
    const bool hasAudio = SUCCEEDED(hr);
    if (FAILED(hr) && hr != MF_E_INVALIDSTREAMNUMBER) r.error = "cannot inspect audio stream";
    if (hasAudio && FAILED(reader->SetStreamSelection(audio, TRUE))) r.error = "cannot select audio stream";
    ComPtr<IMFMediaType> vt, at;
    MFCreateMediaType(&vt);
    vt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    vt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, vt.Get());
    if (FAILED(hr)) {
      r.error = "no decoder for the picture";
      MFShutdown();
      return r;
    }
    if (hasAudio) {
      MFCreateMediaType(&at);
      at->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
      at->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
      if (FAILED(reader->SetCurrentMediaType(audio, nullptr, at.Get()))) r.error = "no decoder for the sound";
    }
    for (DWORD stream : {static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), audio}) {
      if (stream == audio && !hasAudio) continue;
      for (;;) {
        DWORD index = 0, flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(stream, 0, &index, &flags, &ts, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
          r.error = stream == audio ? "audio decoding failed" : "video decoding failed";
          break;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        if (stream == static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM)) {
          ++r.videoFrames;
          r.lastVideoSeconds = static_cast<double>(ts) / 1e7;
        } else {
          DWORD n = 0;
          sample->GetBufferCount(&n);
          ++r.audioSamples;
        }
      }
    }
    if (r.error.empty() && !r.videoFrames) r.error = "empty video";
    r.ok = r.error.empty();
  }
  MFShutdown();
  return r;
}

}  // namespace media
