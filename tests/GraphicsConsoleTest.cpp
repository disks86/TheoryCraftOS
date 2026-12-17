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

// Host-side tests for when the graphics console presents. Presenting on a GPU whose 3D images are shown directly (virtio-gpu) takes the screen back from
// whatever image has it, so a flush with nothing new to show must not reach the GPU: that was a frame of old console text in the middle of a spinning cube.
#include <stdio.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "GraphicsConsole.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {
class FakeGpu final : public hardware::IGraphicsProcessingUnit {
 public:
  const char* name() const override { return "fake"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return 800; }
  uint32_t height() const override { return 600; }
  void put_pixel(uint32_t, uint32_t, uint32_t) override { ++drawn; }
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override { ++drawn; }
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override { ++drawn; }
  void clear(uint32_t) override { ++drawn; }
  void blit(uint32_t, uint32_t, uint32_t, uint32_t, const uint32_t*, uint32_t) override { ++drawn; }
  void present() override { ++presents; }
  void take_over_for_panic() override { ++takeovers; }
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override { ++drawn; }
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override { ++drawn; }

  int drawn = 0;
  int presents = 0;
  int takeovers = 0;
};

// A flush with nothing drawn since the last one leaves the GPU alone, however often it comes.
void test_idle_flush_does_not_present() {
  FakeGpu gpu;
  GraphicsConsole console;
  console.attach(&gpu);
  console.flush();   // (the cleared screen goes out)
  CHECK(gpu.presents == 1);
  for (int i = 0; i < 100; ++i) console.flush();
  CHECK(gpu.presents == 1);
}

// Whatever the console draws is shown, once, by the next flush.
void test_each_kind_of_drawing_is_shown() {
  FakeGpu gpu;
  GraphicsConsole console;
  console.attach(&gpu);
  console.flush();

  console.put('x');
  console.flush();
  CHECK(gpu.presents == 2);
  console.flush();
  CHECK(gpu.presents == 2);

  console.put('a');
  console.put('b');
  console.put('c');
  console.flush();
  CHECK(gpu.presents == 3);

  // Scrolling at the bottom of the screen moves what is shown even though no character is drawn.
  for (int i = 0; i < 100; ++i) console.put('\n');
  console.flush();
  CHECK(gpu.presents == 4);

  const uint32_t pixels[4] = {1, 2, 3, 4};
  console.show_banner(ArrayView<const uint32_t>(pixels, 4), 2, 2);
  console.flush();
  CHECK(gpu.presents == 5);
  console.flush();
  CHECK(gpu.presents == 5);
}

// A character that changes nothing on the screen gives the next flush nothing to do.
void test_carriage_return_is_not_drawing() {
  FakeGpu gpu;
  GraphicsConsole console;
  console.attach(&gpu);
  console.flush();
  console.put('\r');
  console.flush();
  CHECK(gpu.presents == 1);
}

// A newline that only moves the cursor down changes nothing on the screen either.
void test_newline_without_scroll_is_not_drawing() {
  FakeGpu gpu;
  GraphicsConsole console;
  console.attach(&gpu);
  console.flush();
  console.put('\n');
  console.flush();
  CHECK(gpu.presents == 1);
}

// Attaching clears the screen, and that has to be shown even if no text follows; a console with no GPU has nothing to present.
void test_attach() {
  GraphicsConsole console;
  console.flush();
  console.put('x');
  CHECK(!console.attached());

  FakeGpu first;
  console.attach(&first);
  console.flush();
  CHECK(first.presents == 1);

  FakeGpu second;
  console.put('y');   // (a change that first never gets to show: it is no longer attached)
  console.attach(&second);
  console.flush();
  CHECK(first.presents == 1);
  CHECK(second.presents == 1);

  console.attach(nullptr);
  console.flush();
  CHECK(second.presents == 1);
}

// A panic reaches the GPU the console draws on, and a console with no GPU survives it.
void test_panic_takeover() {
  GraphicsConsole console;
  console.take_over_for_panic();
  FakeGpu gpu;
  console.attach(&gpu);
  console.take_over_for_panic();
  CHECK(gpu.takeovers == 1);
}

