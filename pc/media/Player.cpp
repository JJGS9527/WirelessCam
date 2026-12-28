#include "media/Player.h"

#include "media/SoundReader.h"
#include "ui/Base.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#pragma warning(pop)

namespace media {

namespace {

double qpcFreq() {
  static const double f = [] {
    LARGE_INTEGER x;
    QueryPerformanceFrequency(&x);
    return static_cast<double>(x.QuadPart);
  }();
  return f;
}
int64_t qpcNow() {
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return c.QuadPart;
}

void lockD2D(void* ctx) { static_cast<ID2D1Multithread*>(ctx)->Enter(); }
void unlockD2D(void* ctx) { static_cast<ID2D1Multithread*>(ctx)->Leave(); }

class Locked {
 public:
  explicit Locked(ID2D1Multithread* m) : m_(m) { m_->Enter(); }
  ~Locked() { m_->Leave(); }
  Locked(const Locked&) = delete;
  Locked& operator=(const Locked&) = delete;

 private:
  ID2D1Multithread* m_;
};

AVPixelFormat chooseFormat(AVCodecContext* ctx, const AVPixelFormat* formats) {
  for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f) {
    if (*f == AV_PIX_FMT_D3D11 && ctx->hw_device_ctx) return *f;
  }
  for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f) {
    if (*f != AV_PIX_FMT_D3D11 && *f != AV_PIX_FMT_D3D11VA_VLD && *f != AV_PIX_FMT_DXVA2_VLD) return *f;
  }
  return formats[0];
}

int frameIndex(const std::vector<double>& frames, double t) {
  auto it = std::upper_bound(frames.begin(), frames.end(), t + 1e-6);
  return std::max(0, static_cast<int>(it - frames.begin()) - 1);
}

// What the picture's tags say about its colours, for the video processor.
DXGI_COLOR_SPACE_TYPE inputColorSpace(const AVFrame* f) {
  bool full = f->color_range == AVCOL_RANGE_JPEG;
  if (f->colorspace == AVCOL_SPC_BT2020_NCL || f->colorspace == AVCOL_SPC_BT2020_CL) {
    return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020;
  }
  bool bt709 = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720);
  if (bt709) return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
  return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
}

}  // namespace

Player::Player(ID3D11Device* device, ID2D1Multithread* lock, std::function<void()> onFrame)
    : device_(device), lock_(lock), onFrame_(std::move(onFrame)) {
  device_->GetImmediateContext(&context_);
  device_.As(&videoDevice_);
  context_.As(&videoContext_);
  if (videoContext_) videoContext_.As(&videoContext1_);
  frame_ = av_frame_alloc();
  pkt_ = av_packet_alloc();
  baseQpc_ = qpcNow();
  video_ = std::thread([this] { videoLoop(); });
  sound_ = std::thread([this] { soundLoop(); });
}

Player::~Player() {
  {
    std::lock_guard lk(mutex_);
    quit_ = true;
    ++epoch_;
  }
  cv_.notify_all();
  if (video_.joinable()) video_.join();
  if (sound_.joinable()) sound_.join();
  closeClip();
  if (hwDevice_) av_buffer_unref(&hwDevice_);
  if (sws_) sws_freeContext(sws_);
  av_frame_free(&frame_);
  av_packet_free(&pkt_);
}

// ---- control (UI thread)

void Player::setClips(std::vector<PlayClip> clips, double position) {
  cache_.reset(clips, position);
  {
    std::lock_guard lk(mutex_);
    clips_ = std::move(clips);
    starts_.clear();
    total_ = 0;
    for (const auto& c : clips_) {
      starts_.push_back(total_);
      total_ += std::max(0.0, c.out - c.in);
    }
    playing_ = false;
    lastPos_ = basePos_ = std::clamp(position, 0.0, total_);
    scrubbing_ = false;
    preview_.Reset();
    paintedPreview_.Reset();
    shown_ = -1;  // a different file may now occupy the very same timeline position
    ++epoch_;
    for (int i = 0; i < kSlots; ++i) {
      if (i != shown_) slots_[i].ready = false;
    }
  }
  cv_.notify_all();
}

void Player::seek(double t, bool scrub) {
  if (!scrub) cache_.focus(t);
  {
    std::lock_guard lk(mutex_);
    t = std::clamp(t, 0.0, total_);
    scrub = scrub && !playing_;
    if (!playing_ && t == basePos_) {
      if (scrub == scrubbing_) return;
      if (!scrub && shown_ >= 0 && slots_[shown_].epoch == epoch_) {
        // Already refined during a stationary drag. Don't replace the full
        // picture with a proxy and seek back through the same GOP on release.
        scrubbing_ = false;
        return;
      }
    }
    if (scrub && !scrubbing_) scrubStart_ = epoch_ + 1;
    scrubDelta_ = t - basePos_;
    scrubbing_ = scrub;
    lastPos_ = basePos_ = t;
    baseQpc_ = qpcNow();
    soundSeconds_ = -1;
    waitSound_ = playing_;
    ++epoch_;
    for (int i = 0; i < kSlots; ++i) {
      if (i != shown_) slots_[i].ready = false;
    }
  }
  cv_.notify_all();
}

