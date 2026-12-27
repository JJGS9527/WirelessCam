#include "ui/TextEdit.h"

#include "ui/Window.h"

#include <windows.h>

namespace ui {

namespace {

enum CharClass { kSpace, kBreak, kPunct, kWord, kHan, kOther };

CharClass classOf(wchar_t c) {
  if (c == L'\n') return kBreak;
  if (c == L' ' || c == L'\t' || c == 0x3000) return kSpace;
  if ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'_') return kWord;
  if (c < 0x80) return kPunct;
  if ((c >= 0x3000 && c <= 0x303f) || (c >= 0xff00 && c <= 0xff0f) || (c >= 0xff1a && c <= 0xff20) ||
      (c >= 0x2000 && c <= 0x206f)) {
    return kPunct;
  }
  if ((c >= 0x4e00 && c <= 0x9fff) || (c >= 0x3400 && c <= 0x4dbf) || (c >= 0xf900 && c <= 0xfaff)) return kHan;
  return kOther;
}

std::wstring cleanPasted(std::wstring_view in) {
  std::wstring out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    wchar_t c = in[i];
    if (c == L'\r') {
      out.push_back(L'\n');
      if (i + 1 < in.size() && in[i + 1] == L'\n') ++i;
    } else if (c == L'\t') {
      out += L"    ";
    } else if (c == L'\n' || c >= 0x20) {
      if (c != 0x7f) out.push_back(c);
    }
  }
  return out;
}

}  // namespace

TextEdit::TextEdit() = default;

TextEdit::~TextEdit() { App::get().cancelTimers(this); }

void TextEdit::setText(std::wstring text) {
  text_ = cleanPasted(text);
  caret_ = anchor_ = 0;
  comp_.clear();
  compCursor_ = 0;
  undo_.clear();
  redo_.clear();
  lastEdit_ = Edit::None;
  scroll_ = 0;
  preferredX_ = -1;
  layoutChanged();
}

void TextEdit::selectAll() {
  anchor_ = 0;
  caret_ = text_.size();
  invalidate();
}

void TextEdit::setCaretPos(size_t pos) { setCaret(std::min(pos, text_.size()), false); }

Rect TextEdit::textArea() const {
  Rect a = bounds_.inset(pad);
  if (!multiline) {
    float lh = font.size * lineSpacing;
    return {a.x, bounds_.cy() - lh * 0.5f, a.w, lh};
  }
  a.w = std::max(0.f, a.w - 6);  // room for the scroll bar
  return a;
}

void TextEdit::layoutChanged() {
  layoutDirty_ = true;
  invalidate();
}

void TextEdit::ensureLayout() const {
  Rect a = textArea();
  if (!layoutDirty_ && layout_ && layoutWidth_ == a.w) return;
  std::wstring shown = comp_.empty() ? text_ : text_.substr(0, caret_) + comp_ + text_.substr(caret_);
  layout_ = Graphics::get().newLayout(shown, font, a.w, 100000.f, multiline);
  float lh = font.size * lineSpacing;
  layout_->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lh, Graphics::get().baselineFor(font.size, lh));
  if (!comp_.empty()) {
    layout_->SetUnderline(TRUE, {static_cast<UINT32>(caret_), static_cast<UINT32>(comp_.size())});
  }
  layoutDirty_ = false;
  layoutWidth_ = a.w;
}

void TextEdit::layout() {
  layoutDirty_ = true;
  clampScroll();
}

float TextEdit::contentHeight() const {
  ensureLayout();
  DWRITE_TEXT_METRICS m{};
  layout_->GetMetrics(&m);
  return std::max(m.height, lineHeight());
}

void TextEdit::clampScroll() {
  float maxScroll = std::max(0.f, contentHeight() - textArea().h);
  scroll_ = clampf(scroll_, 0, maxScroll);
}

Point TextEdit::caretPoint(size_t displayPos, float* height) const {
  ensureLayout();
  FLOAT x = 0, y = 0;
  DWRITE_HIT_TEST_METRICS m{};
  layout_->HitTestTextPosition(static_cast<UINT32>(displayPos), FALSE, &x, &y, &m);
  if (height) *height = m.height > 0 ? m.height : lineHeight();
  return {x, y};
}

