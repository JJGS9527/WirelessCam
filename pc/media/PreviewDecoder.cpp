#include "media/PreviewDecoder.h"

#include "ui/Base.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/log.h>
#include <libswscale/swscale.h>
}
#pragma warning(pop)

namespace media {

namespace {

int64_t pcNowNs() {
  static const double freq = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<double>(f.QuadPart);
  }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return static_cast<int64_t>(static_cast<double>(c.QuadPart) * 1e9 / freq);
}

AVPixelFormat chooseFormat(AVCodecContext* ctx, const AVPixelFormat* formats) {
  for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f) {
    if (*f == AV_PIX_FMT_D3D11 && ctx->hw_device_ctx) return *f;
  }
  // Software: the first format that is not a hardware one.
  for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f) {
    if (*f != AV_PIX_FMT_D3D11 && *f != AV_PIX_FMT_D3D11VA_VLD && *f != AV_PIX_FMT_DXVA2_VLD) return *f;
  }
  return formats[0];
}

void ffmpegLog(void*, int level, const char* fmt, va_list args) {
  if (level > AV_LOG_ERROR) return;
  char buf[512];
  vsnprintf(buf, sizeof buf, fmt, args);
  std::string s(buf);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  ui::log(L"FFmpeg: " + ui::widen(s));
}

void lockD2D(void* ctx) { static_cast<ID2D1Multithread*>(ctx)->Enter(); }
void unlockD2D(void* ctx) { static_cast<ID2D1Multithread*>(ctx)->Leave(); }

// Holds Direct2D's lock while the shared immediate context is used off the UI thread.
class Locked {
 public:
  explicit Locked(ID2D1Multithread* m) : m_(m) { m_->Enter(); }
  ~Locked() { m_->Leave(); }
  Locked(const Locked&) = delete;
  Locked& operator=(const Locked&) = delete;

 private:
  ID2D1Multithread* m_;
};

}  // namespace

PreviewDecoder::PreviewDecoder(ID3D11Device* device, ID2D1Multithread* lock, std::function<void()> onFrame)
    : device_(device), lock_(lock), onFrame_(std::move(onFrame)) {
  device_->GetImmediateContext(&context_);
  device_.As(&videoDevice_);
  context_.As(&videoContext_);
  static bool logSet = false;
  if (!logSet) {
    logSet = true;
    av_log_set_callback(ffmpegLog);
  }
  thread_ = std::thread([this] { run(); });
}

