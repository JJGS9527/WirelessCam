#include "screen/Texture.h"
#include "media/SoundReader.h"
#include "ui/Base.h"

#include <algorithm>
#include <cmath>
#include <d2d1_1helper.h>

#pragma warning(push,0)
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}
#pragma warning(pop)

namespace screen {
namespace {
void arrow(ID2D1DeviceContext* dc,ID2D1SolidColorBrush* brush,D2D1_POINT_2F pos,float unit,float alpha,bool shadow) {
  using namespace D2D1;
  ComPtr<ID2D1Factory> factory;
  dc->GetFactory(&factory);
  ComPtr<ID2D1PathGeometry> path;
  ComPtr<ID2D1GeometrySink> sink;
  if(FAILED(factory->CreatePathGeometry(&path)) || FAILED(path->Open(&sink)))return;
  auto pt=[&](float x,float y){return Point2F(pos.x+x*unit,pos.y+y*unit);};
  sink->BeginFigure(pt(0,0),D2D1_FIGURE_BEGIN_FILLED);
  for(auto v:{pt(0,17),pt(4.6f,12.6f),pt(8.1f,20),pt(11,18.6f),pt(7.6f,11.5f),pt(13.6f,11.5f)})sink->AddLine(v);
  sink->EndFigure(D2D1_FIGURE_END_CLOSED);
  if(FAILED(sink->Close()))return;
  if(shadow) {
    brush->SetColor(ColorF(0x000000,alpha*.21f));
    dc->DrawGeometry(path.Get(),brush,3.9f*unit);
  }
  brush->SetColor(ColorF(0x101215,alpha));
  dc->DrawGeometry(path.Get(),brush,2.1f*unit);
  brush->SetColor(ColorF(0xffffff,alpha));
  dc->FillGeometry(path.Get(),brush);
}
void must(HRESULT hr) {
  if(FAILED(hr))throw Failure{ui::fmt(L"无法绘制运镜画面（0x%08X）。",unsigned(hr))};
}
class Compositor {
 public:
  explicit Compositor(const Take& take):take_(take) {
    gpu_.allocate(take.output());
    ComPtr<IDXGIDevice> dx;
    must(gpu_.device.As(&dx));
    ComPtr<ID2D1Device> device;
    D2D1_CREATION_PROPERTIES options{D2D1_THREADING_MODE_SINGLE_THREADED,D2D1_DEBUG_LEVEL_NONE,D2D1_DEVICE_CONTEXT_OPTIONS_NONE};
    must(D2D1CreateDevice(dx.Get(),&options,&device));
    must(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&dc_));
    auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE));
    ComPtr<IDXGISurface> surface;
    must(gpu_.image.As(&surface));
    must(dc_->CreateBitmapFromDxgiSurface(surface.Get(),&props,&target_));
    dc_->SetTarget(target_.Get());
    props.bitmapOptions=D2D1_BITMAP_OPTIONS_NONE;
    auto s=take.source;
    must(dc_->CreateBitmap({UINT(s.w),UINT(s.h)},nullptr,0,&props,&input_));
    pixels_.resize(size_t(s.w)*s.h*4);
  }
  ~Compositor(){sws_freeContext(scale_);}
  void frame(AVFrame* f,Writer& writer) {
    int w=take_.source.w,h=take_.source.h;
    if(f->width!=w || f->height!=h)throw Failure{L"原片的尺寸与录屏记录不一致。"};
    scale_=sws_getCachedContext(scale_,w,h,static_cast<AVPixelFormat>(f->format),w,h,AV_PIX_FMT_BGRA,
                                  SWS_BICUBIC,nullptr,nullptr,nullptr);
    if(!scale_)throw Failure{L"无法转换原片颜色。"};
    auto mat=sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(scale_,mat,f->color_range==AVCOL_RANGE_JPEG,mat,1,0,1<<16,1<<16);
    uint8_t* out[]={pixels_.data(),nullptr,nullptr,nullptr};
    int stride[]={w*4,0,0,0};
    if(sws_scale(scale_,f->data,f->linesize,0,h,out,stride)!=h)throw Failure{L"解码原片画面失败。"};
    must(input_->CopyFromMemory(nullptr,pixels_.data(),stride[0]));
    auto sz=take_.output();
    // Decode and upload each source picture once. Evaluate the camera,
    // cursor and click animation at the exact time of each output picture.
    int rate=take_.outputFps();
    for(int i=0;i<rate/take_.fps;++i) {
      dc_->BeginDraw();
      drawScene(dc_.Get(),input_.Get(),{0,0,float(sz.w),float(sz.h)},take_,writer.frames()/double(rate),false);
      must(dc_->EndDraw());
      gpu_.encode(writer);
    }
  }
 private:
  const Take& take_;
  Texture gpu_;
  ComPtr<ID2D1DeviceContext> dc_;
  ComPtr<ID2D1Bitmap1> target_,input_;
  SwsContext* scale_=nullptr;
  std::vector<uint8_t> pixels_;
};
struct Input {
  AVFormatContext* source=nullptr;
  AVCodecContext* codec=nullptr;
  AVFrame* frame=av_frame_alloc();
  AVPacket* packet=av_packet_alloc();
  int stream=-1;
  ~Input(){
    av_packet_free(&packet);av_frame_free(&frame);avcodec_free_context(&codec);avformat_close_input(&source);
  }
  void open(const Take& take){
    const AVCodec* dec=nullptr;
    if(!packet || !frame || avformat_open_input(&source,ui::narrow(take.path).c_str(),nullptr,nullptr)<0 ||
       avformat_find_stream_info(source,nullptr)<0 ||
       (stream=av_find_best_stream(source,AVMEDIA_TYPE_VIDEO,-1,-1,&dec,0))<0 || !dec ||
       !(codec=avcodec_alloc_context3(dec)) ||
       avcodec_parameters_to_context(codec,source->streams[stream]->codecpar)<0)
      throw Failure{L"无法读取录屏原片，请检查文件是否仍在原位置。"};
    codec->thread_count=4;
    if(avcodec_open2(codec,dec,nullptr)<0)throw Failure{L"无法打开录屏解码器。"};
  }
};
}  // namespace

