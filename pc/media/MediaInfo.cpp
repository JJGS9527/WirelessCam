#include "media/MediaInfo.h"

#include "media/Wave.h"
#include "ui/Base.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
}
#pragma warning(pop)

namespace media {

int MediaInfo::frameAt(double t) const {
  if (frames.empty()) return 0;
  auto it = std::upper_bound(frames.begin(), frames.end(), t + 1e-6);
  return std::max(0, static_cast<int>(it - frames.begin()) - 1);
}

double MediaInfo::frameTime(int i) const {
  if (i <= 0) return frames.empty() ? 0.0 : frames.front();
  if (i >= frameCount()) return duration;
  return frames[static_cast<size_t>(i)];
}

double MediaInfo::nearestBoundary(double t) const {
  if (frames.empty()) return std::clamp(t, 0.0, duration);
  if (t >= duration) return duration;
  int i = frameAt(t);
  double a = frameTime(i), b = frameTime(i + 1);
  return t - a <= b - t ? a : b;
}

namespace {

struct InputCloser {
  void operator()(AVFormatContext* c) const { avformat_close_input(&c); }
};

// Peak over the channels of each sample, as mono, for the wave.
void peaks(const AVFrame* f, std::vector<float>& out) {
  int ch = f->ch_layout.nb_channels, n = f->nb_samples;
  out.assign(static_cast<size_t>(std::max(0, n)), 0.f);
  if (ch <= 0 || n <= 0) return;
  auto fmt = static_cast<AVSampleFormat>(f->format);
  bool planar = av_sample_fmt_is_planar(fmt) != 0;
  for (int c = 0; c < ch; ++c) {
    const uint8_t* base = planar ? f->extended_data[c] : f->extended_data[0];
    for (int i = 0; i < n; ++i) {
      int idx = planar ? i : i * ch + c;
      float v = 0;
      switch (av_get_packed_sample_fmt(fmt)) {
        case AV_SAMPLE_FMT_FLT: v = reinterpret_cast<const float*>(base)[idx]; break;
        case AV_SAMPLE_FMT_S16: v = reinterpret_cast<const int16_t*>(base)[idx] / 32768.f; break;
        case AV_SAMPLE_FMT_S32: v = static_cast<float>(reinterpret_cast<const int32_t*>(base)[idx] / 2147483648.0); break;
        case AV_SAMPLE_FMT_DBL: v = static_cast<float>(reinterpret_cast<const double*>(base)[idx]); break;
        default: break;
      }
      out[static_cast<size_t>(i)] = std::max(out[static_cast<size_t>(i)], std::abs(v));
    }
  }
}

// Decodes the sound tracks into waves that start at the video's first frame.
bool stopped(const std::atomic<bool>* flag) {
  return flag && flag->load(std::memory_order_relaxed);
}

void readWaves(AVFormatContext* ic, double videoStart, MediaInfo& m, const std::atomic<bool>* stop) {
  struct Track {
    int index;
    std::vector<float>* wave;
    AVCodecContext* ctx = nullptr;
    std::unique_ptr<WaveBuilder> builder;
    int64_t samples = 0;
  };
  std::vector<Track> tracks;
  if (m.pcAudio >= 0) tracks.push_back({m.pcAudio, &m.pcWave});
  if (m.phoneAudio >= 0) tracks.push_back({m.phoneAudio, &m.phoneWave});
  for (auto& t : tracks) {
    AVStream* st = ic->streams[t.index];
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) continue;
    t.ctx = avcodec_alloc_context3(dec);
    if (!t.ctx || avcodec_parameters_to_context(t.ctx, st->codecpar) < 0 || avcodec_open2(t.ctx, dec, nullptr) < 0) {
      avcodec_free_context(&t.ctx);
      continue;
    }
    t.builder = std::make_unique<WaveBuilder>(t.ctx->sample_rate > 0 ? t.ctx->sample_rate : 48000);
  }
  for (unsigned i = 0; i < ic->nb_streams; ++i) {
    bool wanted = false;
    for (const auto& t : tracks) wanted = wanted || (t.ctx && static_cast<int>(i) == t.index);
    ic->streams[i]->discard = wanted ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  }
  if (std::none_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.ctx != nullptr; })) return;
  av_seek_frame(ic, -1, 0, AVSEEK_FLAG_BACKWARD);
  AVPacket* pkt = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  std::vector<float> mono;
  auto drain = [&](Track& t) {
    while (frame && !stopped(stop) && avcodec_receive_frame(t.ctx, frame) == 0) {
      int rate = t.ctx->sample_rate > 0 ? t.ctx->sample_rate : 48000;
      // Account for every timestamp. Preroll may span several packets, and sound can
      // start late or have a gap after a recording interruption.
      int64_t limit = std::llround(m.duration * rate);
      int64_t at = t.samples;
      if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
        double pts = static_cast<double>(frame->best_effort_timestamp) * av_q2d(ic->streams[t.index]->time_base);
        if (std::isfinite(pts)) at = std::llround(std::clamp(pts - videoStart, -m.duration - 1, m.duration) * rate);
      }
      if (at > t.samples) {
        t.builder->pushSilence(static_cast<size_t>(at - t.samples));
        t.samples = at;
      }
      int64_t skip = t.samples - at;
      int64_t count = std::min(frame->nb_samples - skip, limit - t.samples);
      if (count > 0) {
        peaks(frame, mono);
        t.builder->push(mono.data() + skip, static_cast<size_t>(count));
        t.samples += count;
      }
      av_frame_unref(frame);
    }
  };
  while (pkt && frame && !stopped(stop) && av_read_frame(ic, pkt) >= 0) {
    for (auto& t : tracks) {
      if (t.ctx && pkt->stream_index == t.index && avcodec_send_packet(t.ctx, pkt) == 0) drain(t);
    }
    av_packet_unref(pkt);
  }
  for (auto& t : tracks) {
    if (!t.ctx) continue;
    avcodec_send_packet(t.ctx, nullptr);
    drain(t);
    *t.wave = t.builder->take();
    avcodec_free_context(&t.ctx);
  }
  av_frame_free(&frame);
  av_packet_free(&pkt);
}

}  // namespace

