#include "screen/Texture.h"
#include <d3d11_4.h>
#include <algorithm>
#include <cmath>

namespace screen {
namespace {
struct Map {
  ID3D11DeviceContext* context;
  ID3D11Texture2D* texture;
  D3D11_MAPPED_SUBRESOURCE data{};
  Map(ID3D11DeviceContext* c,ID3D11Texture2D* t):context(c),texture(t) {
    if(FAILED(context->Map(texture,0,D3D11_MAP_READ,0,&data))) throw Failure{L"读取屏幕纹理失败，显卡可能已重置。"};
  }
  ~Map(){context->Unmap(texture,0);}
};
}
Texture::Texture(){
  UINT flags=D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
  auto init=[&](D3D_DRIVER_TYPE type,UINT opts) {
    return D3D11CreateDevice(nullptr,type,nullptr,opts,nullptr,0,D3D11_SDK_VERSION,
                             device.ReleaseAndGetAddressOf(),nullptr,context.ReleaseAndGetAddressOf());
  };
  if(FAILED(init(D3D_DRIVER_TYPE_HARDWARE,flags)) &&
     FAILED(init(D3D_DRIVER_TYPE_HARDWARE,D3D11_CREATE_DEVICE_BGRA_SUPPORT)) &&
     FAILED(init(D3D_DRIVER_TYPE_WARP,D3D11_CREATE_DEVICE_BGRA_SUPPORT)))
    throw Failure{L"无法创建录屏图形设备。"};
  ComPtr<ID3D11Multithread> multi;
  if(SUCCEEDED(context.As(&multi))) multi->SetMultithreadProtected(TRUE);
}

void Texture::allocate(Size size) {
  if(image && size.w==size_.w && size.h==size_.h) return;
  converted_.Reset();cpu_.Reset();cpuYuv_.Reset();
  thumbnailView_.Reset();thumbnail_.Reset();cpuThumbnail_.Reset();canScale_=true;
  video_.Reset();enumerator_.Reset();processor_.Reset();input_.Reset();output_.Reset();
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width=size.w;desc.Height=size.h;
  desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
  desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
  if(FAILED(device->CreateTexture2D(&desc,nullptr,image.ReleaseAndGetAddressOf())))
    throw Failure{L"无法创建录屏纹理，请缩小录制区域。"};
  size_=size;
  accelerated_=setupConverter();
}
void Texture::copy(ID3D11Texture2D* src,int x,int y) {
  D3D11_TEXTURE2D_DESC desc{};
  src->GetDesc(&desc);
  if(x<0 || y<0 || x+size_.w>int(desc.Width) || y+size_.h>int(desc.Height))
    throw Failure{L"录制源尺寸已变化，请重新选取范围。"};
  D3D11_BOX box{UINT(x),UINT(y),0,UINT(x+size_.w),UINT(y+size_.h),1};
  context->CopySubresourceRegion(image.Get(),0,0,0,0,src,0,&box);
}
bool Texture::setupConverter(){
  ComPtr<ID3D11VideoDevice> videoDevice;
  if(FAILED(device.As(&videoDevice)) || FAILED(context.As(&video_))) return false;
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC info{};
  info.InputFrameFormat=D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  info.InputFrameRate=info.OutputFrameRate={60,1};
  info.InputWidth=info.OutputWidth=size_.w;
  info.InputHeight=info.OutputHeight=size_.h;
  info.Usage=D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
  if(FAILED(videoDevice->CreateVideoProcessorEnumerator(&info,&enumerator_)) ||
     FAILED(videoDevice->CreateVideoProcessor(enumerator_.Get(),0,&processor_))) return false;
  D3D11_TEXTURE2D_DESC desc{};
  image->GetDesc(&desc);
  desc.Format=DXGI_FORMAT_NV12;
  desc.BindFlags=D3D11_BIND_RENDER_TARGET;
  if(FAILED(device->CreateTexture2D(&desc,nullptr,&converted_)))return false;
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC in{};
  in.ViewDimension=D3D11_VPIV_DIMENSION_TEXTURE2D;
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC out{};
  out.ViewDimension=D3D11_VPOV_DIMENSION_TEXTURE2D;
  if(FAILED(videoDevice->CreateVideoProcessorInputView(image.Get(),enumerator_.Get(),&in,&input_)) ||
     FAILED(videoDevice->CreateVideoProcessorOutputView(converted_.Get(),enumerator_.Get(),&out,&output_)))return false;
  auto vp=processor_.Get();
  video_->VideoProcessorSetStreamFrameFormat(vp,0,D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  video_->VideoProcessorSetStreamAutoProcessingMode(vp,0,FALSE);
  RECT rect{0,0,size_.w,size_.h};
  video_->VideoProcessorSetStreamSourceRect(vp,0,TRUE,&rect);
  video_->VideoProcessorSetStreamDestRect(vp,0,TRUE,&rect);
  video_->VideoProcessorSetOutputTargetRect(vp,TRUE,&rect);
  ComPtr<ID3D11VideoContext1> vc;
  if(FAILED(video_.As(&vc))) return false;
  vc->VideoProcessorSetStreamColorSpace1(vp,0,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  vc->VideoProcessorSetOutputColorSpace1(vp,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
  return true;
}
bool Texture::convert(){
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable=TRUE;stream.pInputSurface=input_.Get();
  return SUCCEEDED(video_->VideoProcessorBlt(processor_.Get(),output_.Get(),0,1,&stream));
}
void Texture::stage(bool nv12) {
  auto& cpu=nv12?cpuYuv_:cpu_;
  auto src=nv12?converted_.Get():image.Get();
  if(!cpu) {
    D3D11_TEXTURE2D_DESC desc{};
    src->GetDesc(&desc);
    desc.Usage=D3D11_USAGE_STAGING;
    desc.BindFlags=0;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    if(FAILED(device->CreateTexture2D(&desc,nullptr,&cpu)))throw Failure{L"显存不足，无法读取录制画面。"};
  }
  context->CopyResource(cpu.Get(),src);
}
void Texture::encode(Writer& writer) {
  if(accelerated_ && !convert()) accelerated_=false;
  if(accelerated_) {
    stage(true);
    Map frame(context.Get(),cpuYuv_.Get());
    writer.nv12(static_cast<const uint8_t*>(frame.data.pData),frame.data.RowPitch);
  } else {
    stage(false);
    Map frame(context.Get(),cpu_.Get());
    writer.bgra(static_cast<const uint8_t*>(frame.data.pData),frame.data.RowPitch);
  }
}

// Read back only the scaled preview. The original stays at full resolution
// and is never overwritten by this pass. Non-video devices use the CPU path.
bool Texture::previewOnGpu(Preview& dst) {
  ComPtr<ID3D11VideoDevice> vd;
  ComPtr<ID3D11VideoContext1> vc;
  if (!accelerated_ || FAILED(device.As(&vd)) || FAILED(video_.As(&vc))) return false;
  if (!thumbnail_) {
    D3D11_TEXTURE2D_DESC d{};
    image->GetDesc(&d);
    d.Width=dst.size.w; d.Height=dst.size.h;
    d.BindFlags=D3D11_BIND_RENDER_TARGET;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC out{};
    out.ViewDimension=D3D11_VPOV_DIMENSION_TEXTURE2D;
    if(FAILED(device->CreateTexture2D(&d,nullptr,&thumbnail_)) ||
       FAILED(vd->CreateVideoProcessorOutputView(thumbnail_.Get(),enumerator_.Get(),&out,&thumbnailView_)))return false;
    d.Usage=D3D11_USAGE_STAGING;
    d.BindFlags=0;
    d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&d,nullptr,&cpuThumbnail_)))return false;
  }
  auto vp=processor_.Get();
  RECT full{0,0,size_.w,size_.h},smallRect{0,0,dst.size.w,dst.size.h};
  video_->VideoProcessorSetStreamDestRect(vp,0,TRUE,&smallRect);
  video_->VideoProcessorSetOutputTargetRect(vp,TRUE,&smallRect);
  vc->VideoProcessorSetOutputColorSpace1(vp,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable=TRUE;stream.pInputSurface=input_.Get();
  auto hr=video_->VideoProcessorBlt(vp,thumbnailView_.Get(),0,1,&stream);
  video_->VideoProcessorSetStreamDestRect(vp,0,TRUE,&full);
  video_->VideoProcessorSetOutputTargetRect(vp,TRUE,&full);
  vc->VideoProcessorSetOutputColorSpace1(vp,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
  if (FAILED(hr))return false;
  context->CopyResource(cpuThumbnail_.Get(),thumbnail_.Get());
  Map b(context.Get(),cpuThumbnail_.Get());
  for(int y=0;y<dst.size.h;++y)
    memcpy(dst.pixels.data()+size_t(y)*dst.size.w*4,
           static_cast<const uint8_t*>(b.data.pData)+size_t(y)*b.data.RowPitch,dst.size.w*4);
  return true;
}
std::shared_ptr<Preview> Texture::preview() {
  auto p=std::make_shared<Preview>();
  p->original=size_;
  double scale=std::min({1.,1100./size_.w,720./size_.h});
  auto w=std::max(1,int(size_.w*scale)),h=std::max(1,int(size_.h*scale));
  p->size={w,h};p->pixels.resize(size_t(w)*h*4);
  if (scale<1 && canScale_) {
    if (previewOnGpu(*p)) return p;
    canScale_=false;
  }
  stage(false);
  Map b(context.Get(),cpu_.Get());
  auto dst=reinterpret_cast<uint32_t*>(p->pixels.data());
  for(int y=0;y<h;++y){
    auto row=reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(b.data.pData)+
                size_t(y*size_.h/h)*b.data.RowPitch);
    for(int x=0;x<w;++x) *dst++=row[x*size_.w/w];
  }
  return p;
}
}  // namespace screen