void Player::play(double speed) {
  cache_.enable(false);
  {
    std::lock_guard lk(mutex_);
    if (total_ <= 0) return;
    basePos_ = positionLocked();  // changing speed starts a new clock at the *current* frame
    if (basePos_ >= total_ - 1e-6) basePos_ = 0;  // at the end: from the start again
    lastPos_ = basePos_;
    playing_ = true;
    scrubbing_ = false;
    speed_ = std::clamp(speed, 0.25, 4.0);
    baseQpc_ = qpcNow();
    soundSeconds_ = -1;
    waitSound_ = true;
    ++epoch_;
    for (int i = 0; i < kSlots; ++i) {
      if (i != shown_) slots_[i].ready = false;
    }
  }
  cv_.notify_all();
}

void Player::pause() {
  {
    std::lock_guard lk(mutex_);
    if (!playing_) return;
    basePos_ = positionLocked();
    playing_ = false;
    ++epoch_;
  }
  cv_.notify_all();
}

bool Player::playing() {
  std::lock_guard lk(mutex_);
  if (playing_ && positionLocked() >= total_ - 1e-6) {
    basePos_ = total_;
    playing_ = false;
    ++epoch_;
    cv_.notify_all();
  }
  return playing_;
}

double Player::position() {
  std::lock_guard lk(mutex_);
  return positionLocked();
}

double Player::length() {
  std::lock_guard lk(mutex_);
  return total_;
}

std::array<float, 4> Player::takePeaks() {
  std::lock_guard lk(mutex_);
  std::array<float, 4> db{-100, -100, -100, -100};
  if (playing_ && peakEpoch_ == epoch_) {
    for (int i = 0; i < 2; ++i) db[i] = 20.f * std::log10(std::max(1e-5f, peaks_[i]));
  }
  peaks_[0] = peaks_[1] = 0;
  return db;
}

double Player::positionLocked() {
  if (!playing_) return basePos_;
  double el;
  if (soundSeconds_ >= 0) {
    el = soundSeconds_ + std::min(0.25, static_cast<double>(qpcNow() - soundQpc_) / qpcFreq());
  } else if (waitSound_) {
    // Waiting for the sound to start: it gives the clock. If it does not come, the PC clock.
    el = 0;
    if (static_cast<double>(qpcNow() - baseQpc_) / qpcFreq() > 1.0) {
      waitSound_ = false;
      baseQpc_ = qpcNow();
    }
  } else {
    el = static_cast<double>(qpcNow() - baseQpc_) / qpcFreq();
  }
  // Hardware positions arrive in chunks and can lag a value just interpolated by the UI.
  lastPos_ = std::clamp(basePos_ + el * speed_, lastPos_, total_);
  return lastPos_;
}

int Player::clipAt(double t) const {
  int c = 0;
  for (int i = 0; i < static_cast<int>(starts_.size()); ++i) {
    if (starts_[static_cast<size_t>(i)] <= t + 1e-6) c = i;
  }
  return c;
}

ComPtr<ID3D11Texture2D> Player::acquire(PlayFrame* info) {
  std::lock_guard lk(mutex_);
  double p = positionLocked();
  int best = -1;
  for (int i = 0; i < kSlots; ++i) {
    const Slot& s = slots_[i];
    if (!s.ready || s.epoch != epoch_ || s.t > p + 1e-4) continue;
    if (best < 0 || s.t > slots_[best].t) best = i;
  }
  if (best >= 0 && best != shown_) {
    for (int i = 0; i < kSlots; ++i) {
      if (i != best && slots_[i].ready && slots_[i].epoch == epoch_ && slots_[i].t < slots_[best].t) slots_[i].ready = false;
    }
    if (shown_ >= 0) slots_[shown_].ready = false;
    shown_ = best;
    cv_.notify_all();
  }
  if (best >= 0) {
    preview_.Reset();
    paintedPreview_.Reset();
  } else if (preview_) {
    paintedPreview_ = preview_;
    if (info) *info = previewInfo_;
    return paintedPreview_;
  }
  if (shown_ < 0 || !slots_[shown_].texture) return nullptr;
  if (info) {
    const Slot& s = slots_[shown_];
    info->width = s.width;
    info->height = s.height;
    info->rotation = s.rotation;
    info->time = s.t;
    info->generation = generation_;
  }
  return slots_[shown_].texture;
}

// ---- video thread

void Player::closeClip() {
  if (dec_) avcodec_free_context(&dec_);
  if (ic_) avformat_close_input(&ic_);
  {
    Locked l(lock_.Get());
    inputViews_.clear();
  }
  poolTexture_ = nullptr;
  openPath_.clear();
  stream_ = -1;
  lastSrc_ = -1;
  eof_ = false;
}