// A GPU whose screen can be read as text: what each place shows, with its colour.
class TextGpu final : public hardware::IGraphicsProcessingUnit {
 public:
  TextGpu(uint32_t cols, uint32_t rows) : cols_(cols), rows_(rows), chars_(size_t{cols} * rows, ' '), colors_(size_t{cols} * rows, 0) {}
  const char* name() const override { return "text"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return cols_ * 8; }
  uint32_t height() const override { return rows_ * 16; }
  void put_pixel(uint32_t, uint32_t, uint32_t) override {}
  void fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t) override {
    for (uint32_t r = y / 16; r < (y + h) / 16; ++r)
      for (uint32_t c = x / 8; c < (x + w) / 8; ++c) set(c, r, ' ', 0);
  }
  void copy_rect(uint32_t, uint32_t sy, uint32_t, uint32_t dy, uint32_t, uint32_t h) override {
    ++copies;
    for (uint32_t r = 0; r < h / 16; ++r)
      for (uint32_t c = 0; c < cols_; ++c) set(c, dy / 16 + r, chars_.at(at(c, sy / 16 + r)), colors_.at(at(c, sy / 16 + r)));
  }
  void clear(uint32_t color) override { fill_rect(0, 0, width(), height(), color); }
  void blit(uint32_t, uint32_t, uint32_t, uint32_t, const uint32_t*, uint32_t) override {}
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t x, uint32_t y, char c, uint32_t fg, uint32_t) override { set(x / 8, y / 16, c, c == ' ' ? 0 : fg); }
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
  std::string row(uint32_t r) const { return chars_.substr(at(0, r), cols_); }
  uint32_t color(uint32_t c, uint32_t r) const { return colors_.at(at(c, r)); }
  int copies = 0;

 private:
  size_t at(uint32_t c, uint32_t r) const { return size_t{r} * cols_ + c; }
  void set(uint32_t c, uint32_t r, char ch, uint32_t color) { chars_.at(at(c, r)) = ch; colors_.at(at(c, r)) = color; }
  uint32_t cols_, rows_;
  std::string chars_;
  std::vector<uint32_t> colors_;
};

// The screen shows the last lines in their colours after any amount of scrolling, long lines and a banner included, and a screen of a usual size is never
// read back. One too large for the console's memory is scrolled by the GPU class, with the same result.
void test_scrolling() {
  struct Size { uint32_t cols, rows; bool copied; };
  for (const Size size : {Size{20, 10, false}, Size{480, 135, false}, Size{500, 140, true}})
    for (const bool banner : {false, true}) {
      TextGpu gpu(size.cols, size.rows);
      const auto console = std::make_unique<GraphicsConsole>();
      console->attach(&gpu);
      uint32_t top = 0;
      if (banner) {
        const std::vector<uint32_t> picture(16 * 32, 1);
        console->show_banner(ArrayView<const uint32_t>(picture.data(), picture.size()), 16, 32);
        top = 3;
      }
      std::vector<std::pair<std::string, uint32_t>> lines(1);   // what should be there, wrapped, with the line's colour
      for (uint32_t i = 0; i < size.rows * 3; ++i) {
        const uint32_t color = i % 3 ? 0x102030 + i : 0xE0E0E0;
        console->set_foreground(i % 3 ? color : 0);
        const std::string text = "line " + std::to_string(i) + std::string(i % 7 == 0 ? size.cols : i % 5, char('a' + i % 26));
        for (char c : text) {
          if (lines.back().first.size() == size.cols) lines.emplace_back();
          lines.back().first += c;
          lines.back().second = color;
          console->put(c);
        }
        console->put('\n');
        lines.emplace_back();
      }
      bool same = true;
      for (uint32_t r = top; r < size.rows; ++r) {
        auto [text, color] = lines.at(lines.size() - (size.rows - r));
        same &= text.empty() || gpu.color(0, r) == color;
        text.resize(size.cols, ' ');
        same &= gpu.row(r) == text;
      }
      CHECK(same);
      CHECK((gpu.copies != 0) == size.copied);
    }
}
}  // namespace

int main() {
  test_scrolling();
  test_idle_flush_does_not_present();
  test_each_kind_of_drawing_is_shown();
  test_carriage_return_is_not_drawing();
  test_newline_without_scroll_is_not_drawing();
  test_attach();
  test_panic_takeover();
  printf(g_failed ? "GraphicsConsoleTest: %d FAILED\n" : "GraphicsConsoleTest: all ok\n", g_failed);
  return g_failed ? 1 : 0;
}
