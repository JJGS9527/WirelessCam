#include "media/Exporter.h"

#include "media/MediaInfo.h"
#include "media/SoundReader.h"
#include "ui/Base.h"
#include "wcam_core.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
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
using Bytes = std::vector<uint8_t>;

Input openInput(const std::wstring& path) {
  AVFormatContext* ic = nullptr;
  if (avformat_open_input(&ic, ui::narrow(path).c_str(), nullptr, nullptr) < 0) return nullptr;
  Input in(ic);
  if (avformat_find_stream_info(ic, nullptr) < 0) return nullptr;
  return in;
}

// Only the given stream is read.
void only(AVFormatContext* ic, int stream) {
  for (unsigned i = 0; i < ic->nb_streams; ++i) ic->streams[i]->discard = static_cast<int>(i) == stream ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
}

int firstAtOrAfter(const MediaInfo& m, double t) {
  auto it = std::lower_bound(m.frames.begin(), m.frames.end(), t - 1e-4);
  return static_cast<int>(it - m.frames.begin());
}

// ---- H.264 bits (the Rust core does the bit work)

std::vector<Bytes> annexbNals(const uint8_t* d, size_t n) {
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 <= n;) {
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
      starts.push_back(i + 3);
      i += 3;
    } else {
      ++i;
    }
  }
  std::vector<Bytes> out;
  for (size_t k = 0; k < starts.size(); ++k) {
    size_t s = starts[k], e = k + 1 < starts.size() ? starts[k + 1] - 3 : n;
    while (e > s && d[e - 1] == 0) --e;
    if (e > s) out.emplace_back(d + s, d + e);
  }
  return out;
}

bool avccSets(const Bytes& a, std::vector<Bytes>& sps, std::vector<Bytes>& pps) {
  if (a.size() < 7 || a[0] != 1) return false;
  size_t p = 5;
  auto read = [&](size_t count, std::vector<Bytes>& out) {
    for (size_t i = 0; i < count; ++i) {
      if (p + 2 > a.size()) return false;
      size_t len = (static_cast<size_t>(a[p]) << 8) | a[p + 1];
      if (p + 2 + len > a.size()) return false;
      out.emplace_back(a.begin() + static_cast<long long>(p + 2), a.begin() + static_cast<long long>(p + 2 + len));
      p += 2 + len;
    }
    return true;
  };
  size_t ns = a[p++] & 0x1f;
  if (!read(ns, sps) || p >= a.size()) return false;
  size_t np = a[p++];
  return read(np, pps);
}

struct NalIds {
  int sps = -1, pps = -1, cabac = -1;
};
NalIds nalIds(const Bytes& nal) {
  NalIds r;
  if (wcam_h264_ids(nal.data(), nal.size(), &r.sps, &r.pps, &r.cabac) != 0) r = {};
  return r;
}

bool renumber(const Bytes& nal, int sps, int pps, Bytes& out) {
  WcamStr s{};
  if (wcam_h264_renumber(nal.data(), nal.size(), static_cast<uint32_t>(sps), static_cast<uint32_t>(pps), &s) != 0) return false;
  out.assign(s.ptr, s.ptr + s.len);
  wcam_str_free(s);
  return true;
}

// ---- encoders

struct Format {
  AVCodecID codec = AV_CODEC_ID_H264;
  int width = 0, height = 0;
  AVRational timeBase{1, 90000};
  AVRational frameRate{30, 1};
  int64_t bitrate = 0;
  AVColorRange range = AVCOL_RANGE_UNSPECIFIED;
  AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
  AVColorTransferCharacteristic trc = AVCOL_TRC_UNSPECIFIED;
  AVColorSpace space = AVCOL_SPC_UNSPECIFIED;
  AVChromaLocation chroma = AVCHROMA_LOC_UNSPECIFIED;
};

AVPixelFormat pickFormat(const AVCodec* c, AVCodecContext* ctx) {
  const void* cfg = nullptr;
  int n = 0;
  if (avcodec_get_supported_config(ctx, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &cfg, &n) < 0 || !cfg || n <= 0) {
    return AV_PIX_FMT_YUV420P;
  }
  const auto* f = static_cast<const AVPixelFormat*>(cfg);
  for (int i = 0; i < n; ++i) {
    if (f[i] == AV_PIX_FMT_YUV420P) return f[i];
  }
  for (int i = 0; i < n; ++i) {
    if (f[i] == AV_PIX_FMT_NV12) return f[i];
  }
  return f[0];
}

// The SPS and PPS an H.264 encoder put into its extradata (Annex-B).
bool encoderSets(const AVCodecContext* enc, Bytes& sps, Bytes& pps) {
  if (!enc->extradata || enc->extradata_size <= 0) return false;
  for (const auto& nal : annexbNals(enc->extradata, static_cast<size_t>(enc->extradata_size))) {
    if ((nal[0] & 0x1f) == 7 && sps.empty()) sps = nal;
    if ((nal[0] & 0x1f) == 8 && pps.empty()) pps = nal;
  }
  return !sps.empty() && !pps.empty();
}