bool Player::openClip(const PlayClip& clip) {
  closeClip();
  const auto& path = clip.path;
  if (avformat_open_input(&ic_, ui::narrow(path).c_str(), nullptr, nullptr) < 0) return false;
  // MP4 camera files describe the video decoder in the header. Avoid
  // probing unrelated streams at every cut when this information is complete.
  const int track = av_find_best_stream(ic_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  const auto* header = track < 0 ? nullptr : ic_->streams[track]->codecpar;
  const bool known = header && (header->codec_id == AV_CODEC_ID_H264 || header->codec_id == AV_CODEC_ID_HEVC) &&
                     header->extradata_size > 0 && header->width > 0 && header->height > 0 &&
                     !(ic_->streams[track]->disposition & AV_DISPOSITION_ATTACHED_PIC);
  if (!known && avformat_find_stream_info(ic_, nullptr) < 0) {
    closeClip();
    return false;
  }
  stream_ = av_find_best_stream(ic_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (stream_ < 0) {
    closeClip();
    return false;
  }
  for (unsigned i = 0; i < ic_->nb_streams; ++i) ic_->streams[i]->discard = static_cast<int>(i) == stream_ ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  AVStream* st = ic_->streams[stream_];
  const AVCodec* d = avcodec_find_decoder(st->codecpar->codec_id);
  dec_ = d ? avcodec_alloc_context3(d) : nullptr;
  if (!dec_ || avcodec_parameters_to_context(dec_, st->codecpar) < 0) {
    closeClip();
    return false;
  }
  dec_->pkt_timebase = st->time_base;
  if (!forceSoftware_ && videoDevice_ && videoContext_ && !hwDevice_) {
    AVBufferRef* ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (ref) {
      auto* hw = reinterpret_cast<AVHWDeviceContext*>(ref->data);
      auto* d3d = static_cast<AVD3D11VADeviceContext*>(hw->hwctx);
      d3d->device = device_.Get();
      d3d->device->AddRef();
      d3d->device_context = context_.Get();
      d3d->device_context->AddRef();
      d3d->video_device = videoDevice_.Get();
      d3d->video_device->AddRef();
      d3d->video_context = videoContext_.Get();
      d3d->video_context->AddRef();
      d3d->lock = lockD2D;
      d3d->unlock = unlockD2D;
      d3d->lock_ctx = lock_.Get();
      if (av_hwdevice_ctx_init(ref) < 0) {
        av_buffer_unref(&ref);
        forceSoftware_ = true;
        ui::log(L"Player: hardware decoding is not available, using software");
      } else {
        hwDevice_ = ref;
      }
    }
  }
  if (hwDevice_ && !forceSoftware_) {
    dec_->hw_device_ctx = av_buffer_ref(hwDevice_);
    dec_->get_format = chooseFormat;
    dec_->extra_hw_frames = kSlots + 2;
    dec_->thread_count = 1;
  } else {
    dec_->thread_count = 0;
  }
  if (avcodec_open2(dec_, d, nullptr) < 0) {
    closeClip();
    return false;
  }
  openPath_ = path;
  firstPts_ = clip.firstPts;
  return true;
}

bool Player::seekClip(double srcTime) {
  if (!ic_ || !dec_) return false;
  AVStream* st = ic_->streams[stream_];
  int64_t ts = firstPts_ + std::llround(srcTime / av_q2d(st->time_base));
  if (av_seek_frame(ic_, stream_, ts, AVSEEK_FLAG_BACKWARD) < 0) return false;
  avcodec_flush_buffers(dec_);
  eof_ = false;
  lastSrc_ = -1;
  return true;
}

int Player::decodeNext() {
  if (!dec_) return -1;
  for (;;) {
    int r = avcodec_receive_frame(dec_, frame_);
    if (r == 0) return 1;
    if (r == AVERROR_EOF) {
      eof_ = true;
      return 0;
    }
    if (r != AVERROR(EAGAIN)) return -1;
    r = av_read_frame(ic_, pkt_);
    if (r < 0) {
      avcodec_send_packet(dec_, nullptr);
      continue;
    }
    if (pkt_->stream_index == stream_) avcodec_send_packet(dec_, pkt_);
    av_packet_unref(pkt_);
  }
}

int Player::freeSlot() {
  for (int i = 0; i < kSlots; ++i) {
    // A pause or reaching the last frame can invalidate an entire full decode queue.
    if (i != shown_ && (!slots_[i].ready || slots_[i].epoch != epoch_)) return i;
  }
  return -1;
}

bool Player::ensureSlot(Slot& s, int w, int h, bool forScrub) {
  // Decoding runs several frames ahead. A portrait clip must not flush the last
  // landscape frames awaiting presentation (or overwrite the currently shown one).
  outW_ = w;
  outH_ = h;
  if (w == s.width && h == s.height && s.texture) return true;
  D3D11_TEXTURE2D_DESC d{};
  d.Width = static_cast<UINT>(w);
  d.Height = static_cast<UINT>(h);
  d.MipLevels = 1;
  d.ArraySize = 1;
  d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  d.SampleDesc.Count = 1;
  d.Usage = D3D11_USAGE_DEFAULT;
  d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> fresh;
  if (FAILED(device_->CreateTexture2D(&d, nullptr, &fresh))) return false;
  std::lock_guard lk(mutex_);
  s = Slot{};
  s.texture = std::move(fresh);
  s.width = w;
  s.height = h;
  if (!forScrub) ++generation_;
  return true;
}

bool Player::ensureProcessor(int inW, int inH, int outW, int outH) {
  if (vp_ && vpInW_ == inW && vpInH_ == inH && vpOutW_ == outW && vpOutH_ == outH) return true;
  vp_.Reset();
  vpEnum_.Reset();
  {
    Locked l(lock_.Get());
    inputViews_.clear();
  }
  for (auto& s : slots_) s.view.Reset();
  for (auto& entry : history_) entry.image.view.Reset();
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
  cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  cd.InputFrameRate = {30, 1};
  cd.InputWidth = static_cast<UINT>(inW);
  cd.InputHeight = static_cast<UINT>(inH);
  cd.OutputFrameRate = {30, 1};
  cd.OutputWidth = static_cast<UINT>(outW);
  cd.OutputHeight = static_cast<UINT>(outH);
  cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
  if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&cd, &vpEnum_))) return false;
  if (FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) return false;
  {
    Locked l(lock_.Get());
    videoContext_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);
    videoContext_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  }
  vpInW_ = inW;
  vpInH_ = inH;
  vpOutW_ = outW;
  vpOutH_ = outH;
  colorKey_ = -1;
  return true;
}

