#include "screen/Sound.h"
#include "screen/Video.h"
#include "ui/Base.h"
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <deque>
#include <array>
#include <vector>

#pragma warning(push,0)
extern "C" {
#include <libswresample/swresample.h>
}
#pragma warning(pop)

namespace screen {
using Microsoft::WRL::ComPtr;

struct Sound::Capture {
  ComPtr<IAudioClient> client;
  ComPtr<IAudioCaptureClient> capture;
  SwrContext* swr=nullptr;
  int inputRate=0, stride=0;
  double origin=0;
  int64_t consumed=0;
  std::deque<std::array<float,2>> queue;
  std::vector<float> planes[2];
  bool loop=false;
  std::wstring name() const {return loop?L"系统声音":L"麦克风";}
  ~Capture(){if(client)client->Stop();swr_free(&swr);}
};

Sound::Sound():impl_(std::make_unique<Capture>()){}
Sound::~Sound()=default;
void Sound::open(bool loopback) {
  auto& p=*impl_;
  p.loop=loopback;
  ComPtr<IMMDeviceEnumerator> en;
  ComPtr<IMMDevice> dev;
  if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&en))) ||
     FAILED(en->GetDefaultAudioEndpoint(loopback?eRender:eCapture,eConsole,&dev)) ||
     FAILED(dev->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,reinterpret_cast<void**>(p.client.GetAddressOf()))))
    throw Failure{L"未找到可用的"+p.name()+L"设备。请检查设备或关闭该音轨。"};
  WAVEFORMATEX* raw=nullptr;
  if(FAILED(p.client->GetMixFormat(&raw)) || !raw) throw Failure{L"无法获取"+p.name()+L"格式。"};
  std::unique_ptr<WAVEFORMATEX,decltype(&CoTaskMemFree)> fmt(raw,CoTaskMemFree);
  WORD type=raw->wFormatTag;
  if(type==WAVE_FORMAT_EXTENSIBLE) type=static_cast<WORD>(reinterpret_cast<WAVEFORMATEXTENSIBLE*>(raw)->SubFormat.Data1);
  AVSampleFormat kind=type==WAVE_FORMAT_IEEE_FLOAT && raw->wBitsPerSample==32 ? AV_SAMPLE_FMT_FLT :
                      type==WAVE_FORMAT_PCM && raw->wBitsPerSample==16 ? AV_SAMPLE_FMT_S16 :
                      type==WAVE_FORMAT_PCM && raw->wBitsPerSample==32 ? AV_SAMPLE_FMT_S32 : AV_SAMPLE_FMT_NONE;
  if(kind==AV_SAMPLE_FMT_NONE || raw->nSamplesPerSec<8000 || !raw->nChannels)
    throw Failure{p.name()+L"格式不支持，请在 Windows 声音设置中选择常规 PCM 格式。"};
  AVChannelLayout in{},out{};
  av_channel_layout_default(&in,raw->nChannels);
  av_channel_layout_default(&out,2);
  p.inputRate=static_cast<int>(raw->nSamplesPerSec);
  p.stride=raw->nBlockAlign;
  int result=swr_alloc_set_opts2(&p.swr,&out,AV_SAMPLE_FMT_FLTP,48000,&in,kind,p.inputRate,0,nullptr);
  av_channel_layout_uninit(&in);
  av_channel_layout_uninit(&out);
  if(result<0 || !p.swr || swr_init(p.swr)<0) throw Failure{L"声音重采样失败。"};
  DWORD flags=loopback?AUDCLNT_STREAMFLAGS_LOOPBACK:0;
  if(FAILED(p.client->Initialize(AUDCLNT_SHAREMODE_SHARED,flags,6000000,0,raw,nullptr)) ||
      FAILED(p.client->GetService(IID_PPV_ARGS(&p.capture))))
    throw Failure{L"无法打开"+p.name()+L"，请检查设备权限。"};
}

void Sound::start(double clock) {
  impl_->origin=clock;
  if(FAILED(impl_->client->Start())) throw Failure{L"无法启动"+impl_->name()+L"录制。"};
}

float Sound::poll() {
  auto& p=*impl_;
  float peak=0;
  for(int batch=0;batch<128;++batch) {
    UINT32 n=0;
    DWORD flags=0;
    UINT64 qpc=0;
    BYTE* input=nullptr;
    HRESULT hr=p.capture->GetBuffer(&input,&n,&flags,nullptr,&qpc);
    if(hr==AUDCLNT_S_BUFFER_EMPTY || n==0 && SUCCEEDED(hr)) break;
    if(FAILED(hr)) throw Failure{p.name()+L"设备已断开，已停止录屏。"};
    int64_t at=std::llround(((qpc && !(flags&AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) ? qpc*1e-7
                         : ui::nowSeconds()-double(n)/p.inputRate)-p.origin)*48000);
    int cap=std::max(32,swr_get_out_samples(p.swr,n));
    for(auto& row:p.planes) row.resize(cap);
    uint8_t* out[]{reinterpret_cast<uint8_t*>(p.planes[0].data()),reinterpret_cast<uint8_t*>(p.planes[1].data())};
    std::vector<uint8_t> silence;
    if(flags&AUDCLNT_BUFFERFLAGS_SILENT || !input) {
      silence.resize(size_t(n)*p.stride);
      input=silence.data();
    }
    const uint8_t* src[]{input};
    int samples=swr_convert(p.swr,out,cap,src,n);
    p.capture->ReleaseBuffer(n);
    if(samples<0) throw Failure{L"无法转换音频数据。"};
    int64_t end=p.consumed+static_cast<int64_t>(p.queue.size());
    if(std::abs(at-end)<480 || std::abs(at-end)>48000*3) at=end;
    while(end<at && p.queue.size()<48000*3){p.queue.push_back({0,0});++end;}
    for(int j=0;j<samples;++j) {
      float l=p.planes[0][j],r=p.planes[1][j];
      peak=std::max({peak,std::abs(l),std::abs(r)});
      if(at+j>=end && p.queue.size()<48000*3) p.queue.push_back({l,r});
    }
  }
  return peak;
}
void Sound::read(Stereo& out,int count) {
  auto& p=*impl_;
  for(int i=0;i<count;++i) {
    if(p.queue.empty()) out.l[i]=out.r[i]=0;
    else {
      auto x=p.queue.front();p.queue.pop_front();
      out.l[i]=x[0]; out.r[i]=x[1];
    }
  }
  p.consumed+=count;
}
}  // namespace screen