void TextEdit::scrollToCaret() {
  float h = 0;
  Point p = caretPoint(displayCaret(), &h);
  Rect a = textArea();
  if (p.y < scroll_) scroll_ = p.y;
  if (p.y + h > scroll_ + a.h) scroll_ = p.y + h - a.h;
  clampScroll();
}

size_t TextEdit::hit(Point p) const {
  ensureLayout();
  Rect a = textArea();
  BOOL trailing = FALSE, inside = FALSE;
  DWRITE_HIT_TEST_METRICS m{};
  layout_->HitTestPoint(p.x - a.x, p.y - a.y + scroll_, &trailing, &inside, &m);
  size_t pos = m.textPosition;
  if (trailing && !(pos < text_.size() && text_[pos] == L'\n')) pos += m.length;
  return std::min(pos, text_.size());
}

Rect TextEdit::caretRect() const {
  float h = 0;
  Point p = caretPoint(displayCaret(), &h);
  Rect a = textArea();
  return {a.x + p.x, a.y + p.y - scroll_, 2, h};
}

// ---- character, word and line positions

size_t TextEdit::prevChar(size_t i) const {
  if (i == 0) return 0;
  --i;
  if (i > 0 && IS_LOW_SURROGATE(text_[i]) && IS_HIGH_SURROGATE(text_[i - 1])) --i;
  return i;
}

size_t TextEdit::nextChar(size_t i) const {
  if (i >= text_.size()) return text_.size();
  ++i;
  if (i < text_.size() && IS_LOW_SURROGATE(text_[i]) && IS_HIGH_SURROGATE(text_[i - 1])) ++i;
  return i;
}

size_t TextEdit::nextWord(size_t i) const {
  size_t n = text_.size();
  if (i >= n) return n;
  CharClass c = classOf(text_[i]);
  if (c == kBreak) return i + 1;
  while (i < n && classOf(text_[i]) == c) ++i;
  while (i < n && classOf(text_[i]) == kSpace) ++i;
  return i;
}

size_t TextEdit::prevWord(size_t i) const {
  if (i == 0) return 0;
  while (i > 0 && classOf(text_[i - 1]) == kSpace) --i;
  if (i == 0) return 0;
  CharClass c = classOf(text_[i - 1]);
  if (c == kBreak) return i - 1;
  while (i > 0 && classOf(text_[i - 1]) == c) --i;
  return i;
}

size_t TextEdit::wordStart(size_t i) const {
  if (text_.empty()) return 0;
  size_t at = i < text_.size() ? i : i - 1;
  CharClass c = classOf(text_[at]);
  if (c == kBreak) return at;
  while (at > 0 && classOf(text_[at - 1]) == c) --at;
  return at;
}

size_t TextEdit::wordEnd(size_t i) const {
  if (text_.empty()) return 0;
  size_t at = i < text_.size() ? i : i - 1;
  CharClass c = classOf(text_[at]);
  if (c == kBreak) return at;
  while (at < text_.size() && classOf(text_[at]) == c) ++at;
  return at;
}

size_t TextEdit::lineStart(size_t i) const {
  ensureLayout();
  UINT32 count = 0;
  layout_->GetLineMetrics(nullptr, 0, &count);
  std::vector<DWRITE_LINE_METRICS> lines(count);
  layout_->GetLineMetrics(lines.data(), count, &count);
  size_t start = 0;
  for (const auto& l : lines) {
    if (i < start + l.length || &l == &lines.back()) return start;
    start += l.length;
  }
  return 0;
}

size_t TextEdit::lineEnd(size_t i) const {
  ensureLayout();
  UINT32 count = 0;
  layout_->GetLineMetrics(nullptr, 0, &count);
  std::vector<DWRITE_LINE_METRICS> lines(count);
  layout_->GetLineMetrics(lines.data(), count, &count);
  size_t start = 0;
  for (const auto& l : lines) {
    if (i < start + l.length || &l == &lines.back()) {
      size_t end = start + l.length - l.newlineLength;
      if (l.newlineLength == 0 && &l != &lines.back() && l.trailingWhitespaceLength > 0) {
        end -= l.trailingWhitespaceLength;
      }
      return std::min(end, text_.size());
    }
    start += l.length;
  }
  return text_.size();
}

