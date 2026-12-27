#include "ui/Window.h"

#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>

namespace ui {

namespace {

constexpr wchar_t kWindowClass[] = L"WirelessCamWindow";
constexpr UINT kSwapFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

// The preview and playback decoders share the immediate D3D context.
struct ReadbackLock {
  ComPtr<ID2D1Multithread> lock;
  ReadbackLock() {
    if (SUCCEEDED(Graphics::get().d2d()->QueryInterface(IID_PPV_ARGS(&lock)))) lock->Enter();
  }
  ~ReadbackLock() { if (lock) lock->Leave(); }
};

void registerClass() {
  static bool done = false;
  if (done) return;
  done = true;
  WNDCLASSEXW wc{sizeof wc};
  wc.lpfnWndProc = DefWindowProcW;  // replaced in WM_NCCREATE via the static wndProc below
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
  wc.lpszClassName = kWindowClass;
  RegisterClassExW(&wc);
}

LPCWSTR cursorId(Cursor c) {
  switch (c) {
    case Cursor::Hand: return IDC_HAND;
    case Cursor::IBeam: return IDC_IBEAM;
    case Cursor::SizeWE: return IDC_SIZEWE;
    case Cursor::SizeNS: return IDC_SIZENS;
    case Cursor::Cross: return IDC_CROSS;
    default: return IDC_ARROW;
  }
}

bool keyDownNow(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }

std::wstring imeString(HIMC himc, DWORD kind) {
  LONG bytes = ImmGetCompositionStringW(himc, kind, nullptr, 0);
  if (bytes <= 0) return {};
  std::wstring s(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
  ImmGetCompositionStringW(himc, kind, s.data(), static_cast<DWORD>(bytes));
  return s;
}

}  // namespace

Window::Window(const Options& options) : options_(options) {
  registerClass();
  HWND owner = options.owner ? options.owner->hwnd() : nullptr;
  hwnd_ = CreateWindowExW(0, kWindowClass, options.title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                          CW_USEDEFAULT, CW_USEDEFAULT, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
  SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  SetWindowLongPtrW(hwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Window::wndProc));

  UINT dpi = GetDpiForWindow(hwnd_);
  scale_ = dpi / 96.f;
  RECT r{0, 0, static_cast<LONG>(std::lround(options.width * scale_)),
         static_cast<LONG>(std::lround(options.height * scale_))};
  AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
  int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
  MONITORINFO mi{sizeof mi};
  HMONITOR mon = MonitorFromWindow(owner ? owner : hwnd_, MONITOR_DEFAULTTONEAREST);
  if (GetMonitorInfoW(mon, &mi)) {
    r.right = std::min(r.right, r.left + mi.rcWork.right - mi.rcWork.left);
    r.bottom = std::min(r.bottom, r.top + mi.rcWork.bottom - mi.rcWork.top);
    x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - (r.right - r.left)) / 2;
    y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - (r.bottom - r.top)) / 2;
    x = std::max<int>(x, mi.rcWork.left);
    y = std::max<int>(y, mi.rcWork.top);
  }
  SetWindowPos(hwnd_, nullptr, x, y, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);

  // Dark title bar that matches the theme (the caption colors need Windows 11).
  BOOL dark = TRUE;
  DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
  COLORREF caption = RGB(0x10, 0x11, 0x14), captionText = RGB(0xdc, 0xdf, 0xe4), border = RGB(0x36, 0x3a, 0x41);
  DwmSetWindowAttribute(hwnd_, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof caption);
  DwmSetWindowAttribute(hwnd_, 36 /* DWMWA_TEXT_COLOR */, &captionText, sizeof captionText);
  DwmSetWindowAttribute(hwnd_, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof border);

  // No IME until a text field gets focus, so Space and Enter reach the shortcuts.
  ImmAssociateContextEx(hwnd_, nullptr, 0);
  imeEnabled_ = false;

  createDeviceResources();
  App::get().addWindow(this);
}

Window::~Window() {
  destroying_ = true;
  App::get().cancelTimers(this);
  App::get().removeWindow(this);
  popup_.reset();
  graveyard_.clear();
  root_.reset();
  hover_ = focus_ = capture_ = tipWidget_ = nullptr;
  if (dc_) dc_->SetTarget(nullptr);
  target_.Reset();
  dc_.Reset();
  if (waitable_) CloseHandle(waitable_);
  swapChain_.Reset();
  if (hwnd_) {
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
    DestroyWindow(hwnd_);
  }
}

void Window::show() {
  ShowWindow(hwnd_, options_.maximized ? SW_SHOWMAXIMIZED : SW_SHOW);
  UpdateWindow(hwnd_);
}