MediaInfo probe(const std::wstring& path, bool waves, const std::atomic<bool>* stop) {
  MediaInfo m;
  if (stopped(stop)) return m;
  AVFormatContext* raw = avformat_alloc_context();
  if (!raw) {
    m.error = L"内存不足，无法读取素材。";
    return m;
  }
  if (stop) {
    raw->interrupt_callback.callback = [](void* p) -> int { return stopped(static_cast<std::atomic<bool>*>(p)); };
    raw->interrupt_callback.opaque = const_cast<std::atomic<bool>*>(stop);
  }
  if (avformat_open_input(&raw, ui::narrow(path).c_str(), nullptr, nullptr) < 0) {
    m.error = L"打不开这个文件。";
    return m;
  }
  std::unique_ptr<AVFormatContext, InputCloser> ic(raw);
  if (avformat_find_stream_info(raw, nullptr) < 0) {
    m.error = L"读不懂这个文件。";
    return m;
  }
  int vi = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (vi < 0) {
    m.error = L"文件里没有画面。";
    return m;
  }
  AVStream* st = raw->streams[vi];
  const AVCodecParameters* par = st->codecpar;
  m.codec = avcodec_get_name(par->codec_id);
  m.width = par->width;
  m.height = par->height;
  m.bitrate = par->bit_rate;
  m.bFrames = par->video_delay > 0;
  if (par->extradata && par->extradata_size > 0) m.extradata.assign(par->extradata, par->extradata + par->extradata_size);
  AVRational fr = st->r_frame_rate.num > 0 ? st->r_frame_rate : st->avg_frame_rate;
  if (fr.num > 0 && fr.den > 0) m.fps = av_q2d(fr);
  const AVPacketSideData* sd =
      av_packet_side_data_get(par->coded_side_data, par->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
  if (sd && sd->size >= 9 * sizeof(int32_t)) {
    double a = -av_display_rotation_get(reinterpret_cast<const int32_t*>(sd->data));
    if (std::isfinite(a)) {
      int r = static_cast<int>(std::lround(a / 90.0)) * 90;
      m.rotation = ((r % 360) + 360) % 360;
    }
  }

  // The frames, from the container's index (MP4: the sample tables) or else by reading packets.
  double tb = av_q2d(st->time_base);
  if (!(tb > 0) || !std::isfinite(tb) || m.width <= 0 || m.height <= 0) {
    m.error = L"视频的尺寸或时间信息不完整。";
    return m;
  }
  std::vector<std::pair<int64_t, bool>> ts;
  int entries = avformat_index_get_entries_count(st);
  if (entries > 0 && !m.bFrames) {
    ts.reserve(static_cast<size_t>(entries));
    for (int i = 0; i < entries && !stopped(stop); ++i) {
      const AVIndexEntry* e = avformat_index_get_entry(st, i);
      if (!e || e->timestamp == AV_NOPTS_VALUE || (e->flags & AVINDEX_DISCARD_FRAME)) continue;
      ts.emplace_back(e->timestamp, (e->flags & AVINDEX_KEYFRAME) != 0);
    }
  } else {
    for (unsigned i = 0; i < raw->nb_streams; ++i) raw->streams[i]->discard = static_cast<int>(i) == vi ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    AVPacket* pkt = av_packet_alloc();
    while (pkt && !stopped(stop) && av_read_frame(raw, pkt) >= 0) {
      if (pkt->stream_index == vi && pkt->pts != AV_NOPTS_VALUE) ts.emplace_back(pkt->pts, (pkt->flags & AV_PKT_FLAG_KEY) != 0);
      av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
  }
  if (stopped(stop)) return m;
  if (ts.empty()) {
    m.error = L"文件里没有画面。";
    return m;
  }
  std::sort(ts.begin(), ts.end());
  int64_t first = ts.front().first;
  double videoStart = static_cast<double>(first) * tb;
  m.firstPts = first;
  m.tbNum = st->time_base.num;
  m.tbDen = st->time_base.den;
  m.frames.reserve(ts.size());
  m.keys.reserve(ts.size());
  for (const auto& [t, key] : ts) {
    double frameTime = (static_cast<double>(t) - static_cast<double>(first)) * tb;
    if (!m.frames.empty() && frameTime == m.frames.back()) {
      if (key) m.keys.back() = 1;
      continue;
    }
    m.frames.push_back(frameTime);
    m.keys.push_back(key ? 1 : 0);
  }
  m.keys.front() = 1;  // decoding starts there in any case
  double last = m.frames.back();
  double step = m.frames.size() >= 2 ? last - m.frames[m.frames.size() - 2] : 1.0 / m.fps;
  // The end: where the stream says it ends, if that fits the last frame, else one frame after it.
  double streamEnd = 0;
  if (st->duration > 0) {
    int64_t s0 = st->start_time != AV_NOPTS_VALUE ? st->start_time : first;
    streamEnd = (static_cast<double>(s0) + static_cast<double>(st->duration)) * tb - videoStart;
  }
  m.duration = streamEnd > last + 1e-4 && streamEnd < last + 2 * step + 0.5 ? streamEnd : last + step;
  if (!std::isfinite(m.duration) || m.duration <= 0 || m.duration > 1e8) {
    m.error = L"视频时长异常，无法读取。";
    return m;
  }
  if (m.bitrate <= 0 && raw->pb) {
    int64_t bytes = avio_size(raw->pb);
    if (bytes > 0) m.bitrate = static_cast<int64_t>(static_cast<double>(bytes) * 8 / m.duration * 0.95);
  }

  // Sound: the default track is the main one (in merged files the PC microphone), another one
  // is the phone's own sound.
  std::vector<int> audio;
  for (unsigned i = 0; i < raw->nb_streams; ++i) {
    if (raw->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) audio.push_back(static_cast<int>(i));
  }
  for (int i : audio) {
    if (m.pcAudio < 0 && (raw->streams[i]->disposition & AV_DISPOSITION_DEFAULT)) m.pcAudio = i;
  }
  if (m.pcAudio < 0 && !audio.empty()) m.pcAudio = audio.front();
  for (int i : audio) {
    if (m.phoneAudio < 0 && i != m.pcAudio) m.phoneAudio = i;
  }
  if (waves && !stopped(stop)) readWaves(raw, videoStart, m, stop);
  if (stopped(stop)) return m;
  m.ok = true;
  return m;
}

}  // namespace media
