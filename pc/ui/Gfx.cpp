#include "ui/Gfx.h"

#include <d3d11_4.h>

#include <cmath>
#include <numbers>

namespace ui {

namespace {

DWRITE_TEXT_ALIGNMENT toTextAlign(Align a) {
  switch (a) {
    case Align::Center: return DWRITE_TEXT_ALIGNMENT_CENTER;
    case Align::End: return DWRITE_TEXT_ALIGNMENT_TRAILING;
    default: return DWRITE_TEXT_ALIGNMENT_LEADING;
  }
}

DWRITE_PARAGRAPH_ALIGNMENT toParaAlign(Align a) {
  switch (a) {
    case Align::Center: return DWRITE_PARAGRAPH_ALIGNMENT_CENTER;
    case Align::End: return DWRITE_PARAGRAPH_ALIGNMENT_FAR;
    default: return DWRITE_PARAGRAPH_ALIGNMENT_NEAR;
  }
}

void polygon(ID2D1GeometrySink* sink, std::initializer_list<D2D1_POINT_2F> pts, bool closed = true) {
  auto it = pts.begin();
  sink->BeginFigure(*it, closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
  for (++it; it != pts.end(); ++it) sink->AddLine(*it);
  sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
}

void rectFigure(ID2D1GeometrySink* sink, float x0, float y0, float x1, float y1) {
  polygon(sink, {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}});
}

}  // namespace

Graphics& Graphics::get() {
  static Graphics g;
  return g;
}

bool Graphics::init(std::wstring* error) {
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                      D3D_FEATURE_LEVEL_10_0};
  // Video support lets FFmpeg decode on the GPU into textures this device can draw directly.
  struct Attempt {
    D3D_DRIVER_TYPE type;
    UINT flags;
  };
  const Attempt attempts[] = {
      {D3D_DRIVER_TYPE_HARDWARE, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT},
      {D3D_DRIVER_TYPE_HARDWARE, D3D11_CREATE_DEVICE_BGRA_SUPPORT},
      {D3D_DRIVER_TYPE_WARP, D3D11_CREATE_DEVICE_BGRA_SUPPORT},
  };
  HRESULT hr = E_FAIL;
  for (const auto& a : attempts) {
    hr = D3D11CreateDevice(nullptr, a.type, nullptr, a.flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &d3d_,
                           nullptr, &d3dContext_);
    if (SUCCEEDED(hr)) {
      if (a.type == D3D_DRIVER_TYPE_WARP) log(L"Graphics: using the WARP software renderer");
      break;
    }
  }
  if (FAILED(hr)) {
    *error = fmt(L"无法初始化显卡（Direct3D 11，错误 0x%08X）。", static_cast<unsigned>(hr));
    return false;
  }
  ComPtr<ID3D11Multithread> mt;
  if (SUCCEEDED(d3d_.As(&mt))) mt->SetMultithreadProtected(TRUE);

  ComPtr<IDXGIDevice> dxgiDevice;
  ComPtr<IDXGIAdapter> adapter;
  hr = d3d_.As(&dxgiDevice);
  if (SUCCEEDED(hr)) hr = dxgiDevice->GetAdapter(&adapter);
  if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&dxgi_));
  D2D1_FACTORY_OPTIONS options{};
  if (SUCCEEDED(hr)) {
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory3), &options,
                           reinterpret_cast<void**>(d2d_.GetAddressOf()));
  }
  if (SUCCEEDED(hr)) hr = d2d_->CreateDevice(dxgiDevice.Get(), &d2dDevice_);
  if (SUCCEEDED(hr)) {
    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory3),
                             reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));
  }
  if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_));
  if (FAILED(hr)) {
    *error = fmt(L"无法初始化绘图组件（Direct2D/DirectWrite，错误 0x%08X）。", static_cast<unsigned>(hr));
    return false;
  }

  ComPtr<IDWriteFontCollection> fonts;
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (SUCCEEDED(dwrite_->GetSystemFontCollection(&fonts)) &&
      SUCCEEDED(fonts->FindFamilyName(theme::fontFamily, &index, &exists)) && exists) {
    ComPtr<IDWriteFontFamily> family;
    ComPtr<IDWriteFont> font;
    if (SUCCEEDED(fonts->GetFontFamily(index, &family)) &&
        SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, &font))) {
      DWRITE_FONT_METRICS m{};
      font->GetMetrics(&m);
      ascent_ = static_cast<float>(m.ascent) / m.designUnitsPerEm;
      descent_ = static_cast<float>(m.descent) / m.designUnitsPerEm;
    }
  } else {
    log(L"Graphics: font Microsoft YaHei UI not found, using fallback fonts");
  }
  return true;
}