void Window::close() {
  if (hwnd_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

void Window::setTitle(const std::wstring& title) {
  if (hwnd_) SetWindowTextW(hwnd_, title.c_str());
}

void Window::setRoot(std::unique_ptr<Widget> root) {
  if (root_) deferDelete(std::move(root_));
  root_ = std::move(root);
  if (root_) root_->attach(this);
  requestLayout();
}

void Window::setClientSize(float w, float h) {
  if (!hwnd_) return;
  if (IsZoomed(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
  UINT dpi = GetDpiForWindow(hwnd_);
  RECT r{0, 0, static_cast<LONG>(std::lround(w * dpi / 96.f)), static_cast<LONG>(std::lround(h * dpi / 96.f))};
  AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
  SetWindowPos(hwnd_, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
}

// ---------------------------------------------------------------------------------------------
// Device resources and rendering

void Window::createDeviceResources() {
  auto& g = Graphics::get();
  RECT rc;
  GetClientRect(hwnd_, &rc);
  DXGI_SWAP_CHAIN_DESC1 d{};
  d.Width = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
  d.Height = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
  d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  d.SampleDesc.Count = 1;
  d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  d.BufferCount = 2;
  d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  d.Scaling = DXGI_SCALING_NONE;
  d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  d.Flags = kSwapFlags;
  ComPtr<IDXGISwapChain1> sc;
  HRESULT hr = g.dxgi()->CreateSwapChainForHwnd(g.d3d(), hwnd_, &d, nullptr, nullptr, &sc);
  if (FAILED(hr)) {
    d.Scaling = DXGI_SCALING_STRETCH;
    hr = g.dxgi()->CreateSwapChainForHwnd(g.d3d(), hwnd_, &d, nullptr, nullptr, &sc);
  }
  if (FAILED(hr)) {
    log(fmt(L"Window: CreateSwapChainForHwnd failed 0x%08X", static_cast<unsigned>(hr)));
    return;
  }
  g.dxgi()->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);
  sc.As(&swapChain_);
  swapChain_->SetMaximumFrameLatency(1);
  if (waitable_) CloseHandle(waitable_);
  waitable_ = swapChain_->GetFrameLatencyWaitableObject();
  g.d2dDevice()->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_);
  cache_ = {};
  fitLayout(d.Width, d.Height);
  createTarget();
}

void Window::fitLayout(UINT width, UINT height) {
  if (inPanel()) {
    scale_ = panelScale_;
    size_ = {width / scale_, height / scale_};
    return;
  }
  scale_ = GetDpiForWindow(hwnd_) / 96.f;
  if (options_.layoutWidth > 0) scale_ = std::min(scale_, width / options_.layoutWidth);
  if (options_.layoutHeight > 0) scale_ = std::min(scale_, height / options_.layoutHeight);
  size_ = {width / scale_, height / scale_};
}

void Window::createTarget() {
  if (!swapChain_ || !dc_) return;
  ComPtr<IDXGISurface> surface;
  if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&surface)))) return;
  auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                       D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                                       96.f * scale_, 96.f * scale_);
  dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &target_);
}

void Window::resizeSwapChain() {
  if (!swapChain_) return;
  RECT rc;
  GetClientRect(hwnd_, &rc);
  UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
  UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
  if (inPanel()) { w = panelWidth_; h = panelHeight_; }
  readback_.Reset();
  dc_->SetTarget(nullptr);
  target_.Reset();
  HRESULT hr = swapChain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, kSwapFlags);
  if (FAILED(hr)) log(fmt(L"Window: ResizeBuffers failed 0x%08X", static_cast<unsigned>(hr)));
  fitLayout(w, h);
  createTarget();
  layoutDirty_ = true;
  invalidate();
}

void Window::invalidate() {
  ++generation_;
  requestFrame();
}

void Window::requestFrame() {
  if (painting_) {
    animRequested_ = true;
  } else {
    dirty_ = true;
  }
}

void Window::dropCaches(Widget* w) {
  w->cache_.Reset();
  for (auto& c : w->children_) dropCaches(c.get());
}

// Repaints the bitmap of every cached widget that changed. Runs before the frame is drawn.
void Window::refreshCaches(Widget* w) {
  if (!w->visible_) return;
  if (!w->cached) {
    for (auto& c : w->children_) refreshCaches(c.get());
    return;
  }
  const float s = scale_;
  const Rect& b = w->bounds_;
  int x0 = static_cast<int>(std::floor(b.x * s)), y0 = static_cast<int>(std::floor(b.y * s));
  int x1 = static_cast<int>(std::ceil(b.r() * s)), y1 = static_cast<int>(std::ceil(b.b() * s));
  if (x1 <= x0 || y1 <= y0) {
    w->cache_.Reset();
    return;
  }
  auto pw = static_cast<unsigned>(x1 - x0), ph = static_cast<unsigned>(y1 - y0);
  bool resized = !w->cache_ || w->cacheW_ != pw || w->cacheH_ != ph || w->cacheScale_ != s;
  if (!resized && !w->dirty_ && w->cacheGeneration_ == generation_ && w->cacheX_ == x0 && w->cacheY_ == y0) return;
  if (resized) {
    w->cache_.Reset();
    // Opaque: the widget is painted over the window background, so ClearType text still works.
    auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                                         D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                                         96.f * s, 96.f * s);
    if (FAILED(dc_->CreateBitmap(D2D1::SizeU(pw, ph), nullptr, 0, &props, &w->cache_))) return;
  }
  w->cacheX_ = x0;
  w->cacheY_ = y0;
  w->cacheW_ = pw;
  w->cacheH_ = ph;
  w->cacheScale_ = s;
  w->cacheGeneration_ = generation_;
  w->dirty_ = false;  // before painting, so animate() during paint() marks it again
  dc_->SetTarget(w->cache_.Get());
  dc_->SetDpi(96.f * s, 96.f * s);
  dc_->BeginDraw();
  dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
  {
    Canvas c(dc_.Get(), &cache_, s, D2D1::Matrix3x2F::Translation(-x0 / s, -y0 / s), true);
    c.clear(theme::bg);
    w->paintAll(c);
  }
  HRESULT hr = dc_->EndDraw();
  dc_->SetTarget(nullptr);
  if (FAILED(hr)) {
    w->cache_.Reset();
    w->dirty_ = true;
  }
}

void Window::requestLayout() {
  layoutDirty_ = true;
  invalidate();
}

bool Window::needsFrame() const { return !inPanel() && dirty_ && hwnd_ && target_ && !IsIconic(hwnd_); }

void Window::layoutIfNeeded() {
  if (!layoutDirty_) return;
  layoutDirty_ = false;
  if (root_) root_->setBounds({0, 0, size_.w, size_.h});
  if (popup_) popup_->setBounds(popup_->bounds());
  if (!capture_ && lastMouse_.x > -1000) setHover(hitTest(lastMouse_));
}