bool Player::convertHardware(AVFrame* f, Slot& s) {
  auto* tex = reinterpret_cast<ID3D11Texture2D*>(f->data[0]);
  int index = static_cast<int>(reinterpret_cast<intptr_t>(f->data[1]));
  if (!tex || !ensureProcessor(f->width, f->height, outW_, outH_)) return false;
  if (!s.view) {
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
    od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(videoDevice_->CreateVideoProcessorOutputView(s.texture.Get(), vpEnum_.Get(), &od, &s.view))) return false;
  }
  if (tex != poolTexture_) {
    Locked l(lock_.Get());
    inputViews_.clear();
    poolTexture_ = tex;
  }
  auto& in = inputViews_[{tex, index}];
  if (!in) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{};
    id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    id.Texture2D.ArraySlice = static_cast<UINT>(index);
    if (FAILED(videoDevice_->CreateVideoProcessorInputView(tex, vpEnum_.Get(), &id, &in))) return false;
  }
  DXGI_COLOR_SPACE_TYPE cs = inputColorSpace(f);
  RECT src{0, 0, f->width, f->height}, dst{0, 0, outW_, outH_};
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = in.Get();
  HRESULT hr;
  {
    Locked l(lock_.Get());
    if (static_cast<int>(cs) != colorKey_) {
      if (videoContext1_) {
        videoContext1_->VideoProcessorSetStreamColorSpace1(vp_.Get(), 0, cs);
        videoContext1_->VideoProcessorSetOutputColorSpace1(vp_.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
      } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE a{};
        a.YCbCr_Matrix = cs == DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601 || cs == DXGI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601 ? 0 : 1;
        a.Nominal_Range = f->color_range == AVCOL_RANGE_JPEG ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                                             : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE b{};
        videoContext_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &a);
        videoContext_->VideoProcessorSetOutputColorSpace(vp_.Get(), &b);
      }
      colorKey_ = static_cast<int>(cs);
    }
    videoContext_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &src);
    videoContext_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dst);
    videoContext_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &dst);
    hr = videoContext_->VideoProcessorBlt(vp_.Get(), s.view.Get(), 0, 1, &stream);
  }
  return SUCCEEDED(hr);
}

bool Player::convertSoftware(AVFrame* f, Slot& s) {
  sws_ = sws_getCachedContext(sws_, f->width, f->height, static_cast<AVPixelFormat>(f->format), outW_, outH_, AV_PIX_FMT_BGRA,
                              SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!sws_) return false;
  int matrix = f->colorspace == AVCOL_SPC_BT2020_NCL || f->colorspace == AVCOL_SPC_BT2020_CL ? SWS_CS_BT2020
               : f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720)
                   ? SWS_CS_ITU709
                   : SWS_CS_ITU601;
  sws_setColorspaceDetails(sws_, sws_getCoefficients(matrix), f->color_range == AVCOL_RANGE_JPEG ? 1 : 0,
                           sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
  swBuffer_.resize(static_cast<size_t>(outW_) * outH_ * 4);
  uint8_t* dst[4] = {swBuffer_.data(), nullptr, nullptr, nullptr};
  int dstStride[4] = {outW_ * 4, 0, 0, 0};
  sws_scale(sws_, f->data, f->linesize, 0, f->height, dst, dstStride);
  Locked l(lock_.Get());
  context_->UpdateSubresource(s.texture.Get(), 0, nullptr, swBuffer_.data(), static_cast<UINT>(outW_ * 4), 0);
  return true;
}