void drawScene(ID2D1DeviceContext* dc,ID2D1Bitmap* bitmap,D2D1_RECT_F dest,
               const Take& take,double time,bool original) {
  auto f=original?Frame{}:take.at(time);
  auto src=bitmap->GetSize();
  double left=f.x-.5/f.z,top=f.y-.5/f.z;
  D2D1_RECT_F crop{float(left*src.width),float(top*src.height),float((left+1/f.z)*src.width),float((top+1/f.z)*src.height)};
  dc->DrawBitmap(bitmap,&dest,1,D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,&crop);
  if(original)return;
  drawPointer(dc,dest,f,take.cursor(time),take.edit.settings,&take,time);
}

void drawPointer(ID2D1DeviceContext* dc,D2D1_RECT_F dest,Frame f,const Pointer& m,
                 const Settings& opt,const Take* trail,double time) {
  if(!opt.pointer || m.alpha<=0)return;
  double left=f.x-.5/f.z,top=f.y-.5/f.z;
  ComPtr<ID2D1SolidColorBrush> brush;
  if(FAILED(dc->CreateSolidColorBrush(D2D1::ColorF(0xffffff),&brush)))return;
  auto transform=[&](double x,double y){return D2D1::Point2F(dest.left+float((x-left)*f.z)*(dest.right-dest.left),
                                                       dest.top+float((y-top)*f.z)*(dest.bottom-dest.top));};
  dc->PushAxisAlignedClip(dest,D2D1_ANTIALIAS_MODE_ALIASED);
  float size=std::max(.03f,std::min(dest.right-dest.left,dest.bottom-dest.top)/820.f);
  float alpha=static_cast<float>(m.alpha);
  float unit=size*float(m.scale);
  auto pos=transform(m.x,m.y);
  constexpr unsigned colors[]{0xffc338,0x56dcff,0xff694e,0x76f2a8};
  auto color=colors[std::clamp(opt.color,0,3)];
  if(trail && opt.trail>0) {
    for(int j=10;j>=1;--j){
      auto previous=trail->cursor(time-j*.03*opt.trail);
      if(previous.alpha<=0)continue;
      auto p=transform(previous.x,previous.y);
      float radius=(5-.3f*j)*unit;
      brush->SetColor(D2D1::ColorF(color,alpha*(11-j)*.045f));
      dc->FillEllipse(D2D1::Ellipse(p,radius,radius),brush.Get());
    }
  }
  if(opt.halo) {
    brush->SetColor(D2D1::ColorF(color,alpha*.23f));
    dc->FillEllipse(D2D1::Ellipse(pos,17*unit,17*unit),brush.Get());
  }
  if(m.ripple>=0) {
    auto p=transform(m.hitX,m.hitY);
    float r=float((10+32*(1-std::pow(1-m.ripple,2)))*opt.ringSize)*size;
    auto ring=m.action==Action::Right?0xff704c:color;
    brush->SetColor(D2D1::ColorF(ring,alpha*float(1-m.ripple)));
    dc->DrawEllipse(D2D1::Ellipse(p,r,r),brush.Get(),size*2.8f);
    if(m.action==Action::Double)dc->DrawEllipse(D2D1::Ellipse(p,r*.66f,r*.66f),brush.Get(),size*2);
  }
  arrow(dc,brush.Get(),pos,unit,alpha,opt.shadow);
  dc->PopAxisAlignedClip();
}