void Graphics::shutdown() {
  icons_.clear();
  layouts_.clear();
  formats_.clear();
  trimSigns_.clear();
  wic_.Reset();
  dwrite_.Reset();
  d2dDevice_.Reset();
  d2d_.Reset();
  dxgi_.Reset();
  if (d3dContext_) d3dContext_->ClearState();
  d3dContext_.Reset();
  d3d_.Reset();
}

IDWriteTextFormat* Graphics::textFormat(const Font& f, Align h, Align v, bool wrap, bool ellipsis) {
  std::wstring key = fmt(L"%.2f|%d|%d|%d|%d|%d|%d", f.size, f.weight, int(f.mono), static_cast<int>(h), static_cast<int>(v),
                         wrap ? 1 : 0, ellipsis ? 1 : 0);
  auto it = formats_.find(key);
  if (it != formats_.end()) return it->second.Get();
  ComPtr<IDWriteTextFormat> format;
  dwrite_->CreateTextFormat(f.mono ? L"Consolas" : theme::fontFamily, nullptr, static_cast<DWRITE_FONT_WEIGHT>(f.weight),
                            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, f.size, L"zh-cn", &format);
  format->SetTextAlignment(toTextAlign(h));
  format->SetParagraphAlignment(toParaAlign(v));
  format->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
  if (ellipsis) {
    DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    dwrite_->CreateEllipsisTrimmingSign(format.Get(), &sign);
    format->SetTrimming(&trimming, sign.Get());
    trimSigns_.push_back(sign);
  }
  auto* raw = format.Get();
  formats_.emplace(std::move(key), std::move(format));
  return raw;
}

IDWriteTextLayout* Graphics::textLayout(std::wstring_view text, const Font& f, float w, float h, Align ha, Align va,
                                        bool wrap, bool ellipsis) {
  std::wstring key(text);
  key += fmt(L"\x1f%.2f|%d|%d|%.1f|%.1f|%d|%d|%d|%d", f.size, f.weight, int(f.mono), w, h, static_cast<int>(ha),
             static_cast<int>(va), wrap ? 1 : 0, ellipsis ? 1 : 0);
  auto it = layouts_.find(key);
  if (it != layouts_.end()) return it->second.Get();
  ComPtr<IDWriteTextLayout> layout;
  dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), textFormat(f, ha, va, wrap, ellipsis),
                            std::max(w, 0.f), std::max(h, 0.f), &layout);
  auto* raw = layout.Get();
  layouts_.emplace(std::move(key), std::move(layout));
  return raw;
}

ComPtr<IDWriteTextLayout> Graphics::newLayout(std::wstring_view text, const Font& f, float w, float h, bool wrap) {
  ComPtr<IDWriteTextLayout> layout;
  dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                            textFormat(f, Align::Start, Align::Start, wrap, false), std::max(w, 0.f),
                            std::max(h, 0.f), &layout);
  return layout;
}

Size Graphics::measure(std::wstring_view text, const Font& f, float maxWidth, bool wrap) {
  if (text.empty()) return {0, f.size * (ascent_ + descent_)};
  auto* layout = textLayout(text, f, maxWidth, 100000.f, Align::Start, Align::Start, wrap, false);
  DWRITE_TEXT_METRICS m{};
  layout->GetMetrics(&m);
  return {m.widthIncludingTrailingWhitespace, m.height};
}

void Graphics::beginFrame() {
  if (layouts_.size() > 4000) layouts_.clear();
}

