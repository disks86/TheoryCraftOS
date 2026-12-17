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

// Draws the pictures, videos and canvases of a page and of the pages in its frames: a serial says which frame an element is in (Dom/FrameSerial.hpp). The thread that
// paints asks while the page's own thread loads and drops frames: a frame that is dropped is first forgotten here, which waits for a drawing of its in progress.
#pragma once
#include "Browser/ObjectTypes.hpp"
#include "Dom/FrameSerial.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace browser {

class FramePainter final : public IObjectPainter {
 public:
  FramePainter(allocators::IAllocator& allocator, IObjectPainter& own) : own_(own), frames_(allocator) {}
  FramePainter(const FramePainter&) = delete;
  FramePainter& operator=(const FramePainter&) = delete;

  // The elements with `tag` (not 0) are those of `page`, where they have the tag `inner`. False if memory ran out.
  [[nodiscard]] bool set(uint32_t tag, FramePainter* page, uint32_t inner) {
    if (tag == 0 || tag > dom::kMaxFrameTag) [[unlikely]] return false;
    kernel::ScopedMutex guard(mutex_);
    while (frames_.count() <= tag)
      if (!frames_.push_back(Entry())) [[unlikely]] return false;
    frames_[tag] = {page, inner};
    return true;
  }
  // That page goes: nothing is drawn for its elements any more.
  void forget(const FramePainter* page) {
    kernel::ScopedMutex guard(mutex_);
    for (Entry& e : frames_)
      if (e.page == page) e = Entry();
  }

  void paint_object(graphics::IRenderer2D& r, uint32_t node, ObjectKind kind, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) override {
    (void)with(node, [&](IObjectPainter& p, uint32_t inner) {
      p.paint_object(r, inner, kind, x, y, w, h, clip);
      return true;
    });
  }
  bool background_image_size(uint32_t node, StringView url, int32_t* width, int32_t* height) override {
    return with(node, [&](IObjectPainter& p, uint32_t inner) { return p.background_image_size(inner, url, width, height); });
  }
  void paint_background_image(graphics::IRenderer2D& r, uint32_t node, StringView url, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) override {
    (void)with(node, [&](IObjectPainter& p, uint32_t inner) {
      p.paint_background_image(r, inner, url, x, y, w, h, clip);
      return true;
    });
  }

 private:
  struct Entry {
    FramePainter* page = nullptr;
    uint32_t inner = 0;
  };
  // (the lock is held while it draws, so that the page stays; a frame's own lock is only ever taken inside of the one of the page around it)
  template <class Fn>
  bool with(uint32_t node, Fn&& fn) {
    const uint32_t tag = dom::frame_tag_of(node), serial = dom::serial_in_frame(node);
    if (tag == 0) return fn(own_, serial);
    kernel::ScopedMutex guard(mutex_);
    const Entry e = tag < frames_.count() ? frames_[tag] : Entry();
    return e.page && fn(*e.page, dom::framed_serial(e.inner, serial));
  }

  IObjectPainter& own_;
  kernel::Mutex mutex_;
  List<Entry> frames_;   // by tag
};

}  // namespace browser
