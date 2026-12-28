#pragma once

#include <dwrite.h>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace app {

// Per-paragraph word interiors. Compute once for the manuscript, not for each display width.
std::vector<std::vector<uint8_t>> promptWords(const std::vector<std::wstring>& paragraphs);

// Inserts display-only line breaks, or returns an empty string when no change is needed.
// The original UTF-16 offsets remain the common clock for windows of different widths.
std::wstring wrapPrompt(std::wstring_view text, std::span<const DWRITE_CLUSTER_METRICS> clusters,
                        float width, std::span<const uint8_t> insideWord = {});

}  // namespace app
