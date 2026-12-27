#include "media/Thumbnails.h"

#include <algorithm>
#include <cmath>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libswscale/swscale.h>
}
#pragma warning(pop)

namespace media {
namespace {

class Reader {
 public:
  ~Reader() {
    close();
    av_frame_free(&frame_);
    av_packet_free(&packet_);
    sws_freeContext(scaler_);
  }

  void close() {
    avcodec_free_context(&decoder_);
    avformat_close_input(&input_);
    path_.clear();
  }

  void read(const std::wstring& path, int64_t us, const std::atomic<bool>& quit,
            std::vector<uint32_t>& pixels, int& width, int& height) {
    if (!frame_ || !packet_ || ((!decoder_ || path_ != path) && !open(path))) return;
    auto* st = input_->streams[video_];
    int64_t first = st->start_time == AV_NOPTS_VALUE ? 0 : st->start_time;
    int64_t pts = first + av_rescale_q(us, AVRational{1, 1000000}, st->time_base);
    if (used_ || us > 0) {
      if (av_seek_frame(input_, video_, pts, AVSEEK_FLAG_BACKWARD) < 0) return;
      avcodec_flush_buffers(decoder_);
    }
    used_ = true;
    bool eof = false;
    while (!quit) {
      int r = avcodec_receive_frame(decoder_, frame_);
      if (r == 0) {
        auto at = frame_->best_effort_timestamp;
        bool hit = us == 0 || at == AV_NOPTS_VALUE || at >= pts;
        if (hit) scale(pixels, width, height);
        av_frame_unref(frame_);
        if (hit) return;
        continue;
      }
      if (r != AVERROR(EAGAIN) || eof) break;
      if (av_read_frame(input_, packet_) < 0) {
        avcodec_send_packet(decoder_, nullptr);
        eof = true;
      } else {
        if (packet_->stream_index == video_) avcodec_send_packet(decoder_, packet_);
        av_packet_unref(packet_);
      }
    }
  }

