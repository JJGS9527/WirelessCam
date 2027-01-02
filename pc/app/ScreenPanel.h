// One workspace for full-resolution capture and non-destructive camera editing.
// It owns its transport. No timeline edits occur until the user chooses "加入时间线".
#pragma once

#include "screen/Recorder.h"
#include "screen/Video.h"
#include "ui/Widget.h"

#include <atomic>
#include <filesystem>
#include <optional>

namespace media { class Thumbnails; class Player; struct MediaInfo; }

namespace app {
class Model;
class Editor;

class ScreenPanel final : public ui::Widget {
 public:
  ScreenPanel(Model& model, Editor& editor, media::Thumbnails& thumbs, const std::wstring& dataDir);
  ~ScreenPanel() override;
  void activate(bool active, bool docked);
  bool busy() const;
  bool recording() const { return starting_ || writing_; }
  bool editing() const { return editing_; }
  bool live() const { return !editing_ && live_.active; }
  // Allows an authenticated local client to verify its chosen target without
  // ever sending window titles, desktop coordinates or file paths over the API.
  int filteredWindow() const {
    return !editing_ && !filter_.empty() && sources_.size()==1 ? int(sources_[0].pid) : 0;
  }
  int chosenWindow() const { return !editing_ && source_>=0 ? int(request_.source.pid) : 0; }
  double zoom() const { return editing_ && take_ ? take_->at(pos_).z : live_.camera.z; }
  bool playing() const;
  bool canExport() const;
  double displayedTime() const { return displayed_; }
  screen::Size sourceSize() const;
  double time() const { return recording() ? live_.elapsed : pos_; }
  double duration() const { return take_ ? take_->duration : 0; }
  std::wstring status() const;
  bool closeRequest();
  bool save(bool notify = false);
  void resetLayout();
  void media();
  void inspector();
  void render(bool append);
  bool drop(const std::vector<std::wstring>& paths);
  bool shortcut(const ui::KeyEvent& e);
  std::function<void()> onOpen;
  std::function<void(const std::wstring&)> onAppend;

  void paint(ui::Canvas& c) override;
  ui::Cursor cursor() const override;
  bool onMouseDown(const ui::MouseEvent& e) override;
  void onMouseMove(const ui::MouseEvent& e) override;
  void onMouseUp(const ui::MouseEvent& e) override;
  void onMouseLeave() override;
  bool onWheel(const ui::MouseEvent& e) override;

 private:
  using Rect = ui::Rect;
  using Point = ui::Point;
  using Canvas = ui::Canvas;
  using Color = ui::Color;
  using Event = ui::MouseEvent;
  using Command = std::function<void()>;
  using Gesture = std::function<void(const Event&)>;
  using SetValue = std::function<void(double)>;
  using Choice = std::function<void(int)>;
  using Path = std::filesystem::path;