PreviewDecoder::~PreviewDecoder() {
  {
    std::lock_guard lk(queueMutex_);
    quit_ = true;
  }
  queueCv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void PreviewDecoder::push(const uint8_t* data, size_t len, int64_t ptsUs, int64_t capturePcNs, bool keyframe) {
  if (!data || len == 0) return;
  {
    std::lock_guard lk(queueMutex_);
    if (keyframe) dropUntilKey_ = false;
    // A queued keyframe can recover immediately. Never spend a full second
    // replaying stale preview packets while the camera is still recording.
    if ((keyframe && queue_.size() >= 2) || queue_.size() >= 9) {
      auto dropped = queue_.size();
      queue_.clear();
      dropUntilKey_ = !keyframe;
      if (dropUntilKey_) keyframeRequest_ = true;
      std::lock_guard sl(statsMutex_);
      stats_.dropped += static_cast<int64_t>(dropped);
    }
    if (dropUntilKey_) {
      std::lock_guard sl(statsMutex_);
      ++stats_.dropped;
      return;
    }
    queue_.push_back({std::vector<uint8_t>(data, data + len), ptsUs, capturePcNs, keyframe});
  }
  queueCv_.notify_one();
}

void PreviewDecoder::reset() {
  {
    std::lock_guard lk(queueMutex_);
    resetRequested_ = true;
    queue_.clear();
    dropUntilKey_ = false;
    keyframeRequest_ = false;
  }
  queueCv_.notify_one();
  std::lock_guard sl(slotMutex_);
  published_ = -1;
}

bool PreviewDecoder::hasFrame() {
  std::lock_guard sl(slotMutex_);
  return published_ >= 0;
}

ComPtr<ID3D11Texture2D> PreviewDecoder::acquire(FrameInfo* info) {
  std::lock_guard sl(slotMutex_);
  if (published_ < 0) return nullptr;
  acquired_ = published_;
  if (info) *info = slots_[acquired_].info;
  return slots_[acquired_].texture;
}

PreviewDecoder::Stats PreviewDecoder::stats() {
  std::lock_guard sl(statsMutex_);
  Stats s = stats_;
  int64_t now = pcNowNs();
  while (!frameTimes_.empty() && now - frameTimes_.front() > 1'000'000'000) frameTimes_.pop_front();
  s.fps = static_cast<double>(frameTimes_.size());
  s.decodeMs = decodeMsAvg_;
  return s;
}

// ---------------------------------------------------------------------------------------------
// Decoder thread

void PreviewDecoder::run() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  frame_ = av_frame_alloc();
  packet_ = av_packet_alloc();
  for (;;) {
    Packet p;
    {
      std::unique_lock lk(queueMutex_);
      queueCv_.wait(lk, [this] { return quit_ || resetRequested_ || !queue_.empty(); });
      if (quit_) break;
      if (resetRequested_) {
        resetRequested_ = false;
        lk.unlock();
        closeDecoder();
        waitKey_ = true;
        continue;
      }
      p = std::move(queue_.front());
      queue_.pop_front();
    }
    decode(p);
  }
  closeDecoder();
  av_frame_free(&frame_);
  av_packet_free(&packet_);
  if (hwDevice_) av_buffer_unref(&hwDevice_);
  if (sws_) sws_freeContext(sws_);
  sws_ = nullptr;
}

bool PreviewDecoder::initHardware() {
  if (forceSoftware_ || !videoDevice_ || !videoContext_) return false;
  if (hwDevice_) return true;
  AVBufferRef* ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
  if (!ref) return false;
  auto* hw = reinterpret_cast<AVHWDeviceContext*>(ref->data);
  auto* d3d = static_cast<AVD3D11VADeviceContext*>(hw->hwctx);
  // FFmpeg releases these when the device context goes away.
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
    ui::log(L"Preview: hardware decoding is not available, using software");
    return false;
  }
  hwDevice_ = ref;
  return true;
}

bool PreviewDecoder::openDecoder() {
  const AVCodec* c = avcodec_find_decoder(AV_CODEC_ID_H264);
  if (!c) return false;
  codec_ = avcodec_alloc_context3(c);
  if (!codec_) return false;
  codec_->flags |= AV_CODEC_FLAG_LOW_DELAY;
  codec_->flags2 |= AV_CODEC_FLAG2_FAST;
  codec_->thread_count = 1;  // frame threads would add a frame of delay each
  if (initHardware()) {
    codec_->hw_device_ctx = av_buffer_ref(hwDevice_);
    codec_->get_format = chooseFormat;
    codec_->extra_hw_frames = 4;
  }
  if (avcodec_open2(codec_, c, nullptr) < 0) {
    avcodec_free_context(&codec_);
    return false;
  }
  loggedFormat_ = false;
  return true;
}

void PreviewDecoder::closeDecoder() {
  if (codec_) avcodec_free_context(&codec_);
  {
    Locked l(lock_.Get());
    inputViews_.clear();
  }
  poolTexture_ = nullptr;
  captureTimes_.clear();
}

void PreviewDecoder::decode(Packet& p) {
  if (waitKey_ && !p.key) return;  // decoding has to start at a keyframe
  if (!codec_ && !openDecoder()) return;
  waitKey_ = false;
  captureTimes_.emplace_back(p.ptsUs, p.capturePcNs);
  while (captureTimes_.size() > 64) captureTimes_.pop_front();

  av_packet_unref(packet_);
  if (av_new_packet(packet_, static_cast<int>(p.data.size())) < 0) return;
  memcpy(packet_->data, p.data.data(), p.data.size());
  packet_->pts = packet_->dts = p.ptsUs;
  if (p.key) packet_->flags |= AV_PKT_FLAG_KEY;

  int64_t t0 = pcNowNs();
  int r = avcodec_send_packet(codec_, packet_);
  if (r == AVERROR(EAGAIN)) {
    // The decoder is full: take its frames out, then hand over the packet again.
    while (codec_ && avcodec_receive_frame(codec_, frame_) == 0) {
      present(frame_);
      av_frame_unref(frame_);
    }
    if (!codec_) return;
    r = avcodec_send_packet(codec_, packet_);
  }
  if (r < 0) {
    // A broken frame: start again at the next keyframe. Repeated hardware errors: software.
    if (codec_->hw_device_ctx && ++hwErrors_ >= 3) {
      ui::log(L"Preview: hardware decoder keeps failing, switching to software");
      forceSoftware_ = true;
      closeDecoder();
    }
    waitKey_ = true;
    keyframeRequest_ = true;
    return;
  }
  // present() may close the decoder (repeated hardware errors).
  while (codec_ && avcodec_receive_frame(codec_, frame_) == 0) {
    present(frame_);
    av_frame_unref(frame_);
  }
  double ms = static_cast<double>(pcNowNs() - t0) / 1e6;
  std::lock_guard sl(statsMutex_);
  decodeMsAvg_ = decodeMsAvg_ == 0 ? ms : decodeMsAvg_ * 0.95 + ms * 0.05;
}

