#pragma once
#include "screen/Motion.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>
#include <d2d1_1.h>

namespace screen {
// All writers use a new staging name. Commit only a complete playable MP4.
struct Failure { std::wstring message; };
class Writer {
 public:
  Writer();
  ~Writer();
  Writer(const Writer&) = delete;
  void open(const std::wstring& destination, Size dimensions, int fps, bool hevc,
            const std::vector<std::string>& tracks);
  std::wstring codec() const;
  void bgra(const uint8_t* data, int stride);
  void nv12(const uint8_t* data, int stride);
  void repeat();
  void audio(int track, const float* left, const float* right, int count);
  void finish();
  int64_t frames() const;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Both the live editor and the final render use this projection and cursor artwork.
void drawScene(ID2D1DeviceContext* dc, ID2D1Bitmap* bitmap, D2D1_RECT_F dest,
               const Take& take, double time, bool original);
void drawPointer(ID2D1DeviceContext* dc, D2D1_RECT_F dest, Frame camera,
                 const Pointer& cursor, const Settings& settings, const Take* trail=nullptr, double time=0);
struct Render {
  std::atomic<bool> cancel{false}, done{false};
  std::atomic<float> progress{0};
  std::wstring result, error;
  void run(const Take& take, const std::wstring& destination);
};
}  // namespace screen