  struct Hit {
    Rect box;
    Command tap;
    Gesture begin, drag, end;
    ui::Cursor cursor = ui::Cursor::Hand;
    std::wstring hint;
  };
  struct Load {
    std::shared_ptr<screen::Take> take;
    std::shared_ptr<media::MediaInfo> info;
    std::wstring error;
    std::atomic<bool> done{false}, cancel{false};
  };
  struct Revision {
    screen::Edit edit;
    double pos;
    int lane;
  };
  struct Graph {
    Rect ruler, film, events, plot, wave;
    double start=0, span=1, maxZoom=2;
    bool pointer=false;
    Rect row(int lane) const;
    int laneAt(float y) const;
    Point handle(int lane, const screen::Curve& keys, int i, bool incoming) const;
    float x(double t) const;
    double time(float x) const;
    float y(int lane, double v) const;
    double value(int lane, float y) const;
  };
  void tick();
  void tell(const std::wstring& message);
  Path folder() const;
  void scan();
  void refreshSources();
  void filterWindows();
  void choose(int index);
  void changeKind(int index);
  void preview();
  void endPreview();
  void record();
  void startCapture();
  void stop();
  void finish();
  void affinity(bool on);
  void setEdit(bool value);
  void load(const std::wstring& path, std::shared_ptr<screen::Take> fresh = {});
  void loaded();
  void createPlayer();
  void demo();
  void play();
  void pause();
  void seek(double time, bool scrub = false);
  void fitTime();
  void revealTime();
  void step(int n);
  void beginEdit();
  void commit(bool cancel = false);
  void undo(bool redo);
  void change(const Command& action);
  void regenerate(bool local, bool reset = false);
  int selected() const;
  double limit(int lane) const;
  void keyValue(int lane, double value);
  void addKey();
  void delKey();
  void lockKey();
  void jump(int direction);
  void interpolation(screen::Ease ease);
  void keyTime(double seconds);
  void clearSelection();
  void graphMouse(const Event& e);
  void graphDrag(const Event& e);
  void graphUp(const Event& e);
  void graphZoom(double scale, float x);
  void previewDrag(const Event& e);
  void previewDown(const Event& e);
  void previewUp(const Event& e);
  void popup(Rect box, std::vector<std::wstring> names, int selected, Choice pick);
  void number(std::wstring title, double value, double low, double high, int decimals, SetValue set);
  void hit(Rect r, Command tap, std::wstring hint = {});
  void gesture(Rect r, Gesture begin, Gesture move, Gesture end, ui::Cursor cursor, std::wstring hint = {});
  const Hit* find(Point p) const;
  bool hot(Rect r) const;
  void button(Canvas& c, Rect r, std::wstring_view text, ui::Icon icon,
              Command tap, bool on = false, bool enabled = true, std::wstring hint = {});
  void field(Canvas& c, Rect r, std::wstring_view value, Command tap, bool enabled = true, bool arrow = true);
  void select(Canvas& c, Rect r, std::vector<std::wstring> items, int index, Choice change, bool enabled = true);
  void tabs(Canvas& c, Rect r, const std::vector<std::wstring>& names, int index,
            Choice pick, bool segmented = false, bool enabled = true);
  void toggle(Canvas& c, Rect r, std::wstring_view text, bool on, Command tap,
              bool enabled = true, Color color = ui::theme::accent);
  void slider(Canvas& c, Rect r, std::wstring label, double screen::Settings::* member,
              double min, double max, int decimals, std::wstring unit);
  void diamond(Canvas& c, Point p, float size, Color color, Color fill);
  void path(Canvas& c, const std::vector<Point>& vertices, Color color);
  void title(Canvas& c, Rect r, std::wstring_view text);
  void drawSetup(Canvas& c, Rect r);
  void drawSource(Canvas& c, Rect r);
  void drawAudio(Canvas& c, Rect r);
  void drawSettings(Canvas& c, Rect r, bool compact);
  void drawSourcesBar(Canvas& c, Rect r);
  void pickSource(Rect box);
  void drawCaptureBar(Canvas& c, Rect r);
  void drawTabs(Canvas& c, Rect r);
  void drawHistory(Canvas& c, Rect r, bool vertical);
  void drawThumb(Canvas& c, Rect r, const std::wstring& file, double seconds = 0, bool film = false);
  void drawView(Canvas& c, Rect r, bool map = false);
  void drawGuide(Canvas& c, Rect r, screen::Frame view);
  void drawTransport(Canvas& c, Rect r);
  void drawEditor(Canvas& c, Rect r);
  void drawInspector(Canvas& c, Rect r);
  void drawGraph(Canvas& c, Rect r);
  void drawGraphToolbar(Canvas& c, Rect r);
  void drawGraphFooter(Canvas& c, Rect r);
  void drawLanes(Canvas& c, Rect r);
  void drawKeyField(Canvas& c, Rect r, int lane);
  void drawTime(Canvas& c, Rect r);
  void drawEase(Canvas& c, Rect r);
  void drawOverlay(Canvas& c, Rect r);
  screen::Settings& settings();
  screen::Take draft() const;
  std::wstring outputText() const;
  void updateBitmap(Canvas& c);
  void clearBitmap();

  Model& model_;
  Editor& editor_;
  media::Thumbnails& thumbs_;
  bool active_=false, docked_=false, narrow_=false, editing_=false, original_=false;
  bool showSide_=true, showList_=true, settingsOpen_=false;
  int tab_=0, historyOffset_=0, sourceOffset_=0;
  screen::Request request_;
  std::wstring preferencesPath_;
  screen::Preferences savedPreferences_;
  int countdown_=3;
  screen::Kind kind_=screen::Kind::Window;
  std::vector<screen::Source> sources_;
  int source_=-1;
  std::wstring filter_;
  RECT regionStart_{};
  std::vector<std::wstring> history_;
  std::unique_ptr<screen::Recorder> rec_;
  screen::State live_;
  screen::LiveCamera framing_;
  std::wstring issue_;
  bool starting_=false, writing_=false, stopping_=false, hidden_=false;
  DWORD oldAffinity_=0;
  double deadline_=0;
  std::shared_ptr<Load> loading_;
  std::shared_ptr<screen::Render> job_;
  bool append_=false;
  std::thread worker_;
  std::shared_ptr<screen::Take> take_;
  std::shared_ptr<media::MediaInfo> info_;
  std::unique_ptr<media::Player> player_;
  std::atomic<bool> newFrame_{false};
  ui::ComPtr<ID2D1Bitmap1> bitmap_;
  ui::ComPtr<ID3D11Texture2D> texture_;
  std::shared_ptr<const screen::Preview> uploaded_;
  unsigned graphicsId_=0;
  double pos_=0, displayed_=0, lastTick_=0;
  bool demoPlaying_=false, wasPlaying_=false, dirty_=false;
  double saveAt_=0;
  std::vector<Revision> past_, future_;
  std::optional<Revision> before_;
  int lane_=screen::Zoom;
  bool snap_=true, pointerLanes_=false;
  double from_=0, span_=0, rangeA_=-1, rangeB_=-1;
  Graph graph_;
  enum class Drag { None, Scrub, Key, In, Out, Range, Pan, Frame, Area };
  Drag drag_=Drag::None;
  Point origin_{};
  double initialTime_=0, initialView_=0;
  screen::Frame initialFrame_;
  screen::Key initialKey_;
  int keyIndex_=-1;
  Rect sourceList_, historyList_, image_, imageArea_, graphArea_, settingsArea_, hitClip_;
  float settingsScroll_=0, settingsMax_=0;
  std::vector<Hit> hits_;
  std::optional<Hit> held_;
  Point mouse_{-1,-1};
  double hoverStart_=0;
};
}  // namespace app