// Opens the first encoder that works. cavlc: H.264 that is mixed with copied frames must have
// CAVLC slices (h264.rs explains why).
Codec openEncoder(const Format& f, bool cavlc, std::string* name) {
  struct Candidate {
    const char* name;
    std::vector<std::pair<const char*, const char*>> options;
    bool usesBitrate;
  };
  std::vector<Candidate> list;
  if (f.codec == AV_CODEC_ID_H264) {
    list.push_back({"h264_nvenc",
                    {{"preset", "p5"}, {"tune", "hq"}, {"profile", "high"}, {"rc", "vbr"}, {"cq", "17"}, {"forced-idr", "1"},
                     {"coder", cavlc ? "cavlc" : "cabac"}},
                    false});
    list.push_back({"libopenh264", {{"profile", "constrained_baseline"}, {"rc_mode", "bitrate"}, {"allow_skip_frames", "0"}}, true});
    if (!cavlc) list.push_back({"h264_mf", {{"rate_control", "quality"}, {"quality", "90"}}, true});
  } else {
    list.push_back({"hevc_nvenc",
                    {{"preset", "p5"}, {"tune", "hq"}, {"profile", "main"}, {"rc", "vbr"}, {"cq", "20"}, {"forced-idr", "1"}},
                    false});
    list.push_back({"hevc_mf", {{"rate_control", "quality"}, {"quality", "90"}}, true});
    list.push_back({"libkvazaar", {}, true});
  }
  for (const auto& cand : list) {
    const AVCodec* c = avcodec_find_encoder_by_name(cand.name);
    if (!c) continue;
    Codec ctx(avcodec_alloc_context3(c));
    if (!ctx) continue;
    ctx->width = f.width;
    ctx->height = f.height;
    ctx->pix_fmt = pickFormat(c, ctx.get());
    ctx->time_base = f.timeBase;
    ctx->framerate = f.frameRate;
    ctx->gop_size = std::max(1, static_cast<int>(std::lround(av_q2d(f.frameRate))));
    ctx->max_b_frames = 0;
    // NVENC: constant quality (no bitrate, or it would be held to the 200 kbit/s default).
    ctx->bit_rate = cand.usesBitrate ? (f.bitrate > 0 ? f.bitrate * 3 / 2 : 40'000'000) : 0;
    ctx->color_range = f.range;
    ctx->color_primaries = f.primaries;
    ctx->color_trc = f.trc;
    ctx->colorspace = f.space;
    ctx->chroma_sample_location = f.chroma;
    ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    AVDictionary* opts = nullptr;
    for (const auto& [k, v] : cand.options) av_dict_set(&opts, k, v, 0);
    int r = avcodec_open2(ctx.get(), c, &opts);
    av_dict_free(&opts);
    if (r < 0) {
      ui::log(ui::widen(std::string("Export: encoder ") + cand.name + " did not open (" + errText(r) + ")"));
      continue;
    }
    if (cavlc) {
      Bytes sps, pps;
      if (!encoderSets(ctx.get(), sps, pps) || nalIds(pps).cabac != 0) {
        ui::log(ui::widen(std::string("Export: ") + cand.name + " does not give CAVLC parameter sets"));
        continue;
      }
    }
    *name = cand.name;
    return ctx;
  }
  return nullptr;
}

Codec openDecoder(const AVStream* st) {
  const AVCodec* d = avcodec_find_decoder(st->codecpar->codec_id);
  if (!d) return nullptr;
  Codec ctx(avcodec_alloc_context3(d));
  if (!ctx || avcodec_parameters_to_context(ctx.get(), st->codecpar) < 0) return nullptr;
  ctx->thread_count = 0;
  ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
  ctx->pkt_timebase = st->time_base;
  if (avcodec_open2(ctx.get(), d, nullptr) < 0) return nullptr;
  return ctx;
}

// Convert a mismatched clip into the first clip's coded orientation and canvas. Scale
// before rotating, keep the full image, and use even offsets for 4:2:0 chroma.
class FitFrame {
 public:
  ~FitFrame() { sws_freeContext(sws_); }

  AVFrame* convert(AVFrame* src, const AVCodecContext* enc, int turn) {
    if (turn == 0 && src->width == enc->width && src->height == enc->height && src->format == enc->pix_fmt)
      return src;
    if (enc->pix_fmt != AV_PIX_FMT_YUV420P && enc->pix_fmt != AV_PIX_FMT_NV12) return nullptr;
    int width = enc->width, height = enc->height;
    if (width < 2 || height < 2 || src->width <= 0 || src->height <= 0) return nullptr;
    bool swap = turn == 90 || turn == 270;
    double scale = std::min(static_cast<double>(swap ? height : width) / src->width,
                            static_cast<double>(swap ? width : height) / src->height);
    int w = std::max(2, static_cast<int>(std::lround(src->width * scale)) & ~1);
    int h = std::max(2, static_cast<int>(std::lround(src->height * scale)) & ~1);
    if (!allocate(scaled_, w, h, enc->pix_fmt)) return nullptr;
    sws_ = sws_getCachedContext(sws_, src->width, src->height, static_cast<AVPixelFormat>(src->format),
                                w, h, enc->pix_fmt, SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!sws_ || sws_scale(sws_, src->data, src->linesize, 0, src->height, scaled_->data, scaled_->linesize) < 0)
      return nullptr;
    if (!turn && w == width && h == height) return scaled_.get();
    if (!allocate(canvas_, width, height, enc->pix_fmt)) return nullptr;
    int left = ((width - (swap ? h : w)) / 2) & ~1;
    int top = ((height - (swap ? w : h)) / 2) & ~1;
    int planes = enc->pix_fmt == AV_PIX_FMT_NV12 ? 2 : 3;
    for (int plane = 0; plane < planes; ++plane) {
      int div = plane ? 2 : 1, step = plane && planes == 2 ? 2 : 1;
      int sw = w / div, sh = h / div;
      int inStride = scaled_->linesize[plane], stride = canvas_->linesize[plane];
      uint8_t* dst = canvas_->data[plane];
      const uint8_t* input = scaled_->data[plane];
      memset(dst, plane ? 128 : enc->color_range == AVCOL_RANGE_JPEG ? 0 : 16,
             static_cast<size_t>(stride) * (height / div));
      dst += (top / div) * stride + (left / div) * step;
      for (int y = 0; y < sh; ++y) {
        const auto* row = input + y * inStride;
        if (!turn) {
          memcpy(dst + y * stride, row, static_cast<size_t>(sw) * step);
          continue;
        }
        for (int x = 0; x < sw; ++x) {
          int dx = turn == 90 ? sh - 1 - y : turn == 180 ? sw - 1 - x : y;
          int dy = turn == 90 ? x : turn == 180 ? sh - 1 - y : sw - 1 - x;
          auto* p = dst + dy * stride + dx * step;
          p[0] = row[x * step];
          if (step == 2) p[1] = row[x * step + 1];
        }
      }
    }
    return canvas_.get();
  }

