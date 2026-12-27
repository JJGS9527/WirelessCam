#include "media/SoundReader.h"

#include "ui/Base.h"

#include <algorithm>
#include <cmath>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}
#pragma warning(pop)

namespace media {

namespace {
constexpr int64_t kFade = 240;  // samples (5 ms)

// The two end timestamps are rounded independently when a clip is split.
// Reuse the decoder only for a continuous stretch of the same source track.
bool continuous(const SoundClip& left, const SoundClip& right) {
  return left.stream >= 0 && left.stream == right.stream && left.path == right.path &&
         left.videoStart == right.videoStart && left.samples > 0 && right.samples > 0 &&
         std::abs((right.in - left.in) * SoundReader::kRate - static_cast<double>(left.samples)) <= 1.0001;
}
}

SoundReader::SoundReader(std::vector<SoundClip> clips) : frame_(av_frame_alloc()), pkt_(av_packet_alloc()) {
  clips_.reserve(clips.size());
  for (auto& c : clips) {
    if (!clips_.empty() && continuous(clips_.back(), c) && clips_.back().gain == c.gain) {
      // A plain split should be inaudible on both playback and export.
      clips_.back().samples += c.samples;
      total_ += c.samples;
    } else {
      starts_.push_back(total_);
      total_ += std::max<int64_t>(0, c.samples);
      clips_.push_back(std::move(c));
    }
  }
}

SoundReader::~SoundReader() {
  close();
  av_frame_free(&frame_);
  av_packet_free(&pkt_);
}

void SoundReader::close() {
  if (swr_) swr_free(&swr_);
  if (dec_) avcodec_free_context(&dec_);
  if (ic_) avformat_close_input(&ic_);
  l_.clear();
  r_.clear();
}

void SoundReader::seek(int64_t sample) {
  sample = std::clamp<int64_t>(sample, 0, total_);
  int c = 0;
  while (c + 1 < static_cast<int>(clips_.size()) && starts_[static_cast<size_t>(c) + 1] <= sample) ++c;
  if (clips_.empty()) return;
  open(c, sample - starts_[static_cast<size_t>(c)]);
}

void SoundReader::open(int c, int64_t offset) {
  close();
  clip_ = c;
  pos_ = offset;
  started_ = false;
  ended_ = true;  // silence unless the sound opens
  const SoundClip& sc = clips_[static_cast<size_t>(c)];
  if (sc.stream < 0 || offset >= sc.samples) return;
  if (avformat_open_input(&ic_, ui::narrow(sc.path).c_str(), nullptr, nullptr) < 0) return;
  // MP4 already supplies AAC configuration in its track header. Probing
  // every stream here can synchronously decode 4K video on the audio thread.
  const auto* header = sc.stream < static_cast<int>(ic_->nb_streams) ? ic_->streams[sc.stream]->codecpar : nullptr;
  const bool known = header && header->codec_type == AVMEDIA_TYPE_AUDIO && header->codec_id == AV_CODEC_ID_AAC &&
                     header->extradata_size > 0 && header->ch_layout.nb_channels > 0 && header->sample_rate > 0;
  if ((!known && avformat_find_stream_info(ic_, nullptr) < 0) || sc.stream >= static_cast<int>(ic_->nb_streams)) {
    close();
    return;
  }
  for (unsigned i = 0; i < ic_->nb_streams; ++i) ic_->streams[i]->discard = static_cast<int>(i) == sc.stream ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  AVStream* st = ic_->streams[sc.stream];
  const AVCodec* d = avcodec_find_decoder(st->codecpar->codec_id);
  dec_ = d ? avcodec_alloc_context3(d) : nullptr;
  if (!dec_ || avcodec_parameters_to_context(dec_, st->codecpar) < 0 || avcodec_open2(dec_, d, nullptr) < 0) {
    close();
    return;
  }
  AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
  if (swr_alloc_set_opts2(&swr_, &stereo, AV_SAMPLE_FMT_FLTP, kRate, &dec_->ch_layout, dec_->sample_fmt, dec_->sample_rate, 0,
                          nullptr) < 0 ||
      swr_init(swr_) < 0) {
    close();
    return;
  }
  target_ = sc.in + static_cast<double>(offset) / kRate;
  double at = target_ + sc.videoStart - 0.5;
  av_seek_frame(ic_, sc.stream, std::max<int64_t>(0, std::llround(at / av_q2d(st->time_base))), AVSEEK_FLAG_BACKWARD);
  avcodec_flush_buffers(dec_);
  ended_ = false;
}

size_t SoundReader::read(float* l, float* r, size_t n) {
  size_t done = 0;
  while (done < n) {
    if (clip_ < 0 || pos_ >= clips_[static_cast<size_t>(clip_)].samples) {
      if (clip_ + 1 >= static_cast<int>(clips_.size())) break;
      if (clip_ >= 0 && ic_ && dec_ && started_ &&
          continuous(clips_[static_cast<size_t>(clip_)], clips_[static_cast<size_t>(clip_) + 1])) {
        // A gain change still uses the per-clip ramps below, but the next
        // sample may already be in the resampler FIFO.
        ++clip_;
        pos_ = 0;
      } else {
        open(clip_ + 1, 0);
      }
      continue;
    }
    if (l_.empty() && !ended_) {
      decodeMore();
      continue;
    }
    float a = 0, b = 0;
    if (!l_.empty()) {
      a = l_.front();
      b = r_.front();
      l_.pop_front();
      r_.pop_front();
    }
    int64_t total = clips_[static_cast<size_t>(clip_)].samples;
    float g = 1.f;
    if (pos_ < kFade) g = static_cast<float>((static_cast<double>(pos_) + 0.5) / kFade);
    if (total - pos_ <= kFade) g = std::min(g, static_cast<float>((static_cast<double>(total - pos_) - 0.5) / kFade));
    g *= clips_[static_cast<size_t>(clip_)].gain;
    l[done] = std::clamp(a * g, -1.f, 1.f);
    r[done] = std::clamp(b * g, -1.f, 1.f);
    ++done;
    ++pos_;
  }
  return done;
}

void SoundReader::take(const AVFrame* f) {
  int maxOut = swr_get_out_samples(swr_, f ? f->nb_samples : 0);
  if (maxOut <= 0) return;
  tmpL_.resize(static_cast<size_t>(maxOut));
  tmpR_.resize(static_cast<size_t>(maxOut));
  uint8_t* out[2] = {reinterpret_cast<uint8_t*>(tmpL_.data()), reinterpret_cast<uint8_t*>(tmpR_.data())};
  int got = swr_convert(swr_, out, maxOut, f ? const_cast<const uint8_t**>(f->extended_data) : nullptr, f ? f->nb_samples : 0);
  for (int i = 0; i < got; ++i) {
    if (skip_ > 0) {
      --skip_;
      continue;
    }
    l_.push_back(tmpL_[static_cast<size_t>(i)]);
    r_.push_back(tmpR_[static_cast<size_t>(i)]);
  }
}

void SoundReader::receive() {
  const SoundClip& sc = clips_[static_cast<size_t>(clip_)];
  while (avcodec_receive_frame(dec_, frame_) == 0) {
    if (!started_) {
      started_ = true;
      // Line the sound up with the start: drop what is before it, or wait in silence if the
      // track starts after it.
      int64_t pts = frame_->best_effort_timestamp;
      double t = pts != AV_NOPTS_VALUE ? static_cast<double>(pts) * av_q2d(ic_->streams[sc.stream]->time_base) - sc.videoStart : 0.0;
      double d = target_ - t;
      if (d >= 0) {
        skip_ = std::llround(d * kRate);
      } else {
        skip_ = 0;
        for (int64_t i = std::llround(-d * kRate); i > 0; --i) {
          l_.push_back(0.f);
          r_.push_back(0.f);
        }
      }
    }
    take(frame_);
    av_frame_unref(frame_);
  }
}

void SoundReader::decodeMore() {
  const SoundClip& sc = clips_[static_cast<size_t>(clip_)];
  for (;;) {
    if (av_read_frame(ic_, pkt_) < 0) {
      avcodec_send_packet(dec_, nullptr);
      receive();
      take(nullptr);
      ended_ = true;
      return;
    }
    bool ours = pkt_->stream_index == sc.stream;
    if (ours) avcodec_send_packet(dec_, pkt_);
    av_packet_unref(pkt_);
    if (ours) {
      receive();
      return;
    }
  }
}

}  // namespace media