size_t TextEdit::verticalMove(size_t i, int lines) const {
  float h = 0;
  Point p = caretPoint(i, &h);
  float x = preferredX_ >= 0 ? preferredX_ : p.x;
  float y = p.y + h * 0.5f + static_cast<float>(lines) * lineHeight();
  if (y < 0) return 0;
  if (y > contentHeight()) return text_.size();
  Rect a = textArea();
  return hit({a.x + x, a.y + y - scroll_});
}

// ---- editing

void TextEdit::pushUndo(Edit kind) {
  double now = nowSeconds();
  bool merge = (kind == Edit::Typing || kind == Edit::Deleting) && kind == lastEdit_ && now - lastEditTime_ < 1.0;
  if (!merge) {
    undo_.push_back({text_, caret_, anchor_});
    if (undo_.size() > 300) undo_.erase(undo_.begin());
  }
  redo_.clear();
  lastEdit_ = kind;
  lastEditTime_ = now;
}

void TextEdit::changed() {
  scrollToCaret();
  restartBlink();
  invalidate();
  if (Window* w = window()) w->imeCaretMoved();
  if (onChange) onChange();
}

void TextEdit::replaceSelection(std::wstring_view input, Edit kind) {
  std::wstring s;
  for (wchar_t c : input) {
    if (!multiline && c == L'\n') c = L' ';
    if (allowChar && c != L'\n' && !allowChar(c)) continue;
    s.push_back(c);
  }
  if (maxLength > 0) {
    size_t room = maxLength - std::min(maxLength, text_.size() - (selEnd() - selStart()));
    if (s.size() > room) s.resize(room);
  }
  if (s.empty() && !hasSelection()) return;
  pushUndo(kind);
  size_t start = selStart();
  text_.replace(start, selEnd() - start, s);
  caret_ = anchor_ = start + s.size();
  preferredX_ = -1;
  layoutChanged();
  changed();
}

void TextEdit::setCaret(size_t pos, bool extend, bool keepColumn) {
  caret_ = std::min(pos, text_.size());
  if (!extend) anchor_ = caret_;
  if (!keepColumn) preferredX_ = -1;
  lastEdit_ = Edit::None;
  scrollToCaret();
  restartBlink();
  invalidate();
  if (Window* w = window()) w->imeCaretMoved();
}

void TextEdit::undo() {
  if (undo_.empty()) return;
  redo_.push_back({text_, caret_, anchor_});
  UndoState s = std::move(undo_.back());
  undo_.pop_back();
  text_ = std::move(s.text);
  caret_ = std::min(s.caret, text_.size());
  anchor_ = std::min(s.anchor, text_.size());
  lastEdit_ = Edit::None;
  layoutChanged();
  changed();
}

void TextEdit::redo() {
  if (redo_.empty()) return;
  undo_.push_back({text_, caret_, anchor_});
  UndoState s = std::move(redo_.back());
  redo_.pop_back();
  text_ = std::move(s.text);
  caret_ = std::min(s.caret, text_.size());
  anchor_ = std::min(s.anchor, text_.size());
  lastEdit_ = Edit::None;
  layoutChanged();
  changed();
}

