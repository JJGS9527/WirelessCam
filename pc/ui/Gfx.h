// Graphics: one Direct3D 11 device shared by all windows (video frames will be D3D textures),
// Direct2D for shapes and bitmaps, DirectWrite for text, WIC for saving screenshots.
#pragma once

#include "ui/Base.h"
#include "ui/Theme.h"

#include <d2d1_3.h>
#include <d3d11_1.h>
#include <dwrite_3.h>
#include <dxgi1_3.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <initializer_list>
#include <string>
#include <unordered_map>
#include <vector>

namespace ui {

using Microsoft::WRL::ComPtr;

enum class Align { Start, Center, End, Stretch };

enum class Icon {
  None, Play, Pause, SkipBack, SkipForward, Rewind, FastForward, Reset, Gear, Plus, Minus, Chevron, Check, Close,
  Media, Camera, Timeline, Prompt, Delivery, Inspector, Mixer, Save, Export, Layout, Keyboard,
  Viewer, Undo, Redo, Blade, Trash, Copy, Marker, Fit, Folder, Link, Grid, List, Snap
};

class Graphics {
 public:
  static Graphics& get();

  // Creates the device and factories. On failure returns false and a message for the user.
  bool init(std::wstring* error);
  // Releases everything; call before CoUninitialize (WIC is a COM object).
  void shutdown();

  ID3D11Device* d3d() const { return d3d_.Get(); }
  ID3D11DeviceContext* d3dContext() const { return d3dContext_.Get(); }
  IDXGIFactory2* dxgi() const { return dxgi_.Get(); }
  ID2D1Factory3* d2d() const { return d2d_.Get(); }
  ID2D1Device2* d2dDevice() const { return d2dDevice_.Get(); }
  IDWriteFactory3* dwrite() const { return dwrite_.Get(); }
  IWICImagingFactory* wic() const { return wic_.Get(); }

  // Cached text format/layout. Layout pointers stay valid until the next beginFrame().
  IDWriteTextFormat* textFormat(const Font& f, Align h, Align v, bool wrap, bool ellipsis);
  IDWriteTextLayout* textLayout(std::wstring_view text, const Font& f, float w, float h, Align ha, Align va,
                                bool wrap, bool ellipsis);
  // A new, uncached layout (for text that changes often, like an editor).
  ComPtr<IDWriteTextLayout> newLayout(std::wstring_view text, const Font& f, float w, float h, bool wrap);
  Size measure(std::wstring_view text, const Font& f, float maxWidth = 100000.f, bool wrap = false);
  void beginFrame();

  // Font metrics of the UI font, as fractions of the font size.
  float ascent() const { return ascent_; }
  float descent() const { return descent_; }
  // Baseline offset that vertically centers the font in a line of the given height.
  float baselineFor(float fontSize, float lineHeight) const;

  struct IconPart {
    ComPtr<ID2D1Geometry> geometry;
    float stroke = 0;  // 0 = filled, otherwise stroke width in icon units (16 units per icon)
  };
  const std::vector<IconPart>& icon(Icon i);

 private:
  Graphics() = default;
  ComPtr<ID2D1PathGeometry> path();

  ComPtr<ID3D11Device> d3d_;
  ComPtr<ID3D11DeviceContext> d3dContext_;
  ComPtr<IDXGIFactory2> dxgi_;
  ComPtr<ID2D1Factory3> d2d_;
  ComPtr<ID2D1Device2> d2dDevice_;
  ComPtr<IDWriteFactory3> dwrite_;
  ComPtr<IWICImagingFactory> wic_;
  std::unordered_map<std::wstring, ComPtr<IDWriteTextFormat>> formats_;
  std::unordered_map<std::wstring, ComPtr<IDWriteTextLayout>> layouts_;
  std::vector<ComPtr<IDWriteInlineObject>> trimSigns_;
  std::unordered_map<int, std::vector<IconPart>> icons_;
  float ascent_ = 0.9f, descent_ = 0.25f;
};

// Per-window device resources used while drawing.
struct CanvasCache {
  ComPtr<ID2D1SolidColorBrush> solid;
  std::unordered_map<std::string, ComPtr<ID2D1GradientStopCollection>> stops;
};

// Drawing helpers on top of a Direct2D device context, in DIP coordinates.
class Canvas {
 public:
  struct Stop {
    float pos;
    Color color;
  };

