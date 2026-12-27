#include "media/Merger.h"

#include "app/Json.h"
#include "media/Wave.h"
#include "ui/Base.h"
#include "wcam_core.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <memory>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}
#pragma warning(pop)

namespace media {

namespace {

constexpr int kRate = 48000;

std::string errText(int e) {
  char buf[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(e, buf, sizeof buf);
  return buf;
}

struct InputCloser {
  void operator()(AVFormatContext* c) const { avformat_close_input(&c); }
};
struct CodecCloser {
  void operator()(AVCodecContext* c) const { avcodec_free_context(&c); }
};
struct FrameFree {
  void operator()(AVFrame* f) const { av_frame_free(&f); }
};
struct PacketFree {
  void operator()(AVPacket* p) const { av_packet_free(&p); }
};
using Input = std::unique_ptr<AVFormatContext, InputCloser>;
using Codec = std::unique_ptr<AVCodecContext, CodecCloser>;
using Frame = std::unique_ptr<AVFrame, FrameFree>;
using Packet = std::unique_ptr<AVPacket, PacketFree>;

Input openInput(const std::wstring& path, std::string* error) {
  AVFormatContext* ic = nullptr;
  int r = avformat_open_input(&ic, ui::narrow(path).c_str(), nullptr, nullptr);
  if (r < 0) {
    *error = errText(r);
    return nullptr;
  }
  Input in(ic);
  r = avformat_find_stream_info(ic, nullptr);
  if (r < 0) {
    *error = errText(r);
    return nullptr;
  }
  return in;
}

double toSeconds(int64_t t, AVRational tb) { return t == AV_NOPTS_VALUE ? 0.0 : static_cast<double>(t) * av_q2d(tb); }

double videoSeconds(AVFormatContext* ic, AVStream* st) {
  if (st->duration > 0) return toSeconds(st->duration, st->time_base);
  return ic->duration > 0 ? static_cast<double>(ic->duration) / AV_TIME_BASE : 0.0;
}

// The phone's own sound track: its envelope (for wcam_align), wave, and where it starts.
struct PhoneSound {
  bool ok = false;
  std::vector<float> envelope;
  std::vector<float> wave;
  double startS = 0;
};

PhoneSound readPhoneSound(const std::wstring& path, double videoStartS, double durationS,
                          const std::function<void(float)>& progress, const std::atomic<bool>& cancel) {
  PhoneSound out;
  std::string err;
  Input in = openInput(path, &err);
  if (!in) return out;
  AVFormatContext* ic = in.get();
  int ai = av_find_best_stream(ic, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (ai < 0) return out;
  for (unsigned i = 0; i < ic->nb_streams; ++i) {
    if (static_cast<int>(i) != ai) ic->streams[i]->discard = AVDISCARD_ALL;  // skips the video data
  }
  AVStream* st = ic->streams[ai];
  const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
  if (!dec) return out;
  Codec ctx(avcodec_alloc_context3(dec));
  if (!ctx || avcodec_parameters_to_context(ctx.get(), st->codecpar) < 0 || avcodec_open2(ctx.get(), dec, nullptr) < 0) return out;
  int rate = ctx->sample_rate > 0 ? ctx->sample_rate : kRate;
  WcamEnvelope* env = wcam_env_new(static_cast<uint32_t>(rate));
  WaveBuilder wave(rate);
  Packet pkt(av_packet_alloc());
  Frame frame(av_frame_alloc());
  std::vector<float> mono, envOut;
  bool first = true;
  auto drain = [&] {
    while (avcodec_receive_frame(ctx.get(), frame.get()) == 0) {
      int n = frame->nb_samples, ch = std::max(1, frame->ch_layout.nb_channels);
      if (first) {
        first = false;
        int64_t pts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
        out.startS = toSeconds(pts, st->time_base) - videoStartS;
      }
      mono.assign(static_cast<size_t>(n), 0.f);
      auto fmt = static_cast<AVSampleFormat>(frame->format);
      for (int c = 0; c < ch; ++c) {
        for (int i = 0; i < n; ++i) {
          float v = 0;
          if (fmt == AV_SAMPLE_FMT_FLTP) v = reinterpret_cast<const float*>(frame->data[c])[i];
          else if (fmt == AV_SAMPLE_FMT_FLT) v = reinterpret_cast<const float*>(frame->data[0])[i * ch + c];
          else if (fmt == AV_SAMPLE_FMT_S16P) v = reinterpret_cast<const int16_t*>(frame->data[c])[i] / 32768.f;
          else if (fmt == AV_SAMPLE_FMT_S16) v = reinterpret_cast<const int16_t*>(frame->data[0])[i * ch + c] / 32768.f;
          mono[static_cast<size_t>(i)] += v / static_cast<float>(ch);
        }
      }
      envOut.resize(mono.size() / 8 + 4);
      size_t got = wcam_env_push(env, mono.data(), mono.size(), envOut.data(), envOut.size());
      out.envelope.insert(out.envelope.end(), envOut.begin(), envOut.begin() + static_cast<long long>(got));
      wave.push(mono.data(), mono.size());
      av_frame_unref(frame.get());
    }
  };
  while (!cancel && av_read_frame(ic, pkt.get()) >= 0) {
    if (pkt->stream_index == ai) {
      if (durationS > 0 && pkt->pts != AV_NOPTS_VALUE) {
        progress(static_cast<float>(std::clamp(toSeconds(pkt->pts, st->time_base) / durationS, 0.0, 1.0)));
      }
      if (avcodec_send_packet(ctx.get(), pkt.get()) == 0) drain();
    }
    av_packet_unref(pkt.get());
  }
  avcodec_send_packet(ctx.get(), nullptr);
  drain();
  wcam_env_free(env);
  out.wave = wave.take();
  out.ok = !out.envelope.empty();
  return out;
}

std::wstring wideMessage(const json::Value& v, const wchar_t* fallback) {
  std::wstring m = v["message"].wstr();
  return m.empty() ? std::wstring(fallback) : m;
}

}  // namespace

MergeResult merge(const MergeInput& in, const std::function<void(float)>& progress, const std::atomic<bool>& cancel) {
  MergeResult res;
  // Destroyed last, after the output file is closed: a failed merge leaves nothing behind.
  struct DeleteOnFail {
    const MergeResult& r;
    const std::wstring& path;
    ~DeleteOnFail() {
      if (!r.ok) DeleteFileW(path.c_str());
    }
  } deleteOnFail{res, in.output};
  auto fail = [&](std::wstring m) {
    res.ok = false;
    res.message = std::move(m);
    ui::log(L"Merge failed: " + res.message);
    return res;
  };
  std::string err;
  Input src = openInput(in.phoneVideo, &err);
  if (!src) return fail(L"打不开手机上的视频文件（" + ui::widen(err) + L"）。");
  AVFormatContext* ic = src.get();
  int vi = av_find_best_stream(ic, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (vi < 0) return fail(L"视频文件里没有画面。");
  AVStream* vin = ic->streams[vi];
  double videoStartS = vin->start_time != AV_NOPTS_VALUE ? toSeconds(vin->start_time, vin->time_base) : 0.0;
  double duration = videoSeconds(ic, vin);
  if (duration <= 0) return fail(L"视频文件的长度不对。");
  res.seconds = duration;

  // 1. The phone's sound and the alignment.
  PhoneSound phone = readPhoneSound(in.phoneVideo, videoStartS, duration, [&](float p) { progress(p * 0.25f); }, cancel);
  if (cancel) return fail(L"已取消。");
  res.phoneWave = phone.wave;
  std::string clock = "[";
  for (size_t i = 0; i < in.clock.size(); ++i) {
    if (i) clock += ",";
    clock += "[" + std::to_string(in.clock[i][0]) + "," + std::to_string(in.clock[i][1]) + "," + std::to_string(in.clock[i][2]) + "]";
  }
  clock += "]";
  std::string params = json::Object()
                           .add("wav", ui::narrow(in.pcAudio))
                           .add("t0MonoNs", in.t0MonoNs)
                           .raw("clock", clock)
                           .add("phoneStartS", phone.startS)
                           .add("fallbackT0PcNs", in.fallbackT0PcNs)
                           .add("learnedLagMs", in.learnedLagMs)
                           .str();
  WcamStr out{};
  wcam_align(reinterpret_cast<const uint8_t*>(params.data()), params.size(), phone.ok ? phone.envelope.data() : nullptr,
             phone.ok ? phone.envelope.size() : 0, &out);
  res.alignment.assign(reinterpret_cast<const char*>(out.ptr), out.len);
  wcam_str_free(out);
  json::Value al = json::Value::parse(res.alignment);
  if (!al["ok"].b()) return fail(wideMessage(al, L"无法对齐声音。"));
  ui::log(L"Align " + ui::widen(res.alignment));
  progress(0.3f);

  // 2. The output: video copied, PC sound encoded.
  AVFormatContext* oc = nullptr;
  std::string outPath = ui::narrow(in.output);
  if (avformat_alloc_output_context2(&oc, nullptr, "mp4", outPath.c_str()) < 0 || !oc) return fail(L"无法创建输出文件。");
  struct OutputCloser {
    AVFormatContext* oc;
    ~OutputCloser() {
      if (oc->pb) avio_closep(&oc->pb);
      avformat_free_context(oc);
    }
  } closer{oc};
  av_dict_copy(&oc->metadata, ic->metadata, 0);
  AVStream* vout = avformat_new_stream(oc, nullptr);
  if (!vout || avcodec_parameters_copy(vout->codecpar, vin->codecpar) < 0) return fail(L"无法复制画面。");
  vout->codecpar->codec_tag = vin->codecpar->codec_id == AV_CODEC_ID_HEVC ? MKTAG('h', 'v', 'c', '1') : 0;
  vout->time_base = vin->time_base;
  vout->disposition = vin->disposition;
  av_dict_copy(&vout->metadata, vin->metadata, 0);

  uint32_t channels = 0;
  int64_t totalFrames = std::llround(duration * kRate);
  double a = al["a"].num(), b = al["b"].num();
  // How much of the video the PC recording misses. It starts before the phone's recording and
  // ends after it, unless something broke (the PC app closed while recording, the microphone was
  // unplugged); what it misses is silent in the first sound track.
  double pcFrom = (0.0 - a) / b, pcTo = (al["frames"].num() - a) / b;  // video seconds
  double missStart = std::max(0.0, pcFrom - videoStartS);
  double missEnd = std::max(0.0, videoStartS + duration - pcTo);
  res.pcMissingS = std::min(duration, missStart + missEnd);
  if (res.pcMissingS > 0.05) {
    ui::log(ui::fmt(L"The PC recording misses %.2f s at the start and %.2f s at the end", missStart, missEnd));
  }
  // The phone's own sound always goes in too, copied as it is, as a second sound track that players
  // do not start with: the phone's original is deleted afterwards, so this is the only copy of it
  // (a backup, and what fills a gap in the PC recording).
  int pa = av_find_best_stream(ic, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  AVStream* pin = pa >= 0 ? ic->streams[pa] : nullptr;
  // The output's sound starts where the video does.
  WcamRender* render = wcam_render_open(reinterpret_cast<const uint8_t*>(ui::narrow(in.pcAudio).data()),
                                        ui::narrow(in.pcAudio).size(), a + b * videoStartS, b, kRate,
                                        static_cast<uint64_t>(totalFrames), &channels);
  if (!render || channels == 0) return fail(L"读不了电脑录音。");
  struct RenderCloser {
    WcamRender* r;
    ~RenderCloser() { wcam_render_close(r); }
  } renderCloser{render};
  const AVCodec* aac = avcodec_find_encoder(AV_CODEC_ID_AAC);
  if (!aac) return fail(L"找不到 AAC 编码器。");
  Codec enc(avcodec_alloc_context3(aac));
  enc->sample_rate = kRate;
  enc->sample_fmt = AV_SAMPLE_FMT_FLTP;
  av_channel_layout_default(&enc->ch_layout, static_cast<int>(std::min<uint32_t>(channels, 2)));
  enc->bit_rate = channels >= 2 ? 192000 : 128000;
  enc->time_base = {1, kRate};
  if (oc->oformat->flags & AVFMT_GLOBALHEADER) enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  int r = avcodec_open2(enc.get(), aac, nullptr);
  if (r < 0) return fail(L"无法打开 AAC 编码器（" + ui::widen(errText(r)) + L"）。");
  AVStream* aout = avformat_new_stream(oc, nullptr);
  if (!aout || avcodec_parameters_from_context(aout->codecpar, enc.get()) < 0) return fail(L"无法创建声音轨道。");
  aout->time_base = enc->time_base;
  AVStream* pout = nullptr;
  if (pin) {
    pout = avformat_new_stream(oc, nullptr);
    if (!pout || avcodec_parameters_copy(pout->codecpar, pin->codecpar) < 0) return fail(L"无法复制手机录的声音。");
    pout->codecpar->codec_tag = 0;
    pout->time_base = pin->time_base;
    // Players start with the PC sound; the phone's is there to switch to (or to fill the gap in editing).
    aout->disposition = AV_DISPOSITION_DEFAULT;
    pout->disposition = 0;
    // MP4 keeps a track name only as the handler name (players show it when switching tracks).
    av_dict_set(&aout->metadata, "handler_name", "PC microphone", 0);
    av_dict_set(&pout->metadata, "handler_name", "Phone microphone", 0);
  }
  r = avio_open(&oc->pb, outPath.c_str(), AVIO_FLAG_WRITE);
  if (r < 0) return fail(L"无法写入输出文件（" + ui::widen(errText(r)) + L"）。");
  AVDictionary* opts = nullptr;
  av_dict_set(&opts, "movflags", "+faststart", 0);  // plays before it is fully read
  r = avformat_write_header(oc, &opts);
  av_dict_free(&opts);
  if (r < 0) return fail(L"无法写入输出文件（" + ui::widen(errText(r)) + L"）。");

  Frame frame(av_frame_alloc());
  frame->format = enc->sample_fmt;
  frame->sample_rate = kRate;
  av_channel_layout_copy(&frame->ch_layout, &enc->ch_layout);
  int frameSize = enc->frame_size > 0 ? enc->frame_size : 1024;
  frame->nb_samples = frameSize;
  if (av_frame_get_buffer(frame.get(), 0) < 0) return fail(L"内存不足。");
  std::vector<float> inter(static_cast<size_t>(frameSize) * channels);
  WaveBuilder pcWave(kRate);
  std::vector<float> monoBuf(static_cast<size_t>(frameSize));
  Packet apkt(av_packet_alloc());
  int64_t audioDone = 0;
  int outCh = enc->ch_layout.nb_channels;
  bool audioEnded = false;
  auto writeAudioPackets = [&]() -> bool {
    for (;;) {
      int e = avcodec_receive_packet(enc.get(), apkt.get());
      if (e == AVERROR(EAGAIN) || e == AVERROR_EOF) return true;
      if (e < 0) return false;
      apkt->stream_index = aout->index;
      av_packet_rescale_ts(apkt.get(), enc->time_base, aout->time_base);
      if (av_interleaved_write_frame(oc, apkt.get()) < 0) return false;
    }
  };
  // Encodes PC sound up to `untilFrames` (in output frames).
  auto encodeUntil = [&](int64_t untilFrames) -> bool {
    while (!audioEnded && audioDone < untilFrames) {
      size_t n = wcam_render_read(render, inter.data(), static_cast<size_t>(frameSize));
      if (n == 0) {
        audioEnded = true;
        if (avcodec_send_frame(enc.get(), nullptr) < 0) return false;
        return writeAudioPackets();
      }
      if (av_frame_make_writable(frame.get()) < 0) return false;
      frame->nb_samples = static_cast<int>(n);
      for (int c = 0; c < outCh; ++c) {
        auto* dst = reinterpret_cast<float*>(frame->data[c]);
        for (size_t i = 0; i < n; ++i) dst[i] = inter[i * channels + static_cast<size_t>(c)];
      }
      for (size_t i = 0; i < n; ++i) {
        float m = 0;
        for (uint32_t c = 0; c < channels; ++c) m += inter[i * channels + c];
        monoBuf[i] = m / static_cast<float>(channels);
      }
      pcWave.push(monoBuf.data(), n);
      frame->pts = audioDone + std::llround(videoStartS * kRate);
      audioDone += static_cast<int64_t>(n);
      if (avcodec_send_frame(enc.get(), frame.get()) < 0 || !writeAudioPackets()) return false;
    }
    return true;
  };

  // `src` has not been read yet (the phone sound came from a second reader).
  for (unsigned i = 0; i < ic->nb_streams; ++i) {
    bool wanted = static_cast<int>(i) == vi || (pin && static_cast<int>(i) == pa);
    ic->streams[i]->discard = wanted ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  }
  Packet vpkt(av_packet_alloc());
  int64_t lastProgress = 0;
  while (!cancel) {
    r = av_read_frame(ic, vpkt.get());
    if (r == AVERROR_EOF) break;
    if (r < 0) return fail(L"读取视频时出错（" + ui::widen(errText(r)) + L"）。");
    if (pin && vpkt->stream_index == pa) {
      av_packet_rescale_ts(vpkt.get(), pin->time_base, pout->time_base);
      vpkt->stream_index = pout->index;
      vpkt->pos = -1;
      if (av_interleaved_write_frame(oc, vpkt.get()) < 0) return fail(L"写入声音时出错（磁盘满了？）。");
      continue;
    }
    if (vpkt->stream_index != vi) {
      av_packet_unref(vpkt.get());
      continue;
    }
    double t = toSeconds(vpkt->dts != AV_NOPTS_VALUE ? vpkt->dts : vpkt->pts, vin->time_base) - videoStartS;
    // Keep the sound about half a second ahead of the picture so the muxer can interleave.
    if (!encodeUntil(std::llround((t + 0.5) * kRate))) return fail(L"编码声音时出错。");
    av_packet_rescale_ts(vpkt.get(), vin->time_base, vout->time_base);
    vpkt->stream_index = vout->index;
    vpkt->pos = -1;
    if (av_interleaved_write_frame(oc, vpkt.get()) < 0) return fail(L"写入视频时出错（磁盘满了？）。");
    int64_t now = GetTickCount64();
    if (now - lastProgress > 200) {
      lastProgress = now;
      progress(0.3f + 0.68f * static_cast<float>(std::clamp(t / duration, 0.0, 1.0)));
    }
  }
  if (cancel) return fail(L"已取消。");
  // The rest of the sound (the renderer stops at the video's length) and the encoder's tail.
  if (!encodeUntil(totalFrames + kRate)) return fail(L"编码声音时出错。");
  if (av_write_trailer(oc) < 0) return fail(L"写入输出文件时出错。");
  avio_closep(&oc->pb);
  res.pcWave = pcWave.take();

  // 3. Check what was written.
  Input check = openInput(in.output, &err);
  if (!check) return fail(L"写出的文件打不开（" + ui::widen(err) + L"）。");
  int cv = av_find_best_stream(check.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  int ca = av_find_best_stream(check.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (cv < 0 || ca < 0) return fail(L"写出的文件不完整。");
  if (pin && check->nb_streams < 3) return fail(L"写出的文件少了手机录的声音。");
  res.phoneTrackKept = pin != nullptr;
  double outDur = videoSeconds(check.get(), check->streams[cv]);
  if (std::abs(outDur - duration) > 0.2) return fail(L"写出的文件长度不对。");
  check.reset();
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (GetFileAttributesExW(in.output.c_str(), GetFileExInfoStandard, &fa)) {
    res.bytes = (static_cast<int64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
  }
  progress(1.f);
  res.ok = true;
  return res;
}

std::vector<float> soundWave(const std::wstring& path, double* seconds) {
  std::atomic<bool> cancel{false};
  std::string err;
  Input in = openInput(path, &err);
  if (!in) return {};
  int vi = av_find_best_stream(in.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  double start = 0, dur = 0;
  if (vi >= 0) {
    AVStream* st = in->streams[vi];
    start = st->start_time != AV_NOPTS_VALUE ? toSeconds(st->start_time, st->time_base) : 0.0;
    dur = videoSeconds(in.get(), st);
  }
  if (seconds) *seconds = dur;
  in.reset();
  return readPhoneSound(path, start, dur, [](float) {}, cancel).wave;
}

}  // namespace media