void TextEdit::copy() const {
  if (!hasSelection() || !window()) return;
  std::wstring s;
  for (size_t i = selStart(); i < selEnd(); ++i) {
    if (text_[i] == L'\n') s += L'\r';
    s += text_[i];
  }
  if (!OpenClipboard(window()->hwnd())) return;
  EmptyClipboard();
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
  if (mem) {
    auto* p = static_cast<wchar_t*>(GlobalLock(mem));
    memcpy(p, s.c_str(), (s.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
  }
  CloseClipboard();
}

void TextEdit::cut() {
  if (!hasSelection()) return;
  copy();
  replaceSelection(L"", Edit::Other);
}

void TextEdit::paste() {
  if (!window() || !OpenClipboard(window()->hwnd())) return;
  std::wstring s;
  if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
    if (auto* p = static_cast<const wchar_t*>(GlobalLock(h))) {
      s = p;
      GlobalUnlock(h);
    }
  }
  CloseClipboard();
  s = cleanPasted(s);
  if (!s.empty()) replaceSelection(s, Edit::Other);
}

bool TextEdit::onText(std::wstring_view s) {
  std::wstring clean;
  for (wchar_t c : s) {
    if (c >= 0x20 && c != 0x7f) clean.push_back(c);
  }
  if (!clean.empty()) replaceSelection(clean, Edit::Typing);
  return true;
}

bool TextEdit::onKeyDown(const KeyEvent& e) {
  if (!comp_.empty()) return true;  // the IME owns the keys while composing
  const bool shift = e.shift, ctrl = e.ctrl;
  switch (e.vk) {
    case VK_LEFT:
      if (hasSelection() && !shift) {
        setCaret(selStart(), false);
      } else {
        setCaret(ctrl ? prevWord(caret_) : prevChar(caret_), shift);
      }
      return true;
    case VK_RIGHT:
      if (hasSelection() && !shift) {
        setCaret(selEnd(), false);
      } else {
        setCaret(ctrl ? nextWord(caret_) : nextChar(caret_), shift);
      }
      return true;
    case VK_UP:
    case VK_DOWN:
    case VK_PRIOR:
    case VK_NEXT: {
      if (!multiline) return false;
      if (preferredX_ < 0) preferredX_ = caretPoint(caret_, nullptr).x;
      int page = std::max(1, static_cast<int>(textArea().h / lineHeight()) - 1);
      int lines = e.vk == VK_UP ? -1 : e.vk == VK_DOWN ? 1 : e.vk == VK_PRIOR ? -page : page;
      setCaret(verticalMove(caret_, lines), shift, true);
      return true;
    }
    case VK_HOME:
      setCaret(ctrl ? 0 : lineStart(caret_), shift);
      return true;
    case VK_END:
      setCaret(ctrl ? text_.size() : lineEnd(caret_), shift);
      return true;
    case VK_BACK:
      if (!hasSelection()) {
        if (caret_ == 0) return true;
        anchor_ = ctrl ? prevWord(caret_) : prevChar(caret_);
      }
      replaceSelection(L"", Edit::Deleting);
      return true;
    case VK_DELETE:
      if (!hasSelection()) {
        if (caret_ >= text_.size()) return true;
        anchor_ = ctrl ? nextWord(caret_) : nextChar(caret_);
      }
      replaceSelection(L"", Edit::Deleting);
      return true;
    case VK_RETURN:
      if (multiline) {
        replaceSelection(L"\n", Edit::Other);
      } else if (onSubmit) {
        auto cb = onSubmit;
        cb();
      }
      return true;
    default:
      break;
  }
  if (ctrl) {
    switch (e.vk) {
      case 'A': selectAll(); return true;
      case 'C': copy(); return true;
      case 'X': cut(); return true;
      case 'V': paste(); return true;
      case 'Z':
        if (shift) {
          redo();
        } else {
          undo();
        }
        return true;
      case 'Y': redo(); return true;
      default: break;
    }
  }
  return false;
}

void TextEdit::imeComposition(const std::wstring& text, int cursor) {
  if (text.empty() && comp_.empty()) return;
  if (comp_.empty() && hasSelection()) replaceSelection(L"", Edit::Other);
  comp_ = text;
  compCursor_ = std::clamp(cursor, 0, static_cast<int>(comp_.size()));
  layoutChanged();
  scrollToCaret();
  restartBlink();
  if (Window* w = window()) w->imeCaretMoved();
}

void TextEdit::imeCommit(const std::wstring& text) {
  if (!comp_.empty()) {
    comp_.clear();
    compCursor_ = 0;
    layoutChanged();
  }
  onText(text);
}

// ---- mouse

bool TextEdit::onMouseDown(const MouseEvent& e) {
  if (e.button != 0) return false;
  if (!comp_.empty()) return true;
  size_t pos = hit(e.pos);
  dragClicks_ = e.clicks;
  if (e.clicks == 2) {
    dragFrom_ = wordStart(pos);
    dragTo_ = wordEnd(pos);
  } else if (e.clicks >= 3) {
    size_t s = pos, end = pos;
    while (s > 0 && text_[s - 1] != L'\n') --s;
    while (end < text_.size() && text_[end] != L'\n') ++end;
    dragFrom_ = s;
    dragTo_ = end;
  }
  if (e.clicks >= 2) {
    anchor_ = dragFrom_;
    caret_ = dragTo_;
    lastEdit_ = Edit::None;
    preferredX_ = -1;
    scrollToCaret();
    restartBlink();
    invalidate();
  } else {
    setCaret(pos, e.shift);
  }
  selecting_ = true;
  return true;
}

void TextEdit::onMouseMove(const MouseEvent& e) {
  if (!selecting_) return;
  Rect a = textArea();
  if (e.pos.y < a.y) scroll_ -= std::min(lineHeight(), a.y - e.pos.y);
  if (e.pos.y > a.b()) scroll_ += std::min(lineHeight(), e.pos.y - a.b());
  clampScroll();
  size_t pos = hit(e.pos);
  if (dragClicks_ >= 2) {
    if (pos < dragFrom_) {
      anchor_ = dragTo_;
      caret_ = dragClicks_ == 2 ? wordStart(pos) : lineStart(pos);
    } else {
      anchor_ = dragFrom_;
      caret_ = std::max(dragTo_, dragClicks_ == 2 ? wordEnd(pos) : pos);
    }
  } else {
    caret_ = pos;
  }
  restartBlink();
  invalidate();
  if (Window* w = window()) w->imeCaretMoved();
}

void TextEdit::onMouseUp(const MouseEvent&) { selecting_ = false; }

bool TextEdit::onWheel(const MouseEvent& e) {
  if (e.horizontal || contentHeight() <= textArea().h) return false;
  scroll_ -= e.wheel * lineHeight() * 3;
  clampScroll();
  invalidate();
  if (Window* w = window()) w->imeCaretMoved();
  return true;
}

void TextEdit::onFocus(bool focused) {
  if (focused) {
    restartBlink();
  } else {
    stopBlink();
    if (!comp_.empty()) {
      comp_.clear();
      compCursor_ = 0;
      layoutChanged();
    }
  }
  invalidate();
}

void TextEdit::restartBlink() {
  caretOn_ = true;
  if (blinkTimer_) App::get().cancelTimer(blinkTimer_);
  blinkTimer_ = 0;
  if (!focused()) return;
  blinkTimer_ = App::get().setTimer(
      0.53,
      [this] {
        caretOn_ = !caretOn_;
        invalidate();
      },
      true, this);
}

void TextEdit::stopBlink() {
  if (blinkTimer_) App::get().cancelTimer(blinkTimer_);
  blinkTimer_ = 0;
  caretOn_ = false;
}

// ---- painting

void TextEdit::paint(Canvas& c) {
  ensureLayout();
  clampScroll();
  Rect a = textArea();
  c.fillRound(bounds_, theme::radius, background);
  c.strokeRound(bounds_, theme::radius, focused() ? theme::accent.withAlpha(0.85f) : theme::line);
  c.pushClip(bounds_.inset(1));
  float ox = a.x, oy = a.y - scroll_;
  if (hasSelection()) {
    UINT32 count = 0;
    auto start = static_cast<UINT32>(selStart()), len = static_cast<UINT32>(selEnd() - selStart());
    layout_->HitTestTextRange(start, len, 0, 0, nullptr, 0, &count);
    std::vector<DWRITE_HIT_TEST_METRICS> rects(count);
    if (count > 0 && SUCCEEDED(layout_->HitTestTextRange(start, len, 0, 0, rects.data(), count, &count))) {
      for (const auto& m : rects) {
        c.fillRect({ox + m.left, oy + m.top, std::max(m.width, 4.f), m.height},
                   focused() ? theme::selection : theme::selection.fade(0.5f));
      }
    }
  }
  if (text_.empty() && comp_.empty() && !placeholder.empty()) {
    c.text(placeholder, {a.x, a.y, a.w, lineHeight()}, font, theme::dim);
  }
  c.layout(layout_.Get(), {ox, oy}, theme::text);
  if (focused() && caretOn_) {
    float h = 0;
    Point p = caretPoint(displayCaret(), &h);
    c.fillRect({c.snap(ox + p.x), oy + p.y, 1.5f, h}, kWhite);
  }
  c.popClip();
  float ch = contentHeight();
  if (ch > a.h) {
    float viewH = bounds_.h - 4;
    float th = std::max(24.f, viewH * a.h / ch);
    float ty = bounds_.y + 2 + (viewH - th) * (scroll_ / (ch - a.h));
    c.fillRound({bounds_.r() - 7, ty, 4, th}, 2, Color::rgb(0xffffff, 0.18f));
  }
}

}  // namespace ui
