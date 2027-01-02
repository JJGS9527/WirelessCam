#include "screen/Video.h"
#include "ui/Base.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>

#pragma warning(push,0)
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}
#pragma warning(pop)

namespace screen {
namespace {
void checked(int status,const wchar_t* what) {
  if (status>=0) return;
  char text[AV_ERROR_MAX_STRING_SIZE]{};
  av_strerror(status,text,sizeof text);
  throw Failure{std::wstring(what)+L"  "+ui::widen(text)};
}
struct Stream {
  AVCodecContext* codec=nullptr;
  AVStream* track=nullptr;
  AVFrame* frame=av_frame_alloc();
  int64_t next=0;
  ~Stream(){avcodec_free_context(&codec);av_frame_free(&frame);}
};
AVPixelFormat choose(const AVCodec* c,AVCodecContext* codec) {
  const void* cfg=nullptr;
  int n=0;
  if (avcodec_get_supported_config(codec,c,AV_CODEC_CONFIG_PIX_FORMAT,0,&cfg,&n)<0 || !cfg)
    return AV_PIX_FMT_YUV420P;
  auto f=static_cast<const AVPixelFormat*>(cfg);
  for (auto want:{AV_PIX_FMT_NV12,AV_PIX_FMT_YUV420P})
    if (std::find(f,f+n,want)!=f+n) return want;
  return AV_PIX_FMT_NONE;
}

void encoder(Stream& v, Size size, int rate, bool hevc) {
  const char* h264[]{"h264_nvenc","h264_qsv","h264_amf","h264_mf","libopenh264","libx264",nullptr};
  const char* h265[]{"hevc_nvenc","hevc_qsv","hevc_amf","hevc_mf","libkvazaar","libx265",nullptr};
  for (auto name=hevc?h265:h264;*name;++name) {
    auto c=avcodec_find_encoder_by_name(*name);
    if (!c) continue;
    auto enc=avcodec_alloc_context3(c);
    if (!enc) continue;
    enc->width=size.w;enc->height=size.h;
    enc->pix_fmt=choose(c,enc);
    if (enc->pix_fmt==AV_PIX_FMT_NONE) {avcodec_free_context(&enc);continue;}
    enc->framerate={rate,1};
    enc->time_base={1,rate};
    enc->gop_size=rate;
    enc->max_b_frames=0;
    enc->color_primaries=AVCOL_PRI_BT709;
    enc->color_trc=AVCOL_TRC_BT709;
    enc->colorspace=AVCOL_SPC_BT709;
    enc->color_range=AVCOL_RANGE_MPEG;
    enc->flags|=AV_CODEC_FLAG_GLOBAL_HEADER;
    enc->bit_rate=std::clamp<int64_t>(int64_t(size.w)*size.h*rate/(hevc?6:4),3'000'000,140'000'000);
    AVDictionary* opts=nullptr;
    if (strstr(*name,"nvenc")) {
      // Give fine UI text and scrolling edges more headroom. Keep lookahead
      // and B frames disabled so a slow encoder can't stall the capture clock.
      av_dict_set(&opts,"preset","p5",0);
      av_dict_set(&opts,"tune","hq",0);
      av_dict_set(&opts,"rc","vbr",0);
      av_dict_set(&opts,"cq",hevc?"15":"13",0);
      av_dict_set(&opts,"zerolatency","1",0);
    } else if (strstr(*name,"qsv")) {
      av_dict_set(&opts,"preset","veryfast",0);
      av_dict_set(&opts,"async_depth","2",0);
    } else if (strstr(*name,"_mf")) {
      av_dict_set(&opts,"rate_control","quality",0);
      av_dict_set(&opts,"quality","90",0);
    } else if (strstr(*name,"libx") || strstr(*name,"kvazaar")) {
      av_dict_set(&opts,"preset","veryfast",0);
    }
    auto status=avcodec_open2(enc,c,&opts);
    av_dict_free(&opts);
    if (status>=0) {v.codec=enc;return;}
    avcodec_free_context(&enc);
  }
  throw Failure{hevc?L"无法打开 HEVC 编码器，请选择 H.264。":L"无法打开 H.264 编码器，请更新显卡驱动或降低录制尺寸。"};
}
}  // namespace

struct Writer::Impl {
  std::wstring finalPath,temp;
  AVFormatContext* file=nullptr;
  Stream video;
  std::vector<std::unique_ptr<Stream>> audio;
  AVPacket* packet=av_packet_alloc();
  SwsContext* convert=nullptr;
  bool owned=false;
  ~Impl(){
    if(file){if(file->pb) avio_closep(&file->pb);avformat_free_context(file);}
    av_packet_free(&packet);
    sws_freeContext(convert);
    if(owned) DeleteFileW(temp.c_str());
  }
  void add(Stream& s,const std::string& name) {
    s.track=avformat_new_stream(file,nullptr);
    if (!s.track || !s.frame || !packet) throw Failure{L"创建录制轨道时内存不足。"};
    checked(avcodec_parameters_from_context(s.track->codecpar,s.codec),L"写入轨道参数失败");
    s.track->time_base=s.codec->time_base;
    av_dict_set(&s.track->metadata,"handler_name",name.c_str(),0);
  }
  void write(Stream& s,AVFrame* frame) {
    checked(avcodec_send_frame(s.codec,frame),L"编码器无法接收画面或声音");
    for(;;) {
      int code=avcodec_receive_packet(s.codec,packet);
      if(code==AVERROR(EAGAIN) || code==AVERROR_EOF) break;
      checked(code,L"压缩录制文件失败");
      if (packet->duration<=0 && &s==&video) packet->duration=1;
      av_packet_rescale_ts(packet,s.codec->time_base,s.track->time_base);
      packet->stream_index=s.track->index;
      checked(av_interleaved_write_frame(file,packet),L"写入录屏失败，请检查可用空间");
      av_packet_unref(packet);
    }
  }
  void submit() {
    video.frame->pts=video.next;
    video.frame->duration=1;
    write(video,video.frame);
    ++video.next;
  }
};
Writer::Writer():impl_(std::make_unique<Impl>()){}
Writer::~Writer()=default;

void Writer::open(const std::wstring& path, Size size,int rate,bool hevc,const std::vector<std::string>& tracks) {
  auto& p=*impl_;
  if(size.w<2 || size.h<2 || (size.w|size.h)&1 || rate<=0) throw Failure{L"无效的画面尺寸或帧率。"};
  p.finalPath=path;
  p.temp=path+L".writing";
  if (GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES) throw Failure{L"已有同名文件，请换个文件名。"};
  auto file=CreateFileW(p.temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
  if(file==INVALID_HANDLE_VALUE) throw Failure{L"无法新建视频，请检查目录权限或重名文件。"};
  CloseHandle(file);
  p.owned=true;
  auto target=ui::narrow(p.temp);
  checked(avformat_alloc_output_context2(&p.file,nullptr,"mp4",target.c_str()),L"创建 MP4 失败");
  auto& v=p.video;
  encoder(v,size,rate,hevc);
  p.add(v,"Screen");
  v.track->avg_frame_rate={rate,1};
  if (hevc) v.track->codecpar->codec_tag=MKTAG('h','v','c','1');
  v.frame->format=v.codec->pix_fmt;
  v.frame->width=size.w;v.frame->height=size.h;
  v.frame->color_range=AVCOL_RANGE_MPEG;
  v.frame->colorspace=AVCOL_SPC_BT709;
  checked(av_frame_get_buffer(v.frame,32),L"无法分配录屏缓冲区");
  for(const auto& name:tracks) {
    auto& s=*p.audio.emplace_back(std::make_unique<Stream>());
    auto aac=avcodec_find_encoder(AV_CODEC_ID_AAC);
    if(!aac || !(s.codec=avcodec_alloc_context3(aac))) throw Failure{L"找不到 AAC 编码器。"};
    s.codec->sample_rate=48000;
    s.codec->bit_rate=192000;
    av_channel_layout_default(&s.codec->ch_layout,2);
    s.codec->time_base={1,48000};
    s.codec->sample_fmt=AV_SAMPLE_FMT_FLTP;
    s.codec->flags|=AV_CODEC_FLAG_GLOBAL_HEADER;
    checked(avcodec_open2(s.codec,aac,nullptr),L"打开 AAC 编码器失败");
    p.add(s,name);
    s.track->disposition=p.audio.size()==1 ? AV_DISPOSITION_DEFAULT : 0;
    s.frame->nb_samples=1024;
    s.frame->sample_rate=48000;
    s.frame->format=s.codec->sample_fmt;
    av_channel_layout_default(&s.frame->ch_layout,2);
    checked(av_frame_get_buffer(s.frame,0),L"分配音频缓冲区失败");
  }
  checked(avio_open(&p.file->pb,target.c_str(),AVIO_FLAG_WRITE),L"打开 MP4 失败");
  checked(avformat_write_header(p.file,nullptr),L"写入 MP4 头部失败");
}
std::wstring Writer::codec() const {return ui::widen(impl_->video.codec->codec->name);}
int64_t Writer::frames() const {return impl_->video.next;}

void Writer::bgra(const uint8_t* data,int stride) {
  auto& p=*impl_;
  AVFrame* f=p.video.frame;
  checked(av_frame_make_writable(f),L"分配视频帧失败");
  if(!p.convert) {
    p.convert=sws_getContext(f->width,f->height,AV_PIX_FMT_BGRA,f->width,f->height,
                    static_cast<AVPixelFormat>(f->format),SWS_FAST_BILINEAR,nullptr,nullptr,nullptr);
    if(!p.convert) throw Failure{L"初始化屏幕色彩转换失败。"};
    const int* mat=sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(p.convert,mat,1,mat,0,0,1<<16,1<<16);
  }
  const uint8_t* src[]{data,nullptr,nullptr,nullptr};
  int pitches[]{stride,0,0,0};
  if(sws_scale(p.convert,src,pitches,0,f->height,f->data,f->linesize)!=f->height)
    throw Failure{L"屏幕色彩转换失败。"};
  p.submit();
}
void Writer::nv12(const uint8_t* data,int stride) {
  auto& p=*impl_;
  AVFrame* f=p.video.frame;
  checked(av_frame_make_writable(f),L"分配视频帧失败");
  for(int y=0;y<f->height;++y)
    memcpy(f->data[0]+y*f->linesize[0],data+y*stride,f->width);
  data+=stride*f->height;
  for(int y=0;y<f->height/2;++y) {
    const auto* src=data+y*stride;
    if(f->format==AV_PIX_FMT_NV12) memcpy(f->data[1]+y*f->linesize[1],src,f->width);
    else {
      auto u=f->data[1]+y*f->linesize[1],v=f->data[2]+y*f->linesize[2];
      for(int x=0;x<f->width/2;++x) { u[x]=src[2*x];v[x]=src[2*x+1]; }
    }
  }
  p.submit();
}
void Writer::repeat() {
  if(frames()==0) throw Failure{L"没有可重复的视频帧。"};
  impl_->submit();
}
void Writer::audio(int track,const float* left,const float* right,int count) {
  if(count<1 || count>1024 || track<0 || static_cast<size_t>(track)>=impl_->audio.size())
    throw Failure{L"音轨参数不正确。"};
  auto& a=*impl_->audio[track];
  a.frame->nb_samples=count;
  checked(av_frame_make_writable(a.frame),L"分配音频帧失败");
  memcpy(a.frame->data[0],left,count*sizeof(float));
  memcpy(a.frame->data[1],right,count*sizeof(float));
  a.frame->pts=a.next;
  a.next+=count;
  impl_->write(a,a.frame);
}
void Writer::finish() {
  auto& p=*impl_;
  if(!frames()) throw Failure{L"没有录到视频画面。"};
  p.write(p.video,nullptr);
  for(auto& s:p.audio) p.write(*s,nullptr);
  checked(av_write_trailer(p.file),L"完成录制文件失败");
  int error=p.file->pb->error;
  checked(avio_closep(&p.file->pb),L"保存录屏失败");
  checked(error,L"保存录屏失败");
  p.owned=false;  // retain a complete .writing file if the final name was taken
  if (!MoveFileExW(p.temp.c_str(),p.finalPath.c_str(),MOVEFILE_WRITE_THROUGH))
    throw Failure{L"文件名已被占用，视频保存在 "+p.temp};
}
}  // namespace screen
