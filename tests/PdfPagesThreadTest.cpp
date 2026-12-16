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

// The PDF Viewer's worker and page control with real threads (tests/HostThreads.cpp), checked with the address sanitizer and ThreadSanitizer: pages are read,
// drawn, searched and copied while the control scrolls, zooms and paints, another document is opened in the middle of it, and it ends in the middle of it.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Gui/Controls/PdfView.hpp"
#include "Gui/Window.hpp"
#include "PdfTestData.hpp"

using document::pdf::Canvas;
using document::pdf::PdfPages;
using document::pdf::TextPlace;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
} g_a;

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { ++g_failed; printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); } } while (0)

template <class F>
bool wait(F&& ready) {
  for (int i = 0; i < 6000; ++i) {
    if (ready()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

bool put(filesystem::RamFileSystem& fs, const char* path, const std::string& bytes) {
  UniquePointer<filesystem::IFile> f;
  uint64_t done = 0;
  return fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok &&
         f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &done) == filesystem::Status::Ok;
}

void view(filesystem::RamFileSystem& fs) {
  std::vector<uint32_t> pixels(500 * 400);
  graphics::Surface surface;
  surface.pixels = ArrayView<uint32_t>(pixels.data(), pixels.size());
  surface.width = surface.pitch = 500;
  surface.height = 400;
  graphics::SoftwareRenderer2D renderer(surface);
  const gui::Theme theme;
  gui::Window w(g_a, renderer, theme, {500, 400});
  gui::PdfView v(g_a);
  v.set_dock(gui::DockStyle::Fill);
  w.add(&v);
  CHECK(v.pages().open(fs, "/book.pdf"));
  CHECK(wait([&] { w.render(); return v.page_count() == 12; }));
  // Drawn at last, without anybody asking again.
  CHECK(wait([&] {
    w.render();
    bool dark = false;
    for (const uint32_t p : pixels) dark |= (p & 0xFFFFFF) == 0;
    return dark && v.pages().contents(0);
  }));
  std::atomic<bool> stop{false};
  std::thread painter([&] {
    while (!stop) {
      v.invalidate();
      w.render();
      std::this_thread::yield();
    }
  });
  std::thread printer([&] {
    Canvas canvas(g_a);
    while (!stop) (void)v.pages().draw(3, 0.3, &canvas);
  });
  for (int i = 0; i < 60; ++i) {
    (void)v.go_to_page(static_cast<uint32_t>(i * 5) % 12);
    if (i % 4 == 0) v.zoom_step(i % 8 ? 2 : -1);
    if (i % 7 == 0) v.set_fit(gui::PdfView::Fit::Width);
    if (i % 5 == 0) (void)v.find("zebra", i % 2);
    if (i % 9 == 0) {
      v.select_all();
      (void)v.copy();
    }
    if (i == 30) CHECK(v.pages().open(fs, "/short.pdf"));
    if (i == 40) CHECK(v.pages().open(fs, "/book.pdf"));
    v.update();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  stop = true;
  painter.join();
  printer.join();
  CHECK(wait([&] { v.update(); return v.page_count() == 12 && v.pages().idle(); }));
  // A search and a copy end by themselves.
  v.clear_selection();
  (void)v.go_to_page(0);
  CHECK(v.find("zebra", false) && wait([&] { v.update(); return v.has_selection(); }) && v.selection_start().page == 2);
  v.select_all();
  (void)v.take_copy_cut();
  CHECK(v.copy());
  // ... and the control goes away while it is at work.
  (void)v.go_to_page(7);
  w.render();
}

void endings(filesystem::RamFileSystem& fs) {
  for (int i = 0; i < 20; ++i) {
    PdfPages p(g_a);
    CHECK(p.open(fs, "/book.pdf"));
    if (i % 2) CHECK(wait([&] { return p.status().state == PdfPages::State::Ready; }));
    const document::pdf::IRect whole{0, 0, 612, 792};
    const PdfPages::Wanted wanted[] = {{0, 1, whole, whole, true}, {1, 1, whole, whole, true}, {2, 1, whole, whole, false}};
    p.want(ArrayView<const PdfPages::Wanted>(wanted, 3));
    (void)p.find("zebra", 0, 0, false);
    (void)p.copy(TextPlace{0, 0}, TextPlace{11, 0});
    if (i % 3 == 0) p.close();
    std::this_thread::sleep_for(std::chrono::milliseconds(i));
  }
}

}  // namespace

int main() {
  {
    filesystem::RamFileSystem fs(g_a);
    CHECK(put(fs, "/book.pdf", pdf_test::book()) && put(fs, "/short.pdf", pdf_test::page("BT /F 12 Tf 10 50 Td (Short) Tj ET")));
    view(fs);
    endings(fs);
  }
  CHECK(g_a.live == 0);
  printf(g_failed ? "PdfPagesThreadTest: %d checks FAILED\n" : "PdfPagesThreadTest: all passed\n", g_failed);
  return g_failed != 0;
}
