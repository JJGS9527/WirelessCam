// A top-level window that hosts a widget tree, and the application message loop.
// Rendering: DXGI flip-model swap chain + Direct2D, redrawn on demand and paced by vsync
// (frame-latency waitable object) while something animates.
#pragma once

#include "ui/Widget.h"

#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ui {

class Window {
 public:
  struct Options {
    std::wstring title;
    float width = 1280, height = 800;  // client size in DIP
    float minWidth = 640, minHeight = 400;
    // A dense workspace can fit into smaller client areas by drawing at a reduced
    // scale. The same scale is used for hit-testing, text input and repaint caches.
    float layoutWidth = 0, layoutHeight = 0;
    bool maximized = false;
    Window* owner = nullptr;
    bool quitOnClose = true;  // closing this window ends the app
  };

  explicit Window(const Options& options);
  virtual ~Window();

  HWND hwnd() const { return hwnd_; }
  void show();
  void close();  // same as the close button (asks onCloseRequest)
  void setTitle(const std::wstring& title);

  void setRoot(std::unique_ptr<Widget> root);
  Widget* root() const { return root_.get(); }

  float scale() const { return scale_; }
  Size clientSize() const { return size_; }
  void setClientSize(float w, float h);  // restores a maximized window first

  // ---- painting
  // Everything may have changed: repaint all widgets, including cached ones.
  void invalidate();
  // Draw a new frame; cached widgets are repainted only if they were invalidated themselves.
  void requestFrame();
  void animate() { requestFrame(); }
  void requestLayout();
  bool needsFrame() const;
  HANDLE frameWaitable() const { return waitable_; }
  void renderFrame();
  bool saveScreenshot(const std::wstring& pngPath);  // renders a frame and writes it as PNG
  // The optional local panel draws only this window, regardless of desktop occlusion.
  void setPanelSize(int width, int height, float scale = 1.f);  // 0,0 returns to the desktop
  bool inPanel() const { return panelWidth_ != 0; }
  bool panelFrame(std::vector<BYTE>& jpeg, bool force);
  // Return only the application's own Direct2D target as packed BGRA.
  bool panelPixels(const std::function<BYTE*(size_t)>& allocate, int& width, int& height, bool force);
  void cancelPointer() { cancelCapture(); }
  bool textFocused() const;
  Cursor currentCursor() const;

  // ---- focus and mouse
  Widget* focus() const { return focus_; }
  void setFocus(Widget* w);
  Widget* hoveredWidget() const { return hover_; }
  Point mousePos() const { return lastMouse_; }

  // ---- one popup at a time, drawn above everything. A click outside closes it, unless it is
  // modal (a dialog): then the rest of the window is dimmed and ignores the mouse.
  void openPopup(std::unique_ptr<Widget> popup, std::function<void()> closed = {}, bool modal = false);
  void closePopup();
  Widget* popup() const { return popup_.get(); }
  bool modalOpen() const { return popup_ && popupModal_; }

  // Messages in the WM_APP range posted to this window (for example from other threads).
  std::function<void(UINT msg, WPARAM wp, LPARAM lp)> onAppMessage;
  std::function<bool(const std::vector<std::wstring>&)> onDropFiles;

  // A short message at the bottom of the window.
  void toast(std::wstring text, double seconds = 2.5);

  // Keyboard shortcuts, asked before the focused widget unless a text field has focus.
  std::function<bool(const KeyEvent&)> onShortcut;
  // Close button or Alt+F4; return false to keep the window open.
  std::function<bool()> onCloseRequest;
  // Called while the native window is being destroyed. Do not delete the Window from here;
  // defer it (App::setTimer).
  std::function<void()> onClosed;

  // ---- test hooks: input as if it came from Windows (coordinates in DIP)
  // While locked, real mouse and keyboard input is ignored so it cannot disturb a test script.
  void lockRealInput(bool locked) { inputLocked_ = locked; }
  void injectMouse(UINT msg, Point p, float wheelNotches = 0, bool ctrl = false, bool shift = false);
  void injectKey(UINT vk, bool ctrl = false, bool shift = false, bool alt = false);
  void injectText(std::wstring_view text);
  void injectImeCommit(const std::wstring& text);
  void injectImeComposition(const std::wstring& text, int cursor);