void Render::run(const Take& take,const std::wstring& destination) {
  HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
  try {
    Input in;in.open(take);
    auto size=take.output();
    if(size.w<32 || size.h<32)throw Failure{L"输出尺寸过小，请调大输出分辨率。"};
    bool sound=take.system || take.mic || take.edit.settings.clickGain>0;
    int audio=av_find_best_stream(in.source,AVMEDIA_TYPE_AUDIO,-1,-1,nullptr,0);
    if((take.system || take.mic) && audio<0)throw Failure{L"原片音轨缺失，请检查原始文件。"};
    int rate=take.outputFps();
    int64_t frameCount=std::llround(take.duration*take.fps)*(rate/take.fps);
    int64_t sampleCount=std::llround(48000.*frameCount/rate);
    auto st=in.source->streams[in.stream];
    double start=st->start_time==AV_NOPTS_VALUE?0:st->start_time*av_q2d(st->time_base);
    media::SoundReader reader({{take.path,audio,start,0,sampleCount,1}});
    Compositor compose(take);
    Writer writer;
    std::vector<std::string> tracks;
    if(sound)tracks.emplace_back("Mix");
    writer.open(destination,size,rate,false,tracks);
    int64_t written=0;
    auto feedSound=[&](bool final){
      if(!sound)return;
      auto target=std::llround(48000.*writer.frames()/rate);
      while(written+1024<=target || (final && written<target)) {
        int count=int(std::min<int64_t>(1024,target-written));
        float a[1024]{},b[1024]{};
        if(audio>=0)reader.read(a,b,count);
        if(take.events && take.edit.settings.clickGain>0){
          const auto& events=*take.events;
          auto i=std::lower_bound(events.begin(),events.end(),written/48000.-.028,
                                    [](const Sample& e,double t){return e.t<t;});
          for(;i!=events.end() && i->t<(written+count)/48000.;++i) {
            if(!click(i->action))continue;
            auto offset=std::llround(i->t*48000)-written;
            for(int j=std::max(0,int(offset));j<count;++j){
              double t=(j-offset)/48000.;
              float v=float(.55*take.edit.settings.clickGain*std::exp(-310*t)*std::sin(11000*t));
              a[j]=std::clamp(a[j]+v,-1.f,1.f);b[j]=std::clamp(b[j]+v,-1.f,1.f);
            }
          }
        }
        writer.audio(0,a,b,count);
        written+=count;
      }
    };
    bool drain=false;
    while(!cancel) {
      int status=avcodec_receive_frame(in.codec,in.frame);
      if(status==AVERROR_EOF)break;
      if(status==AVERROR(EAGAIN)&&!drain) {
        int r=av_read_frame(in.source,in.packet);
        if(r==AVERROR_EOF) {
          drain=true;
          avcodec_send_packet(in.codec,nullptr);
        } else if(r<0)throw Failure{L"读取录屏文件失败。"};
        else {
          if(in.packet->stream_index==in.stream && avcodec_send_packet(in.codec,in.packet)<0)
            throw Failure{L"无法解码录屏视频。"};
          av_packet_unref(in.packet);
        }
        continue;
      }
      if(status<0)throw Failure{L"读取画面时发生错误。"};
      compose.frame(in.frame,writer);
      av_frame_unref(in.frame);
      feedSound(false);
      progress=std::min(.995f,float(writer.frames())/std::max(1.f,float(frameCount)));
    }
    if(cancel)throw Failure{L"已取消导出，原片和曲线均保留。"};
    if(writer.frames()!=frameCount)throw Failure{L"原片帧数与录屏记录不符，未替换原片。"};
    feedSound(true);
    writer.finish();
    result=destination;
    progress=1;
  }catch(const Failure& e){error=e.message;}
  catch(...){error=L"无法渲染运镜效果，请检查显存和磁盘空间。";}
  if(SUCCEEDED(hr))CoUninitialize();
  done=true;
}
}  // namespace screen