void Window::renderFrame() { render(nullptr); }

bool Window::render(const std::wstring* shotPath, std::vector<BYTE>* jpeg) {
  if (!dc_ || !target_ || destroying_) return false;
  Graphics::get().beginFrame();
  layoutIfNeeded();
  animRequested_ = false;
  painting_ = true;
  if (root_) refreshCaches(root_.get());
  dc_->SetTarget(target_.Get());
  dc_->SetDpi(96.f * scale_, 96.f * scale_);
  dc_->BeginDraw();
  dc_->SetTransform(D2D1::Matrix3x2F::Identity());
  dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
  {
    Canvas c(dc_.Get(), &cache_, scale_);
    c.clear(theme::bg);
    if (root_) root_->paintAll(c);
    paintOverlays(c);
  }
  HRESULT hr = dc_->EndDraw();
  painting_ = false;
  bool shotOk = SUCCEEDED(hr);
  if (SUCCEEDED(hr) && shotPath) shotOk = capture(*shotPath);
  if (SUCCEEDED(hr) && jpeg) shotOk = captureJpeg(*jpeg);
  if (SUCCEEDED(hr) && !inPanel()) hr = swapChain_->Present(1, 0);
  if (hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
    log(fmt(L"Window: lost the drawing surface (0x%08X), recreating", static_cast<unsigned>(hr)));
    if (root_) dropCaches(root_.get());
    ++generation_;
    dc_->SetTarget(nullptr);
    target_.Reset();
    swapChain_.Reset();
    readback_.Reset();
    dc_.Reset();
    createDeviceResources();
    if (inPanel()) resizeSwapChain();
    dirty_ = true;
    return false;
  }
  dirty_ = animRequested_;
  return shotOk;
}

bool Window::saveScreenshot(const std::wstring& pngPath) { return render(&pngPath); }

void Window::setPanelSize(int width, int height, float scale) {
  if (width == panelWidth_ && height == panelHeight_ && scale == panelScale_) return;
  cancelCapture();
  if (popup_) closePopup();
  if (width && !inPanel()) ShowWindow(hwnd_, SW_HIDE);
  panelWidth_ = width;
  panelHeight_ = height;
  panelScale_ = scale;
  resizeSwapChain();
  layoutIfNeeded();
}

bool Window::textFocused() const { return focus_ && focus_->wantsTextInput() && focus_->enabled(); }

Cursor Window::currentCursor() const {
  Widget* w = capture_ ? capture_ : hover_;
  return w && w->enabled() ? w->cursor() : Cursor::Arrow;
}

bool Window::panelFrame(std::vector<BYTE>& jpeg, bool force) {
  return inPanel() && (dirty_ || force) && render(nullptr, &jpeg);
}

