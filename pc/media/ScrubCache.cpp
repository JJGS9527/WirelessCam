#include "media/ScrubCache.h"

#include "media/Player.h"
#include "ui/Base.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}
#pragma warning(pop)

namespace media {
namespace {

using Times = std::vector<double>;
constexpr int kWindow = 3200;
constexpr size_t kBudget = 80 * 1024 * 1024;

struct Key {
  std::weak_ptr<const Times> source;
  int frame;
  bool operator<(const Key& k) const {
    if (source.owner_before(k.source)) return true;
    if (k.source.owner_before(source)) return false;
    return frame < k.frame;
  }
};

struct Picture {
  AVPacket* packet = av_packet_alloc();
  AVColorSpace colorspace = AVCOL_SPC_UNSPECIFIED;
  ~Picture() { av_packet_free(&packet); }
};
using PicturePtr = std::shared_ptr<Picture>;

struct Span {
  const PlayClip* clip;
  int begin, end;
  double distance;
};

int lower(const Times& times, double t) {
  return static_cast<int>(std::lower_bound(times.begin(), times.end(), t - 1e-6) - times.begin());
}

// Only material *used* on the timeline, capped by frame count even for a
// multi-hour source. Prefer ranges near the current playhead.
std::vector<Span> plan(const std::vector<PlayClip>& clips, double at) {
  int64_t count = 0, center = 0;
  double start = 0;
  for (const auto& c : clips) {
    if (c.frames && !c.path.empty()) {
      const auto& f = *c.frames;
      int first = lower(f, c.in), end = lower(f, c.out);
      if (start <= at) center = count + std::clamp(lower(f, c.in + at - start), first, end) - first;
      count += end - first;
    }
    start += c.out - c.in;
  }
  int64_t skip = std::clamp<int64_t>(center - kWindow / 2, 0, std::max<int64_t>(0, count - kWindow));
  int remaining = kWindow;
  start = 0;
  std::vector<Span> result;
  for (const auto& c : clips) {
    if (remaining == 0) break;
    if (c.frames && !c.path.empty()) {
      const auto& f = *c.frames;
      int first = lower(f, c.in), end = lower(f, c.out);
      int omit = static_cast<int>(std::min<int64_t>(skip, end - first));
      skip -= omit;
      first += omit;
      while (first < end && remaining) {
        int last = first + std::min({end - first, remaining, 120});
        if (last < end && c.keys && c.keys->size() == f.size()) {
          for (int i = last; i > first + 45; --i) {
            if ((*c.keys)[i]) { last = i; break; }
          }
        }
        double t = c.in + at - start;
        result.push_back({&c, first, last, std::max({0., f[first] - t, t - f[last - 1]})});
        remaining -= last - first;
        first = last;
      }
    }
    start += c.out - c.in;
  }
  std::stable_sort(result.begin(), result.end(), [](const Span& a, const Span& b) { return a.distance < b.distance; });
  return result;
}

// A long seek on the UI's D3D context can also block the sidebar's readback.
// The prefetch worker and cold jumps have independent software readers.
class Builder {
 public:
  explicit Builder(bool interactive = false) : interactive_(interactive) {}
  ~Builder() {
    close();
    av_frame_free(&input_);
    av_frame_free(&scaled_);
    av_packet_free(&packet_);
    avcodec_free_context(&encoder_);
    sws_freeContext(scale_);
  }

  template<class Cancel, class Store>
  void fill(const Span& s, Cancel cancel, Store store) {
    decode(s, cancel, [&](int i) {
      auto p = pack();
      return p && store(Key{s.clip->frames, i}, std::move(p));
    });
  }

  bool jump(const Span& s, AVFrame* result, const std::function<bool()>& cancel) {
    bool ok = false;
    decode(s, cancel, [&](int) {
      av_frame_unref(result);
      av_frame_move_ref(result, input_);
      ok = true;
      return false;
    });
    return ok;
  }

  void release() { close(); }

 private:
  template<class Cancel, class Output>
  void decode(const Span& s, Cancel cancel, Output output) {
    const auto& c = *s.clip;
    if (!input_ || !scaled_ || !packet_ || cancel()) return;
    if ((!decoder_ || path_ != c.path) && !open(c.path)) return;
    const auto& times = *c.frames;
    auto* st = file_->streams[video_];
    const double tb = av_q2d(st->time_base);
    if (!(tb > 0) || !std::isfinite(tb) || cancel()) return;
    int64_t ts = c.firstPts + std::llround(times[s.begin] / tb);
    if (av_seek_frame(file_, video_, ts, AVSEEK_FLAG_BACKWARD) < 0) return;
    avcodec_flush_buffers(decoder_);
    bool drain = false;
    while (!cancel()) {
      int status = avcodec_receive_frame(decoder_, input_);
      if (status == AVERROR(EAGAIN) && !drain) {
        if (av_read_frame(file_, packet_) < 0) {
          drain = true;
          avcodec_send_packet(decoder_, nullptr);
        } else {
          int r = packet_->stream_index == video_ ? avcodec_send_packet(decoder_, packet_) : 0;
          av_packet_unref(packet_);
          if (r < 0) break;
        }
        continue;
      }
      if (status < 0) break;
      auto pts = input_->best_effort_timestamp == AV_NOPTS_VALUE ? input_->pts : input_->best_effort_timestamp;
      if (pts == AV_NOPTS_VALUE) continue;
      double time = (static_cast<double>(pts) - c.firstPts) * tb;
      int i = lower(times, time);
      if (i >= s.end) break;
      if (i >= s.begin && std::abs(times[i] - time) <= 1e-6 && !cancel()) {
        if (!output(i)) break;
      }
      if (i == s.end - 1) break;
    }
    av_frame_unref(input_);
  }

