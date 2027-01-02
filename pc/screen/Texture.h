#pragma once
#include "screen/Video.h"

#include <d3d11_1.h>
#include <wrl/client.h>

namespace screen {
using Microsoft::WRL::ComPtr;
struct Preview {
  Size original{}, size{};
  std::vector<uint8_t> pixels;
};

// A worker-thread device. Capturing and encoding cannot stall the editor's
// D2D context. Convert on the video processor when the driver supports NV12.
class Texture {
 public:
  Texture();
  void allocate(Size size);
  void copy(ID3D11Texture2D* source, int x, int y);
  void encode(Writer& writer);
  std::shared_ptr<Preview> preview();
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11Texture2D> image;
 private:
  bool setupConverter();
  bool convert();
  bool previewOnGpu(Preview& dst);
  void stage(bool nv12);
  Size size_{};
  ComPtr<ID3D11Texture2D> converted_,cpu_,cpuYuv_,thumbnail_,cpuThumbnail_;
  ComPtr<ID3D11VideoProcessorOutputView> thumbnailView_;
  ComPtr<ID3D11VideoContext> video_;
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
  ComPtr<ID3D11VideoProcessor> processor_;
  ComPtr<ID3D11VideoProcessorInputView> input_;
  ComPtr<ID3D11VideoProcessorOutputView> output_;
  bool accelerated_=false,canScale_=true;
};
}  // namespace screen
