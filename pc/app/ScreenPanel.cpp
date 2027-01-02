#include "app/ScreenPanel.h"
#include "app/AppModel.h"
#include "app/Dialogs.h"
#include "app/Editor.h"
#include "media/MediaInfo.h"
#include "media/Player.h"
#include "ui/Window.h"

#include <shellapi.h>
#include <algorithm>
#include <cmath>

namespace app {
using namespace ui;
namespace fs = std::filesystem;

ScreenPanel::ScreenPanel(Model& model, Editor& editor, media::Thumbnails& thumbs, const std::wstring& dataDir)
    : model_(model), editor_(editor), thumbs_(thumbs) {
  clip=true;
  setVisible(false);
  if (!model_.demo && !dataDir.empty()) {
    preferencesPath_=(fs::path(dataDir)/L"screen-settings.json").wstring();
    savedPreferences_.load(preferencesPath_);
    request_.settings=savedPreferences_.settings;
    request_.fps=savedPreferences_.fps;
    request_.hevc=savedPreferences_.hevc;
    countdown_=savedPreferences_.countdown;
  }
}

ScreenPanel::~ScreenPanel() {
  App::get().cancelTimers(this);
  if (loading_) loading_->cancel=true;
  if (job_) job_->cancel=true;
  if (rec_) rec_->stop();
  if (worker_.joinable()) worker_.join();
  rec_.reset();
  player_.reset();
  if (dirty_ && take_ && !model_.demo) take_->save();
}

void ScreenPanel::activate(bool active, bool docked) {
  bool moved=docked_!=docked;
  docked_=docked;
  if (active==active_) {
    if (active && moved && rec_ && !recording() && kind_!=screen::Kind::Window) {
      endPreview();
      preview();
    }
    return;
  }
  active_=active;
  setVisible(active);
  if (!active) {
    pause();
    endPreview();
    player_.reset();
    clearBitmap();
    save();
    sources_.clear();
    source_=-1;
    held_.reset();
    App::get().cancelTimers(this);
    return;
  }
  if (editor_.playing()) editor_.pause();
  filter_.clear();
  if (model_.demo && !take_) demo();
  if (!editing_) refreshSources();
  else createPlayer();
  scan();
  lastTick_=nowSeconds();
  App::get().setTimer(1./60,[this]{tick();},true,this);
  invalidate();
}

bool ScreenPanel::busy() const { return recording() || job_ || loading_ || held_ || before_; }
bool ScreenPanel::playing() const { return demoPlaying_ || (player_ && player_->playing()); }
bool ScreenPanel::canExport() const {
  return editing_ && take_ && !busy() && !model_.demo && !editor_.exporting() && !editor_.importing();
}
std::wstring ScreenPanel::status() const {
  if (job_) return L"正在渲染";
  if (loading_) return L"读取录屏";
  if (stopping_) return L"保存录屏";
  if (writing_) return L"录屏中";
  if (starting_) return L"倒计时";
  if (model_.demo) return L"演示工程";
  if (editing_) return dirty_ ? L"待保存" : L"已保存";
  return live_.active ? L"已就绪" : L"录制准备";
}
void ScreenPanel::tell(const std::wstring& message) {
  if (window() && !message.empty()) window()->toast(message,3.5);
}
bool ScreenPanel::closeRequest() {
  if (recording()) {
    stop();
    tell(L"录屏正在停止并保存，请稍后再关闭。");
    return false;
  }
  if (job_) { tell(L"渲染中，请等候完成或先取消渲染。"); return false; }
  if (before_) return false;
  return save();
}

ScreenPanel::Path ScreenPanel::folder() const {
  return fs::path(model_.saveFolder)/L"屏幕录制";
}
void ScreenPanel::scan() {
  history_.clear();
  historyOffset_=0;
  if (model_.demo) {
    history_.push_back(L"海岸日记  ·  示例");
    return;
  }
  std::error_code ec;
  auto dir=folder();
  if (!fs::is_directory(dir,ec)) return;
  for (fs::directory_iterator i(dir,ec),end; !ec && i!=end; i.increment(ec)) {
    const Path& p=i->path();
    if (p.extension()!=L".mp4" || !i->is_regular_file(ec)) continue;
    std::error_code skip;
    if (fs::is_regular_file(screen::sidecar(p.wstring()),skip) ||
        fs::is_regular_file(screen::sidecar(p.wstring())+L".bak",skip))
      history_.push_back(p.wstring());
  }
  std::sort(history_.begin(),history_.end(),std::greater<>());
}
void ScreenPanel::resetLayout() {
  showList_=showSide_=true;
  original_=settingsOpen_=false;
  sourceOffset_=historyOffset_=tab_=0;
  settingsScroll_=0;
  fitTime();
  invalidate();
}
void ScreenPanel::media() {
  if (busy()) return;
  if (!narrow_) { showList_=!showList_; invalidate(); return; }
  if (history_.empty()) {
    scan();
    if (history_.empty() && !model_.demo && onOpen) return onOpen();
  }
  std::vector<std::wstring> names;
  int index=-1;
  for (auto& path:history_) {
    if (take_ && take_->path==path) index=int(names.size());
    names.push_back(Path(path).stem().wstring());
  }
  if (!model_.demo) names.emplace_back(L"＋   打开其他录屏…");
  popup({6,0,282,30},std::move(names),index,[this](int i){
    if (i>=0 && i<int(history_.size())) load(history_[i]);
    else if (onOpen) onOpen();
  });
}
void ScreenPanel::inspector() {
  if (busy()) return;
  if (editing_) {
    settingsOpen_=!settingsOpen_;
    showSide_=true;
    tab_=0;
    settingsScroll_=0;
  } else if (narrow_) {
    tab_=(tab_+1)%3;
    settingsScroll_=0;
  } else showSide_=!showSide_;
  invalidate();
}
void ScreenPanel::changeKind(int index) {
  if (busy() || index<0 || index>2 || int(kind_)==index) return;
  filter_.clear();
  kind_=static_cast<screen::Kind>(index);
  refreshSources();
}
void ScreenPanel::refreshSources() {
  if (recording()) return;
  endPreview();
  issue_.clear();
  source_=-1;
  sourceOffset_=0;
  request_.source={};
  sources_.clear();
  if (model_.demo) {
    screen::Source s;
    s.name=kind_==screen::Kind::Window ? L"海岸日记  ·  示例窗口" : L"显示器 1  ·  示例";
    s.kind=kind_;
    s.bounds=s.region={0,0,3840,2160};
    sources_.push_back(s);
    choose(0);
  } else {
    sources_=screen::sources(kind_);
    if (kind_==screen::Kind::Window && !filter_.empty())
      std::erase_if(sources_,[this](const auto& src){
        return FindNLSStringEx(LOCALE_NAME_USER_DEFAULT,FIND_FROMSTART|NORM_IGNORECASE,
          src.name.c_str(),-1,filter_.c_str(),-1,nullptr,nullptr,nullptr,0)<0;
      });
  }
  invalidate();
}
void ScreenPanel::filterWindows() {
  if (busy() || editing_ || model_.demo || kind_!=screen::Kind::Window) return;
  InputDialogOptions options;
  options.title=L"查找窗口";
  options.message=L"按标题筛选窗口，留空显示全部。筛选后点击窗口才能开始预览。";
  options.initial=filter_;
  options.placeholder=L"输入窗口名称";
  options.maxLength=118;
  showInputDialog(*window(),options,[this](const std::wstring& text,std::wstring&){
    filter_=text;
    refreshSources();
    if (sources_.empty()) tell(L"未找到相关窗口。按 Ctrl+F 更换关键词或清空筛选。");
    return true;
  });
}
void ScreenPanel::choose(int index) {
  if (recording() || index<0 || index>=int(sources_.size())) return;
  endPreview();
  source_=index;
  request_.source=sources_[index];
  issue_.clear();
  if (kind_==screen::Kind::Region) {
    auto& r=request_.source.region;
    LONG x=(r.right/8)&~1L, y=(r.bottom/8)&~1L;
    r={x,y,(r.right-x)&~1L,(r.bottom-y)&~1L};
  }
  if (!model_.demo) preview();
  invalidate();
}
void ScreenPanel::affinity(bool on) {
  if (!window() || on==hidden_) return;
  auto hwnd=window()->hwnd();
  if (on) {
    if (docked_ || kind_==screen::Kind::Window) return;
    if (GetWindowDisplayAffinity(hwnd,&oldAffinity_) &&
        SetWindowDisplayAffinity(hwnd,WDA_EXCLUDEFROMCAPTURE)) hidden_=true;
  } else {
    SetWindowDisplayAffinity(hwnd,oldAffinity_);
    hidden_=false;
  }
}
void ScreenPanel::preview() {
  framing_={};
  if (rec_ || recording() || source_<0 || model_.demo || editing_) return;
  auto r=request_;
  r.path.clear();
  r.system=r.mic=false;
  if (kind_==screen::Kind::Region) r.source.kind=screen::Kind::Display;
  affinity(true);
  r.suppressFeedback=!hidden_;
  rec_=std::make_unique<screen::Recorder>(std::move(r));
}
void ScreenPanel::endPreview() {
  if (writing_) return;
  rec_.reset();
  affinity(false);
  live_={};
  clearBitmap();
}
screen::Settings& ScreenPanel::settings() {
  return editing_ && take_ ? take_->edit.settings : request_.settings;
}
screen::Size ScreenPanel::sourceSize() const {
  if (editing_ && take_) return take_->source;
  if (live_.preview && (kind_!=screen::Kind::Region || writing_)) return live_.preview->original;
  return request_.source.size();
}
screen::Take ScreenPanel::draft() const {
  screen::Take temp;
  temp.source=sourceSize();
  temp.fps=request_.fps;
  temp.edit.settings=request_.settings;
  return temp;
}
std::wstring ScreenPanel::outputText() const {
  if (!editing_ && source_<0) return L"自动";
  auto o=editing_ && take_ ? take_->output() : draft().output();
  return fmt(L"%d × %d",o.w,o.h);
}
void ScreenPanel::record() {
  if (recording()) return stop();
  if (model_.demo) return tell(L"演示工程仅展示录屏界面，在本地或离线工程中可开始录制。");
  if (editing_ || busy() || model_.recording() || editor_.exporting()) return;
  if (source_<0 || !live_.active || !request_.source.current()) return tell(L"请选择可用的录制源并等待预览。");
  auto sz=sourceSize();
  if (sz.w<64 || sz.h<64) return tell(L"请框选至少 64 × 64 像素的区域。");
  if (!save()) return;
  issue_.clear();
  starting_=true;
  deadline_=nowSeconds()+countdown_;
  if (!countdown_) startCapture();
  invalidate();
}
void ScreenPanel::startCapture() {
  starting_=false;
  if (model_.recording() || editor_.exporting() || !request_.source.current() || !live_.active)
    return tell(L"录制源不可用或有其他任务正在进行，请重新选择。");
  auto request=request_;
  request.path=screen::uniqueVideo(folder().wstring(),false);
  if (request.path.empty()) return tell(L"无法创建录屏目录，请检查保存位置。");
  request.suppressFeedback=!hidden_;
  rec_.reset();
  live_={};
  clearBitmap();
  writing_=true;
  rec_=std::make_unique<screen::Recorder>(std::move(request));
  invalidate();
}
void ScreenPanel::stop() {
  starting_=false;
  if (rec_ && writing_) {
    stopping_=true;
    rec_->stop();
  }
  invalidate();
}
void ScreenPanel::finish() {
  auto saved=rec_->recorded;
  issue_=rec_->error;
  bool real=writing_;
  rec_.reset();
  affinity(false);
  live_={};
  writing_=stopping_=starting_=false;
  clearBitmap();
  if (!issue_.empty()) tell(issue_);
  if (saved) {
    held_.reset();
    scan();
    load(saved->path,saved);
  } else if (real && issue_.empty()) {
    tell(L"录屏已取消。");
    preview();
  } else if (!issue_.empty()) {
    source_=-1;
    request_.source={};
  }
  invalidate();
}

void ScreenPanel::demo() {
  auto t=std::make_shared<screen::Take>();
  auto events=std::make_shared<screen::Events>();
  t->source={3840,2160};
  t->fps=60;
  t->duration=20;
  t->path=L"海岸日记  ·  示例";
  t->edit.settings.halo=true;
  request_.settings=t->edit.settings;
  request_.fps=60;
  for (int j=0;j<4;++j) {
    double start=1.4+4.65*j;
    for (int n=0;n<=52;++n) {
      double p=n/52.;
      events->push_back({start+p*1.55,float(j%2?.77-.2*p:.27+.22*p),
                         float(j%2?.61-.17*p:.43+.14*p),
                         n==0 ? screen::Action::Left : screen::Action::Move});
    }
  }
  t->events=events;
  t->generate();
  take_=std::move(t);
  pos_=6.28;
  fitTime();
}
void ScreenPanel::setEdit(bool value) {
  if (busy() || value==editing_) return;
  if (value) {
    if (!take_) {
      scan();
      if (history_.empty()) return tell(L"请先录一段屏幕，或拖入带鼠标事件和曲线文件的录屏原片。");
      return load(history_.front());
    }
    endPreview();
    editing_=true;
    showSide_=true;
    settingsOpen_=false;
    createPlayer();
  } else {
    if (!save()) return;
    pause();
    player_.reset();
    clearBitmap();
    editing_=false;
    settingsOpen_=false;
    refreshSources();
  }
  tab_=0;
  settingsScroll_=0;
  invalidate();
}
bool ScreenPanel::drop(const std::vector<std::wstring>& paths) {
  if (paths.size()!=1 || busy() || model_.demo) return false;
  auto path=paths.front();
  if (path.ends_with(L".screen.json")) path.resize(path.size()-12);
  else if (path.ends_with(L".mouse")) path.resize(path.size()-6);
  auto curves=screen::sidecar(path);
  if (_wcsicmp(Path(path).extension().c_str(),L".mp4") ||
      (GetFileAttributesW(curves.c_str())==INVALID_FILE_ATTRIBUTES &&
       GetFileAttributesW((curves+L".bak").c_str())==INVALID_FILE_ATTRIBUTES)) {
    tell(L"请选择录屏原片，确保同目录下有同名 .screen.json 和 .mouse 文件。其他视频请从剪辑页导入。");
    return false;
  }
  load(path);
  return true;
}
void ScreenPanel::load(const std::wstring& path, std::shared_ptr<screen::Take> fresh) {
  if (busy() || !save()) return;
  if (model_.demo || (!fresh && take_ && take_->path==path)) return setEdit(true);
  endPreview();
  pause();
  loading_=std::make_shared<Load>();
  worker_=std::thread([job=loading_,path,fresh=std::move(fresh)]() mutable {
    try {
      bool existing=bool(fresh);
      if (!fresh) fresh=std::make_shared<screen::Take>();
      if (existing || fresh->load(path,job->error)) {
        auto info=std::make_shared<media::MediaInfo>(media::probe(path,true,&job->cancel));
        if (info->ok && info->width==fresh->source.w && info->height==fresh->source.h &&
            info->frameCount()==std::llround(fresh->duration*fresh->fps) &&
            std::abs(info->duration-fresh->duration)<1./fresh->fps) {
          job->take=std::move(fresh);
          job->info=std::move(info);
        } else job->error=L"录屏原片无法读取或与运镜工程不匹配。";
      }
    } catch (...) { job->error=L"读取录屏失败，原片与曲线文件未改动。"; }
    job->done=true;
  });
  invalidate();
}
void ScreenPanel::loaded() {
  worker_.join();
  auto result=std::move(loading_);
  if (!result->error.empty() && !result->cancel) tell(result->error);
  if (!result->take || result->cancel) {
    if (!editing_) preview();
    invalidate();
    return;
  }
  player_.reset();
  clearBitmap();
  take_=std::move(result->take);
  info_=std::move(result->info);
  auto found=std::find(history_.begin(),history_.end(),take_->path);
  if (found==history_.end()) history_.insert(history_.begin(),take_->path);
  historyOffset_=0;
  clearSelection();
  pos_=displayed_=0;
  settingsScroll_=0;
  lane_=screen::Zoom;
  original_=dirty_=settingsOpen_=pointerLanes_=false;
  showSide_=editing_=true;
  past_.clear();
  future_.clear();
  fitTime();
  createPlayer();
  invalidate();
}
void ScreenPanel::createPlayer() {
  if (player_ || !info_ || !take_ || !editing_) return;
  ComPtr<ID2D1Multithread> lock;
  Graphics::get().d2d()->QueryInterface(IID_PPV_ARGS(&lock));
  player_=std::make_unique<media::Player>(Graphics::get().d3d(),lock.Get(),[this]{ newFrame_=true; });
  media::PlayClip movie;
  movie.path=take_->path;
  movie.out=info_->duration;
  movie.frames={info_,&info_->frames};
  movie.keys={info_,&info_->keys};
  movie.sound=info_->pcAudio;
  movie.videoStart=double(info_->firstPts)*info_->tbNum/info_->tbDen;
  movie.firstPts=info_->firstPts;
  player_->setClips({std::move(movie)},pos_);
  player_->enableScrubCache(true,pos_);
}
void ScreenPanel::play() {
  if (!take_ || !editing_ || busy()) return;
  if (playing()) return pause();
  if (pos_>=take_->snap(duration())-.00001) seek(0);
  if (player_) player_->play(1);
  else if (model_.demo) demoPlaying_=true;
  lastTick_=nowSeconds();
  wasPlaying_=true;
  invalidate();
}
void ScreenPanel::pause() {
  if (player_ && player_->playing()) {
    player_->pause();
    pos_=take_->snap(player_->position());
  }
  demoPlaying_=wasPlaying_=false;
  invalidate();
}
void ScreenPanel::seek(double time, bool scrub) {
  if (!take_) return;
  if (playing()) pause();
  pos_=take_->snap(time);
  if (player_) player_->seek(pos_,scrub);
  revealTime();
  invalidate();
}
void ScreenPanel::fitTime() {
  from_=0;
  span_=duration();
  invalidate();
}
void ScreenPanel::revealTime() {
  if (span_<=0 || span_>duration()) fitTime();
  if (pos_<from_ || pos_>from_+span_) from_=std::clamp(pos_-.5*span_,0.,std::max(0.,duration()-span_));
}
void ScreenPanel::step(int n) {
  if (!take_) return;
  pause();
  seek(pos_+double(n)/take_->fps);
}

void ScreenPanel::render(bool append) {
  if (!canExport() || !save()) return;
  pause();
  auto path=screen::uniqueVideo((Path(take_->path).parent_path()/L"成片").wstring(),true);
  if (path.empty()) return tell(L"无法创建成片目录，请检查可用空间和写入权限。");
  append_=append;
  job_=std::make_shared<screen::Render>();
  worker_=std::thread([job=job_,take=*take_,path]{job->run(take,path);});
  invalidate();
}
bool ScreenPanel::save(bool notify) {
  if (model_.demo) { if (notify) tell(L"演示工程不会保存到磁盘。"); return true; }
  if (before_) return false;
  if (take_ && dirty_) {
    if (!take_->save()) {
      saveAt_=0;
      tell(L"曲线尚未保存，请检查原片目录的可用空间和写入权限，再按 Ctrl+S 重试。");
      return false;
    }
    dirty_=false;
    invalidate();
  }
  if (!preferencesPath_.empty()) {
    screen::Preferences prefs{request_.settings,request_.fps,request_.hevc,countdown_};
    if (prefs!=savedPreferences_) {
      if (prefs.save(preferencesPath_)) savedPreferences_=prefs;
      else {
        tell(L"无法保存录制偏好，当前设置仍可使用。");
        return true;
      }
    }
  }
  if (notify) tell(editing_ ? L"录屏曲线已保存，原片未改动。" : L"已保存录制参数，音频开关只在本次会话中有效。");
  return true;
}
void ScreenPanel::tick() {
  if (!active_) return;
  double now=nowSeconds(), delta=now-lastTick_;
  lastTick_=now;
  if (dirty_ && !before_ && saveAt_>0 && now>=saveAt_) save();
  if (job_) {
    if (job_->done) {
      worker_.join();
      auto result=std::move(job_);
      if (!result->result.empty()) {
        if (append_ && onAppend) onAppend(result->result);
        else {
          tell(L"成片已导出至原片旁的「成片」文件夹。");
          auto dir=Path(result->result).parent_path();
          ShellExecuteW(window()->hwnd(),L"open",dir.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
        }
      } else if (!result->error.empty()) tell(result->error);
      else tell(L"已取消渲染。");
    }
    invalidate();
    return;
  }
  if (loading_) {
    if (loading_->done) loaded();
    return;
  }
  if (rec_) {
    if (rec_->finished()) return finish();
    auto state=rec_->snapshot();
    if (!writing_ && state.active && kind_!=screen::Kind::Region) {
      state.camera=framing_.preview(draft(),state.pointer,std::max(0.,delta));
      if (std::abs(state.camera.x-live_.camera.x)+std::abs(state.camera.y-live_.camera.y)>1e-6)
        invalidate();
    }
    if (state.preview!=live_.preview || state.elapsed!=live_.elapsed ||
        state.pointer.action!=live_.pointer.action || state.pointer.x!=live_.pointer.x ||
        state.pointer.y!=live_.pointer.y) invalidate();
    live_=std::move(state);
  }
  if (starting_) {
    if (now>=deadline_) startCapture();
    invalidate();
  }
  if (newFrame_.exchange(false)) invalidate();
  if (editing_ && take_ && wasPlaying_) {
    pos_=player_ ? player_->position() : pos_+delta;
    if (!playing() || pos_>=duration()) {
      pause();
      seek(take_->snap(duration()));
    }
    revealTime();
    invalidate();
  }
  if (model_.demo && !editing_) invalidate();
  if (hoverStart_>0 && now-hoverStart_>.68) {
    hoverStart_=-1;
    invalidate();
  }
}

bool ScreenPanel::shortcut(const KeyEvent& e) {
  if (e.vk==VK_ESCAPE) {
    if (job_) job_->cancel=true;
    else if (loading_) loading_->cancel=true;
    else if (recording()) stop();
    else if (held_) {
      Event mouse;
      mouse.cancelled=true;
      mouse.pos=mouse_;
      onMouseUp(mouse);
    } else if (playing()) pause();
    else if (settingsOpen_) { settingsOpen_=false; invalidate(); }
    else { clearSelection(); invalidate(); }
    return true;
  }
  if (e.vk==VK_F9 && !e.repeat && !e.ctrl && recording()) { stop(); return true; }
  if (busy()) return true;
  if (e.ctrl) {
    if (e.vk=='F' && !editing_ && !e.repeat) filterWindows();
    else if (e.vk=='O' && !e.repeat && !model_.demo && onOpen) onOpen();
    else if (e.vk=='S') { if (!e.repeat) save(true); }
    else if (e.vk=='E') { if (!e.repeat) render(false); }
    else if (editing_ && (e.vk=='Z' || e.vk=='Y')) undo(e.shift || e.vk=='Y');
    return true;
  }
  if (e.vk==VK_F9 && !editing_ && !e.repeat) record();
  if (!editing_ || !take_) return true;
  switch (e.vk) {
    case VK_SPACE: if (!e.repeat) play(); break;
    case VK_LEFT: step(e.shift ? -10 : -1); break;
    case VK_RIGHT: step(e.shift ? 10 : 1); break;
    case VK_UP: jump(-1); break;
    case VK_DOWN: jump(1); break;
    case VK_HOME: seek(0); break;
    case VK_END: seek(duration()); break;
    case VK_DELETE: case VK_BACK: delKey(); break;
    case 'K': if (!e.repeat) addKey(); break;
    case 'L': if (!e.repeat) lockKey(); break;
    case 'N': if (!e.repeat) snap_=!snap_; break;
    case 'I': rangeA_=pos_; break;
    case 'O': rangeB_=pos_; break;
    case 'R': if (!e.repeat) regenerate(true); break;
    case 'F': fitTime(); break;
    case '0': original_=!original_; break;
    case VK_ADD: case VK_OEM_PLUS: graphZoom(1.4,graph_.x(pos_)); break;
    case VK_SUBTRACT: case VK_OEM_MINUS: graphZoom(.7,graph_.x(pos_)); break;
  }
  invalidate();
  return true;
}
}  // namespace app