bool Window::panelPixels(const std::function<BYTE*(size_t)>& allocate, int& width, int& height, bool force) {
  if (!inPanel() || !(dirty_ || force) || !render(nullptr)) return false;
  ComPtr<ID3D11Texture2D> back;
  if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
  D3D11_TEXTURE2D_DESC desc{};
  back->GetDesc(&desc);
  auto& g = Graphics::get();
  if (!readback_) {
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    if (FAILED(g.d3d()->CreateTexture2D(&desc, nullptr, &readback_))) return false;
  }
  width = static_cast<int>(desc.Width);
  height = static_cast<int>(desc.Height);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  {
    ReadbackLock lock;
    g.d3dContext()->CopyResource(readback_.Get(), back.Get());
    if (FAILED(g.d3dContext()->Map(readback_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
  }
  // A mapped staging texture is private to this window. The video thread
  // may continue submitting work to the shared context during the CPU copy.
  const size_t rowBytes = static_cast<size_t>(desc.Width) * 4;
  BYTE* bgra = allocate(rowBytes * desc.Height);
  const auto* src = static_cast<const BYTE*>(mapped.pData);
  if (bgra) {
    for (UINT y = 0; y < desc.Height; ++y)
      memcpy(bgra + y * rowBytes, src + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
  }
  {
    ReadbackLock lock;
    g.d3dContext()->Unmap(readback_.Get(), 0);
  }
  return bgra != nullptr;
}

// Encode the Direct2D back buffer in memory. Never capture the screen or
// other windows, and reuse the staging texture for the current panel size.
bool Window::captureJpeg(std::vector<BYTE>& bytes) {
  auto& g = Graphics::get();
  ComPtr<ID3D11Texture2D> back;
  if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
  D3D11_TEXTURE2D_DESC desc{};
  back->GetDesc(&desc);
  if (!readback_) {
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    if (FAILED(g.d3d()->CreateTexture2D(&desc, nullptr, &readback_))) return false;
  }
  ComPtr<IStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> options;
  HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
  if (SUCCEEDED(hr)) hr = g.wic()->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder);
  if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, &options);
  if (SUCCEEDED(hr) && options) {
    PROPBAG2 props[2]{};
    VARIANT values[2]{};
    props[0].pstrName = const_cast<wchar_t*>(L"ImageQuality");
    values[0].vt = VT_R4; values[0].fltVal = .92f;
    props[1].pstrName = const_cast<wchar_t*>(L"JpegYCrCbSubsampling");
    values[1].vt = VT_UI1; values[1].bVal = WICJpegYCrCbSubsampling444;
    options->Write(2, props, values);
  }
  if (SUCCEEDED(hr)) hr = frame->Initialize(options.Get());
  if (SUCCEEDED(hr)) hr = frame->SetSize(desc.Width, desc.Height);
  WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
  if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
  if (FAILED(hr) || format != GUID_WICPixelFormat24bppBGR) return false;
  ComPtr<IWICBitmap> bitmap;
  ComPtr<IWICFormatConverter> bgr;
  if (FAILED(g.wic()->CreateFormatConverter(&bgr))) return false;
  {
    ReadbackLock lock;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    g.d3dContext()->CopyResource(readback_.Get(), back.Get());
    if (FAILED(g.d3dContext()->Map(readback_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    hr = g.wic()->CreateBitmapFromMemory(desc.Width, desc.Height, GUID_WICPixelFormat32bppBGR, mapped.RowPitch,
                                         mapped.RowPitch * desc.Height, static_cast<BYTE*>(mapped.pData), &bitmap);
    g.d3dContext()->Unmap(readback_.Get(), 0);
  }
  if (SUCCEEDED(hr)) hr = bgr->Initialize(bitmap.Get(), format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
  if (SUCCEEDED(hr)) hr = frame->WriteSource(bgr.Get(), nullptr);
  if (SUCCEEDED(hr)) hr = frame->Commit();
  if (SUCCEEDED(hr)) hr = encoder->Commit();
  STATSTG stat{};
  HGLOBAL buffer = nullptr;
  if (FAILED(hr) || FAILED(stream->Stat(&stat, STATFLAG_NONAME)) ||
      FAILED(GetHGlobalFromStream(stream.Get(), &buffer)) || !stat.cbSize.QuadPart) return false;
  const BYTE* data = static_cast<BYTE*>(GlobalLock(buffer));
  if (!data) return false;
  bytes.assign(data, data + stat.cbSize.QuadPart);
  GlobalUnlock(buffer);
  return true;
}

bool Window::capture(const std::wstring& path) {
  auto& g = Graphics::get();
  ComPtr<ID3D11Texture2D> back;
  if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
  D3D11_TEXTURE2D_DESC d;
  back->GetDesc(&d);
  d.Usage = D3D11_USAGE_STAGING;
  d.BindFlags = 0;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  d.MiscFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(g.d3d()->CreateTexture2D(&d, nullptr, &staging))) return false;
  std::vector<BYTE> pixels(static_cast<size_t>(d.Width) * d.Height * 4);
  {
    ReadbackLock lock;
    g.d3dContext()->CopyResource(staging.Get(), back.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(g.d3dContext()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    for (UINT y = 0; y < d.Height; ++y) {
      const BYTE* src = static_cast<const BYTE*>(m.pData) + static_cast<size_t>(y) * m.RowPitch;
      BYTE* dst = pixels.data() + static_cast<size_t>(y) * d.Width * 4;
      memcpy(dst, src, static_cast<size_t>(d.Width) * 4);
      for (UINT x = 0; x < d.Width; ++x) dst[x * 4 + 3] = 255;
    }
    g.d3dContext()->Unmap(staging.Get(), 0);
  }

  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  HRESULT hr = g.wic()->CreateStream(&stream);
  if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
  if (SUCCEEDED(hr)) hr = g.wic()->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
  if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
  if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
  if (SUCCEEDED(hr)) hr = frame->SetSize(d.Width, d.Height);
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
  if (SUCCEEDED(hr) && format != GUID_WICPixelFormat32bppBGRA) hr = E_FAIL;
  if (SUCCEEDED(hr)) {
    hr = frame->WritePixels(d.Height, d.Width * 4, static_cast<UINT>(pixels.size()), pixels.data());
  }
  if (SUCCEEDED(hr)) hr = frame->Commit();
  if (SUCCEEDED(hr)) hr = encoder->Commit();
  if (FAILED(hr)) log(fmt(L"Window: saving screenshot failed 0x%08X", static_cast<unsigned>(hr)));
  return SUCCEEDED(hr);
}

void Window::paintOverlays(Canvas& c) {
  if (popup_ && popupModal_) c.fillRect({0, 0, size_.w, size_.h}, Color::rgb(0x000000, 0.45f));
  if (popup_) popup_->paintAll(c);
  if (tipShown_ && tipWidget_ && !tipWidget_->tooltip.empty()) {
    const std::wstring& t = tipWidget_->tooltip;
    Size s = Graphics::get().measure(t, theme::fontSmall, 360, true);
    Rect r{tipPos_.x + 10, tipPos_.y + 20, s.w + 16, s.h + 8};
    if (r.r() > size_.w - 4) r.x = size_.w - 4 - r.w;
    if (r.b() > size_.h - 4) r.y = tipPos_.y - 8 - r.h;
    r.x = std::max(4.f, r.x);
    c.fillRound(r, 4, Color::rgb(0x0f1013, 0.97f));
    c.strokeRound(r, 4, theme::line);
    c.textWrapped(t, r.inset(Insets::xy(8, 4)), theme::fontSmall, theme::text);
  }
  if (!toastText_.empty()) {
    double left = toastUntil_ - nowSeconds();
    if (left <= 0) {
      toastText_.clear();
    } else {
      float a = static_cast<float>(std::min(1.0, left / 0.35));
      Size s = Graphics::get().measure(toastText_, theme::fontBase, std::min(560.f, size_.w - 80), true);
      Rect r{(size_.w - s.w) * 0.5f - 16, size_.h - 64 - s.h, s.w + 32, s.h + 16};
      c.pushLayer(a);
      c.fillRound(r, 6, Color::rgb(0x101114, 0.96f));
      c.strokeRound(r, 6, theme::line);
      c.textWrapped(toastText_, r.inset(Insets::xy(16, 8)), theme::fontBase, theme::text, Align::Center);
      c.popLayer();
      animate();
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Widgets coming and going

bool Window::contains(Widget* ancestor, Widget* w) const {
  for (Widget* x = w; x; x = x->parent()) {
    if (x == ancestor) return true;
  }
  return false;
}

void Window::widgetGone(Widget* w) {
  if (hover_ == w) hover_ = nullptr;
  if (tipWidget_ == w) {
    tipWidget_ = nullptr;
    tipShown_ = false;
  }
  if (capture_ == w) {
    capture_ = nullptr;
    if (!destroying_) ReleaseCapture();
  }
  if (focus_ == w) {
    focus_ = nullptr;
    if (!destroying_) updateIme();
  }
}

void Window::widgetHidden(Widget* w) {
  if (hover_ && contains(w, hover_)) setHover(nullptr);
  if (capture_ && contains(w, capture_)) cancelCapture();
  if (focus_ && contains(w, focus_)) setFocus(nullptr);
}

void Window::deferDelete(std::unique_ptr<Widget> w) {
  if (!w) return;
  w->attach(nullptr);
  graveyard_.push_back(std::move(w));
}

void Window::emptyGraveyard() {
  while (!graveyard_.empty()) {
    auto dead = std::move(graveyard_);
    dead.clear();
  }
}

// ---------------------------------------------------------------------------------------------
// Popups, tooltips, toasts

void Window::openPopup(std::unique_ptr<Widget> popup, std::function<void()> closed, bool modal) {
  closePopup();
  hideTooltip();
  popup_ = std::move(popup);
  popup_->attach(this);
  popupClosed_ = std::move(closed);
  popupModal_ = modal;
  if (modal) {
    setHover(nullptr);
    setFocus(nullptr);
    ++generation_;  // the dimmed window behind the dialog is drawn again
  }
  popup_->setBounds(popup_->bounds());
  if (!capture_ && lastMouse_.x > -1000) setHover(hitTest(lastMouse_));
  requestFrame();
}

void Window::closePopup() {
  if (!popup_) return;
  if (focus_ && contains(popup_.get(), focus_)) setFocus(nullptr);
  popupModal_ = false;
  deferDelete(std::move(popup_));
  auto cb = std::move(popupClosed_);
  popupClosed_ = nullptr;
  if (cb) cb();
  requestFrame();
}

void Window::toast(std::wstring text, double seconds) {
  toastText_ = std::move(text);
  toastUntil_ = nowSeconds() + seconds;
  requestFrame();
}

void Window::hideTooltip() {
  if (tipTimer_) App::get().cancelTimer(tipTimer_);
  tipTimer_ = 0;
  if (tipShown_) requestFrame();
  tipShown_ = false;
}

// ---------------------------------------------------------------------------------------------
// Mouse

Point Window::toDip(LPARAM lp) const {
  return {static_cast<float>(GET_X_LPARAM(lp)) / scale_, static_cast<float>(GET_Y_LPARAM(lp)) / scale_};
}

Widget* Window::hitTest(Point p) const {
  if (popup_) {
    if (Widget* h = popup_->hitTest(p)) return h;
    if (popupModal_) return nullptr;  // the window behind a dialog does not take the mouse
  }
  return root_ ? root_->hitTest(p) : nullptr;
}

void Window::setHover(Widget* w) {
  if (w == hover_) return;
  if (hover_) {
    hover_->hovered_ = false;
    hover_->onMouseLeave();
    hover_->invalidate();
  }
  hover_ = w;
  if (hover_) {
    hover_->hovered_ = true;
    hover_->onMouseEnter();
    hover_->invalidate();
  }
  requestFrame();
  hideTooltip();
  tipWidget_ = (w && !w->tooltip.empty()) ? w : nullptr;
  if (tipWidget_) {
    tipTimer_ = App::get().setTimer(
        0.6,
        [this] {
          tipTimer_ = 0;
          if (tipWidget_ && tipWidget_ == hover_ && !capture_) {
            tipShown_ = true;
            tipPos_ = lastMouse_;
            requestFrame();
          }
        },
        false, this);
  }
}

void Window::mouseMove(Point p, bool ctrl, bool shift) {
  lastMouse_ = p;
  if (!trackingLeave_ && hwnd_ && !inputLocked_) {
    TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0};
    TrackMouseEvent(&t);
    trackingLeave_ = true;
  }
  MouseEvent e;
  e.pos = p;
  e.ctrl = ctrl;
  e.shift = shift;
  if (capture_) {
    Widget* c = capture_;
    setHover(c->bounds().contains(p) ? c : nullptr);
    c->onMouseMove(e);
    return;
  }
  Widget* h = hitTest(p);
  setHover(h);
  if (h && h->enabled()) h->onMouseMove(e);
}

void Window::mouseDown(Point p, int button, bool ctrl, bool shift, bool alt) {
  lastMouse_ = p;
  hideTooltip();
  tipWidget_ = nullptr;
  if (button == 0) {
    double t = nowSeconds();
    float dx = p.x - lastClickPos_.x, dy = p.y - lastClickPos_.y;
    bool again = t - lastClickTime_ < GetDoubleClickTime() / 1000.0 && dx * dx + dy * dy < 25;
    clickCount_ = again ? clickCount_ + 1 : 1;
    if (clickCount_ > 3) clickCount_ = 1;
    lastClickTime_ = t;
    lastClickPos_ = p;
  }
  if (popup_ && !popup_->hitTest(p)) {
    if (!popupModal_) closePopup();
    return;
  }
  Widget* target = hitTest(p);
  if (button == 0) {
    Widget* f = target;
    while (f && !f->focusable()) f = f->parent();
    setFocus(f && f->enabled() ? f : nullptr);
  }
  MouseEvent e;
  e.pos = p;
  e.button = button;
  e.clicks = button == 0 ? clickCount_ : 1;
  e.ctrl = ctrl;
  e.shift = shift;
  e.alt = alt;
  for (Widget* w = target; w; w = w->parent()) {
    if (!w->enabled()) return;
    if (w->onMouseDown(e)) {
      if (button == 0) {
        capture_ = w;
        w->pressed_ = true;
        if (!inPanel()) SetCapture(hwnd_);
      }
      w->invalidate();
      return;
    }
  }
}

void Window::mouseUp(Point p, int button, bool ctrl, bool shift) {
  lastMouse_ = p;
  if (button != 0 || !capture_) return;
  Widget* w = capture_;
  capture_ = nullptr;
  w->pressed_ = false;
  if (GetCapture() == hwnd_) ReleaseCapture();
  MouseEvent e;
  e.pos = p;
  e.clicks = clickCount_;
  e.ctrl = ctrl;
  e.shift = shift;
  w->onMouseUp(e);
  invalidate();
  setHover(hitTest(p));
}

void Window::cancelCapture() {
  if (!capture_) return;
  Widget* w = capture_;
  capture_ = nullptr;
  w->pressed_ = false;
  if (GetCapture() == hwnd_) ReleaseCapture();
  MouseEvent e;
  e.pos = {-100000, -100000};
  e.cancelled = true;
  w->onMouseUp(e);
  invalidate();
}

void Window::mouseWheel(Point p, float notches, bool horizontal, bool ctrl, bool shift) {
  hideTooltip();
  if (popup_ && !popup_->hitTest(p)) {
    if (popupModal_) return;
    closePopup();
  }
  MouseEvent e;
  e.pos = p;
  e.wheel = notches;
  e.horizontal = horizontal;
  e.ctrl = ctrl;
  e.shift = shift;
  for (Widget* w = hitTest(p); w; w = w->parent()) {
    if (w->enabled() && w->onWheel(e)) break;
  }
  layoutIfNeeded();
  if (!capture_) setHover(hitTest(p));
}

// ---------------------------------------------------------------------------------------------
// Keyboard and IME

void Window::setFocus(Widget* w) {
  if (w == focus_) return;
  Widget* old = focus_;
  focus_ = w;
  if (old) old->onFocus(false);
  if (focus_) focus_->onFocus(true);
  updateIme();
  invalidate();
}

void Window::updateIme() {
  if (!hwnd_) return;
  bool want = focus_ && focus_->wantsTextInput();
  if (want != imeEnabled_) {
    imeEnabled_ = want;
    ImmAssociateContextEx(hwnd_, nullptr, want ? IACE_DEFAULT : 0);
  }
  if (want) positionImeWindows();
}

void Window::imeCaretMoved() {
  if (imeEnabled_) positionImeWindows();
}

void Window::positionImeWindows() {
  if (!focus_ || !focus_->wantsTextInput() || !hwnd_) return;
  Rect r = focus_->caretRect();
  HIMC himc = ImmGetContext(hwnd_);
  if (!himc) return;
  LONG x = std::lround(r.x * scale_), y = std::lround(r.y * scale_);
  LONG rr = std::lround(r.r() * scale_), b = std::lround(r.b() * scale_);
  COMPOSITIONFORM cf{};
  cf.dwStyle = CFS_POINT;
  cf.ptCurrentPos = {x, y};
  ImmSetCompositionWindow(himc, &cf);
  CANDIDATEFORM cand{};
  cand.dwIndex = 0;
  cand.dwStyle = CFS_EXCLUDE;
  cand.ptCurrentPos = {x, b};
  cand.rcArea = {x, y, std::max(rr, x + 1), b};
  ImmSetCandidateWindow(himc, &cand);
  ImmReleaseContext(hwnd_, himc);
}

bool Window::keyDown(const KeyEvent& e) {
  hideTooltip();
  if (popup_) {
    // A text field in a dialog gets the keys first, then the widgets around it.
    if (focus_ && contains(popup_.get(), focus_)) {
      for (Widget* w = focus_; w; w = w->parent()) {
        if (w->enabled() && w->onKeyDown(e)) return true;
        if (w == popup_.get()) break;
      }
    } else if (popup_->onKeyDown(e)) {
      return true;
    }
    if (e.vk == VK_ESCAPE) closePopup();
    return true;
  }
  bool textFocus = focus_ && focus_->wantsTextInput();
  if (!textFocus && onShortcut && onShortcut(e)) return true;
  for (Widget* w = focus_; w; w = w->parent()) {
    if (w->enabled() && w->onKeyDown(e)) return true;
  }
  if (e.vk == VK_ESCAPE && focus_) {
    setFocus(nullptr);
    return true;
  }
  return false;
}

void Window::text(std::wstring_view s) {
  if (focus_ && focus_->wantsTextInput() && focus_->enabled()) focus_->onText(s);
}

// ---------------------------------------------------------------------------------------------
// Test hooks

void Window::injectMouse(UINT msg, Point p, float wheelNotches, bool ctrl, bool shift) {
  ++dispatchDepth_;
  switch (msg) {
    case WM_MOUSEMOVE: mouseMove(p, ctrl, shift); break;
    case WM_LBUTTONDOWN: mouseMove(p, ctrl, shift); mouseDown(p, 0, ctrl, shift, false); break;
    case WM_LBUTTONUP: mouseUp(p, 0, ctrl, shift); break;
    case WM_RBUTTONDOWN: mouseDown(p, 1, ctrl, shift, false); break;
    case WM_MOUSEWHEEL: mouseWheel(p, wheelNotches, false, ctrl, shift); break;
    case WM_MOUSEHWHEEL: mouseWheel(p, wheelNotches, true, ctrl, shift); break;
    default: break;
  }
  --dispatchDepth_;
  if (dispatchDepth_ == 0) emptyGraveyard();
}

void Window::injectKey(UINT vk, bool ctrl, bool shift, bool alt) {
  ++dispatchDepth_;
  KeyEvent e;
  e.vk = vk;
  e.ctrl = ctrl;
  e.shift = shift;
  e.alt = alt;
  keyDown(e);
  --dispatchDepth_;
  if (dispatchDepth_ == 0) emptyGraveyard();
}

void Window::injectText(std::wstring_view s) {
  ++dispatchDepth_;
  text(s);
  --dispatchDepth_;
  if (dispatchDepth_ == 0) emptyGraveyard();
}

void Window::injectImeCommit(const std::wstring& s) {
  ++dispatchDepth_;
  if (focus_ && focus_->wantsTextInput()) {
    focus_->imeComposition(L"", 0);
    focus_->imeCommit(s);
  }
  --dispatchDepth_;
  if (dispatchDepth_ == 0) emptyGraveyard();
}

void Window::injectImeComposition(const std::wstring& s, int cursor) {
  if (focus_ && focus_->wantsTextInput()) focus_->imeComposition(s, cursor);
}

// ---------------------------------------------------------------------------------------------
// Window procedure

LRESULT CALLBACK Window::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
  ++self->dispatchDepth_;
  LRESULT r = self->handle(msg, wp, lp);
  --self->dispatchDepth_;
  if (self->dispatchDepth_ == 0 && !self->destroying_) self->emptyGraveyard();
  return r;
}

LRESULT Window::handle(UINT msg, WPARAM wp, LPARAM lp) {
  if (inputLocked_) {
    switch (msg) {
      case WM_MOUSEMOVE:
      case WM_MOUSELEAVE:
      case WM_LBUTTONDOWN:
      case WM_LBUTTONUP:
      case WM_RBUTTONDOWN:
      case WM_MBUTTONDOWN:
      case WM_MOUSEWHEEL:
      case WM_MOUSEHWHEEL:
      case WM_CAPTURECHANGED:
      case WM_KEYDOWN:
      case WM_CHAR:
        return 0;
      case WM_ACTIVATE:
        return DefWindowProcW(hwnd_, msg, wp, lp);  // keep popups open while a script runs
      default:
        break;
    }
  }
  if (msg >= WM_APP && msg <= 0xBFFF) {
    if (onAppMessage) onAppMessage(msg, wp, lp);
    return 0;
  }
  switch (msg) {
    case WM_DROPFILES: {
      HDROP handle = reinterpret_cast<HDROP>(wp);
      std::vector<std::wstring> files;
      if (onDropFiles && !inputLocked_ && !popupModal_) {
        UINT count = DragQueryFileW(handle, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
          UINT size = DragQueryFileW(handle, i, nullptr, 0);
          std::wstring name(static_cast<size_t>(size) + 1, L'\0');
          if (!size || !DragQueryFileW(handle, i, name.data(), size + 1)) continue;
          name.resize(size);
          files.push_back(std::move(name));
        }
      }
      DragFinish(handle);
      if (!files.empty()) onDropFiles(files);
      return 0;
    }
    case WM_PAINT: {
      PAINTSTRUCT ps;
      BeginPaint(hwnd_, &ps);
      EndPaint(hwnd_, &ps);
      dirty_ = true;
      render(nullptr);
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_SIZE:
      if (wp != SIZE_MINIMIZED) {
        resizeSwapChain();
        render(nullptr);
      }
      return 0;
    case WM_DPICHANGED: {
      scale_ = HIWORD(wp) / 96.f;
      const RECT* r = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      resizeSwapChain();
      return 0;
    }
    case WM_GETMINMAXINFO: {
      auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
      UINT dpi = GetDpiForWindow(hwnd_);
      RECT r{0, 0, static_cast<LONG>(options_.minWidth * dpi / 96.f), static_cast<LONG>(options_.minHeight * dpi / 96.f)};
      AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
      mmi->ptMinTrackSize = {r.right - r.left, r.bottom - r.top};
      MONITORINFO mi{sizeof mi};
      if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
        mmi->ptMinTrackSize.x = std::min(mmi->ptMinTrackSize.x, mi.rcWork.right - mi.rcWork.left);
        mmi->ptMinTrackSize.y = std::min(mmi->ptMinTrackSize.y, mi.rcWork.bottom - mi.rcWork.top);
      }
      return 0;
    }
    case WM_ACTIVATE:
      if (LOWORD(wp) == WA_INACTIVE) {
        if (!popupModal_) closePopup();
        hideTooltip();
      }
      break;
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd_, &pt);
        Point p{pt.x / scale_, pt.y / scale_};
        Widget* w = capture_ ? capture_ : hitTest(p);
        Cursor c = (w && w->enabled()) ? w->cursor() : Cursor::Arrow;
        SetCursor(LoadCursorW(nullptr, cursorId(c)));
        return TRUE;
      }
      break;
    case WM_MOUSEMOVE:
      mouseMove(toDip(lp), (wp & MK_CONTROL) != 0, (wp & MK_SHIFT) != 0);
      return 0;
    case WM_MOUSELEAVE:
      trackingLeave_ = false;
      if (!capture_) {
        lastMouse_ = {-10000, -10000};
        setHover(nullptr);
      }
      return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
      mouseDown(toDip(lp), msg == WM_LBUTTONDOWN ? 0 : msg == WM_RBUTTONDOWN ? 1 : 2, (wp & MK_CONTROL) != 0,
                (wp & MK_SHIFT) != 0, keyDownNow(VK_MENU));
      return 0;
    case WM_LBUTTONUP:
      mouseUp(toDip(lp), 0, (wp & MK_CONTROL) != 0, (wp & MK_SHIFT) != 0);
      return 0;
    case WM_CAPTURECHANGED:
      if (capture_ && reinterpret_cast<HWND>(lp) != hwnd_) cancelCapture();
      return 0;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
      POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd_, &pt);
      // Vertical: positive = wheel turned away from the user. Horizontal: positive = towards the right.
      float notches = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
      mouseWheel({pt.x / scale_, pt.y / scale_}, notches, msg == WM_MOUSEHWHEEL,
                 (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0, (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0);
      return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
      if (wp == VK_PROCESSKEY) break;  // the IME is using this key
      KeyEvent e;
      e.vk = static_cast<unsigned>(wp);
      e.ctrl = keyDownNow(VK_CONTROL);
      e.shift = keyDownNow(VK_SHIFT);
      e.alt = keyDownNow(VK_MENU);
      e.repeat = (lp & (1 << 30)) != 0;
      if (keyDown(e)) return 0;
      break;
    }
    case WM_CHAR: {
      auto ch = static_cast<wchar_t>(wp);
      if (IS_HIGH_SURROGATE(ch)) {
        pendingHigh_ = ch;
        return 0;
      }
      if (IS_LOW_SURROGATE(ch)) {
        if (pendingHigh_) {
          wchar_t pair[2] = {pendingHigh_, ch};
          pendingHigh_ = 0;
          text({pair, 2});
        }
        return 0;
      }
      pendingHigh_ = 0;
      if ((ch < 0x20 && ch != L'\t') || ch == 0x7f) return 0;  // control keys come through WM_KEYDOWN
      text({&ch, 1});
      return 0;
    }
    case WM_IME_SETCONTEXT:
      // We draw the composition string ourselves, inside the text field.
      if (wp) lp &= ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
      return DefWindowProcW(hwnd_, msg, wp, lp);
    case WM_IME_STARTCOMPOSITION:
      positionImeWindows();
      return 0;
    case WM_IME_COMPOSITION: {
      Widget* t = (focus_ && focus_->wantsTextInput()) ? focus_ : nullptr;
      HIMC himc = ImmGetContext(hwnd_);
      if (himc) {
        if (lp & GCS_RESULTSTR) {
          std::wstring s = imeString(himc, GCS_RESULTSTR);
          if (t) {
            t->imeComposition(L"", 0);
            if (!s.empty()) t->imeCommit(s);
          }
        }
        if (lp & GCS_COMPSTR) {
          std::wstring s = imeString(himc, GCS_COMPSTR);
          int cursor = static_cast<int>(s.size());
          if (lp & GCS_CURSORPOS) cursor = ImmGetCompositionStringW(himc, GCS_CURSORPOS, nullptr, 0) & 0xffff;
          if (t) t->imeComposition(s, cursor);
        } else if (!(lp & GCS_RESULTSTR) && t) {
          t->imeComposition(L"", 0);
        }
        ImmReleaseContext(hwnd_, himc);
      }
      positionImeWindows();
      return 0;
    }
    case WM_IME_ENDCOMPOSITION:
      if (focus_ && focus_->wantsTextInput()) focus_->imeComposition(L"", 0);
      return 0;
    case WM_CLOSE:
      if (onCloseRequest && !onCloseRequest()) return 0;
      DestroyWindow(hwnd_);
      return 0;
    case WM_DESTROY:
      if (onClosed) onClosed();
      if (options_.quitOnClose) PostQuitMessage(0);
      return 0;
    case WM_NCDESTROY:
      SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
      hwnd_ = nullptr;
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

// ---------------------------------------------------------------------------------------------
// App

App& App::get() {
  static App app;
  return app;
}

void App::addWindow(Window* w) { windows_.push_back(w); }

void App::removeWindow(Window* w) { std::erase(windows_, w); }

int App::setTimer(double seconds, std::function<void()> fn, bool repeat, const void* owner) {
  int id = nextTimer_++;
  timers_.push_back({id, nowSeconds() + seconds, seconds, repeat, owner, std::move(fn)});
  return id;
}

void App::cancelTimer(int id) {
  std::erase_if(timers_, [id](const Timer& t) { return t.id == id; });
}

void App::cancelTimers(const void* owner) {
  std::erase_if(timers_, [owner](const Timer& t) { return t.owner == owner; });
}

void App::runTimers() {
  double now = nowSeconds();
  std::vector<int> due;
  for (const auto& t : timers_) {
    if (t.due <= now) due.push_back(t.id);
  }
  for (int id : due) {
    auto it = std::find_if(timers_.begin(), timers_.end(), [id](const Timer& t) { return t.id == id; });
    if (it == timers_.end()) continue;  // cancelled by an earlier timer
    std::function<void()> fn = it->fn;
    if (it->repeat) {
      it->due = std::max(it->due + it->interval, now);
    } else {
      timers_.erase(it);
    }
    fn();
  }
}

DWORD App::msUntilNextTimer() const {
  if (timers_.empty()) return INFINITE;
  double next = timers_.front().due;
  for (const auto& t : timers_) next = std::min(next, t.due);
  double ms = (next - nowSeconds()) * 1000.0;
  if (ms <= 0) return 0;
  return static_cast<DWORD>(std::ceil(ms));
}

void App::quit(int code) { PostQuitMessage(code); }

int App::run(const std::function<void()>& onWake) {
  MSG msg;
  for (;;) {
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) return static_cast<int>(msg.wParam);
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    runTimers();
    if (onWake) onWake();
    std::vector<HANDLE> waits;
    std::vector<Window*> waiting;
    for (Window* w : windows_) {
      if (w->needsFrame() && w->frameWaitable()) {
        waits.push_back(w->frameWaitable());
        waiting.push_back(w);
      }
    }
    DWORD timeout = msUntilNextTimer();
    DWORD r = MsgWaitForMultipleObjectsEx(static_cast<DWORD>(waits.size()), waits.data(), timeout, QS_ALLINPUT,
                                          MWMO_INPUTAVAILABLE);
    if (r >= WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + waits.size()) {
      Window* w = waiting[r - WAIT_OBJECT_0];
      // The window may have closed while waiting.
      if (std::find(windows_.begin(), windows_.end(), w) != windows_.end()) w->renderFrame();
    }
  }
}

}  // namespace ui