 private:
  static bool allocate(Frame& frame, int w, int h, AVPixelFormat fmt) {
    if (!frame) return false;
    if (!frame->data[0] || frame->width != w || frame->height != h || frame->format != fmt) {
      av_frame_unref(frame.get());
      frame->width = w;
      frame->height = h;
      frame->format = fmt;
      if (av_frame_get_buffer(frame.get(), 32) < 0) return false;
    }
    return av_frame_make_writable(frame.get()) >= 0;
  }
  SwsContext* sws_ = nullptr;
  Frame scaled_{av_frame_alloc()}, canvas_{av_frame_alloc()};
};

// ---- the export

class Job {
 public:
  Job(const std::vector<ExportClip>& clips, const std::wstring& output, const std::function<void(float)>& progress,
      const std::atomic<bool>& cancel)
      : clips_(clips), output_(output), progress_(progress), cancel_(cancel) {}

  ExportResult run() {
    ULONGLONG t0 = GetTickCount64();
    if (!prepare() || cancel_) return res_;
    // Never truncate an existing file (including an unrelated .exporting file).
    tmp_ = output_ + ui::fmt(L".%lu.%llu.exporting", GetCurrentProcessId(), t0);
    HANDLE tmp = CreateFileW(tmp_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (tmp == INVALID_HANDLE_VALUE) {
      res_.message = L"无法在目标文件夹创建临时文件，请检查路径和写入权限。";
      return res_;
    }
    CloseHandle(tmp);
    bool ok = openOutput() && writeAll() && close() && verify() && !cancel_;
    oc_.reset();
    if (!ok) {
      DeleteFileW(tmp_.c_str());
      if (res_.message.empty()) res_.message = L"导出失败。";
      ui::log(L"Export failed: " + res_.message);
      return res_;
    }
    if (!MoveFileExW(tmp_.c_str(), output_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
      DeleteFileW(tmp_.c_str());
      res_.message = L"无法保存到这个位置（文件被占用或没有权限）。";
      return res_;
    }
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(output_.c_str(), GetFileExInfoStandard, &fa)) {
      res_.bytes = (static_cast<int64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
    }
    res_.ok = true;
    res_.seconds = total_;
    ui::log(ui::fmt(L"Exported %s: %.2f s, %d clips, %d frames copied, %d re-encoded%s, in %.1f s", output_.c_str(), total_,
                    static_cast<int>(clips_.size()), res_.copiedFrames, res_.encodedFrames,
                    res_.encoder.empty() ? L"" : (L" (" + ui::widen(res_.encoder) + L")").c_str(),
                    static_cast<double>(GetTickCount64() - t0) / 1000.0));
    return res_;
  }

 private:
  struct Segment {
    int clip;
    int from, to;  // frames [from, to) of the clip's file
    bool copy;
  };

  bool fail(std::wstring m) {
    res_.ok = false;
    res_.message = std::move(m);
    return false;
  }

  void report(double outSeconds) {
    if (!progress_ || total_ <= 0) return;
    ULONGLONG now = GetTickCount64();
    if (now - lastProgress_ < 150) return;
    lastProgress_ = now;
    progress_(static_cast<float>(std::clamp(outSeconds / total_, 0.0, 1.0) * 0.92));
  }

  bool prepare() {
    if (clips_.empty()) return fail(L"时间线上没有内容。");
    for (size_t c = 0; c < clips_.size(); ++c) {
      if (cancel_) return false;
      std::error_code ec;
      if (std::filesystem::equivalent(output_, clips_[c].path, ec))
        return fail(ui::fmt(L"目标是第 %d 段的原视频，请换一个文件名。", static_cast<int>(c) + 1));
      infos_.push_back(probe(clips_[c].path, false, &cancel_));
      if (!infos_.back().ok) return fail(ui::fmt(L"第 %d 段：", static_cast<int>(c) + 1) + infos_.back().error);
    }
    const MediaInfo& f0 = infos_[0];
    if (f0.codec != "h264" && f0.codec != "hevc") return fail(L"只能导出 H.264 或 H.265 的视频。");
    double t = 0;
    for (size_t c = 0; c < clips_.size(); ++c) {
      const MediaInfo& m = infos_[c];
      bool sameCanvas = m.width == f0.width && m.height == f0.height && m.rotation == f0.rotation;
      int i0 = firstAtOrAfter(m, clips_[c].in);
      int i1 = clips_[c].out >= m.duration - 1e-4 ? m.frameCount() : firstAtOrAfter(m, clips_[c].out);
      i1 = std::min(i1, m.frameCount());
      first_.push_back(i0);
      last_.push_back(std::max(i0, i1));
      in_.push_back(m.frameTime(i0));
      start_.push_back(t);
      t += std::max(0.0, m.frameTime(i1) - m.frameTime(i0));
      bool copyable = sameCanvas && f0.codec == "h264" && m.codec == "h264" && m.extradata == f0.extradata && !m.bFrames &&
                      m.tbNum == f0.tbNum && m.tbDen == f0.tbDen;
      if (i1 <= i0) return fail(ui::fmt(L"第 %d 段没有可导出的画面。", static_cast<int>(c) + 1));
      if (copyable) {
        int k = i0;
        while (k < i1 && !m.keys[static_cast<size_t>(k)]) ++k;
        if (k > i0) segments_.push_back({static_cast<int>(c), i0, k, false});
        if (k < i1) segments_.push_back({static_cast<int>(c), k, i1, true});
      } else {
        segments_.push_back({static_cast<int>(c), i0, i1, false});
      }
    }
    total_ = t;
    if (segments_.empty() || total_ <= 0) return fail(L"时间线上没有内容。");
    for (const auto& s : segments_) {
      anyCopy_ = anyCopy_ || s.copy;
      anyEncode_ = anyEncode_ || !s.copy;
    }
    smart_ = anyCopy_;  // copies mixed with re-encoded H.264 (or nothing re-encoded at all)
    std::vector<int64_t> samples;
    int64_t prev = 0;
    for (size_t c = 0; c < clips_.size(); ++c) {
      double end = start_[c] + (infos_[c].frameTime(last_[c]) - in_[c]);
      int64_t e = std::llround(end * kRate);
      samples.push_back(std::max<int64_t>(0, e - prev));
      prev = std::max(prev, e);
    }
    totalSamples_ = prev;
    std::vector<SoundClip> sound;
    for (size_t c = 0; c < clips_.size(); ++c) {
      const MediaInfo& m = infos_[c];
      AudioSource source = clips_[c].audio;
      int stream = source == AudioSource::Mute ? -1 : source == AudioSource::Phone ? m.phoneAudio : m.pcAudio;
      if (source == AudioSource::Phone && stream < 0)
        return fail(ui::fmt(L"第 %d 段没有第二音轨，请改用主音轨。", static_cast<int>(c) + 1));
      sound.push_back({clips_[c].path, stream, static_cast<double>(m.firstPts) * m.tbNum / m.tbDen,
                       in_[c], samples[c], clips_[c].gain});
    }
    audio_ = std::make_unique<SoundReader>(std::move(sound));
    audio_->seek(0);
    return true;
  }

  bool openOutput() {
    src0_ = openInput(clips_[0].path);
    if (!src0_) return fail(L"打不开第 1 段的文件。");
    int vi = av_find_best_stream(src0_.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi < 0) return fail(L"第 1 段没有画面。");
    AVStream* vin = src0_->streams[vi];
    otb_ = vin->time_base;
    fmt_.codec = vin->codecpar->codec_id;
    fmt_.width = vin->codecpar->width;
    fmt_.height = vin->codecpar->height;
    fmt_.timeBase = vin->time_base;
    fmt_.frameRate = vin->r_frame_rate.num > 0 ? vin->r_frame_rate : AVRational{30, 1};
    fmt_.bitrate = infos_[0].bitrate;
    fmt_.range = vin->codecpar->color_range;
    fmt_.primaries = vin->codecpar->color_primaries;
    fmt_.trc = vin->codecpar->color_trc;
    fmt_.space = vin->codecpar->color_space;
    fmt_.chroma = vin->codecpar->chroma_location;

    AVFormatContext* oc = nullptr;
    if (avformat_alloc_output_context2(&oc, nullptr, "mp4", ui::narrow(tmp_).c_str()) < 0 || !oc) return fail(L"无法创建输出文件。");
    oc_.reset(oc);
    // No metadata is copied from the recordings (a new video; nothing like a location goes along).
    vout_ = avformat_new_stream(oc, nullptr);
    if (!vout_) return fail(L"无法创建输出文件。");

    // Some GPUs cannot generate the CAVLC slices required by smart copying.
    // Fall back to encoding the entire timeline with a regular encoder on those PCs.
    Codec ref;
    if (smart_ && anyEncode_) {
      ref = openEncoder(fmt_, true, &res_.encoder);
      if (!ref) {
        smart_ = false;
        segments_.clear();
        for (size_t i = 0; i < clips_.size(); ++i)
          segments_.push_back({static_cast<int>(i), first_[i], last_[i], false});
      }
    }
    if (smart_) {
      if (avcodec_parameters_copy(vout_->codecpar, vin->codecpar) < 0) return fail(L"无法复制画面格式。");
      vout_->codecpar->codec_tag = 0;
      if (infos_[0].extradata.size() > 4) nalLength_ = (infos_[0].extradata[4] & 3) + 1;
      if (anyEncode_) {
        // Both parameter sets in the one avcC: the phone's as they are, the PC encoder's renumbered.
        Bytes sps, pps;
        encoderSets(ref.get(), sps, pps);
        refExtra_.assign(ref->extradata, ref->extradata + ref->extradata_size);
        std::vector<Bytes> phoneSps, phonePps;
        if (!avccSets(infos_[0].extradata, phoneSps, phonePps)) return fail(L"读不懂视频的编码参数。");
        int maxSps = -1, maxPps = -1;
        for (const auto& s : phoneSps) maxSps = std::max(maxSps, nalIds(s).sps);
        for (const auto& p : phonePps) maxPps = std::max(maxPps, nalIds(p).pps);
        ourSps_ = maxSps + 1;
        ourPps_ = maxPps + 1;
        Bytes s2, p2;
        if (!renumber(sps, ourSps_, ourPps_, s2) || !renumber(pps, ourSps_, ourPps_, p2)) return fail(L"处理编码参数时出错。");
        WcamStr avcc{};
        if (wcam_avcc_with(infos_[0].extradata.data(), infos_[0].extradata.size(), s2.data(), s2.size(), p2.data(), p2.size(),
                           &avcc) != 0) {
          return fail(L"处理编码参数时出错。");
        }
        Bytes rec(avcc.ptr, avcc.ptr + avcc.len);
        wcam_str_free(avcc);
        if (sps.size() > 3) rec[3] = std::max(rec[3], sps[3]);  // the record's level: the higher of both
        av_freep(&vout_->codecpar->extradata);
        vout_->codecpar->extradata = static_cast<uint8_t*>(av_mallocz(rec.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (!vout_->codecpar->extradata) return fail(L"内存不足。");
        memcpy(vout_->codecpar->extradata, rec.data(), rec.size());
        vout_->codecpar->extradata_size = static_cast<int>(rec.size());
      }
    } else {
      std::string name;
      pureEnc_ = openEncoder(fmt_, false, &name);
      if (!pureEnc_) return fail(L"这台电脑上没有能用的视频编码器。");
      res_.encoder = name;
      if (avcodec_parameters_from_context(vout_->codecpar, pureEnc_.get()) < 0) return fail(L"无法创建画面轨道。");
      vout_->codecpar->codec_tag = fmt_.codec == AV_CODEC_ID_HEVC ? MKTAG('h', 'v', 'c', '1') : 0;
      // Keep the orientation (the phone stores it beside the picture).
      const AVPacketSideData* sd =
          av_packet_side_data_get(vin->codecpar->coded_side_data, vin->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
      if (sd) {
        AVPacketSideData* d = av_packet_side_data_new(&vout_->codecpar->coded_side_data, &vout_->codecpar->nb_coded_side_data,
                                                      AV_PKT_DATA_DISPLAYMATRIX, sd->size, 0);
        if (d) memcpy(d->data, sd->data, sd->size);
      }
    }
    vout_->time_base = otb_;
    vout_->disposition = AV_DISPOSITION_DEFAULT;

    // Sound: AAC like the merged files.
    const AVCodec* aac = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!aac) return fail(L"找不到 AAC 编码器。");
    aenc_.reset(avcodec_alloc_context3(aac));
    aenc_->sample_rate = kRate;
    aenc_->sample_fmt = AV_SAMPLE_FMT_FLTP;
    av_channel_layout_default(&aenc_->ch_layout, 2);
    aenc_->bit_rate = 192000;
    aenc_->time_base = {1, kRate};
    if (oc->oformat->flags & AVFMT_GLOBALHEADER) aenc_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (avcodec_open2(aenc_.get(), aac, nullptr) < 0) return fail(L"无法打开 AAC 编码器。");
    aout_ = avformat_new_stream(oc, nullptr);
    if (!aout_ || avcodec_parameters_from_context(aout_->codecpar, aenc_.get()) < 0) return fail(L"无法创建声音轨道。");
    aout_->time_base = aenc_->time_base;
    aout_->disposition = AV_DISPOSITION_DEFAULT;
    aframe_.reset(av_frame_alloc());
    aframe_->format = AV_SAMPLE_FMT_FLTP;
    aframe_->sample_rate = kRate;
    av_channel_layout_copy(&aframe_->ch_layout, &aenc_->ch_layout);
    aframe_->nb_samples = aenc_->frame_size > 0 ? aenc_->frame_size : 1024;
    if (av_frame_get_buffer(aframe_.get(), 0) < 0) return fail(L"内存不足。");

    int r = avio_open(&oc->pb, ui::narrow(tmp_).c_str(), AVIO_FLAG_WRITE);
    if (r < 0) return fail(L"无法写入输出文件（" + ui::widen(errText(r)) + L"）。");
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "movflags", "+faststart", 0);
    r = avformat_write_header(oc, &opts);
    av_dict_free(&opts);
    if (r < 0) return fail(L"无法写入输出文件（" + ui::widen(errText(r)) + L"）。");
    pkt_.reset(av_packet_alloc());
    apkt_.reset(av_packet_alloc());
    return true;
  }

  // ---- writing

  bool writeVideo(AVPacket* p, double endSeconds) {
    if (!pumpAudio(endSeconds + 0.5)) return false;
    av_packet_rescale_ts(p, otb_, vout_->time_base);
    p->stream_index = vout_->index;
    p->pos = -1;
    int r = av_interleaved_write_frame(oc_.get(), p);
    if (r < 0) return fail(L"写入视频时出错（磁盘满了？）。");
    report(endSeconds);
    return true;
  }

  // Its own packet: this runs while a video packet waits in pkt_ (writeVideo pumps sound first).
  bool writeAudioPackets() {
    for (;;) {
      int e = avcodec_receive_packet(aenc_.get(), apkt_.get());
      if (e == AVERROR(EAGAIN) || e == AVERROR_EOF) return true;
      if (e < 0) return fail(L"编码声音时出错。");
      apkt_->stream_index = aout_->index;
      av_packet_rescale_ts(apkt_.get(), aenc_->time_base, aout_->time_base);
      if (av_interleaved_write_frame(oc_.get(), apkt_.get()) < 0) return fail(L"写入声音时出错（磁盘满了？）。");
    }
  }

  bool pumpAudio(double untilSeconds) {
    int64_t target = std::min(totalSamples_, std::llround(untilSeconds * kRate));
    while (audioDone_ < target) {
      if (av_frame_make_writable(aframe_.get()) < 0) return fail(L"内存不足。");
      int want = aenc_->frame_size > 0 ? aenc_->frame_size : 1024;
      want = static_cast<int>(std::min<int64_t>(want, totalSamples_ - audioDone_));
      size_t got = audio_->read(reinterpret_cast<float*>(aframe_->data[0]), reinterpret_cast<float*>(aframe_->data[1]),
                                static_cast<size_t>(want));
      if (got == 0) {
        totalSamples_ = audioDone_;  // the clips had less than planned: end here
        break;
      }
      aframe_->nb_samples = static_cast<int>(got);
      aframe_->pts = audioDone_;
      audioDone_ += static_cast<int64_t>(got);
      if (avcodec_send_frame(aenc_.get(), aframe_.get()) < 0 || !writeAudioPackets()) return fail(L"编码声音时出错。");
    }
    return true;
  }

  // Packets an encoder has ready. Mixed with copied H.264: only the slices go on, renumbered,
  // with length prefixes like the copied ones; their parameter sets are in the track's avcC.
  bool writeEncoded(AVCodecContext* enc) {
    for (;;) {
      int e = avcodec_receive_packet(enc, pkt_.get());
      if (e == AVERROR(EAGAIN) || e == AVERROR_EOF) return true;
      if (e < 0) return fail(L"重新压缩画面时出错。");
      pkt_->dts = pkt_->pts;
      auto it = durations_.find(pkt_->pts);
      if (it != durations_.end()) {
        pkt_->duration = it->second;
        durations_.erase(it);
      }
      double endSeconds = static_cast<double>(pkt_->pts + pkt_->duration) * av_q2d(otb_);
      if (smart_) {
        Bytes data;
        bool key = false;
        for (const auto& nal : annexbNals(pkt_->data, static_cast<size_t>(pkt_->size))) {
          int type = nal[0] & 0x1f;
          if (type != 1 && type != 5) continue;
          Bytes nn;
          if (!renumber(nal, ourSps_, ourPps_, nn)) return fail(L"处理重新压缩的画面时出错。");
          key = key || type == 5;
          size_t len = nn.size();
          for (int b = nalLength_ - 1; b >= 0; --b) data.push_back(static_cast<uint8_t>(len >> (8 * b)));
          data.insert(data.end(), nn.begin(), nn.end());
        }
        Packet np(av_packet_alloc());
        if (!np || av_new_packet(np.get(), static_cast<int>(data.size())) < 0) return fail(L"内存不足。");
        memcpy(np->data, data.data(), data.size());
        av_packet_copy_props(np.get(), pkt_.get());
        np->flags = key ? AV_PKT_FLAG_KEY : 0;
        av_packet_unref(pkt_.get());
        if (!writeVideo(np.get(), endSeconds)) return false;
      } else if (!writeVideo(pkt_.get(), endSeconds)) {
        return false;
      }
      ++res_.encodedFrames;
    }
  }

  bool copySegment(const Segment& s) {
    const MediaInfo& m = infos_[static_cast<size_t>(s.clip)];
    Input in = openInput(clips_[static_cast<size_t>(s.clip)].path);
    if (!in) return fail(ui::fmt(L"打不开第 %d 段的文件。", s.clip + 1));
    int vi = av_find_best_stream(in.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi < 0) return fail(L"文件里没有画面。");
    only(in.get(), vi);
    AVStream* st = in->streams[vi];
    double tb = av_q2d(st->time_base);
    av_seek_frame(in.get(), vi, m.firstPts + std::llround(m.frames[static_cast<size_t>(s.from)] / tb), AVSEEK_FLAG_BACKWARD);
    double from = m.frames[static_cast<size_t>(s.from)], end = m.frameTime(s.to);
    double base = start_[static_cast<size_t>(s.clip)] - in_[static_cast<size_t>(s.clip)];
    double otb = av_q2d(otb_);
    int copied = 0;
    Packet p(av_packet_alloc());
    while (!cancel_ && av_read_frame(in.get(), p.get()) >= 0) {
      if (p->stream_index != vi) {
        av_packet_unref(p.get());
        continue;
      }
      int64_t ts = p->pts != AV_NOPTS_VALUE ? p->pts : p->dts;
      double t = static_cast<double>(ts - m.firstPts) * tb;
      if (t < from - 1e-4) {
        av_packet_unref(p.get());
        continue;
      }
      if (t >= end - 1e-4) {
        av_packet_unref(p.get());
        break;
      }
      int i = m.frameAt(t);
      double next = i + 1 < s.to ? m.frames[static_cast<size_t>(i) + 1] : end;
      p->pts = p->dts = std::llround((base + t) / otb);
      p->duration = std::llround((base + next) / otb) - p->pts;
      if (!writeVideo(p.get(), base + next)) return false;
      ++copied;
    }
    if (cancel_) return fail(L"已取消。");
    if (copied != s.to - s.from) return fail(ui::fmt(L"第 %d 段的画面少了 %d 帧。", s.clip + 1, s.to - s.from - copied));
    res_.copiedFrames += copied;
    return true;
  }

  bool encodeSegment(const Segment& s) {
    const MediaInfo& m = infos_[static_cast<size_t>(s.clip)];
    Input in = openInput(clips_[static_cast<size_t>(s.clip)].path);
    if (!in) return fail(ui::fmt(L"打不开第 %d 段的文件。", s.clip + 1));
    int vi = av_find_best_stream(in.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi < 0) return fail(L"文件里没有画面。");
    only(in.get(), vi);
    AVStream* st = in->streams[vi];
    Codec dec = openDecoder(st);
    if (!dec) return fail(L"无法解码画面。");
    Codec own;
    AVCodecContext* enc = pureEnc_.get();
    if (smart_) {
      std::string name;
      own = openEncoder(fmt_, true, &name);
      if (!own) return fail(L"打不开视频编码器。");
      if (Bytes(own->extradata, own->extradata + own->extradata_size) != refExtra_) return fail(L"视频编码器的参数变了，请重试。");
      enc = own.get();
    }
    double tb = av_q2d(st->time_base);
    av_seek_frame(in.get(), vi, m.firstPts + std::llround(m.frames[static_cast<size_t>(s.from)] / tb), AVSEEK_FLAG_BACKWARD);
    double from = m.frames[static_cast<size_t>(s.from)], end = m.frameTime(s.to);
    double base = start_[static_cast<size_t>(s.clip)] - in_[static_cast<size_t>(s.clip)];
    double otb = av_q2d(otb_);
    int sent = 0;
    bool done = false, first = true;
    FitFrame fit;
    int turn = (m.rotation - infos_[0].rotation + 360) % 360;
    Frame f(av_frame_alloc());
    Packet p(av_packet_alloc());
    auto handle = [&](AVFrame* fr) -> bool {
      int64_t ts = fr->best_effort_timestamp != AV_NOPTS_VALUE ? fr->best_effort_timestamp : fr->pts;
      double t = static_cast<double>(ts - m.firstPts) * tb;
      if (t < from - 1e-4) return true;  // only decoded for the frames after it
      if (t >= end - 1e-4) {
        done = true;
        return true;
      }
      int i = m.frameAt(t);
      double next = i + 1 < s.to ? m.frames[static_cast<size_t>(i) + 1] : end;
      AVFrame* src = fit.convert(fr, enc, turn);
      if (!src) return fail(L"无法转换视频尺寸或画面方向。");
      src->pts = std::llround((base + t) / otb);
      src->duration = std::llround((base + next) / otb) - src->pts;
      // The segment starts with an IDR frame; the encoder decides the rest.
      src->pict_type = first ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
      if (!first) src->flags &= ~AV_FRAME_FLAG_KEY;
      durations_[src->pts] = src->duration;
      first = false;
      if (avcodec_send_frame(enc, src) < 0) return fail(L"重新压缩画面时出错。");
      ++sent;
      return writeEncoded(enc);
    };
    auto drain = [&]() -> bool {
      while (!done && avcodec_receive_frame(dec.get(), f.get()) == 0) {
        bool ok = handle(f.get());
        av_frame_unref(f.get());
        if (!ok) return false;
      }
      return true;
    };
    bool ok = true;
    while (ok && !done && !cancel_ && av_read_frame(in.get(), p.get()) >= 0) {
      if (p->stream_index == vi && avcodec_send_packet(dec.get(), p.get()) >= 0) ok = drain();
      av_packet_unref(p.get());
    }
    if (ok && !done && !cancel_) {
      avcodec_send_packet(dec.get(), nullptr);
      ok = drain();
    }
    if (!ok) return false;
    if (cancel_) return fail(L"已取消。");
    if (sent != s.to - s.from) return fail(ui::fmt(L"第 %d 段重新压缩时少了 %d 帧。", s.clip + 1, s.to - s.from - sent));
    if (smart_) {
      // This encoder is done: everything it holds comes out before the copied frames that follow.
      avcodec_send_frame(enc, nullptr);
      if (!writeEncoded(enc)) return false;
    }
    return true;
  }

  bool writeAll() {
    for (const auto& s : segments_) {
      if (cancel_) return fail(L"已取消。");
      if (!(s.copy ? copySegment(s) : encodeSegment(s))) return false;
    }
    if (pureEnc_) {
      avcodec_send_frame(pureEnc_.get(), nullptr);
      if (!writeEncoded(pureEnc_.get())) return false;
    }
    if (!pumpAudio(total_ + 1)) return false;
    avcodec_send_frame(aenc_.get(), nullptr);
    return writeAudioPackets();
  }

  bool close() {
    if (av_write_trailer(oc_.get()) < 0) return fail(L"写入输出文件时出错。");
    avio_closep(&oc_->pb);
    oc_.reset();
    return true;
  }

  // ---- the check

  bool verify() {
    if (progress_) progress_(0.94f);
    Input chk = openInput(tmp_);
    if (!chk) return fail(L"导出的文件打不开。");
    int vi = av_find_best_stream(chk.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    int ai = av_find_best_stream(chk.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (vi < 0 || ai < 0) return fail(L"导出的文件不完整。");
    AVStream* st = chk->streams[vi];
    int expected = res_.copiedFrames + res_.encodedFrames;
    int frames = 0;
    int entries = avformat_index_get_entries_count(st);
    frames = entries > 0 ? entries : static_cast<int>(st->nb_frames);
    if (frames != expected) return fail(ui::fmt(L"导出的文件帧数不对（%d，应为 %d）。", frames, expected));
    double dur = st->duration > 0 ? static_cast<double>(st->duration) * av_q2d(st->time_base) : 0;
    if (std::abs(dur - total_) > 0.05) return fail(ui::fmt(L"导出的文件长度不对（%.2f 秒，应为 %.2f 秒）。", dur, total_));
    // Decode at every join: the re-encoded frames, and the first frames of every copied stretch.
    Codec dec;
    {
      const AVCodec* d = avcodec_find_decoder(st->codecpar->codec_id);
      dec.reset(d ? avcodec_alloc_context3(d) : nullptr);
      if (!dec || avcodec_parameters_to_context(dec.get(), st->codecpar) < 0) return fail(L"无法检查导出的文件。");
      dec->err_recognition = AV_EF_EXPLODE | AV_EF_BITSTREAM | AV_EF_BUFFER;
      dec->thread_count = 1;
      dec->pkt_timebase = st->time_base;
      if (avcodec_open2(dec.get(), d, nullptr) < 0) return fail(L"无法检查导出的文件。");
    }
    only(chk.get(), vi);
    Frame f(av_frame_alloc());
    Packet p(av_packet_alloc());
    for (const auto& s : segments_) {
      const MediaInfo& m = infos_[static_cast<size_t>(s.clip)];
      // Where the segment's first frame was written (the same sum as when writing it).
      double base = start_[static_cast<size_t>(s.clip)] - in_[static_cast<size_t>(s.clip)];
      int64_t at = av_rescale_q(std::llround((base + m.frames[static_cast<size_t>(s.from)]) / av_q2d(otb_)), otb_, st->time_base);
      // Mixed streams: all re-encoded frames (under a second each); otherwise the first frames.
      int want = std::min(s.to - s.from, s.copy || !smart_ ? 3 : 90);
      avcodec_flush_buffers(dec.get());
      if (av_seek_frame(chk.get(), vi, at, AVSEEK_FLAG_BACKWARD) < 0) return fail(L"检查导出的文件时出错。");
      int got = 0;
      bool first = true;
      while (got < want && av_read_frame(chk.get(), p.get()) >= 0) {
        if (p->pts != AV_NOPTS_VALUE && p->pts < at - 1) {  // the seek landed before the segment
          av_packet_unref(p.get());
          continue;
        }
        if (first && (!(p->flags & AV_PKT_FLAG_KEY) || std::llabs(p->pts - at) > 1)) {
          return fail(ui::fmt(L"导出的文件在第 %d 段的接缝处不是关键帧。", s.clip + 1));
        }
        first = false;
        int r = avcodec_send_packet(dec.get(), p.get());
        av_packet_unref(p.get());
        if (r < 0) return fail(ui::fmt(L"导出的文件在第 %d 段的接缝处解码出错。", s.clip + 1));
        while (avcodec_receive_frame(dec.get(), f.get()) == 0) {
          ++got;
          av_frame_unref(f.get());
        }
      }
      if (got < want) {
        avcodec_send_packet(dec.get(), nullptr);
        while (avcodec_receive_frame(dec.get(), f.get()) == 0) {
          ++got;
          av_frame_unref(f.get());
        }
      }
      if (got < want) return fail(ui::fmt(L"导出的文件在第 %d 段的接缝处少了画面。", s.clip + 1));
      if (cancel_) return fail(L"已取消。");
    }
    if (progress_) progress_(1.f);
    return true;
  }

  const std::vector<ExportClip>& clips_;
  std::wstring output_, tmp_;
  const std::function<void(float)>& progress_;
  const std::atomic<bool>& cancel_;
  ExportResult res_;
  std::vector<MediaInfo> infos_;
  std::vector<int> first_, last_;
  std::vector<double> in_, start_;
  std::vector<Segment> segments_;
  double total_ = 0;
  int64_t totalSamples_ = 0, audioDone_ = 0;
  bool anyCopy_ = false, anyEncode_ = false, smart_ = false;
  Format fmt_;
  AVRational otb_{1, 90000};
  Input src0_;
  struct OutputCloser {
    void operator()(AVFormatContext* oc) const {
      if (oc->pb) avio_closep(&oc->pb);
      avformat_free_context(oc);
    }
  };
  std::unique_ptr<AVFormatContext, OutputCloser> oc_;
  AVStream* vout_ = nullptr;
  AVStream* aout_ = nullptr;
  Codec pureEnc_, aenc_;
  Frame aframe_;
  Packet pkt_, apkt_;
  Bytes refExtra_;
  int ourSps_ = 1, ourPps_ = 1, nalLength_ = 4;
  std::map<int64_t, int64_t> durations_;
  std::unique_ptr<SoundReader> audio_;
  ULONGLONG lastProgress_ = 0;
};

}  // namespace

ExportResult exportVideo(const std::vector<ExportClip>& clips, const std::wstring& output,
                         const std::function<void(float)>& progress, const std::atomic<bool>& cancel) {
  Job job(clips, output, progress, cancel);
  return job.run();
}

}  // namespace media