bool Player::output(Slot& slot, AVFrame* f, bool forScrub) {
  // At most 1920x1080 (the preview is smaller): the video processor scales on the way.
  int w = f->width, h = f->height;
  double k = std::min({1.0, (forScrub ? 640.0 : 1920.0) / std::max(w, h),
                       (forScrub ? 480.0 : 1080.0) / std::min(w, h)});
  int ow = std::max(2, static_cast<int>(std::lround(w * k)) & ~1), oh = std::max(2, static_cast<int>(std::lround(h * k)) & ~1);
  if (!ensureSlot(slot, ow, oh, forScrub)) return false;
  bool hw = f->format == AV_PIX_FMT_D3D11;
  bool ok = hw ? convertHardware(f, slot) : convertSoftware(f, slot);
  if (!ok && hw) {
    ui::log(L"Player: the video processor failed, using software decoding");
    forceSoftware_ = true;
  }
  return ok;
}

void Player::publish(int slot, double t, double end, int rotation, uint64_t epoch) {
  {
    std::lock_guard lk(mutex_);
    Slot& s = slots_[slot];
    s.t = t;
    s.end = end;
    s.rotation = rotation;
    s.epoch = epoch;
    s.ready = epoch == epoch_;
  }
  if (onFrame_) onFrame_();
}

Player::ScrubEntry* Player::cached(const PlayClip& clip, int index) {
  for (auto& e : history_) {
    if (e.index == index && e.source.lock() == clip.frames) return &e;
  }
  return nullptr;
}

bool Player::cacheFrame(const PlayClip& clip, int index) {
  if (cached(clip, index)) return true;
  ScrubEntry* entry = nullptr;
  {
    // Never recycle a pending picture or the texture in the current draw.
    // No device/decoder calls under this lock: the UI can already own D2D.
    std::lock_guard lk(mutex_);
    for (auto& e : history_) {
      if (e.image.texture && (e.image.texture == preview_ || e.image.texture == paintedPreview_)) continue;
      if (!entry || e.used < entry->used) entry = &e;
    }
  }
  if (!entry) return false;
  entry->index = -1;
  if (!output(entry->image, frame_, true)) return false;
  entry->source = clip.frames;
  entry->index = index;
  entry->used = ++historyClock_;
  return true;
}

// Keep the inter-frame dependencies we already have to decode. In reverse
// order the next drag request can then be served without another GOP seek.
bool Player::decodeRange(const PlayClip& clip, int first, int last, uint64_t epoch, bool warm, bool coarse) {
  const auto& frames = *clip.frames;
  if (first > last || first < 0 || last >= static_cast<int>(frames.size())) return false;
  int key = first;
  if (clip.keys && clip.keys->size() == frames.size()) {
    while (key > 0 && !(*clip.keys)[key]) --key;
  }
  bool same = dec_ && openPath_ == clip.path && firstPts_ == clip.firstPts;
  bool sequential = same && !eof_ && lastSrc_ >= 0 && lastSrc_ < frames[first] - 1e-6 &&
                    (lastSrc_ >= frames[key] - 1e-6 || frames[first] - lastSrc_ < .1);
  if (!same && !openClip(clip)) return false;
  if (!sequential && !seekClip(frames[first])) return false;
  auto began = qpcNow();
  for (;;) {
    {
      std::lock_guard lk(mutex_);
      if (quit_) return false;
      // On a continuous drag, complete one request while newer coordinates
      // coalesce. Let a release, edit or play command interrupt immediately.
      if (epoch != epoch_ && (warm || !scrubbing_ || epoch < scrubStart_ ||
          (qpcNow() - began) / qpcFreq() > .12)) return false;
    }
    if (decodeNext() <= 0) return false;
    int64_t ts = frame_->best_effort_timestamp != AV_NOPTS_VALUE ? frame_->best_effort_timestamp : frame_->pts;
    if (ts == AV_NOPTS_VALUE) {
      av_frame_unref(frame_);
      continue;
    }
    lastSrc_ = (static_cast<double>(ts) - static_cast<double>(clip.firstPts)) * av_q2d(ic_->streams[stream_]->time_base);
    int i = frameIndex(frames, lastSrc_);
    bool match = std::abs(frames[i] - lastSrc_) < 1e-6;
    bool keep = match && i >= last - (coarse ? 0 : 35) && i <= last && (!warm || i >= first);
    bool ok = !keep || cacheFrame(clip, i);
    av_frame_unref(frame_);
    if (!ok || lastSrc_ >= frames[last] - 1e-6) return ok && match && i == last;
  }
}

void Player::warmBehind(const PlayClip& clip, int index, uint64_t epoch) {
  // Refill before the pointer reaches the beginning of the cached run.
  // A new user request preempts speculation on the next decoded picture.
  int end = index - 1;
  while (end >= 0 && index - end <= 12 && cached(clip, end)) --end;
  if (end < 0 || index - end > 12 || cache_.contains(clip, end)) return;
  int first = std::max(0, end - 29);
  if (clip.keys && clip.keys->size() == clip.frames->size()) {
    for (int i = end; i > first; --i) {
      if ((*clip.keys)[i]) { first = i; break; }
    }
  }
  decodeRange(clip, first, end, epoch, true);
}

