/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Host-side tests for FramebufferGpu::blit: pixels reach the screen in both memory orders (B, G, R, x with the top byte cleared; R, G, B, x with
// red and blue swapped), for every row width from 0 to 19 (the four-pixel steps and the tail), from source rows that are not 16-byte aligned,
// clipped at the right and bottom edges, never writing outside the rectangle, and marked as changed.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"

using namespace hardware;

[[noreturn]] void bounds_violation(const char* what, uint64_t index, uint64_t size) {
  printf("BOUNDS VIOLATION: %s (index %llu, size %llu)\n", what, (unsigned long long)index, (unsigned long long)size);
  abort();
}

namespace {
int failures = 0;
#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
      ++failures;                                                       \
    }                                                                   \
  } while (0)

constexpr uint32_t kSentinel = 0xDEADBEEF;

// A framebuffer in host memory: `width` x `height` pixels, rows `pitch_pixels` apart (the padding is left alone by drawing).
class TestFramebuffer final : public FramebufferGpu {
 public:
  TestFramebuffer(uint32_t width, uint32_t height, uint32_t pitch_pixels, bool bgr) : pixels_(uint64_t{pitch_pixels} * height, kSentinel), pitch_(pitch_pixels) {
    set_framebuffer(ByteView(reinterpret_cast<uint8_t*>(pixels_.data()), pixels_.size() * 4), width, height, pitch_pixels * 4, bgr);
  }
  const char* name() const override { return "test"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t index, DisplayMode* out) const override {
    if (index != 0 || !out) return false;
    *out = DisplayMode{width(), height()};
    return true;
  }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t index) override { return index == 0; }
  uint32_t at(uint32_t x, uint32_t y) const { return pixels_[uint64_t{y} * pitch_ + x]; }
  bool dirty(uint32_t* x, uint32_t* y, uint32_t* w, uint32_t* h) { return take_dirty(x, y, w, h); }
  void reset() {
    for (uint32_t& p : pixels_) p = kSentinel;
    uint32_t x, y, w, h;
    take_dirty(&x, &y, &w, &h);
  }

 private:
  std::vector<uint32_t> pixels_;
  uint32_t pitch_;
};

uint32_t source_pixel(uint32_t i, uint32_t j) { return 0xA0000000u ^ (j * 0x010307u) ^ (i * 0x0B0D11u) ^ (i << 24); }

uint32_t expected(uint32_t color, bool bgr) {
  return bgr ? color & 0x00FFFFFF : ((color & 0xFF) << 16) | (color & 0xFF00) | ((color >> 16) & 0xFF);
}

// Blits a w x h picture at (x, y) from rows `pitch` apart that start `skew` pixels into their buffer, and checks every pixel of the screen.
void check_blit(bool bgr, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pitch, uint32_t skew) {
  constexpr uint32_t kWidth = 40, kHeight = 12, kPitch = 44;
  TestFramebuffer fb(kWidth, kHeight, kPitch, bgr);
  std::vector<uint32_t> source(uint64_t{pitch} * (h ? h : 1) + skew + 4, 0x55555555);
  for (uint32_t j = 0; j < h; ++j)
    for (uint32_t i = 0; i < w; ++i) source[skew + uint64_t{j} * pitch + i] = source_pixel(i, j);
  fb.blit(x, y, w, h, source.data() + skew, pitch);
  const uint32_t shown_w = x >= kWidth ? 0 : (w < kWidth - x ? w : kWidth - x);
  const uint32_t shown_h = y >= kHeight ? 0 : (h < kHeight - y ? h : kHeight - y);
  bool ok = true;
  for (uint32_t j = 0; j < kHeight; ++j)
    for (uint32_t i = 0; i < kPitch; ++i) {
      const bool inside = i >= x && i < x + shown_w && j >= y && j < y + shown_h;
      const uint32_t want = inside ? expected(source_pixel(i - x, j - y), bgr) : kSentinel;
      ok = ok && fb.at(i, j) == want;
    }
  if (!ok) printf("  blit bgr=%d at (%u, %u) %ux%u pitch %u skew %u\n", bgr, x, y, w, h, pitch, skew);
  CHECK(ok);
  uint32_t dx, dy, dw, dh;
  const bool changed = fb.dirty(&dx, &dy, &dw, &dh);
  if (shown_w && shown_h) {
    CHECK(changed);
    CHECK(changed && dx == x && dy == y && dw == shown_w && dh == shown_h);
  }
}

void test_every_width_and_alignment() {
  for (int bgr = 0; bgr < 2; ++bgr)
    for (uint32_t w = 0; w < 20; ++w)
      for (uint32_t skew = 0; skew < 4; ++skew) check_blit(bgr != 0, 3, 2, w, 3, w + 5, skew);
}

void test_clipped_at_the_edges() {
  for (int bgr = 0; bgr < 2; ++bgr) {
    check_blit(bgr != 0, 33, 0, 13, 4, 13, 1);    // past the right edge
    check_blit(bgr != 0, 0, 9, 17, 6, 20, 2);     // past the bottom
    check_blit(bgr != 0, 38, 11, 9, 9, 9, 0);     // the corner
    check_blit(bgr != 0, 40, 0, 4, 4, 4, 0);      // wholly to the right: nothing
    check_blit(bgr != 0, 0, 12, 4, 4, 4, 0);      // wholly below: nothing
    check_blit(bgr != 0, 0, 0, 40, 12, 40, 0);    // the whole screen
  }
}

void test_read_back() {
  for (int bgr = 0; bgr < 2; ++bgr) {
    constexpr uint32_t kWidth = 13, kHeight = 5;
    TestFramebuffer fb(kWidth, kHeight, kWidth + 3, bgr != 0);
    std::vector<uint32_t> source, got(kWidth * kHeight);
    for (uint32_t y = 0; y < kHeight; ++y)
      for (uint32_t x = 0; x < kWidth; ++x) source.push_back(source_pixel(x, y));
    fb.blit(0, 0, kWidth, kHeight, source.data(), kWidth);
    const ArrayView<uint32_t> out(got.data(), got.size());
    CHECK(fb.read_screen(out));
    bool same = true;
    for (uint32_t i = 0; i < got.size(); ++i) same &= got[i] == (source[i] | 0xFF000000);
    CHECK(same);
    CHECK(!fb.read_screen(out.first(got.size() - 1)));   // (not the screen's size)
  }
}
}  // namespace

int main() {
  test_every_width_and_alignment();
  test_clipped_at_the_edges();
  test_read_back();
  if (failures) {
    printf("%d framebuffer blit check(s) failed\n", failures);
    return 1;
  }
  printf("framebuffer blit tests passed\n");
  return 0;
}