  void close() {
    avcodec_free_context(&decoder_);
    avformat_close_input(&file_);
    path_.clear();
  }

  bool open(const std::wstring& path) {
    close();
    if (avformat_open_input(&file_, ui::narrow(path).c_str(), nullptr, nullptr) < 0) return false;
    const AVCodec* codec = nullptr;
    video_ = av_find_best_stream(file_, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (video_ < 0 || !codec) return false;
    auto* params = file_->streams[video_]->codecpar;
    if (params->codec_id != AV_CODEC_ID_H264 && params->codec_id != AV_CODEC_ID_HEVC) return false;
    for (unsigned i = 0; i < file_->nb_streams; ++i)
      if (static_cast<int>(i) != video_) file_->streams[i]->discard = AVDISCARD_ALL;
    decoder_ = avcodec_alloc_context3(codec);
    if (!decoder_ || avcodec_parameters_to_context(decoder_, params) < 0) return false;
    decoder_->thread_count = std::clamp(static_cast<int>(std::thread::hardware_concurrency() / 4), 1, 3);
    // Only the transient long-jump picture uses fast decoding. The paused
    // picture still comes from the main decoder without these flags.
    if (interactive_) {
      decoder_->skip_loop_filter = AVDISCARD_ALL;
      decoder_->flags2 |= AV_CODEC_FLAG2_FAST;
    }
    decoder_->pkt_timebase = file_->streams[video_]->time_base;
    if (avcodec_open2(decoder_, codec, nullptr) < 0) return false;
    path_ = path;
    return true;
  }

  bool prepare(int w, int h) {
    if (encoder_ && encoder_->width == w && encoder_->height == h && scaled_->data[0]) return true;
    avcodec_free_context(&encoder_);
    av_frame_unref(scaled_);
    auto* codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!codec || !(encoder_ = avcodec_alloc_context3(codec))) return false;
    encoder_->width = w;
    encoder_->height = h;
    encoder_->pix_fmt = AV_PIX_FMT_YUV420P;
    encoder_->color_range = AVCOL_RANGE_JPEG;
    encoder_->time_base = {1, 30};
    encoder_->thread_count = 1;
    encoder_->flags |= AV_CODEC_FLAG_QSCALE;
    encoder_->global_quality = FF_QP2LAMBDA * 4;
    if (avcodec_open2(encoder_, codec, nullptr) < 0) return false;
    scaled_->width = w;
    scaled_->height = h;
    scaled_->format = encoder_->pix_fmt;
    scaled_->quality = encoder_->global_quality;
    scaled_->color_range = AVCOL_RANGE_JPEG;
    return av_frame_get_buffer(scaled_, 32) >= 0;
  }

  PicturePtr pack() {
    int w = input_->width, h = input_->height;
    if (w <= 0 || h <= 0) return {};
    double k = std::min({1., 512. / std::max(w, h), 384. / std::min(w, h)});
    int ow = std::max(2, static_cast<int>(std::lround(w*k)) & ~1);
    int oh = std::max(2, static_cast<int>(std::lround(h*k)) & ~1);
    if (!prepare(ow, oh) || av_frame_make_writable(scaled_) < 0) return {};
    scale_ = sws_getCachedContext(scale_, w, h, static_cast<AVPixelFormat>(input_->format),
                                  ow, oh, AV_PIX_FMT_YUV420P, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    if (!scale_) return {};
    const int* coeffs = sws_getCoefficients(SWS_CS_DEFAULT);
    sws_setColorspaceDetails(scale_, coeffs, input_->color_range == AVCOL_RANGE_JPEG, coeffs, 1, 0, 1 << 16, 1 << 16);
    if (sws_scale(scale_, input_->data, input_->linesize, 0, h, scaled_->data, scaled_->linesize) != oh) return {};
    auto picture = std::make_shared<Picture>();
    picture->colorspace = input_->colorspace == AVCOL_SPC_UNSPECIFIED && h >= 720 ? AVCOL_SPC_BT709 : input_->colorspace;
    scaled_->pts = ++serial_;
    if (!picture->packet || avcodec_send_frame(encoder_, scaled_) < 0 ||
        avcodec_receive_packet(encoder_, picture->packet) < 0) return {};
    return picture;
  }

  std::wstring path_;
  bool interactive_ = false;
  int video_ = -1;
  int64_t serial_ = 0;
  AVFormatContext* file_ = nullptr;
  AVCodecContext *decoder_ = nullptr, *encoder_ = nullptr;
  AVPacket* packet_ = av_packet_alloc();
  AVFrame *input_ = av_frame_alloc(), *scaled_ = av_frame_alloc();
  SwsContext* scale_ = nullptr;
};
}  // namespace

struct ScrubCache::Impl {
  std::mutex mutex;
  std::condition_variable cv;
  std::atomic<uint64_t> revision{0};
  bool stop = false, enabled = false;
  double target = 0;
  std::vector<PlayClip> clips;
  std::map<Key, PicturePtr> pictures;
  std::deque<Key> order;
  size_t bytes = 0;
  AVCodecContext* decoder = nullptr;  // player video thread only
  Builder foreground{true};
  std::thread worker;