float Graphics::baselineFor(float fontSize, float lineHeight) const {
  return (lineHeight - (ascent_ + descent_) * fontSize) * 0.5f + ascent_ * fontSize;
}

ComPtr<ID2D1PathGeometry> Graphics::path() {
  ComPtr<ID2D1PathGeometry> g;
  d2d_->CreatePathGeometry(&g);
  return g;
}

const std::vector<Graphics::IconPart>& Graphics::icon(Icon i) {
  auto it = icons_.find(static_cast<int>(i));
  if (it != icons_.end()) return it->second;
  std::vector<IconPart> parts;
  // Builds one geometry; fill = true for filled shapes, otherwise stroked with the given width.
  auto add = [&](float stroke, auto&& draw) {
    auto g = path();
    ComPtr<ID2D1GeometrySink> sink;
    g->Open(&sink);
    sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
    draw(sink.Get());
    sink->Close();
    parts.push_back({g, stroke});
  };
  switch (i) {
    case Icon::Media:
      add(1.25f, [](auto* s) {
        rectFigure(s, 1.5f, 5, 14.5f, 14);
        polygon(s, {{1.5f, 5}, {1, 3}, {13.5f, 1.2f}, {14, 3.3f}, {1.5f, 5}}, false);
        for (float x : {4.f, 8.f, 12.f}) polygon(s, {{x - 1, 5}, {x, 7}}, false);
        polygon(s, {{1.5f, 7.3f}, {14.5f, 7.3f}}, false);
      });
      break;
    case Icon::Camera:
      add(1.3f, [](auto* s) {
        rectFigure(s, 1, 4, 10.5f, 12);
        polygon(s, {{10.5f, 7}, {15, 4.5f}, {15, 11.5f}, {10.5f, 9}}, false);
      });
      add(0, [](auto* s) { rectFigure(s, 3, 6, 5, 8); });
      break;
    case Icon::Timeline:
      add(0, [](auto* s) {
        rectFigure(s, 1, 3, 6, 7);
        rectFigure(s, 10, 3, 15, 7);
        rectFigure(s, 1, 9, 6, 13);
        rectFigure(s, 10, 9, 13, 13);
        polygon(s, {{6.1f, 1}, {9.9f, 1}, {9.9f, 3}, {8.6f, 4.3f}, {8.6f, 15},
                    {7.4f, 15}, {7.4f, 4.3f}, {6.1f, 3}});
      });
      break;
    case Icon::Prompt:
      add(1.2f, [](auto* s) {
        rectFigure(s, 2.5f, 1.5f, 13.5f, 14.5f);
        for (float y : {5.f, 8.f, 11.f}) polygon(s, {{5, y}, {11, y}}, false);
      });
      add(0, [](auto* s) { polygon(s, {{0.5f, 5.5f}, {4, 8}, {0.5f, 10.5f}}); });
      break;
    case Icon::Delivery:
      add(1.25f, [](auto* s) {
        polygon(s, {{4.5f, 8.5f}, {7.5f, 4.5f}, {11.5f, 2.2f}, {14.5f, 1.5f}, {13.8f, 4.5f},
                    {11.5f, 8.5f}, {7.5f, 11.5f}});
        polygon(s, {{6.3f, 6}, {3.8f, 5.8f}, {1.5f, 8.4f}, {4.6f, 8.4f}}, false);
        polygon(s, {{10, 9.7f}, {10.2f, 12.2f}, {7.6f, 14.5f}, {7.6f, 11.4f}}, false);
        polygon(s, {{4, 10.5f}, {1.5f, 13}}, false);
        polygon(s, {{5.5f, 12}, {3.3f, 14.2f}}, false);
      });
      add(0, [](auto* s) { polygon(s, {{9.4f, 5.3f}, {10.7f, 6.6f}, {9.5f, 7.8f}, {8.2f, 6.5f}}); });
      break;
    case Icon::Inspector:
      add(1.2f, [](auto* s) {
        rectFigure(s, 1, 2.5f, 15, 13.5f);
        polygon(s, {{9, 3}, {9, 13}}, false);
        for (float y : {5.5f, 8.f, 10.5f}) polygon(s, {{10.5f, y}, {13.5f, y}}, false);
      });
      break;
    case Icon::Mixer:
      add(1.2f, [](auto* s) {
        for (float x : {3.f, 8.f, 13.f}) {
          float y = x == 8 ? 5.f : x == 3 ? 10.f : 8.f;
          polygon(s, {{x, 1.5f}, {x, y - 1.5f}}, false);
          rectFigure(s, x - 1.6f, y - 1.5f, x + 1.6f, y + 1.5f);
          polygon(s, {{x, y + 1.5f}, {x, 14.5f}}, false);
        }
      });
      break;
    case Icon::Save:
      add(1.25f, [](auto* s) {
        polygon(s, {{2, 2}, {11.5f, 2}, {14, 4.5f}, {14, 14}, {2, 14}});
        rectFigure(s, 5, 2, 10.5f, 6);
        rectFigure(s, 5, 9.5f, 11, 14);
      });
      break;
    case Icon::Export:
      add(1.4f, [](auto* s) {
        polygon(s, {{2, 7}, {2, 13.5f}, {14, 13.5f}, {14, 7}}, false);
        polygon(s, {{4.5f, 5}, {8, 1.5f}, {11.5f, 5}}, false);
        polygon(s, {{8, 2}, {8, 10.5f}}, false);
      });
      break;
    case Icon::Layout:
      add(1.2f, [](auto* s) {
        rectFigure(s, 1, 2.5f, 15, 13.5f);
        polygon(s, {{1, 9.5f}, {15, 9.5f}}, false);
        polygon(s, {{5, 3}, {5, 9}}, false);
        polygon(s, {{11, 3}, {11, 9}}, false);
      });
      break;
    case Icon::Keyboard:
      add(1.1f, [](auto* s) {
        rectFigure(s, 0.8f, 3, 15.2f, 13);
        for (float x : {3.f, 6.f, 9.f, 12.f})
          for (float y : {5.5f, 8.f}) polygon(s, {{x, y}, {x + 1.25f, y}}, false);
        polygon(s, {{4.5f, 10.5f}, {11.5f, 10.5f}}, false);
      });
      break;
    case Icon::Viewer:
      add(1.2f, [](auto* s) {
        rectFigure(s, 1, 2.5f, 15, 11.5f);
        polygon(s, {{4, 14}, {12, 14}}, false);
      });
      break;
    case Icon::Undo:
    case Icon::Redo: {
      bool redo = i == Icon::Redo;
      add(1.5f, [redo](auto* s) {
        auto x = [redo](float a) { return redo ? 16.f - a : a; };
        polygon(s, {{x(6), 2}, {x(2), 6}, {x(6), 10}}, false);
        s->BeginFigure({x(2.5f), 6}, D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddLine({x(9), 6});
        s->AddBezier(D2D1::BezierSegment({x(15), 6}, {x(15), 13.5f}, {x(9), 13.5f}));
        s->AddLine({x(5), 13.5f});
        s->EndFigure(D2D1_FIGURE_END_OPEN);
      });
      break;
    }
    case Icon::Blade:
      add(1.15f, [](auto* s) {
        polygon(s, {{1, 10}, {10, 1}, {15, 6}, {6, 15}});
        polygon(s, {{5.4f, 10.6f}, {10.6f, 5.4f}}, false);
        polygon(s, {{6.8f, 6.8f}, {9.2f, 9.2f}}, false);
      });
      break;
    case Icon::Trash:
      add(1.2f, [](auto* s) {
        polygon(s, {{3.5f, 5}, {4.3f, 14}, {11.7f, 14}, {12.5f, 5}}, false);
        polygon(s, {{1.5f, 3.5f}, {14.5f, 3.5f}}, false);
        polygon(s, {{5.5f, 1.5f}, {10.5f, 1.5f}}, false);
        for (float x : {6.5f, 9.5f}) polygon(s, {{x, 6}, {x, 12}}, false);
      });
      break;
    case Icon::Copy:
      add(1.3f, [](auto* s) {
        rectFigure(s, 5.5f, 5.5f, 14, 14);
        polygon(s, {{3.5f, 10.5f}, {2, 10.5f}, {2, 2}, {10.5f, 2}, {10.5f, 3.5f}}, false);
      });
      break;
    case Icon::Marker:
      add(0, [](auto* s) { polygon(s, {{3, 2}, {13, 2}, {13, 9}, {8, 14}, {3, 9}}); });
      break;
    case Icon::Fit:
      add(1.4f, [](auto* s) {
        for (float x : {2.f, 14.f}) {
          float inner = x == 2 ? 6.f : 10.f;
          polygon(s, {{inner, 3}, {x, 3}, {x, 13}, {inner, 13}}, false);
        }
        polygon(s, {{5, 8}, {11, 8}}, false);
      });
      break;
    case Icon::Folder:
      add(1.25f, [](auto* s) {
        polygon(s, {{1, 3}, {6, 3}, {7.5f, 5}, {15, 5}, {15, 13}, {1, 13}});
        polygon(s, {{1, 7}, {15, 7}}, false);
      });
      break;
    case Icon::Link:
      add(1.4f, [](auto* s) {
        polygon(s, {{8, 4.5f}, {11, 1.5f}, {14.5f, 5}, {11.5f, 8}}, false);
        polygon(s, {{8, 11.5f}, {5, 14.5f}, {1.5f, 11}, {4.5f, 8}}, false);
        polygon(s, {{5.5f, 10.5f}, {10.5f, 5.5f}}, false);
      });
      break;
    case Icon::Grid:
      add(0, [](auto* s) {
        for (float x : {2.f, 9.f}) for (float y : {2.f, 9.f}) rectFigure(s, x, y, x + 5, y + 5);
      });
      break;
    case Icon::List:
      add(0, [](auto* s) {
        for (float y : {2.f, 7.f, 12.f}) {
          rectFigure(s, 1, y, 4, y + 2);
          rectFigure(s, 5.5f, y, 15, y + 2);
        }
      });
      break;
    case Icon::Snap:
      add(1.35f, [](auto* s) {
        s->BeginFigure({2, 2}, D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddLine({2, 8});
        s->AddArc(D2D1::ArcSegment({14, 8}, {6, 6}, 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine({14, 2});
        s->AddLine({10.5f, 2});
        s->AddLine({10.5f, 8});
        s->AddArc(D2D1::ArcSegment({5.5f, 8}, {2.5f, 2.5f}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine({5.5f, 2});
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        polygon(s, {{2, 5}, {5.5f, 5}}, false);
        polygon(s, {{10.5f, 5}, {14, 5}}, false);
      });
      break;
    case Icon::Play:
      add(0, [](auto* s) { polygon(s, {{5, 3}, {13, 8}, {5, 13}}); });
      break;
    case Icon::Pause:
      add(0, [](auto* s) {
        rectFigure(s, 4, 3, 7, 13);
        rectFigure(s, 9, 3, 12, 13);
      });
      break;
    case Icon::SkipBack:
      add(0, [](auto* s) {
        rectFigure(s, 3, 3, 5, 13);
        polygon(s, {{13, 3}, {6, 8}, {13, 13}});
      });
      break;
    case Icon::SkipForward:
      add(0, [](auto* s) {
        rectFigure(s, 11, 3, 13, 13);
        polygon(s, {{3, 3}, {10, 8}, {3, 13}});
      });
      break;
    case Icon::Rewind:
      add(0, [](auto* s) {
        polygon(s, {{8, 3.5f}, {1.5f, 8}, {8, 12.5f}});
        polygon(s, {{14.5f, 3.5f}, {8, 8}, {14.5f, 12.5f}});
      });
      break;
    case Icon::FastForward:
      add(0, [](auto* s) {
        polygon(s, {{8, 3.5f}, {14.5f, 8}, {8, 12.5f}});
        polygon(s, {{1.5f, 3.5f}, {8, 8}, {1.5f, 12.5f}});
      });
      break;
    case Icon::Plus:
      add(0, [](auto* s) {
        rectFigure(s, 7.25f, 3, 8.75f, 13);
        rectFigure(s, 3, 7.25f, 7.25f, 8.75f);
        rectFigure(s, 8.75f, 7.25f, 13, 8.75f);
      });
      break;
    case Icon::Minus:
      add(0, [](auto* s) { rectFigure(s, 3, 7.25f, 13, 8.75f); });
      break;
    case Icon::Chevron:
      add(0, [](auto* s) { polygon(s, {{4, 6}, {12, 6}, {8, 10.5f}}); });
      break;
    case Icon::Check:
      add(1.8f, [](auto* s) { polygon(s, {{3.5f, 8.5f}, {6.5f, 11.5f}, {12.5f, 4.5f}}, false); });
      break;
    case Icon::Close:
      add(1.6f, [](auto* s) {
        polygon(s, {{4, 4}, {12, 12}}, false);
        polygon(s, {{12, 4}, {4, 12}}, false);
      });
      break;
    case Icon::Reset:
      // Open circle running clockwise from the top round to the left, arrowhead at the top pointing left.
      add(1.6f, [](auto* s) {
        s->BeginFigure({8, 3.5f}, D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddArc(D2D1::ArcSegment({3, 8.5f}, {5, 5}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
        s->EndFigure(D2D1_FIGURE_END_OPEN);
      });
      add(0, [](auto* s) { polygon(s, {{4.4f, 3.5f}, {8.4f, 1.0f}, {8.4f, 6.0f}}); });
      break;
    case Icon::Gear:
      add(0, [](auto* s) {
        const float c = 8, rOut = 7.3f, rIn = 5.5f;
        const float pi = std::numbers::pi_v<float>;
        auto pt = [&](float deg, float r) {
          float a = deg * pi / 180.f;
          return D2D1::Point2F(c + r * std::cos(a), c + r * std::sin(a));
        };
        s->BeginFigure(pt(-14, rIn), D2D1_FIGURE_BEGIN_FILLED);
        for (int t = 0; t < 8; ++t) {
          float base = t * 45.f;
          if (t > 0) s->AddLine(pt(base - 14, rIn));
          s->AddLine(pt(base - 8, rOut));
          s->AddLine(pt(base + 8, rOut));
          s->AddLine(pt(base + 14, rIn));
        }
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        // Hole in the middle (alternate fill mode cuts it out).
        const float hole = 2.4f;
        s->BeginFigure({c + hole, c}, D2D1_FIGURE_BEGIN_FILLED);
        s->AddArc(D2D1::ArcSegment({c - hole, c}, {hole, hole}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddArc(D2D1::ArcSegment({c + hole, c}, {hole, hole}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
      });
      break;
    case Icon::None:
      break;
  }
  return icons_.emplace(static_cast<int>(i), std::move(parts)).first->second;
}

// ---------------------------------------------------------------------------------------------

Canvas::Canvas(ID2D1DeviceContext* dc, CanvasCache* cache, float scale, const D2D1::Matrix3x2F& base, bool caching)
    : dc_(dc), cache_(cache), scale_(scale), caching_(caching) {
  clips_.push_back({-1e6f, -1e6f, 2e6f, 2e6f});
  transforms_.push_back(base);
  dc_->SetTransform(base);
}

Rect Canvas::snap(const Rect& r) const {
  float x0 = snap(r.x), y0 = snap(r.y), x1 = snap(r.r()), y1 = snap(r.b());
  return {x0, y0, x1 - x0, y1 - y0};
}

ID2D1SolidColorBrush* Canvas::brush(Color c) {
  if (!cache_->solid) {
    dc_->CreateSolidColorBrush(d2dColor(c), &cache_->solid);
  } else {
    cache_->solid->SetColor(d2dColor(c));
  }
  return cache_->solid.Get();
}

ID2D1GradientStopCollection* Canvas::stops(std::initializer_list<Stop> s) {
  std::string key;
  for (const auto& st : s) {
    char buf[96];
    snprintf(buf, sizeof buf, "%.3f:%.3f,%.3f,%.3f,%.3f;", st.pos, st.color.r, st.color.g, st.color.b, st.color.a);
    key += buf;
  }
  auto it = cache_->stops.find(key);
  if (it != cache_->stops.end()) return it->second.Get();
  std::vector<D2D1_GRADIENT_STOP> list;
  for (const auto& st : s) list.push_back({st.pos, d2dColor(st.color)});
  ComPtr<ID2D1GradientStopCollection> coll;
  dc_->CreateGradientStopCollection(list.data(), static_cast<UINT32>(list.size()), D2D1_GAMMA_2_2,
                                    D2D1_EXTEND_MODE_CLAMP, &coll);
  auto* raw = coll.Get();
  cache_->stops.emplace(std::move(key), std::move(coll));
  return raw;
}

void Canvas::clear(Color c) { dc_->Clear(d2dColor(c)); }

void Canvas::fillRect(const Rect& r, Color c) {
  if (r.empty() || c.a <= 0) return;
  dc_->FillRectangle(d2dRect(r), brush(c));
}

void Canvas::fillRound(const Rect& r, float radius, Color c) {
  if (r.empty() || c.a <= 0) return;
  dc_->FillRoundedRectangle(D2D1::RoundedRect(d2dRect(r), radius, radius), brush(c));
}

void Canvas::strokeRound(const Rect& r, float radius, Color c, float width) {
  if (r.empty() || c.a <= 0) return;
  float w = width > 0 ? width : px();
  Rect s = snap(r);
  D2D1_RECT_F rr{s.x + w * 0.5f, s.y + w * 0.5f, s.r() - w * 0.5f, s.b() - w * 0.5f};
  float rad = std::max(0.f, radius - w * 0.5f);
  dc_->DrawRoundedRectangle(D2D1::RoundedRect(rr, rad, rad), brush(c), w);
}

void Canvas::strokeRect(const Rect& r, Color c, float width) {
  if (r.empty() || c.a <= 0) return;
  float w = width > 0 ? width : px();
  Rect s = snap(r);
  dc_->DrawRectangle({s.x + w * 0.5f, s.y + w * 0.5f, s.r() - w * 0.5f, s.b() - w * 0.5f}, brush(c), w);
}

void Canvas::hline(float x0, float x1, float y, Color c) {
  float a = snap(x0), b = snap(x1), yy = snap(y);
  fillRect({a, yy, b - a, px()}, c);
}

void Canvas::vline(float x, float y0, float y1, Color c) {
  float a = snap(y0), b = snap(y1), xx = snap(x);
  fillRect({xx, a, px(), b - a}, c);
}

void Canvas::line(Point a, Point b, Color c, float width) {
  dc_->DrawLine({a.x, a.y}, {b.x, b.y}, brush(c), width);
}

void Canvas::fillCircle(Point center, float radius, Color c) {
  dc_->FillEllipse(D2D1::Ellipse({center.x, center.y}, radius, radius), brush(c));
}

void Canvas::strokeCircle(Point center, float radius, Color c, float width) {
  dc_->DrawEllipse(D2D1::Ellipse({center.x, center.y}, radius - width * 0.5f, radius - width * 0.5f), brush(c),
                   width);
}

void Canvas::fillEllipse(Point center, float rx, float ry, Color c) {
  dc_->FillEllipse(D2D1::Ellipse({center.x, center.y}, rx, ry), brush(c));
}

ComPtr<ID2D1LinearGradientBrush> Canvas::linearBrush(Point from, Point to, std::initializer_list<Stop> s) {
  ComPtr<ID2D1LinearGradientBrush> b;
  dc_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({from.x, from.y}, {to.x, to.y}), stops(s), &b);
  return b;
}

void Canvas::fillLinear(const Rect& r, float radius, Point from, Point to, std::initializer_list<Stop> s) {
  if (r.empty()) return;
  auto b = linearBrush(from, to, s);
  if (!b) return;
  if (radius > 0) {
    dc_->FillRoundedRectangle(D2D1::RoundedRect(d2dRect(r), radius, radius), b.Get());
  } else {
    dc_->FillRectangle(d2dRect(r), b.Get());
  }
}

void Canvas::fillRadial(const Rect& r, float radius, Point center, float rx, float ry, std::initializer_list<Stop> s) {
  if (r.empty()) return;
  ComPtr<ID2D1RadialGradientBrush> b;
  dc_->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({center.x, center.y}, {0, 0}, rx, ry), stops(s),
                                 &b);
  if (radius > 0) {
    dc_->FillRoundedRectangle(D2D1::RoundedRect(d2dRect(r), radius, radius), b.Get());
  } else {
    dc_->FillRectangle(d2dRect(r), b.Get());
  }
}

void Canvas::fillGeometry(ID2D1Geometry* g, Color c) { dc_->FillGeometry(g, brush(c)); }

void Canvas::strokeGeometry(ID2D1Geometry* g, Color c, float width) { dc_->DrawGeometry(g, brush(c), width); }

void Canvas::text(std::wstring_view s, const Rect& r, const Font& f, Color c, Align h, Align v, bool ellipsis) {
  if (s.empty() || r.w <= 0 || c.a <= 0) return;
  auto* l = Graphics::get().textLayout(s, f, r.w, r.h, h, v, false, ellipsis);
  dc_->DrawTextLayout({r.x, r.y}, l, brush(c), D2D1_DRAW_TEXT_OPTIONS_NONE);
}

void Canvas::textWrapped(std::wstring_view s, const Rect& r, const Font& f, Color c, Align h) {
  if (s.empty() || r.w <= 0 || c.a <= 0) return;
  auto* l = Graphics::get().textLayout(s, f, r.w, r.h, h, Align::Start, true, false);
  dc_->DrawTextLayout({r.x, r.y}, l, brush(c), D2D1_DRAW_TEXT_OPTIONS_NONE);
}

void Canvas::layout(IDWriteTextLayout* l, Point origin, Color c) {
  dc_->DrawTextLayout({origin.x, origin.y}, l, brush(c), D2D1_DRAW_TEXT_OPTIONS_NONE);
}

void Canvas::icon(Icon i, const Rect& r, Color c) {
  if (i == Icon::None || r.empty()) return;
  const auto& parts = Graphics::get().icon(i);
  float s = std::min(r.w, r.h) / 16.f;
  auto m = D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(r.cx() - 8 * s, r.cy() - 8 * s) *
           transforms_.back();
  dc_->SetTransform(m);
  for (const auto& p : parts) {
    if (p.stroke > 0) {
      dc_->DrawGeometry(p.geometry.Get(), brush(c), p.stroke);
    } else {
      dc_->FillGeometry(p.geometry.Get(), brush(c));
    }
  }
  dc_->SetTransform(transforms_.back());
}

void Canvas::bitmap(ID2D1Bitmap* b, const Rect& dst, float opacity) {
  D2D1_RECT_F d = d2dRect(dst);
  dc_->DrawBitmap(b, &d, opacity, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
}

void Canvas::pushClip(const Rect& r) {
  dc_->PushAxisAlignedClip(d2dRect(r), D2D1_ANTIALIAS_MODE_ALIASED);
  clips_.push_back(r.intersect(clips_.back()));
}

void Canvas::popClip() {
  dc_->PopAxisAlignedClip();
  clips_.pop_back();
}

void Canvas::pushLayer(float opacity, const Rect* roundClip, float radius) {
  D2D1_LAYER_PARAMETERS1 p = D2D1::LayerParameters1();
  p.opacity = opacity;
  ComPtr<ID2D1RoundedRectangleGeometry> mask;
  if (roundClip) {
    Graphics::get().d2d()->CreateRoundedRectangleGeometry(D2D1::RoundedRect(d2dRect(*roundClip), radius, radius),
                                                          &mask);
    p.geometricMask = mask.Get();
    p.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    p.contentBounds = d2dRect(*roundClip);
  }
  dc_->PushLayer(p, nullptr);
  // ClearType needs an opaque background; inside layers text is drawn in grayscale.
  if (++layers_ == 1) dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
}

void Canvas::popLayer() {
  dc_->PopLayer();
  if (--layers_ == 0) dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
}

void Canvas::pushTransform(const D2D1::Matrix3x2F& m) {
  transforms_.push_back(m * transforms_.back());
  dc_->SetTransform(transforms_.back());
}

void Canvas::popTransform() {
  transforms_.pop_back();
  dc_->SetTransform(transforms_.back());
}

}  // namespace ui
