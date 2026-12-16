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

// A map to look around in. It is dragged with the mouse or moved with the arrow keys; the wheel, a double click, + and - zoom; Home shows all there is.
//
//   MapView map(allocator);
//   map.set_maps(archives);                         // SharedPointer<maps::MapArchive>s (src/Maps/MapArchive.hpp)
//   map.go_to(place, 14);
//
// The map is painted by a thread (src/Maps/MapPainter.hpp), at the resolution of the screen. Until a new picture is ready the last one is shown where its
// parts are now. Without threads (kernel::running() is false: the tests) it is painted at once.
#pragma once
#include "Gui/Control.hpp"
#include "Kernel/Sync.hpp"
#include "Maps/MapPainter.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace gui {

class MapView : public Control {
 public:
  static constexpr uint64_t kDoubleClickUs = 500000;

  explicit MapView(allocators::IAllocator& allocator);
  ~MapView();

  // The maps shown together. The view lets go of those it had as soon as the picture being painted is done.
  void set_maps(ArrayView<const SharedPointer<maps::MapArchive>> archives);
  bool has_maps() const { return map_count_ != 0; }

  const maps::MapCamera& camera() const { return camera_; }
  void set_camera(const maps::MapCamera& camera);
  // The middle and how near (zoom 0: the world in 512 units, each one more: twice as large).
  void go_to(const maps::WorldPoint& place, uint32_t zoom);
  void show_area(const maps::GeoBounds& area);
  void zoom_by(int32_t steps);                          // quarters of a zoom, about the middle
  bool can_zoom_in() const { return camera_.step < maps::MapCamera::kMaxStep; }
  bool can_zoom_out() const;
  void pan(int32_t dx, int32_t dy);                     // by units: the view moves that way over the map
  maps::GeoBounds visible_area() const;
  maps::WorldPoint place_at(int32_t x, int32_t y) const;
  // Where the context menu was opened.
  maps::WorldPoint menu_place() const { return menu_place_; }

  // A pin with a name on it.
  void set_pin(const maps::WorldPoint& place, StringView name);
  void clear_pin();
  bool has_pin() const { return pinned_; }
  // Shown in the middle of a view without maps.
  void set_hint(StringView text) { UiGuard lock(this); (void)hint_.assign(text); invalidate(); }

  // Fired when what is shown changes (a move, a zoom).
  void on_view_changed(const Handler& handler) { view_handler_ = handler; }
  void on_home(const Handler& handler) { home_handler_ = handler; }      // the Home key: the owner knows what "all" is
  // Double clicks need to know the time (microseconds of uptime); without a clock there are none.
  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }
  // Names written on the map at the moment, one a line.
  bool names(String* out) const;
  bool painting() const;                                // the picture is not that of the camera yet

  bool focusable() const override { return true; }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;
  CursorShape cursor_shape(int32_t, int32_t) const override { return dragging_ ? CursorShape::Move : CursorShape::Arrow; }
  void prepare_context_menu(int32_t x, int32_t y) override;
  void describe(ControlDescription* out) const override;

 private:
  struct Picture {
    explicit Picture(allocators::IAllocator& a) : pixels(a), names(a) {}
    paint::Pixmap pixels;
    maps::MapCamera camera;
    String names;
  };
  struct Wish {
    maps::MapCamera camera;
    uint32_t width = 0, height = 0;
    uint64_t maps = 0;
    bool operator==(const Wish& o) const { return camera == o.camera && width == o.width && height == o.height && maps == o.maps; }
  };

  uint32_t scale() const;
  int32_t device(int32_t units) const;
  void changed();
  void zoom_at(int32_t steps, int32_t x, int32_t y);
  void ask(const Wish& wish);
  static void thread_main(void* self) { static_cast<MapView*>(self)->work(); }
  void work();
  void draw(Painter& painter, const Picture& picture);
  bool scale_bar(String* text, int32_t* width) const;

  maps::MapCamera camera_;
  const uint64_t* clock_ = nullptr;
  Handler view_handler_, home_handler_;
  String hint_, pin_name_;
  maps::WorldPoint pin_, menu_place_;
  uint64_t map_count_ = 0;
  bool pinned_ = false, dragging_ = false;
  int32_t drag_x_ = 0, drag_y_ = 0;
  uint64_t press_us_ = 0;                  // for double clicks
  int32_t press_x_ = 0, press_y_ = 0;

  mutable kernel::Mutex lock_;             // of everything up to the next comment
  Wish wish_, asked_;
  bool wished_ = false, working_ = false, closing_ = false;
  List<SharedPointer<maps::MapArchive>> archives_;
  uint64_t maps_serial_ = 0;
  SharedPointer<Picture> picture_;
  maps::MapCamera working_camera_;

  uint32_t threads_ = 0;                   // running (atomic)
  bool stop_ = false;                      // (atomic) the picture being painted is of no use any more
  // The thread's own.
  maps::MapPainter painter_;
  uint64_t painter_maps_ = 0;
  SharedPointer<Picture> spare_;
};

}  // namespace gui