  Impl() : worker([this] { work(); }) {}
  ~Impl() {
    {
      std::lock_guard lk(mutex);
      stop = true;
      ++revision;
    }
    cv.notify_one();
    worker.join();
    avcodec_free_context(&decoder);
  }

  void work() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    uint64_t seen = 0;
    for (;;) {
      std::vector<PlayClip> snapshot;
      double at;
      {
        std::unique_lock lk(mutex);
        cv.wait(lk, [&] { return stop || (enabled && seen != revision); });
        if (stop) return;
        seen = revision;
        if (cv.wait_for(lk, std::chrono::milliseconds(270), [&] { return seen != revision; })) continue;
        snapshot = clips;
        at = target;
      }
      Builder builder;
      auto cancelled = [&] { return seen != revision; };
      auto put = [&](const Key& key, PicturePtr picture) {
        std::lock_guard lk(mutex);
        if (cancelled()) return false;
        if (pictures.contains(key)) return true;
        bytes += picture->packet->size;
        order.push_back(key);
        pictures.emplace(key, std::move(picture));
        while (bytes > kBudget || pictures.size() > kWindow) {
          auto old = pictures.find(order.front());
          bytes -= old->second->packet->size;
          pictures.erase(old);
          order.pop_front();
        }
        return true;
      };
      for (auto span : plan(snapshot, at)) {
        if (cancelled()) break;
        {
          std::lock_guard lk(mutex);
          while (span.begin < span.end && pictures.contains({span.clip->frames, span.begin})) ++span.begin;
        }
        if (span.begin < span.end) builder.fill(span, cancelled, put);
      }
    }
  }
};

ScrubCache::ScrubCache() : impl_(std::make_unique<Impl>()) {}
ScrubCache::~ScrubCache() = default;

void ScrubCache::reset(const std::vector<PlayClip>& clips, double at) {
  auto& p = *impl_;
  std::lock_guard lk(p.mutex);
  p.clips = clips;
  p.target = at;
  ++p.revision;
  if (clips.empty()) {
    p.pictures.clear();
    p.order.clear();
    p.bytes = 0;
  }
  p.cv.notify_one();
}

void ScrubCache::focus(double at) {
  auto& p = *impl_;
  std::lock_guard lk(p.mutex);
  if (std::abs(p.target - at) < 15) return;
  p.target = at;
  ++p.revision;
  p.cv.notify_one();
}

void ScrubCache::enable(bool enabled, double at) {
  auto& p = *impl_;
  std::lock_guard lk(p.mutex);
  if (p.enabled == enabled) return;
  p.enabled = enabled;
  if (enabled) p.target = at;
  ++p.revision;
  p.cv.notify_one();
}

bool ScrubCache::contains(const PlayClip& clip, int index) const {
  std::lock_guard lk(impl_->mutex);
  return impl_->pictures.contains({clip.frames, index});
}

bool ScrubCache::jump(const PlayClip& clip, int index, AVFrame* frame, const std::function<bool()>& cancel) {
  return impl_->foreground.jump({&clip, index, index + 1, 0}, frame, cancel);
}

void ScrubCache::endJump() { impl_->foreground.release(); }

bool ScrubCache::read(const PlayClip& clip, int index, AVFrame* frame) {
  auto& p = *impl_;
  PicturePtr picture;
  {
    std::lock_guard lk(p.mutex);
    auto it = p.pictures.find({clip.frames, index});
    if (it == p.pictures.end()) return false;
    picture = it->second;
  }
  if (!p.decoder) {
    auto* codec = avcodec_find_decoder(AV_CODEC_ID_MJPEG);
    if (!codec || !(p.decoder = avcodec_alloc_context3(codec))) return false;
    p.decoder->thread_count = 1;
    if (avcodec_open2(p.decoder, codec, nullptr) < 0) {
      avcodec_free_context(&p.decoder);
      return false;
    }
  }
  if (avcodec_send_packet(p.decoder, picture->packet) < 0 || avcodec_receive_frame(p.decoder, frame) < 0) {
    avcodec_flush_buffers(p.decoder);
    return false;
  }
  frame->colorspace = picture->colorspace;
  frame->color_range = AVCOL_RANGE_JPEG;
  return true;
}

}  // namespace media