 private:
  bool open(const std::wstring& path) {
    close();
    if (avformat_open_input(&input_, ui::narrow(path).c_str(), nullptr, nullptr) < 0) return false;
    const AVCodec* codec = nullptr;
    video_ = av_find_best_stream(input_, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    // MP4 already has decoder parameters in the header. Probing each 4K file also decodes
    // several frames, even when the view only needs its cover.
    if (video_ < 0 || !codec || input_->streams[video_]->codecpar->width <= 0 ||
        input_->streams[video_]->codecpar->extradata_size == 0) {
      if (avformat_find_stream_info(input_, nullptr) < 0) return false;
      video_ = av_find_best_stream(input_, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    }
    if (video_ < 0 || !codec) return false;
    for (unsigned i = 0; i < input_->nb_streams; ++i)
      if (static_cast<int>(i) != video_) input_->streams[i]->discard = AVDISCARD_ALL;
    auto* par = input_->streams[video_]->codecpar;
    decoder_ = avcodec_alloc_context3(codec);
    if (!decoder_ || avcodec_parameters_to_context(decoder_, par) < 0) return false;
    decoder_->thread_count = 2;
    decoder_->thread_type = FF_THREAD_SLICE;
    decoder_->skip_loop_filter = AVDISCARD_ALL;
    if (avcodec_open2(decoder_, codec, nullptr) < 0) return false;
    rotation_ = 0;
    auto* side = av_packet_side_data_get(par->coded_side_data, par->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    if (side && side->size >= sizeof(int32_t) * 9) {
      double a = -av_display_rotation_get(reinterpret_cast<const int32_t*>(side->data));
      if (std::isfinite(a)) rotation_ = (static_cast<int>(std::lround(a / 90.0)) + 4) % 4;
    }
    path_ = path;
    used_ = false;
    return true;
  }

  void scale(std::vector<uint32_t>& pixels, int& width, int& height) {
    if (frame_->width <= 0 || frame_->height <= 0) return;
    double k = 192.0 / std::max(frame_->width, frame_->height);
    int w = std::max(1, static_cast<int>(std::lround(frame_->width * k)));
    int h = std::max(1, static_cast<int>(std::lround(frame_->height * k)));
    scaler_ = sws_getCachedContext(scaler_, frame_->width, frame_->height, static_cast<AVPixelFormat>(frame_->format),
                                   w, h, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    if (!scaler_) return;
    std::vector<uint32_t> buf(static_cast<size_t>(w) * h + 32);
    uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(buf.data())};
    int stride[4] = {4 * w};
    int result = sws_scale(scaler_, frame_->data, frame_->linesize, 0, frame_->height, dst, stride);
    if (result < 0) {
      ui::log(ui::fmt(L"Thumbnail: scaling failed (%d)", result));
      return;
    }
    width = rotation_ % 2 ? h : w;
    height = rotation_ % 2 ? w : h;
    pixels.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        int dx = rotation_ == 1 ? h - 1 - y : rotation_ == 2 ? w - 1 - x : rotation_ == 3 ? y : x;
        int dy = rotation_ == 1 ? x : rotation_ == 2 ? h - 1 - y : rotation_ == 3 ? w - 1 - x : y;
        pixels[dy * width + dx] = buf[y * w + x];
      }
    }
  }

  std::wstring path_;
  AVFormatContext* input_ = nullptr;
  AVCodecContext* decoder_ = nullptr;
  AVFrame* frame_ = av_frame_alloc();
  AVPacket* packet_ = av_packet_alloc();
  SwsContext* scaler_ = nullptr;
  int video_ = -1, rotation_ = 0;
  bool used_ = false;
};

}  // namespace

Thumbnails::Thumbnails(std::function<void()> notify) : notify_(std::move(notify)), worker_([this] { work(); }) {}

Thumbnails::~Thumbnails() {
  {
    std::lock_guard lk(mutex_);
    quit_ = true;
  }
  cv_.notify_all();
  worker_.join();
}

void Thumbnails::clear() {
  ++revision_;
  pending_.clear();
  cache_.clear();
  std::lock_guard lk(mutex_);
  queue_.clear();
  covers_.clear();
}

void Thumbnails::work() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  Reader reader;
  unsigned revision = 0;
  while (!quit_) {
    Result out;
    {
      std::unique_lock lk(mutex_);
      if (queue_.empty() && covers_.empty()) {
        lk.unlock();
        reader.close();
        lk.lock();
      }
      cv_.wait(lk, [&] { return quit_ || !queue_.empty() || !covers_.empty(); });
      if (quit_) break;
      auto& q = queue_.empty() ? covers_ : queue_;
      out.key = std::move(q.front());
      q.pop_front();
    }
    if (revision != out.key.revision) reader.close();
    revision = out.key.revision;
    reader.read(out.key.path, out.key.us, quit_, out.pixels, out.w, out.h);
    if (out.pixels.empty() && !quit_) ui::log(ui::fmt(L"Thumbnail: no pixels at %lld us", out.key.us));
    bool post;
    {
      std::lock_guard lk(mutex_);
      post = done_.empty();
      done_.push_back(std::move(out));
    }
    if (post) notify_();
  }
}

void Thumbnails::receive() {
  std::vector<Result> done;
  {
    std::lock_guard lk(mutex_);
    done.swap(done_);
  }
  for (auto& r : done) {
    if (r.key.revision != revision_) continue;
    pending_.erase(r.key);
    auto& entry = cache_[r.key];
    entry.data = std::move(r);
    entry.used = ++use_;
  }
  while (cache_.size() > 320) {
    auto oldest = std::min_element(cache_.begin(), cache_.end(),
                                   [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
    cache_.erase(oldest);
  }
}

bool Thumbnails::draw(ui::Canvas& c, const std::wstring& path, double seconds, ui::Rect dest, bool timeline) {
  auto visible = dest.intersect(c.clipRect());
  if (path.empty() || dest.w < 1 || dest.h < 1 || visible.w <= 0 || visible.h <= 0) return false;
  Key key{path, std::llround(seconds * 1e6), revision_};
  auto it = cache_.find(key);
  if (it == cache_.end()) {
    if (pending_.size() < 80 && pending_.insert(key).second) {
      std::lock_guard lk(mutex_);
      (timeline ? queue_ : covers_).push_back(key);
      cv_.notify_one();
    }
    return false;
  }
  auto& entry = it->second;
  entry.used = ++use_;
  auto& r = entry.data;
  if (!entry.bitmap && !r.pixels.empty()) {
    auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    HRESULT hr = c.dc()->CreateBitmap(D2D1::SizeU(r.w, r.h), r.pixels.data(), 4 * r.w, &props, &entry.bitmap);
    if (FAILED(hr)) ui::log(ui::fmt(L"Thumbnail: bitmap creation failed (%08X)", static_cast<unsigned>(hr)));
    std::vector<uint32_t>().swap(r.pixels);
  }
  if (!entry.bitmap) return false;
  float k = std::max(dest.w / r.w, dest.h / r.h);
  c.pushClip(dest);
  c.bitmap(entry.bitmap.Get(), {dest.cx() - k * r.w / 2, dest.cy() - k * r.h / 2, k * r.w, k * r.h});
  c.popClip();
  return true;
}

size_t Thumbnails::ready() const {
  return std::count_if(cache_.begin(), cache_.end(), [](const auto& item) { return item.second.bitmap != nullptr; });
}

}  // namespace media