  // base: transform for everything drawn (used when painting into a widget's cache bitmap).
  Canvas(ID2D1DeviceContext* dc, CanvasCache* cache, float scale,
         const D2D1::Matrix3x2F& base = D2D1::Matrix3x2F::Identity(), bool caching = false);

  ID2D1DeviceContext* dc() const { return dc_; }
  float scale() const { return scale_; }
  bool caching() const { return caching_; }  // painting into a cache bitmap
  float px() const { return 1.f / scale_; }  // one physical pixel
  float snap(float v) const { return std::round(v * scale_) / scale_; }
  Rect snap(const Rect& r) const;
  const Rect& clipRect() const { return clips_.back(); }

  void clear(Color c);
  void fillRect(const Rect& r, Color c);
  void fillRound(const Rect& r, float radius, Color c);
  // Border drawn inside r. width 0 means one physical pixel.
  void strokeRound(const Rect& r, float radius, Color c, float width = 0);
  void strokeRect(const Rect& r, Color c, float width = 0);
  void hline(float x0, float x1, float y, Color c);  // crisp one-pixel lines
  void vline(float x, float y0, float y1, Color c);
  void line(Point a, Point b, Color c, float width = 1.f);
  void fillCircle(Point center, float radius, Color c);
  void strokeCircle(Point center, float radius, Color c, float width);
  void fillEllipse(Point center, float rx, float ry, Color c);
  void fillLinear(const Rect& r, float radius, Point from, Point to, std::initializer_list<Stop> stops);
  void fillRadial(const Rect& r, float radius, Point center, float rx, float ry, std::initializer_list<Stop> stops);
  void fillGeometry(ID2D1Geometry* g, Color c);
  void strokeGeometry(ID2D1Geometry* g, Color c, float width);

  // Single-line text, trimmed with an ellipsis when it does not fit.
  void text(std::wstring_view s, const Rect& r, const Font& f, Color c, Align h = Align::Start,
            Align v = Align::Center, bool ellipsis = true);
  // Wrapped text starting at the top of r.
  void textWrapped(std::wstring_view s, const Rect& r, const Font& f, Color c, Align h = Align::Start);
  void layout(IDWriteTextLayout* l, Point origin, Color c);
  void icon(Icon i, const Rect& r, Color c);
  void bitmap(ID2D1Bitmap* b, const Rect& dst, float opacity = 1.f);

  void pushClip(const Rect& r);
  void popClip();
  // Opacity layer, optionally clipped to a rounded rectangle.
  void pushLayer(float opacity, const Rect* roundClip = nullptr, float radius = 0);
  void popLayer();
  void pushTransform(const D2D1::Matrix3x2F& m);
  void popTransform();

  ID2D1SolidColorBrush* brush(Color c);
  ComPtr<ID2D1LinearGradientBrush> linearBrush(Point from, Point to, std::initializer_list<Stop> s);

 private:
  ID2D1GradientStopCollection* stops(std::initializer_list<Stop> s);

  ID2D1DeviceContext* dc_;
  CanvasCache* cache_;
  float scale_;
  bool caching_;
  int layers_ = 0;
  std::vector<Rect> clips_;
  std::vector<D2D1::Matrix3x2F> transforms_;
};

inline D2D1_COLOR_F d2dColor(Color c) { return {c.r, c.g, c.b, c.a}; }
inline D2D1_RECT_F d2dRect(const Rect& r) { return {r.x, r.y, r.r(), r.b()}; }

}  // namespace ui