  // ---- used by Widget
  void widgetGone(Widget* w);
  void widgetHidden(Widget* w);
  void deferDelete(std::unique_ptr<Widget> w);
  void imeCaretMoved();

 private:
  static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
  LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);

  void createDeviceResources();
  void createTarget();
  void resizeSwapChain();
  bool render(const std::wstring* shotPath, std::vector<BYTE>* jpeg = nullptr);
  bool capture(const std::wstring& path);
  bool captureJpeg(std::vector<BYTE>& bytes);
  void layoutIfNeeded();
  void refreshCaches(Widget* w);
  void dropCaches(Widget* w);

  Point toDip(LPARAM lp) const;
  Widget* hitTest(Point p) const;
  void setHover(Widget* w);
  void mouseMove(Point p, bool ctrl, bool shift);
  void mouseDown(Point p, int button, bool ctrl, bool shift, bool alt);
  void mouseUp(Point p, int button, bool ctrl, bool shift);
  void mouseWheel(Point p, float notches, bool horizontal, bool ctrl, bool shift);
  void cancelCapture();
  bool keyDown(const KeyEvent& e);
  void text(std::wstring_view s);
  void updateIme();
  void positionImeWindows();
  void emptyGraveyard();
  void hideTooltip();
  void paintOverlays(Canvas& c);
  bool contains(Widget* ancestor, Widget* w) const;

  HWND hwnd_ = nullptr;
  Options options_;
  void fitLayout(UINT width, UINT height);
  float scale_ = 1.f;
  Size size_;
  std::unique_ptr<Widget> root_;
  ComPtr<IDXGISwapChain2> swapChain_;
  HANDLE waitable_ = nullptr;
  ComPtr<ID2D1DeviceContext> dc_;
  ComPtr<ID2D1Bitmap1> target_;
  ComPtr<ID3D11Texture2D> readback_;
  int panelWidth_ = 0, panelHeight_ = 0;
  float panelScale_ = 1.f;
  CanvasCache cache_;

  bool dirty_ = true;
  unsigned generation_ = 1;  // bumped by invalidate(); cached widgets compare against it
  bool animRequested_ = false;
  bool layoutDirty_ = true;
  bool painting_ = false;
  bool destroying_ = false;
  int dispatchDepth_ = 0;

  Widget* hover_ = nullptr;
  Widget* focus_ = nullptr;
  Widget* capture_ = nullptr;
  bool trackingLeave_ = false;
  Point lastMouse_{-10000, -10000};
  double lastClickTime_ = 0;
  Point lastClickPos_;
  int clickCount_ = 0;
  wchar_t pendingHigh_ = 0;
  bool imeEnabled_ = true;
  bool inputLocked_ = false;

  std::unique_ptr<Widget> popup_;
  std::function<void()> popupClosed_;
  bool popupModal_ = false;
  std::vector<std::unique_ptr<Widget>> graveyard_;

  Widget* tipWidget_ = nullptr;
  bool tipShown_ = false;
  Point tipPos_;
  int tipTimer_ = 0;

  std::wstring toastText_;
  double toastUntil_ = 0;
};

// The UI-thread message loop with simple timers.
class App {
 public:
  static App& get();

  int run(const std::function<void()>& onWake = {});
  void quit(int code = 0);

  // Runs fn on the UI thread after `seconds` (repeating if asked). owner: timers of an owner can be
  // cancelled together (used when a window goes away). Returns an id for cancelTimer.
  int setTimer(double seconds, std::function<void()> fn, bool repeat = false, const void* owner = nullptr);
  void cancelTimer(int id);
  void cancelTimers(const void* owner);

  void addWindow(Window* w);
  void removeWindow(Window* w);

 private:
  struct Timer {
    int id;
    double due;
    double interval;
    bool repeat;
    const void* owner;
    std::function<void()> fn;
  };
  void runTimers();
  DWORD msUntilNextTimer() const;

  std::vector<Timer> timers_;
  std::vector<Window*> windows_;
  int nextTimer_ = 1;
};

}  // namespace ui