bool PreviewDecoder::ensureOutputs(int w, int h) {
  if (w == outWidth_ && h == outHeight_ && slots_[0].texture) return true;
  D3D11_TEXTURE2D_DESC d{};
  d.Width = static_cast<UINT>(w);
  d.Height = static_cast<UINT>(h);
  d.MipLevels = 1;
  d.ArraySize = 1;
  d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  d.SampleDesc.Count = 1;
  d.Usage = D3D11_USAGE_DEFAULT;
  d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  Slot fresh[3];
  for (auto& s : fresh) {
    if (FAILED(device_->CreateTexture2D(&d, nullptr, &s.texture))) return false;
  }
  std::lock_guard sl(slotMutex_);
  for (int i = 0; i < 3; ++i) slots_[i] = std::move(fresh[i]);
  published_ = -1;
  acquired_ = -1;
  ++generation_;
  outWidth_ = w;
  outHeight_ = h;
  return true;
}

bool PreviewDecoder::ensureProcessor(int w, int h) {
  if (vp_ && vpWidth_ == w && vpHeight_ == h) return true;
  vp_.Reset();
  vpEnum_.Reset();
  inputViews_.clear();
  for (auto& s : slots_) s.view.Reset();
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
  cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  cd.InputFrameRate = {30, 1};
  cd.InputWidth = static_cast<UINT>(w);
  cd.InputHeight = static_cast<UINT>(h);
  cd.OutputFrameRate = {30, 1};
  cd.OutputWidth = static_cast<UINT>(w);
  cd.OutputHeight = static_cast<UINT>(h);
  cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
  if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&cd, &vpEnum_))) return false;
  if (FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) return false;
  {
    Locked l(lock_.Get());
    videoContext_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);
    videoContext_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  }
  vpWidth_ = w;
  vpHeight_ = h;
  colorKey_ = -1;
  return true;
}

int PreviewDecoder::pickSlot() {
  std::lock_guard sl(slotMutex_);
  for (int i = 0; i < 3; ++i) {
    if (i != published_ && i != acquired_) return i;
  }
  return 0;
}

bool PreviewDecoder::presentHardware(AVFrame* f, int slot) {
  auto* tex = reinterpret_cast<ID3D11Texture2D*>(f->data[0]);
  int index = static_cast<int>(reinterpret_cast<intptr_t>(f->data[1]));
  if (!tex || !ensureProcessor(f->width, f->height)) return false;
  Slot& s = slots_[slot];
  if (!s.view) {
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
    od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(videoDevice_->CreateVideoProcessorOutputView(s.texture.Get(), vpEnum_.Get(), &od, &s.view))) {
      return false;
    }
  }
  if (tex != poolTexture_) {
    inputViews_.clear();  // the decoder made a new surface pool
    poolTexture_ = tex;
  }
  auto& in = inputViews_[{tex, index}];
  if (!in) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{};
    id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    id.Texture2D.ArraySlice = static_cast<UINT>(index);
    if (FAILED(videoDevice_->CreateVideoProcessorInputView(tex, vpEnum_.Get(), &id, &in))) return false;
  }
  // The phone's encoder says in the stream which YUV matrix and range it uses.
  bool bt709 = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720);
  bool fullRange = f->color_range == AVCOL_RANGE_JPEG;
  int key = (bt709 ? 1 : 0) | (fullRange ? 2 : 0);
  RECT rect{0, 0, f->width, f->height};
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = in.Get();
  HRESULT hr;
  {
    Locked l(lock_.Get());
    if (key != colorKey_) {
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE src{};
      src.YCbCr_Matrix = bt709 ? 1 : 0;
      src.Nominal_Range = fullRange ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE dst{};
      dst.RGB_Range = 0;  // full-range RGB
      videoContext_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &src);
      videoContext_->VideoProcessorSetOutputColorSpace(vp_.Get(), &dst);
      colorKey_ = key;
    }
    videoContext_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &rect);
    videoContext_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &rect);
    videoContext_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &rect);
    hr = videoContext_->VideoProcessorBlt(vp_.Get(), s.view.Get(), 0, 1, &stream);
  }
  if (FAILED(hr)) {
    ui::log(ui::fmt(L"Preview: VideoProcessorBlt failed 0x%08X", static_cast<unsigned>(hr)));
    return false;
  }
  return true;
}