bool Player::scrubFrame(const PlayClip& clip, double start, double from, uint64_t epoch, bool scrub, double delta) {
  if (!clip.frames || clip.frames->empty()) return false;
  int i = frameIndex(*clip.frames, from);
  if (!cached(clip, i)) {
    auto interrupted = [&] {
      std::lock_guard lk(mutex_);
      return quit_ || !scrubbing_ || epoch < scrubStart_;
    };
    if (cache_.read(clip, i, frame_) || (scrub && std::abs(delta) > .14 &&
                                       cache_.jump(clip, i, frame_, interrupted))) {
      bool ok = cacheFrame(clip, i);
      av_frame_unref(frame_);
      if (!ok) return false;
    } else if (!scrub || interrupted() || !decodeRange(clip, i, i, epoch, false, delta > 0 || delta < -.14)) {
      return false;
    }
  }
  auto* entry = cached(clip, i);
  if (!entry) return false;
  entry->used = ++historyClock_;
  {
    std::lock_guard lk(mutex_);
    if (quit_ || epoch < scrubStart_ || (epoch != epoch_ && (!scrub || !scrubbing_))) return false;
    const auto& image = entry->image;
    preview_ = image.texture;
    previewInfo_ = {image.width, image.height, clip.rotation, start + from - clip.in, generation_};
  }
  if (onFrame_) onFrame_();
  return true;
}

void Player::videoLoop() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  uint64_t seen = 0;
  for (;;) {
    uint64_t epoch;
    bool playing, scrub;
    double target, delta;
    std::vector<PlayClip> clips;
    std::vector<double> starts;
    {
      std::unique_lock lk(mutex_);
      cv_.wait(lk, [&] { return quit_ || epoch_ != seen; });
      if (quit_) break;
      epoch = seen = epoch_;
      playing = playing_;
      scrub = scrubbing_;
      delta = scrubDelta_;
      target = basePos_;
      clips = clips_;
      starts = starts_;
    }
    if (!scrub) cache_.endJump();
    if (clips.empty()) {
      closeClip();
      for (auto& e : history_) e = {};
      continue;
    }
    auto stale = [&] {
      std::lock_guard lk(mutex_);
      return quit_ || epoch_ != epoch;
    };
    int c = 0;
    for (int i = 0; i < static_cast<int>(starts.size()); ++i) {
      if (starts[static_cast<size_t>(i)] <= target + 1e-6) c = i;
    }
    const PlayClip* pc = &clips[static_cast<size_t>(c)];
    double src = std::min(pc->in + (target - starts[static_cast<size_t>(c)]), pc->out - 1e-4);
    double from = pc->frames && !pc->frames->empty() ? (*pc->frames)[static_cast<size_t>(frameIndex(*pc->frames, src))] : src;
    from = std::max(from, pc->in);
    int n = static_cast<int>(clips.size());
    // On to the next clip that has a file (one without is not on the PC yet: the UI says so).
    auto nextClip = [&]() -> bool {
      do {
        ++c;
      } while (c < n && clips[static_cast<size_t>(c)].path.empty());
      if (c >= n) return false;
      pc = &clips[static_cast<size_t>(c)];
      from = pc->in;
      return openClip(*pc) && seekClip(from);
    };
    if (pc->path.empty()) {
      if (!playing || !nextClip()) continue;
    }
    // For a release, click or frame step, a cache hit can paint immediately
    // while full-resolution decoding starts. Only a moving drag defers it.
    if (!playing && scrubFrame(*pc, starts[c], from, epoch, scrub, delta) && scrub) {
      if (stale()) continue;
      if (delta < 0 && delta >= -.14) warmBehind(*pc, frameIndex(*pc->frames, from), epoch);
      // A stationary pointer should settle on the original picture even
      // before button-up. Releasing bypasses this wait via a new epoch.
      std::unique_lock lk(mutex_);
      if (cv_.wait_for(lk, std::chrono::milliseconds(95), [&] { return quit_ || epoch_ != epoch; })) continue;
    }
    if (stale()) continue;
    // Scrubbing forward a little in the same clip: decode on instead of seeking again.
    // Use the same immutable epoch snapshot for the path, timestamps and frame table.
    // Splitting/removing/reordering can put a *different file* at exactly this index.
    bool sameFile = dec_ && openPath_ == pc->path && firstPts_ == pc->firstPts;
    if (!sameFile || eof_ || lastSrc_ < 0 || from <= lastSrc_ + 1e-4 || from - lastSrc_ > 1.5) {
      if (!sameFile && !openClip(*pc)) continue;
      if (!seekClip(from)) continue;
    }
    bool first = true;
    while (!stale()) {
      if (!playing && !first) break;  // paused: just the one frame
      int slot;
      {
        std::unique_lock lk(mutex_);
        cv_.wait(lk, [&] { return quit_ || epoch_ != epoch || freeSlot() >= 0; });
        if (quit_ || epoch_ != epoch) break;
        slot = freeSlot();
      }
      int r = decodeNext();
      if (r <= 0) {
        // A paused seek can never be satisfied by a following clip.
        if (!playing || !nextClip()) break;
        continue;
      }
      AVStream* st = ic_->streams[stream_];
      int64_t ts = frame_->best_effort_timestamp != AV_NOPTS_VALUE ? frame_->best_effort_timestamp : frame_->pts;
      if (ts == AV_NOPTS_VALUE) {
        av_frame_unref(frame_);
        continue;
      }
      double s = (static_cast<double>(ts) - static_cast<double>(pc->firstPts)) * av_q2d(st->time_base);
      lastSrc_ = s;
      if (s < from - 1e-4) {
        av_frame_unref(frame_);
        continue;
      }
      // Adjacent halves of a split share the same decode history. Keep the
      // first frame on the far side of the cut instead of reopening the file,
      // seeking back to an I-frame and decoding the same GOP all over again.
      while (playing && s >= pc->out - 1e-4 && c + 1 < n) {
        const auto& next = clips[static_cast<size_t>(c + 1)];
        if (next.path != pc->path || next.firstPts != pc->firstPts || std::abs(next.in - pc->out) > 1e-4) break;
        ++c;
        pc = &next;
        from = next.in;
      }
      if (s >= pc->out - 1e-4) {
        av_frame_unref(frame_);
        if (!playing || !nextClip()) break;
        continue;
      }
      double next = pc->out;
      if (pc->frames) {
        int fi = frameIndex(*pc->frames, s);
        if (fi + 1 < static_cast<int>(pc->frames->size())) next = std::min(next, (*pc->frames)[static_cast<size_t>(fi) + 1]);
      }
      double t = starts[static_cast<size_t>(c)] + (s - pc->in);
      double end = starts[static_cast<size_t>(c)] + (next - pc->in);
      if (playing && !first && next < pc->out - 1e-4) {
        // Decode inter-frame dependencies but skip colour conversion, upload
        // and notifications for pictures already behind the audio clock.
        bool late;
        {
          std::lock_guard lk(mutex_);
          late = epoch_ == epoch && end + 0.002 < positionLocked();
        }
        if (late) {
          av_frame_unref(frame_);
          continue;
        }
      }
      bool hardware = frame_->format == AV_PIX_FMT_D3D11;
      bool ok = output(slots_[slot], frame_);
      av_frame_unref(frame_);
      if (!ok) {
        if (hardware && forceSoftware_ && openClip(*pc) && seekClip(s)) {
          // Retry a failed hardware conversion just once, using software.
          from = s;
          continue;
        }
        break;
      }
      publish(slot, t, end, pc->rotation, epoch);
      first = false;
    }
  }
  closeClip();
}

