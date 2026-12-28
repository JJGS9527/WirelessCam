#include "app/PromptLayout.h"

#include <winrt/Windows.Data.Text.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <cmath>
#include <vector>

namespace app {
namespace {

bool in(wchar_t c, std::wstring_view set) { return set.find(c) != set.npos; }
bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool letter(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }
bool word(wchar_t c) { return digit(c) || letter(c) || c == L'_'; }
bool space(wchar_t c) { return in(c, L" \t\u3000"); }
bool closer(wchar_t c) { return in(c, L"”’」』】》〉）〕］｝\"')]}"); }
bool stop(wchar_t c) { return in(c, L"。！？!?…．."); }
bool pauseMark(wchar_t c) { return in(c, L"，、；：,;:—"); }
bool connector(wchar_t c) { return in(c, L".,:/-+×@"); }

// A period inside a number, address or abbreviation is not a cue to start a new line.
bool sentenceEnd(std::wstring_view text, size_t i) {
  const auto c = text[i];
  if (!stop(c)) return false;
  if (c != L'.' && c != L'．') return true;
  const wchar_t prev = i ? text[i - 1] : 0, next = i + 1 < text.size() ? text[i + 1] : 0;
  if ((word(prev) && word(next)) || (!word(prev) && digit(next))) return false;
  if (letter(prev)) {
    const auto prefix = text.substr(0, i);
    for (std::wstring_view abbr : {L"Mr", L"Mrs", L"Dr", L"Ms", L"Prof", L"e.g", L"i.e"}) {
      if (prefix.ends_with(abbr) &&
          (prefix.size() == abbr.size() || !letter(prefix[prefix.size() - abbr.size() - 1]))) return false;
    }
    if (i >= 3 && text[i - 2] == L'.' && letter(text[i - 3])) return false;
  }
  return true;
}

// Keep closing quotes, repeated punctuation and the space between sentences on the preceding line.
size_t sentenceLimit(std::wstring_view text, size_t start) {
  for (size_t i = start; i < text.size(); ++i) {
    if (!sentenceEnd(text, i)) continue;
    ++i;
    while (i < text.size() && (stop(text[i]) || closer(text[i]) || pauseMark(text[i]))) ++i;
    while (i < text.size() && space(text[i])) ++i;
    return i;
  }
  return text.size();
}

bool safeBreak(std::wstring_view text, size_t i) {
  const wchar_t a = text[i - 1], b = text[i];
  if (space(b) || stop(b) || closer(b) || pauseMark(b) || in(a, L"“‘「『【《〈（〔［｛([{")) return false;
  if (word(a) && word(b)) return false;
  if (word(a) && connector(b) && i + 1 < text.size() && word(text[i + 1])) return false;
  if (connector(a) && i > 1 && word(text[i - 2]) && word(b)) return false;
  return true;
}

struct Boundary {
  size_t offset;
  double x;
  bool canWrap;
};

// Use measured advances, not a character count. Prefer a spoken pause, then a balanced split
// to avoid leaving a single glyph on the last line of a long sentence.
size_t wrapLine(std::wstring_view text, const std::vector<Boundary>& edges,
                size_t first, size_t end, float width, std::span<const uint8_t> insideWord) {
  const double remaining = edges[end].x - edges[first].x;
  if (remaining <= width) return end;
  const double target = remaining / std::ceil(remaining / width);
  size_t best = first;
  double bestCost = 100;
  for (size_t i = first + 1; i < end; ++i) {
    const double used = edges[i].x - edges[first].x;
    if (used > width && i > first + 1) break;
    const auto pos = edges[i].offset;
    size_t tail = pos;
    while (tail > edges[first].offset && space(text[tail - 1])) --tail;
    const bool pause = tail && pauseMark(text[tail - 1]);
    double cost = std::abs(used - target) / width;
    if (pause) cost -= 0.38;
    if (pos < insideWord.size() && insideWord[pos]) cost += 0.8;
    if (in(text[pos], L"的了着过吗吧呢啊呀嘛") || in(text[pos - 1], L"把被和与或能在让将")) cost += 0.14;
    if (pos > 1 && text[pos - 1] == L'一' && text[pos - 2] == text[pos]) cost += 0.8;
    if (used < width * 0.30 || remaining - used < width * 0.25) cost += 0.6;
    if (!edges[i].canWrap && !pause) cost += 2;
    if (!safeBreak(text, pos)) cost += 5;
    if (cost < bestCost) {
      best = i;
      bestCost = cost;
    }
  }
  return best > first ? best : first + 1;
}

}  // namespace

std::vector<std::vector<uint8_t>> promptWords(const std::vector<std::wstring>& paragraphs) {
  std::vector<std::vector<uint8_t>> interiors(paragraphs.size());
  try {
    // The built-in Windows word breaker works offline. On systems without the Chinese
    // language resources, DirectWrite and the punctuation rules still work on their own.
    winrt::Windows::Data::Text::WordsSegmenter segmenter(L"zh-Hans");
    for (size_t i = 0; i < paragraphs.size(); ++i) {
      const auto& text = paragraphs[i];
      auto& marks = interiors[i];
      marks.resize(text.size());
      for (const auto& token : segmenter.GetTokens(text)) {
        const auto range = token.SourceTextSegment();
        const size_t start = range.StartPosition;
        const size_t end = start + range.Length;
        if (end <= text.size()) {
          for (size_t pos = start + 1; pos < end; ++pos) marks[pos] = 1;
        }
      }
    }
  } catch (const winrt::hresult_error&) {
    // Segmentation is optional, including for an exceptionally long or malformed token.
  }
  return interiors;
}

std::wstring wrapPrompt(std::wstring_view text, std::span<const DWRITE_CLUSTER_METRICS> clusters,
                        float width, std::span<const uint8_t> insideWord) {
  if (text.empty() || width <= 0 || clusters.empty()) return {};
  std::vector<Boundary> edges;
  edges.reserve(clusters.size() + 1);
  edges.push_back({0, 0, false});
  for (const auto& cluster : clusters) {
    if (!cluster.length) return {};
    edges.push_back({edges.back().offset + cluster.length, edges.back().x + cluster.width,
                     cluster.canWrapLineAfter != 0});
  }
  if (edges.back().offset != text.size()) return {};

  std::wstring result;
  size_t first = 0;
  while (first < clusters.size()) {
    const size_t limit = sentenceLimit(text, edges[first].offset);
    size_t end = first + 1;
    while (edges[end].offset < limit) ++end;
    while (first < end) {
      const auto next = wrapLine(text, edges, first, end, width, insideWord);
      if (next < clusters.size() || !result.empty()) {
        if (!result.empty()) result += L'\n';
        result += text.substr(edges[first].offset, edges[next].offset - edges[first].offset);
      }
      first = next;
    }
  }
  return result;
}

}  // namespace app