bool PreviewDecoder::presentSoftware(AVFrame* f, int slot) {
  int w = f->width, h = f->height;
  sws_ = sws_getCachedContext(sws_, w, h, static_cast<AVPixelFormat>(f->format), w, h, AV_PIX_FMT_BGRA, SWS_BILINEAR,
                              nullptr, nullptr, nullptr);
  if (!sws_) return false;
  bool bt709 = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && h >= 720);
  sws_setColorspaceDetails(sws_, sws_getCoefficients(bt709 ? SWS_CS_ITU709 : SWS_CS_ITU601),
                           f->color_range == AVCOL_RANGE_JPEG ? 1 : 0, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0,
                           1 << 16, 1 << 16);
  swBuffer_.resize(static_cast<size_t>(w) * h * 4);
  uint8_t* dst[4] = {swBuffer_.data(), nullptr, nullptr, nullptr};
  int dstStride[4] = {w * 4, 0, 0, 0};
  sws_scale(sws_, f->data, f->linesize, 0, h, dst, dstStride);
  Locked l(lock_.Get());
  context_->UpdateSubresource(slots_[slot].texture.Get(), 0, nullptr, swBuffer_.data(), static_cast<UINT>(w * 4), 0);
  return true;
}

void PreviewDecoder::present(AVFrame* f) {
  if (f->width <= 0 || f->height <= 0) return;
  {
    std::lock_guard lk(queueMutex_);
    if (resetRequested_ || queue_.size() >= 2) {
      // Reference pictures are already decoded. Avoid a needless conversion
      // and GPU lock while catching up to the most recent camera picture.
      std::lock_guard stats(statsMutex_);
      ++stats_.dropped;
      return;
    }
  }
  if (!ensureOutputs(f->width, f->height)) return;
  bool hw = f->format == AV_PIX_FMT_D3D11;
  if (!loggedFormat_) {
    loggedFormat_ = true;
    ui::log(ui::fmt(L"Preview: %dx%d, %s decoding", f->width, f->height, hw ? L"hardware (D3D11VA)" : L"software"));
  }
  int slot = pickSlot();
  bool ok = hw ? presentHardware(f, slot) : presentSoftware(f, slot);
  if (!ok) {
    if (hw && ++hwErrors_ >= 3) {
      forceSoftware_ = true;
      closeDecoder();
      waitKey_ = true;
      keyframeRequest_ = true;
    }
    return;
  }
  if (hw) hwErrors_ = 0;  // only errors in a row count
  FrameInfo info;
  info.width = f->width;
  info.height = f->height;
  info.ptsUs = f->pts;
  for (const auto& [pts, pc] : captureTimes_) {
    if (pts == f->pts) info.capturePcNs = pc;
  }
  info.readyPcNs = pcNowNs();
  info.hardware = hw;
  publish(slot, info);
  if (onFrame_) onFrame_();
}

void PreviewDecoder::publish(int slot, const FrameInfo& info) {
  {
    std::lock_guard sl(slotMutex_);
    slots_[slot].info = info;
    slots_[slot].info.generation = generation_;
    published_ = slot;
  }
  std::lock_guard st(statsMutex_);
  stats_.frames++;
  stats_.hardware = info.hardware;
  frameTimes_.push_back(info.readyPcNs);
  while (frameTimes_.size() > 240) frameTimes_.pop_front();
}

}  // namespace media