// ---- sound thread

void Player::soundLoop() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  uint64_t seen = 0;
  for (;;) {
    uint64_t epoch;
    bool playing;
    double from, speed;
    {
      std::unique_lock lk(mutex_);
      cv_.wait(lk, [&] { return quit_ || epoch_ != seen; });
      if (quit_) break;
      epoch = seen = epoch_;
      playing = playing_;
      from = basePos_;
      speed = speed_;
    }
    if (playing) playSound(epoch, from, speed);
  }
  CoUninitialize();
}

void Player::playSound(uint64_t epoch, double from, double speed) {
  std::vector<SoundClip> clips;
  {
    std::lock_guard lk(mutex_);
    for (size_t c = 0; c < clips_.size(); ++c) {
      const PlayClip& p = clips_[c];
      double end = starts_[c] + (p.out - p.in);
      int64_t samples = std::llround(end * SoundReader::kRate) - std::llround(starts_[c] * SoundReader::kRate);
      clips.push_back({p.path, p.sound, p.videoStart, p.in, samples, p.gain});
    }
  }
  auto stale = [&] {
    std::lock_guard lk(mutex_);
    return quit_ || epoch_ != epoch;
  };
  auto noSound = [&](const wchar_t* why) {
    ui::log(std::wstring(L"Player: no sound (") + why + L"), the picture runs on the PC clock");
    std::lock_guard lk(mutex_);
    soundOk_ = false;
    if (epoch_ == epoch) {
      waitSound_ = false;
      baseQpc_ = qpcNow();
    }
  };
  ComPtr<IMMDeviceEnumerator> en;
  ComPtr<IMMDevice> dev;
  ComPtr<IAudioClient> client;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
      FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
      FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())))) {
    return noSound(L"no speakers");
  }
  WAVEFORMATEX* mix = nullptr;
  if (FAILED(client->GetMixFormat(&mix)) || !mix) return noSound(L"no format");
  soundOk_ = true;
  bool isFloat = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                 (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT);
  bool isS16 = mix->wBitsPerSample == 16 &&
               (mix->wFormatTag == WAVE_FORMAT_PCM ||
                (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->SubFormat.Data1 == WAVE_FORMAT_PCM));
  int rate = static_cast<int>(mix->nSamplesPerSec), ch = mix->nChannels, block = mix->nBlockAlign;
  HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  HRESULT hr = (isFloat || isS16) ? client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 1'000'000, 0, mix, nullptr)
                                  : E_FAIL;
  CoTaskMemFree(mix);
  ComPtr<IAudioRenderClient> render;
  ComPtr<IAudioClock> clock;
  UINT32 bufFrames = 0;
  UINT64 freq = 0;
  if (FAILED(hr) || FAILED(client->SetEventHandle(ev)) || FAILED(client->GetBufferSize(&bufFrames)) ||
      FAILED(client->GetService(IID_PPV_ARGS(&render))) || FAILED(client->GetService(IID_PPV_ARGS(&clock))) ||
      FAILED(clock->GetFrequency(&freq)) || freq == 0) {
    CloseHandle(ev);
    return noSound(L"the speakers do not open");
  }
  SwrContext* swr = nullptr;
  AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO, outLayout{};
  av_channel_layout_default(&outLayout, ch);
  if (swr_alloc_set_opts2(&swr, &outLayout, isFloat ? AV_SAMPLE_FMT_FLT : AV_SAMPLE_FMT_S16, rate, &stereo, AV_SAMPLE_FMT_FLTP,
                          static_cast<int>(std::lround(SoundReader::kRate * speed)), 0, nullptr) < 0 ||
      swr_init(swr) < 0) {
    if (swr) swr_free(&swr);
    CloseHandle(ev);
    return noSound(L"no resampler");
  }
  SoundReader reader(std::move(clips));
  reader.seek(std::llround(from * SoundReader::kRate));
  std::vector<uint8_t> fifo;
  size_t fifoPos = 0;
  std::vector<float> l(1024), r(1024);
  std::vector<uint8_t> conv;
  bool ended = false;
  auto fill = [&](UINT32 n) {
    BYTE* data = nullptr;
    if (FAILED(render->GetBuffer(n, &data))) return;
    float peakL = 0, peakR = 0;
    size_t need = static_cast<size_t>(n) * block, have = 0;
    while (have < need) {
      if (fifoPos < fifo.size()) {
        size_t k = std::min(need - have, fifo.size() - fifoPos);
        memcpy(data + have, fifo.data() + fifoPos, k);
        have += k;
        fifoPos += k;
        continue;
      }
      fifo.clear();
      fifoPos = 0;
      size_t got = ended ? 0 : reader.read(l.data(), r.data(), l.size());
      if (got == 0) {
        ended = true;
        memset(data + have, 0, need - have);
        have = need;
        break;
      }
      for (size_t i = 0; i < got; ++i) {
        peakL = std::max(peakL, std::abs(l[i]));
        peakR = std::max(peakR, std::abs(r[i]));
      }
      int maxOut = swr_get_out_samples(swr, static_cast<int>(got));
      conv.resize(static_cast<size_t>(std::max(0, maxOut)) * block);
      uint8_t* out[1] = {conv.data()};
      const uint8_t* in[2] = {reinterpret_cast<const uint8_t*>(l.data()), reinterpret_cast<const uint8_t*>(r.data())};
      int made = swr_convert(swr, out, maxOut, in, static_cast<int>(got));
      if (made > 0) fifo.assign(conv.begin(), conv.begin() + static_cast<long long>(made) * block);
    }
    render->ReleaseBuffer(n, 0);
    std::lock_guard lk(mutex_);
    if (epoch_ != epoch) return;
    if (peakEpoch_ != epoch) peaks_[0] = peaks_[1] = 0;
    peakEpoch_ = epoch;
    peaks_[0] = std::max(peaks_[0], peakL);
    peaks_[1] = std::max(peaks_[1], peakR);
  };
  fill(bufFrames);
  bool lost = !stale() && FAILED(client->Start());
  UINT64 lastHardwarePos = 0;
  auto lastAdvance = GetTickCount64();
  while (!lost && !stale()) {
    WaitForSingleObject(ev, 50);
    UINT32 padding = 0;
    if (FAILED(client->GetCurrentPadding(&padding))) {
      lost = true;
      break;
    }
    if (!ended && bufFrames > padding) fill(bufFrames - padding);
    UINT64 pos = 0;
    if (SUCCEEDED(clock->GetPosition(&pos, nullptr))) {
      if (pos > lastHardwarePos) {
        lastHardwarePos = pos;
        lastAdvance = GetTickCount64();
      } else if (GetTickCount64() - lastAdvance > 1000) {
        // Some endpoints keep reporting a frozen position after being unplugged.
        lost = true;
        break;
      }
      std::lock_guard lk(mutex_);
      if (epoch_ == epoch) {
        soundSeconds_ = static_cast<double>(pos) / static_cast<double>(freq);
        soundQpc_ = qpcNow();
      }
    } else {
      lost = true;
      break;
    }
    if (ended && padding == 0) {
      // Everything was heard: from here the PC clock runs the rest (the end).
      std::lock_guard lk(mutex_);
      if (epoch_ == epoch) {
        basePos_ = positionLocked();
        baseQpc_ = qpcNow();
        soundSeconds_ = -1;
        waitSound_ = false;
      }
      break;
    }
  }
  if (lost) {
    // A USB speaker can disappear mid-take. Continue on the system clock without jumping back.
    std::lock_guard lk(mutex_);
    if (epoch_ == epoch) {
      basePos_ = positionLocked();
      baseQpc_ = qpcNow();
      soundSeconds_ = -1;
      waitSound_ = false;
      soundOk_ = false;
    }
  }
  client->Stop();
  swr_free(&swr);
  CloseHandle(ev);
}

}  // namespace media
