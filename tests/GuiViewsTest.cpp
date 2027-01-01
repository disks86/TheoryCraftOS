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

// Host-side tests for the larger controls: ScrollBar, DataGrid (with its models), ImageView and the audio
// player control (over a fake audio device and the real mixer and player).
#include <stdio.h>
#include <string>
#include <vector>
#include <cstdlib>
#include <stdlib.h>
#include <string.h>
#include "Audio/AudioPlayer.hpp"
#include "Media/AudioStreaming.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Gui/Controls/AudioPlayerControl.hpp"
#include "Gui/Color.hpp"
#include "Kernel/Clipboard.hpp"
#include "Gui/Controls/DataGrid.hpp"
#include "Desktop/FileExplorer.hpp"
#include "Desktop/ThunderboltPrompts.hpp"
#include "Desktop/FileTransfer.hpp"
#include "Desktop/CopyProgressDialog.hpp"
#include "Desktop/ColorDialog.hpp"
#include "Desktop/Desktop.hpp"
#include "Hardware/Backlight/IBacklight.hpp"
#include "Desktop/PrintDialog.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/MediaPlayer.hpp"
#include "Desktop/Calculator.hpp"
#include "Desktop/VideoViewer.hpp"
#include "Desktop/AppManager.hpp"
#include "Desktop/Todo.hpp"
#include "SquashWriter.hpp"
#include "Desktop/Calendar.hpp"
#include "Desktop/FileProperties.hpp"
#include "Desktop/Notepad.hpp"
#include "Desktop/ModelEditor.hpp"
#include "Desktop/WordProcessor.hpp"
#include "Desktop/Presenter.hpp"
#include "Desktop/VideoEditor.hpp"
#include "Gui/Controls/TimelineView.hpp"
#include "Media/Mp4.hpp"
#include "Media/VideoFiles.hpp"
#include "Media/AudioCodecs.hpp"
#include "Proofing/ProofingService.hpp"
#include "Media/AudioData.hpp"
#include "Media/ImageCodecs.hpp"
#include "Database/DatabaseManager.hpp"
#include "Database/TextResultSet.hpp"
#include "Desktop/DatabaseQuery.hpp"
#include "Desktop/Spreadsheet.hpp"
#include <map>
#include "Media/AudioData.hpp"
#include "Media/ImageCodecs.hpp"
#include "Desktop/WebBrowser.hpp"
#include "Browser/HtmlDocument.hpp"
#include "Gui/Controls/SpreadsheetGrid.hpp"
#include "Desktop/Terminal.hpp"
#include "Desktop/Paint.hpp"
#include "Desktop/ComputerManager.hpp"
#include "Gui/Controls/TextEditor.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Controls/BreadcrumbBar.hpp"
#include "Gui/Controls/ColorPalette.hpp"
#include "Gui/Controls/DrawingCanvas.hpp"
#include "Gui/Controls/ToolStrip.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/ImageView.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Gui/Controls/ColorSpectrum.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Gui/Controls/SpinBox.hpp"
#include "Gui/Controls/SplitView.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/VideoPlayerControl.hpp"
#include "Hardware/VideoCodec/Software/SoftwareVideoCodec.hpp"
#include "Video/AviWriter.hpp"
#include "Desktop/ProgramLauncher.hpp"
#include "Gui/Window.hpp"
#include "Database/Local/LocalDatabase.hpp"
#include "Database/Local/SystemSettings.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteText.hpp"

using namespace gui;
namespace key = hardware::key;
namespace modifier = hardware::modifier;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
static bool near(int32_t a, int32_t b, int32_t tolerance) { return a >= b - tolerance && a <= b + tolerance; }

struct Screen {
  TestAllocator& a;
  graphics::Surface surface;
  graphics::SoftwareRenderer2D renderer;
  Screen(TestAllocator& alloc, uint32_t w, uint32_t h) : a(alloc), surface(make(alloc, w, h)), renderer(surface) {}
  ~Screen() { release_view(a, surface.pixels); }
  static graphics::Surface make(TestAllocator& a, uint32_t w, uint32_t h) {
    graphics::Surface s;
    s.pixels = allocate_view<uint32_t>(a, w * h);
    s.width = w; s.height = h; s.pitch = w;
    for (uint32_t& p : s.pixels) p = 0;
    return s;
  }
  uint32_t px(int32_t x, int32_t y) const { return surface.row(y)[x]; }
};

static void press(Window& w, uint8_t usage, uint8_t modifiers = 0) {
  KeyArgs k;
  k.usage = usage; k.modifiers = modifiers; k.character = hardware::key_to_ascii(usage, modifiers);
  w.key(k);
}
static void type_char(Window& w, char c) {
  KeyArgs k;
  k.character = c;
  w.key(k);
}
static void click(Window& w, int32_t x, int32_t y) {
  w.mouse_move(x, y);
  w.mouse_button(x, y, MouseButton::Left, true);
  w.mouse_button(x, y, MouseButton::Left, false);
}

// Clicks the row of `item` in the menu shown as the window's popup. False if there is no popup or no such item, or the item is disabled (the
// click then does nothing and the popup is closed).
static bool click_popup_item(Window& w, Menu* m, const char* item) {
  Control* popup = w.popup();
  if (!popup || !m) return false;
  int32_t top = 2;
  for (uint32_t i = 0; i < m->item_count(); ++i) {
    const int32_t height = m->item(i)->separator ? MenuPopup::kSeparatorHeight : MenuPopup::kRowHeight;
    if (!m->item(i)->separator && m->item(i)->text.view().equals(item)) {
      const bool enabled = m->item(i)->enabled();
      click(w, popup->bounds().x + 30, popup->bounds().y + top + height / 2);
      if (w.popup()) w.close_popup();   // a disabled item keeps the menu open
      return enabled;
    }
    top += height;
  }
  w.close_popup();
  return false;
}

// Chooses a menu item the way a user does: clicks the title, then the item's row in the drop-down. False if there is no such
// menu or item, or the item is disabled (the click then does nothing).
static bool choose(Window& w, MenuBar& bar, const char* menu, const char* item) {
  int32_t index = -1;
  for (uint32_t m = 0; m < bar.menu_count(); ++m)
    if (bar.menu(m)->title().equals(menu)) index = static_cast<int32_t>(m);
  if (index < 0 || !bar.find_item(menu, item)) return false;
  bar.open_menu(index);
  return click_popup_item(w, bar.menu(static_cast<uint32_t>(index)), item);
}

// Presses and releases the right button at (x, y) of the window, which opens the context menu there.
static void right_click(Window& w, int32_t x, int32_t y) {
  w.mouse_move(x, y);
  w.mouse_button(x, y, MouseButton::Right, true);
  w.mouse_button(x, y, MouseButton::Right, false);
}

// Right-clicks at (x, y) and chooses `item` in the menu that opens. False if no menu opened or the item cannot be chosen.
static bool choose_context(Window& w, ContextMenu& menu, int32_t x, int32_t y, const char* item) {
  right_click(w, x, y);
  return w.popup() && menu.open() && click_popup_item(w, &menu.menu(), item);
}
static Point center(Control& c) {
  const Point o = c.window_origin();
  return {o.x + static_cast<int32_t>(c.bounds().width) / 2, o.y + static_cast<int32_t>(c.bounds().height) / 2};
}
static void click_center(Window& w, Control& c) { const Point p = center(c); click(w, p.x, p.y); }

struct Counter {
  int count = 0;
  Control* last = nullptr;
  static void fn(void* context, Control& sender) { auto* c = static_cast<Counter*>(context); ++c->count; c->last = &sender; }
  Handler handler() { return {&Counter::fn, this}; }
};

static void test_scroll_bar() {
  TestAllocator a;
  Theme theme;
  {
    Screen screen(a, 300, 300);
    Window w(a, screen.renderer, theme, {300, 300});
    ScrollBar s(a, Orientation::Vertical);
    s.set_bounds({10, 10, 16, 116});   // a 84-pixel track between two 16-pixel arrows
    w.add(&s);
    Counter changes;
    s.on_value_changed(changes.handler());

    // Everything fits: no thumb, nothing moves.
    s.set_metrics(10, 10);
    CHECK(s.thumb_rect().height == 0 && s.maximum_value() == 0);
    click(w, 18, 10 + 116 - 8);
    CHECK(s.value() == 0 && changes.count == 0);

    // 100 units, 25 in view: a quarter of the track.
    s.set_metrics(100, 25);
    CHECK(s.maximum_value() == 75 && s.thumb_rect().y == 16 && s.thumb_rect().height == 21);
    click(w, 18, 10 + 116 - 8);   // the lower arrow
    CHECK(s.value() == 1 && changes.count == 1);
    click(w, 18, 10 + 8);         // the upper arrow
    CHECK(s.value() == 0);
    click(w, 18, 10 + 8);         // at the start already
    CHECK(s.value() == 0);
    s.set_step(5);
    click(w, 18, 10 + 116 - 8);
    CHECK(s.value() == 5);

    // The track: a page at a time, towards the click.
    click(w, 18, 10 + 16 + 70);   // below the thumb
    CHECK(s.value() == 30);
    click(w, 18, 10 + 16 + 70);
    CHECK(s.value() == 55);
    click(w, 18, 10 + 16 + 70);
    CHECK(s.value() == 75);       // clamped at the end
    CHECK(s.thumb_rect().y + static_cast<int32_t>(s.thumb_rect().height) == 16 + 84);
    click(w, 18, 10 + 16 + 2);    // above the thumb
    CHECK(s.value() == 50);

    // Dragging the thumb keeps the grab point.
    s.set_value(0);
    const int32_t thumb_y = 10 + s.thumb_rect().y;
    w.mouse_move(18, thumb_y + 5);
    w.mouse_button(18, thumb_y + 5, MouseButton::Left, true);
    w.mouse_move(18, thumb_y + 5 + 31);   // half the room (63) down
    CHECK(near(s.value(), 37, 2));
    w.mouse_move(18, 10 + 400);
    CHECK(s.value() == 75);
    w.mouse_move(18, 10 - 400);
    CHECK(s.value() == 0);
    w.mouse_button(18, 10 - 400, MouseButton::Left, false);
    w.mouse_move(18, 10 + 100);
    CHECK(s.value() == 0);

    // The wheel: three steps, wheel up goes back.
    s.set_step(2);
    w.mouse_wheel(18, 50, -1);
    CHECK(s.value() == 6);
    w.mouse_wheel(18, 50, 1);
    w.mouse_wheel(18, 50, 1);
    CHECK(s.value() == 0);

    // Shrinking the content keeps the value in range; the handler only fires for real changes.
    s.set_value(60);
    changes.count = 0;
    s.set_metrics(70, 25);
    CHECK(s.value() == 45 && changes.count == 1);
    s.set_value(45);
    CHECK(changes.count == 1);

    // Horizontal.
    ScrollBar h(a, Orientation::Horizontal);
    h.set_bounds({10, 200, 116, 16});
    w.add(&h);
    h.set_metrics(200, 50);
    CHECK(h.thumb_rect().x == 16 && h.thumb_rect().width == 21 && h.thumb_rect().height == 16);
    click(w, 10 + 116 - 8, 208);
    CHECK(h.value() == 1);
    w.render();
  }
  CHECK(a.live == 0);
}

// --- DataGrid ------------------------------------------------------------------

struct NumbersModel final : IGridModel {  // row r: its number, its square, "even"/"odd"
  uint32_t rows;
  explicit NumbersModel(uint32_t n) : rows(n) {}
  uint32_t row_count() const override { return rows; }
  bool cell_text(uint32_t row, uint32_t column, String* out) const override {
    out->assign(StringView());
    if (column == 0) return out->append_uint(row);
    if (column == 1) return out->append_uint(uint64_t{row} * row);
    return out->append(row % 2 ? "odd" : "even");
  }
};

static void add_person(DataGrid& g, const char* name, const char* age, const char* city) {
  const StringView cells[3] = {name, age, city};
  CHECK(g.add_row(cells, 3) >= 0);
}

static void test_data_grid() {
  TestAllocator a;
  Theme theme;
  {
    Screen screen(a, 500, 400);
    Window w(a, screen.renderer, theme, {500, 400});
    DataGrid g(a);
    g.set_bounds({10, 10, 300, 200});
    w.add(&g);
    CHECK(g.add_column("Name", 120) == 0 && g.add_column("Age", 60, Align::Right) == 1 && g.add_column("City", 100) == 2);
    CHECK(g.column_count() == 3 && g.column_title(1).equals("Age") && g.column_width(1) == 60);
    CHECK(g.add_column("Tiny", 5) == 3 && g.column_width(3) == DataGrid::kMinColumnWidth);
    // (a fourth column makes the table wider than the grid: 120+60+100+24 = 304 > 296)
    w.layout();
    CHECK(g.horizontal_scroll_bar().visible());
    g.set_column_width(3, 5);
    CHECK(g.row_count() == 0 && g.selected_row() == -1);

    add_person(g, "Zed", "40", "Oslo");
    add_person(g, "amy", "7", "Rome");
    add_person(g, "Bob", "100", "Bern");
    add_person(g, "Cy", "7", "Lima");
    CHECK(g.row_count() == 4 && g.add_column("Late", 50) == -1);   // not once rows exist
    w.layout();
    CHECK(!g.vertical_scroll_bar().visible());
    Counter picked, activated, sorted;
    g.on_selection_changed(picked.handler());
    g.on_row_activated(activated.handler());
    g.on_sort_changed(sorted.handler());

    // Click on the second row.
    const Rect2D body = g.body_rect();
    click(w, 10 + 30, 10 + body.y + DataGrid::kRowHeight + 4);
    CHECK(g.selected_row() == 1 && picked.count == 1 && w.focus() == &g);
    click(w, 10 + 30, 10 + body.y + DataGrid::kRowHeight + 4);   // same row again: no event
    CHECK(picked.count == 1);
    click(w, 10 + 30, 10 + body.y + 100);                        // below the last row: nothing
    CHECK(g.selected_row() == 1);

    // Sort by name: without regard to case, ascending then descending; the selection follows its row.
    click(w, 10 + 30, 10 + 5);
    CHECK(g.sort_column() == 0 && g.sort_ascending() && sorted.count == 1);
    CHECK(g.row_at_position(0) == 1 && g.row_at_position(1) == 2 && g.row_at_position(2) == 3 && g.row_at_position(3) == 0);  // amy Bob Cy Zed
    CHECK(g.selected_row() == 1 && picked.count == 1);
    click(w, 10 + 30, 10 + 5);
    CHECK(!g.sort_ascending() && g.row_at_position(0) == 0 && g.row_at_position(3) == 1 && sorted.count == 2);

    // Sort by age: numbers sort as numbers (7, 7, 40, 100), equal ones keep their order (stable).
    click(w, 10 + 120 + 20, 10 + 5);
    CHECK(g.sort_column() == 1 && g.sort_ascending());
    CHECK(g.row_at_position(0) == 1 && g.row_at_position(1) == 3 && g.row_at_position(2) == 0 && g.row_at_position(3) == 2);
    CHECK(g.sort_by(1, false) && g.row_at_position(0) == 2 && g.row_at_position(1) == 0 && g.row_at_position(2) == 1 && g.row_at_position(3) == 3);
    CHECK(g.sort_by(-1) && g.row_at_position(0) == 0 && g.row_at_position(3) == 3);
    CHECK(!g.sort_by(7));

    // Pressing a header and releasing elsewhere is not a click.
    const int32_t sorted_before = sorted.count;
    w.mouse_move(10 + 30, 10 + 5);
    w.mouse_button(10 + 30, 10 + 5, MouseButton::Left, true);
    w.mouse_move(10 + 30, 10 + 100);
    w.mouse_button(10 + 30, 10 + 100, MouseButton::Left, false);
    CHECK(sorted.count == sorted_before);

    // Keyboard: arrows move the selection along the screen order; Enter activates.
    g.select_row(-1);
    CHECK(g.selected_row() == -1);
    press(w, key::kDown);
    CHECK(g.selected_row() == 0);
    press(w, key::kDown);
    press(w, key::kDown);
    CHECK(g.selected_row() == 2);
    press(w, key::kUp);
    CHECK(g.selected_row() == 1);
    press(w, 0x4D);   // End
    CHECK(g.selected_row() == 3);
    press(w, key::kDown);   // nothing beyond the last
    CHECK(g.selected_row() == 3);
    press(w, 0x4A);   // Home
    CHECK(g.selected_row() == 0);
    press(w, key::kEnter);
    CHECK(activated.count == 1 && activated.last == &g);
    g.select_row(99);   // no such row
    CHECK(g.selected_row() == 0);

    // Changing a cell of the sorted column re-sorts.
    g.sort_by(0, true);
    CHECK(g.set_cell(0, 0, "aaa"));
    CHECK(g.row_at_position(0) == 0);
    CHECK(!g.set_cell(9, 0, "x") && !g.set_cell(0, 9, "x"));

    // Resizing: the border of the first header, dragged right; a minimum width holds.
    const int32_t border_x = 10 + g.column_left(0) + g.column_width(0);
    w.mouse_move(border_x, 10 + 5);
    w.mouse_button(border_x, 10 + 5, MouseButton::Left, true);
    w.mouse_move(border_x + 30, 10 + 5);
    CHECK(g.column_width(0) == 150);
    w.mouse_move(border_x - 500, 10 + 5);
    CHECK(g.column_width(0) == DataGrid::kMinColumnWidth);
    w.mouse_button(border_x - 500, 10 + 5, MouseButton::Left, false);
    CHECK(g.sort_column() == 0);   // resizing is not a click on the header
    g.set_column_width(0, 120);

    g.clear_rows();
    CHECK(g.row_count() == 0 && g.selected_row() == -1);
    w.render();
  }
  CHECK(a.live == 0);
}

// A window must come to rest: controls that adjust themselves while laying out (the grid's scroll bars) must not ask for the next frame forever,
// or the render thread would draw non-stop and burn a core to show the same picture.
static void test_window_rests() {
  TestAllocator a;
  Theme theme;
  {
    Screen screen(a, 500, 400);
    Window w(a, screen.renderer, theme, {500, 400});
    DataGrid g(a);
    g.set_bounds({10, 10, 300, 200});
    w.add(&g);
    g.add_column("n", 100, Align::Right);
    g.add_column("n squared", 100, Align::Right);
    g.add_column("parity", 200);
    NumbersModel model(1000);
    g.set_model(&model);
    CHECK(w.dirty());
    w.render();
    CHECK(!w.dirty());   // (the grid's layout touched its scroll bars during that frame)
    w.render();
    CHECK(!w.dirty());
    g.select_row(3);     // a real change asks for a frame, and that frame settles again
    CHECK(w.dirty());
    w.render();
    CHECK(!w.dirty());
  }
  CHECK(a.live == 0);
}

// The glyphs on a window's title bar buttons: the X of Close is symmetric and sits in the middle of its button, Maximize is a plain box (no second line along
// its top), Minimize is a bar in the same width as the other glyphs.
static void test_title_buttons() {
  TestAllocator a;
  Theme theme;
  {
    Screen screen(a, 400, 300);
    Window w(a, screen.renderer, theme, {400, 300});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    Frame f(a);
    f.set_title("Buttons");
    f.set_bounds({20, 20, 300, 200});
    CHECK(mgr.add_window(&f));
    w.layout();
    w.render();
    const int32_t top = f.bounds().y + Frame::kBorder + (Frame::kTitleHeight - Frame::kButtonHeight) / 2;
    const int32_t close_x = f.bounds().x + static_cast<int32_t>(f.bounds().width) - Frame::kBorder - 2 - Frame::kButtonWidth;
    const int32_t maximize_x = close_x - 2 - Frame::kButtonWidth, minimize_x = maximize_x - Frame::kButtonWidth;
    auto ink = [&](int32_t button_x, int32_t dx, int32_t dy) { return screen.px(button_x + dx, top + dy) == theme.text; };

    // Close: ink only inside the 8 x 8 square at (4, 3), the same after turning it left to right and top to bottom, with the strokes meeting in the middle.
    int32_t count = 0;
    for (int32_t dy = 2; dy < Frame::kButtonHeight - 2; ++dy) {
      for (int32_t dx = 2; dx < Frame::kButtonWidth - 2; ++dx) {
        const bool here = ink(close_x, dx, dy);
        count += here;
        if (dx < 4 || dx > 11 || dy < 3 || dy > 10) CHECK(!here);
        CHECK(here == ink(close_x, 15 - dx, dy));   // mirrored about the middle of the 16 columns
        CHECK(here == ink(close_x, dx, 13 - dy));   // and of the 14 rows
      }
    }
    CHECK(count > 20 && ink(close_x, 4, 3) && ink(close_x, 11, 3) && ink(close_x, 4, 10) && ink(close_x, 11, 10) && ink(close_x, 7, 6) && ink(close_x, 8, 7));

    // Maximize: a box 10 wide and 8 high. Its second row is only the two sides: no second line under the top edge.
    for (int32_t dx = 3; dx <= 12; ++dx) CHECK(ink(maximize_x, dx, 3));
    for (int32_t dx = 4; dx <= 11; ++dx) CHECK(!ink(maximize_x, dx, 4));
    CHECK(ink(maximize_x, 3, 4) && ink(maximize_x, 12, 4));
    for (int32_t dx = 3; dx <= 12; ++dx) CHECK(ink(maximize_x, dx, 10));

    // Minimize: a bar of 8 pixels, centred.
    for (int32_t dx = 4; dx <= 11; ++dx) CHECK(ink(minimize_x, dx, 9) && ink(minimize_x, dx, 10));
    CHECK(!ink(minimize_x, 3, 9) && !ink(minimize_x, 12, 9));
    mgr.remove_window(&f);
  }
  CHECK(a.live == 0);
}

static void test_data_grid_scrolling() {
  TestAllocator a;
  Theme theme;
  {
    Screen screen(a, 500, 400);
    Window w(a, screen.renderer, theme, {500, 400});
    DataGrid g(a);
    g.set_bounds({10, 10, 300, 200});
    w.add(&g);
    g.add_column("n", 100, Align::Right);
    g.add_column("n squared", 100, Align::Right);
    g.add_column("parity", 200);   // 400 wide in all: more than the 296 shown
    NumbersModel model(1000);
    g.set_model(&model);
    w.layout();
    CHECK(g.row_count() == 1000 && g.vertical_scroll_bar().visible() && g.horizontal_scroll_bar().visible());
    const uint32_t visible = g.visible_row_count();
    CHECK(visible == (200 - 4 - 20 - 16) / 18);   // header and the horizontal bar take their share
    CHECK(g.vertical_scroll_bar().total() == 1000 && g.vertical_scroll_bar().page() == static_cast<int32_t>(visible));

    // The wheel scrolls three rows; the bar follows; and so does the bar's drag.
    w.mouse_wheel(100, 100, -1);
    CHECK(g.first_visible_position() == 3 && g.vertical_scroll_bar().value() == 3);
    w.mouse_wheel(100, 100, 1);
    w.mouse_wheel(100, 100, 1);
    CHECK(g.first_visible_position() == 0);
    g.vertical_scroll_bar().set_value(500);
    CHECK(g.first_visible_position() == 500);
    w.render();
    // The first visible row is number 500: its text is in the top row (white or grey background, black text pixels exist).
    CHECK(g.row_at_position(500) == 500);

    // Selecting scrolls into view.
    w.set_focus(&g);
    g.select_row(0);
    CHECK(g.first_visible_position() == 0);
    g.select_row(999);
    CHECK(g.first_visible_position() == 1000 - visible);
    press(w, key::kUp);
    CHECK(g.selected_row() == 998);
    press(w, 0x4B);   // Page Up
    CHECK(g.selected_row() == 998 - static_cast<int32_t>(visible - 1));
    press(w, 0x4A);
    CHECK(g.selected_row() == 0 && g.first_visible_position() == 0);

    // Sideways: the keys and the bar.
    CHECK(g.horizontal_offset() == 0);
    press(w, key::kRight);
    CHECK(g.horizontal_offset() == 16 && g.horizontal_scroll_bar().value() == 16);
    for (int i = 0; i < 50; ++i) press(w, key::kRight);
    CHECK(g.horizontal_offset() == 400 - static_cast<int32_t>(g.body_rect().width));
    press(w, key::kLeft);
    CHECK(g.horizontal_offset() == 400 - static_cast<int32_t>(g.body_rect().width) - 16);
    g.horizontal_scroll_bar().set_value(0);
    CHECK(g.horizontal_offset() == 0);

    // Sorting a big model (numbers by value, descending) and clicking a row picks the right model row.
    CHECK(g.sort_by(1, false));
    CHECK(g.row_at_position(0) == 999 && g.row_at_position(999) == 0);
    g.vertical_scroll_bar().set_value(0);
    click(w, 10 + 20, 10 + g.body_rect().y + 4);
    CHECK(g.selected_row() == 999);

    // The model changes under the grid.
    model.rows = 5;
    g.model_changed();
    CHECK(g.row_count() == 5 && g.selected_row() == -1 && !g.vertical_scroll_bar().visible() && g.first_visible_position() == 0);
    CHECK(g.row_at_position(0) == 4 && g.row_at_position(4) == 0);

    // Back to the grid's own (empty) table.
    g.set_model(nullptr);
    CHECK(g.row_count() == 0);
    w.render();
  }
  CHECK(a.live == 0);
}

static void test_grid_rendering() {
  TestAllocator a;
  Theme theme;
  {
    Screen screen(a, 400, 300);
    Window w(a, screen.renderer, theme, {400, 300});
    DataGrid g(a);
    g.set_bounds({10, 10, 300, 200});
    w.add(&g);
    g.add_column("A", 100);
    g.add_column("B", 100);
    const StringView r0[2] = {"x", "y"}, r1[2] = {"p", "q"};
    g.add_row(r0, 2);
    g.add_row(r1, 2);
    w.layout();
    w.render();
    const Rect2D body = g.body_rect();
    CHECK(screen.px(10 + 150, 10 + 8) == theme.face);                 // header
    CHECK(screen.px(10 + 250, 10 + body.y + 4) == theme.field);       // first row, past the text
    CHECK(screen.px(10 + 250, 10 + body.y + DataGrid::kRowHeight + 4) == 0xFFF2F2F2);  // second row: the alternate tone
    CHECK(screen.px(10 + 250, 10 + body.y + 3 * DataGrid::kRowHeight) == theme.field);  // below the rows
    g.select_row(0);
    w.render();
    CHECK(screen.px(10 + 90, 10 + body.y + 2) == theme.shadow);   // selected, but the grid has no focus
    click(w, 10 + 90, 10 + body.y + 2);
    w.render();
    CHECK(screen.px(10 + 90, 10 + body.y + 2) == theme.selection);   // focused: the selection colour
  }
  CHECK(a.live == 0);
}

// --- ImageView -----------------------------------------------------------------

struct Picture {
  TestAllocator& a;
  graphics::Surface surface;
  Picture(TestAllocator& alloc, uint32_t w, uint32_t h, uint32_t color) : a(alloc) {
    surface.pixels = allocate_view<uint32_t>(a, w * h);
    surface.width = w; surface.height = h; surface.pitch = w;
    for (uint32_t& p : surface.pixels) p = color;
  }
  ~Picture() { release_view(a, surface.pixels); }
  void set(uint32_t x, uint32_t y, uint32_t c) { surface.row(y)[x] = c; }
};

static void test_image_view() {
  TestAllocator a;
  Theme theme;
  {
    Screen screen(a, 400, 300);
    Window w(a, screen.renderer, theme, {400, 300});
    ImageView v(a);
    v.set_bounds({10, 10, 200, 150});   // a 196 x 146 viewport
    w.add(&v);
    Counter zooms;
    v.on_zoom_changed(zooms.handler());
    w.layout();
    w.render();
    CHECK(v.image() == nullptr);

    // A small picture: left half red, right half blue. Shown at 100%, centred; the rest is grey.
    Picture small(a, 40, 20, 0xFFFF0000);
    for (uint32_t y = 0; y < 20; ++y)
      for (uint32_t x = 20; x < 40; ++x) small.set(x, y, 0xFF0000FF);
    v.set_image(&small.surface);
    CHECK(v.fitted() && v.zoom_percent() == 100 && v.scroll_position().x == -(196 - 40) / 2 && v.scroll_position().y == -(146 - 20) / 2);
    w.render();
    const int32_t left = 10 + 2 + (196 - 40) / 2, top = 10 + 2 + (146 - 20) / 2;
    CHECK(screen.px(left + 5, top + 5) == 0xFFFF0000 && screen.px(left + 35, top + 15) == 0xFF0000FF);
    CHECK(screen.px(left - 3, top + 5) == 0xFF808080 && screen.px(left + 5, top + 25) == 0xFF808080);

    // Zoom in: pixels repeat. 400% makes it 160 x 80.
    v.set_zoom(400);
    CHECK(!v.fitted() && v.zoom_percent() == 400 && zooms.count == 1);
    w.render();
    const int32_t left4 = 10 + 2 + (196 - 160) / 2, top4 = 10 + 2 + (146 - 80) / 2;
    CHECK(screen.px(left4 + 70, top4 + 10) == 0xFFFF0000 && screen.px(left4 + 90, top4 + 10) == 0xFF0000FF);
    CHECK(screen.px(left4 - 2, top4 + 10) == 0xFF808080);

    // Larger than the view: it pans (dragging moves the picture with the pointer) and stays covering the view.
    v.set_zoom(1600);   // 640 x 320
    CHECK(v.scroll_position().x == (640 - 196) / 2 && v.scroll_position().y == (320 - 146) / 2);
    w.mouse_move(100, 80);
    w.mouse_button(100, 80, MouseButton::Left, true);
    w.mouse_move(90, 70);   // the pointer went up-left: we look further down-right
    CHECK(v.scroll_position().x == (640 - 196) / 2 + 10 && v.scroll_position().y == (320 - 146) / 2 + 10);
    w.mouse_move(-500, -500);
    CHECK(v.scroll_position().x == 640 - 196 && v.scroll_position().y == 320 - 146);
    w.mouse_move(700, 700);
    CHECK(v.scroll_position().x == 0 && v.scroll_position().y == 0);
    w.mouse_button(700, 700, MouseButton::Left, false);
    w.mouse_move(100, 80);
    CHECK(v.scroll_position().x == 0);   // no longer dragging

    // Wheel: the next step up or down, around the pointer.
    v.set_zoom(100);
    w.mouse_wheel(100, 80, 1);
    CHECK(v.zoom_percent() == 150);
    w.mouse_wheel(100, 80, -1);
    w.mouse_wheel(100, 80, -1);
    CHECK(v.zoom_percent() == 75);
    v.zoom_in();
    v.zoom_in();
    CHECK(v.zoom_percent() == 150);
    v.zoom_out();
    CHECK(v.zoom_percent() == 100);
    v.set_zoom(5000);
    CHECK(v.zoom_percent() == ImageView::kMaxZoom);
    v.set_zoom(0);
    CHECK(v.zoom_percent() == ImageView::kMinZoom);

    // Keys: + - 0 F and the arrows.
    v.set_zoom(100);
    click(w, 100, 80);   // focus
    type_char(w, '+');
    CHECK(v.zoom_percent() == 150);
    type_char(w, '-');
    type_char(w, '-');
    CHECK(v.zoom_percent() == 75);
    type_char(w, '0');
    CHECK(v.zoom_percent() == 100 && !v.fitted());
    type_char(w, 'f');
    CHECK(v.fitted());
    v.set_zoom(1600);
    press(w, key::kLeft);
    CHECK(v.scroll_position().x == (640 - 196) / 2 - 24);
    press(w, key::kDown);
    CHECK(v.scroll_position().y == (320 - 146) / 2 + 24);

    // A big picture is fitted by shrinking, and stays fitted when the view changes size.
    Picture big(a, 1000, 500, 0xFF00FF00);
    v.set_image(&big.surface);
    CHECK(v.fitted() && v.zoom_percent() == 19);
    v.set_bounds({10, 10, 300, 250});
    w.layout();
    CHECK(v.fitted() && v.zoom_percent() == 29);   // (296 x 246 viewport: 296% / ... = 29)
    w.render();
    CHECK(screen.px(10 + 2 + 100, 10 + 2 + 123) == 0xFF00FF00);
    v.set_image(nullptr);
    w.render();
    v.set_image(&small.surface);

    // Zooming out averages the pixels: one-pixel stripes of black and white come out grey.
    Picture stripes(a, 64, 64, 0xFF000000);
    for (uint32_t y = 0; y < 64; ++y)
      for (uint32_t x = 0; x < 64; x += 2) stripes.set(x, y, 0xFFFFFFFF);
    v.set_image(&stripes.surface);
    v.set_zoom(50);
    w.render();
    const uint32_t grey = screen.px(10 + 2 + 98, 10 + 2 + 98) & 0xFF;   // in the middle of the 32 x 32 picture
    CHECK(grey > 0x70 && grey < 0x90);

    // Transparency shows the chequerboard; changing pixels in place needs image_changed().
    Picture ghost(a, 16, 16, 0x00000000);
    v.set_image(&ghost.surface);
    v.set_zoom(100);
    w.render();
    const int32_t gx = 10 + 2 + (static_cast<int32_t>(v.bounds().width) - 4 - 16) / 2, gy = 10 + 2 + (static_cast<int32_t>(v.bounds().height) - 4 - 16) / 2;
    const uint32_t c1 = screen.px(gx + 1, gy + 1), c2 = screen.px(gx + 9, gy + 1);
    CHECK((c1 == 0xFFFFFFFF && c2 == 0xFFC0C0C0) || (c1 == 0xFFC0C0C0 && c2 == 0xFFFFFFFF));
    ghost.set(1, 1, 0xFF123456);
    w.render();
    CHECK(screen.px(gx + 1, gy + 1) == c1);   // the cache does not know yet
    v.image_changed();
    w.render();
    CHECK(screen.px(gx + 1, gy + 1) == 0xFF123456);
    ghost.set(2, 1, 0x80FF0000);   // half-transparent red over the chequerboard
    v.image_changed();
    w.render();
    const uint32_t mixed = screen.px(gx + 2, gy + 1);
    CHECK(((mixed >> 16) & 0xFF) > 0xD0 && ((mixed >> 8) & 0xFF) > 0x50 && ((mixed >> 8) & 0xFF) < 0x90);
  }
  CHECK(a.live == 0);
}

// --- AudioPlayerControl -------------------------------------------------------------

struct FakeDevice final : hardware::IAudioDevice {
  uint32_t queued = 0;
  uint8_t vol = 80; bool mute = false;
  const char* name() const override { return "fake audio"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t write(ConstByteView pcm) override {
    uint32_t n = pcm.size() < 16384 - queued ? (uint32_t)pcm.size() : 16384 - queued;
    n -= n % hardware::kAudioFrameSize;
    queued += n;
    return n;
  }
  uint32_t queued_bytes() override { return queued; }
  uint32_t free_bytes() override { return 16384 - queued; }
  void play_all() { queued = 0; }
  void set_volume(uint8_t v) override { vol = v; }
  uint8_t volume() const override { return vol; }
  void set_muted(bool m) override { mute = m; }
  bool muted() const override { return mute; }
  hardware::AudioStatistics statistics() override { return {}; }
};

static int16_t g_two_seconds[96000 * 2];

static void test_player_control() {
  for (int i = 0; i < 96000; ++i) g_two_seconds[2 * i] = g_two_seconds[2 * i + 1] = (int16_t)((i % 100) * 200 - 10000);
  TestAllocator a;
  Theme theme;
  FakeDevice dev;
  audio::AudioMixer mixer(dev, a);
  CHECK(mixer.initialize());
  {
    audio::AudioPlayer player(mixer, a);
    Screen screen(a, 400, 200);
    Window w(a, screen.renderer, theme, {400, 200});
    AudioPlayerControl panel(a, player);
    panel.set_bounds({10, 10, 320, AudioPlayerControl::kHeight});
    w.add(&panel);
    w.layout();
    auto step = [&](int rounds) { for (int i = 0; i < rounds; ++i) { player.update(); mixer.pump(); dev.play_all(); panel.refresh(); } };

    // Nothing loaded: the parts are there but disabled.
    CHECK(!panel.play_button().enabled() && !panel.stop_button().enabled() && !panel.seek_slider().enabled());
    CHECK(panel.time_text().equals("00:00 / 00:00"));
    click_center(w, panel.play_button());
    CHECK(player.state() == audio::PlayerState::Empty);

    audio::MemoryPcmSource source(ConstByteView((const uint8_t*)g_two_seconds, sizeof g_two_seconds), audio::StreamFormat());
    CHECK(player.open(&source));
    panel.refresh();
    CHECK(panel.play_button().enabled() && panel.seek_slider().enabled() && panel.time_text().equals("00:00 / 00:02"));
    CHECK(panel.play_button().text().equals("Play"));

    // Play: the button turns into Pause, the slider and the clock move, the meter shows the sound.
    click_center(w, panel.play_button());
    CHECK(player.playing() && !panel.play_button().enabled() && panel.pause_button().enabled());
    step(12);
    CHECK(panel.seek_slider().value() > 0);
    CHECK(panel.meter().level() > 50);   // a loud tone
    w.render();

    // Pause keeps the place.
    click_center(w, panel.pause_button());
    CHECK(player.state() == audio::PlayerState::Paused && panel.play_button().enabled() && !panel.pause_button().enabled());
    const uint64_t at = player.position();
    step(5);
    CHECK(player.position() == at);
    step(25);
    CHECK(panel.meter().level() == 0);   // the meter falls back with no sound

    // Seeking with the slider: a click at three quarters of the track.
    const Point track = panel.seek_slider().window_origin();
    click(w, track.x + (int32_t)panel.seek_slider().bounds().width * 3 / 4, track.y + 12);
    CHECK(near((int32_t)(player.position() * 1000 / player.duration()), 750, 40));
    panel.refresh();
    CHECK(panel.time_text().equals("00:01 / 00:02"));

    // Stop: back to the start.
    click_center(w, panel.stop_button());
    CHECK(player.state() == audio::PlayerState::Stopped && player.position() == 0 && panel.seek_slider().value() == 0);
    CHECK(panel.time_text().equals("00:00 / 00:02"));
    CHECK(panel.position_label().text().equals("00:00") && panel.length_label().text().equals("00:02"));

    // Fast forward skips ahead (here: to the end of the short clip), rewind goes back (to the start).
    click_center(w, panel.forward_button());
    CHECK(player.position() >= player.duration() - 1 && panel.position_label().text().equals("00:02"));
    click_center(w, panel.rewind_button());
    CHECK(player.position() == 0 && panel.position_label().text().equals("00:00"));

    // The volume slider changes the player's volume; changes made through the player show on the slider.
    const Point vol = panel.volume_slider().window_origin();
    click(w, vol.x + 10, vol.y + 12);
    CHECK(player.volume() < 20);
    player.set_volume(90);
    panel.refresh();
    CHECK(panel.volume_slider().value() == 90);

    // Played to the end by itself: the clock shows the full length and the button says Play again.
    player.seek(95000);
    player.play();
    for (int i = 0; i < 40 && player.playing(); ++i) step(1);
    panel.refresh();
    CHECK(player.state() == audio::PlayerState::Stopped && panel.time_text().equals("00:02 / 00:02") && panel.play_button().enabled() && !panel.pause_button().enabled());
    CHECK(panel.seek_slider().value() == 1000);

    player.close();
    panel.refresh();
    CHECK(!panel.play_button().enabled() && !panel.rewind_button().enabled() && panel.time_text().equals("00:00 / 00:00"));
  }
  mixer.pump();   // the closed stream is let go
  CHECK(mixer.stream_count() == 0);
}

// --- VideoPlayerControl --------------------------------------------------------------

struct FixedClock final : hardware::IClock {
  uint64_t now = 0;
  const char* name() const override { return "test clock"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint64_t now_us() const override { return now; }
};

struct NoPci final : hardware::IPciBus {
  const char* name() const override { return "no pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 0; }
  bool pci_device(uint32_t, hardware::PciDeviceInfo*) const override { return false; }
  uint32_t read32(hardware::PciAddress, uint16_t) const override { return 0; }
  void write32(hardware::PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }
};

// A clip of `frames` frames at 10 fps; frame i is a flat colour with red level 10 * i + 5.
static bool make_video_clip(TestAllocator& a, video::AviWriter& writer, uint32_t frames, bool with_audio) {
  using namespace hardware;
  const uint32_t w = 64, h = 36;
  audio::StreamFormat audio_format{8000, 1, audio::SampleType::U8};
  if (!writer.begin(VideoCodec::Mjpeg, w, h, 10, 1, PixelFormat::I420, with_audio ? &audio_format : nullptr)) return false;
  SoftwareVideoCodec device(a);
  EncoderConfig ec;
  ec.codec = VideoCodec::Mjpeg; ec.width = w; ec.height = h; ec.input = PixelFormat::Bgra8888; ec.quality = 90;
  UniquePointer<IVideoEncoder> enc = device.create_encoder(ec);
  if (!enc) return false;
  for (uint32_t i = 0; i < frames; ++i) {
    VideoFrameBuffer frame(a);
    if (!frame.allocate({w, h, PixelFormat::Bgra8888})) return false;
    uint32_t* p = reinterpret_cast<uint32_t*>(frame.plane(0).data());
    for (uint32_t k = 0; k < w * h; ++k) p[k] = 0xFF000000 | ((10 * i + 5) << 16) | (80 << 8) | 60;
    VideoPacket packet;
    if (enc->submit(frame.frame()) != SubmitResult::Accepted || !enc->receive(&packet) || !writer.add_frame(packet.data, true)) return false;
    if (with_audio) {
      uint8_t samples[800];
      for (uint32_t k = 0; k < 800; ++k) samples[k] = (uint8_t)(128 + (k % 64) - 32);
      if (!writer.add_audio(ConstByteView(samples, 800))) return false;
    }
  }
  return writer.finish();
}

static void test_video_control() {
  TestAllocator a;
  Theme theme;
  FakeDevice dev;
  audio::AudioMixer mixer(dev, a);
  CHECK(mixer.initialize());
  {
    NoPci pci;
    hardware::SystemVideoCodecs codecs(pci, a);
    codecs.initialize();
    FixedClock clock;
    video::AviWriter clip(a);
    CHECK(make_video_clip(a, clip, 20, true));
    video::VideoPlayer player(clock, codecs, a, &mixer);
    Screen screen(a, 520, 400);
    Window w(a, screen.renderer, theme, {520, 400});
    VideoPlayerControl panel(a, player);
    panel.set_bounds({10, 10, 480, 360});
    w.add(&panel);
    w.layout();
    auto step = [&](int rounds) { for (int i = 0; i < rounds; ++i) { player.update(); mixer.pump(); dev.play_all(); panel.refresh(); } };

    // Nothing open: disabled controls, no picture.
    CHECK(!panel.play_button().enabled() && !panel.seek_slider().enabled() && !panel.volume_slider().enabled());
    CHECK(panel.view().image() == nullptr && panel.time_text().equals("00:00 / 00:00"));
    w.render();

    CHECK(player.open(clip.file()) == video::OpenResult::Ok);
    panel.refresh();
    CHECK(panel.play_button().enabled() && panel.seek_slider().enabled() && panel.volume_slider().enabled());
    CHECK(panel.view().image() != nullptr && panel.view().fitted() && panel.time_text().equals("00:00 / 00:02"));
    w.layout();
    // The picture fills the view: it is enlarged (64 x 36 into 476 x 298 is x7.4, bounded by the width).
    CHECK(panel.view().zoom_percent() > 400);
    w.render();
    const Rect2D vp = panel.view().viewport();
    const int32_t cx = 10 + vp.x + (int32_t)vp.width / 2, cy = 10 + vp.y + (int32_t)vp.height / 2;
    CHECK(near((int)((screen.px(cx, cy) >> 16) & 0xFF), 5, 6));   // frame 0

    // Play: the button says Pause, the picture and the slider follow the sound.
    click_center(w, panel.play_button());
    CHECK(player.playing() && !panel.play_button().enabled() && panel.pause_button().enabled());
    step(12);
    CHECK(panel.seek_slider().value() > 0);
    w.render();
    const int red = (int)((screen.px(cx, cy) >> 16) & 0xFF);
    CHECK(red >= 5 + 10 * (int)player.current_frame() - 6 && red <= 5 + 10 * (int)player.current_frame() + 6 && player.current_frame() > 0);

    click_center(w, panel.pause_button());
    CHECK(player.state() == video::VideoState::Paused && panel.play_button().enabled() && !panel.pause_button().enabled());
    const int64_t at = player.position_us();
    step(5);
    CHECK(player.position_us() == at);

    // Seek by clicking the slider at 3/4.
    const Point track = panel.seek_slider().window_origin();
    click(w, track.x + (int32_t)panel.seek_slider().bounds().width * 3 / 4, track.y + 12);
    CHECK(near((int)(player.position_us() / 1000), 1500, 90) && player.current_frame() >= 13 && player.current_frame() <= 16);
    panel.refresh();
    CHECK(panel.time_text().equals("00:01 / 00:02"));
    w.render();
    const int red_after = (int)((screen.px(cx, cy) >> 16) & 0xFF);
    CHECK(red_after >= 5 + 10 * (int)player.current_frame() - 6 && red_after <= 5 + 10 * (int)player.current_frame() + 6);

    // Stop: back to the start; the picture is the first one again.
    click_center(w, panel.stop_button());
    CHECK(player.state() == video::VideoState::Stopped && player.position_us() == 0 && panel.seek_slider().value() == 0);
    w.render();
    CHECK(near((int)((screen.px(cx, cy) >> 16) & 0xFF), 5, 6));

    CHECK(panel.position_label().text().equals("00:00") && panel.length_label().text().equals("00:02"));
    // Fast forward and rewind skip by ten seconds, stopping at the end and the start of the short clip.
    click_center(w, panel.forward_button());
    CHECK(player.position_us() >= player.duration_us() - 200000 && panel.position_label().text().equals("00:02"));
    click_center(w, panel.rewind_button());
    CHECK(player.position_us() == 0 && panel.position_label().text().equals("00:00"));

    // Volume and loop.
    const Point vol = panel.volume_slider().window_origin();
    click(w, vol.x + 8, vol.y + 12);
    CHECK(player.audio()->volume() < 25);
    click_center(w, panel.loop_box());
    CHECK(player.looping() && panel.loop_box().checked());
    click_center(w, panel.loop_box());
    CHECK(!player.looping());

    // The viewer's own controls still work on the picture: zoom with the wheel makes it leave fit mode.
    panel.view().set_zoom(100);
    CHECK(!panel.view().fitted());
    panel.view().fit();
    CHECK(panel.view().fitted());

    player.close();
    panel.refresh();
    CHECK(!panel.play_button().enabled() && panel.view().image() == nullptr && panel.time_text().equals("00:00 / 00:00"));
    w.render();
  }
  mixer.pump();
  CHECK(mixer.stream_count() == 0);
}


// --- ListView and the file explorer ---------------------------------------------------------------------------

static void fill_list(ListView& list, uint32_t count, uint32_t folders) {
  list.add_column("Name", 120);
  list.add_column("Size", 60, Align::Right);
  for (uint32_t i = 0; i < count; ++i) {
    char name[16];
    snprintf(name, sizeof name, "item%02u", i);
    const StringView cells[2] = {name, "1 KB"};
    list.add_item(cells, 2, i < folders ? ItemIcon::Folder : ItemIcon::File);
  }
}

static void test_list_view() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    ListView list(a);
    list.set_bounds({10, 10, 300, 100});
    w.add(&list);
    CHECK(list.add_item(nullptr, 0, ItemIcon::File) == -1);  // no columns yet
    fill_list(list, 20, 3);
    CHECK(list.add_column("Late", 40) == -1);                // not once there are items
    CHECK(list.item_count() == 20 && list.column_count() == 2 && list.item_icon(2) == ItemIcon::Folder && list.item_icon(3) == ItemIcon::File);
    w.layout();
    Counter selections, activations;
    list.on_selection_changed(selections.handler());
    list.on_item_activated(activations.handler());
    uint64_t now = 1000000;
    list.set_clock(&now);

    // Details: a row per item under the header, a vertical scroll bar because they do not all fit.
    list.set_view_mode(ViewMode::Details);
    w.layout();
    Rect2D r0, r1;
    CHECK(list.item_rect(0, &r0) && list.item_rect(1, &r1) && r1.y - r0.y == ListView::kRowHeight && r0.y == ListView::kBorder + ListView::kHeaderHeight);
    CHECK(list.vertical_scroll_bar().visible() && !list.horizontal_scroll_bar().visible());
    click(w, 10 + r1.x + 20, 10 + r1.y + 5);
    CHECK(list.selected_item() == 1 && selections.count == 1 && activations.count == 0);
    now += 100000;
    click(w, 10 + r1.x + 20, 10 + r1.y + 5);   // a second click within the interval
    CHECK(activations.count == 1);
    now += 100000;
    click(w, 10 + r1.x + 20, 10 + r1.y + 5);   // the double click was used up: this starts a new one
    CHECK(activations.count == 1);
    now += 900000;
    click(w, 10 + r1.x + 20, 10 + r1.y + 5);   // too slow
    CHECK(activations.count == 1);
    press(w, key::kDown);
    CHECK(list.selected_item() == 2);
    press(w, key::kEnter);
    CHECK(activations.count == 2);
    press(w, 0x4D);                            // End
    CHECK(list.selected_item() == 19 && list.scroll_y() > 0);
    Rect2D last;
    CHECK(list.item_rect(19, &last) && last.y >= list.body_rect().y && last.y + static_cast<int32_t>(last.height) <= list.body_rect().y + static_cast<int32_t>(list.body_rect().height));
    press(w, 0x4A);                            // Home
    CHECK(list.selected_item() == 0 && list.scroll_y() == 0);
    w.mouse_wheel(60, 60, -1);
    CHECK(list.scroll_y() == 3 * ListView::kRowHeight);
    w.render();

    // Dragging the border at a header's right edge resizes the column.
    w.mouse_move(10 + 2 + 120, 10 + 2 + 5);
    w.mouse_button(10 + 2 + 120, 10 + 2 + 5, MouseButton::Left, true);
    w.mouse_move(10 + 2 + 150, 10 + 2 + 5);
    w.mouse_button(10 + 2 + 150, 10 + 2 + 5, MouseButton::Left, false);
    CHECK(list.column_width(0) == 150);

    // List: top to bottom, then left to right, with a horizontal scroll bar.
    list.set_view_mode(ViewMode::List);
    w.layout();
    CHECK(list.scroll_x() == 0 && list.scroll_y() == 0 && list.horizontal_scroll_bar().visible() && !list.vertical_scroll_bar().visible());
    Rect2D a0, a1, a4;
    const int32_t per = list.body_rect().height / ListView::kRowHeight;
    CHECK(per >= 3 && list.item_rect(0, &a0) && list.item_rect(1, &a1) && list.item_rect(static_cast<uint32_t>(per), &a4));
    CHECK(a1.x == a0.x && a1.y - a0.y == ListView::kRowHeight && a4.x > a0.x && a4.y == a0.y);
    w.mouse_wheel_x(60, 60, 1);
    const int32_t pushed = list.scroll_x();
    CHECK(pushed > 0);
    w.mouse_wheel_x(60, 60, -1);
    CHECK(list.scroll_x() == 0);
    w.set_held_modifiers(hardware::modifier::kLeftShift);
    w.mouse_wheel(60, 60, -1);
    w.set_held_modifiers(0);
    CHECK(list.scroll_x() == pushed);
    w.mouse_wheel_x(60, 60, -1);
    list.select_item(0);
    press(w, key::kRight);
    CHECK(list.selected_item() == per);
    press(w, key::kDown);
    CHECK(list.selected_item() == per + 1);
    press(w, key::kLeft);
    CHECK(list.selected_item() == 1);
    list.select_item(19);
    Rect2D end;
    CHECK(list.item_rect(19, &end) && end.x >= 0 && end.x < 300 && list.scroll_x() > 0);
    click(w, 10 + end.x + 20, 10 + end.y + 5);
    CHECK(list.selected_item() == 19);
    w.render();

    // Icons: a grid that wraps to the width, scrolling vertically.
    list.set_view_mode(ViewMode::Icons);
    w.layout();
    list.select_item(0);
    CHECK(list.vertical_scroll_bar().visible() && !list.horizontal_scroll_bar().visible());
    Rect2D i0, i1, i3;
    CHECK(list.item_rect(0, &i0) && list.item_rect(1, &i1) && list.item_rect(3, &i3));
    CHECK(i1.x - i0.x == ListView::kIconCellWidth && i1.y == i0.y && i3.x == i0.x && i3.y - i0.y == ListView::kIconCellHeight);
    press(w, key::kDown);
    CHECK(list.selected_item() == 3);
    press(w, key::kRight);
    CHECK(list.selected_item() == 4);
    click(w, 10 + i1.x + 40, 10 + i1.y + 20);
    CHECK(list.selected_item() == 1);
    click(w, 10 + 290, 10 + 90);               // not on an item: nothing selected
    w.render();
    list.select_item(19);
    w.render();
    CHECK(list.scroll_y() > 0);

    // Switching back and clearing.
    list.set_view_mode(ViewMode::Details);
    list.clear_items();
    CHECK(list.item_count() == 0 && list.selected_item() == -1 && list.scroll_y() == 0 && !list.vertical_scroll_bar().visible());
    w.render();
  }
  CHECK(a.live == 0);
}

static void make_file(filesystem::IFileSystem& fs, const char* path, const char* text) {
  UniquePointer<filesystem::IFile> file;
  uint64_t written = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
  CHECK(file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text), strlen(text)), &written) == filesystem::Status::Ok && written == strlen(text));
}

struct EjectProbe {
  char volume[64] = {};
  int calls = 0;
  const char* answer = "ejected";
};
static const char* probe_eject(void* context, StringView volume, bool*) {
  EjectProbe* p = static_cast<EjectProbe*>(context);
  ++p->calls;
  const uint64_t n = volume.size() < sizeof p->volume - 1 ? volume.size() : sizeof p->volume - 1;
  memcpy(p->volume, volume.data(), n);
  p->volume[n] = 0;
  return p->answer;
}

// A filesystem that locks the folders of the "Network" tree until it has been given the right password, like a server that wants a login.
struct LockedNetworkFs final : filesystem::IFileSystem {
  explicit LockedNetworkFs(filesystem::RamFileSystem& inner) : ram(inner) {}
  filesystem::RamFileSystem& ram;
  bool unlocked = false;
  const char* locked_prefix = "/Network/srv";
  filesystem::Status failure = filesystem::Status::LoginRequired;
  filesystem::FileSystemInfo info() const override { return ram.info(); }
  filesystem::Status gate(StringView path) const { return path.starts_with(StringView(locked_prefix)) && !unlocked ? failure : filesystem::Status::Ok; }
  filesystem::Status open_file(StringView p, filesystem::OpenMode m, UniquePointer<filesystem::IFile>* f) override { return ram.open_file(p, m, f); }
  filesystem::Status open_directory(StringView p, UniquePointer<filesystem::IDirectory>* d) override {
    const filesystem::Status g = gate(p);
    return g != filesystem::Status::Ok ? g : ram.open_directory(p, d);
  }
  filesystem::Status stat(StringView p, filesystem::DirectoryEntry* e) override { return ram.stat(p, e); }
  filesystem::Status create_directory(StringView p) override { return ram.create_directory(p); }
  filesystem::Status remove(StringView p) override { return ram.remove(p); }
  filesystem::Status rename(StringView a, StringView b) override { return ram.rename(a, b); }
  filesystem::Status flush() override { return ram.flush(); }
};

struct LoginRecord {
  LockedNetworkFs* fs = nullptr;
  int calls = 0;
  std::string server, user, password;
};
static bool record_login(void* context, StringView server, StringView user, StringView password) {
  auto* r = static_cast<LoginRecord*>(context);
  ++r->calls;
  r->server.assign(server.data(), server.size());
  r->user.assign(user.data(), user.size());
  r->password.assign(password.data(), password.size());
  r->fs->unlocked = r->password == "secret";
  return true;
}

static void test_explorer_network() {
  TestAllocator a;
  {
    filesystem::RamFileSystem ram(a);
    CHECK(ram.create_directory("/Network") == filesystem::Status::Ok && ram.create_directory("/Network/srv") == filesystem::Status::Ok);
    CHECK(ram.create_directory("/Network/srv/share") == filesystem::Status::Ok && ram.create_directory("/Network/srv/share/docs") == filesystem::Status::Ok);
    make_file(ram, "/Network/srv/share/a.txt", "hello");
    LockedNetworkFs fs(ram);
    LoginRecord record;
    record.fs = &fs;

    // Addresses: smb:// and UNC forms become paths in the tree; a login in the address comes out separately.
    {
      String path(a), user(a), password(a);
      using desktop::FileExplorer;
      CHECK(FileExplorer::parse_network_address(a, "smb://srv/share/docs", &path, &user, &password) && path.view().equals("/Network/srv/share/docs") && user.empty());
      CHECK(FileExplorer::parse_network_address(a, "SMB://srv", &path, &user, &password) && path.view().equals("/Network/srv"));
      CHECK(FileExplorer::parse_network_address(a, "smb://", &path, &user, &password) && path.view().equals("/Network"));
      CHECK(FileExplorer::parse_network_address(a, "smb://srv:4455//share///docs/", &path, &user, &password) && path.view().equals("/Network/srv:4455/share/docs"));
      CHECK(FileExplorer::parse_network_address(a, "smb://al%40ice:p%3Ass@srv/share", &path, &user, &password) && path.view().equals("/Network/srv/share") && user.view().equals("al@ice") && password.view().equals("p:ss"));
      CHECK(FileExplorer::parse_network_address(a, "smb://bob@srv/share", &path, &user, &password) && user.view().equals("bob") && password.empty());
      CHECK(FileExplorer::parse_network_address(a, "\\\\srv\\share\\docs", &path, &user, &password) && path.view().equals("/Network/srv/share/docs"));
      CHECK(!FileExplorer::parse_network_address(a, "/Network/srv", &path, &user, &password) && !FileExplorer::parse_network_address(a, "http://srv/", &path, &user, &password));
    }

    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::FileExplorer ex(a);
    ex.set_file_system(&fs);
    ex.set_login_handler(record_login, &record);
    CHECK(mgr.add_window(&ex));
    w.layout();
    desktop::CredentialsDialog& dialog = ex.credentials_dialog();

    // A locked server asks for a login; a wrong password asks again, saying so; the right one opens the folder.
    CHECK(!ex.go_to("smb://srv/share") && dialog.showing() && dialog.server().equals("srv") && dialog.note_label().text().empty());
    CHECK(ex.path().equals("/") && dialog.modal() && w.focus() == &dialog.user_box());
    dialog.user_box().set_text("alice");
    w.set_focus(&dialog.password_box());
    dialog.password_box().set_text("wrong");
    CHECK(dialog.password_box().password());
    fs.failure = filesystem::Status::LoginFailed;   // (what the server answers to a wrong login)
    click_center(w, dialog.ok_button());
    CHECK(record.calls == 1 && record.server == "srv" && record.user == "alice" && record.password == "wrong");
    CHECK(dialog.showing() && dialog.user().equals("alice") && dialog.note_label().text().size() > 8 && dialog.note_label().text().first(8).equals("The user"));
    dialog.password_box().set_text("secret");
    press(w, key::kEnter);
    CHECK(!dialog.showing() && record.calls == 2 && record.password == "secret" && dialog.password().empty());
    CHECK(ex.path().equals("/Network/srv/share") && ex.view().item_count() == 2);
    // Cancel hands nothing over.
    fs.unlocked = false;
    fs.failure = filesystem::Status::LoginRequired;
    CHECK(!ex.go_to("smb://srv/share/docs") && dialog.showing());
    click_center(w, dialog.cancel_button());
    CHECK(!dialog.showing() && record.calls == 2 && ex.path().equals("/Network/srv/share"));
    // A login written in the address goes straight to the handler.
    CHECK(ex.go_to("smb://carol:secret@srv/share/docs") && record.calls == 3 && record.user == "carol" && ex.path().equals("/Network/srv/share/docs"));
    // Typing the address in the address bar works the same, and so does the menu's way in.
    fs.unlocked = true;
    ex.address_bar().begin_edit();
    ex.address_bar().edit_box().set_text("smb://srv/share");
    w.set_focus(&ex.address_bar().edit_box());
    press(w, key::kEnter);
    CHECK(ex.path().equals("/Network/srv/share"));
    ex.address_bar().begin_edit("smb://");
    CHECK(ex.address_bar().editing() && ex.address_bar().edit_box().text().equals("smb://"));
    press(w, key::kEscape);
    // Other kinds of failure are told as errors, not asked for a login.
    fs.unlocked = false;
    fs.failure = filesystem::Status::Network;
    ex.address_bar().begin_edit();
    ex.address_bar().edit_box().set_text("smb://srv/other");
    w.set_focus(&ex.address_bar().edit_box());
    press(w, key::kEnter);
    CHECK(!dialog.showing() && ex.status_label().text().find("could not be opened because the server could not be reached") != StringView::npos);
    mgr.remove_window(&ex);
  }
  CHECK(a.live == 0);
}

// NFS: its own folder, addresses with user and group ids, and a dialog that asks for ids instead of a password.
static bool record_nfs_login(void* context, StringView server, StringView uid, StringView gid) {
  auto* r = static_cast<LoginRecord*>(context);
  ++r->calls;
  r->server.assign(server.data(), server.size());
  r->user.assign(uid.data(), uid.size());
  r->password.assign(gid.data(), gid.size());
  r->fs->unlocked = r->user == "1000";
  return true;
}

static void test_explorer_nfs() {
  TestAllocator a;
  {
    using desktop::FileExplorer;
    String path(a), user(a), password(a);
    CHECK(FileExplorer::parse_network_address(a, "nfs://srv/export/data", &path, &user, &password) && path.view().equals("/NFS/srv/export/data") && user.empty());
    CHECK(FileExplorer::parse_network_address(a, "NFS://srv:2049//export///data/", &path, &user, &password) && path.view().equals("/NFS/srv:2049/export/data"));
    CHECK(FileExplorer::parse_network_address(a, "nfs://", &path, &user, &password) && path.view().equals("/NFS"));
    CHECK(FileExplorer::parse_network_address(a, "nfs://1000:100@srv/export", &path, &user, &password) && path.view().equals("/NFS/srv/export") && user.view().equals("1000") && password.view().equals("100"));
    CHECK(!FileExplorer::parse_network_address(a, "/NFS/srv", &path, &user, &password));

    filesystem::RamFileSystem ram(a);
    CHECK(ram.create_directory("/NFS") == filesystem::Status::Ok && ram.create_directory("/NFS/srv") == filesystem::Status::Ok);
    CHECK(ram.create_directory("/NFS/srv/export") == filesystem::Status::Ok && ram.create_directory("/NFS/srv/export/data") == filesystem::Status::Ok);
    make_file(ram, "/NFS/srv/export/data/a.txt", "hello");
    LockedNetworkFs fs(ram);
    fs.locked_prefix = "/NFS/srv";
    fs.failure = filesystem::Status::AccessDenied;
    LoginRecord record;
    record.fs = &fs;

    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::FileExplorer ex(a);
    ex.set_file_system(&fs);
    ex.set_nfs_login_handler(record_nfs_login, &record);
    CHECK(mgr.add_window(&ex));
    w.layout();
    desktop::CredentialsDialog& dialog = ex.credentials_dialog();

    // Denied: the dialog asks for ids (65534 to start with, in plain text) and says why; other ids open the folder.
    CHECK(!ex.go_to("nfs://srv/export/data") && dialog.showing() && dialog.server().equals("srv"));
    CHECK(dialog.user().equals("65534") && dialog.password().equals("65534") && !dialog.password_box().password());
    CHECK(dialog.note_label().text().size() > 6 && dialog.note_label().text().first(6).equals("Access"));
    dialog.user_box().set_text("1000");
    dialog.password_box().set_text("100");
    click_center(w, dialog.ok_button());
    CHECK(!dialog.showing() && record.calls == 1 && record.server == "srv" && record.user == "1000" && record.password == "100");
    CHECK(ex.path().equals("/NFS/srv/export/data") && ex.view().item_count() == 1);
    // Ids in the address go straight to the handler.
    fs.unlocked = false;
    CHECK(ex.go_to("nfs://1000:5@srv/export") && record.calls == 2 && record.password == "5" && ex.path().equals("/NFS/srv/export"));
    // The next sign-in remembers what was typed.
    fs.unlocked = false;
    CHECK(!ex.go_to("nfs://srv/export/data") && dialog.showing() && dialog.user().equals("1000") && dialog.password().equals("100"));
    click_center(w, dialog.cancel_button());
    CHECK(!dialog.showing() && record.calls == 2);
    mgr.remove_window(&ex);
  }
  CHECK(a.live == 0);
}

// SFTP and FTPS: their own folders and addresses, signed in to with a user name and a password.
static void test_explorer_sftp_ftps() {
  TestAllocator a;
  {
    using desktop::FileExplorer;
    String path(a), user(a), password(a);
    CHECK(FileExplorer::parse_network_address(a, "sftp://srv/home/me", &path, &user, &password) && path.view().equals("/SFTP/srv/home/me") && user.empty());
    CHECK(FileExplorer::parse_network_address(a, "SFTP://me:p%40ss@srv:2222/", &path, &user, &password) && path.view().equals("/SFTP/srv:2222") && user.view().equals("me") && password.view().equals("p@ss"));
    CHECK(FileExplorer::parse_network_address(a, "ftps://srv/pub//docs/", &path, &user, &password) && path.view().equals("/FTPS/srv/pub/docs"));
    CHECK(FileExplorer::parse_network_address(a, "ftps://srv:990", &path, &user, &password) && path.view().equals("/FTPS/srv:990"));
    CHECK(FileExplorer::parse_network_address(a, "sftp://", &path, &user, &password) && path.view().equals("/SFTP"));
    CHECK(!FileExplorer::parse_network_address(a, "ftp://srv/", &path, &user, &password) && !FileExplorer::parse_network_address(a, "/SFTP/srv", &path, &user, &password));

    for (int round = 0; round < 2; ++round) {
      const bool sftp = round == 0;
      const char* folder = sftp ? "SFTP" : "FTPS";
      filesystem::RamFileSystem ram(a);
      String base(a);
      base.append("/");
      base.append(folder);
      CHECK(ram.create_directory(base.view()) == filesystem::Status::Ok);
      base.append("/srv");
      CHECK(ram.create_directory(base.view()) == filesystem::Status::Ok);
      String file(a);
      file.assign(base.view());
      file.append("/a.txt");
      make_file(ram, file.c_str(), "hello");
      LockedNetworkFs fs(ram);
      fs.locked_prefix = sftp ? "/SFTP/srv" : "/FTPS/srv";
      fs.failure = filesystem::Status::LoginRequired;
      LoginRecord record;
      record.fs = &fs;

      Screen screen(a, 640, 480);
      Theme theme;
      Window w(a, screen.renderer, theme, {640, 480});
      WindowManager mgr(a);
      mgr.set_dock(DockStyle::Fill);
      w.add(&mgr);
      desktop::FileExplorer ex(a);
      ex.set_file_system(&fs);
      if (sftp) ex.set_sftp_login_handler(record_login, &record);
      else ex.set_ftps_login_handler(record_login, &record);
      CHECK(mgr.add_window(&ex));
      w.layout();
      desktop::CredentialsDialog& dialog = ex.credentials_dialog();
      CHECK(!ex.go_to(sftp ? "sftp://srv" : "ftps://srv") && dialog.showing() && dialog.server().equals("srv") && dialog.password_box().password());
      dialog.user_box().set_text("alice");
      dialog.password_box().set_text("secret");
      click_center(w, dialog.ok_button());
      CHECK(!dialog.showing() && record.calls == 1 && record.server == "srv" && record.user == "alice" && record.password == "secret");
      CHECK(ex.path().equals(sftp ? "/SFTP/srv" : "/FTPS/srv") && ex.view().item_count() == 1);
      fs.unlocked = false;
      fs.failure = filesystem::Status::UntrustedHost;
      CHECK(!ex.go_to(sftp ? "sftp://srv/" : "ftps://srv/") && !dialog.showing() && record.calls == 1);   // (an untrusted server is not a reason to ask for a login)
      mgr.remove_window(&ex);
    }
  }
  CHECK(a.live == 0);
}

static void test_file_explorer() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/docs") == filesystem::Status::Ok);
    CHECK(fs.create_directory("/Apps") == filesystem::Status::Ok);
    CHECK(fs.create_directory("/docs/old") == filesystem::Status::Ok);
    make_file(fs, "/readme", "hello");
    make_file(fs, "/b.txt", "12345678901");
    make_file(fs, "/a.bin", "x");
    make_file(fs, "/docs/note.md", "# hi");

    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::FileExplorer ex(a);
    uint64_t now = 0;
    ex.set_clock(&now);
    ex.set_file_system(nullptr);
    CHECK(ex.status_label().text().equals("No storage available") && ex.view().item_count() == 0);
    ex.set_file_system(&fs);
    CHECK(mgr.add_window(&ex));
    w.layout();

    auto name_of = [&](uint32_t i) {
      String s(a);
      ex.view().item_text(i, 0, &s);
      return s;
    };
    auto cell_of = [&](uint32_t i, uint32_t column) {
      String s(a);
      ex.view().item_text(i, column, &s);
      return s;
    };
    // Folders first, then files, each by name without regard to case.
    CHECK(ex.path().equals("/") && ex.view().item_count() == 5);
    CHECK(name_of(0).view().equals("Apps") && name_of(1).view().equals("docs") && name_of(2).view().equals("a.bin") &&
          name_of(3).view().equals("b.txt") && name_of(4).view().equals("readme"));
    CHECK(ex.view().item_icon(1) == ItemIcon::Folder && ex.view().item_icon(2) == ItemIcon::File);
    CHECK(cell_of(3, 1).view().equals("11 B") && cell_of(3, 2).view().equals("Text Document") && cell_of(2, 2).view().equals("BIN File") && cell_of(4, 2).view().equals("File") && cell_of(0, 2).view().equals("Folder") && cell_of(0, 1).empty());
    CHECK(ex.status_label().text().equals("5 items"));
    CHECK(ex.address_bar().path().equals("/") && ex.address_bar().segment_count() == 1 && ex.details_item()->checked() && ex.view().view_mode() == ViewMode::Details);

    // The three views are chosen with the toolbar's buttons.
    CHECK(choose(w, ex.menu_bar(), "View", "List"));
    CHECK(ex.view().view_mode() == ViewMode::List && !ex.details_item()->checked() && ex.list_item()->checked());
    CHECK(choose(w, ex.menu_bar(), "View", "Icons"));
    CHECK(ex.view().view_mode() == ViewMode::Icons);
    w.layout();
    w.render();
    ex.set_view_mode(ViewMode::Details);
    CHECK(ex.view().view_mode() == ViewMode::Details && ex.details_item()->checked() && !ex.icons_item()->checked());

    // A file is passed on, not opened as a folder.
    Counter opened;
    ex.on_file_opened(opened.handler());
    w.set_focus(&ex.view());
    ex.view().select_item(3);
    press(w, key::kEnter);
    CHECK(opened.count == 1 && ex.opened_file().equals("/b.txt") && ex.path().equals("/"));
    {
      kernel::Clipboard cb(a);                  // Ctrl+C puts the selected item's full path on the clipboard
      w.set_clipboard(&cb);
      press(w, key::kA + 2, modifier::kLeftControl);
      String copied(a);
      CHECK(cb.get_text(&copied) && copied.view().equals("/b.txt") && ex.status_label().text().equals("Copied \"b.txt\". Paste it where the copy should go."));
      w.set_clipboard(nullptr);
    }

    // Opening a folder: Enter on it, a double click, then Up and Backspace go back.
    w.set_focus(&ex.view());
    ex.view().select_item(1);
    CHECK(ex.status_label().text().equals("5 items  |  docs"));
    press(w, key::kEnter);
    CHECK(ex.path().equals("/docs") && ex.view().item_count() == 2 && name_of(0).view().equals("old") && name_of(1).view().equals("note.md"));
    CHECK(ex.address_bar().path().equals("/docs") && ex.address_bar().segment_count() == 2 && ex.view().selected_item() == -1);
    CHECK(ex.status_label().text().equals("2 items"));
    ex.view().select_item(1);
    CHECK(ex.status_label().text().equals("2 items  |  note.md, 4 B"));
    press(w, key::kEnter);                      // a file: nothing opens
    CHECK(ex.path().equals("/docs"));
    // Clicking the root in the address bar goes back there.
    {
      const Point bar = ex.address_bar().window_origin();
      const BreadcrumbBar::Segment root = ex.address_bar().segment(0);
      click(w, bar.x + root.x + 4, bar.y + 12);
    }
    CHECK(ex.path().equals("/") && ex.view().item_count() == 5 && ex.address_bar().segment_count() == 1);
    // Typing a path: click after the last folder, type, Enter; a path that does not exist is refused.
    {
      const Point bar = ex.address_bar().window_origin();
      const uint32_t width = ex.address_bar().bounds().width;
      click(w, bar.x + static_cast<int32_t>(width) - 6, bar.y + 12);
      CHECK(ex.address_bar().editing() && w.focus() == &ex.address_bar().edit_box());
      ex.address_bar().edit_box().set_text("/docs/old");
      press(w, key::kEnter);
      CHECK(!ex.address_bar().editing() && ex.path().equals("/docs/old") && ex.address_bar().segment_count() == 3);
      ex.address_bar().begin_edit();
      ex.address_bar().edit_box().set_text("/nowhere");
      press(w, key::kEnter);
      CHECK(ex.path().equals("/docs/old") && ex.status_label().text().equals("\"/nowhere\" could not be opened because it could not be found. It may have been moved, renamed or deleted."));
      press(w, key::kA + 11, modifier::kLeftControl);   // Ctrl+L, from anywhere in the window
      CHECK(ex.address_bar().editing());
      press(w, key::kEscape);
      CHECK(!ex.address_bar().editing());
      CHECK(ex.go_up() && ex.go_up() && ex.path().equals("/"));
      w.set_focus(&ex.view());
    }
    Rect2D row;
    CHECK(ex.view().item_rect(1, &row));
    const Point origin = ex.view().window_origin();
    now = 5000000;
    click(w, origin.x + row.x + 30, origin.y + row.y + 5);
    now += 200000;
    click(w, origin.x + row.x + 30, origin.y + row.y + 5);
    CHECK(ex.path().equals("/docs"));
    ex.view().select_item(0);
    press(w, key::kEnter);
    CHECK(ex.path().equals("/docs/old") && ex.view().item_count() == 0);
    press(w, key::kBackspace);
    CHECK(ex.path().equals("/docs"));
    CHECK(ex.go_up() && ex.path().equals("/") && !ex.go_up());
    CHECK(!ex.open_folder("/missing") && ex.path().equals("/"));

    // refresh() reads the folder again: a new file shows up, and a folder that has vanished is replaced by the nearest one above it that is there
    CHECK(ex.refresh() && ex.view().item_count() == 5);
    make_file(fs, "/c.txt", "new");
    CHECK(ex.refresh() && ex.view().item_count() == 6 && ex.path().equals("/"));
    CHECK(ex.open_folder("/docs/old") && ex.path().equals("/docs/old"));
    CHECK(fs.remove("/docs/old") == filesystem::Status::Ok);
    CHECK(ex.refresh() && ex.path().equals("/docs") && ex.view().item_count() == 1);
    CHECK(fs.remove("/docs/note.md") == filesystem::Status::Ok && fs.remove("/docs") == filesystem::Status::Ok);
    CHECK(ex.refresh() && ex.path().equals("/") && ex.view().item_count() == 5);
    // New Folder / New File: unique names, the new item is selected
    {
      filesystem::DirectoryEntry made;
      CHECK(ex.new_folder() && fs.stat("/New Folder", &made) == filesystem::Status::Ok && made.type == filesystem::NodeType::Directory);
      CHECK(ex.new_folder() && fs.stat("/New Folder 2", &made) == filesystem::Status::Ok);
      CHECK(ex.new_file() && fs.stat("/New Text Document.txt", &made) == filesystem::Status::Ok && made.type == filesystem::NodeType::File && made.size == 0);
      CHECK(ex.new_file() && fs.stat("/New Text Document 2.txt", &made) == filesystem::Status::Ok);
      CHECK(ex.view().item_count() == 9 && ex.view().selected_item() >= 0);
      // The new item's name is open for editing; typing a name and pressing Enter renames it.
      CHECK(ex.view().renaming());
      ex.view().rename_box().set_text("Projects");
      press(w, key::kEnter);
      CHECK(!ex.view().renaming() && fs.stat("/Projects", &made) == filesystem::Status::Ok && fs.stat("/New Text Document 2.txt", &made) == filesystem::Status::NotFound);
      CHECK(ex.view().selected_item() >= 0);
      // Escape drops an edit; a taken or empty name is refused and nothing changes.
      CHECK(ex.rename_selected() && ex.view().renaming());
      ex.view().rename_box().set_text("zzz");
      press(w, key::kEscape);
      CHECK(!ex.view().renaming() && fs.stat("/zzz", &made) == filesystem::Status::NotFound);
      CHECK(!ex.rename_item("Projects", "New Folder 2") && ex.status_label().text().equals("\"Projects\" could not be renamed because that name is already used. Choose another name."));
      CHECK(!ex.rename_item("Projects", "a/b") && ex.rename_item("Projects", "") && fs.stat("/Projects", &made) == filesystem::Status::Ok);   // (nothing typed: the name stays, without a message)
      CHECK(ex.rename_item("Projects", "Projects") && ex.rename_item("Projects", "  Work  ") && fs.stat("/Work", &made) == filesystem::Status::Ok);
      CHECK(fs.rename("/Work", "/New Text Document 2.txt") == filesystem::Status::Ok);
      // Delete asks first: Cancel keeps the item, Delete removes a folder with its contents.
      CHECK(fs.create_directory("/New Folder/inner") == filesystem::Status::Ok);
      make_file(fs, "/New Folder/inner/f.txt", "x");
      CHECK(ex.refresh());
      for (uint32_t i = 0; i < ex.view().item_count(); ++i) { String t(a); ex.view().item_text(i, 0, &t); if (t.view().equals("New Folder")) ex.view().select_item(static_cast<int32_t>(i)); }
      CHECK(ex.delete_selected() && ex.delete_dialog().showing());
      ex.delete_dialog().decline_button().click();
      CHECK(!ex.delete_dialog().showing() && fs.stat("/New Folder", &made) == filesystem::Status::Ok);
      CHECK(ex.delete_selected());
      ex.delete_dialog().accept_button().click();
      CHECK(!ex.delete_dialog().showing() && fs.stat("/New Folder", &made) == filesystem::Status::NotFound);
      CHECK(fs.create_directory("/New Folder") == filesystem::Status::Ok);
      CHECK(ex.refresh());
      CHECK(fs.remove("/New Folder") == filesystem::Status::Ok && fs.remove("/New Folder 2") == filesystem::Status::Ok);
      CHECK(fs.remove("/New Text Document.txt") == filesystem::Status::Ok && fs.remove("/New Text Document 2.txt") == filesystem::Status::Ok);
      CHECK(ex.refresh() && ex.view().item_count() == 5);
    }
    // File > Eject: the selected folder at the root, else the folder of the path's first component; the answer goes to the status bar
    {
      EjectProbe probe;
      ex.set_eject_handler(probe_eject, &probe);
      CHECK(ex.open_folder("/"));
      ex.menu_bar().open_menu(0);   // with no drive selected there is nothing to eject: the command is unavailable (and says nothing)
      CHECK(!ex.menu_bar().find_item("File", "Eject")->enabled() && !ex.eject_selected() && probe.calls == 0);
      w.close_popup();
      ex.view().select_item(0);   // a folder (Apps)
      CHECK(ex.eject_selected() && probe.calls == 1 && strcmp(probe.volume, "Apps") == 0 && ex.status_label().text().equals("ejected"));
      CHECK(ex.open_folder("/Apps") && ex.eject_selected() && probe.calls == 2 && strcmp(probe.volume, "Apps") == 0);
      probe.answer = nullptr;
      CHECK(ex.eject_selected() && probe.calls == 3);
      ex.set_eject_handler(nullptr, nullptr);
      CHECK(!ex.eject_selected() && probe.calls == 3);
      ex.open_folder("/");
    }
    desktop::FileExplorer detached(a);
    CHECK(!detached.refresh());
    w.render();
    mgr.remove_window(&ex);
  }
  CHECK(a.live == 0);
}

// --- Task manager ----------------------------------------------------------------------------------------------

struct FakeMonitor final : desktop::ISystemMonitor {
  uint64_t core_busy[2] = {0, 0}, core_idle[2] = {0, 0};
  uint64_t worker_ticks = 0, idle_ticks[2] = {0, 0};
  bool second_thread = true;
  uint64_t free_bytes = 512ull << 20;
  uint32_t ticks_per_second() const override { return 1000; }
  uint32_t core_total = 3;       // (cores beyond the third are all online and idle)
  uint32_t core_count() const override { return core_total; }
  bool core(uint32_t i, desktop::TaskCore* out) override {
    if (i >= core_total) return false;
    *out = desktop::TaskCore();
    out->online = core_total > 3 || i < 2;
    if (i >= 3) { out->idle_ticks = 1000; return true; }
    out->efficiency = i == 1;
    if (i < 2) { out->busy_ticks = core_busy[i]; out->idle_ticks = core_idle[i]; }
    return true;
  }
  uint32_t threads(desktop::TaskThread* out, uint32_t capacity) override {
    uint32_t n = 0;
    auto put = [&](uint64_t id, const char* name, desktop::TaskState state, bool idle, int32_t core, uint64_t ticks) {
      if (n >= capacity) return;
      out[n] = desktop::TaskThread();
      out[n].id = id;
      strncpy(out[n].name, name, sizeof out[n].name - 1);
      out[n].state = state; out[n].idle = idle; out[n].core = core; out[n].cpu_ticks = ticks;
      ++n;
    };
    put(1, "main", desktop::TaskState::Blocked, false, -1, 5);
    put(0, "idle", desktop::TaskState::Running, true, 0, 0);
    if (second_thread) put(7, "worker", desktop::TaskState::Running, false, 1, worker_ticks);
    return n;
  }
  uint64_t program_ticks = 0;
  uint64_t program_gpu_ns = 0;
  bool program_running = true;
  uint32_t terminate_calls = 0;
  uint64_t terminated_pid = 0;
  bool terminate_process(uint64_t pid) override {
    ++terminate_calls;
    terminated_pid = pid;
    if (pid != 100 || !program_running) return false;
    program_running = false;
    return true;
  }
  uint32_t processes(desktop::TaskProcess* out, uint32_t capacity) override {
    if (!program_running || capacity == 0) return 0;
    out[0] = desktop::TaskProcess();
    out[0].id = 100;
    strncpy(out[0].name, "hello.exe", sizeof out[0].name - 1);
    out[0].windows = true;
    out[0].state = desktop::TaskState::Running;
    out[0].threads = 2;
    out[0].cpu_ticks = program_ticks;
    out[0].memory_bytes = 3ull << 20;
    out[0].gpu_time_ns = program_gpu_ns;
    return 1;
  }
  desktop::TaskMemory memory() override { return {1ull << 30, free_bytes}; }
  int32_t cpu_temp = 62500;
  desktop::TaskGpu gpu_info;
  desktop::TaskBattery battery_info;
  desktop::TaskBattery battery() override { return battery_info; }
  desktop::TaskNpu npu_info;
  desktop::TaskNpu npu() override { return npu_info; }
  int32_t cpu_temperature_millicelsius() override { return cpu_temp; }
  int32_t fan = -1;
  int32_t fan_rpm() override { return fan; }
  desktop::TaskGpu gpu() override { return gpu_info; }
};

// The NPU meter of the Performance tab: there only when the machine has an NPU, and the share of time it was computing since the last update.
static void test_computer_manager_npu() {
  TestAllocator a;
  {
    FakeMonitor mon;
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::ComputerManager tm(a);
    tm.set_monitor(&mon);
    CHECK(mgr.add_window(&tm));
    w.layout();
    tm.update(1000000);
    CHECK(!tm.npu_row_visible());                       // no NPU: no meter
    mon.npu_info.present = true;
    mon.npu_info.busy_us = 500000;
    tm.update(2000000);
    CHECK(tm.npu_row_visible() && tm.npu_label().text().equals("Not available"));   // the first sample has nothing to compare with
    mon.npu_info.busy_us = 1250000;                     // 750 ms busy in the 1 s since the last update
    tm.update(3000000);
    CHECK(tm.npu_label().text().equals("75%") && tm.npu_meter().level() == 75);
    tm.update(4000000);                                 // idle since
    CHECK(tm.npu_label().text().equals("0%") && tm.npu_meter().level() == 0);
    mon.npu_info.busy_us = 9000000;                     // (more than the time that passed cannot be more than all of it)
    tm.update(5000000);
    CHECK(tm.npu_label().text().equals("100%") && tm.npu_meter().level() == 100);
    mon.npu_info.present = false;
    tm.update(6000000);
    CHECK(!tm.npu_row_visible());
  }
  CHECK(a.live == 0);
}

// The Usermode tab: one row per program with its type, threads, share of the processor since the last update, and memory.
static void test_computer_manager_usermode() {
  TestAllocator a;
  {
    FakeMonitor mon;
    desktop::ComputerManager tm(a);
    tm.set_monitor(&mon);
    String cell(a);
    tm.update(1000000);
    CHECK(tm.process_grid().row_count() == 1 && tm.process_load_tenths(100) == 0 && tm.process_load_tenths(7) == -1);
    CHECK(tm.process_cell(0, 0, &cell) && cell.view().equals("100"));
    CHECK(tm.process_cell(0, 1, &cell) && cell.view().equals("hello.exe"));
    CHECK(tm.process_cell(0, 2, &cell) && cell.view().equals("Windows"));
    CHECK(tm.process_cell(0, 3, &cell) && cell.view().equals("Running"));
    CHECK(tm.process_cell(0, 4, &cell) && cell.view().equals("2"));
    CHECK(tm.process_cell(0, 7, &cell) && cell.view().equals("3.0 MB"));
    CHECK(tm.process_cell(0, 6, &cell) && cell.view().equals("0.0"));
    mon.program_ticks = 500;
    mon.program_gpu_ns = 250'000'000;   // a quarter of the second its GPU work took
    tm.update(2000000);            // 500 of the 1000 ticks one core counts in a second
    CHECK(tm.process_load_tenths(100) == 500 && tm.process_cell(0, 5, &cell) && cell.view().equals("50.0"));
    CHECK(tm.process_cell(0, 6, &cell) && cell.view().equals("25.0"));
    mon.program_gpu_ns += 5'000'000'000ull;   // (more than the time that passed - two adapters, say - reads as all of it)
    tm.update(3000000);
    CHECK(tm.process_cell(0, 6, &cell) && cell.view().equals("100.0"));
    mon.program_running = false;   // the program ended
    tm.update(4000000);
    CHECK(tm.process_grid().row_count() == 0 && tm.process_load_tenths(100) == -1);
  }
  CHECK(a.live == 0);
  // Right-clicking a program offers End (with Copy Row above it): it asks first, Cancel is the default answer, and only End ends the program.
  {
    FakeMonitor mon;
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::ComputerManager tm(a);
    MessageDialog confirm(a);
    tm.set_monitor(&mon);
    tm.set_confirm_dialog(&confirm);
    CHECK(mgr.add_window(&tm));
    CHECK(choose(w, tm.menu_bar(), "View", "Programs") && tm.tabs().selected_page() == 3);
    w.layout();
    tm.update(1000000);
    const Point origin = tm.process_grid().window_origin();
    const Rect2D body = tm.process_grid().body_rect();
    const int32_t row_x = origin.x + 30, row_y = origin.y + body.y + DataGrid::kRowHeight / 2;
    CHECK(tm.process_grid().selected_row() == -1);
    right_click(w, row_x, row_y);   // (a right click on a row selects it)
    CHECK(w.popup() && tm.process_grid_menu().open() && tm.process_grid().selected_row() == 0 &&
          tm.process_grid_menu().find_item("Copy Row") && tm.process_grid_menu().find_item("End"));
    // End asks first; Cancel and Escape leave the program running.
    CHECK(click_popup_item(w, &tm.process_grid_menu().menu(), "End"));
    CHECK(confirm.showing() && confirm.default_choice() == MessageDialog::Choice::Decline && mon.terminate_calls == 0);
    confirm.decline_button().click();
    CHECK(!confirm.showing() && mon.terminate_calls == 0 && tm.process_grid().row_count() == 1);
    tm.process_grid().select_row(0);
    right_click(w, row_x, row_y);
    CHECK(w.popup() && tm.process_grid_menu().open() && click_popup_item(w, &tm.process_grid_menu().menu(), "End"));
    CHECK(confirm.showing() && mon.terminate_calls == 0);
    confirm.accept_button().click();
    CHECK(!confirm.showing() && mon.terminate_calls == 1 && mon.terminated_pid == 100);
    tm.update(2000000);
    CHECK(tm.process_grid().row_count() == 0);
    w.render();
    mgr.remove_window(&tm);
  }
  CHECK(a.live == 0);
}

static void test_computer_manager() {
  TestAllocator a;
  {
    FakeMonitor mon;
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::ComputerManager tm(a);
    tm.update(1000000);
    CHECK(tm.info_label().text().equals("No information about the system is available."));
    tm.set_monitor(&mon);
    CHECK(mgr.add_window(&tm));
    w.layout();

    tm.update(1000000);   // first sample: no load yet, but memory and the threads are there
    CHECK(tm.grid().row_count() == 3 && tm.cpu_label().text().equals("0%"));
    CHECK(tm.memory_label().text().equals("512.0 MB / 1.0 GB") && tm.memory_meter().level() == 50);
    CHECK(tm.info_label().text().equals("Threads: 3   Cores: 2   Uptime: 00:00:01"));
    CHECK(tm.core_meter(0) && tm.core_meter(1) && !tm.core_meter(2) && tm.core_label(0)->text().equals("0%"));
    CHECK(tm.tabs().page_count() == 5 && tm.tabs().page_title(0).equals("Threads") && tm.tabs().page_title(1).equals("Performance") && tm.tabs().page_title(2).equals("Hardware") && tm.tabs().page_title(3).equals("Programs") && tm.tabs().page_title(4).equals("Preferences") && tm.tabs().selected_page() == 0);

    // The GPU, its memory and the temperatures: unknown figures read n/a, known ones fill their meters.
    CHECK(tm.gpu_label().text().equals("Not available") && tm.vram_label().text().equals("Not available") && tm.gpu_temp_label().text().equals("Not available"));
    CHECK(tm.cpu_temp_label().text().equals("62.5 C") && tm.cpu_temp_meter().level() == 62);
    mon.gpu_info.usage_percent = 40;
    mon.gpu_info.memory_known = true;
    mon.gpu_info.memory_total_bytes = 1ull << 30;
    mon.gpu_info.memory_used_bytes = 256ull << 20;
    mon.gpu_info.temperature_millicelsius = 71000;
    tm.update(1000000);
    CHECK(tm.gpu_label().text().equals("40%") && tm.gpu_meter().level() == 40);
    CHECK(tm.vram_label().text().equals("256.0 MB / 1.0 GB") && tm.vram_meter().level() == 25);
    CHECK(tm.gpu_temp_label().text().equals("71.0 C") && tm.gpu_temp_meter().level() == 71);
    // The fan row: hidden while no fan speed is known, then RPM with the meter full at 3000.
    CHECK(!tm.fan_row_visible());
    mon.fan = 1500;
    tm.update(1000000);
    CHECK(tm.fan_row_visible() && tm.fan_label().text().equals("1500 RPM") && tm.fan_meter().level() == 50);
    mon.fan = -1;
    tm.update(1000000);
    CHECK(!tm.fan_row_visible());
    mon.gpu_info.memory_total_bytes = 0;     // a virtual GPU: used is known, the total is not
    tm.update(1000000);
    CHECK(tm.vram_label().text().equals("256.0 MB used") && tm.vram_meter().level() == 0);
    mon.gpu_info = desktop::TaskGpu();

    // The battery: none, then charging, discharging, full.
    CHECK(tm.battery_label().text().equals("No battery") && tm.battery_meter().level() == 0);
    mon.battery_info.present = true;
    tm.update(1000000);
    CHECK(tm.battery_label().text().equals("Not available"));
    mon.battery_info.percent = 85;
    mon.battery_info.state = desktop::ChargeState::Charging;
    tm.update(1000000);
    CHECK(tm.battery_label().text().equals("85% - Charging") && tm.battery_meter().level() == 85);
    CHECK(tm.battery_meter().zone_at(85) == gui::MeterZone::Green && tm.battery_meter().zone_at(10) == gui::MeterZone::Red && tm.battery_meter().zone_at(30) == gui::MeterZone::Yellow);   // full is good
    CHECK(tm.cpu_temp_meter().zone_at(60) == gui::MeterZone::Green && tm.cpu_temp_meter().zone_at(90) == gui::MeterZone::Red);
    mon.battery_info.state = desktop::ChargeState::Discharging;
    tm.update(1000000);
    CHECK(tm.battery_label().text().equals("85% - Discharging"));
    mon.battery_info.state = desktop::ChargeState::NotCharging;
    tm.update(1000000);
    CHECK(tm.battery_label().text().equals("85% - Not charging"));
    mon.battery_info.percent = 100;
    mon.battery_info.state = desktop::ChargeState::Full;
    tm.update(1000000);
    CHECK(tm.battery_label().text().equals("100% - Full"));
    mon.battery_info = desktop::TaskBattery();

    // One second later: core 0 was 25% busy, core 1 75% busy, and the worker ran 600 of the 1000 ticks.
    mon.core_busy[0] = 250; mon.core_idle[0] = 750;
    mon.core_busy[1] = 750; mon.core_idle[1] = 250;
    mon.worker_ticks = 600;
    mon.free_bytes = 256ull << 20;
    tm.update(2000000);
    CHECK(tm.cpu_label().text().equals("50%") && tm.cpu_meter().level() == 50);
    CHECK(tm.core_meter(0)->level() == 25 && tm.core_label(0)->text().equals("25%") && tm.core_meter(1)->level() == 75 && tm.core_label(1)->text().equals("75%"));
    CHECK(tm.grid().visible() && tm.tabs().page(0)->visible() && !tm.tabs().page(1)->visible());
    tm.tabs().select_page(1);                   // the other tab shows the meters instead of the table
    w.layout();
    w.render();
    CHECK(!tm.tabs().page(0)->visible() && tm.tabs().page(1)->visible() && tm.cpu_meter().bounds().width > 100 && tm.core_meter(1)->bounds().width > 100);
    tm.tabs().select_page(0);
    CHECK(tm.memory_label().text().equals("768.0 MB / 1.0 GB") && tm.memory_meter().level() == 75);
    CHECK(tm.thread_load_tenths(7) == 600 && tm.thread_load_tenths(1) == 0 && tm.thread_load_tenths(99) == -1);
    String cell(a);
    CHECK(tm.grid().row_count() == 3);
    // Row 2 is the worker: id, name, state, core, CPU %, CPU seconds.
    int32_t row = -1;
    for (uint32_t i = 0; i < 3; ++i) if (tm.grid().row_at_position(i) == 2) row = 2;
    CHECK(row == 2);
    tm.grid().sort_by(4, false);                // by CPU %, highest first
    CHECK(tm.grid().row_at_position(0) == 2);

    // The selection follows its thread when the list changes.
    tm.grid().select_row(2);
    mon.worker_ticks = 700;
    tm.update(3000000);
    CHECK(tm.grid().selected_row() == 2 && tm.thread_load_tenths(7) == 100);
    mon.second_thread = false;                  // the worker exits
    tm.update(4000000);
    CHECK(tm.grid().row_count() == 2 && tm.grid().selected_row() == -1 && tm.thread_load_tenths(7) == -1);
    // A machine with 128 cores: every one gets a row, and the rows scroll in the space the tab has.
    mon.core_total = 128;
    tm.update(5000000);
    tm.tabs().select_page(1);
    w.layout();
    w.render();
    CHECK(tm.core_meter(127) && tm.core_label(127)->text().equals("0%") && tm.core_label(0)->text().equals("0%"));
    CHECK(tm.core_scroll().content_height() == 128 * 22 && tm.core_scroll().scroll_bar_visible());
    CHECK(tm.core_scroll().bounds().height < 128 * 22 && tm.core_scroll().bounds().height > 0);
    tm.core_scroll().scroll_to(1000000);
    w.layout();
    CHECK(tm.core_scroll().scroll_offset() == 128 * 22 - static_cast<int32_t>(tm.core_scroll().bounds().height));
    CHECK(tm.core_meter(127)->bounds().y + static_cast<int32_t>(tm.core_meter(127)->bounds().height) <= static_cast<int32_t>(tm.core_scroll().bounds().height) + 22);
    tm.core_scroll().scroll_to(0);
    mon.core_total = 3;
    tm.update(6000000);
    tm.tabs().select_page(0);
    w.render();
    mgr.remove_window(&tm);
  }
  CHECK(a.live == 0);
}

// --- Tree view and the computer manager's Hardware tab ------------------------------------------------------------

static Point node_point(TreeView& t, int32_t node, int32_t dx = 80) {
  Rect2D r;
  CHECK(t.node_rect(node, &r));
  const Point o = t.window_origin();
  return {o.x + r.x + dx, o.y + r.y + static_cast<int32_t>(r.height) / 2};
}

static void test_tree_view() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    TreeView t(a);
    t.set_dock(DockStyle::Fill);
    w.add(&t);
    w.layout();
    Counter selected;
    t.on_selection_changed(selected.handler());
    CHECK(t.node_count() == 0 && t.selected() == -1 && t.visible_count() == 0 && t.add_node(5, "x") == -1);
    // A small tree: two groups, the first with three devices, one of them with a child.
    const int32_t g1 = t.add_node(-1, "Group one", 100, ItemIcon::Folder);
    const int32_t g2 = t.add_node(-1, "Group two", 200, ItemIcon::Folder);
    const int32_t a1 = t.add_node(g1, "Alpha", 1), b1 = t.add_node(g1, "Beta", 2), c1 = t.add_node(g1, "Gamma", 3);
    const int32_t d1 = t.add_node(g2, "Delta", 4);
    const int32_t sub = t.add_node(b1, "Beta child", 5);
    CHECK(g1 == 0 && g2 == 1 && t.node_count() == 7 && t.child_count(-1) == 2 && t.child_count(g1) == 3 && t.child_count(b1) == 1 && t.child_count(a1) == 0);
    CHECK(t.child_at(-1, 1) == g2 && t.child_at(g1, 2) == c1 && t.child_at(g1, 3) == -1 && t.child_at(99, 0) == -1);
    CHECK(t.parent_of(sub) == b1 && t.parent_of(g1) == -1 && t.node_tag(d1) == 4 && t.node_text(c1).equals("Gamma"));
    // Everything is closed: only the two groups show.
    CHECK(t.visible_count() == 2 && t.node_at_row(0) == g1 && t.node_at_row(1) == g2 && !t.expanded(g1));
    Rect2D r;
    CHECK(t.node_rect(g1, &r) && !t.node_rect(a1, &r) && !t.box_rect(a1, &r));
    // The box opens a group; a click on the row selects it.
    Rect2D box;
    CHECK(t.box_rect(g1, &box));
    const Point o = t.window_origin();
    click(w, o.x + box.x + 3, o.y + box.y + 3);
    CHECK(t.expanded(g1) && t.visible_count() == 5 && t.selected() == -1);
    const Point at_beta = node_point(t, b1, 90);
    click(w, at_beta.x, at_beta.y);
    CHECK(t.selected() == b1 && selected.count == 1 && !t.expanded(b1));
    click(w, at_beta.x, at_beta.y);
    CHECK(selected.count == 1);   // (the same node: no change)

    // Keys: Right opens, Right again goes to the first child, Left goes back to the parent, Left closes, Up and Down walk the shown nodes.
    w.set_focus(&t);
    press(w, hardware::key::kRight);
    CHECK(t.expanded(b1) && t.selected() == b1 && t.visible_count() == 6);
    press(w, hardware::key::kRight);
    CHECK(t.selected() == sub);
    press(w, hardware::key::kLeft);
    CHECK(t.selected() == b1);
    press(w, hardware::key::kLeft);
    CHECK(!t.expanded(b1) && t.selected() == b1 && t.visible_count() == 5);
    press(w, hardware::key::kDown);
    CHECK(t.selected() == c1);
    press(w, hardware::key::kDown);
    CHECK(t.selected() == g2);
    press(w, hardware::key::kDown);
    CHECK(t.selected() == g2);   // (the last shown node)
    press(w, hardware::key::kEnter);
    CHECK(t.expanded(g2) && t.visible_count() == 6);
    press(w, 0x4A);   // Home
    CHECK(t.selected() == g1);
    press(w, 0x4D);   // End
    CHECK(t.selected() == d1);
    press(w, hardware::key::kSpace);
    CHECK(t.selected() == d1);   // (no children: nothing to open)
    press(w, hardware::key::kUp);
    CHECK(t.selected() == g2);
    // Closing a group that holds the selection hands it to the group.
    t.select(a1);
    CHECK(t.selected() == a1);
    t.set_expanded(g1, false);
    CHECK(t.selected() == g1 && t.visible_count() == 3);
    // select() opens the parents of a node that is hidden.
    t.select(sub);
    CHECK(t.expanded(g1) && t.expanded(b1) && t.selected() == sub);
    CHECK(t.node_at(5, 5) == g1 && t.node_at(5, 295) == -1);

    // The menu belongs to the nodes marked for it: a right click elsewhere opens nothing.
    ContextMenu menu(a);
    Counter chosen;
    menu.add_item("Do it", chosen.handler());
    t.set_context_menu(&menu);
    t.set_node_menu(g2, &menu);
    CHECK(!t.accepts_context_menu(-1, -1) || t.selected() == g2);
    t.select(g1);
    const Point on_g1 = node_point(t, g1), on_g2 = node_point(t, g2);
    CHECK(!choose_context(w, menu, on_g1.x, on_g1.y, "Do it") && !w.popup());
    CHECK(choose_context(w, menu, on_g2.x, on_g2.y, "Do it") && chosen.count == 1 && t.selected() == g2);   // (the right click selects it too)
    // clear() empties it.
    t.clear();
    CHECK(t.node_count() == 0 && t.visible_count() == 0 && t.selected() == -1);

    // A tall tree scrolls: the wheel, the scroll bar, and the keys bring the selection into view.
    for (int i = 0; i < 40; ++i) {
      String name(a);
      name.assign("Node ");
      name.append_uint(static_cast<uint64_t>(i));
      t.add_node(-1, name.view(), static_cast<uint32_t>(i));
    }
    w.layout();
    CHECK(t.visible_count() == 40);
    CHECK(t.node_rect(0, &r) && !t.node_rect(39, &r));
    w.mouse_move(100, 100);
    w.mouse_wheel(100, 100, -1);
    CHECK(!t.node_rect(0, &r) && t.node_rect(3, &r));
    t.select(39);
    CHECK(t.node_rect(39, &r) && !t.node_rect(0, &r));
    press(w, 0x4B);   // Page Up
    CHECK(t.selected() < 39 && t.node_rect(t.selected(), &r));
    w.render();
  }
  CHECK(a.live == 0);
}

// Branches that are filled when they are opened, nodes that go away again, and nodes that stand for something to open.
static void test_tree_view_lazy() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    TreeView t(a);
    uint64_t now = 1000000;
    t.set_clock(&now);
    t.set_dock(DockStyle::Fill);
    w.add(&t);
    w.layout();
    Counter selected, opened, activated;
    t.on_selection_changed(selected.handler());
    t.on_opened(opened.handler());
    t.on_activated(activated.handler());
    const int32_t server = t.add_node(-1, "Server", 1, ItemIcon::Server), other = t.add_node(-1, "Other", 2, ItemIcon::Database);
    Rect2D box;
    CHECK(!t.box_rect(server, &box) && !t.has_children(server) && t.unfilled_node() == -1);
    t.set_has_children(server, true);
    CHECK(t.box_rect(server, &box) && t.has_children(server) && t.unfilled_node() == -1);
    // Opening it asks for its children.
    w.set_focus(&t);
    t.select(server);
    press(w, hardware::key::kRight);
    CHECK(t.expanded(server) && opened.count == 1 && t.unfilled_node() == server && t.visible_count() == 2);
    press(w, hardware::key::kRight);
    CHECK(t.selected() == server);   // (nothing to go to yet)
    t.begin_update();
    const int32_t one = t.add_node(server, "One", 11, ItemIcon::Table), two = t.add_node(server, "Two", 12, ItemIcon::Table);
    const int32_t part = t.add_node(one, "Part", 13, ItemIcon::Column);
    CHECK(t.visible_count() == 2);
    t.end_update();
    CHECK(t.visible_count() == 4 && t.unfilled_node() == -1 && t.node_count() == 5);
    t.set_node_note(part, "integer");
    CHECK(t.node_note(part).equals("integer"));
    w.render();
    // Closing and opening again asks for nothing: they are there.
    t.set_expanded(server, false);
    t.set_expanded(server, true);
    CHECK(opened.count == 1);
    // A double click opens or closes; on a node that stands for something it activates it, as Enter does.
    auto twice = [&](int32_t node) {
      const Point p = node_point(t, node, 50 + (node == part ? 18 : 0));
      now += 2000000;
      click(w, p.x, p.y);
      now += 200000;
      click(w, p.x, p.y);
    };
    twice(one);
    CHECK(t.expanded(one) && activated.count == 0);
    t.set_activatable(one, true);
    twice(one);
    CHECK(t.expanded(one) && activated.count == 1 && t.selected() == one);
    press(w, hardware::key::kEnter);
    CHECK(activated.count == 2 && t.expanded(one));
    press(w, hardware::key::kSpace);
    CHECK(activated.count == 2 && !t.expanded(one));
    CHECK(!t.on_key({hardware::key::kEnter, 0, hardware::modifier::kLeftControl}));   // (a shortcut of the program)
    // Two slow clicks are no double click.
    const Point at_one = node_point(t, one, 50);
    now += 2000000;
    click(w, at_one.x, at_one.y);
    now += 900000;
    click(w, at_one.x, at_one.y);
    CHECK(activated.count == 2);
    // Emptying a node takes the selection up to it, and its numbers are used again.
    t.select(part);
    const int before = selected.count;
    t.remove_children(server);
    CHECK(t.selected() == server && selected.count == before + 1 && t.node_count() == 2 && t.visible_count() == 2 && t.child_count(server) == 0 && t.expanded(server) && t.unfilled_node() == server);
    CHECK(t.node_text(one).empty() && t.parent_of(two) == -1 && !t.box_rect(part, &box) && t.add_node(one, "x") == -1);
    const int32_t again = t.add_node(server, "Again", 21);
    CHECK((again == one || again == two || again == part) && t.node_tag(again) == 21 && t.node_note(again).empty() && t.visible_count() == 3);
    // A node that turned out to have nothing in it has no box.
    t.remove_children(server);
    t.set_has_children(server, false);
    CHECK(!t.box_rect(server, &box) && !t.expanded(server) && t.unfilled_node() == -1);
    // Taking nodes out of the top level.
    const int32_t last = t.add_node(-1, "Last", 3);
    t.select(other);
    t.remove_node(other);
    CHECK(t.selected() == last && t.child_count(-1) == 2 && t.child_at(-1, 0) == server && t.child_at(-1, 1) == last);
    t.remove_node(last);
    CHECK(t.selected() == server && t.child_count(-1) == 1);
    CHECK(t.child_at(-1, 1) == -1 && t.add_node(-1, "New last", 4) >= 0 && t.child_count(-1) == 2 && t.node_tag(t.child_at(-1, 1)) == 4);
    t.remove_children(-1);
    CHECK(t.selected() == -1 && t.node_count() == 0);
    w.render();
  }
  CHECK(a.live == 0);
}

static void test_split_view() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    SplitView split(a, Orientation::Horizontal);
    Panel left(a), right(a), extra(a);
    split.set_dock(DockStyle::Fill);
    w.add(&split);
    CHECK(!split.set_panes(&left, nullptr) && !split.set_panes(&left, &left) && split.set_panes(&left, &right) && !split.set_panes(&extra, &right) && split.first() == &left);
    split.set_position(120);
    w.layout();
    CHECK(left.bounds().width == 120 && right.bounds().x == 120 + SplitView::kBar && right.bounds().width == 400 - 120 - SplitView::kBar && right.bounds().height == 300);
    Counter moved;
    split.on_moved(moved.handler());
    // The bar is dragged, and stops where a pane would become too small.
    CHECK(split.cursor_shape(122, 50) == CursorShape::ResizeHorizontal && split.cursor_shape(50, 50) == CursorShape::Arrow);
    w.mouse_button(122, 50, MouseButton::Left, true);
    w.mouse_move(202, 60);
    w.layout();
    CHECK(left.bounds().width == 200 && moved.count == 0);
    w.mouse_move(2, 60);
    w.mouse_button(2, 60, MouseButton::Left, false);
    w.layout();
    CHECK(static_cast<int32_t>(left.bounds().width) == SplitView::kMinPane && moved.count == 1);
    w.mouse_move(200, 60);   // (let go)
    CHECK(split.position() == SplitView::kMinPane);
    // With the keyboard.
    w.set_focus(&split);
    press(w, hardware::key::kRight);
    CHECK(split.position() == SplitView::kMinPane + SplitView::kStep && moved.count == 2);
    press(w, hardware::key::kLeft, hardware::modifier::kLeftShift);
    CHECK(split.position() == SplitView::kMinPane + SplitView::kStep - 1);
    press(w, 0x4D);   // End
    CHECK(split.position() == 400 - SplitView::kBar - SplitView::kMinPane);
    press(w, 0x4A);   // Home
    CHECK(split.position() == SplitView::kMinPane);
    // The first pane keeps its length; a proportional split keeps the share.
    split.set_position(100);
    split.set_dock(DockStyle::None);
    split.set_bounds({0, 0, 400, 300});
    w.layout();
    split.set_bounds({0, 0, 200, 300});
    w.layout();
    CHECK(split.position() == 100);
    split.set_bounds({0, 0, 400, 300});
    split.set_proportional(true);
    split.set_position(100);
    split.set_bounds({0, 0, 800, 300});
    CHECK(split.position() == 200);
    // A hidden pane leaves its room to the other, and there is no bar.
    right.set_visible(false);
    w.layout();
    CHECK(left.bounds().width == 800 && split.bar_rect().width == 0 && !split.focusable());
    w.render();
    right.set_visible(true);
    w.layout();
    CHECK(left.bounds().width == 200);
    w.render();
    // Far too little room: nothing is drawn outside.
    split.set_bounds({0, 0, 20, 300});
    w.layout();
    CHECK(left.bounds().width <= 20 && right.bounds().x + static_cast<int32_t>(right.bounds().width) <= 20);
  }
  CHECK(a.live == 0);
}

static Control* g_closing = nullptr;
static void note_closing(void*, Control& page) { g_closing = &page; }

static void test_tab_control_closing() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    TabControl tabs(a);
    Panel one(a), two(a), three(a), four(a);
    tabs.set_bounds({0, 0, 400, 200});
    w.add(&tabs);
    Counter changes;
    tabs.on_selection_changed(changes.handler());
    tabs.add_page("First", &one);
    tabs.add_page("Second", &two);
    tabs.add_page("Third", &three);
    w.layout();
    CHECK(tabs.close_rect(0).width == 0 && tabs.arrow_rect(true).width == 0);
    tabs.set_closable(true);
    tabs.on_close({&note_closing, nullptr, true});
    // The cross asks for the page to be closed and selects nothing; so does the middle button.
    Rect2D c = tabs.close_rect(1);
    CHECK(contains(tabs.tab_rect(1), c.x, c.y));
    g_closing = nullptr;
    click(w, c.x + 5, c.y + 5);
    CHECK(g_closing == &two && tabs.selected_page() == 0 && tabs.page_count() == 3);
    g_closing = nullptr;
    w.mouse_button(tabs.tab_rect(2).x + 10, 10, MouseButton::Middle, true);
    w.mouse_button(tabs.tab_rect(2).x + 10, 10, MouseButton::Middle, false);
    CHECK(g_closing == &three);
    // Taking pages out.
    CHECK(tabs.index_of(&three) == 2 && tabs.index_of(&four) == -1 && !tabs.remove_page(3));
    tabs.select_page(1);
    changes.count = 0;
    CHECK(tabs.remove_page(0) && tabs.selected_page() == 0 && tabs.page(0) == &two && two.visible() && changes.count == 0 && !one.parent());
    CHECK(tabs.remove_page(0) && tabs.selected_page() == 0 && three.visible() && changes.count == 1);
    CHECK(tabs.remove_page(0) && tabs.selected_page() == -1 && tabs.page_count() == 0 && changes.count == 2);
    w.render();
    // More tabs than fit: the selected one is in view, the arrows and the wheel scroll the row.
    CHECK(tabs.add_page("A rather long name one", &one) == 0 && one.visible() && tabs.add_page("A rather long name two", &two) == 1 && tabs.add_page("A rather long name three", &three) == 2 &&
          tabs.add_page("A rather long name four", &four) == 3);
    w.layout();
    CHECK(tabs.arrow_rect(true).width > 0 && tabs.tab_rect(0).x >= 0);
    tabs.select_page(3);
    const Rect2D last = tabs.tab_rect(3);
    CHECK(last.x > 0 && last.x + static_cast<int32_t>(last.width) <= tabs.arrow_rect(false).x + 4 && tabs.tab_rect(0).x < 0);
    const Rect2D back = tabs.arrow_rect(false);
    CHECK(tabs.tab_at(back.x + 4, back.y + 4) == -1);
    for (int i = 0; i < 8; ++i) click(w, back.x + 4, back.y + 4);
    CHECK(tabs.tab_rect(0).x == TabControl::kBorder && tabs.selected_page() == 3);
    w.mouse_move(50, 10);
    w.mouse_wheel(50, 10, -1);
    CHECK(tabs.tab_rect(0).x < 0);
    w.render();
    tabs.remove_page(3);
    tabs.remove_page(2);
    tabs.remove_page(1);
    CHECK(tabs.tab_rect(0).x == TabControl::kBorder - 2 && tabs.arrow_rect(false).width == 0);
  }
  CHECK(a.live == 0);
}

struct FakeInventory final : desktop::IHardwareInventory {
  desktop::HardwareList list;
  bool changed = true;
  explicit FakeInventory(allocators::IAllocator& a) : list(a) {}
  bool refresh() override { const bool c = changed; changed = false; return c; }
  uint32_t count() const override { return list.count(); }
  bool entry(uint32_t i, desktop::HardwareEntry* out) const override {
    if (i >= list.count()) return false;
    *out = list.at(i);
    return true;
  }
};

static void test_hardware_tab() {
  TestAllocator a;
  {
    using desktop::HardwareGroup;
    // The list type itself.
    desktop::HardwareList one(a), two(a);
    CHECK(one.add(HardwareGroup::Storage, "Disk", "10 GB") && two.add(HardwareGroup::Storage, "Disk", "10 GB") && one.same_as(two));
    two.add(HardwareGroup::Audio, "Speaker");
    CHECK(!one.same_as(two) && two.count() == 2 && two.at(1).group == HardwareGroup::Audio);
    String longer(a);
    for (int i = 0; i < 200; ++i) longer.push_back('x');
    one.add(HardwareGroup::System, longer.view(), longer.view());
    CHECK(one.at(1).name[63] == 0 && one.at(1).detail[95] == 0 && strlen(one.at(1).name) == 63);
    CHECK(strcmp(desktop::hardware_group_name(HardwareGroup::Displays), "Displays") == 0 && strcmp(desktop::hardware_group_name(HardwareGroup::DisplayAdapters), "Display adapters") == 0);

    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::ComputerManager tm(a);
    FakeInventory inv(a);
    inv.list.add(HardwareGroup::Processors, "Fake CPU", "Fake CPU, 4 cores");
    inv.list.add(HardwareGroup::Memory, "2.0 GB of memory", "1.9 GB in the allocator pool");
    inv.list.add(HardwareGroup::Displays, "Monitor A", "HDMI-1, 1920x1080, primary");
    inv.list.add(HardwareGroup::Displays, "Monitor B", "HDMI-2, 1280x1024");
    inv.list.add(HardwareGroup::Storage, "Disk X", "8.0 GB");
    inv.list.add(HardwareGroup::Network, "Fake NIC one", "connected, 1 Gbps", 7);
    inv.list.add(HardwareGroup::Network, "Fake NIC two", "no link", 8);
    Counter opened, properties;
    tm.on_open_display_settings(opened.handler());
    tm.on_open_network_properties(properties.handler());
    CHECK(mgr.add_window(&tm));
    tm.set_hardware_inventory(&inv);
    tm.tabs().select_page(2);
    w.layout();
    TreeView& tree = tm.hardware_tree();
    // The groups that have devices, in a fixed order, all open at first; Network has none.
    CHECK(tree.child_count(-1) == 5 && tm.hardware_group_node(HardwareGroup::Network) >= 0 && tm.hardware_group_node(HardwareGroup::Audio) < 0);
    const int32_t displays = tm.hardware_group_node(HardwareGroup::Displays), storage = tm.hardware_group_node(HardwareGroup::Storage);
    CHECK(displays >= 0 && tree.node_text(displays).equals("Displays") && tree.child_count(displays) == 2 && tree.expanded(displays));
    CHECK(tree.node_text(tree.child_at(displays, 1)).equals("Monitor B") && tree.visible_count() == 5 + 1 + 1 + 2 + 1 + 2);
    CHECK(tm.tabs().selected_page() == 2 && tm.tabs().page_title(2).equals("Hardware") && tree.visible());
    // The line under the tree tells about the selected device or group.
    tree.select(tree.child_at(displays, 0));
    CHECK(tm.hardware_info().text().equals("HDMI-1, 1920x1080, primary"));
    tree.select(displays);
    CHECK(tm.hardware_info().text().find(StringView("2 devices")) != StringView::npos && tm.hardware_info().text().find(StringView("Display Settings")) != StringView::npos);
    tree.select(storage);
    CHECK(tm.hardware_info().text().equals("1 device"));
    // Display Settings is in the menu of the Displays group, and of nothing else.
    const Point on_displays = node_point(tree, displays), on_storage = node_point(tree, storage);
    CHECK(!choose_context(w, tm.display_menu(), on_storage.x, on_storage.y, "Display Settings") && !w.popup() && opened.count == 0);
    CHECK(choose_context(w, tm.display_menu(), on_displays.x, on_displays.y, "Display Settings") && opened.count == 1);
    const Point on_monitor = node_point(tree, tree.child_at(displays, 0));
    right_click(w, on_monitor.x, on_monitor.y);   // (a display has a menu of its own: Properties and Display Settings)
    CHECK(w.popup() && tm.monitor_menu().open() && opened.count == 1);
    click(w, 2, 2);   // (away: closes it)
    CHECK(!w.popup() && opened.count == 1);
    // A network adapter has Properties (and only that); the group of adapters has no menu; the Displays menu still works afterwards.
    const int32_t network = tm.hardware_group_node(HardwareGroup::Network);
    const int32_t nic = tree.child_at(network, 1);
    CHECK(tree.node_text(nic).equals("Fake NIC two") && tree.child_count(network) == 2);
    const Point on_nic = node_point(tree, nic), on_adapters = node_point(tree, network);
    CHECK(choose_context(w, tm.adapter_menu(), on_nic.x, on_nic.y, "Properties") && properties.count == 1 && tm.network_adapter() == 8 && opened.count == 1);
    const int32_t first_nic = tree.child_at(network, 0);
    const Point on_first = node_point(tree, first_nic);
    CHECK(choose_context(w, tm.adapter_menu(), on_first.x, on_first.y, "Properties") && properties.count == 2 && tm.network_adapter() == 7);
    right_click(w, on_adapters.x, on_adapters.y);
    CHECK(!w.popup() && properties.count == 2);
    CHECK(choose_context(w, tm.display_menu(), on_displays.x, on_displays.y, "Display Settings") && opened.count == 2);

    // A new look at the machine: another monitor, a network adapter; what was closed stays closed and the selection stays on its device.
    tree.set_expanded(storage, false);
    tree.select(tree.child_at(displays, 1));
    inv.list.add(HardwareGroup::Audio, "Fake speaker", "48 kHz");
    inv.changed = true;
    tm.update(1000000);
    CHECK(tree.child_count(-1) == 6 && tm.hardware_group_node(HardwareGroup::Audio) >= 0);
    CHECK(!tree.expanded(tm.hardware_group_node(HardwareGroup::Storage)) && tree.expanded(tm.hardware_group_node(HardwareGroup::Displays)));
    CHECK(tree.selected() >= 0 && tree.node_text(tree.selected()).equals("Monitor B") && tm.hardware_info().text().equals("HDMI-2, 1280x1024"));
    // Nothing changed: the tree is left alone (a user who scrolled or selected keeps it).
    const uint32_t nodes = tree.node_count();
    tm.update(2000000);
    CHECK(tree.node_count() == nodes && tree.node_text(tree.selected()).equals("Monitor B"));
    // The View menu has the tab, checked when it is up.
    CHECK(choose(w, tm.menu_bar(), "View", "Threads") && tm.tabs().selected_page() == 0);
    CHECK(choose(w, tm.menu_bar(), "View", "Hardware") && tm.tabs().selected_page() == 2);
    // The Search box above the tree filters it, case-insensitive and fuzzy: a matching device shows its group with only that device; a
    // matching group shows all of its devices.
    tm.hardware_search().set_text("NIC TWO");
    CHECK(tree.child_count(-1) == 1 && tm.hardware_group_node(HardwareGroup::Network) >= 0);
    const int32_t filtered_network = tm.hardware_group_node(HardwareGroup::Network);
    CHECK(tree.child_count(filtered_network) == 1 && tree.node_text(tree.child_at(filtered_network, 0)).equals("Fake NIC two") && tree.expanded(filtered_network));
    tm.hardware_search().set_text("display");   // the group "Displays" matches: both monitors are shown
    CHECK(tree.child_count(-1) == 1 && tm.hardware_group_node(HardwareGroup::Displays) >= 0);
    const int32_t filtered_displays = tm.hardware_group_node(HardwareGroup::Displays);
    CHECK(tree.child_count(filtered_displays) == 2 && tree.expanded(filtered_displays));
    tm.hardware_search().set_text("gpu");   // no device or group matches
    CHECK(tree.node_count() == 0);
    tm.hardware_search().set_text("");      // cleared: every group is back, and the closed one stays closed
    CHECK(tree.child_count(-1) == 6 && tm.hardware_group_node(HardwareGroup::Storage) >= 0 && !tree.expanded(tm.hardware_group_node(HardwareGroup::Storage)));
    // Without an inventory the tab says so.
    tm.set_hardware_inventory(nullptr);
    CHECK(tree.node_count() == 0 && tm.hardware_info().text().find(StringView("No hardware")) != StringView::npos);
    w.render();
    mgr.remove_window(&tm);
  }
  CHECK(a.live == 0);
}

static void test_preferences_tab() {
  TestAllocator a;
  {
    Screen screen(a, 800, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 700});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::Preferences prefs;
    uint32_t applied = 0;
    struct Apply {
      static void fn(void* self, desktop::PreferenceId id, uint32_t value) {
        if (id == desktop::PreferenceId::ColorMode) *static_cast<uint32_t*>(self) = value + 1;
      }
    };
    prefs.set_applier(&Apply::fn, &applied);
    desktop::ComputerManager tm(a);
    tm.set_preferences(&prefs);
    CHECK(mgr.add_window(&tm));
    CHECK(choose(w, tm.menu_bar(), "View", "Preferences") && tm.tabs().selected_page() == 4 && tm.menu_bar().find_item("View", "Preferences")->checked());
    w.layout();
    TreeView& tree = tm.preference_tree();
    CHECK(tree.child_count(-1) == 1 && tm.preference_group_node(desktop::PreferenceCategory::Appearance) >= 0);
    const int32_t group = tm.preference_group_node(desktop::PreferenceCategory::Appearance);
    CHECK(tree.node_text(group).equals("Appearance") && tree.expanded(group) && tree.child_count(group) == 1);
    const int32_t item = tree.child_at(group, 0);
    CHECK(tree.node_text(item).equals("Color mode") && tree.node_note(item).equals("Light"));
    tree.select(item);
    CHECK(tm.preference_info().text().equals("Use light or dark colors for windows, the desktop and the controls."));
    // Enter picks the other value (dark), calls the applier and updates the value shown beside the name.
    w.set_focus(&tree);
    press(w, key::kEnter);
    CHECK(prefs.dark_mode() && prefs.selected(desktop::PreferenceId::ColorMode) == 1 && applied == 2 && tree.node_note(tree.selected()).equals("Dark"));
    // The item's menu lists its values with the chosen one marked; picking Light goes back.
    const Point at = node_point(tree, item);
    right_click(w, at.x, at.y);
    CHECK(tm.preference_menu().open() && tm.preference_menu().find_item("Light") && tm.preference_menu().find_item("Dark") &&
          tm.preference_menu().find_item("Dark")->checked() && !tm.preference_menu().find_item("Light")->checked());
    w.close_popup();
    CHECK(choose_context(w, tm.preference_menu(), at.x, at.y, "Light") && !prefs.dark_mode() && applied == 1 && tree.node_note(tree.selected()).equals("Light"));
    // Search filters the categories and preferences like the Hardware tab.
    tm.preference_search().set_text("APPEAR");
    CHECK(tree.child_count(-1) == 1 && tree.child_count(tm.preference_group_node(desktop::PreferenceCategory::Appearance)) == 1);
    tm.preference_search().set_text("color");
    CHECK(tree.child_count(-1) == 1 && tree.child_count(tm.preference_group_node(desktop::PreferenceCategory::Appearance)) == 1);
    tm.preference_search().set_text("zzz");
    CHECK(tree.node_count() == 0);
    tm.preference_search().set_text("");
    CHECK(tree.child_count(-1) == 1 && tree.child_count(tm.preference_group_node(desktop::PreferenceCategory::Appearance)) == 1);
    tm.set_preferences(nullptr);
    CHECK(tree.node_count() == 0 && tm.preference_info().text().equals("No preferences are available."));
    w.render();
    mgr.remove_window(&tm);
  }
  CHECK(a.live == 0);
  // The desktop applies the choice to its colors and keeps it in the system settings across a restart.
  {
    filesystem::RamFileSystem fs(a);
    database::local::LocalDatabase system_db(a, &fs, "/AppStore/System/system.db");
    system_db.open();
    database::local::SystemSettings settings(a, system_db);
    {
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_settings(&settings);
      CHECK(!d.dark_mode() && d.theme().face == Theme().face);
      d.set_dark_mode(true);
      CHECK(d.dark_mode() && d.theme().face == gui::dark_theme().face && d.theme().field == gui::dark_theme().field && settings.get_bool("appearance", "dark_mode", false));
      d.set_dark_mode(false);
      CHECK(!d.dark_mode() && d.theme().face == Theme().face && !settings.get_bool("appearance", "dark_mode", true));
      d.set_dark_mode(true);
    }
    {
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_settings(&settings);
      CHECK(d.dark_mode() && d.theme().face == gui::dark_theme().face);
      d.open_computer_manager();
      desktop::ComputerManager& cm = d.computer_manager();
      cm.tabs().select_page(4);
      d.window().layout();
      const int32_t group = cm.preference_group_node(desktop::PreferenceCategory::Appearance);
      const int32_t item = group >= 0 ? cm.preference_tree().child_at(group, 0) : -1;
      CHECK(item >= 0 && cm.preference_tree().node_note(item).equals("Dark"));
      cm.preference_tree().select(item);
      d.window().set_focus(&cm.preference_tree());
      press(d.window(), key::kEnter);
      CHECK(!d.dark_mode() && d.theme().face == Theme().face && !settings.get_bool("appearance", "dark_mode", true));
    }
  }
  CHECK(a.live == 0);
}

struct FakeNetworkDetails final : desktop::INetworkDetails {
  desktop::NetworkAdapterInfo info;
  uint32_t known = 3;
  int reads = 0;
  bool adapter(uint32_t id, desktop::NetworkAdapterInfo* out) override {
    ++reads;
    if (id != known) return false;
    *out = info;
    return true;
  }
  static void set_ip(uint8_t* o, uint8_t a, uint8_t b, uint8_t c, uint8_t d) { o[0] = a; o[1] = b; o[2] = c; o[3] = d; }
  FakeNetworkDetails() {
    strcpy(info.name, "Fake e1000");
    const uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0xAB};
    memcpy(info.mac, mac, 6);
    info.link_up = true;
    info.speed_mbps = 1000;
    info.duplex = 2;
    info.has_stack = info.configured = info.dhcp = true;
    strcpy(info.dhcp_state, "bound");
    info.lease_seconds = 86400;
    set_ip(info.address, 10, 0, 2, 15);
    set_ip(info.netmask, 255, 255, 255, 0);
    set_ip(info.gateway, 10, 0, 2, 2);
    set_ip(info.dns, 10, 0, 2, 3);
    set_ip(info.dhcp_server, 10, 0, 2, 2);
    info.frames_sent = 120;
    info.frames_received = 340;
  }
};

// The network adapter properties: link state, speed, and the IP, gateway and DNS the adapter was given.
static void test_network_properties() {
  TestAllocator a;
  {
    using P = desktop::NetworkProperties;
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    P props(a);
    FakeNetworkDetails details;
    CHECK(mgr.add_window(&props));
    props.update();   // (no source yet)
    CHECK(props.cell(P::kLink, 1).empty());
    props.set_details(&details);
    props.show_adapter(3);
    w.layout();
    CHECK(props.adapter() == 3 && props.title().equals("Fake e1000 Properties") && props.grid().row_count() == P::kRowCount);
    CHECK(props.cell(P::kLink, 0).equals("Link") && props.cell(P::kLink, 1).equals("Connected"));
    CHECK(props.cell(P::kSpeed, 1).equals("1 Gbps, full duplex") && props.cell(P::kMac, 1).equals("52:54:00:12:34:AB"));
    CHECK(props.cell(P::kConfiguration, 1).equals("Automatic (DHCP, bound)"));
    CHECK(props.cell(P::kAddress, 1).equals("10.0.2.15") && props.cell(P::kMask, 1).equals("255.255.255.0") && props.cell(P::kGateway, 1).equals("10.0.2.2") && props.cell(P::kDns, 1).equals("10.0.2.3"));
    CHECK(props.cell(P::kDhcpServer, 1).equals("10.0.2.2") && props.cell(P::kLease, 1).equals("24 h 0 min"));
    CHECK(props.cell(P::kSent, 1).equals("120") && props.cell(P::kReceived, 1).equals("340") && props.cell(P::kDropped, 1).equals("0"));
    // The link goes down, at 100 Mbps half duplex it comes back, and a manual configuration has no lease.
    details.info.link_up = false;
    props.update();
    CHECK(props.cell(P::kLink, 1).equals("Disconnected") && props.cell(P::kSpeed, 1).equals("-"));
    details.info.link_up = true;
    details.info.speed_mbps = 100;
    details.info.duplex = 1;
    details.info.dhcp = false;
    props.update();
    CHECK(props.cell(P::kSpeed, 1).equals("100 Mbps, half duplex") && props.cell(P::kConfiguration, 1).equals("Manual") && props.cell(P::kLease, 1).equals("-") && props.cell(P::kDhcpServer, 1).equals("-"));
    details.info.speed_mbps = 0;
    details.info.duplex = 0;
    props.update();
    CHECK(props.cell(P::kSpeed, 1).equals("Not reported by the adapter"));
    details.info.speed_mbps = 2500;
    props.update();
    CHECK(props.cell(P::kSpeed, 1).equals("2.5 Gbps") || props.cell(P::kSpeed, 1).equals("2500 Mbps"));
    // No address yet (DHCP selecting) and no stack at all.
    details.info.configured = false;
    details.info.dhcp = true;
    strcpy(details.info.dhcp_state, "selecting");
    memset(details.info.address, 0, 4);
    memset(details.info.gateway, 0, 4);
    props.update();
    CHECK(props.cell(P::kAddress, 1).equals("Not assigned") && props.cell(P::kGateway, 1).equals("Not assigned") && props.cell(P::kConfiguration, 1).equals("Automatic (DHCP, selecting)"));
    details.info.has_stack = false;
    props.update();
    CHECK(props.cell(P::kConfiguration, 1).equals("No network stack on this adapter") && props.cell(P::kDns, 1).equals("Not assigned"));
    // An adapter that is gone.
    details.known = 9;
    props.update();
    CHECK(props.cell(P::kLink, 1).empty());
    details.known = 3;
    props.update();
    CHECK(props.cell(P::kLink, 1).equals("Connected"));
    // Copy Row: the selected line goes to the clipboard.
    kernel::Clipboard clipboard(a);
    w.set_clipboard(&clipboard);
    props.grid().select_row(P::kMac);
    click_center(w, props.copy_button());
    String copied(a);
    CHECK(clipboard.get_text(&copied) && copied.view().find(StringView("Hardware address")) != StringView::npos && copied.view().find(StringView("52:54")) != StringView::npos);
    // Close.
    props.close();
    CHECK(!props.manager());
  }
  CHECK(a.live == 0);
}

struct FakeWirelessDetails final : desktop::IWirelessDetails {
  using Info = desktop::WirelessNetworkInfo;
  desktop::WirelessAdapterInfo info;
  Info list[3];
  uint32_t known = 5, scans = 0;
  bool is_wireless(uint32_t id) override { return id == known; }
  bool adapter(uint32_t id, desktop::WirelessAdapterInfo* out) override {
    if (id != known) return false;
    *out = info;
    return true;
  }
  bool scan(uint32_t id) override { ++scans; return id == known; }
  uint32_t networks(uint32_t id, Info* out, uint32_t capacity) override {
    if (id != known) return 0;
    uint32_t n = 0;
    for (; n < 3 && n < capacity; ++n) out[n] = list[n];
    return n;
  }
  desktop::WirelessResult connect(uint32_t id, StringView ssid, StringView passphrase) override {
    if (id != known) return desktop::WirelessResult::Failed;
    for (const Info& n : list) {
      if (!ssid.equals(StringView(n.ssid))) continue;
      if (n.security != desktop::WirelessSecurity::Open && !passphrase.equals("sesame123")) {
        info.last_result = desktop::WirelessResult::BadPassphrase;
        return desktop::WirelessResult::BadPassphrase;
      }
      info.state = desktop::WirelessState::Connected;
      info.last_result = desktop::WirelessResult::Ok;
      info.network = n;
      return desktop::WirelessResult::Ok;
    }
    return desktop::WirelessResult::NoSuchNetwork;
  }
  void disconnect(uint32_t) override { info.state = desktop::WirelessState::Disconnected; info.last_result = desktop::WirelessResult::Ok; info.network = Info(); }
  FakeWirelessDetails() {
    strcpy(info.name, "Fake Wi-Fi");
    strcpy(list[0].ssid, "Home");
    list[0].security = desktop::WirelessSecurity::Wpa2;
    list[0].channel = 6;
    list[0].signal_percent = 90;
    strcpy(list[1].ssid, "Cafe");
    list[1].security = desktop::WirelessSecurity::Open;
    list[1].channel = 11;
    list[1].signal_percent = 40;
    strcpy(list[2].ssid, "Old");
    list[2].security = desktop::WirelessSecurity::Wep;
    list[2].channel = 1;
    list[2].signal_percent = 20;
  }
};

// The Wi-Fi properties: the networks in range, joining one (with and without the right password), leaving it.
static void test_wireless_properties() {
  TestAllocator a;
  {
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::WirelessProperties props(a);
    FakeWirelessDetails details;
    CHECK(mgr.add_window(&props));
    props.update();   // (no source yet)
    CHECK(props.connection_label().text().find(StringView("No Wi-Fi")) != StringView::npos && !props.connect_button().enabled());
    props.set_details(&details);
    props.show_adapter(5);
    w.layout();
    CHECK(details.scans == 1 && props.adapter() == 5 && props.title().equals("Wi-Fi Networks - Fake Wi-Fi") && props.grid().row_count() == 3);
    CHECK(props.connection_label().text().equals("Not connected"));
    CHECK(props.cell(0, 0).equals("Home") && props.cell(0, 1).equals("90%") && props.cell(0, 2).equals("WPA2") && props.cell(0, 3).equals("6"));
    CHECK(props.cell(1, 2).equals("Open") && props.cell(2, 2).equals("WEP") && props.cell(7, 0).empty());
    // Nothing picked: Connect is off. Picking a network turns it on; Disconnect is off while nothing is joined.
    CHECK(!props.connect_button().enabled() && !props.disconnect_button().enabled() && props.scan_button().enabled());
    props.grid().select_row(0);
    CHECK(props.connect_button().enabled());
    // A secured network needs a password; a wrong one is refused with the reason.
    click_center(w, props.connect_button());
    CHECK(props.status_label().text().find(StringView("password")) != StringView::npos && props.connection_label().text().equals("Not connected"));
    props.password_box().set_text("nope");
    click_center(w, props.connect_button());
    CHECK(props.status_label().text().equals("The password was not accepted. Type it again, then choose Connect.") && props.connection_label().text().equals("Not connected"));
    props.password_box().set_text("sesame123");
    click_center(w, props.connect_button());
    CHECK(props.status_label().text().equals("Connected to Home.") && props.password_box().text().empty());
    CHECK(props.connection_label().text().equals("Connected to Home - WPA2, channel 6, signal 90%"));
    CHECK(props.disconnect_button().enabled());
    // An open network joins without one.
    props.grid().select_row(1);
    click_center(w, props.connect_button());
    CHECK(props.connection_label().text().find(StringView("Cafe")) != StringView::npos);
    // Scan asks the adapter again; Disconnect leaves.
    click_center(w, props.scan_button());
    CHECK(details.scans == 2);
    click_center(w, props.disconnect_button());
    CHECK(props.connection_label().text().equals("Not connected") && !props.disconnect_button().enabled() && props.status_label().text().equals("Disconnected."));
    // The air changes: a network appears or goes, and a Connecting adapter cannot scan or connect.
    details.list[1].signal_percent = 55;
    props.update();
    CHECK(props.cell(1, 1).equals("55%"));
    details.info.state = desktop::WirelessState::Connecting;
    props.update();
    CHECK(!props.scan_button().enabled() && !props.connect_button().enabled() && props.disconnect_button().enabled());
    // An adapter that is gone.
    details.info.state = desktop::WirelessState::Disconnected;
    details.known = 9;
    props.update();
    CHECK(props.grid().row_count() == 0 && props.connection_label().text().find(StringView("no longer connected")) != StringView::npos && !props.scan_button().enabled());
    props.close();
    CHECK(!props.manager());
  }
  CHECK(a.live == 0);
}

// A Wi-Fi adapter's menu in the computer manager has Wi-Fi Properties as well as Properties; a wired one has only Properties.
static void test_wireless_menu() {
  TestAllocator a;
  {
    using desktop::HardwareGroup;
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    FakeInventory inv(a);
    inv.list.add(HardwareGroup::Network, "Fake e1000", "connected", 3);
    inv.list.add(HardwareGroup::Network, "Fake Wi-Fi", "Wi-Fi, not connected", 5, true);
    d.set_hardware_inventory(&inv);
    FakeWirelessDetails details;
    d.set_wireless_details(&details);
    d.open_computer_manager();
    desktop::ComputerManager& cm = d.computer_manager();
    cm.tabs().select_page(2);
    d.window().layout();
    Window& w = d.window();
    const int32_t network = cm.hardware_group_node(HardwareGroup::Network);
    CHECK(network >= 0 && cm.hardware_tree().child_count(network) == 2);
    const Point wired = node_point(cm.hardware_tree(), cm.hardware_tree().child_at(network, 0));
    const Point wifi = node_point(cm.hardware_tree(), cm.hardware_tree().child_at(network, 1));
    CHECK(!choose_context(w, cm.adapter_menu(), wifi.x, wifi.y, "Wi-Fi Networks") && !d.wireless_properties().manager());
    w.close_popup();
    CHECK(!choose_context(w, cm.wireless_menu(), wired.x, wired.y, "Wi-Fi Networks") && !d.wireless_properties().manager());
    w.close_popup();
    CHECK(choose_context(w, cm.wireless_menu(), wifi.x, wifi.y, "Wi-Fi Networks") && d.wireless_properties().manager() != nullptr);
    CHECK(d.wireless_properties().adapter() == 5 && cm.wireless_adapter() == 5 && d.wireless_properties().grid().row_count() == 3 && !d.network_properties().manager());
    // The menu still has the adapter's ordinary Properties.
    cm.activate();
    CHECK(choose_context(w, cm.wireless_menu(), wifi.x, wifi.y, "Properties") && d.network_properties().manager() != nullptr && d.network_properties().adapter() == 5);
    // The window follows the adapter once a second.
    details.info.state = desktop::WirelessState::Connected;
    details.info.network = details.list[0];
    d.step(5000000);
    CHECK(d.wireless_properties().connection_label().text().find(StringView("Connected to Home")) != StringView::npos);
  }
  CHECK(a.live == 0);
}


// --- Installed applications in the Start menu ----------------------------------------------------------------------------------

static void write_bytes(filesystem::IFileSystem& fs, const char* path, ConstByteView data) {
  UniquePointer<filesystem::IFile> file;
  uint64_t written = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
  if (file) CHECK(file->write(0, data, &written) == filesystem::Status::Ok && written == data.size());
}

static int32_t menu_index(const gui::Menu& menu, const char* text) {
  for (uint32_t i = 0; i < menu.item_count(); ++i)
    if (menu.item(i)->text.view().equals(text)) return static_cast<int32_t>(i);
  return -1;
}

// The Windows and Linux applications installed on the disk are in the Start menu as "Name (Windows)" and "Name (Linux)", after the
// desktop's own programs and before About; the list follows the disk each time the menu opens, and choosing one opens a terminal that runs it.
static void test_start_menu_installed_apps() {
  namespace layout = filesystem::layout;
  TestAllocator a;
  {
    filesystem::RamFileSystem ram(a);
    for (const char* f : layout::kFolders) ram.create_directory(f);
    for (const char* f : layout::kWindowsFolders) ram.create_directory(f);
    for (const char* f : layout::kLinuxFolders) ram.create_directory(f);
    for (const char* f : {"/Windows/ProgramData/Microsoft/Windows", "/Windows/ProgramData/Microsoft/Windows/Start Menu", layout::kWindowsStartMenuPrograms,
                          "/Windows/Program Files/Google", "/Windows/Program Files/Google/Chrome", "/Windows/Program Files/Google/Chrome/Application",
                          layout::kLinuxApplications})
      ram.create_directory(f);
    uint8_t pe[0x48] = {'M', 'Z'};
    pe[0x3C] = 0x40; pe[0x40] = 'P'; pe[0x41] = 'E';
    write_bytes(ram, "/Windows/Program Files/Google/Chrome/Application/chrome.exe", ConstByteView(pe, sizeof pe));
    // A shortcut with a relative path only (ANSI): from ...\Start Menu\Programs up to C:\ and down to Chrome.
    const char* relative = "..\\..\\..\\..\\..\\Program Files\\Google\\Chrome\\Application\\chrome.exe";
    std::vector<uint8_t> lnk(0x4C, 0);
    const uint8_t clsid[16] = {0x01, 0x14, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
    lnk[0] = 0x4C;
    memcpy(&lnk[4], clsid, 16);
    lnk[20] = 0x08;   // HasRelativePath
    lnk.push_back(uint8_t(strlen(relative)));
    lnk.push_back(0);
    lnk.insert(lnk.end(), relative, relative + strlen(relative));
    for (int i = 0; i < 4; ++i) lnk.push_back(0);
    write_bytes(ram, "/Windows/ProgramData/Microsoft/Windows/Start Menu/Programs/Google Chrome.lnk", ConstByteView(lnk.data(), lnk.size()));
    uint8_t elf[64] = {0x7F, 'E', 'L', 'F', 2, 1, 1};
    write_bytes(ram, "/Linux/usr/bin/firefox", ConstByteView(elf, sizeof elf));
    make_file(ram, "/Linux/usr/share/applications/firefox.desktop", "[Desktop Entry]\nType=Application\nName=Firefox\nExec=firefox %u\n");

    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    gui::MenuButton& start = d.start_button();
    gui::Menu& menu = start.menu();
    const uint32_t before = menu.item_count();
    CHECK(menu_index(menu, "Firefox (Linux)") < 0);
    d.set_file_system(&ram);
    const int32_t firefox = menu_index(menu, "Firefox (Linux)"), chrome = menu_index(menu, "Google Chrome (Windows)");
    const int32_t about = menu_index(menu, "Notifications"), test3d = menu_index(menu, "3D Test");
    CHECK(menu.item_count() == before + 3);
    CHECK(firefox == test3d + 2 && menu.item(static_cast<uint32_t>(test3d + 1))->separator && chrome == firefox + 1 && about == chrome + 1);

    // Uninstalled: gone the next time the menu opens. Nothing changes while it is open.
    CHECK(ram.remove("/Linux/usr/share/applications/firefox.desktop") == filesystem::Status::Ok);
    start.toggle_menu();
    CHECK(menu_index(menu, "Firefox (Linux)") < 0 && menu_index(menu, "Google Chrome (Windows)") == test3d + 2 && menu.item_count() == before + 2);
    start.toggle_menu();

    // Choosing Chrome opens a terminal in its folder, which runs it (no program launcher here: the terminal says it cannot run it yet).
    CHECK(!d.terminal().manager());
    start.activate(menu.item(static_cast<uint32_t>(menu_index(menu, "Google Chrome (Windows)"))));
    CHECK(d.terminal().manager() != nullptr);
    CHECK(d.terminal().shell().cwd().equals("/Windows/Program Files/Google/Chrome/Application"));
    bool ran = false;
    for (uint32_t i = 0; i < d.terminal().view().line_count(); ++i)
      if (d.terminal().view().line(i).find(StringView("\"/Windows/Program Files/Google/Chrome/Application/chrome.exe\"")) != StringView::npos) ran = true;
    CHECK(ran);

    // Everything uninstalled: the separator goes too.
    CHECK(ram.remove("/Windows/ProgramData/Microsoft/Windows/Start Menu/Programs/Google Chrome.lnk") == filesystem::Status::Ok);
    start.toggle_menu();
    start.toggle_menu();
    CHECK(menu.item_count() == before && menu_index(menu, "Google Chrome (Windows)") < 0);
  }
  CHECK(a.live == 0);
}

// --- The Bluetooth window ------------------------------------------------------------------------------------

struct FakeBluetoothDetails final : desktop::IBluetoothDetails {
  using Row = desktop::BluetoothDeviceRow;
  uint32_t known = 0;
  desktop::BluetoothAdapterInfo info;
  Row rows[3];
  uint32_t row_count = 3;
  desktop::BluetoothPrompt question;
  int discovery_calls = 0, connects = 0, disconnects = 0, forgets = 0, auto_calls = 0;
  bool confirm_answer = false, confirmed = false;
  int32_t typed = -1;
  uint8_t last_key[6] = {};
  desktop::BluetoothResult connect_result = desktop::BluetoothResult::Ok;
  bool is_bluetooth(uint32_t id) override { return id == known; }
  bool adapter(uint32_t id, desktop::BluetoothAdapterInfo* out) override {
    if (id != known) return false;
    *out = info;
    return true;
  }
  bool set_discovery(uint32_t, bool on) override { ++discovery_calls; info.discovering = on; return true; }
  void set_auto_reconnect(uint32_t, bool on) override { ++auto_calls; info.auto_reconnect = on; }
  uint32_t devices(uint32_t, Row* out, uint32_t capacity) override {
    uint32_t n = 0;
    for (; n < row_count && n < capacity; ++n) out[n] = rows[n];
    return n;
  }
  desktop::BluetoothResult connect(uint32_t, const uint8_t key[6]) override {
    ++connects;
    for (int i = 0; i < 6; ++i) last_key[i] = key[i];
    if (connect_result == desktop::BluetoothResult::Ok)
      for (uint32_t i = 0; i < row_count; ++i)
        if (rows[i].key[0] == key[0]) rows[i].state = desktop::BluetoothDeviceState::Connecting;
    return connect_result;
  }
  void disconnect(uint32_t, const uint8_t key[6]) override {
    ++disconnects;
    for (uint32_t i = 0; i < row_count; ++i)
      if (rows[i].key[0] == key[0]) rows[i].state = desktop::BluetoothDeviceState::Disconnected;
    question = desktop::BluetoothPrompt();
  }
  void forget(uint32_t, const uint8_t key[6]) override {
    ++forgets;
    for (uint32_t i = 0; i < row_count; ++i)
      if (rows[i].key[0] == key[0]) rows[i].paired = false;
  }
  bool prompt(uint32_t, desktop::BluetoothPrompt* out) override {
    if (question.kind == desktop::BluetoothPromptKind::None) return false;
    *out = question;
    return true;
  }
  void answer_confirm(uint32_t, bool accepted) override { confirmed = true; confirm_answer = accepted; question = desktop::BluetoothPrompt(); }
  void answer_passkey(uint32_t, uint32_t passkey) override { typed = static_cast<int32_t>(passkey); question = desktop::BluetoothPrompt(); }
  static void set_text(char* out, uint32_t capacity, const char* text) {
    uint32_t n = 0;
    for (; text[n] && n + 1 < capacity; ++n) out[n] = text[n];
    out[n] = 0;
  }
  FakeBluetoothDetails() {
    set_text(info.name, sizeof info.name, "Fake Bluetooth");
    set_text(info.address, sizeof info.address, "11:22:33:44:55:66");
    info.ready = true;
    set_text(rows[0].name, sizeof rows[0].name, "Keyboard");
    set_text(rows[0].address, sizeof rows[0].address, "C6:C5:C4:C3:C2:C1");
    set_text(rows[0].kind, sizeof rows[0].kind, "Keyboard");
    rows[0].key[0] = 0xC1;
    rows[0].signal_percent = 90;
    rows[0].paired = true;
    set_text(rows[1].name, sizeof rows[1].name, "Mouse");
    set_text(rows[1].address, sizeof rows[1].address, "D6:D5:D4:D3:D2:D1");
    set_text(rows[1].kind, sizeof rows[1].kind, "Mouse");
    rows[1].key[0] = 0xD1;
    rows[1].signal_percent = 60;
    rows[2].address[0] = 0;
    set_text(rows[2].address, sizeof rows[2].address, "A1:A2:A3:A4:A5:A6");   // no name
    set_text(rows[2].kind, sizeof rows[2].kind, "Headset");
    rows[2].key[0] = 0xA6;
    rows[2].signal_percent = -1;
    rows[2].supported = false;
  }
};

static void test_bluetooth_properties() {
  TestAllocator a;
  {
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::BluetoothProperties props(a);
    FakeBluetoothDetails details;
    CHECK(mgr.add_window(&props));
    props.update();
    CHECK(props.adapter_label().text().find(StringView("No Bluetooth")) != StringView::npos && !props.connect_button().enabled() && !props.search_button().enabled());
    props.set_details(&details);
    props.show_adapter(0);
    w.layout();
    CHECK(details.discovery_calls == 1 && props.grid().row_count() == 3 && props.title().equals("Bluetooth Devices - Fake Bluetooth"));
    CHECK(props.adapter_label().text().equals("Fake Bluetooth (11:22:33:44:55:66) - looking for devices..."));
    CHECK(props.cell(0, 0).equals("Keyboard") && props.cell(0, 1).equals("Keyboard") && props.cell(0, 2).equals("90%") && props.cell(0, 3).equals("Paired"));
    CHECK(props.cell(1, 3).equals("Not paired") && props.cell(2, 0).equals("A1:A2:A3:A4:A5:A6") && props.cell(2, 2).empty() && props.cell(2, 3).equals("Not supported yet") && props.cell(7, 0).empty());
    CHECK(!props.prompt_row().visible() && props.search_button().text().equals("Stop"));
    // The automatic reconnection of paired devices: off at first, ticking the box changes the adapter's setting, and the box follows the adapter when it changes by itself.
    CHECK(props.auto_reconnect_box().enabled() && !props.auto_reconnect_box().checked() && props.auto_reconnect_box().text().find(StringView("paired devices")) != StringView::npos && details.auto_calls == 0);
    click_center(w, props.auto_reconnect_box());
    CHECK(props.auto_reconnect_box().checked() && details.auto_calls == 1 && details.info.auto_reconnect && props.status_label().text().find(StringView("connect again")) != StringView::npos);
    details.info.auto_reconnect = false;
    props.update();
    CHECK(!props.auto_reconnect_box().checked() && details.auto_calls == 1);                  // (set from the adapter: not a change the user made)
    click_center(w, props.auto_reconnect_box());
    click_center(w, props.auto_reconnect_box());
    CHECK(!props.auto_reconnect_box().checked() && details.auto_calls == 3 && !details.info.auto_reconnect);
    // Nothing picked: the actions are off. A device that can be connected enables Connect (and Forget if it is paired); one that cannot, nothing.
    CHECK(!props.connect_button().enabled() && !props.disconnect_button().enabled() && !props.forget_button().enabled());
    props.grid().select_row(0);
    CHECK(props.connect_button().enabled() && props.forget_button().enabled() && !props.disconnect_button().enabled());
    props.grid().select_row(2);
    CHECK(!props.connect_button().enabled() && !props.forget_button().enabled());
    // Connecting: the adapter is asked for the picked device; the row follows the device's state.
    props.grid().select_row(0);
    click_center(w, props.connect_button());
    CHECK(details.connects == 1 && details.last_key[0] == 0xC1 && props.status_label().text().equals("Connecting to Keyboard...") && props.cell(0, 3).equals("Connecting..."));
    CHECK(props.grid().selected_row() == 0 && props.disconnect_button().enabled() && !props.connect_button().enabled());
    details.rows[0].state = desktop::BluetoothDeviceState::Connected;
    props.update();
    CHECK(props.cell(0, 3).equals("Connected") && props.disconnect_button().enabled());
    click_center(w, props.disconnect_button());
    CHECK(details.disconnects == 1 && props.cell(0, 3).equals("Paired") && props.status_label().text().equals("Disconnected."));
    click_center(w, props.forget_button());   // (deleting a pairing asks first, and Cancel is the default answer)
    CHECK(props.forget_dialog().showing() && details.forgets == 0 && props.forget_dialog().default_choice() == MessageDialog::Choice::Decline);
    props.forget_dialog().accept_button().click();
    CHECK(details.forgets == 1 && props.cell(0, 3).equals("Not paired") && !props.forget_button().enabled());
    // Refusals and failures say why.
    details.connect_result = desktop::BluetoothResult::Busy;
    click_center(w, props.connect_button());
    CHECK(props.status_label().text().find(StringView("busy")) != StringView::npos);
    details.connect_result = desktop::BluetoothResult::Ok;
    details.rows[1].state = desktop::BluetoothDeviceState::Failed;
    FakeBluetoothDetails::set_text(details.rows[1].failure, sizeof details.rows[1].failure, "wrong passkey");
    props.update();
    CHECK(props.cell(1, 3).equals("Failed: wrong passkey"));
    props.grid().select_row(1);
    CHECK(props.connect_button().enabled());                        // (a failed attempt can be tried again)
    // Search toggles the discovery.
    click_center(w, props.search_button());
    CHECK(details.discovery_calls == 2 && !details.info.discovering && props.search_button().text().equals("Search") && props.adapter_label().text().find(StringView("ready")) != StringView::npos);
    click_center(w, props.search_button());
    CHECK(details.info.discovering && props.search_button().text().equals("Stop"));
    // A device whose signal changes updates its row; the selection stays on the same device when the order changes.
    props.grid().select_row(1);
    details.rows[1].signal_percent = 95;
    std::swap(details.rows[0], details.rows[1]);
    props.update();
    CHECK(props.cell(0, 0).equals("Mouse") && props.cell(0, 2).equals("95%") && props.grid().selected_row() == 0);
    std::swap(details.rows[0], details.rows[1]);
    props.update();
    // The pairing asks the user: numbers to compare...
    details.rows[0].state = desktop::BluetoothDeviceState::Pairing;
    details.question.kind = desktop::BluetoothPromptKind::ConfirmNumber;
    details.question.number = 4321;
    FakeBluetoothDetails::set_text(details.question.device, sizeof details.question.device, "Keyboard");
    props.update();
    w.layout();
    CHECK(props.prompt_row().visible() && props.prompt_label().text().equals("Does Keyboard show 004321?") && props.accept_button().visible() && !props.passkey_box().visible());
    CHECK(props.accept_button().text().equals("Yes") && props.reject_button().text().equals("No"));
    click_center(w, props.accept_button());
    CHECK(details.confirmed && details.confirm_answer && !props.prompt_row().visible());
    // ...a passkey the device shows, typed here (digits only, at most six)...
    details.question.kind = desktop::BluetoothPromptKind::EnterPasskey;
    FakeBluetoothDetails::set_text(details.question.device, sizeof details.question.device, "Keyboard");
    props.update();
    w.layout();
    CHECK(props.prompt_row().visible() && props.passkey_box().visible() && props.prompt_label().text().equals("Type the passkey Keyboard shows:") && props.accept_button().text().equals("OK"));
    click_center(w, props.accept_button());
    CHECK(details.typed < 0 && props.status_label().text().find(StringView("passkey")) != StringView::npos);
    props.passkey_box().set_text("12ab");
    click_center(w, props.accept_button());
    CHECK(details.typed < 0 && props.status_label().text().find(StringView("digits")) != StringView::npos);
    props.passkey_box().set_text("654321");
    click_center(w, props.accept_button());
    CHECK(details.typed == 654321 && !props.prompt_row().visible());
    // ...or a passkey shown here for the device's user to type: only Cancel, which stops the connection.
    details.rows[0].state = desktop::BluetoothDeviceState::Pairing;
    details.question.kind = desktop::BluetoothPromptKind::ShowPasskey;
    details.question.number = 123456;
    FakeBluetoothDetails::set_text(details.question.device, sizeof details.question.device, "Keyboard");
    props.update();
    w.layout();
    CHECK(props.prompt_label().text().equals("Type 123456 on Keyboard, then press Enter.") && !props.accept_button().visible() && !props.passkey_box().visible() && props.reject_button().text().equals("Cancel"));
    const int before = details.disconnects;
    click_center(w, props.reject_button());
    CHECK(details.disconnects == before + 1 && props.status_label().text().equals("Pairing cancelled.") && !props.prompt_row().visible());
    // An adapter that is gone, or not ready.
    details.known = 9;
    props.update();
    CHECK(props.grid().row_count() == 0 && props.adapter_label().text().find(StringView("no longer connected")) != StringView::npos && !props.search_button().enabled() && !props.auto_reconnect_box().enabled());
    details.known = 0;
    details.info.ready = false;
    props.update();
    CHECK(props.adapter_label().text().find(StringView("not ready")) != StringView::npos && props.grid().row_count() == 0 && !props.connect_button().enabled());
    props.close();
    CHECK(!props.manager());
  }
  CHECK(a.live == 0);
}

// A Bluetooth adapter has its own group in the computer manager's hardware tree, and a menu with Bluetooth Settings, which opens the window for that adapter.
// The question when a USB4 device asks for PCIe: one device at a time, "Don't Allow" the default, each button's answer passed on.
struct FakeApprovals final : desktop::IThunderboltApprovals {
  std::vector<Request> waiting;
  std::vector<std::pair<uint64_t, int>> answers;   // (id, 2 always / 1 once / 0 no)
  bool next_request(Request* out) override {
    for (const Request& r : waiting) {
      bool answered = false;
      for (const auto& a : answers) answered = answered || a.first == r.id;
      if (!answered) { *out = r; return true; }
    }
    return false;
  }
  void approve(uint64_t id, bool always) override { answers.push_back({id, always ? 2 : 1}); }
  void deny(uint64_t id) override { answers.push_back({id, 0}); }
  void add(uint64_t id, const char* vendor, const char* name) {
    Request r;
    r.id = id;
    snprintf(r.vendor, sizeof r.vendor, "%s", vendor);
    snprintf(r.name, sizeof r.name, "%s", name);
    waiting.push_back(r);
  }
};

static void test_thunderbolt_prompts() {
  TestAllocator a;
  {
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    FakeApprovals approvals;
    desktop::ThunderboltPrompts prompts(a, mgr, approvals);
    prompts.pump();
    CHECK(!prompts.asking() && !prompts.dialog().showing());          // nothing waiting: nothing asked
    approvals.add(11, "CalDigit", "TS4 Dock");
    approvals.add(22, "OWC", "Envoy Express");
    prompts.pump();
    CHECK(prompts.asking() && prompts.dialog().showing() && prompts.dialog().default_choice() == MessageDialog::Choice::Decline);
    CHECK(prompts.dialog().title().equals("Thunderbolt") && prompts.dialog().accept_button().text().equals("Always Allow") &&
          prompts.dialog().alternate_button().text().equals("Allow Once") && prompts.dialog().decline_button().text().equals("Don't Allow"));
    prompts.pump();
    CHECK(approvals.answers.empty());                                 // (no answer while the dialog is open)
    prompts.dialog().decline_button().click();                        // the default: nothing allowed
    prompts.pump();
    CHECK(approvals.answers.size() == 1 && approvals.answers[0] == std::make_pair(uint64_t{11}, 0));
    CHECK(prompts.asking() && prompts.dialog().showing());            // the next device at once
    prompts.dialog().alternate_button().click();
    prompts.pump();
    CHECK(approvals.answers.size() == 2 && approvals.answers[1] == std::make_pair(uint64_t{22}, 1) && !prompts.asking());
    approvals.add(33, "Sonnet", "eGPU Breakaway Box");
    prompts.pump();
    prompts.dialog().accept_button().click();
    prompts.pump();
    CHECK(approvals.answers.size() == 3 && approvals.answers[2] == std::make_pair(uint64_t{33}, 2));
    // Escape is "Don't Allow".
    approvals.add(44, "Apple", "Pro Display XDR");
    prompts.pump();
    KeyArgs esc;
    esc.usage = hardware::key::kEscape;
    w.key(esc);
    prompts.pump();
    CHECK(approvals.answers.size() == 4 && approvals.answers[3] == std::make_pair(uint64_t{44}, 0));
  }
  CHECK(a.live == 0);
}

static void test_bluetooth_menu() {
  TestAllocator a;
  {
    using desktop::HardwareGroup;
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    FakeInventory inv(a);
    inv.list.add(HardwareGroup::Network, "Fake e1000", "connected", 3);
    inv.list.add(HardwareGroup::Bluetooth, "Fake Bluetooth", "ready, 0 connected", 0, false, true);
    d.set_hardware_inventory(&inv);
    FakeBluetoothDetails details;
    d.set_bluetooth_details(&details);
    d.open_computer_manager();
    desktop::ComputerManager& cm = d.computer_manager();
    cm.tabs().select_page(2);
    d.window().layout();
    Window& w = d.window();
    const int32_t group = cm.hardware_group_node(HardwareGroup::Bluetooth);
    CHECK(group >= 0 && cm.hardware_tree().child_count(group) == 1 && cm.hardware_tree().node_text(group).equals("Bluetooth"));
    const Point adapter = node_point(cm.hardware_tree(), cm.hardware_tree().child_at(group, 0));
    const int32_t network = cm.hardware_group_node(HardwareGroup::Network);
    const Point wired = node_point(cm.hardware_tree(), cm.hardware_tree().child_at(network, 0));
    CHECK(!choose_context(w, cm.bluetooth_menu(), wired.x, wired.y, "Bluetooth Devices") && !d.bluetooth_properties().manager());
    w.close_popup();
    CHECK(choose_context(w, cm.bluetooth_menu(), adapter.x, adapter.y, "Bluetooth Devices") && d.bluetooth_properties().manager() != nullptr);
    CHECK(d.bluetooth_properties().adapter() == 0 && cm.bluetooth_adapter() == 0 && d.bluetooth_properties().grid().row_count() == 3 && details.discovery_calls == 1);
    // The window follows the adapter several times a second.
    details.rows[0].signal_percent = 33;
    d.step(5000000);
    d.step(5300000);
    CHECK(d.bluetooth_properties().cell(0, 2).equals("33%"));
  }
  CHECK(a.live == 0);
}

// Display Settings is no longer in the Start menu: it is in the menu of the Displays group of the computer manager's hardware tree.
// The Start menu has a search box that is focused as soon as the menu opens: typing filters the entries (fuzzy, ignoring case) and Enter runs the first match.
static void test_start_menu_search() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    Window& w = d.window();
    CHECK(MenuPopup::fuzzy_match("", "Paint") && MenuPopup::fuzzy_match("pnt", "Paint") && MenuPopup::fuzzy_match("MEDIA", "Media Player"));
    CHECK(!MenuPopup::fuzzy_match("tnp", "Paint") && !MenuPopup::fuzzy_match("paintx", "Paint"));

    d.start_button().toggle_menu();
    CHECK(d.start_button().open() && w.popup());
    const uint32_t full_height = w.popup()->bounds().height;
    type_char(w, 't');
    type_char(w, 'e');
    type_char(w, 'x');                                       // typed straight into the search box
    w.render();
    CHECK(d.start_button().open() && w.popup()->bounds().height == full_height);   // the menu keeps its size while filtered
    press(w, hardware::key::kBackspace);
    press(w, hardware::key::kBackspace);
    press(w, hardware::key::kBackspace);
    CHECK(d.start_button().open());
    type_char(w, 'C');
    type_char(w, 'A');
    type_char(w, 'L');                                       // "Calculator" is the first match ("Calendar" is the other)
    const uint32_t before = d.calculator_count();
    press(w, hardware::key::kEnter);
    CHECK(!d.start_button().open() && d.calculator_count() == before + 1);

    // Reopened, the search box is empty again.
    d.start_button().toggle_menu();
    CHECK(d.start_button().open());
    press(w, hardware::key::kEscape);
    CHECK(!d.start_button().open());
  }
  CHECK(a.live == 0);
}

// A caret blinks: shown for half a second, hidden for half a second, solid again right after a key press or click. The window is only redrawn
// when the caret of the focused control changed.
static void test_caret_blink() {
  TestAllocator a;
  Theme theme;
  {
    Screen screen(a, 300, 100);
    Window w(a, screen.renderer, theme, {300, 100});
    TextBox box(a);
    box.set_bounds({10, 10, 200, 24});
    w.add(&box);
    w.set_focus(&box);
    w.tick(100000);
    w.render();
    CHECK(w.caret_visible() && !w.dirty());
    w.tick(400000);                                         // still in the shown half
    CHECK(w.caret_visible() && !w.dirty());
    w.tick(600000);                                         // 0.6 s on: hidden, and the window wants a frame
    CHECK(!w.caret_visible() && w.dirty());
    w.render();
    w.tick(700000);
    CHECK(!w.caret_visible() && !w.dirty());                 // no change, no frame
    w.tick(1100000);
    CHECK(w.caret_visible() && w.dirty());
    w.render();
    w.tick(1700000);                                         // hidden again ...
    CHECK(!w.caret_visible());
    type_char(w, 'x');                                       // ... a key makes it solid and restarts the period
    CHECK(w.caret_visible());
    w.tick(2100000);
    CHECK(w.caret_visible());
    w.tick(2300000);
    CHECK(!w.caret_visible());

    // Without a control that shows a caret the clock does not cost frames.
    w.set_focus(nullptr);
    w.render();
    w.tick(3000000);
    CHECK(!w.dirty());
  }
  CHECK(a.live == 0);
}

static void test_display_settings_entry() {
  TestAllocator a;
  {
    using desktop::HardwareGroup;
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    CHECK(d.start_button().menu().item_count() == 34);   // Explorer, Computer Manager, Text Editor, Word Processor, Presenter, Video Editor, PDF Viewer, Spreadsheet, Database, Web Browser, Terminal, Calculator, Email, Calendar, To-Do, File Transfer, Remote Desktop, VPN Connections, App Manager, Assistant, Maps, Bible, Knowledge Base, Education, Paint, Media Player, Video Viewer, 3D Test, Notifications, Install TheoryCraftOS..., About, a line, Shut Down
    FakeInventory inv(a);
    inv.list.add(HardwareGroup::Displays, "Monitor A", "HDMI-1");
    d.set_hardware_inventory(&inv);
    d.open_computer_manager();
    desktop::ComputerManager& cm = d.computer_manager();
    cm.tabs().select_page(2);
    d.window().layout();
    Window& w = d.window();
    const int32_t displays = cm.hardware_group_node(HardwareGroup::Displays);
    CHECK(displays >= 0 && !d.display_settings().manager());
    const Point p = node_point(cm.hardware_tree(), displays);
    CHECK(choose_context(w, cm.display_menu(), p.x, p.y, "Display Settings") && d.display_settings().manager() != nullptr);
    CHECK(strcmp(cm.title().data(), "Computer Manager") == 0);

    // A network adapter's Properties opens its window, which follows the adapter once a second. (The display settings window is out of the way.)
    d.display_settings().close();
    cm.activate();
    inv.list.add(HardwareGroup::Network, "Fake e1000", "connected", 3);
    inv.changed = true;
    FakeNetworkDetails details;
    d.set_network_details(&details);
    cm.update(1000000);
    const int32_t network = cm.hardware_group_node(HardwareGroup::Network);
    CHECK(network >= 0 && !d.network_properties().manager());
    const Point q = node_point(cm.hardware_tree(), cm.hardware_tree().child_at(network, 0));
    CHECK(choose_context(w, cm.adapter_menu(), q.x, q.y, "Properties") && d.network_properties().manager() != nullptr);
    CHECK(d.network_properties().adapter() == 3 && d.network_properties().cell(desktop::NetworkProperties::kAddress, 1).equals("10.0.2.15"));
    details.info.link_up = false;
    d.step(5000000);
    CHECK(d.network_properties().cell(desktop::NetworkProperties::kLink, 1).equals("Disconnected"));
  }
  CHECK(a.live == 0);
}

// A fake that knows the sound cards by number; one table of facts per card, as SystemInventory would make from the class interface.
struct FakeDeviceDetails final : desktop::IDeviceDetails {
  uint32_t cards = 2;
  uint32_t volume = 70;
  int reads = 0;
  bool describe(desktop::HardwareGroup group, uint32_t id, desktop::DevicePropertyList* out) override {
    ++reads;
    out->clear();
    if (group == desktop::HardwareGroup::Audio && id < cards) {
      strcpy(out->title, id == 0 ? "HDA Codec" : "USB Headset");
      out->add("Type", "Sound card");
      out->add("Driver", out->title);
      String v(*alloc);
      v.append_uint(volume);
      v.append(" %");
      out->add("Volume", v.view());
      return true;
    }
    if (group == desktop::HardwareGroup::Displays && id == 0) {
      strcpy(out->title, "Monitor A");
      out->add("Type", "Display");
      return true;
    }
    return false;
  }
  allocators::IAllocator* alloc = nullptr;
};

// Every device of a kind gets the same Properties window, whatever its driver, and the computer manager needs nothing per driver.
static void test_device_properties() {
  TestAllocator a;
  {
    using desktop::HardwareGroup;
    using P = desktop::DeviceProperties;
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    FakeInventory inv(a);
    FakeDeviceDetails details;
    details.alloc = &a;
    inv.list.add(HardwareGroup::Displays, "Monitor A", "HDMI-1", 0);
    inv.list.add(HardwareGroup::Audio, "HDA Codec", "48 kHz", 0);
    inv.list.add(HardwareGroup::Audio, "USB Headset", "48 kHz", 1);
    d.set_hardware_inventory(&inv);
    d.set_device_details(&details);
    d.open_computer_manager();
    desktop::ComputerManager& cm = d.computer_manager();
    cm.tabs().select_page(2);
    d.window().layout();
    Window& w = d.window();
    const int32_t audio = cm.hardware_group_node(HardwareGroup::Audio);
    CHECK(audio >= 0 && cm.hardware_tree().child_count(audio) == 2 && !d.device_properties().manager());

    // Properties of the second card opens the window for that card (the menu is the same for both).
    const Point q = node_point(cm.hardware_tree(), cm.hardware_tree().child_at(audio, 1));
    CHECK(choose_context(w, cm.device_menu(), q.x, q.y, "Properties") && d.device_properties().manager() != nullptr);
    P& props = d.device_properties();
    CHECK(cm.device_group() == HardwareGroup::Audio && cm.device_id() == 1 && props.group() == HardwareGroup::Audio && props.device() == 1);
    CHECK(props.title().equals("USB Headset Properties") && props.grid().row_count() == 3);
    CHECK(props.cell(0, 0).equals("Type") && props.cell(0, 1).equals("Sound card") && props.value("Volume").equals("70 %"));
    CHECK(props.status().empty());

    // The window follows the device once a second, in place.
    props.grid().select_row(2);
    details.volume = 35;
    d.step(5000000);
    CHECK(props.value("Volume").equals("35 %") && props.grid().selected_row() == 2);

    // The first card is the same window showing another device. (The window is in the way of the tree, so it is closed between the clicks.)
    props.close();
    cm.activate();
    const Point r = node_point(cm.hardware_tree(), cm.hardware_tree().child_at(audio, 0));
    CHECK(choose_context(w, cm.device_menu(), r.x, r.y, "Properties") && props.device() == 0 && props.title().equals("HDA Codec Properties"));

    // A display has Properties besides Display Settings; Properties opens the same window.
    props.close();
    cm.activate();
    const int32_t displays = cm.hardware_group_node(HardwareGroup::Displays);
    const Point m = node_point(cm.hardware_tree(), cm.hardware_tree().child_at(displays, 0));
    CHECK(choose_context(w, cm.monitor_menu(), m.x, m.y, "Properties") && props.group() == HardwareGroup::Displays && props.title().equals("Monitor A Properties"));
    props.close();
    cm.activate();
    CHECK(!d.display_settings().manager() && choose_context(w, cm.monitor_menu(), m.x, m.y, "Display Settings") && d.display_settings().manager() != nullptr);

    d.display_settings().close();
    cm.activate();
    // The device goes away: the window says so and shows nothing. Another device under its number is not it either.
    props.show_device(HardwareGroup::Audio, 1);
    CHECK(props.grid().row_count() == 3);
    details.cards = 1;
    props.update();
    CHECK(props.grid().row_count() == 0 && props.status().equals("This device is no longer connected. Close this window."));
    details.cards = 2;
    props.show_device(HardwareGroup::Audio, 0);
    CHECK(props.grid().row_count() == 3 && props.status().empty());
    props.set_details(nullptr);
    CHECK(props.grid().row_count() == 0 && props.status().equals("No device information is available."));
  }
  CHECK(a.live == 0);
}

// --- Text editor ---------------------------------------------------------------------------------------------

static void type_text(Window& w, const char* text) {
  for (; *text; ++text) type_char(w, *text);
}
static bool text_is(TextEditor& e, const char* expected) { return e.text().equals(expected); }

static void test_text_editor() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    TextEditor ed(a);
    ed.set_bounds({10, 10, 300, 100});
    w.add(&ed);
    w.layout();
    w.set_focus(&ed);
    Counter edits, moves;
    ed.on_changed(edits.handler());
    ed.on_caret_moved(moves.handler());
    CHECK(ed.line_count() == 1 && !ed.modified());

    type_text(w, "ab");
    press(w, key::kEnter);
    type_text(w, "  cd");
    press(w, key::kEnter);                      // keeps the indentation
    type_text(w, "ef");
    CHECK(text_is(ed, "ab\n  cd\n  ef") && ed.modified() && edits.count == 10);
    CHECK(ed.line_count() == 3 && ed.caret_line() == 2 && ed.caret_column() == 4 && ed.line_length(1) == 4);

    // Up and Down aim for the column they started from.
    press(w, key::kUp);
    CHECK(ed.caret_line() == 1 && ed.caret_column() == 4);
    press(w, key::kUp);
    CHECK(ed.caret_line() == 0 && ed.caret_column() == 2);
    press(w, key::kDown);
    CHECK(ed.caret_line() == 1 && ed.caret_column() == 4);
    press(w, 0x4A);                             // Home
    CHECK(ed.caret() == 3);
    press(w, 0x4D);                             // End
    CHECK(ed.caret() == 7);
    press(w, key::kLeft);
    press(w, key::kRight);
    CHECK(ed.caret() == 7);

    // Selecting and replacing.
    press(w, key::kLeft, modifier::kLeftShift);
    press(w, key::kLeft, modifier::kLeftShift);
    CHECK(ed.has_selection() && ed.selection_start() == 5 && ed.selection_end() == 7);
    type_char(w, 'X');
    CHECK(text_is(ed, "ab\n  X\n  ef") && !ed.has_selection());

    // Line breaks are deleted like any other character.
    press(w, 0x4A);
    press(w, key::kBackspace);                  // at the start of the line: it joins the previous one
    CHECK(ed.line_count() == 2 && text_is(ed, "ab  X\n  ef") && ed.caret() == 2);
    press(w, 0x4C);                             // Delete the character after the caret
    CHECK(text_is(ed, "ab X\n  ef"));

    // Clipboard: copy everything, paste it at the end.
    press(w, key::kA, modifier::kLeftControl);
    CHECK(ed.selection_start() == 0 && ed.selection_end() == ed.text().size());
    press(w, key::kA + 2, modifier::kLeftControl);
    press(w, 0x4D, modifier::kLeftControl);
    CHECK(ed.caret() == ed.text().size());
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(text_is(ed, "ab X\n  efab X\n  ef"));
    press(w, 0x4A, modifier::kLeftControl);
    press(w, 0x4D, modifier::kLeftShift);       // select the first line
    press(w, key::kA + 23, modifier::kLeftControl);   // cut it
    CHECK(text_is(ed, "\n  efab X\n  ef") && ed.caret() == 0);
    press(w, key::kA + 18, modifier::kLeftControl);  // not the editor's: left for the parent
    CHECK(text_is(ed, "\n  efab X\n  ef"));

    // Tabs show as spaces up to the next multiple of four.
    ed.set_text("");
    CHECK(!ed.modified() && ed.line_count() == 1);
    press(w, key::kTab);
    type_char(w, 'x');
    CHECK(text_is(ed, "\tx") && ed.caret_column() == 5 && ed.offset_at(0, 1) == 0 && ed.offset_at(0, 2) == 1 && ed.column_at(0, 1) == 4);
    ed.set_read_only(true);
    type_char(w, 'y');
    CHECK(text_is(ed, "\tx"));
    ed.set_read_only(false);

    // Long text scrolls and keeps the caret in view.
    String lines(a);
    for (int i = 0; i < 40; ++i) {
      lines.append("line number ");
      lines.append_uint(static_cast<uint64_t>(i));
      lines.append(i == 5 ? " with a very long tail that does not fit in the editor width at all, not even close" : "");
      lines.append("\n");
    }
    ed.set_text(lines.view());
    w.layout();
    CHECK(ed.line_count() == 41 && ed.vertical_scroll_bar().visible() && ed.horizontal_scroll_bar().visible() && ed.top_line() == 0);
    press(w, 0x4D, modifier::kLeftControl);
    CHECK(ed.caret_line() == 40 && ed.top_line() > 0 && ed.caret_line() < ed.top_line() + ed.visible_lines());
    press(w, 0x4A, modifier::kLeftControl);
    CHECK(ed.top_line() == 0);
    for (int i = 0; i < 5; ++i) press(w, key::kDown);
    press(w, 0x4D);
    CHECK(ed.left_column() > 0 && ed.caret_column() > ed.visible_columns());
    press(w, 0x4A);
    CHECK(ed.left_column() == 0);
    press(w, 0x4E);                             // Page Down
    CHECK(ed.caret_line() == 5 + ed.visible_lines() - 1);
    w.mouse_wheel(60, 60, -1);
    CHECK(ed.top_line() >= 3);
    w.render();

    // The mouse places the caret and drags selections.
    ed.set_text("alpha\nbeta\ngamma");
    w.layout();
    const Point c = ed.cell_origin(1, 2);
    click(w, 10 + c.x, 10 + c.y + 4);
    CHECK(ed.caret() == 8 && !ed.has_selection());
    const Point d = ed.cell_origin(2, 3);
    w.mouse_move(10 + c.x, 10 + c.y + 4);
    w.mouse_button(10 + c.x, 10 + c.y + 4, MouseButton::Left, true);
    w.mouse_move(10 + d.x, 10 + d.y + 4);
    w.mouse_button(10 + d.x, 10 + d.y + 4, MouseButton::Left, false);
    CHECK(ed.selection_start() == 8 && ed.selection_end() == 14);
    w.render();
    ed.set_max_length(10);
    CHECK(!ed.insert_text("0123456789"));
    CHECK(!ed.set_text("this is longer than ten"));
  }
  CHECK(a.live == 0);
}

static void test_media_player() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/note.txt", "this is not media at all, just words");
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    gui::NoticeDialog notices(a);
    desktop::MediaPlayer mp(a);
    mp.set_notices(&notices);
    CHECK(mgr.add_window(&mp));
    w.layout();
    CHECK(mp.title().equals("Media Player") && mp.kind() == desktop::MediaPlayer::Kind::None);
    CHECK(desktop::MediaPlayer::is_media_name("Song.MP3") && desktop::MediaPlayer::is_media_name("clip.mp4") && !desktop::MediaPlayer::is_media_name("notes.txt"));
    // Without storage, or with a file that is not media, the player says so in the notice dialog.
    CHECK(!mp.open_file("/note.txt") && notices.showing() && notices.kind() == gui::NoticeKind::Error);
    notices.close();
    mp.set_file_system(&fs);
    CHECK(!mp.open_file("/missing.wav") && notices.showing() && notices.message().first(36).equals("\"missing.wav\" could not be opened be"));
    notices.close();
    CHECK(!mp.open_file("/note.txt") && notices.showing() && mp.kind() == desktop::MediaPlayer::Kind::None);
    notices.close();
    mgr.remove_window(&mp);
    // With a sound mixer: sound files of two kinds are played from the file, a piece at a time.
    {
      FakeDevice device;
      audio::AudioMixer mixer(device, a);
      CHECK(mixer.initialize());
      desktop::MediaPlayer sound_player(a);
      sound_player.set_notices(&notices);
      sound_player.set_services(&mixer, nullptr, nullptr);
      sound_player.set_file_system(&fs);
      CHECK(mgr.add_window(&sound_player));
      w.layout();
      media::AudioData tone(a);
      audio::StreamFormat format;
      format.sample_rate = 8000;
      format.channels = 1;
      CHECK(tone.create(format, 16000));
      for (uint64_t i = 0; i < 16000; ++i) tone.samples()[i] = static_cast<int16_t>((i % 80) * 300 - 12000);
      ByteBuffer wav(a), flac(a);
      CHECK(media::encode_wav(tone, &wav) && media::encode_flac(tone, &flac));
      const struct { const char* path; ConstByteView bytes; } files[2] = {{"/tone.wav", wav.view()}, {"/tone.flac", flac.view()}};
      for (const auto& f : files) {
        UniquePointer<filesystem::IFile> file;
        uint64_t written = 0;
        CHECK(fs.open_file(f.path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok && file->write(0, f.bytes, &written) == filesystem::Status::Ok);
        file.reset();
        CHECK(sound_player.open_file(f.path) && sound_player.kind() == desktop::MediaPlayer::Kind::Audio && !notices.showing());
        CHECK(sound_player.audio_player()->duration() == 16000 && sound_player.audio_player()->playing());
        for (int i = 0; i < 20; ++i) {
          sound_player.audio_player()->update();
          mixer.pump();
          device.play_all();
        }
        CHECK(sound_player.audio_player()->position() > 1000);
        sound_player.close_media();
        CHECK(sound_player.kind() == desktop::MediaPlayer::Kind::None && sound_player.audio_player()->state() == audio::PlayerState::Empty);
      }
      // The playlist: the media files of the folder, by name (song.mid is not there yet); next / previous go through them, the end of a track goes on to the next.
      {
        auto run = [&](int rounds) {
          for (int i = 0; i < rounds; ++i) {
            sound_player.audio_player()->update();
            mixer.pump();
            device.play_all();
            sound_player.pump();
          }
        };
        CHECK(sound_player.open_file("/tone.flac") && sound_player.playlist().count() == 2 && sound_player.playlist().current() == 0);
        CHECK(sound_player.next_track() && sound_player.path().equals("/tone.wav") && sound_player.playlist().current() == 1);
        CHECK(!sound_player.next_track() && sound_player.path().equals("/tone.wav"));                                    // (the end of the list)
        run(3);
        CHECK(sound_player.previous_track() && sound_player.path().equals("/tone.flac"));                                 // (played for less than 3 s: the one before)
        CHECK(sound_player.previous_track() && sound_player.path().equals("/tone.flac") && sound_player.playlist().current() == 0);   // (the start: this one again)
        // played through: on to the next track by itself (16000 frames at 8 kHz)
        run(400);
        CHECK(sound_player.path().equals("/tone.wav") && sound_player.playlist().current() == 1);
        // stopped by hand in the middle: stays
        sound_player.audio_player()->seek(4000);
        sound_player.audio_player()->stop();
        run(10);
        CHECK(sound_player.path().equals("/tone.wav"));
        sound_player.close_media();
        CHECK(!sound_player.next_track() && !sound_player.previous_track());
        // a file picked in another folder replaces the list
        sound_player.playlist().clear();
        CHECK(sound_player.playlist().count() == 0 && sound_player.playlist().following(true) == desktop::Playlist::kNone);
      }
      // A MIDI file: played by the software synthesizer, or on the MIDI hardware when the machine has some.
      {
        static const uint8_t kSong[] = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xE0, 'M', 'T', 'r', 'k', 0, 0, 0, 13,
                                        0x00, 0x90, 0x3C, 0x64, 0x83, 0x60, 0x80, 0x3C, 0x00, 0x00, 0xFF, 0x2F, 0x00};
        UniquePointer<filesystem::IFile> file;
        uint64_t written = 0;
        CHECK(fs.open_file("/song.mid", filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok &&
              file->write(0, ConstByteView(kSong, sizeof kSong), &written) == filesystem::Status::Ok);
        file.reset();
        CHECK(desktop::MediaPlayer::is_media_name("tune.MID") && desktop::MediaPlayer::is_media_name("tune.midi") && desktop::MediaPlayer::is_media_name("x.kar"));
        CHECK(sound_player.open_file("/song.mid") && sound_player.kind() == desktop::MediaPlayer::Kind::Audio && !notices.showing());
        CHECK(sound_player.status_label().text().equals("Playing \"song.mid\" with the built-in synthesizer (1 of 3)") && sound_player.audio_player()->duration() >= 48000);
        int loud = 0;
        for (int i = 0; i < 40; ++i) {
          sound_player.audio_player()->update();
          mixer.pump();
          device.play_all();
        }
        CHECK(sound_player.audio_player()->position() > 1000);
        sound_player.close_media();
        struct Sink final : midi::IMidiOutput {
          bool available() const override { return true; }
          int notes = 0, silences = 0;
          void send(uint8_t status, uint8_t d1, uint8_t) override {
            if ((status & 0xF0) == 0x90) ++notes;
            if ((status & 0xF0) == 0xB0 && d1 == 123) ++silences;
          }
          void reset() override {}
        } hardware;
        sound_player.set_midi_output(&hardware);
        CHECK(sound_player.open_file("/song.mid") && sound_player.status_label().text().equals("Playing \"song.mid\" on the MIDI hardware (1 of 3)"));
        for (int i = 0; i < 40; ++i) {
          sound_player.audio_player()->update();
          mixer.pump();
          device.play_all();
        }
        CHECK(hardware.notes == 1);
        sound_player.close_media();
        CHECK(hardware.silences >= 16);
        sound_player.set_midi_output(nullptr);
        (void)loud;
      }
      mgr.remove_window(&sound_player);
      mixer.pump();
    }
  }
  CHECK(a.live == 0);
}

static void test_notepad() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/t.txt", "a\r\nb\r\n");
    CHECK(fs.create_directory("/dir") == filesystem::Status::Ok);
    Screen screen(a, 640, 480);
    Theme theme;
    Window w(a, screen.renderer, theme, {640, 480});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::Notepad np(a);
    CHECK(mgr.add_window(&np));
    w.layout();
    CHECK(!np.open_file("/t.txt") && np.status_label().text().equals("There is no disk to open files from."));
    np.set_file_system(&fs);
    CHECK(np.title().first(9).equals("Document ") && np.title().find(StringView(" - Text Editor")) != StringView::npos && np.position_label().text().equals("Ln 1, Col 1"));   // a new document: its type and a number, then the application

    CHECK(np.open_file("t.txt"));               // the leading slash is optional; CRs are dropped
    CHECK(np.editor().text().equals("a\nb\n") && np.path().equals("/t.txt") && !np.editor().modified());
    CHECK(np.title().equals("t.txt - Text Editor") && np.status_label().text().equals("Opened \"t.txt\"."));
    CHECK(!np.open_file("/nope") && np.status_label().text().equals("\"nope\" could not be opened. It is no longer there. It may have been moved, renamed or deleted.") && np.editor().text().equals("a\nb\n"));
    CHECK(!np.open_file("/dir"));
    // With a notice dialog the error opens in it instead of going to the status bar.
    {
      gui::NoticeDialog notices(a);
      np.set_notices(&notices);
      CHECK(!np.open_file("/gone") && notices.showing() && notices.kind() == gui::NoticeKind::Error && notices.message().first(31).equals("\"gone\" could not be opened. It "));
      notices.close();
      np.set_notices(nullptr);
    }

    // Unsaved changes are only thrown away when the user says so: New asks Save / Don't Save / Cancel (tests/UiGuide/Editors.inc has the rest).
    w.set_focus(&np.editor());
    np.editor().set_caret(np.editor().text().size());
    type_char(w, 'c');
    CHECK(np.editor().modified() && np.title().equals("t.txt - Text Editor") && np.position_label().text().equals("Ln 3, Col 2"));
    CHECK(!np.new_document() && np.save_question().showing() && np.editor().text().equals("a\nb\nc"));
    press(w, key::kEscape);                     // Cancel: nothing changes
    CHECK(!np.save_question().showing() && np.editor().text().equals("a\nb\nc"));
    CHECK(!np.new_document() && np.save_question().showing());
    np.save_question().alternate_button().click();   // Don't Save
    CHECK(np.editor().text().empty() && np.path().empty() && np.title().first(9).equals("Document "));
    w.set_focus(&np.editor());

    // Saving writes the text to the file it came from; a new document has none (and without a dialog nothing asks).
    type_text(w, "hello");
    press(w, key::kEnter);
    type_text(w, "world");
    press(w, key::kA + 18, modifier::kLeftControl);
    CHECK(np.editor().modified() && !np.menu_bar().find_item("File", "Save")->enabled());   // (Save is disabled: there is nowhere to save to and nothing to ask with)
    CHECK(np.save_file("out.txt"));
    CHECK(!np.editor().modified() && np.path().equals("/out.txt") && np.status_label().text().equals("Saved \"out.txt\".") && np.title().equals("out.txt - Text Editor"));
    UniquePointer<filesystem::IFile> f;
    CHECK(fs.open_file("/out.txt", filesystem::OpenMode::Read, &f) == filesystem::Status::Ok && f->size() == 11);
    char got[16] = {};
    uint64_t n = 0;
    CHECK(f->read(0, ByteView(reinterpret_cast<uint8_t*>(got), 11), &n) == filesystem::Status::Ok && !strcmp(got, "hello\nworld"));
    f.reset();
    type_text(w, "!");
    press(w, key::kA + 18, modifier::kLeftControl);   // Ctrl+S writes to the same file again
    CHECK(!np.editor().modified() && np.status_label().text().equals("Saved \"out.txt\"."));
    CHECK(!np.save_file("/missing/x.txt") && np.status_label().text().first(27).equals("\"x.txt\" could not be saved."));
    CHECK(np.path().equals("/out.txt"));
    press(w, key::kA + 14, modifier::kLeftControl);   // Ctrl+O without a dialog: Open is disabled, the key does nothing
    CHECK(!np.menu_bar().find_item("File", "Open...")->enabled() && np.status_label().text().first(27).equals("\"x.txt\" could not be saved."));
    w.render();
    mgr.remove_window(&np);
  }
  CHECK(a.live == 0);
}

// --- Breadcrumb bar ------------------------------------------------------------------------------------------

static void test_breadcrumb_bar() {
  TestAllocator a;
  {
    Screen screen(a, 400, 200);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 200});
    BreadcrumbBar bar(a);
    TextBox other(a);
    bar.set_bounds({10, 10, 300, 24});
    other.set_bounds({10, 100, 100, 24});
    w.add(&bar);
    w.add(&other);
    w.layout();
    Counter went;
    bar.on_navigate(went.handler());
    CHECK(bar.path().equals("/") && bar.segment_count() == 1 && bar.segment_label(0).equals("/"));

    bar.set_path("docs//old/");
    w.layout();
    CHECK(bar.path().equals("/docs/old") && bar.segment_count() == 3);
    CHECK(bar.segment_label(0).equals("/") && bar.segment_label(1).equals("docs") && bar.segment_label(2).equals("old"));
    CHECK(bar.segment(0).path_length == 0 && bar.segment(1).path_length == 5 && bar.segment(2).path_length == 9);
    CHECK(bar.segment(1).x > bar.segment(0).x + bar.segment(0).width && bar.segment(2).x > bar.segment(1).x + bar.segment(1).width);

    // Hovering highlights a folder, clicking one reports where it goes.
    auto center = [&](uint32_t i) { return Point{10 + bar.segment(i).x + bar.segment(i).width / 2, 10 + 12}; };
    w.mouse_move(center(1).x, center(1).y);
    CHECK(bar.hovered_segment() == 1);
    w.mouse_move(300, 150);
    CHECK(bar.hovered_segment() == -1);
    click(w, center(1).x, center(1).y);
    CHECK(went.count == 1 && bar.requested_path().equals("/docs") && bar.path().equals("/docs/old"));   // the program sets the path
    click(w, center(0).x, center(0).y);
    CHECK(went.count == 2 && bar.requested_path().equals("/"));
    click(w, center(2).x, center(2).y);
    CHECK(went.count == 3 && bar.requested_path().equals("/docs/old"));
    w.render();

    // Clicking beside the last folder turns the bar into a text box.
    click(w, 10 + 290, 10 + 12);
    CHECK(bar.editing() && bar.edit_box().visible() && w.focus() == &bar.edit_box() && bar.edit_box().text().equals("/docs/old"));
    w.render();
    bar.edit_box().set_text("  a//b/ ");
    press(w, key::kEnter);
    CHECK(!bar.editing() && !bar.edit_box().visible() && went.count == 4 && bar.requested_path().equals("/a/b"));
    bar.edit_box().set_text("");
    bar.begin_edit();
    bar.edit_box().set_text("");
    press(w, key::kEnter);
    CHECK(went.count == 5 && bar.requested_path().equals("/"));

    // Escape and moving the focus elsewhere cancel.
    bar.begin_edit();
    press(w, key::kEscape);
    CHECK(!bar.editing() && went.count == 5);
    bar.begin_edit();
    w.set_focus(&other);
    CHECK(!bar.editing() && went.count == 5);

    // A path too long for the bar gives its first folders up for an ellipsis that goes to the one before the first shown.
    bar.set_bounds({10, 10, 150, 24});
    bar.set_path("/aaaaaaaa/bbbbbbbb/cccccccc/dddddddd");
    w.layout();
    CHECK(bar.segment_count() == 2 && bar.segment_label(0).equals("...") && bar.segment_label(1).equals("dddddddd"));
    click(w, 10 + bar.segment(0).x + 4, 10 + 12);
    CHECK(bar.requested_path().equals("/aaaaaaaa/bbbbbbbb/cccccccc"));
    click(w, 10 + bar.segment(1).x + 4, 10 + 12);
    CHECK(bar.requested_path().equals("/aaaaaaaa/bbbbbbbb/cccccccc/dddddddd"));
    bar.set_bounds({10, 10, 60, 24});
    w.layout();
    CHECK(bar.segment_count() >= 1 && bar.segment_label(bar.segment_count() - 1).equals("dddddddd"));
    w.render();
    bar.set_bounds({10, 10, 390, 24});
    w.layout();
    CHECK(bar.segment_count() == 5 && bar.segment_label(0).equals("/"));
  }
  CHECK(a.live == 0);
}

// --- Tab control ---------------------------------------------------------------------------------------------

static void test_tab_control() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    TabControl tabs(a);
    Panel one(a), two(a), three(a);
    Button inside(a);
    inside.set_dock(DockStyle::Top);
    inside.set_size(0, 30);
    one.add(&inside);
    tabs.set_bounds({10, 10, 300, 200});
    w.add(&tabs);
    Counter changes;
    tabs.on_selection_changed(changes.handler());
    CHECK(tabs.selected_page() == -1 && tabs.add_page("One", &one) == 0 && tabs.add_page("Second", &two) == 1 && tabs.add_page("3", &three) == 2);
    CHECK(tabs.add_page("none", nullptr) == -1 && tabs.page_count() == 3 && tabs.selected_page() == 0);
    w.layout();
    CHECK(one.visible() && !two.visible() && !three.visible() && changes.count == 0);
    const Rect2D area = tabs.page_rect();
    CHECK(one.bounds().x == area.x && one.bounds().y == area.y && one.bounds().width == area.width && one.bounds().height == area.height);
    CHECK(area.y >= TabControl::kTabHeight && area.y + static_cast<int32_t>(area.height) <= 200 && inside.bounds().width == area.width);

    // Tabs sit side by side, the selected one a little larger; a click selects.
    const Rect2D t0 = tabs.tab_rect(0), t1 = tabs.tab_rect(1), t2 = tabs.tab_rect(2);
    CHECK(t1.x >= t0.x + static_cast<int32_t>(t0.width) - 4 && t2.x >= t1.x + static_cast<int32_t>(t1.width) && t0.height > t1.height);
    CHECK(tabs.tab_at(t1.x + 3, t1.y + 5) == 1 && tabs.tab_at(250, 10) == -1 && tabs.tab_at(t0.x + 3, 100) == -1);
    click(w, 10 + t1.x + t1.width / 2, 10 + 12);
    CHECK(tabs.selected_page() == 1 && !one.visible() && two.visible() && changes.count == 1 && w.focus() == &tabs);
    w.render();
    click(w, 10 + tabs.tab_rect(1).x + 8, 10 + 12);   // the selected tab again: nothing changes
    CHECK(changes.count == 1);

    // Arrow keys with the focus on the tabs, Ctrl+Tab from inside a page.
    press(w, key::kRight);
    CHECK(tabs.selected_page() == 2 && three.visible());
    press(w, key::kRight);
    CHECK(tabs.selected_page() == 0);          // wraps
    press(w, key::kLeft);
    CHECK(tabs.selected_page() == 2);
    tabs.select_page(0);
    w.set_focus(&inside);
    press(w, key::kTab, modifier::kLeftControl);
    CHECK(tabs.selected_page() == 1);
    press(w, key::kTab, modifier::kLeftControl | modifier::kLeftShift);
    CHECK(tabs.selected_page() == 0);
    tabs.select_page(7);
    tabs.select_page(-1);
    CHECK(tabs.selected_page() == 0);
    w.render();
  }
  CHECK(a.live == 0);
}

// --- Tool strip, color palette, drawing canvas and Paint -------------------------------------------------------

static void test_tool_strip() {
  TestAllocator a;
  {
    Screen screen(a, 300, 200);
    Theme theme;
    Window w(a, screen.renderer, theme, {300, 200});
    ToolStrip strip(a);
    static int drawn = 0;
    ToolIcon icon = [](Painter& p, const Rect2D& r, uint32_t ink) { ++drawn; p.fill(r, ink); };
    strip.set_columns(2);
    const char* const tool_names[5] = {"A", "B", "C", "D", "E"};
    for (const char* name : tool_names) strip.add_tool(name, icon);
    CHECK(strip.tool_count() == 5 && strip.selected_tool() == 0 && strip.tool_name(2).equals("C"));
    const Size size = strip.content_size();
    CHECK(size.width == 2 * ToolStrip::kPad + 2 * ToolStrip::kButton && size.height == 2 * ToolStrip::kPad + 3 * ToolStrip::kButton);
    strip.set_bounds({10, 10, static_cast<uint32_t>(size.width), static_cast<uint32_t>(size.height)});
    w.add(&strip);
    w.layout();
    Counter selected, hovered;
    strip.on_selection_changed(selected.handler());
    strip.on_hover_changed(hovered.handler());
    const Rect2D r3 = strip.tool_rect(3), r0 = strip.tool_rect(0);
    CHECK(r3.x == r0.x + ToolStrip::kButton && r3.y == r0.y + ToolStrip::kButton && strip.tool_at(r3.x + 2, r3.y + 2) == 3 && strip.tool_at(0, 0) == -1);
    w.mouse_move(10 + r3.x + 5, 10 + r3.y + 5);
    CHECK(strip.hovered_tool() == 3 && hovered.count == 1);
    w.mouse_move(250, 150);
    CHECK(strip.hovered_tool() == -1 && hovered.count == 2);
    click(w, 10 + r3.x + 5, 10 + r3.y + 5);
    CHECK(strip.selected_tool() == 3 && selected.count == 1 && w.focus() == &strip);
    press(w, key::kUp);
    CHECK(strip.selected_tool() == 1);
    press(w, key::kRight);
    CHECK(strip.selected_tool() == 2);
    press(w, key::kDown);
    press(w, key::kDown);                       // past the end: stays
    CHECK(strip.selected_tool() == 4);
    strip.select_tool(9);
    CHECK(strip.selected_tool() == 4 && selected.count == 4);
    w.render();
    CHECK(drawn >= 5);
  }
  CHECK(a.live == 0);
}

static void test_color_palette() {
  TestAllocator a;
  {
    Screen screen(a, 400, 100);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 100});
    ColorPalette pal(a);
    pal.set_bounds({10, 10, 360, 50});
    w.add(&pal);
    w.layout();
    Counter changes;
    pal.on_colors_changed(changes.handler());
    CHECK(pal.color_count() == 28 && pal.columns() == 14 && pal.primary() == 0xFF000000 && pal.secondary() == 0xFFFFFFFF);
    const Rect2D s16 = pal.swatch_rect(16), s2 = pal.swatch_rect(2);
    CHECK(pal.color_at(16) == 0xFFFF0000 && s16.x == s2.x && s16.y > s2.y && pal.swatch_at(s16.x + 3, s16.y + 3) == 16);
    click(w, 10 + s16.x + 3, 10 + s16.y + 3);
    CHECK(pal.primary() == 0xFFFF0000 && changes.count == 1);
    const Rect2D s18 = pal.swatch_rect(18);
    w.mouse_move(10 + s18.x + 3, 10 + s18.y + 3);
    w.mouse_button(10 + s18.x + 3, 10 + s18.y + 3, MouseButton::Right, true);
    w.mouse_button(10 + s18.x + 3, 10 + s18.y + 3, MouseButton::Right, false);
    CHECK(pal.secondary() == 0xFF00FF00 && changes.count == 2);
    click(w, 10 + pal.indicator_rect().x + 30, 10 + pal.indicator_rect().y + 30);   // the squares: swap
    CHECK(pal.primary() == 0xFF00FF00 && pal.secondary() == 0xFFFF0000 && changes.count == 3);
    pal.set_primary(0x00123456);
    CHECK(pal.primary() == 0xFF123456);
    pal.set_primary(0xFF123456);
    CHECK(changes.count == 4);
    const uint32_t mine[3] = {0x00FF0000, 0x0000FF00, 0x000000FF};
    CHECK(pal.set_colors(mine, 3) && pal.color_count() == 3 && pal.color_at(0) == 0xFFFF0000 && pal.columns() == 2);
    w.render();
  }
  CHECK(a.live == 0);
}

static void drag(Window& w, Point from, Point to, MouseButton button = MouseButton::Left) {
  w.mouse_move(from.x, from.y);
  w.mouse_button(from.x, from.y, button, true);
  w.mouse_move((from.x + to.x) / 2, (from.y + to.y) / 2);
  w.mouse_move(to.x, to.y);
  w.mouse_button(to.x, to.y, button, false);
}

// Window coordinates of the middle of bitmap pixel (x, y).
static Point pixel_point(DrawingCanvas& c, int32_t x, int32_t y) {
  const Point v = c.image_to_view(x, y), o = c.window_origin();
  return {o.x + v.x + static_cast<int32_t>(c.zoom()) / 2, o.y + v.y + static_cast<int32_t>(c.zoom()) / 2};
}

static void test_drawing_canvas() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    DrawingCanvas c(a);
    c.set_bounds({10, 10, 300, 220});
    w.add(&c);
    CHECK(!c.new_image(0, 10) && !c.new_image(5000, 10) && c.image_width() == 0);
    CHECK(c.new_image(100, 80) && c.image_width() == 100 && c.image_height() == 80 && c.pixel(5, 5) == 0xFFFFFFFF && c.pixel(100, 5) == 0);
    w.layout();
    Counter changes, picks;
    c.on_changed(changes.handler());
    c.on_color_picked(picks.handler());
    const int32_t base = changes.count;
    const uint32_t black = 0xFF000000, white = 0xFFFFFFFF, red = 0xFFFF0000, blue = 0xFF0000FF;

    // The pencil follows the pointer; the left button paints the primary color, the right button the secondary.
    c.set_primary(black);
    c.set_secondary(red);
    drag(w, pixel_point(c, 5, 5), pixel_point(c, 20, 5));
    bool row_ok = true;
    for (uint32_t x = 5; x <= 20; ++x) row_ok = row_ok && c.pixel(x, 5) == black;
    CHECK(row_ok && c.pixel(4, 5) == white && c.pixel(21, 5) == white && c.pixel(10, 6) == white);
    CHECK(c.modified() && c.can_undo() && !c.can_redo() && changes.count == base + 1 && !c.stroke_active());
    drag(w, pixel_point(c, 5, 8), pixel_point(c, 10, 8), MouseButton::Right);
    CHECK(c.pixel(7, 8) == red);
    c.undo();
    CHECK(c.pixel(7, 8) == white && c.pixel(10, 5) == black && c.can_redo());
    c.undo();
    CHECK(c.pixel(10, 5) == white && !c.can_undo());
    c.redo();
    CHECK(c.pixel(10, 5) == black && c.pixel(7, 8) == white);
    w.set_focus(&c);
    press(w, key::kA + 24, modifier::kLeftControl);   // Ctrl+Y
    CHECK(c.pixel(7, 8) == red);
    press(w, key::kA + 25, modifier::kLeftControl);   // Ctrl+Z
    CHECK(c.pixel(7, 8) == white);

    // A wider brush paints a disc.
    c.set_brush_size(5);
    drag(w, pixel_point(c, 50, 50), pixel_point(c, 50, 50));
    CHECK(c.pixel(50, 50) == black && c.pixel(52, 50) == black && c.pixel(50, 48) == black && c.pixel(53, 50) == white && c.pixel(52, 52) == white);
    c.set_brush_size(1);

    // The eraser paints the secondary color.
    c.set_tool(PaintTool::Eraser);
    drag(w, pixel_point(c, 49, 50), pixel_point(c, 51, 50));
    CHECK(c.pixel(50, 50) == red && c.pixel(50, 51) == red);

    // Shapes are previewed while dragging and drawn when the button goes up.
    c.set_tool(PaintTool::Rectangle);
    w.mouse_move(pixel_point(c, 10, 20).x, pixel_point(c, 10, 20).y);
    w.mouse_button(pixel_point(c, 10, 20).x, pixel_point(c, 10, 20).y, MouseButton::Left, true);
    w.mouse_move(pixel_point(c, 30, 40).x, pixel_point(c, 30, 40).y);
    CHECK(c.stroke_active() && c.pixel(30, 30) == black && c.pixel(20, 30) == white);
    w.mouse_move(pixel_point(c, 25, 35).x, pixel_point(c, 25, 35).y);   // dragging back redraws it smaller
    CHECK(c.pixel(30, 30) == white && c.pixel(25, 30) == black);
    w.mouse_button(pixel_point(c, 25, 35).x, pixel_point(c, 25, 35).y, MouseButton::Left, false);
    CHECK(!c.stroke_active() && c.pixel(10, 20) == black && c.pixel(25, 35) == black && c.pixel(15, 20) == black && c.pixel(15, 28) == white);
    c.set_filled(true);
    drag(w, pixel_point(c, 40, 20), pixel_point(c, 60, 30));
    CHECK(c.pixel(40, 20) == black && c.pixel(60, 30) == black && c.pixel(50, 25) == red);

    c.set_tool(PaintTool::Ellipse);
    c.set_filled(false);
    drag(w, pixel_point(c, 10, 50), pixel_point(c, 30, 70));
    CHECK(c.pixel(10, 60) == black && c.pixel(30, 60) == black && c.pixel(20, 50) == black && c.pixel(20, 70) == black && c.pixel(20, 60) == white && c.pixel(10, 50) == white);
    c.set_filled(true);
    drag(w, pixel_point(c, 60, 50), pixel_point(c, 80, 70));
    CHECK(c.pixel(70, 60) == red && c.pixel(60, 60) == black && c.pixel(60, 50) == white);
    c.set_filled(false);

    c.set_tool(PaintTool::Line);
    drag(w, pixel_point(c, 0, 75), pixel_point(c, 20, 79));
    CHECK(c.pixel(0, 75) == black && c.pixel(20, 79) == black && c.pixel(10, 77) == black);

    // Fill stays inside the outline it is started in.
    c.set_tool(PaintTool::Fill);
    c.set_primary(blue);
    click(w, pixel_point(c, 15, 25).x, pixel_point(c, 15, 25).y);
    CHECK(c.pixel(15, 25) == blue && c.pixel(24, 34) == blue && c.pixel(10, 20) == black && c.pixel(9, 25) == white && c.pixel(26, 36) == white);
    click(w, pixel_point(c, 90, 10).x, pixel_point(c, 90, 10).y);   // the outside: everything connected to it
    CHECK(c.pixel(95, 75) == blue && c.pixel(9, 25) == blue && c.pixel(15, 25) == blue);
    c.undo();
    CHECK(c.pixel(95, 75) == white);

    // The color picker takes the color under the pointer (left: primary, right: secondary).
    c.set_tool(PaintTool::Picker);
    const int32_t history = static_cast<int32_t>(c.can_undo());
    click(w, pixel_point(c, 10, 20).x, pixel_point(c, 10, 20).y);
    CHECK(c.primary() == black && picks.count == 1 && history == 1);
    drag(w, pixel_point(c, 15, 25), pixel_point(c, 15, 25), MouseButton::Right);
    CHECK(c.secondary() == blue && picks.count == 2);

    // Escape cancels a stroke.
    c.set_tool(PaintTool::Line);
    w.set_focus(&c);
    const uint32_t before = c.pixel(80, 10);
    w.mouse_move(pixel_point(c, 70, 5).x, pixel_point(c, 70, 5).y);
    w.mouse_button(pixel_point(c, 70, 5).x, pixel_point(c, 70, 5).y, MouseButton::Left, true);
    w.mouse_move(pixel_point(c, 90, 15).x, pixel_point(c, 90, 15).y);
    CHECK(c.stroke_active() && c.pixel(80, 10) == black);
    press(w, key::kEscape);
    CHECK(!c.stroke_active() && c.pixel(80, 10) == before);
    w.mouse_button(pixel_point(c, 90, 15).x, pixel_point(c, 90, 15).y, MouseButton::Left, false);
    CHECK(c.pixel(80, 10) == before);

    // Zoom: pixels grow, scroll bars appear, and the pointer still hits the pixel it points at.
    c.set_tool(PaintTool::Pencil);
    c.set_zoom(4);
    w.layout();
    c.horizontal_scroll_bar().set_value(0);
    c.vertical_scroll_bar().set_value(0);
    CHECK(c.zoom() == 4 && c.horizontal_scroll_bar().visible() && c.vertical_scroll_bar().visible());
    drag(w, pixel_point(c, 2, 2), pixel_point(c, 4, 2));
    CHECK(c.pixel(2, 2) == black && c.pixel(4, 2) == black && c.pixel(5, 2) == white);
    int32_t ix, iy;
    CHECK(c.view_to_image(c.image_to_view(3, 3).x + 3, c.image_to_view(3, 3).y + 3, &ix, &iy) && ix == 3 && iy == 3);
    c.set_grid(true);
    c.set_zoom(8);
    CHECK(c.zoom() == 8);
    w.render();
    c.zoom_in();
    c.zoom_in();
    c.zoom_in();
    CHECK(c.zoom() == 16);
    c.zoom_in();
    CHECK(c.zoom() == 16);
    w.mouse_wheel(60, 60, -1);
    CHECK(c.scroll_position().y > 0);
    w.render();
    c.set_zoom(1);
    c.set_grid(false);
    w.layout();
    CHECK(c.zoom() == 1 && !c.horizontal_scroll_bar().visible());
    int32_t px, py;
    w.mouse_move(pixel_point(c, 33, 44).x, pixel_point(c, 33, 44).y);
    CHECK(c.pointer_position(&px, &py) && px == 33 && py == 44);
    w.mouse_move(390, 290);
    CHECK(!c.pointer_position(&px, &py));

    // History is limited; the oldest strokes are forgotten.
    c.set_tool(PaintTool::Pencil);
    for (int i = 0; i < 70; ++i) drag(w, pixel_point(c, 1, 1), pixel_point(c, 2 + i % 3, 1));
    uint32_t undone = 0;
    while (c.can_undo() && undone < 200) { c.undo(); ++undone; }
    CHECK(undone == DrawingCanvas::kMaxHistoryEntries);

    // Pixels with transparency are laid over white.
    const uint32_t src[4] = {0x80000000, 0xFFFF0000, 0x00000000, 0xFF00FF00};
    CHECK(c.set_pixels(src, 2, 2) && c.image_width() == 2 && !c.modified() && !c.can_undo());
    CHECK(c.pixel(1, 0) == 0xFFFF0000 && c.pixel(0, 1) == 0xFFFFFFFF && c.pixel(1, 1) == 0xFF00FF00);
    CHECK(red_of(c.pixel(0, 0)) >= 0x7F && red_of(c.pixel(0, 0)) <= 0x80 && green_of(c.pixel(0, 0)) == red_of(c.pixel(0, 0)));
    CHECK(c.surface().width == 2 && c.surface().valid());
    w.render();
  }
  CHECK(a.live == 0);
}

static void test_paint() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/notes.txt", "not a picture");
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::Paint paint(a);
    CHECK(mgr.add_window(&paint));
    w.layout();
    DrawingCanvas& c = paint.canvas();
    CHECK(desktop::Paint::is_picture_name("a/b.PNG") && desktop::Paint::is_picture_name("x.jpeg") && !desktop::Paint::is_picture_name("x.txt") && !desktop::Paint::is_picture_name("png"));
    CHECK(paint.title().first(8).equals("Picture ") && paint.title().find(StringView(" - Paint")) != StringView::npos && c.image_width() == 640 && c.image_height() == 480 && !paint.menu_bar().find_item("Edit", "Undo")->enabled());
    CHECK(paint.tools().tool_count() == 8 && paint.tools().tool_name(3).equals("Rectangle") && paint.tools().tool_name(7).equals("Select"));

    // The tool strip, palette, size slider and options drive the canvas.
    paint.tools().select_tool(3);
    CHECK(c.tool() == PaintTool::Rectangle);
    paint.tools().select_tool(0);
    CHECK(c.tool() == PaintTool::Pencil);
    const Rect2D swatch = paint.palette().swatch_rect(16);
    const Point po = paint.palette().window_origin();
    click(w, po.x + swatch.x + 3, po.y + swatch.y + 3);
    CHECK(paint.palette().primary() == 0xFFFF0000 && c.primary() == 0xFFFF0000 && paint.color_picker().color() == 0xFFFF0000);
    paint.size_slider().set_value(3);
    CHECK(c.brush_size() == 3);
    CHECK(choose(w, paint.menu_bar(), "Tools", "Filled Shapes") && choose(w, paint.menu_bar(), "View", "Pixel Grid"));
    CHECK(c.filled() && c.grid() && paint.menu_bar().find_item("Tools", "Filled Shapes")->checked() && paint.menu_bar().find_item("View", "Pixel Grid")->checked());
    CHECK(choose(w, paint.menu_bar(), "Tools", "Filled Shapes") && choose(w, paint.menu_bar(), "View", "Pixel Grid"));
    CHECK(!c.filled() && !c.grid() && !paint.menu_bar().find_item("Tools", "Filled Shapes")->checked());
    CHECK(choose(w, paint.menu_bar(), "View", "Zoom In"));
    CHECK(c.zoom() == 2 && paint.zoom_label().text().equals("200%"));
    CHECK(choose(w, paint.menu_bar(), "View", "Zoom Out"));
    CHECK(c.zoom() == 1 && paint.zoom_label().text().equals("100%"));

    // Drawing marks the picture modified and enables Undo.
    w.layout();
    drag(w, pixel_point(c, 10, 10), pixel_point(c, 40, 10));
    CHECK(c.pixel(25, 10) == 0xFFFF0000 && c.modified() && paint.menu_bar().find_item("Edit", "Undo")->enabled() && !paint.menu_bar().find_item("Edit", "Redo")->enabled());
    CHECK(paint.title().first(8).equals("Picture "));   // (the title is the picture's name: no mark for unsaved changes)
    CHECK(choose(w, paint.menu_bar(), "Edit", "Undo"));
    CHECK(c.pixel(25, 10) == 0xFFFFFFFF && paint.menu_bar().find_item("Edit", "Redo")->enabled());
    CHECK(choose(w, paint.menu_bar(), "Edit", "Redo"));
    CHECK(c.pixel(25, 10) == 0xFFFF0000);

    // The color picker tool feeds the palette.
    paint.tools().select_tool(6);
    click(w, pixel_point(c, 25, 10).x, pixel_point(c, 25, 10).y);
    CHECK(paint.palette().primary() == 0xFFFF0000);
    paint.palette().set_primary(0xFF0000FF);
    CHECK(c.primary() == 0xFF0000FF);

    // Saving and opening: the format follows the extension; PNG is the default.
    CHECK(!paint.save_file("/x.png") && paint.status_label().text().equals("There is no disk to save pictures on."));
    paint.set_file_system(&fs);
    CHECK(!paint.save_file("") && !paint.menu_bar().find_item("File", "Save As...")->enabled());   // (no name and no dialog to ask for one: Save As is disabled)
    CHECK(!paint.save_file("/dir/missing.png"));
    CHECK(paint.save_file("art"));
    CHECK(paint.path().equals("/art.png") && !c.modified() && paint.title().equals("art.png - Paint") && paint.status_label().text().equals("Saved \"art.png\"."));
    UniquePointer<filesystem::IFile> f;
    CHECK(fs.open_file("/art.png", filesystem::OpenMode::Read, &f) == filesystem::Status::Ok && f->size() > 8);
    uint8_t magic[4] = {};
    uint64_t n = 0;
    CHECK(f->read(0, ByteView(magic, 4), &n) == filesystem::Status::Ok && magic[1] == 'P' && magic[2] == 'N' && magic[3] == 'G');
    f.reset();
    const char* names[] = {"/art.bmp", "/art.qoi", "/art.tga", "/art.ppm"};
    for (const char* name : names) {
      CHECK(paint.save_file(name));
      c.new_image(8, 8, 0xFF123456);             // blank, then bring the picture back
      CHECK(paint.open_file(name) && c.image_width() == 640 && c.pixel(25, 10) == 0xFFFF0000 && c.pixel(25, 11) == 0xFFFF0000 && c.pixel(100, 100) == 0xFFFFFFFF);
    }
    CHECK(paint.open_file("/art.png") && c.pixel(25, 10) == 0xFFFF0000 && !c.modified() && paint.title().equals("art.png - Paint"));
    CHECK(!paint.open_file("/missing.png") && paint.status_label().text().first(38).equals("\"missing.png\" could not be opened. It "));
    CHECK(!paint.open_file("/notes.txt") && paint.status_label().text().equals("\"notes.txt\" could not be opened. It is not a picture of a kind Paint can read, or the file is damaged."));

    // Unsaved changes survive New / Open until the question about them is answered.
    paint.tools().select_tool(0);
    drag(w, pixel_point(c, 60, 60), pixel_point(c, 70, 60));
    CHECK(c.modified());
    CHECK(!paint.new_picture() && paint.save_question().showing() && c.pixel(65, 60) == 0xFF0000FF);
    press(w, key::kEscape);   // Cancel
    CHECK(!paint.new_picture(200, 100) && paint.save_question().showing() && c.image_width() == 640);
    paint.save_question().alternate_button().click();   // Don't Save: the new picture, of the size asked for
    CHECK(c.image_width() == 200 && c.image_height() == 100 && c.pixel(65, 60) == 0xFFFFFFFF && paint.path().empty());
    w.mouse_move(799, 599);
    CHECK(paint.position_label().text().equals("200 x 100"));
    press(w, key::kA + 18, modifier::kLeftControl);   // Ctrl+S with no path and no dialog: Save is disabled
    CHECK(!paint.menu_bar().find_item("File", "Save")->enabled() && paint.status_label().text().equals("New picture."));
    w.render();
    mgr.remove_window(&paint);
  }
  CHECK(a.live == 0);
}

// --- 3D Editor -----------------------------------------------------------------------------------------------------

static void test_model_editor() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 1000, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {1000, 700});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::ModelEditor editor(a);
    editor.set_file_system(&fs);
    CHECK(mgr.add_window(&editor));
    w.layout();
    w.render();
    model3d::Scene& scene = editor.scene();
    gui::Viewport3D& view = editor.viewport();
    CHECK(desktop::ModelEditor::is_model_name("a/b.TC3D") && desktop::ModelEditor::is_model_name("x.obj") && desktop::ModelEditor::is_model_name("x.stl") &&
          desktop::ModelEditor::is_model_name("x.ply") && desktop::ModelEditor::is_model_name("x.gltf") && desktop::ModelEditor::is_model_name("x.glb") &&
          desktop::ModelEditor::is_model_name("x.dae") && desktop::ModelEditor::is_model_name("x.x3d") && desktop::ModelEditor::is_model_name("x.3mf") &&
          !desktop::ModelEditor::is_model_name("x.txt"));
    CHECK(editor.title().first(6).equals("Model ") && editor.title().find(StringView(" - 3D Editor")) != StringView::npos);
    CHECK(scene.object_count() == 1 && scene.selected_index() == 0 && scene.selected_object()->name.view().equals("Cube"));
    CHECK(editor.outliner().item_count() == 1 && editor.outliner().selected_item() == 0);
    CHECK(editor.tools().tool_count() == 4 && editor.tools().tool_name(0).equals("Select") && editor.tools().tool_name(3).equals("Scale"));
    CHECK(!editor.modified() && !editor.menu_bar().find_item("Edit", "Undo")->enabled() && !editor.menu_bar().find_item("Edit", "Redo")->enabled());
    CHECK(!editor.menu_bar().find_item("File", "Open...")->enabled() && !editor.menu_bar().find_item("File", "Save As...")->enabled());   // no dialog yet
    CHECK(!editor.menu_bar().find_item("File", "Save")->enabled());   // no file name and no dialog yet
    CHECK(editor.menu_bar().find_item("Edit", "Delete")->enabled() && editor.menu_bar().find_item("Edit", "Duplicate")->enabled());

    // Menus add, duplicate, delete, undo and redo.
    CHECK(choose(w, editor.menu_bar(), "Add", "Cube"));
    CHECK(scene.object_count() == 2 && scene.selected_object()->name.view().equals("Cube.001") && editor.outliner().item_count() == 2);
    CHECK(editor.modified() && editor.menu_bar().find_item("Edit", "Undo")->enabled() && !editor.menu_bar().find_item("Edit", "Redo")->enabled());
    CHECK(choose(w, editor.menu_bar(), "Add", "UV Sphere") && choose(w, editor.menu_bar(), "Add", "Cylinder") && choose(w, editor.menu_bar(), "Add", "Cone") &&
          choose(w, editor.menu_bar(), "Add", "Torus") && choose(w, editor.menu_bar(), "Add", "Plane"));
    CHECK(scene.object_count() == 7 && editor.outliner().item_count() == 7);
    CHECK(choose(w, editor.menu_bar(), "Edit", "Duplicate") && scene.object_count() == 8 && scene.selected_index() == 7);
    CHECK(choose(w, editor.menu_bar(), "Edit", "Delete") && scene.object_count() == 7 && scene.selected_index() == 6);
    CHECK(choose(w, editor.menu_bar(), "Edit", "Undo") && scene.object_count() == 8 && editor.menu_bar().find_item("Edit", "Redo")->enabled());
    CHECK(choose(w, editor.menu_bar(), "Edit", "Redo") && scene.object_count() == 7);
    CHECK(choose(w, editor.menu_bar(), "Edit", "Undo"));
    // The outliner picks objects.
    editor.outliner().select_item(2);
    CHECK(scene.selected_index() == 2 && scene.selected_object()->name.view().equals("UV Sphere"));
    scene.object(2)->position = {1, 2, 3};
    CHECK(choose(w, editor.menu_bar(), "Object", "Reset Transform") && scene.object(2)->position.x == 0 && scene.object(2)->position.y == 0);
    CHECK(choose(w, editor.menu_bar(), "Edit", "Deselect") && scene.selected_index() == -1 && editor.outliner().selected_item() == -1);
    CHECK(editor.menu_bar().find_item("Edit", "Delete") && !editor.menu_bar().find_item("Edit", "Delete")->enabled());
    // Multi-object view: add another object and keep it selected for the view tests.
    scene.select(0);
    editor.outliner().select_item(0);
    CHECK(scene.selected_index() == 0);

    // The viewport renders pixels, projects and picks.
    w.render();
    CHECK(view.view_width() > 100 && view.view_height() > 100);
    CHECK(view.perspective() && view.view_preset() == gui::ViewPreset::Perspective);
    bool bright = false;
    for (uint32_t yy = 0; yy < view.view_height() && !bright; ++yy)
      for (uint32_t xx = 0; xx < view.view_width(); ++xx) {
        const uint32_t p = view.pixel(static_cast<int32_t>(xx), static_cast<int32_t>(yy));
        if (p != 0xFF404040 && p != 0) {
          bright = true;
          break;
        }
      }
    CHECK(bright);   // the cube and the grid drew something
    int32_t cx = 0, cy = 0;
    CHECK(view.world_to_view({0, 0, 0}, &cx, &cy));
    CHECK(cx > 0 && cy > 0 && cx < static_cast<int32_t>(view.view_width()) && cy < static_cast<int32_t>(view.view_height()));
    CHECK(view.pick_at(cx, cy) >= 0);
    CHECK(view.pick_at(0, 0) == -1 || view.pick_at(0, 0) >= 0);   // (a corner may hit the grid, but never reads out of bounds)
    CHECK(view.pick_at(-5, -5) == -1 && view.pick_at(100000, 100000) == -1);

    // View menu: presets, wireframe and frame all.
    CHECK(choose(w, editor.menu_bar(), "View", "Front") && !view.perspective() && view.view_preset() == gui::ViewPreset::Front);
    CHECK(editor.menu_bar().find_item("View", "Front")->checked() && !editor.menu_bar().find_item("View", "Perspective")->checked());
    CHECK(choose(w, editor.menu_bar(), "View", "Top") && view.view_preset() == gui::ViewPreset::Top);
    CHECK(choose(w, editor.menu_bar(), "View", "Side") && view.view_preset() == gui::ViewPreset::Side);
    CHECK(choose(w, editor.menu_bar(), "View", "Perspective") && view.perspective() && view.view_preset() == gui::ViewPreset::Perspective);
    CHECK(choose(w, editor.menu_bar(), "View", "Wireframe") && view.wireframe() && editor.menu_bar().find_item("View", "Wireframe")->checked());
    w.render();
    CHECK(choose(w, editor.menu_bar(), "View", "Wireframe") && !view.wireframe());
    CHECK(choose(w, editor.menu_bar(), "View", "Frame All"));
    CHECK(choose(w, editor.menu_bar(), "View", "Frame All"));

    // Keyboard shortcuts while the view has the focus: G, R and S pick tools; the arrow keys orbit; +/- zoom.
    w.set_focus(&view);
    w.render();
    press(w, key::kA + 6);   // G
    CHECK(view.tool() == gui::ViewportTool::Move && editor.tools().selected_tool() == 1);
    press(w, key::kA + 17);  // R
    CHECK(view.tool() == gui::ViewportTool::Rotate && editor.tools().selected_tool() == 2);
    press(w, key::kA + 18);  // S
    CHECK(view.tool() == gui::ViewportTool::Scale && editor.tools().selected_tool() == 3);
    const float yaw0 = view.yaw(), dist0 = view.distance();
    press(w, key::kRight);
    CHECK(view.yaw() > yaw0);
    press(w, 0x2D);   // minus
    CHECK(view.distance() > dist0);
    CHECK(choose(w, editor.menu_bar(), "Tools", "Move") && view.tool() == gui::ViewportTool::Move);
    CHECK(choose(w, editor.menu_bar(), "Tools", "Select") && view.tool() == gui::ViewportTool::Select);
    CHECK(choose(w, editor.menu_bar(), "Tools", "Move") && view.tool() == gui::ViewportTool::Move);

    // Dragging with the Move tool moves the selected object and records one undo step.
    w.render();
    int32_t vx = 0, vy = 0;
    CHECK(view.world_to_view({0, 0, 0}, &vx, &vy));
    const Point vo = view.window_origin();
    const Point from{vo.x + gui::Viewport3D::kBorder + vx, vo.y + gui::Viewport3D::kBorder + vy};
    const model3d::Vec3 before = scene.object(0)->position;
    drag(w, from, {from.x + 40, from.y - 20});
    CHECK(model3d::length(scene.object(0)->position - before) > 0.05f);
    CHECK(editor.modified() && editor.menu_bar().find_item("Edit", "Undo")->enabled());
    CHECK(choose(w, editor.menu_bar(), "Edit", "Undo"));
    CHECK(model3d::length(scene.object(0)->position - before) < 1e-4f);
    // Rotate and scale by dragging.
    scene.select(0);
    CHECK(choose(w, editor.menu_bar(), "Tools", "Rotate"));
    w.render();
    drag(w, from, {from.x + 30, from.y + 10});
    CHECK((scene.object(0)->rotation.z > 0.5f || scene.object(0)->rotation.z < -0.5f) &&
          (scene.object(0)->rotation.x > 0.1f || scene.object(0)->rotation.x < -0.1f));
    CHECK(choose(w, editor.menu_bar(), "Edit", "Undo") && scene.object(0)->rotation.z == 0);
    CHECK(choose(w, editor.menu_bar(), "Tools", "Scale"));
    w.render();
    drag(w, from, {from.x + 30, from.y});
    CHECK(scene.object(0)->scale.x > 1.02f);
    CHECK(choose(w, editor.menu_bar(), "Edit", "Undo") && scene.object(0)->scale.x == 1);
    // Clicking with the Select tool picks and deselects.
    CHECK(choose(w, editor.menu_bar(), "Tools", "Select"));
    w.render();
    click(w, from.x, from.y);
    CHECK(scene.selected_index() >= 0);
    click(w, vo.x + gui::Viewport3D::kBorder + 2, vo.y + gui::Viewport3D::kBorder + 2);
    CHECK(scene.selected_index() == -1);
    // Arrow keys do not move the model; Home frames all.
    press(w, 0x4A);

    // Save and open round trips: .tc3d projects and .obj meshes.
    CHECK(!editor.save_file("") && !editor.menu_bar().find_item("File", "Save As...")->enabled());
    const uint64_t saved_count = scene.object_count();
    CHECK(editor.save_file("/model.tc3d"));
    CHECK(editor.path().equals("/model.tc3d") && !editor.modified() && editor.title().equals("model.tc3d - 3D Editor") &&
          editor.status_label().text().equals("Saved \"model.tc3d\"."));
    CHECK(editor.open_file("/missing.tc3d") == false && editor.status_label().text().first(30).equals("\"missing.tc3d\" could not be op"));
    UniquePointer<filesystem::IFile> file;
    CHECK(fs.open_file("/model.tc3d", filesystem::OpenMode::Read, &file) == filesystem::Status::Ok && file->size() > 20);
    file.reset();
    CHECK(choose(w, editor.menu_bar(), "Add", "Cone") && scene.object_count() == saved_count + 1 && editor.modified());
    // Unsaved changes: Open asks Save / Don't Save / Cancel first.
    CHECK(!editor.open_file("/model.tc3d") && editor.save_question().showing() && scene.object_count() == saved_count + 1);
    press(w, key::kEscape);   // Cancel
    CHECK(!editor.save_question().showing() && scene.object_count() == saved_count + 1);
    CHECK(!editor.open_file("/model.tc3d") && editor.save_question().showing());
    editor.save_question().alternate_button().click();   // Don't Save
    CHECK(!editor.save_question().showing() && scene.object_count() == saved_count && !editor.modified());
    CHECK(scene.object(0)->name.view().equals("Cube") && editor.outliner().item_count() == saved_count);
    // OBJ export and import.
    CHECK(editor.save_file("/model.obj"));
    CHECK(editor.path().equals("/model.obj") && editor.title().equals("model.obj - 3D Editor") && !editor.modified());
    scene.select(0);
    CHECK(choose(w, editor.menu_bar(), "Edit", "Deselect"));
    CHECK(editor.open_file("/model.obj") && scene.object_count() == saved_count && scene.object(0)->mesh.vertex_count() == 8);
    // The other open model formats round trip through the file system too.
    const char* extra_formats[] = {"/model.stl", "/model.ply", "/model.gltf", "/model.glb", "/model.dae", "/model.x3d", "/model.3mf"};
    for (const char* path : extra_formats) {
      CHECK(editor.open_file("/model.tc3d") && scene.object_count() == saved_count);
      CHECK(editor.save_file(path));
      CHECK(editor.path().equals(path) && !editor.modified());
      CHECK(editor.open_file(path) && !editor.modified());
      if (StringView(path).ends_with(".stl") || StringView(path).ends_with(".ply"))
        CHECK(scene.object_count() == 1 && scene.object(0)->mesh.vertex_count() > 0);
      else
        CHECK(scene.object_count() == saved_count && scene.object(0)->name.view().equals("Cube"));
    }
    // A damaged file is refused and leaves the scene as it was.
    make_file(fs, "/bad.tc3d", "<tc3d version=\"1\"><object name=\"x\"");
    CHECK(!editor.open_file("/bad.tc3d") && scene.object_count() == saved_count);
    CHECK(editor.status_label().text().first(26).equals("\"bad.tc3d\" could not be op"));
    // No extension: .tc3d is added.
    CHECK(editor.save_file("/plain") && editor.path().equals("/plain.tc3d"));

    // New asks about unsaved changes too; Don't Save starts with a fresh cube.
    CHECK(choose(w, editor.menu_bar(), "Add", "Cone") && editor.modified());
    CHECK(!editor.new_model() && editor.save_question().showing());
    editor.save_question().alternate_button().click();
    CHECK(!editor.modified() && scene.object_count() == 1 && scene.selected_object()->name.view().equals("Cube"));
    CHECK(editor.title().first(6).equals("Model ") && editor.outliner().item_count() == 1);
    w.render();
    mgr.remove_window(&editor);
  }
  CHECK(a.live == 0);
}

// --- Clipboard -----------------------------------------------------------------------------------------------------

static void test_text_clipboard() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    Screen screen(a, 400, 200);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 200});
    w.set_clipboard(&cb);
    TextBox one(a), two(a);
    TextEditor ed(a);
    one.set_bounds({10, 10, 200, 24});
    two.set_bounds({10, 40, 200, 24});
    ed.set_bounds({10, 70, 300, 100});
    w.add(&one);
    w.add(&two);
    w.add(&ed);
    w.layout();
    String got(a);

    // Selecting in a text box: Shift with the arrows, Ctrl+A, replacing by typing.
    one.set_text("hello world");
    w.set_focus(&one);
    CHECK(!one.has_selection());
    for (int i = 0; i < 5; ++i) press(w, key::kLeft, modifier::kLeftShift);
    CHECK(one.has_selection() && one.selected_text().equals("world") && one.selection_start() == 6 && one.selection_end() == 11);
    press(w, key::kLeft);                       // collapses to the start of the selection
    CHECK(!one.has_selection() && one.caret() == 6);
    press(w, 0x4D, modifier::kLeftShift);       // Shift+End
    CHECK(one.selected_text().equals("world"));
    press(w, key::kA + 2, modifier::kLeftControl);   // copy
    CHECK(cb.get_text(&got) && got.view().equals("world") && one.text().equals("hello world"));
    press(w, key::kA + 23, modifier::kLeftControl);  // cut
    CHECK(one.text().equals("hello ") && cb.get_text(&got) && got.view().equals("world") && !one.has_selection());
    w.set_focus(&two);
    press(w, key::kA + 21, modifier::kLeftControl);  // paste into another control
    CHECK(two.text().equals("world") && two.caret() == 5);
    press(w, key::kA, modifier::kLeftControl);
    CHECK(two.selected_text().equals("world"));
    type_char(w, 'z');
    CHECK(two.text().equals("z"));
    press(w, key::kBackspace);
    CHECK(two.text().empty());

    // A drag with the mouse selects; Backspace removes the selection.
    one.set_text("abcdefgh");
    w.mouse_move(10 + 4 + 2 * 8, 22);
    w.mouse_button(10 + 4 + 2 * 8, 22, MouseButton::Left, true);
    w.mouse_move(10 + 4 + 6 * 8, 22);
    w.mouse_button(10 + 4 + 6 * 8, 22, MouseButton::Left, false);
    CHECK(one.selected_text().equals("cdef") && w.focus() == &one);
    press(w, key::kBackspace);
    CHECK(one.text().equals("abgh") && one.caret() == 2);

    // Line breaks become spaces in a single-line box; the maximum length holds.
    CHECK(cb.set_text("a\r\nb\tc"));
    two.set_text("");
    w.set_focus(&two);
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(two.text().equals("a  b c"));
    two.set_text("");
    two.set_max_length(5);
    CHECK(cb.set_text("123456789"));
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(two.text().equals("12345"));
    two.set_max_length(0);
    two.set_read_only(true);
    press(w, key::kA + 21, modifier::kLeftControl);   // read-only: nothing is pasted
    CHECK(two.text().equals("12345"));
    two.set_read_only(false);

    // Shift+Insert, Ctrl+Insert and Shift+Delete are the older keys for paste, copy and cut.
    two.set_text("");
    CHECK(cb.set_text("zz"));
    press(w, 0x49, modifier::kLeftShift);
    CHECK(two.text().equals("zz"));
    press(w, key::kA, modifier::kLeftControl);
    press(w, 0x49, modifier::kLeftControl);
    press(w, 0x4C, modifier::kLeftShift);
    CHECK(two.text().empty() && cb.get_text(&got) && got.view().equals("zz"));

    // A picture on the clipboard is not text.
    const uint32_t px[1] = {0xFF112233};
    CHECK(cb.set_image(px, 1, 1));
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(two.text().empty());

    // The multi-line editor shares the clipboard; its line breaks are normalised.
    CHECK(cb.set_text("line1\r\nline2\rline3"));
    w.set_focus(&ed);
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(ed.text().equals("line1\nline2\nline3") && ed.line_count() == 3);
    press(w, key::kA, modifier::kLeftControl);
    press(w, key::kA + 2, modifier::kLeftControl);
    CHECK(cb.get_text(&got) && got.view().equals("line1\nline2\nline3"));
    ed.set_caret(0);
    press(w, 0x4D, modifier::kLeftShift);
    press(w, key::kA + 23, modifier::kLeftControl);
    CHECK(cb.get_text(&got) && got.view().equals("line1") && ed.text().equals("\nline2\nline3"));
    w.set_focus(&one);
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(one.text().equals("abline1gh"));
    w.render();

    // Without a clipboard in the window each control keeps a copy of its own.
    w.set_clipboard(nullptr);
    one.set_text("private");
    press(w, key::kA, modifier::kLeftControl);
    press(w, key::kA + 2, modifier::kLeftControl);
    press(w, 0x4D);
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(one.text().equals("privateprivate"));
    cb.clear();
  }
  CHECK(a.live == 0);
}

static void test_canvas_clipboard() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    DrawingCanvas c(a);
    c.set_bounds({10, 10, 300, 220});
    w.add(&c);
    c.new_image(40, 30);
    w.layout();
    w.set_focus(&c);
    const uint32_t white = 0xFFFFFFFF, red = 0xFFFF0000, blue = 0xFF0000FF;
    Counter changes, tools;
    c.on_changed(changes.handler());
    c.on_tool_changed(tools.handler());

    // Without a clipboard in the window nothing is copied or pasted.
    CHECK(!c.copy_selection() && !c.paste() && !c.cut_selection());
    w.set_clipboard(&cb);

    // A filled red square at (5,5)-(14,14).
    c.set_tool(PaintTool::Rectangle);
    c.set_filled(true);
    c.set_primary(red);
    c.set_secondary(red);
    drag(w, pixel_point(c, 5, 5), pixel_point(c, 14, 14));
    c.set_filled(false);
    c.set_secondary(white);
    CHECK(c.pixel(5, 5) == red && c.pixel(14, 14) == red && c.pixel(10, 10) == red && c.pixel(15, 15) == white);

    // The Select tool drags out a rectangle; a click clears it; Ctrl+A selects all.
    c.set_tool(PaintTool::Select);
    drag(w, pixel_point(c, 3, 3), pixel_point(c, 16, 16));
    CHECK(c.has_selection() && c.selection().x == 3 && c.selection().y == 3 && c.selection().width == 14 && c.selection().height == 14);
    click(w, pixel_point(c, 30, 25).x, pixel_point(c, 30, 25).y);
    CHECK(!c.has_selection());
    press(w, key::kA, modifier::kLeftControl);
    CHECK(c.has_selection() && c.selection().width == 40 && c.selection().height == 30);
    w.render();
    press(w, key::kEscape);
    CHECK(!c.has_selection());
    drag(w, pixel_point(c, 5, 5), pixel_point(c, 14, 14));
    CHECK(c.selection().width == 10 && c.selection().height == 10);

    // Copy takes the selection (the whole picture without one); the picture is unchanged.
    CHECK(c.copy_selection() && cb.has_image());
    uint32_t cw, ch;
    CHECK(cb.image_size(&cw, &ch) && cw == 10 && ch == 10);
    uint32_t part[100];
    CHECK(cb.get_image(part, 100) && part[0] == red && part[99] == red);
    c.clear_selection();
    CHECK(c.copy_selection() && cb.image_size(&cw, &ch) && cw == 40 && ch == 30);
    CHECK(!c.cut_selection());                  // nothing selected: nothing to cut

    // Cut clears the area to the secondary color; undo brings it back.
    c.select_rect(5, 5, 10, 10);
    CHECK(c.cut_selection() && c.pixel(7, 7) == white && c.pixel(14, 14) == white && c.has_selection());   // the rectangle stays
    CHECK(cb.image_size(&cw, &ch) && cw == 10 && cb.get_image(part, 100) && part[55] == red);
    c.undo();
    CHECK(c.pixel(7, 7) == red);

    // Paste: a floating picture appears in the corner of the view, the tool becomes Select, and it can be dragged.
    const int32_t tool_events = tools.count;
    c.set_tool(PaintTool::Pencil);
    CHECK(c.paste() && c.floating() && c.has_selection() && c.tool() == PaintTool::Select && tools.count == tool_events + 1);
    CHECK(c.selection().x == 0 && c.selection().y == 0 && c.selection().width == 10 && c.pixel(3, 3) == red && c.pixel(12, 12) == red && c.modified());
    w.mouse_move(pixel_point(c, 3, 3).x, pixel_point(c, 3, 3).y);
    w.mouse_button(pixel_point(c, 3, 3).x, pixel_point(c, 3, 3).y, MouseButton::Left, true);
    w.mouse_move(pixel_point(c, 23, 13).x, pixel_point(c, 23, 13).y);
    w.mouse_button(pixel_point(c, 23, 13).x, pixel_point(c, 23, 13).y, MouseButton::Left, false);
    CHECK(c.floating() && c.selection().x == 20 && c.selection().y == 10 && c.pixel(3, 3) == white && c.pixel(25, 15) == red && c.pixel(19, 15) == white);
    press(w, key::kEnter);                      // set down
    CHECK(!c.floating() && c.pixel(25, 15) == red && c.has_selection());
    c.undo();                                   // one step undoes the whole paste
    CHECK(c.pixel(25, 15) == white && c.pixel(7, 7) == red && c.can_undo());
    c.redo();
    CHECK(c.pixel(25, 15) == red);
    c.undo();

    // Escape takes a pasted picture back.
    CHECK(c.paste() && c.floating() && c.pixel(2, 2) == red);
    press(w, key::kEscape);
    CHECK(!c.floating() && !c.has_selection() && c.pixel(2, 2) == white && c.pixel(7, 7) == red);
    // Undo does the same.
    CHECK(c.paste());
    c.undo();
    CHECK(!c.floating() && c.pixel(2, 2) == white);
    // A pasted picture is set down when another tool is used.
    CHECK(c.paste());
    c.set_tool(PaintTool::Pencil);
    CHECK(!c.floating() && c.pixel(2, 2) == red);
    c.undo();

    // Dragging inside a selection lifts it and carries it; the hole takes the secondary color.
    c.set_tool(PaintTool::Select);
    c.select_rect(5, 5, 10, 10);
    w.mouse_move(pixel_point(c, 7, 7).x, pixel_point(c, 7, 7).y);
    w.mouse_button(pixel_point(c, 7, 7).x, pixel_point(c, 7, 7).y, MouseButton::Left, true);
    CHECK(c.floating() && c.pixel(7, 7) == red);      // lifted, but still where it was
    w.mouse_move(pixel_point(c, 27, 17).x, pixel_point(c, 27, 17).y);
    w.mouse_button(pixel_point(c, 27, 17).x, pixel_point(c, 27, 17).y, MouseButton::Left, false);
    CHECK(c.selection().x == 25 && c.selection().y == 15 && c.pixel(7, 7) == white && c.pixel(5, 5) == white && c.pixel(30, 20) == red);
    click(w, pixel_point(c, 1, 28).x, pixel_point(c, 1, 28).y);   // outside: set down, and start a new selection
    CHECK(!c.floating() && c.pixel(30, 20) == red && !c.has_selection());
    c.undo();
    CHECK(c.pixel(7, 7) == red && c.pixel(30, 20) == white);

    // Delete clears a selection; with a floating picture it drops the picture.
    c.select_rect(5, 5, 10, 10);
    press(w, 0x4C);
    CHECK(c.pixel(7, 7) == white && c.has_selection());
    c.undo();
    CHECK(c.paste());
    press(w, 0x4C);
    CHECK(!c.floating() && c.pixel(2, 2) == white);
    c.undo();
    CHECK(c.pixel(7, 7) == red);

    // Translucent pixels are blended over what is under them; a picture bigger than the bitmap is cut off.
    const uint32_t soft[4] = {0x80000000, 0xFF00FF00, 0x00000000, 0xFF0000FF};
    CHECK(cb.set_image(soft, 2, 2) && c.paste());
    CHECK(red_of(c.pixel(0, 0)) > 0x70 && red_of(c.pixel(0, 0)) < 0x90 && c.pixel(1, 0) == 0xFF00FF00 && c.pixel(0, 1) == white && c.pixel(1, 1) == blue);
    c.undo();
    uint32_t* big = static_cast<uint32_t*>(malloc(60 * 50 * 4));
    for (int i = 0; i < 60 * 50; ++i) big[i] = blue;
    CHECK(cb.set_image(big, 60, 50) && c.paste() && c.pixel(39, 29) == blue && c.pixel(0, 0) == blue);
    c.undo();
    free(big);
    CHECK(cb.set_text("text") && !c.paste());  // text is not a picture
    c.clear_selection();
    w.render();

    // Ctrl+C, Ctrl+X and Ctrl+V on the canvas, and Shift+Insert.
    CHECK(cb.set_image(soft, 2, 2));
    c.select_rect(5, 5, 4, 4);
    press(w, key::kA + 2, modifier::kLeftControl);
    CHECK(cb.image_size(&cw, &ch) && cw == 4 && ch == 4);
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(c.floating());
    press(w, key::kEnter);
    press(w, 0x4A, modifier::kLeftControl);
    c.select_rect(5, 5, 4, 4);
    press(w, key::kA + 23, modifier::kLeftControl);
    CHECK(c.pixel(6, 6) == white && c.has_selection());
    press(w, 0x49, modifier::kLeftShift);
    CHECK(c.floating());
    c.clear_selection();
    CHECK(!c.floating());
  }
  CHECK(a.live == 0);
}

static void test_paint_clipboard() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::Paint paint(a);
    paint.set_file_system(&fs);
    CHECK(mgr.add_window(&paint));
    w.layout();
    DrawingCanvas& c = paint.canvas();
    paint.palette().set_primary(0xFFFF0000);
    drag(w, pixel_point(c, 10, 10), pixel_point(c, 30, 10));
    CHECK(c.pixel(20, 10) == 0xFFFF0000);

    CHECK(!choose(w, paint.menu_bar(), "Edit", "Cut"));                // nothing selected: Cut is disabled
    CHECK(choose(w, paint.menu_bar(), "Edit", "Copy"));                // so the whole picture is copied
    uint32_t cw, ch;
    CHECK(paint.status_label().text().equals("Copied the whole picture.") && cb.image_size(&cw, &ch) && cw == 640 && ch == 480);

    paint.tools().select_tool(7);
    CHECK(c.tool() == PaintTool::Select);
    c.select_rect(8, 8, 30, 6);
    CHECK(choose(w, paint.menu_bar(), "Edit", "Copy"));
    CHECK(paint.status_label().text().equals("Copied the selection.") && cb.image_size(&cw, &ch) && cw == 30 && ch == 6);
    CHECK(choose(w, paint.menu_bar(), "Edit", "Cut"));
    CHECK(paint.status_label().text().equals("Cut to the clipboard.") && c.pixel(20, 10) == 0xFFFFFFFF);

    // Paste: a floating picture, and the tool strip follows the canvas to the Select tool.
    paint.tools().select_tool(0);
    CHECK(choose(w, paint.menu_bar(), "Edit", "Paste"));
    CHECK(c.floating() && paint.tools().selected_tool() == 7 && c.pixel(5, 3) == 0xFFFFFFFF && c.pixel(2, 3) == 0xFFFFFFFF);
    CHECK(paint.status_label().text().first(7).equals("Pasted."));
    // Saving sets it down first.
    CHECK(paint.save_file("/p.png") && !c.floating());
    // Ctrl+V from somewhere that is not the canvas goes through the window.
    w.set_focus(&paint.palette());
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(c.floating());
    c.undo();
    CHECK(cb.set_text("words"));
    CHECK(!choose(w, paint.menu_bar(), "Edit", "Paste"));   // text on the clipboard, no picture: Paste is disabled
    CHECK(!c.floating());
    w.render();
    mgr.remove_window(&paint);
  }
  CHECK(a.live == 0);
}

static void test_list_copy() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    w.set_clipboard(&cb);
    ListView list(a);
    DataGrid grid(a);
    list.set_bounds({10, 10, 300, 100});
    grid.set_bounds({10, 120, 300, 100});
    w.add(&list);
    w.add(&grid);
    fill_list(list, 4, 1);
    grid.add_column("A", 60);
    grid.add_column("B", 60);
    const StringView r0[2] = {"x", "y"}, r1[2] = {"left", "right"};
    grid.add_row(r0, 2);
    grid.add_row(r1, 2);
    w.layout();
    String got(a);
    w.set_focus(&list);
    press(w, key::kA + 2, modifier::kLeftControl);       // nothing selected: nothing copied
    CHECK(!cb.get_text(&got));
    list.select_item(2);
    press(w, key::kA + 2, modifier::kLeftControl);
    CHECK(cb.get_text(&got) && got.view().equals("item02\t1 KB"));
    list.set_copy_enabled(false);
    CHECK(cb.set_text("kept"));
    press(w, key::kA + 2, modifier::kLeftControl);
    CHECK(cb.get_text(&got) && got.view().equals("kept"));
    w.set_focus(&grid);
    grid.select_row(1);
    press(w, key::kA + 2, modifier::kLeftControl);
    CHECK(cb.get_text(&got) && got.view().equals("left\tright"));
  }
  CHECK(a.live == 0);
}

static void test_select_all_keys() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::Paint paint(a);
    CHECK(mgr.add_window(&paint));
    w.layout();
    // Ctrl+A in Paint selects the whole picture and switches to the Select tool, wherever the focus is.
    w.set_focus(&paint.palette());
    CHECK(paint.canvas().tool() == PaintTool::Pencil);
    press(w, key::kA, modifier::kLeftControl);
    CHECK(paint.canvas().has_selection() && paint.canvas().selection().width == 640 && paint.canvas().tool() == PaintTool::Select && paint.tools().selected_tool() == 7);
    press(w, key::kA + 2, modifier::kLeftControl);
    uint32_t cw, ch;
    CHECK(cb.image_size(&cw, &ch) && cw == 640 && ch == 480);
    paint.tools().select_tool(0);
    w.set_focus(&paint.canvas());
    press(w, key::kA, modifier::kLeftControl);
    CHECK(paint.tools().selected_tool() == 7);
    mgr.remove_window(&paint);
  }
  CHECK(a.live == 0);
}

// --- Menu bars of the applications ------------------------------------------------------------------------------

static void test_app_menus() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/docs") == filesystem::Status::Ok);
    CHECK(fs.create_directory("/docs/old") == filesystem::Status::Ok);
    make_file(fs, "/a.txt", "abc");
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    String got(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);

    // --- Text editor
    {
      desktop::Notepad np(a);
      np.set_file_system(&fs);
      np.set_file_dialog(&dlg);
      CHECK(mgr.add_window(&np));
      w.layout();
      MenuBar& bar = np.menu_bar();
      CHECK(bar.menu_count() == 3 && bar.menu(0)->title().equals("File") && bar.menu(1)->title().equals("Edit") && bar.menu(2)->title().equals("Help") && bar.parent() == &np);
      CHECK(bar.bounds().width > 100 && bar.window_origin().y < np.editor().window_origin().y && bar.find_item("File", "Save As..."));
      CHECK(bar.find_item("File", "Save") && bar.find_item("File", "Save")->shortcut.view().equals("Ctrl+S") && !bar.find_item("File", "Nope"));
      MenuItem* cut = bar.find_item("Edit", "Cut");
      MenuItem* copy = bar.find_item("Edit", "Copy");
      CHECK(!cut->enabled() && !copy->enabled());      // nothing selected
      w.set_focus(&np.editor());
      type_text(w, "hello");
      CHECK(choose(w, bar, "Edit", "Select All"));
      CHECK(np.editor().has_selection() && cut->enabled() && copy->enabled());
      CHECK(choose(w, bar, "Edit", "Copy") && cb.get_text(&got) && got.view().equals("hello") && np.editor().text().equals("hello"));
      CHECK(choose(w, bar, "Edit", "Cut") && np.editor().text().empty() && !cut->enabled());
      CHECK(!choose(w, bar, "Edit", "Cut") && w.popup() == nullptr);   // disabled: nothing happens, the menu closes
      CHECK(choose(w, bar, "Edit", "Paste") && np.editor().text().equals("hello"));
      // File > Save with no file yet opens the Save dialog; the name is completed with the type's extension.
      CHECK(choose(w, bar, "File", "Save") && dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.name_box().text().first(9).equals("Document "));   // (it offers the document's name)
      dlg.name_box().set_text("note");
      dlg.ok_button().click();
      CHECK(!dlg.showing() && dlg.accepted() && np.status_label().text().equals("Saved \"note.txt\".") && !np.editor().modified() && np.path().equals("/note.txt"));
      CHECK(choose(w, bar, "File", "New") && np.editor().text().empty() && np.path().empty());
      // File > Open... shows the Open dialog; picking a file loads it.
      CHECK(choose(w, bar, "File", "Open...") && dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Open);
      dlg.name_box().set_text("a.txt");
      dlg.ok_button().click();
      CHECK(!dlg.showing() && np.editor().text().equals("abc") && np.path().equals("/a.txt"));
      press(w, key::kA + 18, modifier::kLeftControl);    // Ctrl+S writes to the same file
      CHECK(np.status_label().text().equals("Saved \"a.txt\"."));
      CHECK(choose(w, bar, "File", "Save As...") && dlg.showing() && dlg.name_box().text().equals("a.txt") && dlg.folder().equals("/"));
      dlg.cancel_button().click();                       // cancelled: nothing changes
      CHECK(!dlg.showing() && !dlg.accepted() && np.path().equals("/a.txt"));
      CHECK(choose(w, bar, "File", "Exit") && np.manager() == nullptr && mgr.window_count() == 0);
    }

    // --- File explorer
    {
      desktop::FileExplorer ex(a);
      ex.set_file_system(&fs);
      CHECK(mgr.add_window(&ex));
      w.layout();
      MenuBar& bar = ex.menu_bar();
      CHECK(bar.menu_count() == 5 && bar.menu(3)->title().equals("Go") && ex.details_item()->checked() && !ex.list_item()->checked());
      CHECK(choose(w, bar, "View", "Icons") && ex.view().view_mode() == ViewMode::Icons && ex.icons_item()->checked() && !ex.details_item()->checked());
      CHECK(choose(w, bar, "View", "Details") && ex.view().view_mode() == ViewMode::Details);
      ex.view().select_item(0);                        // "docs"
      CHECK(choose(w, bar, "File", "Open") && ex.path().equals("/docs"));
      CHECK(choose(w, bar, "Go", "Up One Level") && ex.path().equals("/"));
      CHECK(!choose(w, bar, "Go", "Up One Level") || ex.path().equals("/"));   // at the root nothing changes
      ex.view().select_item(1);
      CHECK(choose(w, bar, "Edit", "Copy Path") && cb.get_text(&got) && got.view().equals("/a.txt"));
      CHECK(choose(w, bar, "Go", "Go To Address...") && ex.address_bar().editing());
      press(w, key::kEscape);
      CHECK(!ex.address_bar().editing());
      const uint32_t before = ex.view().item_count();
      CHECK(before == 3 && choose(w, bar, "View", "Refresh") && ex.view().item_count() == before);   // nothing changed yet
      make_file(fs, "/c.txt", "newer");
      CHECK(choose(w, bar, "View", "Refresh") && ex.view().item_count() == before + 1);
      CHECK(choose(w, bar, "File", "Close") && ex.manager() == nullptr);
    }

    // --- Task manager
    {
      desktop::ComputerManager tm(a);
      CHECK(mgr.add_window(&tm));
      w.layout();
      MenuBar& bar = tm.menu_bar();
      CHECK(bar.menu_count() == 5 && bar.find_item("View", "Threads")->checked() && !bar.find_item("View", "Performance")->checked());
      CHECK(choose(w, bar, "View", "Performance") && tm.tabs().selected_page() == 1 && bar.find_item("View", "Performance")->checked() && !bar.find_item("View", "Threads")->checked());
      tm.tabs().select_page(0);                        // switching the tab by hand moves the check mark too
      CHECK(bar.find_item("View", "Threads")->checked() && !bar.find_item("View", "Performance")->checked());
      CHECK(choose(w, bar, "View", "Threads") && tm.tabs().selected_page() == 0);
      CHECK(choose(w, bar, "File", "Exit") && tm.manager() == nullptr);
    }

    // --- Paint
    {
      desktop::Paint paint(a);
      paint.set_file_system(&fs);
      paint.set_file_dialog(&dlg);
      CHECK(mgr.add_window(&paint));
      w.layout();
      MenuBar& bar = paint.menu_bar();
      DrawingCanvas& c = paint.canvas();
      CHECK(bar.menu_count() == 6 && bar.menu(3)->title().equals("Tools") && bar.menu(4)->title().equals("Colors") && bar.menu(5)->title().equals("Help") && bar.find_item("Edit", "Paste")->shortcut.view().equals("Ctrl+V"));
      CHECK(!bar.find_item("Edit", "Undo")->enabled() && !choose(w, bar, "Edit", "Undo"));
      drag(w, pixel_point(c, 10, 10), pixel_point(c, 30, 10));
      CHECK(bar.find_item("Edit", "Undo")->enabled());
      CHECK(choose(w, bar, "Edit", "Select All") && c.has_selection() && paint.tools().selected_tool() == 7);
      CHECK(choose(w, bar, "View", "Zoom In") && c.zoom() == 2 && paint.zoom_label().text().equals("200%"));
      press(w, 0x2E, modifier::kLeftControl);          // Ctrl+= zooms in, Ctrl+- out, Ctrl+0 resets
      CHECK(c.zoom() == 3);
      press(w, 0x2D, modifier::kLeftControl);
      CHECK(c.zoom() == 2);
      CHECK(choose(w, bar, "View", "Actual Size") && c.zoom() == 1);
      CHECK(choose(w, bar, "File", "Save") && dlg.showing());     // no file yet: the Save dialog
      dlg.name_box().set_text("pic");
      dlg.ok_button().click();
      CHECK(paint.path().equals("/pic.png") && paint.title().equals("pic.png - Paint") && !c.modified());
      paint.tools().select_tool(0);
      drag(w, pixel_point(c, 50, 50), pixel_point(c, 60, 50));
      CHECK(choose(w, bar, "File", "New") && paint.save_question().showing() && c.pixel(55, 50) != 0xFFFFFFFF);
      paint.save_question().alternate_button().click();   // Don't Save
      CHECK(c.pixel(55, 50) == 0xFFFFFFFF && c.image_width() == 640);
      CHECK(choose(w, bar, "File", "Open...") && dlg.showing() && dlg.list().item_count() > 0);
      dlg.name_box().set_text("pic.png");
      dlg.ok_button().click();
      CHECK(!dlg.showing() && paint.path().equals("/pic.png") && c.pixel(25, 10) == 0xFF000000);
      CHECK(choose(w, bar, "File", "Exit") && paint.manager() == nullptr);
    }
    w.render();
  }
  CHECK(a.live == 0);
}

// --- File dialogs ------------------------------------------------------------------------------------------------

struct Closed2 {
  int count = 0;
  static void fn(void* context, Control&) { ++static_cast<Closed2*>(context)->count; }
  Handler handler() { return {&Closed2::fn, this}; }
};

static void test_file_dialog() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/docs") == filesystem::Status::Ok);
    CHECK(fs.create_directory("/docs/old") == filesystem::Status::Ok);
    make_file(fs, "/docs/note.md", "# hi");
    make_file(fs, "/a.txt", "abc");
    make_file(fs, "/b.png", "x");
    make_file(fs, "/c.TXT", "upper");
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    w.layout();
    desktop::FileDialog dlg(a);
    using Mode = desktop::FileDialog::Mode;
    static const desktop::FileDialog::Filter kFilters[] = {{"Text files", "txt;md"}, {"Pictures", "png"}, {"All files", "*"}};
    Closed2 closed;
    auto names = [&](uint32_t i) {
      String s(a);
      dlg.list().item_text(i, 0, &s);
      return s;
    };

    // No filesystem: nothing opens.
    CHECK(!dlg.show(mgr, Mode::Open, "Open", kFilters, 3, "/", closed.handler()) && !dlg.showing());
    dlg.set_file_system(&fs);

    // The Open dialog: folders first, then the files of the chosen type.
    CHECK(dlg.show(mgr, Mode::Open, "Open", kFilters, 3, "/", closed.handler()) && dlg.showing() && mgr.has_modal());
    CHECK(!dlg.show(mgr, Mode::Open, "Open", kFilters, 3, "/", closed.handler()));   // already showing
    w.layout();
    CHECK(dlg.title().equals("Open") && dlg.ok_button().window() == &w && w.focus() == &dlg.name_box());
    CHECK(dlg.folder().equals("/") && dlg.address_bar().path().equals("/") && dlg.type_box().item_count() == 3 && dlg.type_box().selected_index() == 0);
    CHECK(dlg.list().item_count() == 3 && names(0).view().equals("docs") && names(1).view().equals("a.txt") && names(2).view().equals("c.TXT"));
    dlg.type_box().set_selected_index(1);        // another type: pictures
    CHECK(dlg.list().item_count() == 2 && names(1).view().equals("b.png"));
    dlg.type_box().set_selected_index(2);
    CHECK(dlg.list().item_count() == 4);
    dlg.type_box().set_selected_index(0);

    // A click on a file puts its name in the box; Enter on a folder goes into it.
    dlg.list().select_item(1);
    CHECK(dlg.name_box().text().equals("a.txt"));
    dlg.list().select_item(0);                   // a folder: the name box is left alone
    CHECK(dlg.name_box().text().equals("a.txt"));
    w.set_focus(&dlg.list());
    press(w, key::kEnter);
    CHECK(dlg.folder().equals("/docs") && dlg.address_bar().path().equals("/docs") && dlg.list().item_count() == 2 && names(0).view().equals("old") && names(1).view().equals("note.md"));
    press(w, key::kBackspace);                   // Backspace in the list: up one folder
    CHECK(dlg.folder().equals("/"));
    {
      const Point bar = dlg.address_bar().window_origin();   // the breadcrumb works too
      dlg.list().select_item(0);
      press(w, key::kEnter);
      CHECK(dlg.folder().equals("/docs"));
      click(w, bar.x + dlg.address_bar().segment(0).x + 4, bar.y + 12);
      CHECK(dlg.folder().equals("/"));
    }

    // Names that do not exist or are not picked are refused with a message; a folder name goes into the folder.
    dlg.name_box().set_text("zzz.txt");
    dlg.ok_button().click();
    CHECK(dlg.showing() && dlg.message_label().text().equals("\"zzz.txt\" could not be found. Check the name, or pick the file from the list.") && closed.count == 0);
    CHECK(w.focus() == &dlg.name_box());   // (the field at fault has the focus)
    dlg.name_box().select_all();
    press(w, key::kDelete);
    CHECK(dlg.name_box().text().empty() && !dlg.ok_button().enabled() && dlg.message_label().text().empty());   // with no name there is nothing to open: the button is unavailable
    dlg.name_box().set_text("docs");
    dlg.ok_button().click();
    CHECK(dlg.folder().equals("/docs") && dlg.name_box().text().empty() && dlg.message_label().text().empty());
    dlg.address_bar().set_path("/");
    dlg.open_folder("/");

    // A file name typed with a path, accepted with Enter in the box.
    dlg.name_box().set_text("/docs/note.md");
    w.set_focus(&dlg.name_box());
    press(w, key::kEnter);
    CHECK(!dlg.showing() && dlg.accepted() && dlg.selected_path().equals("/docs/note.md") && closed.count == 1 && !mgr.has_modal());

    // Cancel, Escape and the close button leave nothing picked.
    CHECK(dlg.show(mgr, Mode::Open, "Open", kFilters, 3, "/a.txt", closed.handler()));
    CHECK(dlg.name_box().text().equals("a.txt") && dlg.folder().equals("/"));   // started on that file
    dlg.cancel_button().click();
    CHECK(!dlg.showing() && !dlg.accepted() && closed.count == 2);
    CHECK(dlg.show(mgr, Mode::Open, "Open", kFilters, 3, "/docs", closed.handler()) && dlg.folder().equals("/docs") && dlg.name_box().text().empty());
    w.set_focus(&dlg.list());
    press(w, key::kEscape);
    CHECK(!dlg.showing() && !dlg.accepted() && closed.count == 3);
    CHECK(dlg.show(mgr, Mode::Open, "Open", kFilters, 3, "/nowhere/x.txt", closed.handler()) && dlg.folder().equals("/") && dlg.name_box().text().equals("x.txt"));
    dlg.close();
    CHECK(!dlg.showing() && !dlg.accepted());

    // Double-clicking a file (with a clock) takes it.
    uint64_t now = 1000000;
    dlg.list().set_clock(&now);
    CHECK(dlg.show(mgr, Mode::Open, "Open", kFilters, 3, "/", closed.handler()));
    w.layout();
    {
      Rect2D row;
      CHECK(dlg.list().item_rect(1, &row));
      const Point o = dlg.list().window_origin();
      click(w, o.x + row.x + 30, o.y + row.y + 5);
      now += 100000;
      click(w, o.x + row.x + 30, o.y + row.y + 5);
    }
    CHECK(!dlg.showing() && dlg.accepted() && dlg.selected_path().equals("/a.txt"));
    dlg.list().set_clock(nullptr);

    // The Save dialog: the type's first extension is added to a bare name; a name that is a file asks before replacing it.
    CHECK(dlg.show(mgr, Mode::Save, "Save As", kFilters, 3, "/docs", closed.handler()) && dlg.ok_button().text().equals("Save"));
    dlg.name_box().set_text("fresh");
    dlg.ok_button().click();
    CHECK(!dlg.showing() && dlg.accepted() && dlg.selected_path().equals("/docs/fresh.txt"));
    CHECK(dlg.show(mgr, Mode::Save, "Save As", kFilters, 3, "/a.txt", closed.handler()));
    CHECK(dlg.type_box().selected_index() == 0 && dlg.name_box().text().equals("a.txt"));
    dlg.ok_button().click();                     // a.txt exists
    CHECK(dlg.showing() && !dlg.accepted() && dlg.replace_dialog().showing());
    CHECK(dlg.replace_dialog().decline_button().text().equals("Cancel"));
    dlg.replace_dialog().decline_button().click();
    CHECK(!dlg.replace_dialog().showing() && dlg.showing() && !dlg.accepted() && w.focus() == &dlg.name_box());
    dlg.ok_button().click();
    dlg.replace_dialog().accept_button().click();   // Replace
    CHECK(!dlg.replace_dialog().showing() && !dlg.showing() && dlg.accepted() && dlg.selected_path().equals("/a.txt"));
    // Another type is chosen by name: .png for a bare name, and the files shown are those of the type.
    CHECK(dlg.show(mgr, Mode::Save, "Save As", kFilters, 3, "/", closed.handler()));
    dlg.type_box().set_selected_index(1);
    CHECK(dlg.list().item_count() == 2);
    dlg.name_box().set_text("shot");
    dlg.ok_button().click();
    CHECK(dlg.accepted() && dlg.selected_path().equals("/shot.png"));
    // A name with its own extension keeps it, and an existing file is found with the case it has.
    CHECK(dlg.show(mgr, Mode::Save, "Save As", kFilters, 3, "/", closed.handler()));
    dlg.name_box().set_text("data.bin");
    dlg.ok_button().click();
    CHECK(dlg.accepted() && dlg.selected_path().equals("/data.bin"));
    // The folder has to exist.
    CHECK(dlg.show(mgr, Mode::Save, "Save As", kFilters, 3, "/", closed.handler()));
    dlg.name_box().set_text("/missing/file.txt");
    dlg.ok_button().click();
    CHECK(dlg.showing() && dlg.message_label().text().equals("The folder for \"/missing/file.txt\" does not exist. Pick a folder from the list, then type the name."));
    dlg.cancel_button().click();
    // Starting on a file picks the type that fits it; a typed address goes there.
    CHECK(dlg.show(mgr, Mode::Open, "Open", kFilters, 3, "/b.png", closed.handler()) && dlg.type_box().selected_index() == 1);
    dlg.address_bar().begin_edit();
    dlg.address_bar().edit_box().set_text("/docs/old");
    press(w, key::kEnter);
    CHECK(dlg.folder().equals("/docs/old") && dlg.showing());
    dlg.address_bar().begin_edit();
    dlg.address_bar().edit_box().set_text("/nowhere");
    press(w, key::kEnter);
    CHECK(dlg.folder().equals("/docs/old") && dlg.message_label().text().equals("\"/nowhere\" could not be opened. It may have been removed, or you may not be allowed to look in it."));
    w.render();
    dlg.cancel_button().click();
    // With no filters given every file is shown.
    CHECK(dlg.show(mgr, Mode::Open, "Open", nullptr, 0, "/", closed.handler()) && dlg.type_box().item_count() == 1 && dlg.list().item_count() == 4);
    dlg.cancel_button().click();
    CHECK(!mgr.has_modal());
  }
  CHECK(a.live == 0);
}

// The desktop gives the text editor and Paint one shared file dialog.
static void test_desktop_file_dialog() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/hello.txt", "hi there");
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    d.open_text_editor();
    d.open_paint();
    d.window().layout();
    CHECK(choose(d.window(), d.notepad().menu_bar(), "File", "Open..."));
    CHECK(d.file_dialog().showing() && d.windows().has_modal());
    d.file_dialog().name_box().set_text("hello.txt");
    d.file_dialog().ok_button().click();
    CHECK(!d.file_dialog().showing() && d.notepad().editor().text().equals("hi there") && d.notepad().path().equals("/hello.txt"));
    // Double-clicking a folder in the dialog goes into it, and double-clicking a file takes it (the desktop supplies the clock).
    CHECK(fs.create_directory("/sub") == filesystem::Status::Ok);
    make_file(fs, "/sub/inner.txt", "x");
    d.step(1000000);
    CHECK(choose(d.window(), d.notepad().menu_bar(), "File", "Open...") && d.file_dialog().folder().equals("/"));
    d.window().layout();
    {
      Rect2D row;
      CHECK(d.file_dialog().list().item_rect(1, &row));   // "sub", after "AppStore" (the desktop keeps the calendar there)
      const Point o = d.file_dialog().list().window_origin();
      click(d.window(), o.x + row.x + 30, o.y + row.y + 5);
      CHECK(d.file_dialog().folder().equals("/"));        // one click only selects it
      d.step(1100000);
      click(d.window(), o.x + row.x + 30, o.y + row.y + 5);
      CHECK(d.file_dialog().folder().equals("/sub") && d.file_dialog().list().item_count() == 1);
      d.step(5000000);                                    // clicks too far apart are not a double click
      CHECK(d.file_dialog().list().item_rect(0, &row));
      click(d.window(), o.x + row.x + 30, o.y + row.y + 5);
      d.step(5900000);
      click(d.window(), o.x + row.x + 30, o.y + row.y + 5);
      CHECK(d.file_dialog().showing() && d.file_dialog().folder().equals("/sub"));
      d.step(6000000);
      click(d.window(), o.x + row.x + 30, o.y + row.y + 5);
      CHECK(!d.file_dialog().showing() && d.notepad().path().equals("/sub/inner.txt"));
    }
    // The print and color dialogs are shared the same way.
    CHECK(choose(d.window(), d.notepad().menu_bar(), "File", "Print...") && d.print_dialog().showing() && d.print_dialog().kind() == desktop::PrintDialog::Kind::Text);
    d.print_dialog().cancel_button().click();
    CHECK(choose(d.window(), d.paint().menu_bar(), "File", "Print...") && d.print_dialog().showing());
    d.print_dialog().cancel_button().click();
    CHECK(choose(d.window(), d.paint().menu_bar(), "Colors", "Primary Color...") && d.color_dialog().showing());
    d.color_dialog().cancel_button().click();
  }
  CHECK(a.live == 0);
}

// --- Spin box, color spectrum and the color and print dialogs ---------------------------------------------------------

static void test_spin_box() {
  TestAllocator a;
  {
    Screen screen(a, 300, 200);
    Theme theme;
    Window w(a, screen.renderer, theme, {300, 200});
    SpinBox box(a);
    TextBox other(a);
    box.set_bounds({10, 10, 100, 24});
    other.set_bounds({10, 60, 100, 24});
    w.add(&box);
    w.add(&other);
    w.layout();
    Counter changes;
    box.on_value_changed(changes.handler());
    box.set_range(1, 20);
    changes.count = 0;
    box.set_value(5);
    CHECK(box.value() == 5 && box.edit_box().text().equals("5") && changes.count == 1);
    box.set_value(5);
    CHECK(changes.count == 1);                           // unchanged: no event
    box.set_value(99);
    CHECK(box.value() == 20 && box.edit_box().text().equals("20"));
    box.set_value(-4);
    CHECK(box.value() == 1);

    // The two buttons step.
    click(w, 10 + box.up_rect().x + 4, 10 + box.up_rect().y + 4);
    CHECK(box.value() == 2);
    click(w, 10 + box.down_rect().x + 4, 10 + box.down_rect().y + 4);
    click(w, 10 + box.down_rect().x + 4, 10 + box.down_rect().y + 4);
    CHECK(box.value() == 1);                             // not below the minimum
    box.set_step(3);
    click(w, 10 + box.up_rect().x + 4, 10 + box.up_rect().y + 4);
    CHECK(box.value() == 4);
    box.set_step(1);

    // Keys and the wheel; Page Up goes ten steps.
    w.set_focus(&box.edit_box());
    press(w, key::kUp);
    CHECK(box.value() == 5);
    press(w, key::kDown);
    press(w, key::kDown);
    CHECK(box.value() == 3);
    press(w, 0x4B);
    CHECK(box.value() == 13);
    press(w, 0x4B);
    CHECK(box.value() == 20);
    w.mouse_wheel(20, 20, -1);
    CHECK(box.value() == 19);

    // Typing a number: it counts as soon as it makes sense, and is corrected when the box is left.
    press(w, key::kA, modifier::kLeftControl);
    type_char(w, '1');
    type_char(w, '2');
    CHECK(box.edit_box().text().equals("12") && box.value() == 12);
    type_char(w, 'x');                                   // not part of a number: thrown out
    CHECK(box.edit_box().text().equals("12") && box.value() == 12);
    type_char(w, '5');
    CHECK(box.value() == 20 && box.edit_box().text().equals("125"));   // over the maximum: the value stops at it ...
    w.set_focus(&other);
    CHECK(box.edit_box().text().equals("20"));           // ... and the box says so once it is left
    w.set_focus(&box.edit_box());
    press(w, key::kA, modifier::kLeftControl);
    press(w, key::kBackspace);
    CHECK(box.value() == 20 && box.edit_box().text().empty());     // empty: the value waits
    press(w, key::kEnter);
    CHECK(box.edit_box().text().equals("20"));

    // Negative numbers when the range has some.
    box.set_range(-10, 10);
    box.set_value(-3);
    CHECK(box.edit_box().text().equals("-3"));
    press(w, key::kA, modifier::kLeftControl);
    type_char(w, '-');
    type_char(w, '7');
    CHECK(box.value() == -7);
    box.set_range(5, 8);                                 // a new range moves the value into it
    CHECK(box.value() == 5 && box.minimum() == 5 && box.maximum() == 8);
    box.set_range(9, 3);
    CHECK(box.maximum() == 9 && box.value() == 9);
    w.render();
  }
  CHECK(a.live == 0);
}

static void test_color_spectrum() {
  TestAllocator a;
  {
    Screen screen(a, 300, 250);
    Theme theme;
    Window w(a, screen.renderer, theme, {300, 250});
    ColorSpectrum sp(a);
    sp.set_bounds({10, 10, 200, 170});
    w.add(&sp);
    w.layout();
    Counter changes;
    sp.on_color_changed(changes.handler());
    CHECK(sp.hsv().hue == 0 && sp.hsv().saturation == 255 && sp.hsv().value == 255 && sp.color() == 0xFFFF0000);
    sp.set_color(0xFF00FF00);
    CHECK(sp.hsv().hue == 120 && sp.color() == 0xFF00FF00 && changes.count == 0);   // from code: no event
    // Clicking the square picks saturation (across) and brightness (down).
    click(w, 10 + 0, 10 + 0);                                 // top left: no saturation, full brightness = white
    CHECK(sp.hsv().saturation == 0 && sp.hsv().value == 255 && sp.color() == 0xFFFFFFFF && changes.count == 1 && sp.hsv().hue == 120);
    click(w, 10 + ColorSpectrum::kField - 1, 10 + ColorSpectrum::kField - 1);   // bottom right: black
    CHECK(sp.hsv().value == 0 && sp.hsv().saturation == 255 && sp.color() == 0xFF000000);
    click(w, 10 + ColorSpectrum::kField - 1, 10);             // top right: the pure hue
    CHECK(sp.color() == 0xFF00FF00 && changes.count == 3);
    // The strip picks the hue, keeping the other two; a drag follows the pointer and may leave the control.
    const Rect2D strip = sp.strip_rect();
    click(w, 10 + strip.x + 4, 10 + ColorSpectrum::kField - 1);
    CHECK(sp.hsv().hue == 359 && sp.hsv().saturation == 255 && sp.hsv().value == 255);
    w.mouse_move(10 + strip.x + 4, 10 + 80);
    w.mouse_button(10 + strip.x + 4, 10 + 80, MouseButton::Left, true);
    w.mouse_move(10 + strip.x + 40, 10 + 0);
    w.mouse_move(10 + strip.x + 40, 10 - 50);
    w.mouse_button(10 + strip.x + 40, 10 - 50, MouseButton::Left, false);
    CHECK(sp.hsv().hue == 0);
    CHECK(sp.field_marker().x == ColorSpectrum::kField - 1 && sp.field_marker().y == 0 && sp.strip_marker() == 0);
    // Keys.
    w.set_focus(&sp);
    press(w, key::kLeft);
    CHECK(sp.hsv().saturation == 247);
    press(w, key::kDown);
    CHECK(sp.hsv().value == 247);
    press(w, 0x4B);
    CHECK(sp.hsv().hue == 10);
    press(w, 0x4E);
    press(w, 0x4E);
    CHECK(sp.hsv().hue == 350);
    for (int i = 0; i < 40; ++i) press(w, key::kUp);
    CHECK(sp.hsv().value == 255);
    w.render();
    sp.set_hsv(Hsv{200, 100, 100});
    w.render();                                               // another hue: the square is drawn again
  }
  CHECK(a.live == 0);
}

static void test_color_dialog() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    w.layout();
    desktop::ColorDialog dlg(a);
    Closed2 closed;
    CHECK(dlg.show(mgr, "Pick", 0xFF336699, closed.handler()) && dlg.showing() && mgr.has_modal() && !dlg.show(mgr, "Pick", 0xFF000000, closed.handler()));
    w.layout();
    // It starts at the color it was given, which every part shows.
    CHECK(dlg.title().equals("Pick") && dlg.color() == 0xFF336699 && dlg.preview_color() == 0xFF336699 && dlg.original_color() == 0xFF336699);
    CHECK(dlg.red_box().value() == 0x33 && dlg.green_box().value() == 0x66 && dlg.blue_box().value() == 0x99 && dlg.hex_box().text().equals("#336699"));
    CHECK(red_of(dlg.spectrum().color()) >= 0x30 && red_of(dlg.spectrum().color()) <= 0x36 && blue_of(dlg.spectrum().color()) >= 0x96);

    // Each way of choosing changes the others.
    dlg.red_box().set_value(255);
    CHECK(dlg.color() == 0xFFFF6699 && dlg.hex_box().text().equals("#FF6699") && dlg.preview_color() == 0xFFFF6699 && dlg.original_color() == 0xFF336699);
    CHECK(red_of(dlg.spectrum().color()) >= 0xFD);
    dlg.hex_box().set_text("00ff80");
    CHECK(dlg.color() == 0xFF00FF80 && dlg.red_box().value() == 0 && dlg.green_box().value() == 255 && dlg.blue_box().value() == 128);
    dlg.hex_box().set_text("#12");                       // not a color yet: nothing happens
    CHECK(dlg.color() == 0xFF00FF80);
    dlg.hex_box().set_text("#GG0000");
    CHECK(dlg.color() == 0xFF00FF80);
    const Point sp = dlg.spectrum().window_origin();
    click(w, sp.x + 0, sp.y + 0);                        // the white corner of the square
    CHECK(dlg.color() == 0xFFFFFFFF && dlg.red_box().value() == 255 && dlg.hex_box().text().equals("#FFFFFF"));
    const uint16_t hue = dlg.spectrum().hsv().hue;
    dlg.set_color(0xFF808080);                           // a grey keeps the hue the strip shows
    CHECK(dlg.color() == 0xFF808080 && dlg.spectrum().hsv().hue == hue);
    const Rect2D swatch = dlg.basic_colors().swatch_rect(16);   // red among the basic colors
    const Point bp = dlg.basic_colors().window_origin();
    click(w, bp.x + swatch.x + 3, bp.y + swatch.y + 3);
    CHECK(dlg.color() == 0xFFFF0000 && dlg.green_box().value() == 0 && dlg.hex_box().text().equals("#FF0000"));
    w.render();

    // OK takes the choice; the dialog started from the color it was given.
    dlg.ok_button().click();
    CHECK(!dlg.showing() && dlg.accepted() && dlg.color() == 0xFFFF0000 && closed.count == 1 && !mgr.has_modal());
    // Cancel, Escape and Enter.
    CHECK(dlg.show(mgr, "Pick", 0x00123456, closed.handler()) && dlg.color() == 0xFF123456 && dlg.original_color() == 0xFF123456);   // the alpha is ignored
    dlg.set_color(0xFFABCDEF);
    dlg.cancel_button().click();
    CHECK(!dlg.showing() && !dlg.accepted() && closed.count == 2);
    CHECK(dlg.show(mgr, "Pick", 0xFF000000, closed.handler()));
    w.set_focus(&dlg.hex_box());
    press(w, key::kEscape);
    CHECK(!dlg.showing() && !dlg.accepted() && closed.count == 3);
    CHECK(dlg.show(mgr, "Pick", 0xFF000000, closed.handler()));
    dlg.hex_box().set_text("#0A0B0C");
    w.set_focus(&dlg.hex_box());
    press(w, key::kEnter);
    CHECK(!dlg.showing() && dlg.accepted() && dlg.color() == 0xFF0A0B0C);
  }
  CHECK(a.live == 0);
}

static void test_print_preview() {
  TestAllocator a;
  {
    Screen screen(a, 400, 400);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 400});
    desktop::PrintPreview pv(a);
    pv.set_bounds({10, 10, 220, 300});
    w.add(&pv);
    w.layout();
    // Nothing to show: a blank sheet in the proportions of the paper, centred.
    pv.set_sheet(hardware::PaperSize::A4, false, 42);
    CHECK(pv.page_count() == 0);
    Rect2D sheet = pv.sheet_rect();
    CHECK(sheet.width > 100 && sheet.height > sheet.width && sheet.width <= 204 && std::abs(static_cast<int>(sheet.width * 297 / 210) - static_cast<int>(sheet.height)) <= 2);
    CHECK(sheet.x * 2 + static_cast<int32_t>(sheet.width) == 220 && sheet.y * 2 + static_cast<int32_t>(sheet.height) == 300);
    const Rect2D area = pv.printable_rect();
    CHECK(area.x > sheet.x && area.y > sheet.y && area.width < sheet.width && area.height < sheet.height && area.x - sheet.x == static_cast<int32_t>(42 * sheet.width / 2100));
    w.render();
    CHECK(screen.px(10 + sheet.x + 5, 10 + sheet.y + 5) == 0xFFFFFFFF);          // paper
    pv.set_sheet(hardware::PaperSize::A4, true, 42);                              // landscape: wider than high
    CHECK(pv.sheet_rect().width > pv.sheet_rect().height && pv.sheet_rect().width <= 204);
    pv.set_sheet(hardware::PaperSize::Letter, false, 42);
    CHECK(std::abs(static_cast<int>(pv.sheet_rect().width * 2794 / 2159) - static_cast<int>(pv.sheet_rect().height)) <= 2);
    pv.set_sheet(hardware::PaperSize::A4, false, 42);

    // A text: its pages, the lines that have something on them, and bars where the characters are.
    hardware::TextLayout layout(a);
    const hardware::TextGeometry g = hardware::text_geometry(hardware::PaperSize::A4, false, 42);
    CHECK(layout.layout("XXXXXXXXXX\n\n  XX XX\fsecond\n\nthird page\f", g.columns, g.lines) && layout.page_count() == 2);
    pv.show_text(&layout);
    CHECK(pv.page_count() == 2 && pv.page() == 0 && pv.drawn_lines(0) == 2 && pv.drawn_lines(1) == 2 && pv.drawn_lines(5) == 0);
    w.render();
    const Rect2D a0 = pv.printable_rect();
    const int32_t line_h = static_cast<int32_t>(a0.height / g.lines);
    CHECK(screen.px(10 + a0.x + 1, 10 + a0.y + line_h / 2) == 0xFF303030);       // the first line is a bar from the left margin
    CHECK(screen.px(10 + a0.x + static_cast<int32_t>(a0.width) - 3, 10 + a0.y + line_h / 2) == 0xFFFFFFFF);   // not all the way across
    CHECK(screen.px(10 + a0.x + 1, 10 + a0.y + line_h * 3 / 2 + line_h / 2) == 0xFFFFFFFF);   // the empty second line has none
    pv.set_page(1);
    CHECK(pv.page() == 1);
    w.render();
    CHECK(screen.px(10 + a0.x + 1, 10 + a0.y + line_h / 2) == 0xFF303030);       // page two starts with "second": a bar, shorter than the first page's
    CHECK(screen.px(10 + a0.x + static_cast<int32_t>(a0.width) * 9 / 10, 10 + a0.y + line_h / 2) == 0xFFFFFFFF);
    pv.set_page(9);
    CHECK(pv.page() == 1);                                                         // clamped to the pages there are
    pv.show_text(nullptr);
    CHECK(pv.page_count() == 0 && pv.page() == 0);

    // A picture: placed and halftoned like the print; black fills its part of the page.
    std::vector<uint32_t> black(40 * 20, 0xFF000000);
    graphics::Surface picture;
    picture.pixels = ArrayView<uint32_t>(black.data(), black.size());
    picture.width = 40;
    picture.height = 20;
    picture.pitch = 40;
    pv.show_picture(&picture, hardware::Fit::Contain, hardware::Halftone::Threshold);
    CHECK(pv.page_count() == 1 && pv.page() == 0);
    w.render();
    const Rect2D ar = pv.printable_rect();
    const int32_t cx = 10 + ar.x + static_cast<int32_t>(ar.width) / 2, cy = 10 + ar.y + static_cast<int32_t>(ar.height) / 2;
    CHECK(screen.px(cx, cy) == 0xFF202020);                                        // the middle of the picture
    CHECK(screen.px(cx, 10 + ar.y + 2) == 0xFFFFFFFF);                              // contained: the page above and below it stays white
    pv.show_picture(&picture, hardware::Fit::Stretch, hardware::Halftone::Threshold);
    w.render();
    CHECK(screen.px(cx, 10 + ar.y + 2) == 0xFF202020);                              // stretched: it fills the page
    pv.show_picture(&picture, hardware::Fit::Contain, hardware::Halftone::ErrorDiffusion);
    pv.set_bounds({10, 10, 120, 160});                                              // another size: drawn again
    w.layout();
    w.render();
    pv.show_nothing();
    CHECK(pv.page_count() == 0);
    w.render();
  }
  CHECK(a.live == 0);
}

struct FakePrintService final : desktop::IPrintService {
  struct Printer {
    const char* name;
    bool color, duplex, present;
    uint16_t papers, max_dpi;
    uint8_t margin = 42;
  };
  Printer printers[3] = {{"Office laser", false, true, true, 0x03, 1200}, {"Color jet", true, false, true, 0x01, 600}, {"Gone", false, false, false, 0x03, 600}};
  uint32_t count = 3;
  uint32_t last_printer = 99;
  std::string last_text, last_name;
  uint32_t picture_w = 0, picture_h = 0;
  desktop::PrintOptions last_options;
  int jobs = 0;
  const char* fail_with = nullptr;
  uint32_t printer_count() override { return count; }
  bool printer(uint32_t i, desktop::PrinterListing* out) override {
    if (i >= count) return false;
    *out = desktop::PrinterListing();
    strncpy(out->name, printers[i].name, sizeof out->name - 1);
    out->color = printers[i].color;
    out->duplex = printers[i].duplex;
    out->present = printers[i].present;
    out->paper_sizes = printers[i].papers;
    out->max_dpi = printers[i].max_dpi;
    out->unprintable_mm10 = printers[i].margin;
    out->pages_per_minute = 20;
    return true;
  }
  uint32_t default_printer() override { return 0; }
  bool print_text(uint32_t p, StringView text, StringView name, const desktop::PrintOptions& o, String* error) override {
    if (fail_with) { error->assign(fail_with); return false; }
    ++jobs;
    last_printer = p;
    last_text.assign(text.data(), text.size());
    last_name.assign(name.data(), name.size());
    last_options = o;
    picture_w = picture_h = 0;
    return true;
  }
  bool print_picture(uint32_t p, const graphics::Surface& pic, StringView name, const desktop::PrintOptions& o, String* error) override {
    if (fail_with) { error->assign(fail_with); return false; }
    ++jobs;
    last_printer = p;
    last_name.assign(name.data(), name.size());
    last_options = o;
    last_text.clear();
    picture_w = pic.width;
    picture_h = pic.height;
    return true;
  }
  // (the pages are asked for as a printer would: every one in the range, in order)
  uint32_t pages_printed = 0;
  bool print_pages(uint32_t p, desktop::IPrintPages& pages, StringView name, const desktop::PrintOptions& o, String* error) override {
    if (fail_with) { error->assign(fail_with); return false; }
    ++jobs;
    last_printer = p;
    last_name.assign(name.data(), name.size());
    last_options = o;
    last_text.clear();
    pages_printed = 0;
    const uint32_t count = pages.page_count();
    for (uint32_t i = o.first_page ? o.first_page - 1 : 0; i < count && (o.last_page == 0 || i < o.last_page); ++i) {
      const graphics::Surface picture = pages.page(i);
      if (!picture.valid()) { error->assign("page"); return false; }
      picture_w = picture.width;
      picture_h = picture.height;
      ++pages_printed;
    }
    return true;
  }
  uint64_t xps_bytes = 0;
  bool print_xps(uint32_t p, ConstByteView document, StringView name, const desktop::PrintOptions& o, String* error) override {
    if (fail_with) { error->assign(fail_with); return false; }
    ++jobs;
    last_printer = p;
    last_name.assign(name.data(), name.size());
    last_options = o;
    last_text.clear();
    xps_bytes = document.size();
    return true;
  }
};

static void test_print_dialog() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    w.layout();
    desktop::PrintDialog dlg(a);
    using Kind = desktop::PrintDialog::Kind;
    Closed2 closed;
    FakePrintService service;

    // Without a service there are no printers, and nothing can be printed.
    CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()) && dlg.status_label().text().equals("No printer was found. Connect one, then open this dialog again.") && !dlg.print_button().enabled());
    dlg.print_button().click();
    CHECK(dlg.showing());
    dlg.cancel_button().click();
    CHECK(!dlg.showing() && !dlg.accepted() && closed.count == 1);
    dlg.set_print_service(&service);

    // The dialog lists the printers and shows the first (the default) with what it can do.
    CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()) && !dlg.show(mgr, Kind::Text, "Print", closed.handler()));
    w.layout();
    CHECK(dlg.printer_box().item_count() == 3 && dlg.printer_box().item(1).equals("Color jet") && dlg.printer_box().selected_index() == 0);
    CHECK(dlg.status_label().text().equals("Ready - black and white, both sides of the paper, up to 1200 dpi, 20 pages a minute") && dlg.print_button().enabled());
    CHECK(dlg.paper_box().item_count() == 2 && dlg.paper_box().selected_text().equals("A4") && dlg.paper_box().item(1).equals("Letter"));
    CHECK(dlg.quality_box().item_count() == 3 && dlg.quality_box().selected_text().equals("Normal (600 dpi)"));
    CHECK(dlg.copies_box().value() == 1 && dlg.portrait_button().checked() && !dlg.landscape_button().checked() && !dlg.toner_box().checked());
    CHECK(!dlg.picture_box().parent()->visible() && !dlg.stretch_box().parent()->visible());       // picture options are for pictures
    // Another printer offers other things.
    dlg.printer_box().set_selected_index(1);
    CHECK(dlg.status_label().text().first(5).equals("Ready") && dlg.status_label().text().find("color") != StringView::npos);
    CHECK(dlg.paper_box().item_count() == 1 && dlg.quality_box().item_count() == 2 && dlg.quality_box().selected_text().equals("Normal (600 dpi)"));
    dlg.printer_box().set_selected_index(2);              // one that is not there cannot be printed on
    CHECK(dlg.status_label().text().first(13).equals("Not connected") && !dlg.print_button().enabled());
    dlg.printer_box().set_selected_index(0);
    CHECK(dlg.print_button().enabled());

    // Choices come back as options.
    dlg.paper_box().set_selected_index(1);
    dlg.landscape_button().set_checked(true);
    dlg.quality_box().set_selected_index(2);
    dlg.copies_box().set_value(3);
    dlg.toner_box().set_checked(true);
    w.render();
    dlg.print_button().click();
    CHECK(!dlg.showing() && dlg.accepted() && closed.count == 2 && dlg.printer_index() == 0 && dlg.kind() == Kind::Text);
    CHECK(dlg.options().paper == hardware::PaperSize::Letter && dlg.options().landscape && dlg.options().dpi == 1200 && dlg.options().copies == 3 && dlg.options().toner_save);

    // A picture has more to choose; Enter prints, Escape cancels, and a typed copy count is taken.
    CHECK(dlg.show(mgr, Kind::Picture, "Print Picture", closed.handler()) && dlg.title().equals("Print Picture"));
    w.layout();
    CHECK(dlg.picture_box().parent()->visible() && dlg.stretch_box().parent()->visible() && dlg.copies_box().value() == 1 && !dlg.landscape_button().checked() && !dlg.toner_box().checked());
    dlg.printer_box().set_selected_index(1);
    dlg.picture_box().set_selected_index(1);
    dlg.stretch_box().set_checked(true);
    w.set_focus(&dlg.copies_box().edit_box());
    press(w, key::kA, modifier::kLeftControl);
    type_char(w, '7');
    press(w, key::kEnter);
    CHECK(!dlg.showing() && dlg.accepted() && dlg.printer_index() == 1 && dlg.options().copies == 7 && dlg.options().halftone == hardware::Halftone::Threshold &&
          dlg.options().fit == hardware::Fit::Stretch && dlg.options().dpi == 600);
    CHECK(dlg.show(mgr, Kind::Picture, "Print", closed.handler()));
    dlg.picture_box().set_selected_index(2);
    dlg.print_button().click();
    CHECK(dlg.options().halftone == hardware::Halftone::Ordered && dlg.options().fit == hardware::Fit::Contain);
    CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()));
    w.set_focus(&dlg.printer_box());
    press(w, key::kEscape);
    CHECK(!dlg.showing() && !dlg.accepted());

    // A text with pages: the dialog counts them, shows them one at a time, and asks which to print.
    {
      String long_text(a);
      for (int i = 0; i < 150; ++i) {
        long_text.append("line ");
        long_text.append_uint(static_cast<uint64_t>(i));
        long_text.append("\n");
      }
      dlg.set_text(long_text.view());
      CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()));
      w.layout();
      CHECK(dlg.page_count() == 3 && dlg.preview().page_count() == 3 && dlg.page_label().text().equals("Page 1 of 3"));   // 68 lines of A4 to a page
      CHECK(dlg.all_pages_button().parent()->visible() && dlg.all_pages_button().checked() && !dlg.from_page_box().enabled() && !dlg.to_page_box().enabled());
      CHECK(dlg.from_page_box().maximum() == 3 && dlg.to_page_box().maximum() == 3 && dlg.to_page_box().value() == 3);
      CHECK(!dlg.previous_page_button().enabled() && dlg.next_page_button().enabled() && dlg.preview().drawn_lines(0) == 68);
      dlg.next_page_button().click();
      CHECK(dlg.preview().page() == 1 && dlg.page_label().text().equals("Page 2 of 3") && dlg.previous_page_button().enabled());
      dlg.next_page_button().click();
      CHECK(dlg.page_label().text().equals("Page 3 of 3") && !dlg.next_page_button().enabled() && dlg.preview().drawn_lines(2) == 150 - 136);
      dlg.next_page_button().click();                          // at the end already
      CHECK(dlg.preview().page() == 2);
      dlg.previous_page_button().click();
      CHECK(dlg.preview().page() == 1);
      w.render();

      // Paper and orientation change the pages: sideways pages hold fewer lines, so there are more of them.
      dlg.landscape_button().set_checked(true);
      CHECK(dlg.page_count() == 4 && dlg.to_page_box().maximum() == 4 && dlg.to_page_box().value() == 4 && dlg.preview().sheet_rect().width > dlg.preview().sheet_rect().height);
      CHECK(dlg.preview().page() == 1 || dlg.preview().page() < 4);
      dlg.portrait_button().set_checked(true);
      CHECK(dlg.page_count() == 3);
      dlg.paper_box().set_selected_index(1);                  // Letter: 11 inches tall
      CHECK(dlg.page_count() == 3 && std::abs(static_cast<int>(dlg.preview().sheet_rect().height * 2159) - static_cast<int>(dlg.preview().sheet_rect().width * 2794)) < 3 * 2794);

      // Choosing "From": the boxes wake up, keep in order, and the preview goes to the first page of the range.
      dlg.page_range_button().set_checked(true);
      CHECK(dlg.from_page_box().enabled() && dlg.to_page_box().enabled() && !dlg.all_pages_button().checked());
      dlg.from_page_box().set_value(2);
      CHECK(dlg.to_page_box().value() == 3 && dlg.preview().page() == 1);
      dlg.to_page_box().set_value(1);                         // a last page before the first pulls the first back
      CHECK(dlg.from_page_box().value() == 1 && dlg.to_page_box().value() == 1);
      dlg.from_page_box().set_value(2);
      dlg.to_page_box().set_value(2);
      dlg.print_button().click();
      CHECK(!dlg.showing() && dlg.accepted() && dlg.options().first_page == 2 && dlg.options().last_page == 2 && dlg.options().paper == hardware::PaperSize::Letter);

      // "All" prints everything, whatever the boxes say.
      CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()));
      CHECK(dlg.all_pages_button().checked() && dlg.preview().page() == 0 && dlg.paper_box().selected_text().equals("A4"));
      dlg.page_range_button().set_checked(true);
      dlg.from_page_box().set_value(3);
      dlg.all_pages_button().set_checked(true);
      dlg.print_button().click();
      CHECK(dlg.options().first_page == 1 && dlg.options().last_page == 0);

      // The other printer's margins change the layout too (a bigger margin leaves fewer lines).
      String longer(a);
      for (int i = 0; i < 200; ++i) longer.append("x\n");
      dlg.set_text(longer.view());
      service.printers[1].margin = 200;
      CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()));
      const uint32_t pages_before = dlg.page_count();
      CHECK(pages_before == 3);
      dlg.printer_box().set_selected_index(1);
      CHECK(dlg.page_count() > pages_before);
      dlg.cancel_button().click();
      service.printers[1].margin = 42;

      // Short text: one page, and the page buttons are off. Nothing to print: nothing to preview.
      dlg.set_text("hello\n");
      CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()) && dlg.page_count() == 1 && dlg.page_label().text().equals("Page 1 of 1") &&
            !dlg.previous_page_button().enabled() && !dlg.next_page_button().enabled());
      dlg.cancel_button().click();
      dlg.set_text(StringView());
      CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()) && dlg.page_count() == 0 && dlg.page_label().text().equals("Nothing to preview"));
      dlg.cancel_button().click();

      // A picture is one page: its row of page choices goes, the preview shows the picture, and its options follow the dialog.
      std::vector<uint32_t> px(30 * 30, 0xFF000000);
      graphics::Surface picture;
      picture.pixels = ArrayView<uint32_t>(px.data(), px.size());
      picture.width = picture.height = picture.pitch = 30;
      dlg.set_picture(&picture);
      CHECK(dlg.show(mgr, Kind::Picture, "Print Picture", closed.handler()) && dlg.page_count() == 1 && dlg.page_label().text().equals("The page"));
      w.layout();
      CHECK(!dlg.all_pages_button().parent()->visible() && !dlg.next_page_button().enabled());
      dlg.stretch_box().set_checked(true);
      dlg.picture_box().set_selected_index(2);
      dlg.landscape_button().set_checked(true);
      w.render();
      dlg.print_button().click();
      CHECK(dlg.options().first_page == 1 && dlg.options().last_page == 0 && dlg.options().landscape && dlg.options().fit == hardware::Fit::Stretch);
    }

    // All printers gone.
    service.count = 0;
    CHECK(dlg.show(mgr, Kind::Text, "Print", closed.handler()) && dlg.printer_box().item_count() == 0 && !dlg.print_button().enabled());
    dlg.cancel_button().click();
    CHECK(!mgr.has_modal());
  }
  CHECK(a.live == 0);
}

// The word processor: typing and formatting from the keyboard, the menus and the format bar; finding and replacing; spelling and grammar with the
// system's proofing service; Rich Text files; printing every page.
static void test_word_processor() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    kernel::Clipboard cb(a);
    Screen screen(a, 1000, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {1000, 700});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    desktop::PrintDialog print(a);
    desktop::ColorDialog colors(a);
    FakePrintService service;
    print.set_print_service(&service);
    proofing::ProofingService proofing_service(a);
    CHECK(proofing_service.start() == proofing::Status::Ok);
    proofing::set_service(&proofing_service);
    namespace wp = wordprocessor;
    using gui::ToolGlyph;
    {
      desktop::WordProcessor writer(a);
      writer.set_notices(&notices);
      CHECK(mgr.add_window(&writer));
      w.layout();
      w.render();
      MenuBar& bar = writer.menu_bar();
      DocumentView& view = writer.view();
      auto text_of = [&](uint32_t paragraph) { return std::string(view.document().paragraph(paragraph).text().data(), view.document().paragraph(paragraph).text().size()); };
      auto label = [](Label& l) { return std::string(l.text().data(), l.text().size()); };
      auto enabled = [&](const char* menu, const char* item) { const MenuItem* i = bar.find_item(menu, item); return i && i->enabled(); };
      auto checked = [&](const char* menu, const char* item) { const MenuItem* i = bar.find_item(menu, item); return i && i->checked(); };
      auto refresh_menus = [&] { bar.open_menu(0); w.close_popup(); };

      // Nothing to open, save or print with yet: those items are disabled, as are the ones that need a selection or something to undo.
      refresh_menus();
      CHECK(!enabled("File", "Open...") && !enabled("File", "Save As...") && !enabled("File", "Print...") && !enabled("Edit", "Undo") && !enabled("Edit", "Cut") &&
            !enabled("Edit", "Find Next") && !enabled("Format", "Text Color...") && enabled("Tools", "Check Spelling") && checked("Tools", "Check Spelling") && checked("Tools", "Check Grammar"));
      CHECK(!enabled("File", "Export as PDF..."));   // (as Save As: no disk and no dialog yet)
      writer.set_file_system(&fs);
      writer.set_file_dialog(&dlg);
      writer.set_print_dialog(&print);
      writer.set_color_dialog(&colors);
      CHECK(view.document().paragraph_count() == 1 && label(writer.page_label()) == "Page 1 of 1" && label(writer.zoom_label()) == "100%");

      // Typing, and the keys every editor has.
      w.set_focus(&view);
      for (const char* c = "Hello world"; *c; ++c) type_char(w, *c);
      CHECK(text_of(0) == "Hello world" && view.modified() && label(writer.words_label()) == "2 words");
      press(w, key::kA, modifier::kLeftControl);   // Ctrl+A
      CHECK(view.has_selection());
      press(w, key::kA + 1, modifier::kLeftControl);   // Ctrl+B
      uint32_t same = 0;
      CHECK(view.text_style(&same).bold() && (same & wp::text_mask::kBold) && writer.tool(ToolGlyph::Bold).checked());
      refresh_menus();
      CHECK(checked("Format", "Bold") && enabled("Edit", "Undo") && enabled("Edit", "Cut"));
      press(w, key::kA + 25, modifier::kLeftControl);   // Ctrl+Z
      CHECK(!view.text_style().bold() && !writer.tool(ToolGlyph::Bold).checked() && text_of(0) == "Hello world");
      press(w, key::kA + 24, modifier::kLeftControl);   // Ctrl+Y
      CHECK(view.text_style().bold());
      // A button of the format bar does what the menu item does, and gives the keyboard back to the document.
      click_center(w, writer.tool(ToolGlyph::Italic));
      CHECK(view.text_style().italic() && writer.tool(ToolGlyph::Italic).checked() && view.focused());
      // The picture of a button does not say what it does: the status bar does, while the pointer is over it. The keyboard reaches the bar too.
      {
        const Point p = center(writer.tool(ToolGlyph::Justify));
        w.mouse_move(p.x, p.y);
        CHECK(label(writer.status_label()) == "Justify (Ctrl+J)");
        const Point away = center(view);
        w.mouse_move(away.x, away.y);
        CHECK(label(writer.status_label()).empty());
        CHECK(bar.find_item("Format", "Serif Font") && bar.find_item("Paragraph", "Justify") && bar.find_item("Paragraph", "Bulleted List") && bar.find_item("Format", "Larger Text"));
        press(w, 0x30, modifier::kLeftControl);   // Ctrl+]
        CHECK(view.text_style().size == 24);
        press(w, 0x2F, modifier::kLeftControl);   // Ctrl+[
        CHECK(view.text_style().size == 22);
      }
      // Paragraphs: Enter starts one, Ctrl+E centres it, the list button makes it a list item.
      press(w, 0x4D);
      press(w, key::kEnter);
      CHECK(view.document().paragraph_count() == 2 && view.caret().paragraph == 1 && !view.has_selection());
      press(w, key::kA + 4, modifier::kLeftControl);   // Ctrl+E
      CHECK(view.paragraph_style().alignment == wp::Alignment::Center && writer.tool(ToolGlyph::AlignCenter).checked() && !writer.tool(ToolGlyph::AlignLeft).checked());
      CHECK(view.document().paragraph(0).style().alignment == wp::Alignment::Left);
      click_center(w, writer.tool(ToolGlyph::Bullets));
      CHECK(view.paragraph_style().list == wp::ListKind::Bullet && writer.tool(ToolGlyph::Bullets).checked());
      click_center(w, writer.tool(ToolGlyph::Bullets));
      CHECK(view.paragraph_style().list == wp::ListKind::None);
      // The size box sets the size of what is typed next, and shows the size at the caret.
      writer.size_box().set_selected_index(8);   // 20 points
      type_char(w, 'x');
      CHECK(view.document().paragraph(1).style_at(0).size == 40 && writer.size_box().selected_index() == 8);
      press(w, key::kUp);
      CHECK(writer.size_box().selected_index() == 3);   // 11 points, the size of the first paragraph
      writer.font_box().set_selected_index(1);
      CHECK(view.text_style().family == wp::FontFamily::Serif);
      w.render();

      // Find and Replace: Ctrl+F shows the bar with the keyboard in it, Enter finds, Esc puts the bar away.
      CHECK(!writer.find_bar().visible());
      press(w, key::kA + 5, modifier::kLeftControl);
      CHECK(writer.find_bar().visible() && writer.find_box().focused() && !writer.find_next_button().enabled() && !writer.replace_all_button().enabled());
      for (const char* c = "world"; *c; ++c) type_char(w, *c);
      CHECK(writer.find_next_button().enabled());
      press(w, key::kEnter);
      String found(a);
      CHECK(view.has_selection() && view.document().text_of(view.selection(), &found) && found.view().equals("world"));
      writer.replace_box().set_text("there");
      writer.replace_all_button().click();
      CHECK(text_of(0) == "Hello there" && label(writer.status_label()) == "Replaced 1 occurrence. Undo puts it back.");
      writer.find_next_button().click();
      CHECK(label(writer.status_label()) == "\"world\" was not found.");
      press(w, key::kEscape);
      CHECK(!writer.find_bar().visible() && view.focused());
      press(w, key::kA + 25, modifier::kLeftControl);
      CHECK(text_of(0) == "Hello world");

      // A page break starts the next page; the status bar follows the caret.
      press(w, 0x4D, modifier::kLeftControl);   // Ctrl+End
      press(w, key::kEnter, modifier::kLeftControl);
      CHECK(view.page_count() == 2 && label(writer.page_label()) == "Page 2 of 2");
      press(w, 0x2E, modifier::kLeftControl);   // Ctrl+=
      CHECK(view.zoom() == 125 && label(writer.zoom_label()) == "125%");
      press(w, 0x27, modifier::kLeftControl);   // Ctrl+0
      CHECK(view.zoom() == 100);
      w.render();

      // Print: every page goes to the printer, at twice the screen's resolution.
      CHECK(choose(w, bar, "File", "Print...") && print.showing());
      print.print_button().click();
      CHECK(!print.showing() && service.jobs == 1 && service.pages_printed == 2 && service.picture_w == view.page_size(desktop::WordProcessor::kPrintZoom).width);
      CHECK(label(writer.status_label()) == "Sent to the printer.");

      // Save asks for a name the first time, and a new document is a Word document.
      press(w, key::kA + 18, modifier::kLeftControl);   // Ctrl+S
      CHECK(dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.name_box().text().substr(dlg.name_box().text().size() - 5).equals(".docx"));
      dlg.name_box().set_text("letter.docx");
      dlg.ok_button().click();
      CHECK(!dlg.showing() && writer.title().equals("letter.docx - Word Processor") && !view.modified() && label(writer.status_label()) == "Saved \"letter.docx\".");
      String path(a);
      path.assign(writer.path());
      auto file_starts_with = [&](StringView file_path, StringView magic) {
        UniquePointer<filesystem::IFile> file;
        uint8_t head[16] = {};
        uint64_t got = 0;
        return magic.size() <= sizeof(head) && fs.open_file(file_path, filesystem::OpenMode::Read, &file) == filesystem::Status::Ok &&
               file->read(0, ArrayView<uint8_t>(head, magic.size()), &got) == filesystem::Status::Ok && got == magic.size() && memcmp(head, magic.data(), magic.size()) == 0;
      };
      CHECK(file_starts_with(path.view(), StringView("PK\x03\x04", 4)) && writer.format() == wp::FileFormat::Docx);
      // File > Export as PDF: the Save dialog for a PDF document, starting with the document's name; the PDF is written, and the document
      // keeps its own file, name, format and saved state.
      {
        refresh_menus();
        CHECK(enabled("File", "Export as PDF..."));
        const std::string title_before(writer.title().data(), writer.title().size());
        CHECK(choose(w, bar, "File", "Export as PDF...") && dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.name_box().text().equals("letter.pdf"));
        dlg.ok_button().click();
        CHECK(!dlg.showing() && label(writer.status_label()) == "Exported \"letter.pdf\".");
        String pdf_path(a);   // (".../letter.docx" -> ".../letter.pdf")
        CHECK(pdf_path.assign(path.view().first(path.size() - 5)) && pdf_path.append(".pdf"));
        CHECK(file_starts_with(pdf_path.view(), "%PDF-1.7"));
        CHECK(writer.path().equals(path.view()) && writer.title().equals(StringView(title_before.data(), title_before.size())) && writer.format() == wp::FileFormat::Docx &&
              !view.modified());
        // A changed document stays changed; Ctrl+Shift+E is the shortcut, and the dialog asks before replacing the file.
        w.set_focus(&view);
        type_char(w, '!');
        CHECK(view.modified());
        press(w, key::kA + 4, modifier::kLeftControl | modifier::kLeftShift);   // Ctrl+Shift+E
        CHECK(dlg.showing() && dlg.name_box().text().equals("letter.pdf"));
        dlg.ok_button().click();
        CHECK(dlg.replace_dialog().showing());
        dlg.replace_dialog().accept_button().click();   // Replace
        CHECK(!dlg.showing() && label(writer.status_label()) == "Exported \"letter.pdf\".");
        CHECK(writer.path().equals(path.view()) && writer.format() == wp::FileFormat::Docx && view.modified());
        view.undo();
        CHECK(!view.modified() && text_of(0) == "Hello world");
        // The desktop does not give PDF files to the word processor.
        CHECK(!desktop::WordProcessor::is_document_name("/letter.pdf"));
      }
      auto letter_is_back = [&] {
        return text_of(0) == "Hello world" && view.document().paragraph(0).style_at(0).bold() && view.document().paragraph(0).style_at(0).italic() &&
               view.document().paragraph_count() == 3 && view.document().paragraph(1).style().alignment == wp::Alignment::Center &&
               view.document().paragraph(1).style_at(0).size == 40 && view.document().paragraph(2).style().page_break_before && view.page_count() == 2 && !view.modified();
      };
      // A new document, then the file again: the text and its formatting are back.
      CHECK(writer.new_document() && view.document().byte_count() == 0 && view.document().paragraph_count() == 1 && !view.can_undo());
      CHECK(writer.open_file(path.view()) && letter_is_back());
      // Every format that keeps formatting gives the letter back; the name's extension says which one is written.
      struct Kept {
        const char* path;
        wp::FileFormat format;
        StringView magic;
      };
      const Kept kept[] = {
          {"/letter.doc", wp::FileFormat::Doc, StringView("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)},
          {"/letter.dot", wp::FileFormat::Dot, StringView("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)},
          {"/letter.odt", wp::FileFormat::Odt, StringView("PK\x03\x04", 4)},
          {"/letter.ott", wp::FileFormat::Ott, StringView("PK\x03\x04", 4)},
          {"/letter.wps", wp::FileFormat::Wps, StringView("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)},
          {"/letter.fodt", wp::FileFormat::Fodt, StringView("<?xml", 5)},
          {"/letter.dotx", wp::FileFormat::Dotx, StringView("PK\x03\x04", 4)},
          {"/letter.docm", wp::FileFormat::Docm, StringView("PK\x03\x04", 4)},
          {"/letter.rtf", wp::FileFormat::Rtf, StringView("{\\rtf1", 6)},
          {"/letter.html", wp::FileFormat::Html, StringView("<!DOCTYPE", 9)},
      };
      for (const Kept& k : kept) {
        const bool opened = writer.open_file(path.view()), saved = opened && writer.save_file(k.path);
        CHECK(opened && saved && writer.format() == k.format && file_starts_with(k.path, k.magic));
        if (!saved || writer.format() != k.format) printf("  (%s: opened %d, saved %d, format %d, status \"%s\")\n", k.path, opened, saved, static_cast<int>(writer.format()), std::string(label(writer.status_label())).c_str());
        CHECK(writer.new_document() && writer.open_file(k.path) && writer.format() == k.format && letter_is_back());
        if (!letter_is_back()) printf("  (the letter did not come back from %s)\n", k.path);
      }
      // Markdown keeps the text and its emphasis, and says what it lost.
      CHECK(writer.open_file(path.view()) && writer.save_file("/letter.md") && writer.format() == wp::FileFormat::Markdown);
      CHECK(label(writer.status_label()) == "Saved \"letter.md\" as Markdown: its fonts, sizes, colours, alignment and spacing are not in the file.");
      CHECK(writer.new_document() && writer.open_file("/letter.md") && text_of(0) == "Hello world" && view.document().paragraph(0).style_at(0).bold() &&
            view.document().paragraph(0).style_at(0).italic());
      // The content says what a file is, whatever its name: Rich Text called .doc (as some programs save it) opens as Rich Text.
      make_file(fs, "/disguised.doc", "{\\rtf1\\ansi{\\b bold}\\par}");
      CHECK(writer.open_file("/disguised.doc") && writer.format() == wp::FileFormat::Rtf && text_of(0) == "bold" && view.document().paragraph(0).style_at(0).bold());
      // A damaged Word document is refused with a notice, not shown as text.
      make_file(fs, "/damaged.docx", "PK\x03\x04 not really a zip archive");
      CHECK(!writer.open_file("/damaged.docx") && notices.showing());
      press(w, key::kEnter);
      CHECK(!notices.showing());
      CHECK(writer.open_file(path.view()) && letter_is_back());
      // A name that ends in .txt gets the text alone, and the status bar says so.
      CHECK(writer.save_file("/plain.txt") && label(writer.status_label()) == "Saved \"plain.txt\" as plain text: its formatting is not in the file.");
      // A file that is not Rich Text opens as text; a damaged Rich Text file opens with what could be read.
      make_file(fs, "/notes.txt", "one\ntwo\n");
      CHECK(writer.open_file("/notes.txt") && view.document().paragraph_count() >= 2 && text_of(0) == "one" && text_of(1) == "two");
      make_file(fs, "/broken.rtf", "{\\rtf1\\ansi{\\b bold");
      CHECK(writer.open_file("/broken.rtf") && text_of(0) == "bold" && view.document().paragraph(0).style_at(0).bold());
      CHECK(!writer.open_file("/missing.rtf") && notices.showing());
      press(w, key::kEnter);
      CHECK(!notices.showing());

      // Spelling and grammar: what is wrong is underlined once the word is finished, and the context menu corrects it.
      CHECK(writer.new_document());
      w.set_focus(&view);
      for (const char* c = "Teh"; *c; ++c) type_char(w, *c);
      for (const char* c = " cat sat."; *c; ++c) type_char(w, *c);
      w.render();
      CHECK(view.issue_count(0) == 1);
      view.select({{0, 1}, {0, 1}});
      const Point origin = view.window_origin();
      const Rect2D caret = view.caret_rect();
      right_click(w, origin.x + caret.x + 1, origin.y + caret.y + static_cast<int32_t>(caret.height) / 2);
      Menu& context = view.context_menu_for_test().menu();
      CHECK(w.popup() && context.item_count() > 4 && context.item(0)->text.view().equals("The"));
      CHECK(menu_index(context, "Add to Dictionary") > 0 && menu_index(context, "Ignore All") > 0 && menu_index(context, "Cut") > 0);
      CHECK(click_popup_item(w, &context, "The") && text_of(0) == "The cat sat." && view.issue_count(0) == 0);
      press(w, key::kA + 25, modifier::kLeftControl);
      CHECK(text_of(0) == "Teh cat sat." && view.issue_count(0) == 1);
      // The Menu key opens the same menu at the caret, so no mouse is needed.
      view.select({{0, 2}, {0, 2}});
      press(w, 0x65);
      CHECK(w.popup() && view.context_menu_for_test().menu().item(0)->text.view().equals("The"));
      CHECK(click_popup_item(w, &view.context_menu_for_test().menu(), "Ignore All") && view.issue_count(0) == 0 && text_of(0) == "Teh cat sat.");
      // Grammar: a doubled word.
      press(w, 0x4D, modifier::kLeftControl);
      for (const char* c = " I saw the the dog. "; *c; ++c) type_char(w, *c);
      CHECK(view.issue_count(0) >= 1);
      CHECK(choose(w, bar, "Tools", "Check Grammar") && !view.checks_grammar() && view.issue_count(0) == 0);
      CHECK(choose(w, bar, "Tools", "Check Grammar") && view.checks_grammar() && view.issue_count(0) >= 1);
      CHECK(choose(w, bar, "Tools", "Check Spelling") && !view.checks_spelling());
      refresh_menus();
      CHECK(!checked("Tools", "Check Spelling") && checked("Tools", "Check Grammar"));
      // Word Count tells; closing with changes asks first.
      CHECK(choose(w, bar, "Tools", "Word Count") && notices.showing());
      press(w, key::kEnter);
      CHECK(!notices.showing());
      w.set_focus(&view);
      // Cut and paste keep the formatting inside the application.
      press(w, key::kA, modifier::kLeftControl);
      press(w, key::kA + 20, modifier::kLeftControl);   // Ctrl+U
      press(w, key::kA + 23, modifier::kLeftControl);   // Ctrl+X
      CHECK(view.document().byte_count() == 0 && view.can_paste());
      press(w, key::kA + 21, modifier::kLeftControl);   // Ctrl+V
      CHECK(text_of(0) == "Teh cat sat. I saw the the dog. " && view.document().paragraph(0).style_at(0).underline());
      w.render();
      mgr.remove_window(&writer);
    }
    proofing::set_service(nullptr);
  }
  CHECK(a.live == 0);
}

// Presenter (docs/Presenter.md): the slide view, the list of slides and the slide show (gui::SlideView, gui::SlideList, gui::SlideShowView),
// and the application around them - menus, tool bar, notes, colours, printing, .pptx files.
// --- Video Editor --------------------------------------------------------------------------------------------------------------------

static void ve_put_bytes(filesystem::IFileSystem& fs, const char* path, ConstByteView bytes) {
  UniquePointer<filesystem::IFile> file;
  uint64_t written = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
  CHECK(file && file->write(0, bytes, &written) == filesystem::Status::Ok && written == bytes.size());
}

static bool read_all(filesystem::IFileSystem& fs, const char* path, ByteBuffer* out) {
  UniquePointer<filesystem::IFile> file;
  if (fs.open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok) return false;
  uint64_t got = 0;
  const uint64_t size = file->size();
  return out->append_unwritten(size) && file->read(0, out->writable_view(), &got) == filesystem::Status::Ok && got == size;
}

static void test_video_editor() {
  TestAllocator a;
  {
    FakeDevice dev;
    audio::AudioMixer mixer(dev, a);
    CHECK(mixer.initialize());
    NoPci pci;
    hardware::SystemVideoCodecs codecs(pci, a);
    codecs.initialize();
    FixedClock clock;
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/Desktop") == filesystem::Status::Ok && fs.create_directory("/Desktop/Video") == filesystem::Status::Ok);
    // A 30-frame video, 64 x 48 at 25 frames a second (each frame a flat colour), and two seconds of sound.
    {
      media::Image clip(a);
      CHECK(clip.create(64, 48, 30));
      for (uint32_t f = 0; f < 30; ++f) {
        for (uint32_t& p : clip.frame(f)) p = 0xFF000000u | (20 + 8 * f) << 16 | 64 << 8 | 32;
        clip.set_delay_ms(f, 40);
      }
      ByteBuffer y4m(a);
      CHECK(media::encode_y4m(clip, &y4m));
      ve_put_bytes(fs, "/Desktop/Video/clip.y4m", y4m.view());
      media::AudioData sound(a);
      audio::StreamFormat f;
      f.sample_rate = 48000;
      f.channels = 2;
      CHECK(sound.create(f, 96000));
      for (int16_t& v : sound.samples()) v = 3000;
      ByteBuffer wav(a);
      CHECK(media::encode_wav(sound, &wav));
      ve_put_bytes(fs, "/Desktop/Video/tone.wav", wav.view());
      ve_put_bytes(fs, "/Desktop/Video/junk.mp4", ConstByteView(reinterpret_cast<const uint8_t*>("not a video at all"), 18));
    }
    Screen screen(a, 1280, 800);
    Theme theme;
    Window w(a, screen.renderer, theme, {1280, 800});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    desktop::ColorDialog colors(a);
    uint64_t now = 1000000;
    namespace ve = videoedit;
    using gui::ToolGlyph;
    {
      desktop::VideoEditor app(a);
      app.set_notices(&notices);
      app.set_clock(&now);
      CHECK(mgr.add_window(&app));
      w.layout();
      w.render();
      MenuBar& bar = app.menu_bar();
      TimelineView& tl = app.timeline();
      const ve::Project& project = app.project();
      auto label = [](Label& l) { return std::string(l.text().data(), l.text().size()); };
      auto enabled = [&](const char* menu, const char* item) { const MenuItem* i = bar.find_item(menu, item); return i && i->enabled(); };
      auto checked = [&](const char* menu, const char* item) { const MenuItem* i = bar.find_item(menu, item); return i && i->checked(); };
      auto refresh_menus = [&] { bar.open_menu(0); w.close_popup(); };
      const std::string title(app.title().data(), app.title().size());
      CHECK(title.rfind("Project ", 0) == 0 && title.size() > 15 && title.substr(title.size() - 15) == " - Video Editor");

      // A new project: two video and two audio tracks, nothing in them; without a disk nothing can be opened, added or exported.
      CHECK(project.track_count() >= 2 && project.media_count() == 0 && project.duration() == 0 && !app.modified() && tl.focused());
      refresh_menus();
      CHECK(!enabled("File", "Open...") && !enabled("Media", "Add Media...") && !enabled("File", "Export...") && !enabled("Edit", "Undo") &&
            !enabled("Clip", "Split Clip") && enabled("Timeline", "Add Video Track") && checked("View", "Snap to Cuts"));
      CHECK(!app.tool(ToolGlyph::Export).enabled() && !app.tool(ToolGlyph::SplitClip).enabled() && !app.tool(ToolGlyph::VideoPlay).enabled());
      for (uint32_t i = 0; i < desktop::VideoEditor::kPropertyCount; ++i) CHECK(!app.property(i).enabled());
      app.set_file_system(&fs);
      app.set_file_dialog(&dlg);
      app.set_color_dialog(&colors);
      app.set_media_services(&mixer, &codecs, &clock);
      // (a small project: the frames are rendered quickly under the sanitizers)
      ve::ProjectSettings small = project.settings();
      small.width = 128;
      small.height = 96;
      small.fps_num = 25;
      small.fps_den = 1;
      CHECK(app.project_for_test().set_settings(small) == ve::Status::Ok);
      app.project_for_test().mark_saved();
      refresh_menus();
      CHECK(enabled("File", "Open...") && enabled("Media", "Add Media...") && !enabled("File", "Export..."));

      // Media: a file that is not media is refused with a notice; the video and the sound go into the bin.
      CHECK(app.add_media_file("/Desktop/Video/junk.mp4") == 0 && project.media_count() == 0 && notices.showing() && notices.kind() == NoticeKind::Error &&
            notices.message().equals("\"junk.mp4\" is not a video, sound or picture the editor can read."));
      notices.ok_button().click();
      CHECK(app.add_media_file("/Desktop/Video/missing.mp4") == 0 && notices.showing());
      notices.ok_button().click();
      CHECK(!notices.showing() && app.effectively_enabled());
      const uint32_t video = app.add_media_file("/Desktop/Video/clip.y4m");
      const uint32_t sound = app.add_media_file("/Desktop/Video/tone.wav");
      CHECK(video && sound && project.media_count() == 2 && app.bin().item_count() == 2 && app.bin().selected_item() == 1);
      CHECK(app.add_media_file("/Desktop/Video/clip.y4m") == video && project.media_count() == 2);   // (the same file again: the one in the bin)
      const ve::MediaItem* item = project.find_media(video);
      CHECK(item && item->kind == ve::MediaKind::Video && item->width == 64 && item->height == 48);

      // Enter in the bin puts the selected media at the playhead.
      w.set_focus(&app.bin());
      app.bin().select_item(0);
      press(w, key::kEnter);
      CHECK(project.duration() == 30 && tl.selected_clip() != 0 && app.modified());
      const uint32_t first = tl.selected_clip();
      uint32_t track = 0, index = 0;
      CHECK(project.find_clip(first, &track, &index) && project.track(track).kind == ve::TrackKind::Video);
      refresh_menus();
      // (the playhead is on the clip's first frame: there is nothing to split there)
      CHECK(enabled("Edit", "Undo") && enabled("File", "Export...") && !enabled("Clip", "Split Clip") && app.tool(ToolGlyph::VideoPlay).enabled());
      // The clip's properties can be changed, but for its volume (the video has no sound) and the transition's length (it has none).
      for (uint32_t i = 0; i < desktop::VideoEditor::kPropertyCount; ++i) CHECK(app.property(i).enabled() == (i != 9 && i != 12));
      // The monitor shows the frame under the playhead: frame 10 is red 20 + 80.
      app.go_to(10);
      const graphics::Surface& shown = app.preview();
      CHECK(tl.playhead() == 10 && shown.width >= 16 && shown.height >= 12 && shown.width * 3 / 4 >= shown.height - 2 && shown.width * 3 / 4 <= shown.height + 2);
      const uint32_t middle = shown.row(static_cast<int32_t>(shown.height / 2))[shown.width / 2];
      CHECK(((middle >> 16) & 0xFF) > 85 && ((middle >> 16) & 0xFF) < 115);
      CHECK(label(app.time_label()).find("00:00:00:10") != std::string::npos);

      // Split at the playhead (Ctrl+K), from the keyboard alone; undo puts the clip back in one piece.
      refresh_menus();
      CHECK(enabled("Clip", "Split Clip") && app.tool(ToolGlyph::SplitClip).enabled());
      w.set_focus(&tl);
      press(w, key::kA + 10, hardware::modifier::kControl);
      CHECK(project.track(track).clips.count() == 2 && project.duration() == 30);
      press(w, key::kA + 25, hardware::modifier::kControl);
      CHECK(project.track(track).clips.count() == 1);
      press(w, key::kA + 25, hardware::modifier::kControl | hardware::modifier::kShift);
      CHECK(project.track(track).clips.count() == 2);
      press(w, key::kA + 25, hardware::modifier::kControl);
      tl.select_clip(first);

      // Properties: the opacity box changes the clip's effects, as one undo step.
      gui::SpinBox& opacity = app.property(2);
      opacity.set_value(50);
      const ve::Clip* clip = project.clip(first);
      CHECK(clip && clip->fx.opacity == 50);
      CHECK(choose(w, bar, "Edit", "Undo"));
      clip = project.clip(first);
      CHECK(clip && clip->fx.opacity == 100 && opacity.value() == 100);

      // Copy and paste: the copy goes to the playhead, after the first clip.
      app.go_to(30);
      CHECK(choose(w, bar, "Edit", "Copy") && choose(w, bar, "Edit", "Paste"));
      CHECK(project.duration() == 60 && tl.selected_clip() != first);
      const uint32_t pasted = tl.selected_clip();
      // Delete the copy; a ripple delete of a clip with something after it closes the gap.
      CHECK(choose(w, bar, "Edit", "Delete") && project.duration() == 30 && !project.clip(pasted));
      CHECK(choose(w, bar, "Edit", "Undo") && project.clip(pasted));
      tl.select_clip(first);
      press(w, key::kDelete, hardware::modifier::kShift);
      CHECK(!project.clip(first) && project.duration() == 30);
      const ve::Clip* moved = project.clip(pasted);
      CHECK(moved && moved->position == 0);
      CHECK(choose(w, bar, "Edit", "Undo") && project.clip(first));

      // The zone: I and O at the playhead.
      app.go_to(5);
      w.set_focus(&tl);
      press(w, key::kA + 8);
      app.go_to(15);
      press(w, key::kA + 14);
      CHECK(tl.has_zone() && tl.zone_in() == 5 && tl.zone_out() == 15);
      // A guide (G) at the playhead.
      press(w, key::kA + 6);
      CHECK(project.guide_count() == 1 && project.guide(0).frame == 15);

      // The sound on an audio track: Enter in the bin with the sound selected.
      app.go_to(0);
      app.bin().select_item(1);
      w.set_focus(&app.bin());
      press(w, key::kEnter);
      const uint32_t tone = tl.selected_clip();
      CHECK(project.find_clip(tone, &track, &index) && project.track(track).kind == ve::TrackKind::Audio);

      // Titles and colours go into the bin too.
      CHECK(choose(w, bar, "Media", "New Title..."));
      CHECK(app.title_dialog().showing());
      w.set_focus(&app.title_dialog().text_box());
      type_text(w, "Hello");
      press(w, key::kEnter, hardware::modifier::kControl);   // (Enter in the text is a new line; Ctrl+Enter is OK)
      CHECK(!app.title_dialog().showing() && app.title_dialog().accepted());
      CHECK(project.media_count() == 3 && project.media_at(2).kind == ve::MediaKind::Title && project.media_at(2).text.view().equals("Hello"));

      // Playing: without threads the frames are made as the monitor asks for them; the playhead moves with the clock.
      app.go_to(0);
      press(w, key::kSpace);
      CHECK(app.playing() && app.tool(ToolGlyph::VideoPlay).checked());
      for (int i = 0; i < 6; ++i) {
        clock.now += 200000;
        static_cast<void>(app.pull_playback());
      }
      CHECK(tl.playhead() > 0);
      press(w, key::kSpace);
      CHECK(!app.playing() && !app.tool(ToolGlyph::VideoPlay).checked());

      // Save and open again.
      CHECK(app.save_file("/Desktop/Video/cut.tcvideo") && !app.modified());
      const std::string saved(app.title().data(), app.title().size());
      CHECK(saved == "cut.tcvideo - Video Editor");
      CHECK(app.new_project() && project.media_count() == 0);
      CHECK(app.open_file("/Desktop/Video/cut.tcvideo") && project.media_count() == 3 && project.duration() == 60 && project.guide_count() == 1 && !app.modified());

      // Save as a Kdenlive project and open that: the same project comes back. (What Kdenlive shows differently is said in a notice.)
      CHECK(app.save_file("/Desktop/Video/cut.kdenlive") && !app.modified());
      const std::string as_kdenlive(app.title().data(), app.title().size());
      CHECK(as_kdenlive == "cut.kdenlive - Video Editor");
      if (notices.showing()) {
        CHECK(notices.kind() == NoticeKind::Information);
        notices.ok_button().click();
      }
      ByteBuffer kdenlive_file(a);
      CHECK(read_all(fs, "/Desktop/Video/cut.kdenlive", &kdenlive_file));
      const StringView kdenlive_text = bytes_as_text(kdenlive_file.view());
      CHECK(kdenlive_text.starts_with("<?xml") && kdenlive_text.contains("kdenlive:docproperties.version"));
      CHECK(app.new_project() && project.media_count() == 0);
      CHECK(app.open_file("/Desktop/Video/cut.kdenlive") && project.media_count() == 3 && project.duration() == 60 && project.guide_count() == 1 &&
            !app.modified() && !project.can_undo());
      if (notices.showing()) notices.ok_button().click();
      // A damaged one is refused and the open project stays.
      ve_put_bytes(fs, "/Desktop/Video/broken.kdenlive", ConstByteView(reinterpret_cast<const uint8_t*>("<mlt><tractor/>"), 15));
      CHECK(!app.open_file("/Desktop/Video/broken.kdenlive") && project.media_count() == 3 && notices.showing() && notices.kind() == NoticeKind::Error);
      notices.ok_button().click();
      CHECK(app.open_file("/Desktop/Video/cut.tcvideo") && project.media_count() == 3);

      // Export: the zone only, as MP4. Without threads it runs to the end at once.
      ve::ExportSettings settings;
      settings.format = ve::ExportFormat::Mp4;
      settings.quality = 60;
      settings.sound = true;
      tl.set_zone_in(5);
      tl.set_zone_out(15);
      CHECK(app.start_export("/Desktop/Video/cut.mp4", settings, true));
      CHECK(!app.exporting() && app.export_status() == ve::ExportStatus::Ok && app.exported_frames() == 10);
      ByteBuffer exported(a);
      CHECK(read_all(fs, "/Desktop/Video/cut.mp4", &exported));
      media::Mp4File mp4(a);
      CHECK(mp4.open(exported.view()));
      const media::Mp4Track* picture = mp4.find(media::Mp4TrackKind::Video);
      const media::Mp4Track* audio = mp4.find(media::Mp4TrackKind::Audio);
      CHECK(picture && picture->width == 128 && picture->height == 96 && picture->sample_count == 10 && audio && audio->sample_rate == 48000);
      // An export over the project file is refused.
      CHECK(!app.start_export("/Desktop/Video/cut.tcvideo", settings, false));

      // The window describes itself, and the timeline names its tracks and clips.
      gui::ControlDescription d(a);
      tl.describe(&d);
      CHECK(d.kind.equals("timeline"));
      mgr.remove_window(&app);
    }
    codecs.shutdown();
  }
  CHECK(a.live == 0);
}

static void test_presenter() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    kernel::Clipboard cb(a);
    Screen screen(a, 1100, 760);
    Theme theme;
    Window w(a, screen.renderer, theme, {1100, 760});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    desktop::PrintDialog print(a);
    desktop::ColorDialog colors(a);
    FakePrintService service;
    print.set_print_service(&service);
    uint64_t now = 1000000;
    namespace pr = presentation;
    namespace wp = wordprocessor;
    using gui::ToolGlyph;
    {
      desktop::Presenter app(a);
      app.set_notices(&notices);
      app.set_clock(&now);
      CHECK(mgr.add_window(&app));
      w.layout();
      w.render();
      MenuBar& bar = app.menu_bar();
      SlideView& view = app.view();
      SlideList& list = app.list();
      const pr::Deck& deck = app.deck();
      auto label = [](Label& l) { return std::string(l.text().data(), l.text().size()); };
      auto enabled = [&](const char* menu, const char* item) { const MenuItem* i = bar.find_item(menu, item); return i && i->enabled(); };
      auto checked = [&](const char* menu, const char* item) { const MenuItem* i = bar.find_item(menu, item); return i && i->checked(); };
      auto refresh_menus = [&] { bar.open_menu(0); w.close_popup(); };
      auto text_of = [&](const pr::Shape& shape) { String out(a); CHECK(shape.text.text(&out)); return std::string(out.view().data(), out.view().size()); };
      auto shape_point = [&](uint32_t id) { const Point o = view.window_origin(); const Rect2D r = view.shape_rect(id); return Point{o.x + r.x + static_cast<int32_t>(r.width) / 2, o.y + r.y + static_cast<int32_t>(r.height) / 2}; };
      const std::string title(app.title().data(), app.title().size());
      CHECK(title.rfind("Presentation ", 0) == 0 && title.size() > 12 && title.substr(title.size() - 12) == " - Presenter");

      // A new presentation: one title slide, shown as large as fits; nothing to open, save, print or pick colours with yet.
      CHECK(deck.slide_count() == 1 && deck.slide(0).shape_count() == 2 && view.slide_index() == 0 && list.selected_index() == 0 && view.fitted() && !app.modified());
      CHECK(label(app.slide_label()) == "Slide 1 of 1" && view.focused() && !label(app.status_label()).empty());
      refresh_menus();
      CHECK(!enabled("File", "Open...") && !enabled("File", "Save As...") && !enabled("File", "Print...") && !enabled("Edit", "Undo") && !enabled("Edit", "Cut") && !enabled("Edit", "Delete") &&
            !enabled("Format", "Bold") && !enabled("Shape", "Fill Color...") && !enabled("Shape", "Bring to Front") && !enabled("Slide", "Delete Slide") && !enabled("Slide", "Move Slide Up") &&
            !enabled("Insert", "Picture...") && !enabled("View", "Next Slide") && enabled("Insert", "New Slide") && enabled("Slide Show", "Start from Beginning") && checked("View", "Notes") &&
            checked("Slide", "No Transition") && checked("View", "Fit Slide to Window"));
      CHECK(!app.tool(ToolGlyph::Bold).enabled() && !app.font_box().enabled() && app.tool(ToolGlyph::NewSlide).enabled());
      app.set_file_system(&fs);
      app.set_file_dialog(&dlg);
      app.set_print_dialog(&print);
      app.set_color_dialog(&colors);

      // The keyboard alone: Tab picks the title, typing goes into it, Esc ends the typing and keeps the shape selected.
      const uint32_t title_id = deck.slide(0).shape(0).id, subtitle_id = deck.slide(0).shape(1).id;
      press(w, key::kTab);
      CHECK(view.selected_id() == title_id && !view.editing() && view.has_text_target());
      refresh_menus();
      CHECK(enabled("Format", "Bold") && app.tool(ToolGlyph::Bold).enabled() && app.font_box().enabled() && app.tool(ToolGlyph::AlignCenter).checked());
      for (const char* c = "Hello"; *c; ++c) type_char(w, *c);
      CHECK(view.editing() && text_of(deck.slide(0).shape(0)) == "Hello" && app.modified() && label(app.status_label()).empty());
      press(w, key::kEscape);
      CHECK(!view.editing() && view.selected_id() == title_id);
      // With the shape selected, formatting is for all of its text.
      press(w, key::kA + 1, modifier::kLeftControl);   // Ctrl+B
      uint32_t same = 0;
      CHECK(view.text_style(&same).bold() && (same & wp::text_mask::kBold) && app.tool(ToolGlyph::Bold).checked() && deck.slide(0).shape(0).text.paragraph(0).style_at(0).bold());
      refresh_menus();
      CHECK(checked("Format", "Bold") && enabled("Edit", "Undo") && enabled("Edit", "Copy"));
      press(w, key::kA + 25, modifier::kLeftControl);   // Ctrl+Z
      CHECK(!deck.slide(0).shape(0).text.paragraph(0).style_at(0).bold() && text_of(deck.slide(0).shape(0)) == "Hello" && !app.tool(ToolGlyph::Bold).checked());
      press(w, key::kA + 24, modifier::kLeftControl);   // Ctrl+Y
      CHECK(deck.slide(0).shape(0).text.paragraph(0).style_at(0).bold());
      // A tool bar button does what the menu item does and gives the keyboard back to the slide; the status bar says what a button is.
      click_center(w, app.tool(ToolGlyph::Italic));
      CHECK(view.text_style().italic() && app.tool(ToolGlyph::Italic).checked() && view.focused());
      {
        const Point p = center(app.tool(ToolGlyph::NewSlide));
        w.mouse_move(p.x, p.y);
        CHECK(label(app.status_label()) == "New Slide (Ctrl+M)");
        const Point away = center(view);
        w.mouse_move(away.x, away.y);
        CHECK(label(app.status_label()).empty());
      }
      app.size_box().set_selected_index(0);   // 10 points
      CHECK(deck.slide(0).shape(0).text.paragraph(0).style_at(0).size == 20 && view.focused());
      press(w, 0x30, modifier::kLeftControl);   // Ctrl+]
      CHECK(view.text_style().size == 24 && app.size_box().selected_index() == 1);
      app.font_box().set_selected_index(1);
      CHECK(view.text_style().family == wp::FontFamily::Serif);
      CHECK(choose(w, bar, "Paragraph", "Align Right") && view.paragraph_style().alignment == wp::Alignment::Right && app.tool(ToolGlyph::AlignRight).checked());
      CHECK(choose(w, bar, "Paragraph", "Text at Top") && deck.slide(0).shape(0).anchor == pr::Anchor::Top);
      refresh_menus();
      CHECK(checked("Paragraph", "Text at Top") && !checked("Paragraph", "Text at Bottom"));
      // The mouse: a click on another shape selects it, a second one edits its text; a click on the empty slide lets go.
      {
        const Point p = shape_point(subtitle_id);
        click(w, p.x, p.y);
        CHECK(view.selected_id() == subtitle_id && !view.editing());
        now += 2000000;
        click(w, p.x, p.y);
        CHECK(view.editing());
        for (const char* c = "by me"; *c; ++c) type_char(w, *c);
        CHECK(text_of(deck.slide(0).shape(1)) == "by me");
        const Point o = view.window_origin();
        const Rect2D s = view.slide_rect();
        click(w, o.x + s.x + 6, o.y + s.y + 6);
        CHECK(view.selected_id() == 0 && !view.editing() && !view.has_text_target());
      }
      w.render();

      // Ctrl+M: a new slide after this one, shown and selected in the list.
      press(w, key::kA + 12, modifier::kLeftControl);
      CHECK(deck.slide_count() == 2 && view.slide_index() == 1 && list.selected_index() == 1 && label(app.slide_label()) == "Slide 2 of 2" && deck.slide(1).shape_count() == 2 &&
            deck.slide(1).shape(1).placeholder == pr::Placeholder::Body);
      refresh_menus();
      CHECK(enabled("Slide", "Delete Slide") && enabled("Slide", "Move Slide Up") && !enabled("Slide", "Move Slide Down") && enabled("View", "Previous Slide") && !enabled("View", "Next Slide"));
      // Shapes from the Insert menu stand in the middle of the slide, selected; the Shape menu changes them.
      CHECK(choose(w, bar, "Insert", "Rectangle") && deck.slide(1).shape_count() == 3 && view.selected() && view.selected()->kind == pr::ShapeKind::Rectangle && view.focused());
      const uint32_t rect_id = view.selected_id();
      refresh_menus();
      CHECK(enabled("Shape", "Fill Color...") && enabled("Shape", "No Fill") && enabled("Shape", "Send to Back") && !enabled("Shape", "Bring to Front") && enabled("Edit", "Duplicate"));
      CHECK(choose(w, bar, "Shape", "Fill Color...") && colors.showing() && colors.title().equals("Fill Color"));
      colors.set_color(0xFF336699);
      colors.ok_button().click();
      CHECK(!colors.showing() && view.selected()->fill == 0xFF336699);
      CHECK(choose(w, bar, "Shape", "Line Color...") && colors.showing() && colors.title().equals("Line Color"));
      colors.cancel_button().click();
      const uint32_t line_before = view.selected()->line;
      CHECK(view.selected()->line == line_before);
      CHECK(choose(w, bar, "Shape", "Thicker Line") && view.selected()->line_width > pr::Shape::kDefaultLineWidth);
      CHECK(choose(w, bar, "Shape", "No Line") && (view.selected()->line >> 24) == 0);
      refresh_menus();
      CHECK(checked("Shape", "No Line") && !enabled("Shape", "Thicker Line"));
      CHECK(choose(w, bar, "Shape", "Send to Back") && deck.slide(1).index_of(rect_id) == 0 && choose(w, bar, "Shape", "Bring to Front") && deck.slide(1).index_of(rect_id) == 2);
      // The arrows move the selected shape; dragging it does too, and each is one step to undo.
      const pr::Box before = view.selected()->box;
      press(w, key::kRight);
      press(w, key::kDown);
      CHECK(view.selected()->box.x == before.x + SlideView::kNudge && view.selected()->box.y == before.y + SlideView::kNudge && view.selected()->box.width == before.width);
      {
        const pr::Box from = view.selected()->box;
        const Point p = shape_point(rect_id);
        drag(w, p, {p.x + 40, p.y + 24});
        const int32_t dx = pr::SlidePainter::to_twips(40, view.zoom()), dy = pr::SlidePainter::to_twips(24, view.zoom());
        CHECK(view.selected_id() == rect_id && view.selected()->box.x == from.x + dx && view.selected()->box.y == from.y + dy && view.selected()->box.width == from.width);
        press(w, key::kA + 25, modifier::kLeftControl);
        CHECK(view.selected() && view.selected()->box == from);
      }
      // Copy and paste: the copy stands a little to the side; Delete removes it, undo brings it back.
      press(w, key::kA + 2, modifier::kLeftControl);    // Ctrl+C
      press(w, key::kA + 21, modifier::kLeftControl);   // Ctrl+V
      CHECK(deck.slide(1).shape_count() == 4 && view.selected_id() != rect_id && view.selected()->fill == 0xFF336699 &&
            view.selected()->box.x == deck.slide(1).find(rect_id)->box.x + SlideView::kPasteOffset);
      press(w, key::kDelete);
      CHECK(deck.slide(1).shape_count() == 3 && view.selected_id() == 0);
      CHECK(choose(w, bar, "Edit", "Undo") && deck.slide(1).shape_count() == 4 && choose(w, bar, "Edit", "Redo") && deck.slide(1).shape_count() == 3);
      // The tool bar's shape buttons, and a line (which has no text and no inside).
      click_center(w, app.tool(ToolGlyph::Ellipse));
      CHECK(deck.slide(1).shape_count() == 4 && view.selected()->kind == pr::ShapeKind::Ellipse && view.focused());
      CHECK(choose(w, bar, "Insert", "Line") && view.selected()->kind == pr::ShapeKind::Line && !view.has_text_target());
      refresh_menus();
      CHECK(!enabled("Shape", "Fill Color...") && !enabled("Shape", "No Fill") && !enabled("Shape", "No Line") && enabled("Shape", "Line Color...") && !enabled("Format", "Bold") && !app.tool(ToolGlyph::Bold).enabled());
      CHECK(choose(w, bar, "Insert", "Text Box") && view.selected()->kind == pr::ShapeKind::TextBox && view.selected()->placeholder == pr::Placeholder::None);
      w.render();

      // Notes: typed under the slide, kept with it, and undone like everything else.
      w.set_focus(&app.notes());
      for (const char* c = "Say hi"; *c; ++c) type_char(w, *c);
      CHECK(std::string(deck.slide(1).notes.view().data(), deck.slide(1).notes.view().size()) == "Say hi" && deck.slide(0).notes.empty());
      // The list: Up goes to the slide before; the view and the notes follow.
      w.set_focus(&list);
      press(w, key::kUp);
      CHECK(list.selected_index() == 0 && view.slide_index() == 0 && app.notes().text().empty() && label(app.slide_label()) == "Slide 1 of 2");
      press(w, key::kDown);
      CHECK(view.slide_index() == 1 && app.notes().text().equals("Say hi"));
      refresh_menus();
      CHECK(!enabled("Edit", "Cut") && !enabled("Edit", "Select All") && enabled("Edit", "Delete") && enabled("Edit", "Duplicate"));
      // Ctrl+Up moves the slide up; Delete in the list deletes it (the status bar says how to get it back); undo does.
      press(w, key::kUp, modifier::kLeftControl);
      CHECK(list.selected_index() == 0 && view.slide_index() == 0 && deck.slide(0).notes.view().equals("Say hi") && text_of(deck.slide(1).shape(0)) == "Hello");
      press(w, key::kDelete);
      CHECK(deck.slide_count() == 1 && text_of(deck.slide(0).shape(0)) == "Hello" && label(app.status_label()) == "Deleted the slide. Undo brings it back." && !notices.showing());
      refresh_menus();
      CHECK(!enabled("Edit", "Delete") && !enabled("Slide", "Delete Slide"));
      CHECK(choose(w, bar, "Edit", "Undo") && deck.slide_count() == 2 && deck.slide(0).notes.view().equals("Say hi") && view.slide_index() == 0 && app.notes().text().equals("Say hi"));
      CHECK(choose(w, bar, "Edit", "Undo") && text_of(deck.slide(0).shape(0)) == "Hello" && view.slide_index() == 1);   // the move: the view follows the slide back
      {
        // (the text box that was inserted and left empty went when the keyboard left it: that is a step too)
        const uint32_t shapes = deck.slide(1).shape_count();
        CHECK(choose(w, bar, "Edit", "Undo") && deck.slide(1).shape_count() == shapes + 1 && deck.slide(1).notes.view().equals("Say hi"));
        CHECK(choose(w, bar, "Edit", "Undo") && deck.slide(1).notes.empty() && app.notes().text().empty());              // the notes, as one step
        CHECK(choose(w, bar, "Edit", "Redo") && choose(w, bar, "Edit", "Redo") && deck.slide(1).shape_count() == shapes);
      }
      CHECK(choose(w, bar, "Edit", "Undo") && choose(w, bar, "Edit", "Undo") && deck.slide(1).notes.empty());
      CHECK(choose(w, bar, "Edit", "Redo") && deck.slide(1).notes.view().equals("Say hi") && app.notes().text().equals("Say hi") && view.slide_index() == 1);
      // A click on a slide in the list shows it; dragging it below the other moves it.
      {
        const Point o = list.window_origin();
        const Rect2D first = list.item_rect(0), second = list.item_rect(1);
        click(w, o.x + first.x + 40, o.y + first.y + 20);
        CHECK(list.selected_index() == 0 && view.slide_index() == 0);
        now += 2000000;   // (not a double click)
        drag(w, {o.x + first.x + 40, o.y + first.y + 20}, {o.x + second.x + 40, o.y + second.y + static_cast<int32_t>(second.height) + 4});
        CHECK(text_of(deck.slide(1).shape(0)) == "Hello" && list.selected_index() == 1 && view.slide_index() == 1);
        CHECK(choose(w, bar, "Slide", "Move Slide Up") && text_of(deck.slide(0).shape(0)) == "Hello" && view.slide_index() == 0);
      }
      // A slide's context menu (right click, or the Menu key in the list): what can be done to the slide.
      {
        const Point o = list.window_origin();
        const Rect2D second = list.item_rect(1);
        right_click(w, o.x + second.x + 40, o.y + second.y + 20);
        Menu& context = app.list_menu_for_test().menu();
        CHECK(w.popup() && list.selected_index() == 1 && view.slide_index() == 1 && menu_index(context, "Delete Slide") > 0 && context.item(menu_index(context, "Move Slide Up"))->enabled() &&
              !context.item(menu_index(context, "Move Slide Down"))->enabled());
        CHECK(click_popup_item(w, &context, "Move Slide Up") && view.slide_index() == 0 && choose(w, bar, "Edit", "Undo") && view.slide_index() == 1);
        w.set_focus(&list);
        press(w, key::kUp);
        press(w, 0x65);
        CHECK(w.popup() && !context.item(menu_index(context, "Move Slide Up"))->enabled());
        press(w, key::kEscape);
        CHECK(!w.popup() && view.slide_index() == 0);
      }
      // Duplicate Slide, Page Down and Page Up in the slide.
      CHECK(choose(w, bar, "Insert", "Duplicate Slide") && deck.slide_count() == 3 && view.slide_index() == 1 && text_of(deck.slide(1).shape(0)) == "Hello");
      CHECK(choose(w, bar, "Slide", "Delete Slide") && deck.slide_count() == 2 && view.slide_index() == 1);
      w.set_focus(&view);
      press(w, 0x4B);   // Page Up
      CHECK(view.slide_index() == 0 && list.selected_index() == 0 && label(app.slide_label()) == "Slide 1 of 2");
      press(w, 0x4E);   // Page Down
      CHECK(view.slide_index() == 1 && list.selected_index() == 1 && app.notes().text().equals("Say hi"));
      // The background and the transition, for this slide and for all of them (one step to undo).
      CHECK(choose(w, bar, "Slide", "Background Color...") && colors.showing() && colors.title().equals("Background Color"));
      colors.set_color(0xFF102040);
      colors.ok_button().click();
      CHECK(deck.slide(1).background == 0xFF102040 && deck.slide(0).background == 0xFFFFFFFF);
      CHECK(choose(w, bar, "Slide", "Apply Background to All Slides") && deck.slide(0).background == 0xFF102040);
      CHECK(choose(w, bar, "Edit", "Undo") && deck.slide(0).background == 0xFFFFFFFF && deck.slide(1).background == 0xFF102040);
      CHECK(view.slide_index() == 0);   // (undo shows the slide it changed)
      app.go_to_slide(1);
      CHECK(choose(w, bar, "Slide", "Fade In") && deck.slide(1).transition == pr::Transition::Fade && deck.slide(0).transition == pr::Transition::None);
      refresh_menus();
      CHECK(checked("Slide", "Fade In") && !checked("Slide", "No Transition"));
      CHECK(choose(w, bar, "Slide", "Apply Transition to All Slides") && deck.slide(0).transition == pr::Transition::Fade);
      // Zoom: in steps from the size that fits, and back to fitting.
      const uint32_t fitted = view.zoom();
      press(w, 0x2E, modifier::kLeftControl);   // Ctrl+=
      CHECK(view.zoom() > fitted && !view.fitted() && label(app.zoom_label()) == std::to_string(view.zoom()) + "%");
      press(w, 0x27, modifier::kLeftControl);   // Ctrl+0
      CHECK(view.fitted() && view.zoom() == fitted);
      // View > Notes puts the notes away and brings them back.
      CHECK(choose(w, bar, "View", "Notes") && !app.notes_panel().visible() && choose(w, bar, "View", "Notes") && app.notes_panel().visible());
      // F6 goes around the parts of the window.
      w.set_focus(&view);
      press(w, key::kF1 + 5);
      CHECK(app.notes().focused());
      press(w, key::kF1 + 5);
      CHECK(app.tool(ToolGlyph::NewSlide).focused() || app.font_box().focused());
      press(w, key::kF1 + 5);
      CHECK(list.focused());
      press(w, key::kF1 + 5);
      CHECK(view.focused());
      press(w, key::kF1 + 5, modifier::kLeftShift);
      CHECK(list.focused());
      w.set_focus(&view);
      w.render();

      // The slide show: F5 starts at the first slide, full window; Space goes on, with the slide's transition; after the last slide comes
      // the end screen, and the next key gives the window back at the slide the show ended on.
      SlideShowView& show = app.show();
      press(w, key::kF1 + 4);
      CHECK(app.showing_slides() && show.visible() && show.focused() && show.running() && show.slide_index() == 0 && !bar.visible() && !view.visible() && !list.visible() && app.fullscreen());
      w.render();
      press(w, key::kA + 12, modifier::kLeftControl);   // (the window's commands do not apply to the show)
      CHECK(deck.slide_count() == 2);
      press(w, key::kSpace);
      CHECK(show.slide_index() == 1 && show.in_transition());
      now += SlideShowView::kTransitionUs / 2;
      w.render();
      CHECK(show.in_transition());
      now += SlideShowView::kTransitionUs;
      w.render();
      CHECK(!show.in_transition());
      press(w, key::kLeft);
      CHECK(show.slide_index() == 0);
      now += 2 * SlideShowView::kTransitionUs;
      w.render();
      press(w, key::kRight);
      now += 2 * SlideShowView::kTransitionUs;
      w.render();
      press(w, key::kRight);
      CHECK(show.at_end() && app.showing_slides());
      w.render();
      press(w, key::kSpace);
      CHECK(!app.showing_slides() && !show.visible() && !show.running() && bar.visible() && view.visible() && list.visible() && app.notes_panel().visible() && !app.fullscreen() && view.focused() &&
            view.slide_index() == 1);
      // Shift+F5 starts at the slide shown; Esc ends the show at once.
      w.set_focus(&list);
      press(w, key::kUp);
      press(w, key::kDown);
      press(w, key::kF1 + 4, modifier::kLeftShift);
      CHECK(app.showing_slides() && show.slide_index() == 1);
      press(w, key::kEscape);
      CHECK(!app.showing_slides() && view.slide_index() == 1 && view.focused());
      click_center(w, app.tool(ToolGlyph::Play));
      CHECK(app.showing_slides() && show.slide_index() == 0);
      {
        const Point p = center(show);
        click(w, p.x, p.y);   // a click goes on
        CHECK(show.slide_index() == 1);
      }
      press(w, key::kEscape);
      CHECK(!app.showing_slides());
      w.render();

      // Print: every slide is a page.
      CHECK(choose(w, bar, "File", "Print...") && print.showing());
      print.print_button().click();
      CHECK(!print.showing() && service.jobs == 1 && service.pages_printed == 2 && service.picture_w == 2560 && service.picture_h == 1440);
      CHECK(label(app.status_label()) == "Sent to the printer: one slide to a page.");

      // A picture from a file goes on the slide; what is not a picture is refused with a message.
      {
        const uint8_t bmp[] = {'B', 'M', 70, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0, 16, 0, 0, 0, 19, 11, 0, 0, 19, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               0, 0, 255, 0, 255, 0, 0, 0, 255, 0, 0, 255, 255, 255, 0, 0};
        UniquePointer<filesystem::IFile> file;
        uint64_t written = 0;
        CHECK(fs.open_file("/dot.bmp", filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok && file->write(0, ConstByteView(bmp, sizeof(bmp)), &written) == filesystem::Status::Ok);
      }
      const uint32_t shapes_before = deck.slide(1).shape_count();
      CHECK(app.insert_picture_file("/dot.bmp") && deck.slide(1).shape_count() == shapes_before + 1 && view.selected() && view.selected()->kind == pr::ShapeKind::Picture && view.selected()->picture &&
            label(app.status_label()) == "Inserted \"dot.bmp\".");
      make_file(fs, "/words.txt", "not a picture");
      CHECK(!app.insert_picture_file("/words.txt") && notices.showing() && notices.kind() == NoticeKind::Error);
      press(w, key::kEnter);
      CHECK(!notices.showing() && deck.slide(1).shape_count() == shapes_before + 1);
      CHECK(choose(w, bar, "Insert", "Picture...") && dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Open && dlg.title().equals("Insert Picture"));
      dlg.cancel_button().click();
      w.render();

      // Save asks for a name the first time and writes a PowerPoint file.
      press(w, key::kA + 18, modifier::kLeftControl);   // Ctrl+S
      CHECK(dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.name_box().text().size() > 5 && dlg.name_box().text().substr(dlg.name_box().text().size() - 5).equals(".pptx"));
      dlg.name_box().set_text("talk.pptx");
      dlg.ok_button().click();
      CHECK(!dlg.showing() && app.title().equals("talk.pptx - Presenter") && !app.modified() && label(app.status_label()) == "Saved \"talk.pptx\".");
      String path(a);
      path.assign(app.path());
      {
        UniquePointer<filesystem::IFile> file;
        uint8_t head[4] = {};
        uint64_t got = 0;
        CHECK(fs.open_file(path.view(), filesystem::OpenMode::Read, &file) == filesystem::Status::Ok && file->read(0, ArrayView<uint8_t>(head, 4), &got) == filesystem::Status::Ok && got == 4 &&
              memcmp(head, "PK\x03\x04", 4) == 0);
      }
      CHECK(desktop::Presenter::is_presentation_name("/a/Talk.PPTX") && !desktop::Presenter::is_presentation_name("/a/talk.ppt") && !desktop::Presenter::is_presentation_name(".pptx"));
      // A new presentation, then the file again: the slides, their text and formatting, shapes, picture, notes, background and transition are back.
      CHECK(app.new_presentation() && deck.slide_count() == 1 && deck.slide(0).shape(0).text_empty() && !app.deck().can_undo() && view.slide_index() == 0 && app.notes().text().empty());
      CHECK(app.open_file(path.view()) && deck.slide_count() == 2 && !app.modified() && view.slide_index() == 0 && list.selected_index() == 0 && label(app.slide_label()) == "Slide 1 of 2");
      {
        const pr::Slide& first = deck.slide(0);
        const pr::Slide& second = deck.slide(1);
        CHECK(first.shape_count() == 2 && text_of(first.shape(0)) == "Hello" && text_of(first.shape(1)) == "by me" && first.shape(0).placeholder == pr::Placeholder::Title);
        const wp::TextStyle style = first.shape(0).text.paragraph(0).style_at(0);
        CHECK(style.bold() && style.italic() && style.size == 24 && style.family == wp::FontFamily::Serif && first.shape(0).text.paragraph(0).style().alignment == wp::Alignment::Right &&
              first.shape(0).anchor == pr::Anchor::Top);
        CHECK(second.shape_count() == shapes_before + 1 && second.background == 0xFF102040 && second.transition == pr::Transition::Fade && first.transition == pr::Transition::Fade &&
              second.notes.view().equals("Say hi") && first.notes.empty());
        uint32_t rectangles = 0, ellipses = 0, lines = 0, pictures = 0;
        for (uint32_t i = 0; i < second.shape_count(); ++i) {
          const pr::Shape& shape = second.shape(i);
          rectangles += shape.kind == pr::ShapeKind::Rectangle && shape.fill == 0xFF336699 && (shape.line >> 24) == 0;
          ellipses += shape.kind == pr::ShapeKind::Ellipse;
          lines += shape.kind == pr::ShapeKind::Line;
          pictures += shape.kind == pr::ShapeKind::Picture && shape.picture && shape.picture->image.width() == 2;
        }
        CHECK(rectangles == 1 && ellipses == 1 && lines == 1 && pictures == 1);
      }
      w.render();
      // What is not a presentation is refused, and the one that is open stays; a missing file says so.
      CHECK(!app.open_file("/words.txt") && notices.showing() && notices.message().equals("\"words.txt\" is not a PowerPoint presentation (.pptx), or it is damaged. Presenter cannot open it."));
      press(w, key::kEnter);
      CHECK(deck.slide_count() == 2 && app.title().equals("talk.pptx - Presenter"));
      CHECK(!app.open_file("/missing.pptx") && notices.showing());
      press(w, key::kEnter);
      CHECK(!notices.showing() && deck.slide_count() == 2);
      // A file dropped on the window: a presentation is opened, a picture goes on the slide.
      CHECK(app.accepts_drop("/dot.bmp", 0, 0, nullptr) && !app.accepts_drop("words", 0, 0, nullptr));
      app.on_drop("/dot.bmp", 0, 0, nullptr);
      CHECK(deck.slide(0).shape_count() == 3 && app.modified());
      // The context menu of a shape (the Menu key opens it too).
      press(w, 0x65);
      {
        Menu& context = view.context_menu_for_test().menu();
        CHECK(w.popup() && menu_index(context, "Cut") >= 0 && menu_index(context, "Bring to Front") > 0);
        CHECK(click_popup_item(w, &context, "Cut") && deck.slide(0).shape_count() == 2 && view.can_paste());
      }
      press(w, key::kA + 21, modifier::kLeftControl);
      CHECK(deck.slide(0).shape_count() == 3 && view.selected() && view.selected()->kind == pr::ShapeKind::Picture);
      // Closing with unsaved changes asks; Don't Save closes.
      app.close();
      gui::MessageDialog& ask = app.save_question();
      CHECK(app.manager() == &mgr && ask.showing());
      ask.alternate_button().click();
      CHECK(app.manager() == nullptr);
    }
  }
  CHECK(a.live == 0);
}

static void test_print_and_color_flows() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::PrintDialog print(a);
    desktop::ColorDialog colors(a);
    FakePrintService service;
    print.set_print_service(&service);

    // --- Text editor: File > Print...
    {
      desktop::Notepad np(a);
      CHECK(mgr.add_window(&np));
      w.layout();
      MenuBar& bar = np.menu_bar();
      CHECK(bar.find_item("File", "Print...") && bar.find_item("File", "Print...")->shortcut.view().equals("Ctrl+P"));
      CHECK(!choose(w, bar, "File", "Print..."));   // no print dialog: Print is disabled
      np.set_print_dialog(&print);
      CHECK(!choose(w, bar, "File", "Print...") && !print.showing());   // and so it is while there is nothing to print
      w.set_focus(&np.editor());
      type_text(w, "print me");
      CHECK(choose(w, bar, "File", "Print...") && print.showing() && print.kind() == desktop::PrintDialog::Kind::Text);
      print.copies_box().set_value(2);
      print.printer_box().set_selected_index(1);
      print.print_button().click();
      CHECK(!print.showing() && service.jobs == 1 && service.last_printer == 1 && service.last_text == "print me" && service.last_name.rfind("Document ", 0) == 0 &&
            service.last_options.copies == 2 && np.status_label().text().equals("Sent to the printer."));
      press(w, key::kA + 15, modifier::kLeftControl);            // Ctrl+P
      CHECK(print.showing());
      print.cancel_button().click();
      CHECK(service.jobs == 1);
      // The editor's text is what the dialog previews, and a page range is passed on with the job.
      np.editor().set_text("one\fpage two\fthree");
      CHECK(choose(w, bar, "File", "Print...") && print.page_count() == 3 && print.page_label().text().equals("Page 1 of 3") && print.preview().drawn_lines(1) == 1);
      print.page_range_button().set_checked(true);
      print.from_page_box().set_value(2);
      print.print_button().click();
      CHECK(service.jobs == 2 && service.last_options.first_page == 2 && service.last_options.last_page == 3 && service.last_text == "one\fpage two\fthree");
      service.jobs = 1;
      service.fail_with = "The printer's queue is full.";
      CHECK(choose(w, bar, "File", "Print..."));
      print.print_button().click();
      CHECK(np.status_label().text().first(9).equals("\"Document") && np.status_label().text().find(StringView("could not be printed. The printer's queue is full.")) != StringView::npos && service.jobs == 1);
      service.fail_with = nullptr;
      CHECK(choose(w, bar, "File", "Exit") && np.manager() == nullptr);
    }

    // --- Paint: File > Print... and Colors > Primary / Secondary Color...
    {
      desktop::Paint paint(a);
      CHECK(mgr.add_window(&paint));
      w.layout();
      MenuBar& bar = paint.menu_bar();
      DrawingCanvas& c = paint.canvas();
      CHECK(!choose(w, bar, "File", "Print...") && !choose(w, bar, "Colors", "Primary Color..."));   // no dialogs to show: the commands are disabled
      paint.set_print_dialog(&print);
      paint.set_color_dialog(&colors);
      CHECK(choose(w, bar, "File", "Print...") && print.showing() && print.kind() == desktop::PrintDialog::Kind::Picture);
      print.picture_box().set_selected_index(1);
      print.print_button().click();
      CHECK(!print.showing() && service.jobs == 2 && service.picture_w == 640 && service.picture_h == 480 && service.last_name.rfind("Picture ", 0) == 0 &&
            service.last_options.halftone == hardware::Halftone::Threshold && paint.status_label().text().equals("Sent to the printer."));
      // A picture still being placed is set down before it is printed.
      paint.tools().select_tool(7);
      c.select_rect(0, 0, 20, 20);
      drag(w, pixel_point(c, 5, 5), pixel_point(c, 25, 25));
      CHECK(c.floating());
      CHECK(choose(w, bar, "File", "Print..."));
      CHECK(!c.floating());
      print.cancel_button().click();
      // Colors: the dialog starts at the current color; OK sets it in the palette and the canvas.
      CHECK(choose(w, bar, "Colors", "Primary Color...") && colors.showing() && colors.title().equals("Primary Color") && colors.color() == paint.palette().primary());
      colors.set_color(0xFF336699);
      colors.ok_button().click();
      CHECK(!colors.showing() && paint.palette().primary() == 0xFF336699 && c.primary() == 0xFF336699 && paint.color_picker().color() == 0xFF336699);
      CHECK(choose(w, bar, "Colors", "Secondary Color...") && colors.title().equals("Secondary Color") && colors.color() == 0xFFFFFFFF);
      colors.set_color(0xFFFFEE00);
      colors.cancel_button().click();                          // cancelled: nothing changes
      CHECK(paint.palette().secondary() == 0xFFFFFFFF);
      CHECK(choose(w, bar, "Colors", "Secondary Color..."));
      colors.hex_box().set_text("#FFEE00");
      colors.ok_button().click();
      CHECK(paint.palette().secondary() == 0xFFFFEE00 && c.secondary() == 0xFFFFEE00);
      // What is drawn uses the new colors.
      paint.tools().select_tool(0);
      drag(w, pixel_point(c, 50, 50), pixel_point(c, 60, 50));
      drag(w, pixel_point(c, 50, 52), pixel_point(c, 60, 52), MouseButton::Right);
      CHECK(c.pixel(55, 50) == 0xFF336699 && c.pixel(55, 52) == 0xFFFFEE00);
      press(w, key::kA + 15, modifier::kLeftControl);            // Ctrl+P
      CHECK(print.showing());
      print.cancel_button().click();
      CHECK(choose(w, bar, "File", "Exit") && paint.save_question().showing());   // the picture was drawn on: closing asks first
      paint.save_question().alternate_button().click();
      CHECK(paint.manager() == nullptr);
    }
    w.render();
  }
  CHECK(a.live == 0);
}

// --- Context menus -------------------------------------------------------------------------------------------------

static void test_context_menu_control() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    Panel panel(a);
    Button inner(a), plain(a);
    panel.set_bounds({10, 10, 380, 280});
    inner.set_bounds({20, 20, 100, 30});
    plain.set_bounds({20, 100, 100, 30});
    panel.add(&inner);
    panel.add(&plain);
    w.add(&panel);
    ContextMenu menu(a);
    Counter first, second, opening;
    MenuItem* one = menu.add_item("First", first.handler(), "Ctrl+1");
    menu.add_separator();
    MenuItem* two = menu.add_item("Second", second.handler());
    menu.on_opening(Handler::immediate([](void* c, Control&) { ++static_cast<Counter*>(c)->count; }, &opening));
    CHECK(menu.find_item("Second") == two && !menu.find_item("Third") && !menu.open());
    w.layout();

    // Without a context menu the right button is the control's own.
    right_click(w, 30, 30);
    CHECK(!w.popup() && opening.count == 0);
    panel.set_context_menu(&menu);
    CHECK(panel.context_menu() == &menu);

    // A right click opens the menu at the pointer - on the panel, or on a control inside it that has none.
    right_click(w, 200, 150);
    CHECK(menu.open() && w.popup() != nullptr && opening.count == 1 && w.popup()->bounds().x == 200 && w.popup()->bounds().y == 150);
    CHECK(w.popup()->bounds().width >= 100 && w.popup()->bounds().height > 20);
    w.render();
    CHECK(click_popup_item(w, &menu.menu(), "First") && first.count == 1 && !menu.open() && !w.popup());
    CHECK(choose_context(w, menu, 30, 30, "Second") && second.count == 1 && opening.count == 2);      // on the button inside
    // Releasing the button right where the menu opened does not choose an item; moving first does.
    right_click(w, 385, 285);                                // so near the corner that the menu is moved up and left, under the pointer
    CHECK(menu.open() && w.popup()->bounds().x + static_cast<int32_t>(w.popup()->bounds().width) <= 400 && first.count == 1 && second.count == 1);
    w.close_popup();
    CHECK(!menu.open());
    // A disabled item does nothing.
    one->set_enabled(false);
    CHECK(!choose_context(w, menu, 200, 150, "First") && first.count == 1 && !w.popup());
    one->set_enabled(true);
    // A click elsewhere closes it; a right click elsewhere opens it again there.
    right_click(w, 200, 150);
    CHECK(menu.open());
    right_click(w, 250, 250);
    CHECK(menu.open() && w.popup()->bounds().x <= 250 && w.popup()->bounds().x + static_cast<int32_t>(w.popup()->bounds().width) <= 400 && opening.count == 6);   // (every opening counts)
    click(w, 5, 5);
    CHECK(!menu.open() && !w.popup());
    // A control can keep the right button for itself in places (here with no menu around it to fall back on).
    struct Picky final : Control {
      explicit Picky(allocators::IAllocator& al) : Control(al) {}
      bool accepts_context_menu(int32_t x, int32_t) const override { return x < 50; }
      int downs = 0;
      void on_mouse_down(const MouseArgs& args) override { if (args.button == MouseButton::Right) ++downs; }
    } picky(a);
    picky.set_bounds({150, 100, 100, 30});
    panel.add(&picky);
    panel.set_context_menu(nullptr);
    picky.set_context_menu(&menu);
    right_click(w, 170, 125);                                // the left half: the menu
    CHECK(menu.open() && picky.downs == 0);
    w.close_popup();
    right_click(w, 230, 125);                                // the right half: the control gets the click itself
    CHECK(!menu.open() && picky.downs == 1);
    picky.set_context_menu(nullptr);
    panel.set_context_menu(&menu);
    right_click(w, 230, 125);                                // now the panel's menu is the one that applies there
    CHECK(menu.open() && picky.downs == 1);
    w.close_popup();
    w.render();

    // From the keyboard: the Menu key or Shift+F10 opens it under the focused control, the arrows and Enter choose.
    w.set_focus(&inner);
    const int32_t before = opening.count;
    press(w, 0x65);
    CHECK(menu.open() && opening.count == before + 1 && w.popup()->bounds().y >= 20 + 30);
    press(w, key::kDown);
    press(w, key::kEnter);                                   // the first item is highlighted already; Down goes to the second
    CHECK(!menu.open() && second.count == 2);
    press(w, key::kF1 + 9, modifier::kLeftShift);
    CHECK(menu.open());
    press(w, key::kEscape);
    CHECK(!menu.open());
    // Without a window there is nothing to open in; without items there is no menu.
    ContextMenu empty(a);
    plain.set_context_menu(&empty);
    right_click(w, 30, 110);
    CHECK(!empty.open());
    plain.set_context_menu(nullptr);
    panel.remove(&picky);
  }
  CHECK(a.live == 0);
}

static void test_text_context_menus() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    w.set_clipboard(&cb);
    TextBox box(a);
    TextEditor ed(a);
    box.set_bounds({10, 10, 200, 24});
    ed.set_bounds({10, 60, 300, 100});
    w.add(&box);
    w.add(&ed);
    w.layout();
    String got(a);
    auto enabled = [&](ContextMenu* m, const char* item) { return m->find_item(item) && m->find_item(item)->enabled(); };

    // A text box: the items are enabled for what it holds, and run.
    ContextMenu* menu = box.context_menu();
    CHECK(menu != nullptr && menu->menu().item_count() == 0);          // built when first wanted
    box.set_text("hello world");
    right_click(w, 20, 20);
    CHECK(menu->open() && w.focus() == &box && menu->menu().item_count() == 6);
    CHECK(!enabled(menu, "Cut") && !enabled(menu, "Copy") && !enabled(menu, "Delete") && !enabled(menu, "Paste") && enabled(menu, "Select All"));
    w.close_popup();
    CHECK(choose_context(w, *menu, 20, 20, "Select All") && box.selected_text().equals("hello world"));
    right_click(w, 20, 20);                                            // inside the selection: it stays
    CHECK(box.has_selection() && enabled(menu, "Cut") && enabled(menu, "Copy") && enabled(menu, "Delete") && !enabled(menu, "Paste"));
    w.close_popup();
    CHECK(choose_context(w, *menu, 20, 20, "Copy") && cb.get_text(&got) && got.view().equals("hello world") && box.text().equals("hello world"));
    press(w, 0x4A);                                                    // Home, then select "hello"
    for (int i = 0; i < 5; ++i) press(w, key::kRight, modifier::kLeftShift);
    right_click(w, 20, 20);                                            // inside the selection: it stays
    CHECK(box.selected_text().equals("hello"));
    w.close_popup();
    right_click(w, 10 + 4 + 8 * 8, 20);                                // outside it: the caret goes where the click is
    CHECK(!box.has_selection() && box.caret() == 8 && enabled(menu, "Paste"));
    w.close_popup();
    CHECK(choose_context(w, *menu, 10 + 4 + 8 * 8, 20, "Paste") && box.text().equals("hello wohello worldrld"));
    box.set_text("one two");
    press(w, key::kA, modifier::kLeftControl);
    CHECK(choose_context(w, *menu, 20, 20, "Cut") && box.text().empty() && cb.get_text(&got) && got.view().equals("one two"));
    box.set_text("abc");
    press(w, key::kA, modifier::kLeftControl);
    CHECK(choose_context(w, *menu, 20, 20, "Delete") && box.text().empty());
    box.set_text("fixed");
    box.set_read_only(true);
    press(w, key::kA, modifier::kLeftControl);
    right_click(w, 20, 20);
    CHECK(!enabled(menu, "Cut") && enabled(menu, "Copy") && !enabled(menu, "Delete") && !enabled(menu, "Paste"));
    w.close_popup();
    box.set_read_only(false);
    // Without a window clipboard, copy and paste still work inside the box.
    w.set_clipboard(nullptr);
    box.set_text("private");
    press(w, key::kA, modifier::kLeftControl);
    CHECK(choose_context(w, *menu, 20, 20, "Copy"));
    press(w, 0x4D);
    right_click(w, 20, 20);
    CHECK(enabled(menu, "Paste"));
    w.close_popup();
    CHECK(choose_context(w, *menu, 20, 20, "Paste") && box.text().equals("pprivaterivate"));   // at the caret the click set
    w.set_clipboard(&cb);
    // The keyboard: the Menu key opens it under the box.
    w.set_focus(&box);
    press(w, 0x65);
    CHECK(menu->open() && w.popup()->bounds().y >= 10 + 24);
    press(w, key::kEscape);
    CHECK(!menu->open());

    // The multi-line editor has the same menu.
    ContextMenu* emenu = ed.context_menu();
    CHECK(emenu != nullptr && emenu != menu);
    ed.set_text("alpha beta");
    CHECK(choose_context(w, *emenu, 20, 70, "Select All") && ed.has_selection());
    CHECK(choose_context(w, *emenu, 20, 70, "Cut") && ed.text().empty() && cb.get_text(&got) && got.view().equals("alpha beta"));
    right_click(w, 20, 70);
    CHECK(!enabled(emenu, "Cut") && !enabled(emenu, "Select All") && enabled(emenu, "Paste"));    // empty: nothing to select
    w.close_popup();
    CHECK(choose_context(w, *emenu, 20, 70, "Paste") && ed.text().equals("alpha beta"));
    ed.set_caret(0);
    right_click(w, 10 + 3 + 6 * 8, 70 + 4);                            // a click in the text moves the caret there
    CHECK(ed.caret() == 6 && !ed.has_selection());
    w.close_popup();
    ed.set_read_only(true);
    right_click(w, 20, 70);
    CHECK(!enabled(emenu, "Paste") && !enabled(emenu, "Delete"));
    w.close_popup();
    ed.set_read_only(false);
    w.render();
  }
  CHECK(a.live == 0);
}

static void test_application_context_menus() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/docs") == filesystem::Status::Ok);
    make_file(fs, "/a.txt", "abc");
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    String got(a);
    auto enabled = [&](ContextMenu& m, const char* item) { return m.find_item(item) && m.find_item(item)->enabled(); };

    // --- File explorer: a right click selects the item under the pointer; the menu follows the selection and the view.
    {
      desktop::FileExplorer ex(a);
      ex.set_file_system(&fs);
      CHECK(mgr.add_window(&ex));
      w.layout();
      Rect2D row;
      const Point o = ex.view().window_origin();
      CHECK(ex.view().item_rect(1, &row));                        // a.txt
      const int32_t fx = o.x + row.x + 30, fy = o.y + row.y + 5;
      right_click(w, fx, fy);
      ContextMenu& menu = ex.list_menu();
      CHECK(menu.open() && ex.view().selected_item() == 1 && enabled(menu, "Open") && enabled(menu, "Copy Path") && !enabled(menu, "Up One Level"));
      CHECK(!menu.find_item("Details") && menu.find_item("Properties"));   // (an item's menu has the item's commands; the views are in the folder's)
      w.close_popup();
      CHECK(choose_context(w, menu, fx, fy, "Copy Path") && cb.get_text(&got) && got.view().equals("/a.txt"));
      right_click(w, o.x + 200, o.y + 100);                       // an empty place: the folder's menu, which shows the view in use
      CHECK(menu.open() && menu.find_item("Details")->checked() && !menu.find_item("List")->checked());
      w.close_popup();
      CHECK(choose_context(w, menu, o.x + 200, o.y + 100, "Icons") && ex.view().view_mode() == ViewMode::Icons && ex.icons_item()->checked());
      CHECK(ex.view().item_rect(0, &row));
      CHECK(choose_context(w, menu, o.x + row.x + 20, o.y + row.y + 20, "Open") && ex.path().equals("/docs"));   // the folder, by its icon
      CHECK(choose_context(w, menu, o.x + 200, o.y + 100, "Details") && ex.view().view_mode() == ViewMode::Details);
      right_click(w, o.x + 200, o.y + 100);                       // an empty place: nothing is selected, so nothing to open
      CHECK(ex.view().selected_item() == -1 && !enabled(menu, "Open") && !enabled(menu, "Copy Path") && enabled(menu, "Up One Level"));
      w.close_popup();
      CHECK(choose_context(w, menu, o.x + 200, o.y + 100, "Up One Level") && ex.path().equals("/"));
      CHECK(choose_context(w, menu, o.x + 200, o.y + 100, "Refresh") && ex.view().item_count() == 2);
      // The address bar's menu.
      const Point bar = ex.address_bar().window_origin();
      CHECK(choose_context(w, ex.address_menu(), bar.x + 6, bar.y + 12, "Copy Address") && cb.get_text(&got) && got.view().equals("/") &&
            ex.status_label().text().equals("Copied the address."));
      CHECK(choose_context(w, ex.address_menu(), bar.x + 6, bar.y + 12, "Edit Address") && ex.address_bar().editing());
      press(w, key::kEscape);
      // From the keyboard, on the selected item.
      ex.view().select_item(0);
      w.set_focus(&ex.view());
      press(w, 0x65);
      CHECK(menu.open() && enabled(menu, "Open"));
      press(w, key::kEscape);
      CHECK(choose(w, ex.menu_bar(), "File", "Close"));
    }

    // --- Task manager: Copy Row.
    {
      desktop::ComputerManager tm(a);
      FakeMonitor mon;
      tm.set_monitor(&mon);
      CHECK(mgr.add_window(&tm));
      tm.update(1000000);
      w.layout();
      const Point o = tm.grid().window_origin();
      const Rect2D body = tm.grid().body_rect();
      const int32_t rx = o.x + body.x + 30, ry = o.y + body.y + 5 + DataGrid::kRowHeight;   // the second row
      right_click(w, o.x + 20, o.y + 5);                           // the header: nothing selected, nothing to copy
      CHECK(tm.grid_menu().open() && tm.grid().selected_row() == -1 && !enabled(tm.grid_menu(), "Copy Row"));
      w.close_popup();
      CHECK(choose_context(w, tm.grid_menu(), rx, ry, "Copy Row") && tm.grid().selected_row() >= 0 && cb.get_text(&got));
      CHECK(got.view().find('\t') != StringView::npos && got.view().find("idle") != StringView::npos);
      CHECK(choose(w, tm.menu_bar(), "File", "Exit"));
    }

    // --- Paint: the right button paints, except with the Select tool, where it opens the menu.
    {
      desktop::Paint paint(a);
      CHECK(mgr.add_window(&paint));
      w.layout();
      DrawingCanvas& c = paint.canvas();
      ContextMenu& menu = paint.canvas_menu();
      paint.palette().set_secondary(0xFF00FF00);
      right_click(w, pixel_point(c, 20, 20).x, pixel_point(c, 20, 20).y);
      CHECK(!menu.open() && !w.popup());
      drag(w, pixel_point(c, 20, 20), pixel_point(c, 30, 20), MouseButton::Right);
      CHECK(c.pixel(25, 20) == 0xFF00FF00 && !menu.open());      // painted with the secondary color
      paint.tools().select_tool(7);
      const Point at = pixel_point(c, 100, 100);
      right_click(w, at.x, at.y);
      CHECK(menu.open() && enabled(menu, "Undo") && !enabled(menu, "Redo") && !enabled(menu, "Cut") && !enabled(menu, "Delete") && enabled(menu, "Copy") && !enabled(menu, "Paste"));
      w.close_popup();
      c.select_rect(10, 10, 30, 30);
      CHECK(choose_context(w, menu, at.x, at.y, "Copy") && cb.has_image());
      right_click(w, at.x, at.y);
      CHECK(enabled(menu, "Cut") && enabled(menu, "Delete") && enabled(menu, "Paste"));
      w.close_popup();
      CHECK(choose_context(w, menu, at.x, at.y, "Delete") && c.pixel(25, 20) == 0xFF00FF00 && c.has_selection());
      CHECK(choose_context(w, menu, at.x, at.y, "Undo") && c.pixel(25, 20) == 0xFF00FF00);
      CHECK(choose_context(w, menu, at.x, at.y, "Select All") && c.has_selection() && c.selection().width == 640);
      CHECK(choose_context(w, menu, at.x, at.y, "Paste") && c.floating());
      CHECK(choose(w, paint.menu_bar(), "File", "Exit") && paint.save_question().showing());   // the picture was changed: closing asks first
      paint.save_question().alternate_button().click();
      CHECK(paint.manager() == nullptr);
    }
    w.render();
  }
  CHECK(a.live == 0);
}

// Where a program's window is: the tabbed window around it (a program is a tab of one), or the frame itself.
static void put(Frame* f, const Rect2D& r) { (f->host() ? f->host() : f)->set_bounds(r); }
static void put(Frame& f, const Rect2D& r) { put(&f, r); }

// Several windows of one program, and files dragged from one file explorer to another and onto an editor.
static Point item_point(allocators::IAllocator& a, desktop::FileExplorer& e, const char* name) {
  for (uint32_t i = 0; i < e.view().item_count(); ++i) {
    String text(a);
    e.view().item_text(i, 0, &text);
    Rect2D row;
    if (text.view().equals(name) && e.view().item_rect(i, &row)) {
      const Point o = e.view().window_origin();
      return {o.x + row.x + 30, o.y + row.y + 5};
    }
  }
  return {-1, -1};
}

static void test_desktop_multiple_windows() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/a.txt", "dragged");
    CHECK(fs.create_directory("/dest") == filesystem::Status::Ok);
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();

    // Every Start menu entry opens one more window; closing the extra ones destroys them.
    desktop::FileExplorer* ex1 = d.open_explorer();
    CHECK(ex1 == &d.explorer() && d.explorer_count() == 1);
    put(ex1, {0, 0, 380, 250});
    desktop::FileExplorer* ex2 = d.open_explorer();
    CHECK(ex2 && ex2 != ex1 && d.explorer_count() == 2 && d.windows().window_count() == 2);
    put(ex2, {400, 0, 380, 250});
    CHECK(ex2->open_folder("/dest"));
    put(d.open_text_editor(), {0, 270, 300, 300});
    desktop::Notepad* second = d.open_text_editor();
    CHECK(second != &d.notepad() && d.text_editor_count() == 2);
    put(second, {310, 270, 300, 300});
    w.layout();

    // Drag a.txt from the first explorer over to the second one: it moves into /dest, and both lists show it.
    const Point from = item_point(a, *ex1, "a.txt");
    CHECK(from.x >= 0);
    w.mouse_move(from.x, from.y);
    w.mouse_button(from.x, from.y, MouseButton::Left, true);
    w.mouse_move(from.x + 3, from.y);
    CHECK(!w.dragging());                                  // too short for a drag yet
    w.mouse_move(500, 150);
    CHECK(w.dragging() && w.drag_text().equals("/a.txt"));
    w.mouse_button(500, 150, MouseButton::Left, false);
    CHECK(!w.dragging());
    filesystem::DirectoryEntry entry;
    CHECK(fs.stat("/dest/a.txt", &entry) == filesystem::Status::Ok && fs.stat("/a.txt", &entry) == filesystem::Status::NotFound);
    CHECK(item_point(a, *ex1, "a.txt").x < 0 && item_point(a, *ex2, "a.txt").x >= 0);

    // Escape cancels a drag; dropping on a place that takes nothing does nothing.
    const Point back = item_point(a, *ex2, "a.txt");
    w.mouse_move(back.x, back.y);
    w.mouse_button(back.x, back.y, MouseButton::Left, true);
    w.mouse_move(back.x, back.y + 40);
    CHECK(w.dragging());
    KeyArgs esc;
    esc.usage = hardware::key::kEscape;
    w.key(esc);
    CHECK(!w.dragging());
    w.mouse_button(back.x, back.y + 40, MouseButton::Left, false);
    CHECK(fs.stat("/dest/a.txt", &entry) == filesystem::Status::Ok);

    // Dropped on the second text editor, the file opens there and nowhere else.
    w.mouse_move(back.x, back.y);
    w.mouse_button(back.x, back.y, MouseButton::Left, true);
    w.mouse_move(450, 400);
    CHECK(w.dragging());
    w.mouse_button(450, 400, MouseButton::Left, false);
    CHECK(second->path().equals("/dest/a.txt") && second->editor().text().equals("dragged") && d.notepad().path().empty());

    // A folder cannot be dropped into itself, and a name that is taken is not overwritten.
    CHECK(!ex1->move_into("/dest", "/dest"));
    make_file(fs, "/a.txt", "other");
    CHECK(!ex1->move_into("/a.txt", "/dest") && fs.stat("/a.txt", &entry) == filesystem::Status::Ok);

    // Opening a file from an explorer uses an editor that is empty, or opens a new one when all hold something.
    d.step(1000000);
    CHECK(d.text_editor_count() == 2);
    ex2->close();
    second->close();
    d.step(2000000);
    CHECK(d.explorer_count() == 1 && d.text_editor_count() == 1);
    CHECK(d.notice_dialog().showing());       // (the refused moves above said why) - besides it only the first explorer and editor remain
    CHECK(d.windows().window_count() == 3);
    CHECK(d.open_text_editor() != &d.notepad());
    CHECK(d.text_editor_count() == 2);
  }
  CHECK(a.live == 0);
}

// A filesystem that cannot rename, like two volumes: moving between folders has to copy, which shows the progress window.
class NoRenameFs final : public filesystem::IFileSystem {
 public:
  explicit NoRenameFs(filesystem::IFileSystem& inner) : inner_(inner) {}
  filesystem::FileSystemInfo info() const override { return inner_.info(); }
  filesystem::Status open_file(StringView p, filesystem::OpenMode m, UniquePointer<filesystem::IFile>* f) override { return inner_.open_file(p, m, f); }
  filesystem::Status open_directory(StringView p, UniquePointer<filesystem::IDirectory>* d) override { return inner_.open_directory(p, d); }
  filesystem::Status stat(StringView p, filesystem::DirectoryEntry* e) override { return inner_.stat(p, e); }
  filesystem::Status create_directory(StringView p) override { return inner_.create_directory(p); }
  filesystem::Status remove(StringView p) override { return inner_.remove(p); }
  filesystem::Status rename(StringView, StringView) override { return filesystem::Status::Unsupported; }
  filesystem::Status flush() override { return inner_.flush(); }

 private:
  filesystem::IFileSystem& inner_;
};

struct ProgressLog {
  int files = 0, chunks = 0;
  uint64_t last_done = 0, last_total = 0;
  static void on_file(void* c, StringView, uint64_t, uint64_t) { ++static_cast<ProgressLog*>(c)->files; }
  static void on_bytes(void* c, uint64_t done, uint64_t total) {
    auto* l = static_cast<ProgressLog*>(c);
    ++l->chunks;
    l->last_done = done;
    l->last_total = total;
  }
};

static void test_copy_progress() {
  TestAllocator a;
  {
    filesystem::RamFileSystem ram(a);
    NoRenameFs fs(ram);
    CHECK(ram.create_directory("/top") == filesystem::Status::Ok && ram.create_directory("/top/src") == filesystem::Status::Ok);
    CHECK(ram.create_directory("/dest") == filesystem::Status::Ok);
    make_file(ram, "/top/src/a.txt", "hello");
    make_file(ram, "/top/src/b.txt", "world!!");
    filesystem::DirectoryEntry entry;

    // The transfer engine: measures, reports each file and the bytes, and stops when told to.
    {
      desktop::FileTransfer t(a, fs);
      ProgressLog log;
      t.set_callbacks(&ProgressLog::on_file, &ProgressLog::on_bytes, &log);
      CHECK(t.measure("/top/src") == filesystem::Status::Ok && t.files_total() == 2 && t.bytes_total() == 12);
      CHECK(t.copy("/top/src", "/copy") == filesystem::Status::Ok && log.files == 2 && log.chunks == 2 && log.last_done == 12 && log.last_total == 12);
      CHECK(fs.stat("/copy/b.txt", &entry) == filesystem::Status::Ok && entry.size == 7);
      bool stop = true;
      t.set_cancel_flag(&stop);
      CHECK(t.copy("/top/src", "/copy2") == desktop::FileTransfer::kCancelled);
      CHECK(desktop::FileTransfer::remove_tree(a, fs, "/copy") == filesystem::Status::Ok && fs.stat("/copy", &entry) == filesystem::Status::NotFound);
    }

    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();
    desktop::FileExplorer* ex1 = d.open_explorer();
    put(ex1, {0, 0, 380, 250});
    desktop::FileExplorer* ex2 = d.open_explorer();
    put(ex2, {400, 0, 380, 250});
    CHECK(ex1->open_folder("/top") && ex2->open_folder("/dest"));
    w.layout();

    // Dragging a folder to the other explorer copies it with the progress window, then removes the original; both explorers are refreshed.
    const Point from = item_point(a, *ex1, "src");
    CHECK(from.x >= 0);
    w.mouse_move(from.x, from.y);
    w.mouse_button(from.x, from.y, MouseButton::Left, true);
    w.mouse_move(500, 150);
    w.mouse_button(500, 150, MouseButton::Left, false);
    desktop::CopyProgressDialog& progress = d.copy_progress();
    CHECK(progress.wait_until_idle(1000000) && !progress.busy() && progress.manager() == nullptr);
    CHECK(progress.result() == filesystem::Status::Ok && progress.message().empty());
    CHECK(progress.bar().value() == 12 && progress.bar().maximum() == 12 && progress.bar().percent() == 100);
    CHECK(progress.heading_label().text().first(7).equals("Removin") || progress.heading_label().text().first(6).equals("Moving"));
    CHECK(fs.stat("/dest/src/b.txt", &entry) == filesystem::Status::Ok && fs.stat("/top/src", &entry) == filesystem::Status::NotFound);
    CHECK(item_point(a, *ex1, "src").x < 0 && item_point(a, *ex2, "src").x >= 0);

    // A copy that fails reports it in a notice and leaves no half copy behind.
    CHECK(ram.create_directory("/top/src") == filesystem::Status::Ok);
    make_file(ram, "/top/src/c.txt", "x");
    CHECK(!ex1->move_into("/top/src", "/dest") && !d.copy_progress().busy());   // the name is taken
    CHECK(d.notice_dialog().showing());
  }
  CHECK(a.live == 0);
}

// The terminal: the shell's commands, typing on the command line, and dropping a folder on the window.
static bool terminal_shows(desktop::Terminal& t, const char* text) {
  for (uint32_t i = 0; i < t.view().line_count(); ++i)
    if (t.view().line(i).find(StringView(text)) != StringView::npos) return true;
  return false;
}

static void test_terminal() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/docs") == filesystem::Status::Ok && fs.create_directory("/docs/deep") == filesystem::Status::Ok);
    make_file(fs, "/docs/a.txt", "alpha");
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();
    desktop::Terminal* t = d.open_terminal();
    CHECK(t == &d.terminal() && d.terminal_count() == 1);
    desktop::Terminal* other = d.open_terminal();
    CHECK(other != t && d.terminal_count() == 2);
    put(other, {0, 320, 300, 200});
    put(t, {400, 0, 380, 300});
    w.layout();

    // Commands, typed with the keyboard on the line; the prompt shows the folder.
    CHECK(t->view().prompt().equals("/> "));
    auto type = [&](const char* text) {
      w.set_focus(&t->view());
      for (const char* c = text; *c; ++c) {
        KeyArgs k;
        k.character = *c;
        w.key(k);
      }
      KeyArgs enter;
      enter.usage = hardware::key::kEnter;
      w.key(enter);
    };
    type("cd docs");
    CHECK(t->shell().cwd().equals("/docs") && t->view().prompt().equals("/docs> ") && t->title().equals("Terminal - /docs"));
    type("ls -l");
    CHECK(terminal_shows(*t, "deep/") && terminal_shows(*t, "a.txt"));
    type("cat a.txt");
    CHECK(terminal_shows(*t, "alpha"));
    type("mkdir \"two words\"");
    type("cp a.txt \"two words\"");
    filesystem::DirectoryEntry entry;
    CHECK(fs.stat("/docs/two words/a.txt", &entry) == filesystem::Status::Ok);
    type("mv a.txt deep/b.txt");
    CHECK(fs.stat("/docs/deep/b.txt", &entry) == filesystem::Status::Ok && fs.stat("/docs/a.txt", &entry) == filesystem::Status::NotFound);
    type("cd ../docs/deep/..");
    CHECK(t->shell().cwd().equals("/docs"));
    type("cd nowhere");
    CHECK(terminal_shows(*t, "cd: nowhere: not found") && t->shell().cwd().equals("/docs"));
    type("rm deep");
    CHECK(terminal_shows(*t, "rm: deep: that is a folder") && fs.stat("/docs/deep", &entry) == filesystem::Status::Ok);
    type("rm -r deep");
    CHECK(fs.stat("/docs/deep", &entry) == filesystem::Status::NotFound);
    type("nonsense");
    CHECK(terminal_shows(*t, "nonsense: command not found"));
    // History: Up brings the last command back.
    KeyArgs up;
    up.usage = hardware::key::kUp;
    w.key(up);
    CHECK(t->view().input().equals("nonsense"));
    t->view().set_input(StringView());
    type("clear");
    CHECK(t->view().line_count() == 1);

    // A folder dragged from a file explorer to the terminal becomes the current folder; a file puts its path on the line.
    t->shell().change_directory("/");
    desktop::FileExplorer* ex = d.open_explorer();
    put(ex, {0, 0, 380, 300});
    CHECK(ex->open_folder("/docs"));
    make_file(fs, "/docs/note.txt", "n");
    ex->refresh();
    w.layout();
    const Point folder = item_point(a, *ex, "two words");
    CHECK(folder.x >= 0);
    w.mouse_move(folder.x, folder.y);
    w.mouse_button(folder.x, folder.y, MouseButton::Left, true);
    w.mouse_move(550, 150);
    w.mouse_button(550, 150, MouseButton::Left, false);
    CHECK(t->shell().cwd().equals("/docs/two words") && terminal_shows(*t, "cd \"/docs/two words\""));
    const Point file = item_point(a, *ex, "note.txt");
    w.mouse_move(file.x, file.y);
    w.mouse_button(file.x, file.y, MouseButton::Left, true);
    w.mouse_move(550, 150);
    w.mouse_button(550, 150, MouseButton::Left, false);
    CHECK(t->view().input().equals("/docs/note.txt "));

    // Save Output As writes the screen text to a file; exit closes the window.
    CHECK(t->save_output("/out.log") && fs.stat("/out.log", &entry) == filesystem::Status::Ok && entry.size > 10);
    t->view().set_input(StringView());
    type("exit");
    d.step(1000000);
    CHECK(d.terminal_count() == 1);
  }
  CHECK(a.live == 0);
}

// The dock buttons in the title bar snap a window to a half of the desktop area, and the same button again puts it back.
static void test_dock_buttons() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    Frame f(a), dialog(a), fixed(a);
    f.set_bounds({100, 80, 300, 200});
    dialog.set_bounds({10, 10, 200, 100});
    dialog.set_maximize_enabled(false);
    dialog.set_in_taskbar(false);      // (a program's dialog: an owned window)
    fixed.set_bounds({420, 400, 300, 160});      // (clear of f's title bar, which the clicks below press)
    fixed.set_maximize_enabled(false);
    fixed.set_resizable(false);        // (an application window of a fixed size, such as a Windows program's launcher)
    CHECK(mgr.add_window(&f) && mgr.add_window(&dialog) && mgr.add_window(&fixed));
    w.layout();
    CHECK(f.dock_enabled() && !dialog.dock_enabled() && fixed.dock_enabled());
    CHECK(fixed.part_at(fixed.button_rect(Frame::Part::Tile).x + 2, fixed.button_rect(Frame::Part::Tile).y + 2) == Frame::Part::Tile);
    CHECK(dialog.part_at(dialog.button_rect(Frame::Part::DockLeft).x + 2, dialog.button_rect(Frame::Part::DockLeft).y + 2) != Frame::Part::DockLeft);
    auto press = [&](Frame::Part part) {
      const Rect2D r = f.button_rect(part);
      const Point o = f.window_origin();
      click(w, o.x + r.x + r.width / 2, o.y + r.y + r.height / 2);
    };
    // Left to right: the four dock buttons, then Minimize, Maximize, Close.
    CHECK(f.button_rect(Frame::Part::DockLeft).x < f.button_rect(Frame::Part::DockRight).x && f.button_rect(Frame::Part::DockBottom).x < f.button_rect(Frame::Part::Minimize).x);
    press(Frame::Part::DockLeft);
    CHECK(f.docked() == Frame::Dock::Left && f.bounds().x == 0 && f.bounds().y == 0 && f.bounds().width == 400 && f.bounds().height == 600);
    press(Frame::Part::DockRight);
    CHECK(f.docked() == Frame::Dock::Right && f.bounds().x == 400 && f.bounds().width == 400 && f.bounds().height == 600);
    press(Frame::Part::DockTop);
    CHECK(f.docked() == Frame::Dock::Top && f.bounds().x == 0 && f.bounds().width == 800 && f.bounds().height == 300);
    press(Frame::Part::DockBottom);
    CHECK(f.docked() == Frame::Dock::Bottom && f.bounds().y == 300 && f.bounds().width == 800 && f.bounds().height == 300);
    press(Frame::Part::DockBottom);   // again: back to where it was before the first docking
    CHECK(f.docked() == Frame::Dock::None && f.bounds().x == 100 && f.bounds().y == 80 && f.bounds().width == 300 && f.bounds().height == 200);
    // Dragging by the title bar frees a docked window; maximize then restore returns to the undocked size.
    f.dock(Frame::Dock::Left);
    const Point o = f.window_origin();
    w.mouse_move(o.x + 20, o.y + 10);
    w.mouse_button(o.x + 20, o.y + 10, MouseButton::Left, true);
    w.mouse_move(o.x + 120, o.y + 60);
    w.mouse_button(o.x + 120, o.y + 60, MouseButton::Left, false);
    CHECK(f.docked() == Frame::Dock::None && f.bounds().x == 100);
    f.dock(Frame::Dock::Right);
    f.maximize();
    CHECK(f.state() == Frame::State::Maximized && f.docked() == Frame::Dock::None);
    f.maximize();
    CHECK(f.state() == Frame::State::Normal && f.bounds().x == 100 && f.bounds().width == 400);
    dialog.dock(Frame::Dock::Left);
    CHECK(dialog.docked() == Frame::Dock::None);
    // A window that cannot be resized keeps its size, in the middle of the half; the same button puts it back.
    fixed.dock(Frame::Dock::Left);
    CHECK(fixed.docked() == Frame::Dock::Left && fixed.bounds().x == 50 && fixed.bounds().y == 220 && fixed.bounds().width == 300 && fixed.bounds().height == 160);
    fixed.dock(Frame::Dock::Bottom);
    CHECK(fixed.docked() == Frame::Dock::Bottom && fixed.bounds().x == 250 && fixed.bounds().y == 370 && fixed.bounds().width == 300);
    w.layout();      // (a layout keeps it there)
    CHECK(fixed.bounds().x == 250 && fixed.bounds().y == 370 && fixed.bounds().height == 160);
    fixed.dock(Frame::Dock::Bottom);
    CHECK(fixed.docked() == Frame::Dock::None && fixed.bounds().x == 420 && fixed.bounds().y == 400);
    // A narrow window whose title bar has no room for them shows no dock buttons (they would cover the title), though it can still be docked.
    fixed.set_bounds({50, 50, 120, 80});
    CHECK(fixed.part_at(fixed.button_rect(Frame::Part::DockLeft).x + 2, fixed.button_rect(Frame::Part::DockLeft).y + 2) != Frame::Part::DockLeft);
  }
  CHECK(a.live == 0);
}

// Alt+Tab goes through the open windows, Shift+Alt+Tab backwards, and the Super key opens and closes the Start menu.
static void test_desktop_shortcuts() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.open_text_editor();
    d.open_paint();
    d.open_explorer();
    d.window().layout();
    Window& w = d.window();
    gui::WindowManager& m = d.windows();
    Frame* e = &d.notepad();
    Frame* p = &d.paint();
    Frame* x = &d.explorer();
    CHECK(m.active() == x->host());
    auto press = [&](uint8_t usage, uint8_t modifiers) {
      KeyArgs k;
      k.usage = usage;
      k.modifiers = modifiers;
      w.key(k);
    };
    const uint8_t alt = hardware::modifier::kLeftAlt, shift = hardware::modifier::kLeftShift;
    press(hardware::key::kTab, alt);
    CHECK(m.active() == e->host() && m.stacking_index(e->host()) == 2);
    press(hardware::key::kTab, alt);
    CHECK(m.active() == p->host());
    press(hardware::key::kTab, alt);
    CHECK(m.active() == x->host());                                   // all the way round
    press(hardware::key::kTab, alt | shift);
    CHECK(m.active() == p->host());                                   // backwards: the window behind the front one
    press(hardware::key::kTab, alt | shift);
    CHECK(m.active() == e->host());
    // A minimized window is brought back by going forwards to it.
    e->minimize();
    CHECK(e->state() == Frame::State::Minimized);
    for (int i = 0; i < 3 && e->state() == Frame::State::Minimized; ++i) press(hardware::key::kTab, alt);
    CHECK(e->state() == Frame::State::Normal && m.active() == e->host());
    // Tab without Alt is still an ordinary key.
    Frame* before = m.active();
    press(hardware::key::kTab, 0);
    CHECK(m.active() == before);

    CHECK(!d.start_button().open());
    press(hardware::key::kLeftGui, hardware::modifier::kLeftGui);
    CHECK(d.start_button().open() && w.popup() != nullptr);
    press(hardware::key::kRightGui, hardware::modifier::kRightGui);
    CHECK(!d.start_button().open() && w.popup() == nullptr);
    // A modal dialog keeps both to itself.
    d.ask_shut_down();
    press(hardware::key::kLeftGui, hardware::modifier::kLeftGui);
    CHECK(!d.start_button().open());
  }
  CHECK(a.live == 0);
}

struct FakeBacklight final : hardware::IBacklight {
  uint8_t level = 50;
  bool refuse = false;
  const char* name() const override { return "fake backlight"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t steps() const override { return 11; }
  bool percent(uint8_t* out) override { *out = level; return true; }
  bool set_percent(uint8_t p) override { if (refuse) return false; level = p; return true; }
};

// The function row: volume, mute and brightness keys act on the mixer and the backlight and are not passed on; without a backlight the brightness keys do nothing.
static void test_desktop_media_keys() {
  namespace key = hardware::key;
  TestAllocator a;
  FakeDevice dev;
  FakeBacklight light;
  {
    audio::AudioMixer mixer(dev, a);
    CHECK(mixer.initialize());
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_media_services(&mixer, nullptr, nullptr);
    d.window().layout();
    Window& w = d.window();
    auto press = [&](uint8_t usage) { KeyArgs k; k.usage = usage; w.key(k); };
    // volume
    mixer.set_master_volume(50);
    press(key::kVolumeUp);
    CHECK(dev.vol == 56 && d.toasts().count() == 1);
    press(key::kVolumeUp);
    CHECK(dev.vol == 62 && d.toasts().count() == 1);                            // (the notice is replaced, not stacked)
    press(key::kVolumeDown);
    CHECK(dev.vol == 56);
    mixer.set_master_volume(97);
    press(key::kVolumeUp);
    CHECK(dev.vol == 100);
    mixer.set_master_volume(3);
    press(key::kVolumeDown);
    CHECK(dev.vol == 0);
    press(key::kMute);
    CHECK(dev.mute);
    press(key::kMute);
    CHECK(!dev.mute);
    press(key::kMute);
    press(key::kVolumeUp);                                                      // louder ends the mute
    CHECK(!dev.mute && dev.vol == 6);
    // brightness
    press(key::kBrightnessUp);
    CHECK(light.level == 50);                                                   // (no backlight yet)
    d.set_backlight(&light);
    press(key::kBrightnessUp);
    CHECK(light.level == 60);
    press(key::kBrightnessDown);
    press(key::kBrightnessDown);
    CHECK(light.level == 40);
    light.level = 95;
    press(key::kBrightnessUp);
    CHECK(light.level == 100);
    light.level = 5;
    press(key::kBrightnessDown);
    CHECK(light.level == 0);
    light.refuse = true;
    light.level = 30;
    CHECK(!d.adjust_brightness(10) && light.level == 30);
    // the lid: the backlight goes out and comes back at its level; the keys do nothing meanwhile
    light.refuse = false;
    light.level = 70;
    d.set_display_blanked(true);
    CHECK(light.level == 0 && d.display_blanked());
    press(key::kBrightnessUp);
    CHECK(light.level == 0);
    d.set_display_blanked(true);
    d.set_display_blanked(false);
    CHECK(light.level == 70 && !d.display_blanked());
    d.set_display_blanked(false);
    CHECK(light.level == 70);
    light.level = 30;
    // the keys work over a dialog as well
    d.ask_shut_down();
    light.refuse = false;
    press(key::kBrightnessUp);
    CHECK(light.level == 40);
    // ordinary keys are not taken
    CHECK(!d.handle_media_key(key::kTab) && !d.handle_media_key(4));
    CHECK(!d.handle_media_key(key::kMediaNext) && !d.handle_media_key(key::kMediaPrevious));          // (the player is not open: the keys are left alone)
    CHECK(desktop::Playlist::folder_of("/a/b/c.mp3").equals("/a/b") && desktop::Playlist::folder_of("/c.mp3").equals("/") && desktop::Playlist::folder_of("c.mp3").empty());
    mixer.stop_service();
  }
  CHECK(a.live == 0);
}

// Clicking a path in the terminal's output opens a folder in a file explorer and a file in the program for it.
// A launcher that runs a script instead of a program: it prints, then "types" at the keyboard while the terminal thinks a program is running.
struct ScriptedLauncher final : desktop::IProgramLauncher {
  Window* window = nullptr;
  desktop::Terminal* terminal = nullptr;
  std::string received;          // what reached the program as input
  int interrupts = 0, ends = 0, runs = 0;
  bool can_run = true;
  std::string seen_path, seen_args, seen_cwd;
  desktop::ProgramOutcome::Kind result = desktop::ProgramOutcome::Kind::Exited;
  uint32_t code = 0;
  struct Control final : desktop::IProgramControl {
    ScriptedLauncher* owner;
    void send_input(StringView text) override { owner->received += std::string(text.data(), text.size()); }
    void end_input() override { ++owner->ends; }
    void interrupt() override { ++owner->interrupts; }
  } control;
  void key(char c, uint8_t modifiers = 0) {
    KeyArgs k;
    k.character = c;
    k.modifiers = modifiers;
    if (modifiers & hardware::modifier::kControl) k.usage = hardware::key::kA + (c - 'a');
    window->key(k);
  }
  void type_line(const char* text) {
    for (const char* c = text; *c; ++c) key(*c);
    KeyArgs enter;
    enter.usage = hardware::key::kEnter;
    window->key(enter);
  }
  void run(const desktop::ProgramLaunch& launch, desktop::IProgramSink& sink, desktop::ProgramOutcome* outcome) override {
    ++runs;
    seen_path.assign(launch.path.data(), launch.path.size());
    seen_cwd.assign(launch.working_directory.data(), launch.working_directory.size());
    seen_args.clear();
    for (const StringView& a : launch.arguments) seen_args += "[" + std::string(a.data(), a.size()) + "]";
    control.owner = this;
    sink.program_started(&control);
    sink.program_output("program says hi\n");
    window->set_focus(&terminal->view());
    CHECK(terminal->view().input_redirected() && terminal->view().prompt().empty());
    type_line("first line");
    key('x');
    key('c', hardware::modifier::kControl);      // Ctrl+C: stops the program, the half-typed line is dropped
    key('d', hardware::modifier::kControl);      // Ctrl+D: end of input
    type_line("second line");
    sink.program_ended();
    outcome->kind = result;
    outcome->exit_code = code;
    outcome->message.assign(can_run ? "" : "it did not start");
  }
};

static void test_terminal_programs() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/bin") == filesystem::Status::Ok);
    make_file(fs, "/bin/tool", "\x7F" "ELF\x02\x01\x01");
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();
    desktop::Terminal* t = d.open_terminal();
    put(t, {0, 0, 600, 400});
    w.layout();
    t->view().clear();
    ScriptedLauncher launcher;
    launcher.window = &w;
    launcher.terminal = t;

    // (Without a launcher the shell reports a program as unsupported, with a notice that takes the keyboard: see ProgramHostTest for that path.)
    d.set_program_launcher(&launcher);
    t->run("/bin/tool a \"b c\"");
    CHECK(launcher.runs == 1 && launcher.seen_path == "/bin/tool" && launcher.seen_args == "[a][b c]" && launcher.seen_cwd == "/");
    CHECK(launcher.received == "first line\nsecond line\n");        // Enter sends lines; the Ctrl+C dropped the "x"
    CHECK(launcher.interrupts == 1 && launcher.ends == 1);
    CHECK(!t->view().input_redirected() && t->view().prompt().equals("/> "));         // the prompt is back
    std::string text;
    {
      String all(a);
      t->view().text(&all);
      text.assign(all.view().data(), all.view().size());
    }
    CHECK(text.find("program says hi") != std::string::npos && text.find("first line") != std::string::npos && text.find("^C") != std::string::npos);
    CHECK(text.find("exit code") == std::string::npos);       // a clean exit says nothing

    // How the end is reported.
    launcher.code = 3;
    t->run("/bin/tool");
    String all(a);
    t->view().text(&all);
    CHECK(all.view().find(StringView("[exit code 3]")) != StringView::npos);
    launcher.result = desktop::ProgramOutcome::Kind::CouldNotRun;
    launcher.can_run = false;
    t->run("/bin/tool");
    all.clear();
    t->view().text(&all);
    CHECK(all.view().find(StringView("/bin/tool: it did not start")) != StringView::npos);
    launcher.result = desktop::ProgramOutcome::Kind::Interrupted;
    const uint32_t lines = t->view().line_count();
    t->run("/bin/tool");
    all.clear();
    t->view().text(&all);
    CHECK(all.view().find(StringView("[exit"), all.view().rfind('\n') > 40 ? all.view().rfind('\n') - 40 : 0) == StringView::npos);
    (void)lines;

    // With no program running, Enter submits to the shell again.
    CHECK(!t->view().input_redirected());
    w.set_focus(&t->view());
    launcher.type_line("echo back to the shell");
    all.clear();
    t->view().text(&all);
    CHECK(all.view().find(StringView("back to the shell")) != StringView::npos);
  }
  CHECK(a.live == 0);
}

static void test_terminal_links() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/docs") == filesystem::Status::Ok && fs.create_directory("/docs/deep") == filesystem::Status::Ok);
    make_file(fs, "/docs/a.txt", "alpha");
    make_file(fs, "/docs/pic.bmp", "x");
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();
    desktop::Terminal* t = d.open_terminal();
    put(t, {300, 0, 480, 500});
    t->view().clear();
    w.layout();
    t->run("cd docs");
    t->run("ls");
    t->run("echo see /docs/deep, or \"/docs/a.txt\" plain");
    w.layout();
    // The click point of the first occurrence of `text` in the output (nothing is scrolled: it all fits).
    auto point_of = [&](const char* text) {
      for (uint32_t i = 0; i < t->view().line_count(); ++i) {
        const uint64_t at = t->view().line(i).find(StringView(text));
        if (at == StringView::npos) continue;
        const Point o = t->view().window_origin();
        return Point{o.x + gui::TerminalView::kMargin + static_cast<int32_t>(at) * 8 + 4, o.y + gui::TerminalView::kMargin + static_cast<int32_t>(i) * 16 + 6};
      }
      return Point{-1, -1};
    };
    // Words that are no path do nothing, and nothing is underlined for them.
    Point p = point_of("plain");
    CHECK(p.x >= 0);
    click(w, p.x, p.y);
    CHECK(d.explorer_count() == 0 && d.text_editor_count() == 0);
    // A folder in the output of ls (relative to the current folder) opens in a file explorer at that folder.
    p = point_of("deep/");
    CHECK(p.x >= 0);
    w.mouse_move(p.x, p.y);
    uint64_t line, from, to;
    String word(a);
    CHECK(t->view().link_at(p.x - t->view().window_origin().x, p.y - t->view().window_origin().y, &line, &from, &to, &word) && word.view().equals("deep/"));
    click(w, p.x, p.y);
    CHECK(d.explorer_count() == 1 && d.explorer().path().equals("/docs/deep"));
    // An absolute path with punctuation behind it, and a quoted one. (The explorer is moved aside: it opened over the terminal.)
    put(d.explorer(), {0, 520, 200, 80});
    w.layout();
    p = point_of("/docs/deep,");
    click(w, p.x, p.y);
    CHECK(d.explorer_count() == 1 && d.explorer().path().equals("/docs/deep"));
    // A picture opens in Paint (a relative name counts from the folder the terminal is in now).
    p = point_of("pic.bmp");
    CHECK(p.x >= 0);
    click(w, p.x, p.y);
    CHECK(d.paint_count() == 1);
    if (d.notice_dialog().showing()) d.notice_dialog().ok_button().click();   // (the file is not a real picture)
    put(d.paint(), {0, 520, 200, 80});
    t->run("cd ..");
    w.layout();
    p = point_of("/docs/a.txt");
    CHECK(p.x >= 0);
    click(w, p.x + 8, p.y);
    CHECK(d.text_editor_count() == 1 && d.notepad().path().equals("/docs/a.txt") && d.notepad().editor().text().equals("alpha"));
    // Dragging across text is not a click.
    d.notepad().close();
    p = point_of("/docs/a.txt");
    w.mouse_move(p.x, p.y);
    w.mouse_button(p.x, p.y, MouseButton::Left, true);
    w.mouse_move(p.x + 40, p.y);
    w.mouse_button(p.x + 40, p.y, MouseButton::Left, false);
    CHECK(d.text_editor_count() == 0);
  }
  CHECK(a.live == 0);
}

// Every program is a tab of a tabbed window: "+" opens another tab, tabs are dragged between windows and out of them, closed, and reordered.
static Point tab_point(Frame* host, uint32_t index, int32_t dx = 20) {
  auto* h = static_cast<gui::TabFrame*>(host);
  const Rect2D r = h->tab_rect(index);
  const Point o = h->window_origin();
  return {o.x + r.x + dx, o.y + r.y + static_cast<int32_t>(r.height) / 2};
}

static void test_tabs() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();
    gui::WindowManager& m = d.windows();

    // A program opens in a window with one tab; the window's title is the tab's.
    desktop::Notepad* n1 = d.open_text_editor();
    auto* h1 = static_cast<gui::TabFrame*>(n1->host());
    CHECK(h1 && n1->embedded() && h1->tab_count() == 1 && h1->selected() == n1 && m.window_count() == 1);
    CHECK(h1->title().equals(n1->title()) && n1->manager() == &m && n1->state() == Frame::State::Normal && n1->active());
    put(h1, {20, 20, 480, 300});
    w.layout();

    // The tab fills the area under the strip.
    CHECK(n1->bounds().y >= gui::TabFrame::kStripHeight && n1->visible());

    // Editing changes the title: the tab strip and the window follow.
    d.notepad().editor().set_text("x");
    d.notepad().open_file("/nothing");   // fails with a notice, harmless
    if (d.notice_dialog().showing()) d.notice_dialog().ok_button().click();
    make_file(fs, "/f.txt", "file");
    CHECK(d.notepad().open_file("/f.txt") && h1->title().equals(d.notepad().title()));

    // "+": a second text editor tab in the same window; the new one is selected, the old one hidden.
    const Rect2D plus = h1->new_tab_button_rect();
    const Point po = h1->window_origin();
    click(w, po.x + plus.x + 8, po.y + plus.y + 6);
    CHECK(h1->tab_count() == 2 && m.window_count() == 1 && d.text_editor_count() == 2);
    desktop::Notepad* n2 = static_cast<desktop::Notepad*>(h1->tab_at(1));
    CHECK(n2 != n1 && h1->selected() == n2 && n2->visible() && !n1->visible() && n2->app_kind() == n1->app_kind());
    CHECK(h1->title().equals(n2->title()));
    // Clicking the first tab shows it again.
    Point tp = tab_point(h1, 0);
    click(w, tp.x, tp.y);
    CHECK(h1->selected() == n1 && n1->visible() && !n2->visible());
    // Ctrl+T and Ctrl+Tab.
    KeyArgs ct;
    ct.usage = hardware::key::kA + 19;
    ct.modifiers = hardware::modifier::kLeftControl;
    w.set_focus(&n1->editor());
    w.key(ct);
    CHECK(h1->tab_count() == 3);
    KeyArgs next;
    next.usage = hardware::key::kTab;
    next.modifiers = hardware::modifier::kLeftControl;
    w.key(next);
    CHECK(h1->selected() == h1->tab_at(0));

    // Dragging the third tab out of the window onto the desktop makes a window of its own.
    Frame* third = h1->tab_at(2);
    tp = tab_point(h1, 2);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    w.mouse_move(tp.x + 100, tp.y + 300);
    CHECK(w.dragging());
    w.mouse_button(tp.x + 100, tp.y + 300, MouseButton::Left, false);
    CHECK(m.window_count() == 2 && h1->tab_count() == 2 && third->host() && third->host() != h1);
    auto* h2 = static_cast<gui::TabFrame*>(third->host());
    CHECK(h2->tab_count() == 1 && h2->selected() == third && h2->manager() == &m && third->manager() == &m);
    put(h2, {520, 20, 440, 300});
    w.layout();

    // A window with a single tab cannot be torn off: nothing happens (the window itself is dragged by its title bar).
    tp = tab_point(h2, 0);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    w.mouse_move(tp.x + 20, tp.y + 200);
    w.mouse_button(tp.x + 20, tp.y + 200, MouseButton::Left, false);
    CHECK(m.window_count() == 2 && h2->tab_count() == 1);

    // Dropping a tab on another window's strip moves it there, at the place it was let go.
    Frame* moved = h1->tab_at(1);
    tp = tab_point(h1, 1);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    Point strip = tab_point(h2, 0, 4);   // the left half of the only tab: before it
    w.mouse_move(strip.x + 30, strip.y);
    w.mouse_move(strip.x, strip.y);
    CHECK(w.dragging());
    w.mouse_button(strip.x, strip.y, MouseButton::Left, false);
    CHECK(h1->tab_count() == 1 && h2->tab_count() == 2 && h2->tab_at(0) == moved && h2->tab_at(1) == third && h2->selected() == moved);
    CHECK(moved->host() == h2 && moved->manager() == &m && h2->title().equals(moved->title()));

    // Reordering inside a strip.
    tp = tab_point(h2, 0);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    const Point end = tab_point(h2, 1, 120);
    w.mouse_move(end.x, end.y);
    w.mouse_button(end.x, end.y, MouseButton::Left, false);
    CHECK(h2->tab_at(0) == third && h2->tab_at(1) == moved);

    // Moving the last tab of a window into another closes the emptied window.
    Frame* only = h1->tab_at(0);
    tp = tab_point(h1, 0);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    strip = tab_point(h2, 1, 100);
    w.mouse_move(strip.x + 40, strip.y);
    w.mouse_move(strip.x, strip.y);
    w.mouse_button(strip.x, strip.y, MouseButton::Left, false);
    CHECK(h2->tab_count() == 3 && only->host() == h2 && m.window_count() == 1 && h1->manager() == nullptr);

    // Escape cancels a drag.
    tp = tab_point(h2, 1);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    w.mouse_move(tp.x, tp.y + 250);
    CHECK(w.dragging());
    KeyArgs esc;
    esc.usage = hardware::key::kEscape;
    w.key(esc);
    w.mouse_button(tp.x, tp.y + 250, MouseButton::Left, false);
    CHECK(h2->tab_count() == 3 && m.window_count() == 1);

    // Closing: the close button of a tab, then the last tab closes the window; extra editors are cleaned up.
    d.step(1000000);
    while (h2->tab_count() > 1) {
      const Rect2D c = h2->close_rect(h2->tab_count() - 1);
      const Point o = h2->window_origin();
      click(w, o.x + c.x + 5, o.y + c.y + 5);
    }
    CHECK(h2->tab_count() == 1 && m.window_count() == 1);
    Frame* last = h2->tab_at(0);
    const Rect2D c = h2->close_rect(0);
    const Point o = h2->window_origin();
    click(w, o.x + c.x + 5, o.y + c.y + 5);
    CHECK(m.window_count() == 0 && last->host() == nullptr && last->manager() == nullptr);
    d.step(2000000);
    CHECK(d.text_editor_count() == 0);
    // Everything can be opened again afterwards.
    CHECK(d.open_text_editor() && d.text_editor_count() == 1 && m.window_count() == 1);

    // Closing a window closes its tabs; a program closing itself (File > Close) closes only its tab.
    gui::TabFrame* h3 = static_cast<gui::TabFrame*>(d.open_terminal()->host());
    d.open_terminal(h3);
    CHECK(h3->tab_count() == 2 && d.terminal_count() == 2);
    h3->tab_at(1)->close();
    CHECK(h3->tab_count() == 1 && d.terminal_count() == 1);
    d.open_terminal(h3);
    h3->close();
    CHECK(h3->manager() == nullptr && d.terminal_count() == 0 && h3->tab_count() == 0);
    d.step(3000000);
    CHECK(d.terminal_count() == 0);
  }
  CHECK(a.live == 0);
}

// The tile button arranges the windows in a 2x2 grid; pressed again by a tiled window it puts them all back.
static void test_tile_button() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    Frame f[6] = {Frame(a), Frame(a), Frame(a), Frame(a), Frame(a), Frame(a)};
    Frame dialog(a);
    dialog.set_maximize_enabled(false);
    dialog.set_in_taskbar(false);
    for (int i = 0; i < 6; ++i) {
      f[i].set_bounds({10 + 20 * i, 10 + 15 * i, 300, 200});
      CHECK(mgr.add_window(&f[i]));
    }
    CHECK(mgr.add_window(&dialog));
    dialog.close();   // (a dialog never joins in, whether open or not)
    CHECK(mgr.add_window(&dialog));
    w.layout();
    CHECK(f[0].button_rect(Frame::Part::Tile).x < f[0].button_rect(Frame::Part::DockLeft).x && !dialog.dock_enabled());
    auto press_tile = [&](Frame& frame) {
      const Rect2D r = frame.button_rect(Frame::Part::Tile);
      const Point o = frame.window_origin();
      click(w, o.x + r.x + r.width / 2, o.y + r.y + r.height / 2);
    };
    // Six windows: the four on top (f[5] is the last opened, so the topmost; the dialog stays) are put in the quadrants, top to bottom of the stack
    // in reading order; the two below are not touched.
    mgr.activate(&f[5]);
    press_tile(f[5]);
    CHECK(f[5].docked() == Frame::Dock::Tile && f[5].bounds().x == 0 && f[5].bounds().y == 0 && f[5].bounds().width == 400 && f[5].bounds().height == 300);
    CHECK(f[4].docked() == Frame::Dock::Tile && f[4].bounds().x == 400 && f[4].bounds().y == 0 && f[4].bounds().width == 400 && f[4].bounds().height == 300);
    CHECK(f[3].docked() == Frame::Dock::Tile && f[3].bounds().x == 0 && f[3].bounds().y == 300 && f[3].bounds().width == 400 && f[3].bounds().height == 300);
    CHECK(f[2].docked() == Frame::Dock::Tile && f[2].bounds().x == 400 && f[2].bounds().y == 300 && f[2].bounds().width == 400 && f[2].bounds().height == 300);
    CHECK(f[1].docked() == Frame::Dock::None && f[0].docked() == Frame::Dock::None && f[1].bounds().x == 30 && dialog.docked() == Frame::Dock::None);
    CHECK(mgr.active() == &f[5]);
    // Pressed again in a tiled window: all of them go back.
    press_tile(f[5]);
    CHECK(f[5].docked() == Frame::Dock::None && f[5].bounds().x == 110 && f[5].bounds().y == 85 && f[5].bounds().width == 300);
    CHECK(f[2].docked() == Frame::Dock::None && f[2].bounds().x == 50 && f[3].bounds().y == 55);

    // Fewer windows: one fills the area, two a half each, three have two quarters over a half. Minimized windows do not count.
    f[0].minimize();
    f[1].minimize();
    f[2].minimize();
    f[3].minimize();
    f[4].minimize();
    mgr.tile(&f[5]);
    CHECK(f[5].bounds().x == 0 && f[5].bounds().y == 0 && f[5].bounds().width == 800 && f[5].bounds().height == 600);
    mgr.restore(&f[5]);
    f[4].restore();
    mgr.tile(&f[4]);
    CHECK(f[4].bounds().x == 0 && f[4].bounds().width == 400 && f[4].bounds().height == 600 && f[5].bounds().x == 400 && f[5].bounds().width == 400);
    mgr.tile(&f[4]);
    f[3].restore();
    f[4].activate();
    mgr.tile(&f[3]);
    Frame* top_three[3] = {&f[3], &f[4], &f[5]};
    int quarters = 0, halves = 0;
    for (Frame* t : top_three) {
      quarters += t->bounds().width == 400 && t->bounds().height == 300;
      halves += t->bounds().width == 800 && t->bounds().height == 300;
    }
    CHECK(quarters == 2 && halves == 1);
    mgr.tile(&f[3]);

    // A maximized window is tiled too and goes back to its size from before the maximizing; a docked one likewise.
    f[5].maximize();
    f[4].dock(Frame::Dock::Left);
    mgr.tile(&f[5]);
    CHECK(f[5].docked() == Frame::Dock::Tile && f[5].state() == Frame::State::Normal);
    mgr.tile(&f[5]);
    CHECK(f[5].docked() == Frame::Dock::None && f[5].bounds().width == 300 && f[4].docked() == Frame::Dock::None && f[4].bounds().width == 300);

    // The grid follows the size of the area.
    mgr.tile(&f[5]);
    mgr.set_bounds({0, 0, 600, 400});
    mgr.layout();
    CHECK(f[5].docked() == Frame::Dock::Tile);
    uint32_t sum = 0;
    for (Frame* t : top_three) sum += t->bounds().width;
    CHECK(sum >= 900 && f[5].bounds().width <= 600);
    // And it toggles back.
    mgr.tile(&f[5]);
    CHECK(f[5].docked() == Frame::Dock::None);
  }
  CHECK(a.live == 0);
}

// The mouse wheel over the tab strip goes through the tabs; over the taskbar's window buttons through the windows.
static void test_wheel_switching() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();
    gui::WindowManager& m = d.windows();
    desktop::Notepad* n1 = d.open_text_editor();
    auto* h1 = static_cast<gui::TabFrame*>(n1->host());
    d.open_text_editor(h1);
    d.open_text_editor(h1);
    put(h1, {20, 20, 480, 300});
    w.layout();
    CHECK(h1->tab_count() == 3 && h1->selected() == h1->tab_at(2));
    const Point o = h1->window_origin();
    const Rect2D strip = h1->strip_rect();
    const int32_t sx = o.x + strip.x + 30, sy = o.y + strip.y + 10;
    w.mouse_move(sx, sy);
    w.mouse_wheel(sx, sy, 1);   // up: the previous tab
    CHECK(h1->selected() == h1->tab_at(1));
    w.mouse_wheel(sx, sy, 1);
    CHECK(h1->selected() == h1->tab_at(0));
    w.mouse_wheel(sx, sy, 1);   // (stops at the first)
    CHECK(h1->selected() == h1->tab_at(0));
    w.mouse_wheel(sx, sy, -1);
    w.mouse_wheel(sx, sy, -1);
    w.mouse_wheel(sx, sy, -1);
    CHECK(h1->selected() == h1->tab_at(2));
    // Over the page of a tab the wheel is the page's.
    const Point body = {o.x + 100, o.y + strip.y + strip.height + 30};
    w.mouse_wheel(body.x, body.y, 1);
    CHECK(h1->selected() == h1->tab_at(2));

    // Windows: three more, then the wheel over the taskbar.
    d.open_paint();
    d.open_explorer();
    w.layout();
    gui::WindowSwitcher& sw = d.switcher();
    CHECK(sw.button_count() == 3);   // (the text editors share a window)
    const Point so = sw.window_origin();
    const int32_t wx = so.x + 20, wy = so.y + 8;
    Frame* first = sw.frame_at(0);
    Frame* second = sw.frame_at(1);
    Frame* third = sw.frame_at(2);
    CHECK(m.active() == third);
    w.mouse_move(wx, wy);
    w.mouse_wheel(wx, wy, 1);
    CHECK(m.active() == second);
    w.mouse_wheel(wx, wy, 1);
    CHECK(m.active() == first);
    w.mouse_wheel(wx, wy, 1);
    CHECK(m.active() == first);          // the first one is the end
    w.mouse_wheel(wx, wy, -1);
    CHECK(m.active() == second && m.stacking_index(second) == 2);
    w.mouse_wheel(wx, wy, -1);
    w.mouse_wheel(wx, wy, -1);
    CHECK(m.active() == third);
    // A minimized window is brought back by scrolling to it; with the window in front minimized the wheel starts from the end it came from.
    first->minimize();
    third->minimize();
    second->minimize();
    CHECK(m.active() != first && m.active() != second && m.active() != third);
    w.mouse_wheel(wx, wy, -1);
    CHECK(m.active() == first && first->state() == Frame::State::Normal);
    // Not while a dialog wants an answer.
    d.ask_shut_down();
    const Frame* before = m.active();
    CHECK(m.has_modal());
    w.mouse_wheel(wx, wy, -1);
    w.mouse_wheel(wx, wy, 1);
    CHECK(m.active() == before && m.has_modal());
  }
  CHECK(a.live == 0);
}

static void test_window_switcher_menu() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.open_text_editor();
    d.open_paint();
    d.open_explorer();
    d.window().layout();
    WindowSwitcher& sw = d.switcher();
    Window& w = d.window();
    CHECK(sw.button_count() == 3);
    auto button_point = [&](uint32_t i) {
      const Point o = sw.window_origin();
      const Rect2D r = sw.button_rect(i);
      return Point{o.x + r.x + static_cast<int32_t>(r.width) / 2, o.y + r.y + static_cast<int32_t>(r.height) / 2};
    };
    // Right-clicking a button opens the menu of that window.
    Point p = button_point(0);
    right_click(w, p.x, p.y);
    CHECK(sw.window_menu().open() && sw.menu_frame() == d.notepad().host());
    CHECK(!sw.window_menu().find_item("Restore")->enabled() && sw.window_menu().find_item("Minimize")->enabled() && sw.window_menu().find_item("Maximize")->enabled() &&
          sw.window_menu().find_item("Close")->enabled());
    w.close_popup();
    CHECK(d.notepad().state() == Frame::State::Normal);
    CHECK(choose_context(w, sw.window_menu(), p.x, p.y, "Minimize") && d.notepad().state() == Frame::State::Minimized);
    right_click(w, p.x, p.y);
    CHECK(sw.window_menu().find_item("Restore")->enabled() && !sw.window_menu().find_item("Minimize")->enabled());
    w.close_popup();
    CHECK(choose_context(w, sw.window_menu(), p.x, p.y, "Restore") && d.notepad().state() == Frame::State::Normal && d.windows().active() == d.notepad().host());
    p = button_point(1);
    CHECK(choose_context(w, sw.window_menu(), p.x, p.y, "Maximize") && d.paint().state() == Frame::State::Maximized && sw.menu_frame() == d.paint().host());
    right_click(w, p.x, p.y);
    CHECK(sw.window_menu().find_item("Restore")->enabled() && !sw.window_menu().find_item("Maximize")->enabled());
    w.close_popup();
    CHECK(choose_context(w, sw.window_menu(), p.x, p.y, "Restore") && d.paint().state() == Frame::State::Normal);
    p = button_point(2);
    CHECK(choose_context(w, sw.window_menu(), p.x, p.y, "Close") && sw.button_count() == 2 && d.explorer().manager() == nullptr);
    // An empty part of the switcher has no menu, and neither does it while a dialog is up.
    right_click(w, sw.window_origin().x + static_cast<int32_t>(sw.bounds().width) - 3, sw.window_origin().y + 5);
    CHECK(!sw.window_menu().open());
    d.ask_shut_down();
    p = button_point(0);
    right_click(w, p.x, p.y);
    CHECK(!sw.window_menu().open());
    d.shutdown_dialog().close();
    // From the keyboard it is the active window's.
    w.set_focus(&sw);
    press(w, 0x65);
    CHECK(sw.window_menu().open() && sw.menu_frame() == d.windows().active());
    press(w, key::kEscape);
    w.render();
  }
  CHECK(a.live == 0);
}


// The window menu of a frame: a right click on its title bar, Alt+Space; it does what the title bar's buttons do.
static void test_frame_window_menu() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.open_paint();
    d.open_explorer();
    d.window().layout();
    Window& w = d.window();
    Frame* f = d.paint().host();
    CHECK(f && f->manager());
    if (!f) return;
    auto title_point = [&]() {
      const Point o = f->window_origin();
      return Point{o.x + Frame::kBorder + 30, o.y + Frame::kBorder + 6};
    };
    Point p = title_point();
    CHECK(f->part_at(p.x - f->window_origin().x, p.y - f->window_origin().y) == Frame::Part::TitleBar);
    CHECK(f->window_menu() == nullptr);      // (made when first opened)
    right_click(w, p.x, p.y);
    CHECK(f->window_menu() && f->window_menu()->open());
    if (!f->window_menu()) return;
    ContextMenu& menu = *f->window_menu();
    CHECK(!menu.find_item("Restore")->enabled() && menu.find_item("Minimize")->enabled() && menu.find_item("Maximize")->enabled() && menu.find_item("Close")->enabled());
    CHECK(w.popup() && w.popup()->bounds().x == p.x && w.popup()->bounds().y == p.y);      // (where it was clicked)
    w.close_popup();
    CHECK(choose_context(w, menu, p.x, p.y, "Maximize") && f->state() == Frame::State::Maximized);
    p = title_point();
    right_click(w, p.x, p.y);
    CHECK(menu.find_item("Restore")->enabled() && !menu.find_item("Maximize")->enabled());
    w.close_popup();
    CHECK(choose_context(w, menu, p.x, p.y, "Restore") && f->state() == Frame::State::Normal && d.windows().active() == f);
    p = title_point();
    CHECK(choose_context(w, menu, p.x, p.y, "Minimize") && f->state() == Frame::State::Minimized);
    f->restore();
    f->activate();
    w.layout();
    // the client area and a title bar button are not the title bar: no window menu there
    p = title_point();
    const Rect2D client = f->client_rect();
    right_click(w, f->window_origin().x + client.x + 40, f->window_origin().y + client.y + static_cast<int32_t>(client.height) - 10);
    CHECK(!menu.open());
    w.close_popup();
    // Alt+Space: the active window's, its first item highlighted
    w.set_focus(f);
    press(w, key::kSpace, hardware::modifier::kLeftAlt);
    CHECK(menu.open());
    press(w, key::kEscape);
    CHECK(!menu.open());
    // Close from the menu closes the window
    p = title_point();
    CHECK(choose_context(w, menu, p.x, p.y, "Close") && f->manager() == nullptr);
    w.render();
  }
  CHECK(a.live == 0);
}

// --- Spreadsheet grid and application ------------------------------------------------------------------------

struct FakeSheetView final : gui::ISheetView {
  uint32_t cols = 10, row_total = 100;
  uint32_t column_count() const override { return cols; }
  uint32_t row_count() const override { return row_total; }
  bool cell_text(uint32_t c, uint32_t r, String* out, bool* right) override {
    out->clear();
    out->append("R");
    out->append_uint(r + 1);
    out->append("C");
    out->append_uint(c + 1);
    *right = c == 1;
    return true;
  }
};

static void test_spreadsheet_grid() {
  TestAllocator a;
  {
    Screen screen(a, 500, 400);
    Theme theme;
    Window w(a, screen.renderer, theme, {500, 400});
    gui::SpreadsheetGrid g(a);
    FakeSheetView model;
    g.set_bounds({10, 10, 400, 300});
    w.add(&g);
    g.set_model(&model);
    w.layout();
    Counter selected, edits, clears, copies, cuts, pastes;
    g.on_selection_changed(selected.handler());
    g.on_edit_requested(edits.handler());
    g.on_clear_requested(clears.handler());
    g.on_copy_requested(copies.handler());
    g.on_cut_requested(cuts.handler());
    g.on_paste_requested(pastes.handler());

    // Geometry: a row header 3 digits wide, 18 pixel rows, 80 pixel columns; both scroll bars (800 pixels of columns, 1800 of rows).
    CHECK(g.row_header_width() == 36 && g.body_rect().x == 38 && g.body_rect().y == 20);
    CHECK(g.vertical_scroll_bar().visible() && g.horizontal_scroll_bar().visible());
    CHECK(g.visible_row_count() == 14 && g.visible_column_count() == 4);
    CHECK(g.cell_rect(0, 0).x == 38 && g.cell_rect(0, 0).y == 20 && g.cell_rect(0, 0).width == 80 && g.cell_rect(2, 3).x == 38 + 160 && g.cell_rect(2, 3).y == 20 + 54);
    uint32_t c = 99, r = 99;
    CHECK(g.cell_at(40, 22, &c, &r) && c == 0 && r == 0 && g.cell_at(38 + 80, 20 + 18, &c, &r) && c == 1 && r == 1);
    CHECK(!g.cell_at(10, 22, &c, &r) && !g.cell_at(40, 5, &c, &r));
    CHECK(g.active_column() == 0 && g.active_row() == 0 && g.single_cell_selected());

    // A click selects a cell, a drag a block.
    auto point = [&](uint32_t col, uint32_t row) {
      const Rect2D cr = g.cell_rect(col, row);
      return Point{10 + cr.x + 10, 10 + cr.y + 8};
    };
    Point p = point(2, 3);
    click(w, p.x, p.y);
    CHECK(g.active_column() == 2 && g.active_row() == 3 && selected.count == 1 && w.focus() == &g);
    w.mouse_move(p.x, p.y);
    w.mouse_button(p.x, p.y, MouseButton::Left, true);
    Point q = point(3, 5);
    w.mouse_move(q.x, q.y);
    w.mouse_button(q.x, q.y, MouseButton::Left, false);
    CHECK(g.active_column() == 3 && g.active_row() == 5 && g.selection_left() == 2 && g.selection_right() == 3 && g.selection_top() == 3 && g.selection_bottom() == 5);
    CHECK(!g.single_cell_selected());

    // Keys.
    press(w, key::kRight);
    CHECK(g.active_column() == 4 && g.single_cell_selected());
    press(w, key::kTab);
    CHECK(g.active_column() == 5);
    press(w, key::kTab, modifier::kLeftShift);
    CHECK(g.active_column() == 4);
    press(w, key::kEnter);
    CHECK(g.active_row() == 6);
    press(w, key::kEnter, modifier::kLeftShift);
    CHECK(g.active_row() == 5);
    press(w, key::kUp);
    press(w, key::kLeft);
    CHECK(g.active_column() == 3 && g.active_row() == 4);
    press(w, key::kDown, modifier::kLeftShift);
    press(w, key::kRight, modifier::kLeftShift);
    CHECK(g.selection_left() == 3 && g.selection_right() == 4 && g.selection_top() == 4 && g.selection_bottom() == 5 && g.active_column() == 4);
    press(w, 0x4A);   // Home
    CHECK(g.active_column() == 0 && g.single_cell_selected());
    press(w, 0x4D);   // End
    CHECK(g.active_column() == 9);
    press(w, 0x4A, modifier::kLeftControl);   // Ctrl+Home
    CHECK(g.active_column() == 0 && g.active_row() == 0);
    press(w, key::kLeft);
    press(w, key::kUp);
    CHECK(g.active_column() == 0 && g.active_row() == 0);   // (the edges stop it)
    press(w, key::kA, modifier::kLeftControl);
    CHECK(g.selection_left() == 0 && g.selection_right() == 9 && g.selection_top() == 0 && g.selection_bottom() == 99);
    press(w, key::kRight);   // the active cell is the far corner: moving from there
    CHECK(g.single_cell_selected() && g.active_column() == 9 && g.active_row() == 99);

    // Scrolling follows the active cell; the bars follow the scrolling.
    press(w, 0x4A, modifier::kLeftControl);
    CHECK(g.first_row() == 0 && g.first_column() == 0);
    for (int i = 0; i < 20; ++i) press(w, key::kDown);
    CHECK(g.active_row() == 20 && g.first_row() == 20 + 1 - 14 && g.vertical_scroll_bar().value() == static_cast<int32_t>(g.first_row()));
    for (int i = 0; i < 6; ++i) press(w, key::kRight);
    CHECK(g.active_column() == 6 && g.first_column() == 6 + 1 - 4 && g.horizontal_scroll_bar().value() == static_cast<int32_t>(g.first_column()));
    press(w, 0x4A);   // Home goes back to the first column and shows it
    CHECK(g.first_column() == 0);
    press(w, 0x4E);   // Page Down: 13 rows
    CHECK(g.active_row() == 33);
    press(w, 0x4B);   // Page Up
    CHECK(g.active_row() == 20);
    const uint32_t before = g.first_row();
    w.mouse_wheel(100, 100, -1);
    CHECK(g.first_row() == before + 3);
    w.mouse_wheel(100, 100, 1);
    CHECK(g.first_row() == before);
    g.vertical_scroll_bar().set_value(0);
    CHECK(g.first_row() == 0);

    // Typing, F2, Delete and the clipboard keys only ask.
    press(w, 0x4A, modifier::kLeftControl);
    type_char(w, 'x');
    CHECK(edits.count == 1 && g.edit_request_char() == 'x');
    press(w, key::kF1 + 1);
    CHECK(edits.count == 2 && g.edit_request_char() == 0);
    press(w, key::kDelete);
    press(w, key::kBackspace);
    CHECK(clears.count == 2);
    press(w, key::kA + 2, modifier::kLeftControl);
    press(w, key::kA + 23, modifier::kLeftControl);
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(copies.count == 1 && cuts.count == 1 && pastes.count == 1 && edits.count == 2);   // (Ctrl+letters are not typing)

    // Column letters and row numbers select whole columns and rows; the corner everything.
    const int32_t header_y = 10 + 2 + 9;
    p = {10 + g.cell_rect(2, 0).x + 20, header_y};
    click(w, p.x, p.y);
    CHECK(g.selection_left() == 2 && g.selection_right() == 2 && g.selection_top() == 0 && g.selection_bottom() == 99);
    p = {10 + 2 + 10, 10 + g.cell_rect(0, 4).y + 8};
    click(w, p.x, p.y);
    CHECK(g.selection_top() == 4 && g.selection_bottom() == 4 && g.selection_left() == 0 && g.selection_right() == 9);
    click(w, 10 + 2 + 10, header_y);
    CHECK(g.selection_left() == 0 && g.selection_right() == 9 && g.selection_top() == 0 && g.selection_bottom() == 99);

    // Dragging the border at the right of a column letter changes its width.
    click(w, point(0, 0).x, point(0, 0).y);
    const int32_t edge = 10 + g.cell_rect(0, 0).x + 80 - 1;
    w.mouse_move(edge, header_y);
    w.mouse_button(edge, header_y, MouseButton::Left, true);
    w.mouse_move(edge + 30, header_y);
    w.mouse_button(edge + 30, header_y, MouseButton::Left, false);
    CHECK(g.column_width(0) == 110 && g.column_width(1) == 80 && g.cell_rect(1, 0).x == 38 + 110 && g.single_cell_selected());
    g.set_column_width(0, 5);
    CHECK(g.column_width(0) == gui::SpreadsheetGrid::kMinColumnWidth);
    g.set_column_width(0, 80);

    // What is painted: the heavy frame of the active cell, the cells' text, and the text being typed in the active cell (at its left; the model's
    // cell is a number and sits at the right).
    g.select(1, 1);
    w.render();
    const Rect2D ar = g.cell_rect(1, 1);
    CHECK(screen.px(10 + ar.x - 1, 10 + ar.y + 8) == theme.text && screen.px(10 + ar.x, 10 + ar.y + 8) == theme.text);   // the left edge, two pixels thick
    auto has_ink = [&](const Rect2D& cr, int32_t from, int32_t to) {
      for (int32_t y = cr.y + 2; y < cr.y + static_cast<int32_t>(cr.height) - 2; ++y)
        for (int32_t x = cr.x + from; x < cr.x + to; ++x)
          if (screen.px(10 + x, 10 + y) == theme.text) return true;
      return false;
    };
    CHECK(has_ink(g.cell_rect(0, 3), 4, 76) && has_ink(g.cell_rect(1, 3), 4, 76));
    CHECK(!has_ink(ar, 4, 12) && has_ink(ar, 40, 76));   // the number is at the right
    g.set_edit_text("typing");
    w.render();
    CHECK(g.editing() && has_ink(ar, 4, 12));
    g.stop_editing();
    w.render();
    CHECK(!g.editing() && !has_ink(ar, 4, 12));
    model.cols = 3;
    g.model_changed();
    CHECK(!g.horizontal_scroll_bar().visible());
    g.select(2, 2);
    model.cols = 2;
    g.model_changed();
    CHECK(g.active_column() == 1);
  }
  CHECK(a.live == 0);
}

// How a cell of the spreadsheet application shows.
static bool shows(TestAllocator& a, desktop::Spreadsheet& sp, uint32_t column, uint32_t row, const char* expected) {
  String out(a);
  sp.sheet().display(column, row, &out);
  const bool same = out.view().equals(expected);
  if (!same) printf("   cell %u,%u shows \"%s\", expected \"%s\"\n", column, row, out.c_str(), expected);
  return same;
}

static void test_spreadsheet_app() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/in.csv", "1,2,=A1+B1\r\n\"x,y\",,\r\n");
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    kernel::Clipboard clipboard(a);
    w.set_clipboard(&clipboard);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::Spreadsheet sp(a);
    CHECK(mgr.add_window(&sp));
    w.layout();
    sp.set_file_system(&fs);
    gui::SpreadsheetGrid& g = sp.grid();
    CHECK(sp.title().first(6).equals("Sheet ") && sp.title().find(StringView(" - Spreadsheet")) != StringView::npos && sp.name_label().text().equals("A1") && sp.formula_bar().text().empty());

    // Typing in the grid starts an edit in the formula bar, which shows in the cell; Enter keeps it and moves down.
    w.set_focus(&g);
    type_char(w, '5');
    CHECK(sp.editing() && sp.formula_bar().text().equals("5") && w.focus() == &sp.formula_bar() && g.editing());
    press(w, key::kEnter);
    CHECK(!sp.editing() && !g.editing() && w.focus() == &g && g.active_row() == 1 && sp.sheet().text(0, 0).equals("5"));
    CHECK(sp.sheet().modified() && sp.title().first(6).equals("Sheet ") && sp.name_label().text().equals("A2"));   // (the title is the sheet's name: no mark for unsaved changes)
    type_text(w, "=A1*2");
    CHECK(sp.editing() && sp.formula_bar().text().equals("=A1*2") && sp.sheet().text(0, 1).empty());   // (not kept yet)
    press(w, key::kEnter);
    CHECK(shows(a, sp, 0, 1, "10") && g.active_row() == 2);
    // Tab keeps and moves right; typing over an old value replaces it.
    press(w, key::kUp);
    press(w, key::kUp);
    type_text(w, "7");
    press(w, key::kTab);
    CHECK(sp.sheet().text(0, 0).equals("7") && shows(a, sp, 0, 1, "14") && g.active_column() == 1 && g.active_row() == 0);
    // Escape drops the edit, and F2 edits what is there.
    type_text(w, "oops");
    CHECK(sp.editing());
    press(w, key::kEscape);
    CHECK(!sp.editing() && w.focus() == &g && sp.sheet().text(1, 0).empty() && sp.formula_bar().text().empty());
    press(w, key::kLeft);
    press(w, key::kF1 + 1);
    CHECK(sp.editing() && sp.formula_bar().text().equals("7") && w.focus() == &sp.formula_bar());
    type_text(w, "0");
    press(w, key::kEnter);
    CHECK(sp.sheet().text(0, 0).equals("70") && shows(a, sp, 0, 1, "140"));
    // Clicking another cell while typing keeps the text, in the cell it was typed in.
    g.select(2, 0);
    type_text(w, "abc");
    const Rect2D target = g.cell_rect(3, 3);
    const Point go = {g.window_origin().x + target.x + 10, g.window_origin().y + target.y + 8};
    click(w, go.x, go.y);
    CHECK(!sp.editing() && sp.sheet().text(2, 0).equals("abc") && g.active_column() == 3 && g.active_row() == 3);
    // Errors show in the cell, and the status bar sums the selection.
    g.select(0, 0);
    g.select(0, 1, true);
    CHECK(sp.summary_label().text().equals("Count: 2   Sum: 210   Average: 105"));
    g.select(5, 5);
    type_text(w, "=1/0");
    press(w, key::kEnter);
    CHECK(shows(a, sp, 5, 5, "#DIV/0!"));
    g.select(5, 5);

    // Copy and paste: formulas move along when pasted somewhere else.
    g.select(0, 1);
    press(w, key::kA + 2, modifier::kLeftControl);
    String clip(a);
    CHECK(clipboard.get_text(&clip) && clip.view().equals("=A1*2\n"));
    g.select(1, 3);
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(sp.sheet().text(1, 3).equals("=B3*2") && g.selection_left() == 1 && g.selection_right() == 1);
    // A block: the numbers on the clipboard as text from elsewhere paste as they are.
    CHECK(clipboard.set_text("p\tq\n1\t2\n"));
    g.select(4, 7);
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(sp.sheet().text(4, 7).equals("p") && sp.sheet().text(5, 7).equals("q") && sp.sheet().text(4, 8).equals("1") && sp.sheet().text(5, 8).equals("2") && sp.sheet().text(4, 9).empty());
    CHECK(g.selection_left() == 4 && g.selection_right() == 5 && g.selection_top() == 7 && g.selection_bottom() == 8);
    // Cut and Delete.
    press(w, key::kA + 23, modifier::kLeftControl);
    CHECK(sp.sheet().text(4, 7).empty() && sp.sheet().text(5, 8).empty() && clipboard.get_text(&clip) && clip.view().equals("p\tq\n1\t2\n"));
    g.select(0, 0);
    press(w, key::kDelete);
    CHECK(sp.sheet().text(0, 0).empty() && shows(a, sp, 0, 1, "0"));

    // Saving writes CSV; opening reads it (and drops what was there).
    sp.sheet().clear();
    sp.sheet().set_text(0, 0, "1");
    sp.sheet().set_text(1, 0, "2");
    sp.sheet().set_text(2, 0, "=A1+B1");
    sp.sheet().set_text(0, 1, "x,y");
    CHECK(sp.save_file("out.csv") && sp.path().equals("/out.csv") && sp.title().equals("out.csv - Spreadsheet") && sp.status_label().text().equals("Saved \"out.csv\"."));
    UniquePointer<filesystem::IFile> f;
    CHECK(fs.open_file("/out.csv", filesystem::OpenMode::Read, &f) == filesystem::Status::Ok && f->size() == 19);
    char got[32] = {};
    uint64_t n = 0;
    CHECK(f->read(0, ByteView(reinterpret_cast<uint8_t*>(got), 19), &n) == filesystem::Status::Ok && !strcmp(got, "1,2,=A1+B1\n\"x,y\",,\n"));
    f.reset();
    CHECK(sp.new_document() && sp.sheet().text(0, 0).empty() && sp.path().empty() && sp.title().first(6).equals("Sheet "));   // (saved: nothing to lose)
    CHECK(sp.open_file("/in.csv") && shows(a, sp, 2, 0, "3") && sp.sheet().text(0, 1).equals("x,y") && !sp.sheet().modified() && sp.path().equals("/in.csv"));
    CHECK(sp.name_label().text().equals("A1") && g.active_column() == 0);
    sp.sheet().set_text(0, 5, "dirty");
    CHECK(!sp.open_file("/out.csv") && sp.save_question().showing() && sp.sheet().text(0, 5).equals("dirty"));   // unsaved changes: Save / Don't Save / Cancel
    sp.save_question().alternate_button().click();   // Don't Save: the file opens
    CHECK(sp.path().equals("/out.csv") && sp.sheet().text(0, 5).empty());
    CHECK(!sp.open_file("/nope.csv") && sp.status_label().text().first(35).equals("\"nope.csv\" could not be opened. It "));
    press(w, key::kA + 14, modifier::kLeftControl);   // Ctrl+O without a dialog: Open is disabled, the key does nothing
    CHECK(!sp.menu_bar().find_item("File", "Open...")->enabled() && sp.status_label().text().first(10).equals("\"nope.csv\""));
    CHECK(desktop::Spreadsheet::is_sheet_name("/a/b.csv") && desktop::Spreadsheet::is_sheet_name("X.CSV") && !desktop::Spreadsheet::is_sheet_name("a.txt") && !desktop::Spreadsheet::is_sheet_name(".csv"));
    CHECK(desktop::Spreadsheet::is_sheet_name("b.xlsx") && desktop::Spreadsheet::is_sheet_name("/d.ir/b.ODS") && desktop::Spreadsheet::is_sheet_name("b.xls") && !desktop::Spreadsheet::is_sheet_name("b.html") && !desktop::Spreadsheet::is_sheet_name("b.xml") && !desktop::Spreadsheet::is_sheet_name("b.docx"));
    w.render();
    mgr.remove_window(&sp);
    w.set_clipboard(nullptr);
  }
  CHECK(a.live == 0);
}

// Array formulas that fill the selected cells: entering them, what cannot be done to a part of one, the clipboard, files and undo.
static void test_spreadsheet_arrays() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    kernel::Clipboard clipboard(a);
    w.set_clipboard(&clipboard);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::Spreadsheet sp(a);
    CHECK(mgr.add_window(&sp));
    w.layout();
    sp.set_file_system(&fs);
    sp.set_notices(&notices);
    gui::SpreadsheetGrid& g = sp.grid();
    w.set_focus(&g);
    constexpr uint8_t kControl = modifier::kLeftControl, kBoth = modifier::kLeftControl | modifier::kLeftShift;
    auto range = [&](uint32_t c0, uint32_t r0, uint32_t c1, uint32_t r1) {
      g.select(c0, r0);
      g.select(c1, r1, true);
    };
    // Is the message up? It is put away.
    auto refused = [&](const char* part) {
      const bool up = notices.showing() && notices.kind() == NoticeKind::Error && notices.message().contains(StringView(part)) && !notices.has_details();
      if (!up) printf("   message: %.*s\n", static_cast<int>(notices.message().size()), notices.message().data());
      if (notices.showing()) notices.ok_button().click();
      return up && !notices.showing();
    };
    auto item = [&](const char* name) {
      sp.cell_menu().show(w, 10, 10);   // (opening a menu brings the items up to date)
      sp.cell_menu().close_menu();
      return sp.menu_bar().find_item("Edit", name);
    };
    for (uint32_t i = 0; i < 6; ++i) {
      const char t[2] = {static_cast<char>('1' + i), 0};
      sp.sheet().set_text(i % 2, i / 2, t);
    }

    // Ctrl+Shift+Enter puts the formula that is typed into every selected cell, and they follow what it reads.
    range(3, 0, 5, 3);
    CHECK(!item("Enter Array Formula")->enabled() && !item("Select Array")->enabled());
    type_text(w, "=A1:B3*2");
    press(w, key::kEnter, kBoth);
    CHECK(!sp.editing() && !g.editing() && w.focus() == &g && sp.sheet().text(5, 3).equals("{=A1:B3*2}") && sp.formula_bar().text().equals("{=A1:B3*2}"));
    CHECK(shows(a, sp, 3, 0, "2") && shows(a, sp, 4, 2, "12") && shows(a, sp, 5, 0, "#N/A") && shows(a, sp, 3, 3, "#N/A") && sp.status_label().text().equals("Entered the array formula in D1:F4."));
    CHECK(g.selection_left() == 3 && g.selection_bottom() == 3);
    sp.sheet().set_text(0, 0, "10");
    CHECK(shows(a, sp, 3, 0, "20"));
    // It is one change.
    press(w, key::kA + 25, kControl);
    CHECK(sp.sheet().text(3, 0).empty() && sp.sheet().text(4, 2).empty() && !sp.can_undo());
    press(w, key::kA + 24, kControl);
    CHECK(shows(a, sp, 4, 2, "12") && sp.sheet().set_text(1, 2, "7") && shows(a, sp, 4, 2, "14"));

    // One cell of it cannot be changed: the edit stays open, with what was typed, until it goes into all the cells or is dropped.
    g.select(4, 1);
    type_text(w, "=A1:B3*3");
    press(w, key::kEnter);
    CHECK(refused("The cells D1:F4 hold one array formula") && sp.editing() && sp.formula_bar().text().equals("=A1:B3*3") && sp.sheet().text(4, 1).equals("{=A1:B3*2}"));
    w.set_focus(&sp.formula_bar());
    CHECK(!sp.save_file("/no.xlsx") && refused("D1:F4") && !sp.new_document() && refused("D1:F4") && sp.editing());
    press(w, key::kEnter, kBoth);
    CHECK(!sp.editing() && !notices.showing() && shows(a, sp, 3, 0, "30") && shows(a, sp, 4, 2, "21") && shows(a, sp, 5, 3, "#N/A") && sp.undo() && shows(a, sp, 4, 2, "14"));
    g.select(4, 1);
    type_text(w, "5");
    press(w, key::kTab);
    CHECK(refused("D1:F4") && sp.editing());
    w.set_focus(&sp.formula_bar());
    press(w, key::kEscape);
    CHECK(!sp.editing() && sp.formula_bar().text().equals("{=A1:B3*2}"));
    // Edited with its braces it is the array formula still, and Enter will do; as it was, nothing happens.
    press(w, key::kF1 + 1);
    press(w, key::kEnter);
    CHECK(!notices.showing() && !sp.editing() && g.active_row() == 2);
    g.select(4, 1);
    type_text(w, "{=A1:B3*4}");
    press(w, key::kEnter);
    CHECK(!notices.showing() && shows(a, sp, 3, 0, "40") && shows(a, sp, 4, 2, "28") && sp.undo() && shows(a, sp, 3, 0, "20"));
    // Another cell is clicked: what was typed is dropped, and a message says so.
    g.select(4, 1);
    type_text(w, "5");
    g.select(0, 5);
    CHECK(refused("was not kept") && !sp.editing() && g.active_row() == 5 && shows(a, sp, 4, 1, "8"));

    // Deleting, cutting and pasting over a part of it is refused; Select Array selects it all.
    w.set_focus(&g);
    range(3, 0, 4, 3);
    sp.copy_selection();
    CHECK(!item("Delete")->enabled() && !item("Cut")->enabled() && item("Copy")->enabled() && item("Select Array")->enabled() && item("Enter Array Formula")->enabled());
    press(w, key::kDelete);
    CHECK(refused("Select Array") && shows(a, sp, 3, 0, "20"));
    sp.cut_selection();
    CHECK(refused("Select Array") && shows(a, sp, 3, 0, "20"));
    g.select(5, 2);
    sp.paste();
    CHECK(refused("D1:F4") && shows(a, sp, 5, 2, "#N/A"));
    CHECK(clipboard.set_text("x\n"));
    sp.paste();
    CHECK(refused("D1:F4"));
    range(5, 2, 7, 2);
    type_text(w, "=1");
    press(w, key::kEnter, kBoth);
    CHECK(refused("D1:F4") && sp.editing());
    sp.cancel_edit();
    w.set_focus(&g);
    g.select(4, 1);
    sp.select_array();
    CHECK(g.selection_left() == 3 && g.selection_top() == 0 && g.selection_right() == 5 && g.selection_bottom() == 3 && item("Delete")->enabled() && item("Cut")->enabled());
    const uint32_t steps = [&] {
      uint32_t n = 0;
      while (sp.undo()) ++n;
      for (uint32_t i = 0; i < n; ++i) CHECK(sp.redo());
      return n;
    }();
    CHECK(steps == 1);   // (nothing of what was refused)
    sp.select_array();
    press(w, key::kDelete);
    CHECK(sp.sheet().text(3, 0).empty() && sp.sheet().text(5, 3).empty() && sp.undo() && shows(a, sp, 4, 2, "14") && shows(a, sp, 5, 3, "#N/A"));

    // Copied, it stays an array formula where it goes; other programs get its values. A part of it becomes one of its own.
    range(3, 0, 5, 3);
    sp.copy_selection();
    String clip(a);
    CHECK(clipboard.get_text(&clip) && clip.view().equals("20\t4\t#N/A\n6\t8\t#N/A\n10\t14\t#N/A\n#N/A\t#N/A\t#N/A\n"));
    g.select(3, 6);
    sp.paste();
    spreadsheet::CellRange cells;
    CHECK(sp.sheet().text(5, 9).equals("{=A7:B9*2}") && sp.sheet().array_at(5, 9, &cells) && cells == spreadsheet::CellRange{3, 6, 5, 9} && shows(a, sp, 4, 8, "0"));
    g.select(3, 0);   // (over itself)
    sp.paste();
    CHECK(sp.sheet().text(5, 3).equals("{=A1:B3*2}") && shows(a, sp, 4, 2, "14") && sp.undo() && shows(a, sp, 4, 2, "14") && shows(a, sp, 5, 3, "#N/A"));
    CHECK(sp.undo() && sp.sheet().text(3, 6).empty() && sp.sheet().text(5, 9).empty() && sp.redo() && sp.sheet().array_at(4, 7, &cells) && sp.undo());
    range(2, 1, 4, 2);
    sp.copy_selection();
    g.select(7, 1);
    sp.paste();
    CHECK(sp.sheet().text(7, 1).empty() && sp.sheet().text(8, 1).equals("{=F1:G3*2}") && sp.sheet().array_at(9, 2, &cells) && cells == spreadsheet::CellRange{8, 1, 9, 2} && sp.undo());
    g.select(4, 1);
    sp.copy_selection();
    g.select(7, 1);
    sp.paste();
    CHECK(sp.sheet().text(7, 1).equals("{=D1:E3*2}") && !sp.sheet().array_at(7, 1, &cells) && sp.undo());
    // Pasting over all of it replaces it, and undo brings it back.
    CHECK(clipboard.set_text("1\t2\t3\n4\t5\t6\n7\t8\t9\n10\t11\t12\n"));
    g.select(3, 0);
    sp.paste();
    CHECK(sp.sheet().text(5, 3).equals("12") && sp.sheet().text(3, 0).equals("1") && sp.undo() && sp.sheet().text(5, 3).equals("{=A1:B3*2}") && shows(a, sp, 4, 2, "14") && sp.redo() && sp.sheet().text(5, 3).equals("12") && sp.undo());

    // A larger array takes the place of those inside it; entered into one cell it is that cell's. Undo goes back step by step.
    range(2, 0, 5, 4);
    type_text(w, "=ROW()");
    press(w, key::kKeypadEnter, kBoth);
    CHECK(shows(a, sp, 2, 4, "5") && shows(a, sp, 5, 3, "4") && sp.sheet().array_at(3, 0, &cells) && cells == spreadsheet::CellRange{2, 0, 5, 4});
    CHECK(sp.undo() && sp.sheet().text(2, 4).empty() && sp.sheet().array_at(3, 0, &cells) && cells == spreadsheet::CellRange{3, 0, 5, 3} && shows(a, sp, 4, 2, "14") && sp.redo() && shows(a, sp, 2, 4, "5") && sp.undo());
    g.select(8, 8);
    type_text(w, "=SUM(A1:A3*B1:B3)");
    CHECK(sp.enter_array() && shows(a, sp, 8, 8, "67") && sp.sheet().text(8, 8).equals("{=SUM(A1:A3*B1:B3)}") && g.active_row() == 8);
    const uint32_t before = sp.sheet().generation();
    w.set_focus(&g);
    press(w, key::kEnter, kBoth);   // (the same again: no change)
    CHECK(sp.sheet().generation() == before && g.active_row() == 8);
    g.select(8, 9);
    type_text(w, "plain");
    press(w, key::kEnter, kBoth);   // (no formula: kept as it is)
    CHECK(!sp.editing() && sp.sheet().text(8, 9).equals("plain"));
    // Dates show as dates in all the cells.
    range(10, 0, 10, 1);
    type_text(w, "=DATE(2024,{1;2},1)");
    press(w, key::kEnter, kBoth);
    CHECK(shows(a, sp, 10, 0, "2024-01-01") && shows(a, sp, 10, 1, "2024-02-01") && sp.undo() && sp.sheet().format(10, 1) == 0 && sp.redo() && shows(a, sp, 10, 1, "2024-02-01"));

    // Saved and opened again.
    static const char* const kNames[] = {"/o.xlsx", "/o.xls", "/o.xlsb", "/o.ods", "/o.xml"};
    for (const char* name : kNames) {
      CHECK(sp.save_file(StringView(name)) && sp.new_document() && sp.open_file(StringView(name)) && !notices.showing());
      CHECK(sp.sheet().array_at(4, 1, &cells) && cells == spreadsheet::CellRange{3, 0, 5, 3} && shows(a, sp, 4, 2, "14") && shows(a, sp, 5, 3, "#N/A") && shows(a, sp, 10, 1, "2024-02-01"));
    }
    g.select(0, 0);
    type_text(w, "1");
    press(w, key::kEnter);
    CHECK(shows(a, sp, 3, 0, "2"));
    w.render();
    mgr.remove_window(&sp);
    w.set_clipboard(nullptr);
  }
  CHECK(a.live == 0);
}

// Workbooks: several sheets, the formats, what a format cannot hold, dates, and undo across all of it.
static void test_spreadsheet_workbooks() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/two.xml",
              "<?xml version=\"1.0\"?><Workbook xmlns=\"urn:schemas-microsoft-com:office:spreadsheet\" xmlns:ss=\"urn:schemas-microsoft-com:office:spreadsheet\">"
              "<Styles><Style ss:ID=\"d\"><NumberFormat ss:Format=\"dd/mm/yyyy\"/></Style></Styles>"
              "<Worksheet ss:Name=\"First\"><Table><Column ss:Width=\"120\"/><Row><Cell><Data ss:Type=\"Number\">2</Data></Cell>"
              "<Cell ss:StyleID=\"d\"><Data ss:Type=\"DateTime\">2024-05-01T00:00:00.000</Data></Cell><Cell ss:Formula=\"=Second!R1C1*2\"><Data ss:Type=\"Number\">42</Data></Cell></Row></Table></Worksheet>"
              "<Worksheet ss:Name=\"Second\"><Table><Row><Cell><Data ss:Type=\"Number\">21</Data></Cell></Row><Row ss:Index=\"1500\"><Cell ss:Index=\"60\"><Data ss:Type=\"String\">far</Data></Cell></Row></Table></Worksheet></Workbook>");
    make_file(fs, "/semi.csv", "a;b\r\n1;2\r\n");
    make_file(fs, "/bad.xlsx", "PK\x03\x04 nothing that can be read");
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    kernel::Clipboard clipboard(a);
    w.set_clipboard(&clipboard);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::Spreadsheet sp(a);
    CHECK(mgr.add_window(&sp));
    w.layout();
    sp.set_file_system(&fs);
    gui::SpreadsheetGrid& g = sp.grid();
    w.set_focus(&g);
    CHECK(sp.sheet_count() == 1 && !sp.sheet_list().visible() && sp.format() == spreadsheet::FileFormat::Xlsx && !sp.modified());

    w.set_focus(&sp.formula_bar());
    CHECK(sp.open_file("/two.xml") && sp.sheet_count() == 2 && sp.active_sheet() == 0 && sp.sheet_list().visible() && sp.sheet_list().selected_text().equals("First") && sp.format() == spreadsheet::FileFormat::ExcelXml);
    CHECK(w.focus() == &g);
    CHECK(g.column_width(0) == 160 && g.column_width(1) == gui::SpreadsheetGrid::kDefaultColumnWidth && shows(a, sp, 1, 0, "01/05/2024") && shows(a, sp, 2, 0, "42"));
    w.layout();
    CHECK(sp.sheet_list().bounds().width == 140 && sp.formula_bar().bounds().width > 100);

    // A date is edited as a date.
    g.select(1, 0);
    CHECK(sp.formula_bar().text().equals("2024-05-01"));
    press(w, key::kF1 + 1);
    press(w, key::kEnter);
    CHECK(!sp.modified() && !sp.can_undo() && sp.sheet().text(1, 0).equals("45413"));   // (kept as it was: no change)
    g.select(1, 0);
    type_text(w, "2025-01-31");
    press(w, key::kEnter);
    CHECK(shows(a, sp, 1, 0, "31/01/2025") && sp.sheet().text(1, 0).equals("45688") && sp.modified());

    // From sheet to sheet; the cells far out can be reached.
    press(w, key::kPageDown, modifier::kLeftControl);
    CHECK(sp.active_sheet() == 1 && sp.sheet_list().selected_text().equals("Second") && shows(a, sp, 0, 0, "21") && g.column_width(0) == gui::SpreadsheetGrid::kDefaultColumnWidth);
    g.select(59, 1499);
    CHECK(g.active_column() == 59 && g.active_row() == 1499 && sp.name_label().text().equals("BH1500") && sp.formula_bar().text().equals("far"));
    String title(a);
    gui::SpreadsheetGrid::column_title(701, &title);
    CHECK(title.view().equals("ZZ"));
    gui::SpreadsheetGrid::column_title(702, &title);
    CHECK(title.view().equals("AAA"));
    gui::SpreadsheetGrid::column_title(16383, &title);
    CHECK(title.view().equals("XFD"));
    press(w, key::kPageDown, modifier::kLeftControl);
    CHECK(sp.active_sheet() == 1);   // (there is no further one)
    g.select(0, 0);
    type_text(w, "10");
    sp.sheet_list().set_selected_index(0);   // another sheet is picked while typing: the text is kept
    CHECK(sp.active_sheet() == 0 && !sp.editing() && shows(a, sp, 2, 0, "20"));
    // Undo goes back to the sheet that was changed; then the change before it, on the first.
    CHECK(sp.undo() && sp.active_sheet() == 1 && shows(a, sp, 0, 0, "21") && sp.undo() && sp.active_sheet() == 0 && shows(a, sp, 1, 0, "01/05/2024") && shows(a, sp, 2, 0, "42") && !sp.undo());
    CHECK(sp.redo() && shows(a, sp, 1, 0, "31/01/2025") && sp.redo() && sp.active_sheet() == 1 && shows(a, sp, 0, 0, "10") && !sp.redo());

    // A formula that gives a date shows one, and undo takes the format back; a format the cell has already stays.
    sp.show_sheet(0);
    g.select(0, 8);
    type_text(w, "=DATE(2024,2,30)");
    press(w, key::kEnter);
    CHECK(shows(a, sp, 0, 8, "2024-03-01") && sp.sheet().format(0, 8) != 0 && sp.undo() && sp.sheet().format(0, 8) == 0 && sp.sheet().text(0, 8).empty());
    g.select(1, 0);
    type_text(w, "=DATE(2024,2,30)");
    press(w, key::kEnter);
    CHECK(shows(a, sp, 1, 0, "01/03/2024") && sp.undo() && shows(a, sp, 1, 0, "31/01/2025"));
    g.select(0, 8);
    type_text(w, "=YEAR(DATE(2024,2,30))");
    press(w, key::kEnter);
    CHECK(shows(a, sp, 0, 8, "2024") && sp.undo());

    // Copied cells bring their formats along; a date is text for others.
    sp.show_sheet(0);
    g.select(0, 0);
    g.select(2, 0, true);
    sp.copy_selection();
    String clip(a);
    CHECK(clipboard.get_text(&clip) && clip.view().equals("2\t31/01/2025\t=Second!$A$1*2\n"));
    g.select(0, 4);
    sp.paste();
    CHECK(shows(a, sp, 1, 4, "31/01/2025") && sp.sheet().text(2, 4).equals("=Second!$A$1*2") && g.selection_right() == 2 && g.selection_bottom() == 4);
    CHECK(sp.undo() && sp.sheet().text(1, 4).empty() && sp.sheet().format(1, 4) == 0);

    // A column that is dragged wider is a change like others.
    const Rect2D first = g.cell_rect(0, 0);
    const Point corner = g.window_origin();
    const int32_t edge = corner.x + first.x + static_cast<int32_t>(first.width) - 1, top = corner.y + 8;
    w.mouse_move(edge, top);
    w.mouse_button(edge, top, MouseButton::Left, true);
    w.mouse_move(edge + 40, top);
    w.mouse_button(edge + 40, top, MouseButton::Left, false);
    CHECK(g.column_width(0) == 200 && sp.sheet().column_width(0) == 200 && sp.undo() && g.column_width(0) == 160 && sp.redo() && g.column_width(0) == 200);

    // Each format by its extension, and back.
    static const char* const kNames[] = {"/o.xlsx", "/o.xls", "/o.xlsb", "/o.ods", "/o.xml"};
    for (const char* name : kNames) {
      CHECK(sp.save_file(StringView(name)) && !sp.modified() && sp.path().equals(StringView(name)));
      CHECK(sp.new_document() && sp.sheet_count() == 1 && !sp.sheet_list().visible() && sp.open_file(StringView(name)));
      CHECK(sp.sheet_count() == 2 && sp.active_sheet() == 0 && shows(a, sp, 1, 0, "31/01/2025") && shows(a, sp, 2, 0, "20") && sp.sheet().text(2, 0).equals("=Second!$A$1*2") && g.column_width(0) == 200);
    }
    // A format of one sheet: the others are not in the file, so the workbook still counts as changed.
    g.select(5, 5);
    type_text(w, "x");
    press(w, key::kEnter);
    CHECK(!sp.save_file("/one.csv") && sp.modified() && sp.status_label().text().first(29).equals("Only the sheet \"First\" was sa"));
    CHECK(sp.save_file("/whole.xlsx") && !sp.modified() && sp.open_file("/one.csv") && sp.sheet_count() == 1 && shows(a, sp, 2, 0, "20") && sp.format() == spreadsheet::FileFormat::Csv);

    // Text keeps the separator it had.
    CHECK(sp.open_file("/semi.csv") && shows(a, sp, 1, 1, "2"));
    g.select(1, 1);
    type_text(w, "3");
    press(w, key::kEnter);
    CHECK(sp.save_file());
    UniquePointer<filesystem::IFile> f;
    char got[16] = {};
    uint64_t n = 0;
    CHECK(fs.open_file("/semi.csv", filesystem::OpenMode::Read, &f) == filesystem::Status::Ok && f->read(0, ByteView(reinterpret_cast<uint8_t*>(got), 15), &n) == filesystem::Status::Ok && !strcmp(got, "a;b\n1;3\n"));
    f.reset();

    // A file that cannot be read leaves what is open alone.
    CHECK(!sp.open_file("/bad.xlsx") && sp.path().equals("/semi.csv") && shows(a, sp, 1, 1, "3") && sp.status_label().text().first(32).equals("\"bad.xlsx\" could not be opened: "));
    CHECK(!sp.save_file("/x.sxc") && sp.path().equals("/semi.csv"));
    g.select_all();
    CHECK(sp.summary_label().text().first(8).equals("Count: 2"));
    sp.copy_selection();
    CHECK(clipboard.get_text(&clip) && clip.view().equals("a\tb\n1\t3\n"));   // (as far as the sheet is used)
    w.render();
    mgr.remove_window(&sp);
    w.set_clipboard(nullptr);
  }
  CHECK(a.live == 0);
}

// The Video Viewer: its list follows the sources, it watches the one picked (only while open), shows its pictures fitted, and says when the source
// went or cannot be shown.
static void test_video_viewer() {
  TestAllocator a;
  {
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    struct FakeSources final : desktop::IVideoSources {
      std::vector<std::pair<uint32_t, std::string>> list = {{5, "Fake Webcam"}, {9, "Screen"}};
      uint32_t watching = 0;
      int watches = 0;
      uint64_t frame = 0;
      bool encoded = false;
      uint32_t source_count() override { return uint32_t(list.size()); }
      bool source(uint32_t index, uint32_t* id, String* name) override {
        if (index >= list.size()) return false;
        *id = list[index].first;
        name->assign(StringView(list[index].second.c_str()));
        return true;
      }
      bool watch(uint32_t id) override {
        ++watches;
        watching = id;
        return id == 0 || id == 5 || id == 9;
      }
      bool latest(uint64_t* sequence, List<uint32_t>* pixels, uint32_t* width, uint32_t* height, StringView* why) override {
        *why = StringView();
        if (encoded) { *why = "Encoded video (not shown)"; return false; }
        if (!watching || frame <= *sequence) return false;
        *sequence = frame;
        const uint32_t w = watching == 5 ? 64 : 32, h = 16;
        pixels->clear();
        for (uint32_t i = 0; i < w * h; ++i) pixels->push_back(0xFF000000u | watching);
        *width = w;
        *height = h;
        return true;
      }
    } sources;
    d.set_video_sources(&sources);
    CHECK(d.start_button().menu().item_count() == 34);
    d.open_video_viewer();
    desktop::VideoViewer& v = d.video_viewer();
    CHECK(v.manager() && v.source_list().item_count() == 2 && v.source_list().selected_index() == 0 && sources.watching == 5);
    sources.frame = 1;
    d.pump(2000000);
    CHECK(v.picture_width() == 64 && v.picture_height() == 16 && v.pictures() == 1 && v.status() == StringView("64 x 16"));
    d.pump(2010000);
    CHECK(v.pictures() == 1);      // (nothing new)
    v.source_list().set_selected_index(1);
    CHECK(sources.watching == 9);
    sources.frame = 2;
    d.pump(2020000);
    CHECK(v.picture_width() == 32 && v.pictures() == 2);
    sources.encoded = true;
    d.pump(2030000);
    CHECK(v.status() == StringView("Encoded video (not shown)"));
    sources.encoded = false;
    // the source watched goes: it says so and watches nothing
    sources.list.pop_back();
    d.pump(4000000);
    CHECK(v.source_list().item_count() == 1 && v.status() == StringView("The source is no longer there. Choose another one."));
    // closed: it watches nothing more
    v.source_list().set_selected_index(0);
    CHECK(sources.watching == 5);
    v.close();
    d.pump(4100000);
    CHECK(!v.manager() && sources.watching == 0);
    d.set_video_sources(nullptr);
  }
  CHECK(a.live == 0);
}

// The calculator: arithmetic from the keypad and the keyboard, and the same tab behavior as the other programs (Start menu, "+", dragging out and
// between windows, session).
static void test_calculator() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();
    gui::WindowManager& m = d.windows();

    desktop::Calculator& c = d.calculator();
    auto keys = [&](const char* text) {
      for (const char* k = text; *k; ++k) {
        KeyArgs args;
        args.character = *k;
        c.on_key(args);
      }
    };
    CHECK(c.display().equals("0"));
    keys("12+30*2=");
    CHECK(c.display().equals("84"));
    keys("/0=");
    CHECK(c.display().equals("Cannot divide by zero"));
    c.press_clear();
    keys("1.5+2.25=");
    CHECK(c.display().equals("3.75"));
    c.press_clear();
    keys("7");
    c.press_negate();
    CHECK(c.display().equals("-7"));
    c.press_backspace();
    CHECK(c.display().equals("0"));

    // The numeric keypad types like the main keys (usages 0x59-0x61 are 1-9, 0x62 is 0, 0x63 is ".", 0x57 is +, 0x58 is Enter).
    c.press_clear();
    auto keypad = [&](std::initializer_list<uint8_t> usages) {
      for (uint8_t usage : usages) {
        KeyArgs args;
        args.usage = usage;
        args.character = hardware::key_to_ascii(usage, 0);
        c.on_key(args);
      }
    };
    keypad({0x59, 0x62, 0x57, 0x5B, 0x58});   // 10+3, Enter
    CHECK(c.display().equals("13"));
    c.press_clear();
    keypad({0x5F, 0x63, 0x5D, 0x56, 0x5A, 0x55, 0x5B, 0x54, 0x5A, 0x58});   // 7.5-2*3/2 left to right
    CHECK(c.display().equals("8.25"));

    // The Start menu opens a calculator; a second one opens a second window.
    desktop::Calculator* c1 = d.open_calculator();
    CHECK(c1 == &d.calculator() && d.calculator_count() == 1 && c1->app_kind() == desktop::Desktop::kAppCalculator);
    auto* h1 = static_cast<gui::TabFrame*>(c1->host());
    CHECK(h1 && c1->embedded() && h1->tab_count() == 1 && h1->title().equals("Calculator"));
    put(h1, {20, 20, 300, 400});
    w.layout();
    // The keypad buttons work with the mouse.
    c1->press_clear();
    c1->press_digit('9');
    CHECK(c1->display().equals("9"));

    // "+": another calculator tab of the same window.
    const Rect2D plus = h1->new_tab_button_rect();
    const Point po = h1->window_origin();
    click(w, po.x + plus.x + 8, po.y + plus.y + 6);
    CHECK(h1->tab_count() == 2 && d.calculator_count() == 2 && m.window_count() == 1);
    Frame* second = h1->tab_at(1);
    CHECK(second->app_kind() == desktop::Desktop::kAppCalculator && h1->selected() == second);

    // Dragging the second tab out of the window gives it a window of its own.
    Point tp = tab_point(h1, 1);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    w.mouse_move(tp.x + 100, tp.y + 300);
    CHECK(w.dragging());
    w.mouse_button(tp.x + 100, tp.y + 300, MouseButton::Left, false);
    CHECK(m.window_count() == 2 && h1->tab_count() == 1 && second->host() && second->host() != h1);
    auto* h2 = static_cast<gui::TabFrame*>(second->host());
    put(h2, {400, 20, 300, 400});
    w.layout();

    // Dragging it back onto the first window's strip moves it there and closes the emptied window.
    tp = tab_point(h2, 0);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    const Point strip = tab_point(h1, 0, 100);
    w.mouse_move(strip.x + 40, strip.y);
    w.mouse_move(strip.x, strip.y);
    w.mouse_button(strip.x, strip.y, MouseButton::Left, false);
    CHECK(h1->tab_count() == 2 && h1->tab_at(1) == second && m.window_count() == 1 && h2->manager() == nullptr);
    d.step(1000000);
  }
  CHECK(a.live == 0);
}

// The calculator is kept by a session like the other programs.
static void test_calculator_session() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    database::local::LocalDatabase system_db(a, &fs, "/AppStore/System/system.db");
    system_db.open();
    database::local::SystemSettings settings(a, system_db);
    {
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      d.set_settings(&settings);
      desktop::Calculator* c1 = d.open_calculator();
      d.open_calculator(static_cast<gui::TabFrame*>(c1->host()));
      CHECK(d.save_session() == 1);
    }
    {
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      d.set_settings(&settings);
      CHECK(d.restore_session() == 1 && d.calculator_count() == 2 && d.windows().window_count() == 1);
    }
  }
  CHECK(a.live == 0);
}

// The to-do list: items are added into buckets, completed ones leave the list, the list is kept in /AppStore/Todo across a restart, and the window has
// the same tab behavior as the other programs (Start menu, "+", dragging out and between windows, session).
static void test_todo() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    database::local::LocalDatabase system_db(a, &fs, "/AppStore/System/system.db");
    system_db.open();
    database::local::SystemSettings settings(a, system_db);
    uint32_t kept = 0;
    {
      Screen screen(a, 1000, 700);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      d.set_settings(&settings);
      Window& w = d.window();
      gui::WindowManager& m = d.windows();

      desktop::Todo& t = d.todo();
      CHECK(t.item_count() == 0 && t.filter() == desktop::Todo::kShowOpen && !t.done_button().enabled());
      CHECK(!t.add_item() && !t.status().empty());   // nothing written
      // Items go into the bucket chosen in the form.
      t.text_box().set_text("Buy milk");
      t.bucket_box().set_selected_index(static_cast<int32_t>(desktop::Bucket::Today));
      CHECK(t.add_item() && t.text_box().text().empty() && t.item_count() == 1);
      t.text_box().set_text("File taxes");
      t.bucket_box().set_selected_index(static_cast<int32_t>(desktop::Bucket::NextWeek));
      CHECK(t.add_item());
      t.text_box().set_text("Learn Rust");
      t.bucket_box().set_selected_index(static_cast<int32_t>(desktop::Bucket::Someday));
      CHECK(t.add_item() && t.item_count() == 3 && d.todo_store().open_count() == 3);
      String cell(a);
      CHECK(t.list().item_text(0, 0, &cell) && cell.view().equals("Buy milk") && t.list().item_text(0, 1, &cell) && cell.view().equals("Today"));
      CHECK(t.list().item_text(2, 1, &cell) && cell.view().equals("Someday"));   // (Today ... Someday)

      // A bucket narrows the list.
      t.set_filter(desktop::Todo::kShowNextWeek);
      CHECK(t.item_count() == 1 && t.list().item_text(0, 0, &cell) && cell.view().equals("File taxes"));
      t.set_filter(desktop::Todo::kShowOpen);

      // Completing an item takes it off the list; it shows under Completed, where it can be restored.
      t.select_item(0);
      CHECK(t.selected_id() != 0 && t.done_button().enabled() && t.text_box().text().equals("Buy milk"));
      CHECK(t.complete_item() && t.item_count() == 2 && d.todo_store().done_count() == 1);
      for (uint32_t i = 0; i < t.item_count(); ++i) CHECK(!(t.list().item_text(i, 0, &cell) && cell.view().equals("Buy milk")));
      t.set_filter(desktop::Todo::kShowCompleted);
      CHECK(t.item_count() == 1 && t.done_button().text().equals("Restore") && t.clear_button().enabled());
      t.select_item(0);
      CHECK(t.complete_item() && t.item_count() == 0 && d.todo_store().done_count() == 0);   // (restored)
      t.set_filter(desktop::Todo::kShowOpen);
      CHECK(t.item_count() == 3);

      // Changing an item and deleting one.
      t.select_item(1);
      t.text_box().set_text("File the taxes");
      t.bucket_box().set_selected_index(static_cast<int32_t>(desktop::Bucket::ThisWeek));
      CHECK(t.update_item() && t.list().item_text(1, 0, &cell) && cell.view().equals("File the taxes") && t.list().item_text(1, 1, &cell) && cell.view().equals("This week"));
      t.select_item(2);
      CHECK(t.delete_item() && t.item_count() == 2);
      t.select_item(0);
      kept = t.selected_id();
      CHECK(t.complete_item() && t.item_count() == 1);   // ("Buy milk" is done again, "File the taxes" is open)

      // Opening a window shows the list; its tab can be dragged out and back like the others.
      desktop::Todo* t1 = d.open_todo();
      CHECK(t1 == &d.todo() && d.todo_count() == 1 && t1->app_kind() == desktop::Desktop::kAppTodo);
      auto* h1 = static_cast<gui::TabFrame*>(t1->host());
      CHECK(h1 && t1->embedded() && h1->tab_count() == 1 && h1->title().equals("To-Do"));
      put(h1, {20, 20, 520, 500});
      w.layout();

      // Right-clicking an item opens its menu: move it to another bucket, mark it complete, put it back.
      {
        Rect2D row;
        CHECK(t1->list().item_rect(0, &row));
        const Point lo = t1->list().window_origin();
        const int32_t rx = lo.x + row.x + 10, ry = lo.y + row.y + 4;
        gui::ContextMenu& menu = t1->item_menu();
        CHECK(t1->list().context_menu() == &menu);
        right_click(w, rx, ry);
        CHECK(menu.open() && menu.find_item("Move to This Week")->checked() && !menu.find_item("Move to This Week")->enabled());
        CHECK(menu.find_item("Move to Tomorrow")->enabled() && menu.find_item("Mark Complete")->text.view().equals("Mark Complete"));
        w.close_popup();
        CHECK(choose_context(w, menu, rx, ry, "Move to Tomorrow") && t1->item_count() == 1 && d.todo_store().open_count(desktop::Bucket::Tomorrow) == 1);
        CHECK(d.todo_store().open_count(desktop::Bucket::ThisWeek) == 0 && t1->bucket_box().selected_index() == static_cast<int32_t>(desktop::Bucket::Tomorrow));
        CHECK(choose_context(w, menu, rx, ry, "Move to This Week") && d.todo_store().open_count(desktop::Bucket::ThisWeek) == 1);
        CHECK(choose_context(w, menu, rx, ry, "Mark Complete") && t1->item_count() == 0 && d.todo_store().done_count() == 2);
        t1->set_filter(desktop::Todo::kShowCompleted);
        CHECK(t1->item_count() == 2 && t1->list().item_rect(0, &row));
        const int32_t cy = lo.y + row.y + 4;
        right_click(w, rx, cy);
        CHECK(menu.open() && menu.find_item("Restore") && !menu.find_item("Move to Today")->enabled());
        w.close_popup();
        CHECK(choose_context(w, menu, rx, cy, "Restore") && d.todo_store().done_count() == 1);
        t1->set_filter(desktop::Todo::kShowOpen);
        CHECK(t1->item_count() == 1);
      }
      const Rect2D plus = h1->new_tab_button_rect();
      const Point po = h1->window_origin();
      click(w, po.x + plus.x + 8, po.y + plus.y + 6);
      CHECK(h1->tab_count() == 2 && d.todo_count() == 2 && m.window_count() == 1);
      Frame* second = h1->tab_at(1);
      CHECK(second->app_kind() == desktop::Desktop::kAppTodo && h1->selected() == second && static_cast<desktop::Todo*>(second)->item_count() == 1);

      Point tp = tab_point(h1, 1);
      w.mouse_move(tp.x, tp.y);
      w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
      w.mouse_move(tp.x + 100, tp.y + 300);
      CHECK(w.dragging());
      w.mouse_button(tp.x + 100, tp.y + 300, MouseButton::Left, false);
      CHECK(m.window_count() == 2 && h1->tab_count() == 1 && second->host() && second->host() != h1);
      auto* h2 = static_cast<gui::TabFrame*>(second->host());
      put(h2, {560, 20, 400, 500});
      w.layout();
      tp = tab_point(h2, 0);
      w.mouse_move(tp.x, tp.y);
      w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
      const Point strip = tab_point(h1, 0, 100);
      w.mouse_move(strip.x + 40, strip.y);
      w.mouse_move(strip.x, strip.y);
      w.mouse_button(strip.x, strip.y, MouseButton::Left, false);
      CHECK(h1->tab_count() == 2 && h1->tab_at(1) == second && m.window_count() == 1 && h2->manager() == nullptr);
      CHECK(d.save_session() == 1);
      d.step(1000000);
    }
    {
      // After a restart the items (and the window) are as they were.
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      d.set_settings(&settings);
      CHECK(d.todo_store().count() == 2 && d.todo_store().open_count() == 1 && d.todo_store().done_count() == 1);
      CHECK(d.restore_session() == 1 && d.todo_count() == 2 && d.windows().window_count() == 1 && d.todo().item_count() == 1);
      desktop::TodoStore::Item item(a);
      CHECK(d.todo_store().get(kept, &item) && item.done);
    }
  }
  CHECK(a.live == 0);
}

// The clock the calendar and email tests use as "now".
static desktop::DateTime g_calendar_now;
static bool calendar_clock(void*, desktop::DateTime* out) {
  *out = g_calendar_now;
  return true;
}

// The email application: messages are read, written, sent (kept in Sent), saved as drafts, replied to and forwarded, kept in /AppStore/Email across a restart,
// and the message chosen in the list makes a task on the to-do list and an appointment in the calendar.
struct FakeMailTransport final : network::mail::IMailTransport {
  explicit FakeMailTransport(allocators::IAllocator& allocator) : allocator(allocator) {}
  bool accept_send = false, accept_receive = true;
  int sends = 0, receives = 0;
  bool send(const network::mail::MailAccount&, const network::mail::OutgoingMail&, String* error) override {
    ++sends;
    if (!accept_send) {
      if (error) error->assign("server refused the message");
      return false;
    }
    return true;
  }
  bool receive(const network::mail::MailAccount&, List<network::mail::IncomingMail>* out, String* error) override {
    ++receives;
    out->clear();
    if (!accept_receive) {
      if (error) error->assign("server did not answer");
      return false;
    }
    network::mail::IncomingMail message(allocator);
    message.from.assign("server@example.com");
    message.to.assign("me@example.com");
    message.subject.assign("Server message");
    message.body.assign("From IMAP");
    message.remote_id.assign("42");
    out->push_back(static_cast<network::mail::IncomingMail&&>(message));
    return true;
  }
  allocators::IAllocator& allocator;
};

static void test_email() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    FakeMailTransport mail(a);
    database::local::LocalDatabase system_db(a, &fs, "/AppStore/System/system.db");
    system_db.open();
    database::local::SystemSettings settings(a, system_db);
    g_calendar_now = {2026, 10, 27, 14, 5};
    uint32_t chosen = 0;
    {
      Screen screen(a, 1000, 700);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_clock_source(&calendar_clock, nullptr);
      d.set_file_system(&fs);
      d.set_settings(&settings);
      Window& w = d.window();
      gui::WindowManager& m = d.windows();
      desktop::Email* e1 = d.open_email();
      CHECK(e1 == &d.email() && d.email_count() == 1 && e1->app_kind() == desktop::Desktop::kAppEmail);
      network::mail::MailAccount account(a);
      account.address.assign("me@example.com");
      account.smtp_host.assign("smtp.example.com");
      account.imap_host.assign("imap.example.com");
      e1->set_account(account);
      e1->set_transport(&mail);
      auto* h1 = static_cast<gui::TabFrame*>(e1->host());
      CHECK(h1 && e1->embedded() && h1->title().equals("Email"));
      put(h1, {10, 10, 900, 640});
      w.layout();
      CHECK(e1->folder() == desktop::MailFolder::Inbox && e1->message_count() == 0 && e1->new_button().enabled() && !e1->send_button().enabled());

      // Messages in the store show in the list, the newest first; selecting one marks it read and shows it.
      const int64_t morning = desktop::local_minutes({2026, 10, 27}, 9, 0), later = desktop::local_minutes({2026, 10, 27}, 10, 0);
      const uint32_t first = d.email_store().add(desktop::MailFolder::Inbox, "alice@example.com", "me@example.com", "", "Meeting tomorrow", "Can we meet at 10?", morning);
      const uint32_t second = d.email_store().add(desktop::MailFolder::Inbox, "bob@example.com", "me@example.com", "carol@example.com", "Invoice", "See the details.", later);
      CHECK(first && second && d.email_store().unread_count() == 2);
      e1->refresh();
      CHECK(e1->message_count() == 2 && h1->title().equals("Email"));
      String cell(a);
      CHECK(e1->list().item_text(0, 0, &cell) && cell.view().equals("bob@example.com") && e1->list().item_text(0, 1, &cell) && cell.view().equals("Invoice"));
      e1->select_message(0);
      CHECK(e1->selected_id() == second && !e1->composing() && e1->from_box().text().equals("bob@example.com") &&
            e1->to_box().text().equals("me@example.com") && e1->cc_box().text().equals("carol@example.com") &&
            e1->subject_box().text().equals("Invoice") && e1->body_editor().text().equals("See the details."));
      CHECK(d.email_store().unread_count() == 1);

      // A new message is written and sent: it is kept in Sent, marked read.
      CHECK(!e1->send_message() && !e1->status().empty());
      CHECK(e1->new_message() && e1->composing() && e1->to_box().text().empty() && !e1->send_button().enabled());
      e1->from_box().set_text("me@example.com");
      e1->to_box().set_text("dave@example.com");
      e1->subject_box().set_text("Hello");
      e1->body_editor().set_text("Hi Dave");
      CHECK(e1->dirty() && e1->send_button().enabled());
      // The server refuses it first: Send fails, the window stays in the form and nothing goes to Sent.
      mail.accept_send = false;
      CHECK(!e1->send_message() && e1->composing() && d.email_store().count(desktop::MailFolder::Sent) == 0 &&
            e1->status().find("was not sent") != StringView::npos);
      mail.accept_send = true;
      CHECK(e1->send_message() && !e1->composing() && d.email_store().count(desktop::MailFolder::Sent) == 1 && e1->status().equals("Message sent.") && mail.sends == 2);
      List<desktop::EmailStore::Message> sent(a);
      d.email_store().messages(desktop::MailFolder::Sent, &sent);
      CHECK(sent.count() == 1 && sent[0].to.view().equals("dave@example.com") && sent[0].subject.view().equals("Hello") && sent[0].read);

      // A draft is saved, changed and sent; it leaves Drafts.
      CHECK(e1->new_message());
      e1->to_box().set_text("erin@example.com");
      e1->subject_box().set_text("Draft");
      e1->body_editor().set_text("Unfinished");
      CHECK(e1->save_draft() && d.email_store().count(desktop::MailFolder::Drafts) == 1);
      e1->subject_box().set_text("Draft changed");
      CHECK(e1->save_draft() && d.email_store().count(desktop::MailFolder::Drafts) == 1);
      e1->body_editor().set_text("Finished");
      CHECK(e1->send_message() && d.email_store().count(desktop::MailFolder::Drafts) == 0 && d.email_store().count(desktop::MailFolder::Sent) == 2);

      // Reply and Forward fill the form from the message chosen in the list.
      e1->select_folder(desktop::MailFolder::Inbox);
      CHECK(e1->message_count() == 2);
      e1->select_message(1);
      CHECK(e1->selected_id() == first);
      CHECK(e1->reply() && e1->composing() && e1->to_box().text().equals("alice@example.com") &&
            e1->subject_box().text().equals("Re: Meeting tomorrow"));
      CHECK(e1->body_editor().text().starts_with("> Can we meet at 10?"));
      e1->select_folder(desktop::MailFolder::Inbox);
      e1->select_message(1);
      CHECK(e1->forward() && e1->composing() && e1->to_box().text().empty() && e1->subject_box().text().equals("Fwd: Meeting tomorrow"));
      CHECK(e1->body_editor().text().find("Forwarded message") != StringView::npos);
      e1->select_folder(desktop::MailFolder::Inbox);

      // Add Task makes a to-do item in the chosen bucket and links the message to it.
      e1->select_message(0);
      CHECK(e1->selected_id() == second);
      e1->task_bucket_box().set_selected_index(static_cast<int32_t>(desktop::Bucket::Tomorrow));
      CHECK(e1->create_task() && d.todo_store().count() == 1 && d.todo_store().open_count(desktop::Bucket::Tomorrow) == 1);
      List<desktop::TodoStore::Item> tasks(a);
      d.todo_store().open_items(&tasks);
      CHECK(tasks.count() == 1 && tasks[0].title.view().equals("Invoice") && tasks[0].bucket == desktop::Bucket::Tomorrow);
      CHECK(!e1->create_task() && !e1->status().empty());
      desktop::EmailStore::Message linked(a);
      CHECK(d.email_store().get(second, &linked) && linked.task_id == tasks[0].id);

      // Add to Calendar makes an appointment on the chosen day and time and links the message to it.
      e1->meeting_date_box().set_date({2026, 10, 28});
      e1->hour_box().set_value(10);
      e1->minute_box().set_value(30);
      e1->length_box().set_value(45);
      e1->remind_box().set_value(15);
      CHECK(e1->add_to_calendar() && d.calendar_store().count() == 1);
      List<desktop::CalendarStore::Occurrence> occurrences(a);
      d.calendar_store().occurrences_on(gui::days_from_date({2026, 10, 28}), &occurrences);
      CHECK(occurrences.count() == 1 && occurrences[0].title.view().equals("Invoice") && occurrences[0].time_of_day() == 10 * 60 + 30 &&
            occurrences[0].minutes == 45);
      CHECK(!e1->add_to_calendar() && !e1->status().empty());
      CHECK(d.email_store().get(second, &linked) && linked.event_id == occurrences[0].id);

      // Delete asks first, with Cancel as the default; a message moves to Trash and comes back, one in Trash is deleted for good.
      e1->select_message(1);
      CHECK(e1->ask_delete() && e1->question().showing() && e1->question().default_choice() == gui::MessageDialog::Choice::Decline);
      e1->question().accept_button().click();
      CHECK(d.email_store().count(desktop::MailFolder::Trash) == 1 && d.email_store().count(desktop::MailFolder::Inbox) == 1 && e1->message_count() == 1);
      e1->select_folder(desktop::MailFolder::Trash);
      CHECK(e1->message_count() == 1);
      e1->select_message(0);
      CHECK(e1->restore_message() && d.email_store().count(desktop::MailFolder::Trash) == 0 && d.email_store().count(desktop::MailFolder::Inbox) == 2);
      e1->select_folder(desktop::MailFolder::Inbox);
      e1->select_message(1);
      CHECK(e1->delete_message() && d.email_store().count(desktop::MailFolder::Trash) == 1);
      e1->select_folder(desktop::MailFolder::Trash);
      e1->select_message(0);
      CHECK(e1->ask_delete() && e1->question().showing());
      e1->question().accept_button().click();
      CHECK(d.email_store().count(desktop::MailFolder::Trash) == 0 && d.email_store().count(desktop::MailFolder::Inbox) == 1);

      // The window's tab can be duplicated like the others, and the session remembers it.
      const Rect2D plus = h1->new_tab_button_rect();
      const Point po = h1->window_origin();
      click(w, po.x + plus.x + 8, po.y + plus.y + 6);
      CHECK(h1->tab_count() == 2 && d.email_count() == 2 && m.window_count() == 1);
      Frame* second_tab = h1->tab_at(1);
      CHECK(second_tab->app_kind() == desktop::Desktop::kAppEmail && h1->selected() == second_tab && static_cast<desktop::Email*>(second_tab)->message_count() == 1);
      chosen = second;
      CHECK(d.save_session() == 1);
      d.step(1000000);
    }
    {
      // After a restart the messages (and the window) are as they were.
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      d.set_settings(&settings);
      CHECK(d.email_store().count() == 3 && d.email_store().count(desktop::MailFolder::Inbox) == 1 && d.email_store().count(desktop::MailFolder::Sent) == 2);
      CHECK(d.restore_session() == 1 && d.email_count() == 2 && d.windows().window_count() == 1 && d.email().message_count() == 1);
      desktop::EmailStore::Message message(a);
      CHECK(d.email_store().get(chosen, &message) && message.folder == desktop::MailFolder::Inbox && message.subject.view().equals("Invoice"));
      // The account settings survive; the password does not, so it has to be entered again.
      network::mail::MailAccount saved(a);
      CHECK(d.email_store().account(&saved) && saved.smtp_host.view().equals("smtp.example.com") && saved.imap_host.view().equals("imap.example.com") &&
            saved.password.empty());
      // Receive adds each server message once, and says why when the server fails.
      FakeMailTransport incoming(a);
      d.email().set_transport(&incoming);
      const uint32_t inbox = d.email_store().count(desktop::MailFolder::Inbox);
      CHECK(d.email().receive_mail() && d.email_store().count(desktop::MailFolder::Inbox) == inbox + 1 &&
            d.email().status().equals("Received 1 message."));
      CHECK(d.email().receive_mail() && d.email_store().count(desktop::MailFolder::Inbox) == inbox + 1 &&
            d.email().status().equals("No new messages."));
      incoming.accept_receive = false;
      CHECK(!d.email().receive_mail() && d.email_store().count(desktop::MailFolder::Inbox) == inbox + 1 &&
            d.email().status().find("was not received") != StringView::npos);

      // The Account dialog chooses POP3 or Exchange as the incoming protocol, sets the default port and saves the choice.
      CHECK(d.email().configure_account() && d.email().account_dialog().showing());
      desktop::EmailAccountDialog& dialog = d.email().account_dialog();
      dialog.protocol_box().set_selected_index(1);
      CHECK(dialog.imap_port_box().text().equals("995"));
      dialog.imap_host_box().set_text("pop.example.com");
      dialog.save_button().click();
      network::mail::MailAccount changed(a);
      CHECK(!dialog.showing() && d.email_store().account(&changed) && changed.incoming_protocol == network::mail::MailProtocol::Pop3 &&
            changed.imap_host.view().equals("pop.example.com") && changed.imap_port == 995);
      CHECK(d.email().configure_account() && dialog.showing());
      dialog.protocol_box().set_selected_index(2);
      CHECK(dialog.imap_port_box().text().equals("443"));
      dialog.imap_security_box().set_selected_index(1);
      dialog.save_button().click();
      CHECK(dialog.showing() && dialog.message_label().text().equals("Exchange uses Plain or TLS, not STARTTLS."));
      dialog.imap_security_box().set_selected_index(2);
      dialog.save_button().click();
      CHECK(!dialog.showing() && d.email().account().incoming_protocol == network::mail::MailProtocol::Exchange &&
            d.email_store().account(&changed) && changed.incoming_protocol == network::mail::MailProtocol::Exchange);
      // The Exchange account takes an OAuth2 token for sign-in; it stays in memory, not on the disk.
      CHECK(d.email().configure_account() && dialog.showing() && dialog.oauth_token_box().text().empty());
      dialog.oauth_token_box().set_text("eyJ0b2tlbi1leGFtcGxl");
      dialog.save_button().click();
      CHECK(!dialog.showing() && d.email().account().oauth_token.view().equals("eyJ0b2tlbi1leGFtcGxl") &&
            d.email_store().account(&changed) && changed.oauth_token.view().equals("eyJ0b2tlbi1leGFtcGxl"));
      CHECK(d.email().configure_account() && dialog.oauth_token_box().text().equals("eyJ0b2tlbi1leGFtcGxl"));
      dialog.cancel_button().click();
    }
  }
  CHECK(a.live == 0);
}

// The calendar: appointments are added and changed with the form, kept in /AppStore/Calendar across a restart, and announced as toasts when their time comes.
static void test_calendar() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    g_calendar_now = {2026, 10, 27, 14, 5};
    {
      Screen screen(a, 1000, 700);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_clock_source(&calendar_clock, nullptr);
      d.set_file_system(&fs);
      desktop::Calendar* c = d.open_calendar();
      CHECK(c == &d.calendar() && d.calendar_count() == 1 && c->app_kind() == desktop::Desktop::kAppCalendar);
      auto* h = static_cast<gui::TabFrame*>(c->host());
      CHECK(h && h->title().equals("Calendar"));
      put(h, {20, 20, 700, 460});
      d.window().layout();
      CHECK(c->selected_date() == gui::Date({2026, 10, 27}) && c->event_count() == 0);

      // A day is chosen with the mouse.
      const gui::Rect2D cell = c->grid().cell_of({2026, 10, 28});
      CHECK(cell.width > 0);
      gui::MouseArgs click;
      click.x = cell.x + 4;
      click.y = cell.y + 4;
      click.button = MouseButton::Left;
      c->grid().on_mouse_down(click);
      CHECK(c->selected_date() == gui::Date({2026, 10, 28}));
      c->go_to_today();
      CHECK(c->selected_date() == gui::Date({2026, 10, 27}));

      // The form: nothing is added without a title.
      CHECK(!c->add_event() && c->event_count() == 0);
      c->title_box().set_text("Dentist");
      c->hour_box().set_value(14);
      c->minute_box().set_value(30);
      c->length_box().set_value(45);
      c->remind_box().set_value(10);
      CHECK(c->add_event() && c->event_count() == 1 && c->list().item_count() == 1 && c->status().equals("Added."));
      String cell_text(a);
      CHECK(c->list().item_text(0, 0, &cell_text) && cell_text.view().equals("14:30"));
      CHECK(c->list().item_text(0, 1, &cell_text) && cell_text.view().equals("Dentist"));
      CHECK(c->selected_event() == 0 && c->title_box().text().equals(""));   // (the form is empty again for the next one)
      c->select_event(0);
      CHECK(c->title_box().text().equals("Dentist") && c->hour_box().value() == 14 && c->minute_box().value() == 30 && c->length_box().value() == 45 && c->remind_box().value() == 10);
      c->title_box().set_text("Dentist (moved)");
      c->hour_box().set_value(15);
      CHECK(c->update_event() && c->event_count() == 1);
      CHECK(c->list().item_text(0, 0, &cell_text) && cell_text.view().equals("15:30"));
      CHECK(d.calendar_store().count() == 1);

      // Other days have their own list.
      c->select_date({2026, 10, 28});
      CHECK(c->event_count() == 0 && !c->delete_event() && c->status().equals("Choose an appointment first."));
      c->select_date({2026, 10, 27});
      CHECK(c->event_count() == 1);
      c->select_event(0);

      // Announcements: not before the reminder time, then once.
      const int64_t start = desktop::local_minutes({2026, 10, 27}, 15, 30);
      CHECK(d.announce_calendar(start - 11) == 0 && d.toasts().count() == 0);
      CHECK(d.announce_calendar(start - 10) == 1 && d.toasts().count() == 1);
      CHECK(d.announce_calendar(start - 9) == 0 && d.toasts().count() == 1);
    }
    {
      // After a restart the appointment is still there, and it is not announced a second time.
      Screen screen(a, 1000, 700);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      g_calendar_now = {2026, 10, 27, 15, 25};
      d.set_clock_source(&calendar_clock, nullptr);
      d.set_file_system(&fs);
      CHECK(d.calendar_store().count() == 1);
      d.step(1000000);
      CHECK(d.toasts().count() == 0);
      desktop::Calendar* c = d.open_calendar();
      CHECK(c->event_count() == 1);
      c->select_event(0);
      CHECK(c->delete_event() && c->event_count() == 0 && d.calendar_store().count() == 0);

      // The desktop looks at the clock by itself: an appointment ten minutes away is announced when the minute comes.
      c->title_box().set_text("Call");
      c->hour_box().set_value(15);
      c->minute_box().set_value(40);
      c->length_box().set_value(0);
      c->remind_box().set_value(15);
      CHECK(c->add_event());
      g_calendar_now = {2026, 10, 27, 15, 26};
      d.step(2000000);
      CHECK(d.toasts().count() == 1);
    }
    {
      Screen screen(a, 1000, 700);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      CHECK(d.calendar_store().count() == 1);
    }
  }
  CHECK(a.live == 0);
}

// Birthdays and holidays: all-day appointments that repeat, made with the form.
static void test_calendar_recurrence() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    g_calendar_now = {2026, 3, 13, 22, 0};
    {
      Screen screen(a, 1000, 700);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_clock_source(&calendar_clock, nullptr);
      d.set_file_system(&fs);
      desktop::Calendar* c = d.open_calendar();
      auto* h = static_cast<gui::TabFrame*>(c->host());
      put(h, {20, 20, 700, 500});
      d.window().layout();
      CHECK(c->repeat_box().item_count() == 5 && !c->every_box().enabled() && c->hour_box().enabled());

      c->select_date({2026, 3, 14});
      c->title_box().set_text("Ada's birthday");
      c->all_day_box().set_checked(true);
      CHECK(!c->hour_box().enabled() && !c->minute_box().enabled() && !c->length_box().enabled());
      c->repeat_box().set_selected_index(4);   // Yearly
      CHECK(c->every_box().enabled() && c->until_check().enabled() && !c->until_box().enabled());
      c->remind_box().set_value(0);
      CHECK(c->add_event() && c->event_count() == 1);
      String text(a);
      CHECK(c->list().item_text(0, 0, &text) && text.view().equals("All day"));
      CHECK(c->list().item_text(0, 2, &text) && text.view().equals("Yearly"));

      // It is on that day in other years, and only that day.
      c->select_date({2031, 3, 14});
      CHECK(c->event_count() == 1);
      c->select_date({2031, 3, 15});
      CHECK(c->event_count() == 0);
      c->select_date({2025, 3, 14});
      CHECK(c->event_count() == 0);   // (before the first one)

      // A last day before the appointment is refused; a weekly one with a last day stops there.
      c->select_date({2026, 4, 1});
      c->title_box().set_text("Class");
      c->all_day_box().set_checked(false);
      c->hour_box().set_value(18);
      c->repeat_box().set_selected_index(2);   // Weekly
      c->until_check().set_checked(true);
      c->until_box().set_date({2026, 3, 1});
      CHECK(!c->add_event() && c->status().equals("The last day is before the appointment starts. Choose a later date.") && c->event_count() == 0);
      c->until_box().set_date({2026, 4, 30});
      CHECK(c->add_event() && c->event_count() == 1);
      c->select_date({2026, 4, 29});
      CHECK(c->event_count() == 1);
      c->select_date({2026, 5, 6});
      CHECK(c->event_count() == 0);
      c->select_date({2026, 4, 30});
      CHECK(c->event_count() == 0);   // (Wednesdays)
    }
  }
  CHECK(a.live == 0);
}

// Holidays that move, and changes to a single occurrence of a repeating appointment, made with the form.
static void test_calendar_floating_and_occurrences() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    g_calendar_now = {2026, 3, 13, 22, 0};
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_clock_source(&calendar_clock, nullptr);
    d.set_file_system(&fs);
    desktop::Calendar* c = d.open_calendar();
    auto* h = static_cast<gui::TabFrame*>(c->host());
    put(h, {20, 20, 700, 560});
    d.window().layout();
    String text(a);

    // The 4th Thursday of November every year; the last Monday of May; a day that is not the last Monday is refused.
    c->select_date({2026, 11, 26});
    c->title_box().set_text("Thanksgiving");
    c->all_day_box().set_checked(true);
    c->repeat_box().set_selected_index(4);   // Yearly
    CHECK(c->by_box().enabled());
    c->by_box().set_selected_index(1);       // The weekday
    CHECK(c->add_event());
    c->select_date({2027, 11, 25});
    CHECK(c->event_count() == 1);
    c->select_date({2027, 11, 26});
    CHECK(c->event_count() == 0);
    c->select_date({2026, 5, 18});
    c->title_box().set_text("Memorial Day");
    c->by_box().set_selected_index(2);       // The last weekday
    CHECK(!c->add_event() && c->status().equals("That day is not the last of its weekday in the month. Choose another day.") && c->event_count() == 0);
    c->select_date({2026, 5, 25});
    CHECK(c->add_event());
    c->select_date({2028, 5, 29});
    CHECK(c->event_count() == 1);
    CHECK(d.calendar_store().count() == 2);

    // A weekly class; one Tuesday is moved to Wednesday evening.
    c->all_day_box().set_checked(false);
    c->by_box().set_selected_index(0);
    c->repeat_box().set_selected_index(2);   // Weekly
    c->select_date({2026, 10, 27});
    c->title_box().set_text("Class");
    c->hour_box().set_value(18);
    c->minute_box().set_value(0);
    CHECK(c->add_event() && c->event_count() == 1);
    c->select_date({2026, 11, 3});
    CHECK(c->event_count() == 1);
    c->select_event(0);
    CHECK(c->scope_box().enabled() && c->scope_box().selected_index() == desktop::Calendar::kAllOccurrences && !c->date_box().enabled() && !c->reset_button().enabled());
    c->scope_box().set_selected_index(desktop::Calendar::kThisOccurrence);
    CHECK(c->date_box().enabled() && !c->repeat_box().enabled() && !c->remind_box().enabled());
    c->title_box().set_text("Class (moved)");
    c->date_box().set_date({2026, 11, 4});
    c->hour_box().set_value(19);
    CHECK(c->update_event() && c->selected_date() == gui::Date({2026, 11, 4}) && c->event_count() == 1 && d.calendar_store().exception_count() == 1);
    CHECK(c->list().item_text(0, 0, &text) && text.view().equals("19:00"));
    CHECK(c->list().item_text(0, 1, &text) && text.view().equals("Class (moved)"));
    CHECK(c->list().item_text(0, 2, &text) && text.view().equals("Changed"));
    c->select_date({2026, 11, 3});
    CHECK(c->event_count() == 0);
    c->select_date({2026, 11, 10});
    CHECK(c->event_count() == 1);
    c->select_event(0);
    CHECK(c->title_box().text().equals("Class"));

    // The moved one is given back to the series.
    c->select_date({2026, 11, 4});
    c->select_event(0);
    CHECK(c->reset_button().enabled() && c->scope_box().selected_index() == desktop::Calendar::kThisOccurrence);
    CHECK(c->reset_event() && c->selected_date() == gui::Date({2026, 11, 3}) && c->event_count() == 1 && d.calendar_store().exception_count() == 0);

    // One Tuesday is left out; the series goes on.
    c->select_date({2026, 11, 10});
    c->select_event(0);
    c->scope_box().set_selected_index(desktop::Calendar::kThisOccurrence);
    CHECK(c->delete_event() && c->event_count() == 0 && d.calendar_store().exception_count() == 1);
    c->select_date({2026, 11, 17});
    CHECK(c->event_count() == 1);

    // Save for all occurrences keeps the changed ones, and moves the time of the rest.
    c->select_event(0);
    c->hour_box().set_value(17);
    CHECK(c->update_event() && c->status().equals("Saved all occurrences."));
    CHECK(c->list().item_text(0, 0, &text) && text.view().equals("17:00") && d.calendar_store().exception_count() == 1);
    c->select_event(0);
    CHECK(c->delete_event() && c->event_count() == 0);   // (all occurrences)
    c->select_date({2026, 11, 24});
    CHECK(c->event_count() == 0 && d.calendar_store().count() == 2);
  }
  CHECK(a.live == 0);
}

// The file explorer's Copy, Paste and Select All, and the properties window with the format-specific rows.
static void put_bytes(filesystem::IFileSystem& fs, const char* path, ConstByteView bytes) {
  UniquePointer<filesystem::IFile> file;
  uint64_t written = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
  CHECK(file->write(0, bytes, &written) == filesystem::Status::Ok && written == bytes.size());
}

static void test_explorer_copy_paste_properties() {
  TestAllocator a;
  {
    kernel::Clipboard cb(a);
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/w") == filesystem::Status::Ok && fs.create_directory("/w/docs") == filesystem::Status::Ok);
    make_file(fs, "/w/a.txt", "abc");
    make_file(fs, "/w/docs/n.txt", "note");
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::FileExplorer ex(a);
    ex.set_file_system(&fs);
    CHECK(ex.open_folder("/w"));
    CHECK(mgr.add_window(&ex));
    w.layout();
    String got(a);
    auto exists = [&](const char* path) {
      filesystem::DirectoryEntry e;
      return fs.stat(path, &e) == filesystem::Status::Ok;
    };
    auto select = [&](const char* name) {
      for (uint32_t i = 0; i < ex.view().item_count(); ++i) {
        String n(a);
        ex.view().item_text(i, 0, &n);
        if (n.view().equals(name)) ex.view().select_item(static_cast<int32_t>(i));
      }
    };

    // Copy a file, paste it into a folder, and again: the name is taken, so it becomes "Copy of ...".
    select("a.txt");
    CHECK(ex.copy_selected() && cb.get_text(&got) && got.view().equals("/w/a.txt"));
    CHECK(ex.open_folder("/w/docs") && ex.paste() && exists("/w/docs/a.txt"));
    CHECK(ex.paste() && exists("/w/docs/Copy of a.txt") && ex.paste() && exists("/w/docs/Copy 2 of a.txt"));
    CHECK(exists("/w/a.txt"));   // (copied, not moved)

    // A folder is pasted with what is in it; it cannot go into itself; the list of drives takes nothing.
    CHECK(ex.open_folder("/w"));
    select("docs");
    CHECK(ex.copy_selected() && ex.paste() && exists("/w/Copy of docs/n.txt") && exists("/w/Copy of docs/a.txt"));
    CHECK(ex.open_folder("/w/docs") && !ex.paste());
    CHECK(!exists("/w/docs/docs"));
    CHECK(ex.open_folder("/") && !ex.paste());   // (the list of drives takes nothing)

    // Select All selects every item; Copy then puts all the paths on the clipboard, one per line.
    CHECK(ex.open_folder("/w"));
    ex.select_all();
    CHECK(ex.view().selection_count() == ex.view().item_count() && ex.view().item_count() == 3 && ex.status_label().text().find("3 selected") != StringView::npos);
    CHECK(ex.copy_selected() && cb.get_text(&got) && got.view().find("/w/a.txt") != StringView::npos && got.view().find("/w/docs") != StringView::npos && got.view().find('\n') != StringView::npos);
    ex.view().select_item(0);
    CHECK(ex.view().selection_count() == 1);
    w.set_focus(&ex.view());
    press(w, key::kA, modifier::kLeftControl);   // Ctrl+A in the list
    CHECK(ex.view().selection_count() == 3);

    // The context menu on empty space offers the folder's commands (Paste, Select All, Properties); on an item, the item's (Open, Copy, Properties).
    ContextMenu& menu = ex.list_menu();
    auto enabled = [&](const char* item) { return menu.find_item(item) && menu.find_item(item)->enabled(); };
    ex.view().select_item(-1);
    const Point o = ex.view().window_origin();
    right_click(w, o.x + 300, o.y + 150);
    CHECK(menu.find_item("Paste") && menu.find_item("Select All") && menu.find_item("Properties") && !menu.find_item("Copy") && !menu.find_item("Open"));
    CHECK(enabled("Paste") && enabled("Select All") && enabled("Properties"));
    w.close_popup();
    {
      Rect2D first;
      CHECK(ex.view().item_rect(0, &first));
      right_click(w, o.x + first.x + 30, o.y + first.y + 5);
      CHECK(enabled("Copy") && enabled("Open") && enabled("Properties") && !menu.find_item("Paste"));
      w.close_popup();
      ex.view().select_item(-1);
    }
    Counter shown;
    ex.on_properties(shown.handler());
    CHECK(choose_context(w, menu, o.x + 300, o.y + 150, "Properties") && shown.count == 1 && ex.properties_path().equals("/w"));
    ex.view().select_item(0);
    Rect2D row;
    CHECK(ex.view().item_rect(0, &row));
    CHECK(choose_context(w, menu, o.x + row.x + 30, o.y + row.y + 5, "Properties") && shown.count == 2 && ex.properties_path().size() > 1);
    CHECK(choose_context(w, menu, o.x + 300, o.y + 150, "Select All") && ex.view().selection_count() == 3);
    CHECK(choose_context(w, menu, o.x + 300, o.y + 150, "Paste") && exists("/w/Copy of a.txt"));
  }
  {
    // The properties window: size, permissions, and what the format says.
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/pics") == filesystem::Status::Ok);
    make_file(fs, "/pics/t.txt", "hello");
    media::Image image(a);
    CHECK(image.create(3, 2));
    ByteBuffer png(a);
    CHECK(media::encode_png(image, 6, &png));
    put_bytes(fs, "/pics/p.png", png.view());
    ByteBuffer wav(a);   // one second of silence: 8000 Hz, mono, 16 bits
    const uint32_t data_bytes = 16000;
    wav.put_tag("RIFF");
    wav.put32(36 + data_bytes);
    wav.put_tag("WAVE");
    wav.put_tag("fmt ");
    wav.put32(16);
    wav.put16(1);
    wav.put16(1);
    wav.put32(8000);
    wav.put32(16000);
    wav.put16(2);
    wav.put16(16);
    wav.put_tag("data");
    wav.put32(data_bytes);
    wav.put_zeros(data_bytes);
    put_bytes(fs, "/pics/s.wav", wav.view());

    desktop::FileProperties props(a);
    props.set_file_system(&fs);
    CHECK(props.show("/pics/t.txt"));
    CHECK(props.value_of("Name").equals("t.txt") && props.value_of("Location").equals("/pics") && props.value_of("Type").equals("Text Document"));
    CHECK(props.value_of("Size").equals("5 bytes") && props.value_of("Permissions").equals("Read and write") && props.value_of("Dimensions").empty());
    CHECK(props.title().equals("t.txt Properties") && props.grid().row_count() == props.row_count());
    CHECK(props.show("/pics/p.png") && props.value_of("Format").equals("PNG") && props.value_of("Dimensions").equals("3 x 2 pixels"));
    CHECK(props.show("/pics/s.wav") && props.value_of("Format").equals(media::audio_format_name(media::AudioFileFormat::Wav)) && props.value_of("Length").equals("0:01.000") &&
          props.value_of("Sample rate").equals("8000 Hz") && props.value_of("Channels").equals("mono"));
    CHECK(props.show("/pics") && props.value_of("Type").equals("Folder") && props.value_of("Contents").equals("3 files") && !props.value_of("Size").empty());
    CHECK(props.show("/") && props.value_of("Type").equals("Folder"));
    CHECK(!props.show("/missing") && props.value_of("Status").size() > 0);
    // Truncated and bit-flipped files do not crash it.
    for (uint64_t cut : {uint64_t{0}, uint64_t{8}, png.size() / 2, png.size() - 1}) {
      put_bytes(fs, "/pics/c.png", png.view().first(cut));
      CHECK(props.show("/pics/c.png"));
    }
    for (uint64_t at = 0; at < png.size() && at < 64; ++at) {
      ByteBuffer flipped(a);
      flipped.append(png.view());
      flipped.writable_view()[at] ^= 0x40;
      put_bytes(fs, "/pics/f.png", flipped.view());
      CHECK(props.show("/pics/f.png"));
    }
    for (uint64_t cut : {uint64_t{12}, uint64_t{44}, uint64_t{300}}) {
      put_bytes(fs, "/pics/c.wav", wav.view().first(cut));
      CHECK(props.show("/pics/c.wav"));
    }
  }
  CHECK(a.live == 0);
}

// Spreadsheets are tabs like the other programs: "+" opens another, and they move between windows by dragging.
static void test_spreadsheet_tabs() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/data.csv", "1,2\r\n");
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    Window& w = d.window();
    gui::WindowManager& m = d.windows();

    desktop::Spreadsheet* s1 = d.open_spreadsheet();
    auto* h1 = static_cast<gui::TabFrame*>(s1->host());
    CHECK(s1 == &d.spreadsheet() && h1 && s1->embedded() && h1->tab_count() == 1 && d.spreadsheet_count() == 1 && s1->app_kind() == desktop::Desktop::kAppSheet);
    put(h1, {20, 20, 560, 380});
    w.layout();
    // The Start menu has it.
    bool in_menu = false;
    for (uint32_t i = 0; i < d.start_button().menu().item_count(); ++i) in_menu = in_menu || d.start_button().menu().item(i)->text.view().equals("Spreadsheet");
    CHECK(in_menu);

    // "+": another spreadsheet in a new tab (not some other program).
    const Rect2D plus = h1->new_tab_button_rect();
    const Point po = h1->window_origin();
    click(w, po.x + plus.x + 8, po.y + plus.y + 6);
    CHECK(h1->tab_count() == 2 && d.spreadsheet_count() == 2);
    auto* s2 = static_cast<desktop::Spreadsheet*>(h1->tab_at(1));
    CHECK(s2 != s1 && s2->app_kind() == desktop::Desktop::kAppSheet && h1->selected() == s2 && s2->visible() && !s1->visible());
    s2->sheet().set_text(0, 0, "second");
    // The cells of a tab are its own.
    CHECK(s1->sheet().text(0, 0).empty());

    // Dragging the second tab out of the window makes a window of its own, and the sheet keeps its contents and keeps working.
    Point tp = tab_point(h1, 1);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    w.mouse_move(tp.x + 100, tp.y + 300);
    CHECK(w.dragging());
    w.mouse_button(tp.x + 100, tp.y + 300, MouseButton::Left, false);
    CHECK(m.window_count() == 2 && h1->tab_count() == 1 && s2->host() && s2->host() != h1 && s2->sheet().text(0, 0).equals("second"));
    auto* h2 = static_cast<gui::TabFrame*>(s2->host());
    put(h2, {600, 20, 380, 380});
    w.layout();

    // And onto the strip of a window with another program in it: spreadsheets and text editors share windows.
    desktop::Notepad* editor = d.open_text_editor();
    auto* h3 = static_cast<gui::TabFrame*>(editor->host());
    put(h3, {20, 420, 500, 250});
    w.layout();
    tp = tab_point(h2, 0);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    const Point strip = tab_point(h3, 0, 4);
    w.mouse_move(strip.x + 30, strip.y);
    w.mouse_move(strip.x, strip.y);
    CHECK(w.dragging());
    w.mouse_button(strip.x, strip.y, MouseButton::Left, false);
    CHECK(h3->tab_count() == 2 && h3->tab_at(0) == s2 && h3->tab_at(1) == editor && s2->host() == h3 && s2->sheet().text(0, 0).equals("second"));
    // "+" now follows the program of the selected tab.
    const Rect2D plus3 = h3->new_tab_button_rect();
    const Point po3 = h3->window_origin();
    click(w, po3.x + plus3.x + 8, po3.y + plus3.y + 6);
    CHECK(h3->tab_count() == 3 && h3->selected() && h3->selected()->app_kind() == desktop::Desktop::kAppSheet);

    // Opening a .csv from an explorer (or the desktop) uses a spreadsheet: an empty one that is open, else a new one.
    CHECK(d.open_path("/data.csv"));
    CHECK(d.spreadsheet_count() == 3 || d.spreadsheet_count() == 4);
    bool found = false;
    for (uint32_t i = 0; i < h3->tab_count(); ++i) {
      auto* f = h3->tab_at(i);
      if (f->app_kind() == desktop::Desktop::kAppSheet && static_cast<desktop::Spreadsheet*>(f)->path().equals("/data.csv")) found = true;
    }
    if (s1->path().equals("/data.csv")) found = true;
    CHECK(found);
    CHECK(d.text_editor_count() == 1);   // (not opened as text)
    // Closing the extra spreadsheets frees them.
    d.step(1000000);
  }
  CHECK(a.live == 0);
}


// --- Database query application ------------------------------------------------------------------------------

// A database that answers a few statements, and a driver for it: enough to see what the window does with connections, answers and errors.
struct FakeDbConnection final : database::IConnection {
  explicit FakeDbConnection(TestAllocator& a, std::vector<std::string>* shared, int* open_count) : alloc(a), error(a), log(shared), sessions(open_count) { ++*sessions; }
  ~FakeDbConnection() { --*sessions; }
  TestAllocator& alloc;
  database::DbError error;
  bool open = true, transaction = false;
  std::vector<std::string>* log;
  int* sessions;
  const char* driver_name() const override { return "postgres"; }
  bool is_open() const override { return open; }
  StringView server_version() const override { return "fake-1.0"; }
  bool encrypted() const override { return false; }
  using IConnection::execute;
  database::DbStatus execute(StringView sql, ArrayView<const database::DbParam>, UniquePointer<database::IResultSet>* result) override {
    log->emplace_back(sql.data(), sql.size());
    if (result) result->reset();
    error.clear();
    if (sql.equals("SELECT id, name FROM t") || sql.equals("SELECT * FROM \"public\".\"orders\" LIMIT 200") || sql.equals("SELECT * FROM public.orders LIMIT 200")) {
      UniquePointer<database::TextResultSet> rs = UniquePointer<database::TextResultSet>::make(alloc, alloc);
      rs->add_column("id", database::DbType::Integer);
      rs->add_column("name", database::DbType::Text);
      rs->begin_row(); rs->add_cell("1"); rs->add_cell("alpha");
      rs->begin_row(); rs->add_cell("2"); rs->add_null();
      rs->begin_row(); rs->add_cell("3"); rs->add_cell("say \"hi\", ok");
      rs->set_command("SELECT 3", 3);
      if (result) *result = UniquePointer<database::IResultSet>(util::move(rs));
      return database::DbStatus::Ok;
    }
    if (sql.equals("die")) {
      open = false;
      error.set(database::DbStatus::ConnectionLost, "the server closed the connection");
      return database::DbStatus::ConnectionLost;
    }
    if (sql.equals("boom")) {
      error.set(database::DbStatus::Server, "syntax error at or near \"boom\"");
      error.sqlstate.assign("42601");
      return database::DbStatus::Server;
    }
    if (sql.equals("BEGIN")) transaction = true;
    if (sql.equals("COMMIT") || sql.equals("ROLLBACK")) transaction = false;
    UniquePointer<database::TextResultSet> rs = UniquePointer<database::TextResultSet>::make(alloc, alloc);
    rs->set_command("UPDATE 4", 4);
    if (result) *result = UniquePointer<database::IResultSet>(util::move(rs));
    return database::DbStatus::Ok;
  }
  database::DbStatus begin() override { return execute("BEGIN"); }
  database::DbStatus commit() override { return execute("COMMIT"); }
  database::DbStatus rollback() override { return execute("ROLLBACK"); }
  bool in_transaction() const override { return transaction; }
  database::DbStatus ping() override { return database::DbStatus::Ok; }
  const database::DbError& last_error() const override { return error; }
  void close() override { open = false; }

  database::DbCatalogShape catalog_shape() const override {
    static const database::DbObjectKind kObjects[] = {database::DbObjectKind::Table, database::DbObjectKind::Function};
    static const database::DbObjectKind kParts[] = {database::DbObjectKind::Column};
    database::DbCatalogShape shape;
    shape.schemas = true;
    shape.objects = ArrayView<const database::DbObjectKind>(kObjects, 2);
    shape.table_parts = ArrayView<const database::DbObjectKind>(kParts, 1);
    return shape;
  }
  database::DbStatus list_objects(database::DbObjectKind kind, const database::DbScope& scope, database::DbObjectList* out) override {
    out->clear();
    error.clear();
    auto put = [&](const char* name, const char* detail, bool system = false, bool primary = false) {
      database::DbObject o(alloc);
      o.kind = kind;
      o.name.assign(name);
      o.detail.assign(detail);
      o.system = system;
      o.primary_key = primary;
      o.nullable = !primary;
      out->push_back(util::move(o));
    };
    if (kind == database::DbObjectKind::Schema) {
      put("pg_catalog", "", true);
      put("public", "");
      put("secret", "");
    } else if (scope.schema.equals("secret")) {
      error.set(database::DbStatus::Server, "permission denied");
      return database::DbStatus::Server;
    } else if (kind == database::DbObjectKind::Table) {
      put("orders", "");
    } else if (kind == database::DbObjectKind::Column && scope.object.equals("orders")) {
      put("id", "integer", false, true);
      put("name", "text");
    }
    return database::DbStatus::Ok;
  }
  database::DbStatus object_definition(database::DbObjectKind, const database::DbScope& scope, String* out) override {
    out->assign("CREATE TABLE ");
    out->append(scope.object);
    return database::DbStatus::Ok;
  }
};

struct FakeDbDriver final : database::IDatabaseDriver {
  explicit FakeDbDriver(TestAllocator& a) : alloc(a) {}
  TestAllocator& alloc;
  std::string last_password, last_host, last_database, last_user;
  int connects = 0, sessions = 0;
  bool strict_and_windows = false;   // has these two as well
  database::LoginKind last_login = database::LoginKind::Database;
  database::TlsMode last_tls = database::TlsMode::Prefer;
  std::vector<std::string> log;
  FakeDbConnection* last = nullptr;
  const char* name() const override { return "postgres"; }
  const char* display_name() const override { return "PostgreSQL"; }
  database::DbLoginFields login_fields() const override {
    database::DbLoginFields f;
    f.usual_user = "postgres";
    f.windows_login = f.tls_strict = strict_and_windows;
    if (strict_and_windows) f.database_label = "Service";
    return f;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("postgres"); }
  uint16_t default_port() const override { return 5432; }
  database::DbStatus connect(const database::ConnectionOptions& o, database::IDatabaseTransport&, UniquePointer<database::IConnection>* c, database::DbError* e) override {
    last_password.assign(o.password.c_str());
    last_host.assign(o.host.c_str());
    last_database.assign(o.database.c_str());
    last_user.assign(o.user.c_str());
    last_login = o.login;
    last_tls = o.tls;
    if (last_host == "down.test") {
      e->set(database::DbStatus::ConnectFailed, "connection refused");
      return database::DbStatus::ConnectFailed;
    }
    if (last_password != "pw") {
      e->set(database::DbStatus::AuthFailed, "password authentication failed");
      e->sqlstate.assign("28P01");
      return database::DbStatus::AuthFailed;
    }
    ++connects;
    UniquePointer<FakeDbConnection> fresh = UniquePointer<FakeDbConnection>::make(alloc, alloc, &log, &sessions);
    last = fresh.get();
    *c = UniquePointer<database::IConnection>(util::move(fresh));
    return database::DbStatus::Ok;
  }
};

// A kind of database that is a file.
struct FakeFileDriver final : database::IDatabaseDriver {
  explicit FakeFileDriver(filesystem::IFileSystem& f) : fs(f) {}
  filesystem::IFileSystem& fs;
  int created = 0;
  const char* name() const override { return "sqlite"; }
  const char* display_name() const override { return "SQLite"; }
  database::DbLoginFields login_fields() const override {
    database::DbLoginFields f;
    f.file = true;
    f.host = f.login = f.user_required = f.tls = false;
    return f;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("sqlite"); }
  uint16_t default_port() const override { return 0; }
  bool needs_transport() const override { return false; }
  database::DbStatus connect(const database::ConnectionOptions&, database::IDatabaseTransport&, UniquePointer<database::IConnection>*, database::DbError* e) override {
    e->set(database::DbStatus::ConnectFailed, "not a database");
    return database::DbStatus::ConnectFailed;
  }
  database::DbStatus create_database(StringView path, database::DbError* e) override {
    UniquePointer<filesystem::IFile> f;
    if (fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) != filesystem::Status::Ok) {
      e->set(database::DbStatus::ConnectFailed, "no such folder");
      return database::DbStatus::ConnectFailed;
    }
    ++created;
    return database::DbStatus::Ok;
  }
};

struct NoTransport final : database::IDatabaseTransport {
  database::DbStatus open(const database::Endpoint&, const database::TlsProbe*, UniquePointer<stream::IStream>*, bool*, database::DbError*) override {
    return database::DbStatus::ConnectFailed;
  }
};

static uint32_t add_source(desktop::DatabaseSources& sources, TestAllocator& a, const char* name, const char* host, const char* user = "app") {
  desktop::DatabaseSource s(a);
  s.name.assign(name);
  s.driver.assign("postgres");
  s.host.assign(host);
  s.database.assign("shop");
  s.user.assign(user);
  return sources.save(s);
}

static void test_database_sources() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    database::local::LocalDatabase db(a, &fs, "/AppStore/System/system.db");
    db.open();
    database::local::SystemSettings settings(a, db);
    CHECK(settings.set_text("database-query", "url", "postgres://app@db.test:5433/shop"));
    uint32_t second = 0;
    {
      desktop::DatabaseSources s(a, &db);
      s.set_system_database("system://localhost/system");
      s.take_over(settings);   // what an older version remembered becomes a connection
      desktop::DatabaseSource one(a);
      CHECK(s.count() == 2 && s.at(0, &one) && one.system && one.id == desktop::DatabaseSources::kSystemId);
      CHECK(s.at(1, &one) && !one.system && one.name.view().equals("db.test/shop") && one.port == 5433 && one.user.view().equals("app"));
      String url(a);
      CHECK(!settings.get_text("database-query", "url", &url));
      second = add_source(s, a, "It's \"mine\"; DROP TABLE x", "two.test");
      CHECK(second && s.count() == 3);
      const uint64_t version = s.version();
      s.set_password(second, "hunter2");
      CHECK(s.has_password(second) && s.version() == version);
      database::ConnectionOptions o(a);
      CHECK(s.options(second, "other", &o) && o.password.view().equals("hunter2") && o.database.view().equals("other") && s.options(second, "", &o) && o.database.view().equals("shop"));
      CHECK(one.copy_from(one) && s.find(second, &one));
      one.name.assign("Renamed");
      CHECK(s.save(one) == second && s.version() != version && s.has_password(second));
      one.name.clear();
      CHECK(s.save(one) == 0);   // it has to be called something
      one.name.assign("x");
      one.id = 999;
      CHECK(s.save(one) == 0 && !s.remove(desktop::DatabaseSources::kSystemId) && !s.remove(999));
    }
    {
      desktop::DatabaseSources s(a, &db);   // after a restart: all but the password
      desktop::DatabaseSource one(a);
      CHECK(s.count() == 2 && s.find(second, &one) && one.name.view().equals("Renamed") && one.host.view().equals("two.test") && !s.has_password(second));
      CHECK(s.remove(second) && s.count() == 1);
    }
    database::local::LocalConnection c(a, db);
    UniquePointer<database::IResultSet> rows;
    CHECK(c.execute("SELECT * FROM database_connections", &rows) == database::DbStatus::Ok && rows->row_count() == 1);
    for (uint32_t i = 0; i < rows->column_count(); ++i) CHECK(!rows->text(0, i).contains("hunter2"));
    CHECK(c.execute("INSERT INTO database_connections (connection_id, name, driver, port, tls) VALUES (50, 'odd', 'postgres', -5, 77)") == database::DbStatus::Ok);
    desktop::DatabaseSources s(a, &db);
    desktop::DatabaseSource one(a);
    CHECK(s.count() == 2 && s.find(50, &one) && one.port == 0 && one.tls == database::TlsMode::Prefer && one.login == database::LoginKind::Database);
    one.tls = database::TlsMode::Strict;
    one.login = database::LoginKind::Windows;
    CHECK(s.save(one) == 50);
    desktop::DatabaseSources again(a, &db);
    database::ConnectionOptions o(a);
    CHECK(again.options(50, "", &o) && o.tls == database::TlsMode::Strict && o.login == database::LoginKind::Windows);
  }
  {   // the table of an earlier version, without the kind of login: its connections stay
    filesystem::RamFileSystem fs(a);
    database::local::LocalDatabase db(a, &fs, "/AppStore/System/system.db");
    db.open();
    database::local::LocalConnection c(a, db);
    CHECK(c.execute("CREATE TABLE database_connections (connection_id INTEGER PRIMARY KEY, name TEXT NOT NULL, driver TEXT NOT NULL, host TEXT, port INTEGER, database_name TEXT, user_name TEXT, tls INTEGER)") == database::DbStatus::Ok);
    CHECK(c.execute("INSERT INTO database_connections VALUES (3, 'old', 'postgres', 'db.test', 5433, 'shop', 'app', 2)") == database::DbStatus::Ok);
    for (int start = 0; start < 2; ++start) {
      desktop::DatabaseSources s(a, &db);
      desktop::DatabaseSource one(a);
      CHECK(s.count() == 1 + uint32_t(start) && s.find(3, &one) && one.name.view().equals("old") && one.port == 5433 && one.tls == database::TlsMode::Require && one.login == database::LoginKind::Database);
      if (start == 0) CHECK(add_source(s, a, "new", "two.test") == 4);
    }
  }
  CHECK(a.live == 0);
}

static void test_database_query() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/in.sql", "SELECT id, name FROM t");
    Screen screen(a, 1000, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {1000, 700});
    kernel::Clipboard clipboard(a);
    w.set_clipboard(&clipboard);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    gui::NoticeDialog notices(a);
    uint64_t clock = 0;
    NoTransport transport;
    database::DatabaseManager databases(a, &transport);
    FakeDbDriver driver(a);
    databases.add_driver(&driver);
    desktop::DatabaseSources sources(a, nullptr);
    desktop::DatabaseQuery q(a);
    q.set_notices(&notices);
    q.set_clock(&clock);
    CHECK(mgr.add_window(&q));
    w.layout();
    CHECK(q.query_count() == 1 && q.title().first(6).equals("Query ") && q.title().find(StringView(" - Database")) != StringView::npos && !q.active().connected());

    // Nothing to connect to: the commands are disabled, and running says why.
    CHECK(!q.menu_bar().find_item("Query", "Run Statement")->enabled() && !q.menu_bar().find_item("Connection", "New Connection...")->enabled() && !q.tool(0).enabled());
    q.editor().set_text("SELECT 1");
    CHECK(!q.run_script() && q.status_label().text().equals("Choose the connection to run this query on first."));
    q.editor().set_text("");
    q.editor().mark_saved();
    const uint32_t shop = add_source(sources, a, "Shop", "db.test"), down = add_source(sources, a, "Down", "down.test");
    q.set_databases(&databases);
    q.set_sources(&sources);
    q.set_file_system(&fs);
    CHECK(q.navigator().tree().child_count(-1) == 2 && q.connection_box().item_count() == 2 && q.active().source() == shop && q.connection_box().selected_index() == 0);

    // --- The tree: opening a connection asks for the password, connects and lists what is there.
    gui::TreeView& tree = q.navigator().tree();
    const int32_t shop_node = q.navigator().node_of_source(shop), down_node = q.navigator().node_of_source(down);
    tree.select(shop_node);
    CHECK(!q.navigator().source_connected(shop) && q.source_menu().find_item("Connect")->enabled());
    q.menu_bar().find_item("Connection", "Connect")->on_click(q);
    CHECK(q.password_dialog().showing() && driver.connects == 0);
    q.password_dialog().cancel_button().click();
    CHECK(!q.password_dialog().showing() && !tree.expanded(shop_node) && driver.sessions == 0);
    tree.set_expanded(shop_node, true);
    CHECK(q.password_dialog().showing());
    q.password_dialog().password_box().set_text("wrong");
    q.password_dialog().ok_button().click();
    CHECK(q.password_dialog().showing() && driver.connects == 0);   // (asked again)
    q.password_dialog().password_box().set_text("pw");
    q.password_dialog().ok_button().click();
    CHECK(!q.password_dialog().showing() && driver.connects == 1 && driver.last_database == "shop" && q.navigator().source_connected(shop));
    CHECK(tree.child_count(shop_node) == 2 && tree.node_text(tree.child_at(shop_node, 0)).equals("public") && tree.node_note(shop_node).equals("PostgreSQL fake-1.0"));
    const int32_t schema = tree.child_at(shop_node, 0);
    tree.set_expanded(schema, true);
    CHECK(tree.child_count(schema) == 2 && tree.node_text(tree.child_at(schema, 0)).equals("Tables"));
    const int32_t tables = tree.child_at(schema, 0);
    tree.set_expanded(tables, true);
    const int32_t orders = tree.child_at(tables, 0);
    CHECK(tree.child_count(tables) == 1 && tree.node_text(orders).equals("orders"));
    tree.set_expanded(orders, true);
    const int32_t columns = tree.child_at(orders, 0);
    tree.set_expanded(columns, true);
    CHECK(tree.child_count(columns) == 2 && tree.node_text(tree.child_at(columns, 0)).equals("id") && tree.node_note(tree.child_at(columns, 0)).equals("integer, not null") && tree.node_note(tree.child_at(columns, 1)).equals("text"));
    CHECK(driver.connects == 1);   // one session for the whole tree
    const int32_t functions = tree.child_at(schema, 1);
    tree.set_expanded(functions, true);
    CHECK(tree.child_count(functions) == 0 && !tree.has_children(functions));   // an empty folder has nothing to open

    // What the server refuses is said, and the branch closes so that it can be tried again.
    const int32_t secret = tree.child_at(shop_node, 1);
    tree.set_expanded(secret, true);
    tree.set_expanded(tree.child_at(secret, 0), true);
    CHECK(notices.showing() && notices.message().contains("permission denied") && !tree.expanded(tree.child_at(secret, 0)));
    notices.close();
    tree.set_expanded(down_node, true);
    CHECK(notices.showing() && notices.message().equals("\"Down\" could not be connected. Check the connection and try again. The answer was: connection refused") && !tree.expanded(down_node));
    notices.close();

    // Enter on a table shows its rows: the empty query is used for that. The definition opens another one.
    tree.select(orders);
    CHECK(q.object_menu().find_item("View Rows")->enabled());
    w.set_focus(&tree);
    press(w, key::kEnter);
    CHECK(q.query_count() == 1 && q.active().result_count() == 1 && q.active().shown_result() && q.active().shown_result()->grid().row_count() == 3 && !q.active().modified() && q.active().source() == shop);
    CHECK(driver.connects == 2 && driver.sessions == 2);   // the query has a session of its own
    q.navigator().view_definition();
    CHECK(q.query_count() == 2 && q.editor().text().equals("CREATE TABLE orders") && !q.active().modified() && !q.active().shown_result());
    q.menu_bar().find_item("Connection", "Copy Name")->on_click(q);
    String copied(a);
    CHECK(clipboard.get_text(&copied) && copied.view().equals("orders"));

    // System objects are shown on request.
    q.menu_bar().find_item("View", "System Objects")->on_click(q);
    CHECK(q.navigator().show_system() && tree.child_count(shop_node) == 3 && tree.node_text(tree.child_at(shop_node, 0)).equals("pg_catalog"));
    q.menu_bar().find_item("View", "Connections")->on_click(q);
    CHECK(!q.navigator().visible());
    q.menu_bar().find_item("View", "Connections")->on_click(q);
    CHECK(q.navigator().visible());

    // --- Running. The statement at the caret with Ctrl+Enter, everything with F5.
    tree.select(shop_node);
    CHECK(q.new_document() && q.query_count() == 3 && q.active().source() == shop && q.editor().text().empty() && w.focus() == &q.editor());
    q.editor().set_text("SELECT id, name FROM t;\nUPDATE t SET x = 1;\n");
    q.editor().set_caret(30);
    driver.log.clear();
    press(w, key::kEnter, modifier::kLeftControl);
    CHECK(driver.log.size() == 1 && driver.log[0] == "UPDATE t SET x = 1" && !q.active().shown_result() && q.active().connected());
    driver.log.clear();
    press(w, key::kF1 + 4);
    CHECK(driver.log.size() == 2 && driver.log[0] == "SELECT id, name FROM t" && q.active().result_count() == 1 && q.active().shown_result());
    press(w, key::kA + 17, modifier::kLeftControl);   // Ctrl+R
    CHECK(driver.log.size() == 4);
    q.editor().set_caret(0);
    q.editor().set_caret(22, true);
    driver.log.clear();
    CHECK(q.run_statement() && driver.log.size() == 1 && driver.log[0] == "SELECT id, name FROM t");   // the selection runs alone
    CHECK(q.info_label().text().contains("3") && q.active().log().text().contains("> SELECT id, name FROM t"));
    CHECK(q.copy_results() && clipboard.get_text(&copied) && copied.view().equals("id\tname\n1\talpha\n2\t\n3\tsay \"hi\", ok\n"));
    q.editor().set_text("  \n ");
    CHECK(!q.run_script() && q.status_label().text().equals("There is no statement to run. Type one first."));

    // Two tables give two tabs. An error stops the script; it is in the messages, what came before stays, and the session goes on.
    q.editor().set_text("SELECT id, name FROM t; SELECT id, name FROM t; boom; UPDATE x");
    driver.log.clear();
    CHECK(q.run_script() && driver.log.size() == 3 && q.active().result_count() == 2 && q.active().connected() && !q.active().running());
    CHECK(!q.editor().has_selection() && q.editor().caret() == 48);   // (at the statement at fault)
    CHECK(q.active().log().text().contains("syntax error at or near \"boom\" (42601)") && !q.active().shown_result() && !notices.showing());   // (the messages are in front)

    // Transactions.
    q.editor().set_text("BEGIN");
    CHECK(q.run_script() && q.active().in_transaction() && q.menu_bar().find_item("Query", "Commit")->enabled());
    q.menu_bar().find_item("Query", "Roll Back")->on_click(q);
    CHECK(!q.active().in_transaction() && driver.log.back() == "ROLLBACK" && !q.menu_bar().find_item("Query", "Commit")->enabled());

    // A connection that dies: the next run makes a new one.
    const int before = driver.connects;
    q.editor().set_text("die");
    CHECK(q.run_script() && !q.active().connected());
    q.editor().set_text("SELECT id, name FROM t");
    CHECK(q.run_script() && q.active().connected() && driver.connects == before + 1);

    // --- Export and SQL files.
    CHECK(q.export_csv("out.csv"));
    UniquePointer<filesystem::IFile> f;
    CHECK(fs.open_file("/out.csv", filesystem::OpenMode::Read, &f) == filesystem::Status::Ok && f->size() == 38);
    char got[64] = {};
    uint64_t n = 0;
    CHECK(f->read(0, ByteView(reinterpret_cast<uint8_t*>(got), 38), &n) == filesystem::Status::Ok && !strcmp(got, "id,name\n1,alpha\n2,\n3,\"say \"\"hi\"\", ok\"\n"));
    f.reset();
    CHECK(q.status_label().text().equals("Exported the results to \"out.csv\"."));
    w.set_focus(&q.editor());
    type_char(w, ' ');   // typing marks the text as changed
    CHECK(q.active().modified() && q.any_modified() && q.tabs().page_title(2).first(1).equals("*"));
    CHECK(q.save_file("/q.sql") && q.active().path().equals("/q.sql") && q.title().equals("q.sql - Database") && !q.any_modified() && q.tabs().page_title(2).equals("q.sql"));
    CHECK(q.open_file("in.sql") && q.query_count() == 4 && q.editor().text().equals("SELECT id, name FROM t") && q.active().path().equals("/in.sql"));
    CHECK(q.open_file("/q.sql") && q.query_count() == 4 && q.active().path().equals("/q.sql"));   // (it is open: it comes to the front)
    String paths(a);
    CHECK(q.open_paths(&paths) && paths.view().equals("/q.sql\n/in.sql"));
    CHECK(desktop::DatabaseQuery::is_sql_name("/a/b.sql") && desktop::DatabaseQuery::is_sql_name("X.SQL") && !desktop::DatabaseQuery::is_sql_name("a.txt") && !desktop::DatabaseQuery::is_sql_name(".sql"));

    // Disconnecting the connection ends the sessions of the tree and of its queries.
    tree.select(shop_node);
    q.menu_bar().find_item("Connection", "Disconnect")->on_click(q);
    CHECK(driver.sessions == 0 && !q.active().connected() && !tree.expanded(shop_node) && !q.navigator().source_connected(shop));

    // --- Closing queries: Ctrl+W, unsaved changes are asked about, and there is always one left.
    w.set_focus(&q.editor());
    type_char(w, 'x');
    press(w, key::kA + 22, modifier::kLeftControl);
    CHECK(q.save_question().showing() && q.query_count() == 4);
    q.save_question().decline_button().click();   // Cancel
    CHECK(q.query_count() == 4 && q.active().modified());
    CHECK(!q.close_query());
    q.save_question().alternate_button().click();   // Don't Save
    CHECK(q.query_count() == 3 && q.query_of("/q.sql") < 0);
    while (q.query_count() > 1) CHECK(q.close_query());
    q.editor().set_text("last");
    q.editor().mark_saved();
    CHECK(q.close_query() && q.query_count() == 1 && q.editor().text().empty());

    // Closing the window asks for each query with changes in turn; Cancel keeps all of them.
    for (int i = 0; i < 3; ++i) {
      if (i) q.new_document();
      w.set_focus(&q.editor());
      type_char(w, static_cast<char>('a' + i));
    }
    CHECK(q.query_count() == 3);
    q.menu_bar().find_item("File", "Exit")->on_click(q);
    CHECK(q.save_question().showing() && q.manager());
    q.save_question().alternate_button().click();
    CHECK(q.save_question().showing() && q.manager());
    q.save_question().decline_button().click();
    CHECK(!q.save_question().showing() && q.manager() && q.query_count() == 3 && q.query(0).modified() && q.query(1).modified() && q.query(2).modified());
    q.menu_bar().find_item("File", "Exit")->on_click(q);
    for (int i = 0; i < 3; ++i) {
      CHECK(q.save_question().showing() && q.manager());
      q.save_question().alternate_button().click();
    }
    CHECK(!q.manager() && q.query_count() == 1 && q.editor().text().empty() && !q.any_modified() && driver.sessions == 0 && q.idle());
    w.set_clipboard(nullptr);
  }
  CHECK(a.live == 0);
}

static void test_database_connection_dialog() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 1000, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {1000, 700});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoTransport transport;
    database::DatabaseManager databases(a, &transport);
    FakeDbDriver postgres(a);
    FakeFileDriver sqlite(fs);
    databases.add_driver(&postgres);
    databases.add_driver(&sqlite);
    desktop::DatabaseSources sources(a, nullptr);
    desktop::DatabaseQuery q(a);
    q.set_databases(&databases);
    q.set_sources(&sources);
    q.set_file_system(&fs);
    CHECK(mgr.add_window(&q));
    w.layout();
    q.tool(0).click();   // New Connection
    desktop::DatabaseConnectionDialog& d = q.connection_dialog();
    CHECK(d.showing() && d.type_box().item_count() == 2 && d.host_box().enabled() && !d.browse_button().enabled() && d.user_box().text().equals("postgres"));
    d.ok_button().click();
    CHECK(d.showing() && d.message().equals("Type the name or the address of the server.") && w.focus() == &d.host_box() && sources.count() == 0);
    d.host_box().set_text("db.test");
    d.port_box().set_text("99999");
    d.ok_button().click();
    CHECK(d.showing() && w.focus() == &d.port_box());
    d.port_box().set_text("");
    d.password_box().set_text("no");
    d.test_button().click();
    CHECK(d.message().contains("password authentication failed") && d.test_button().enabled());
    d.password_box().set_text("pw");
    d.test_button().click();
    CHECK(d.message().equals("The connection works (version fake-1.0).") && postgres.sessions == 0 && sources.count() == 0);
    d.database_box().set_text("shop");
    w.set_focus(&d.database_box());
    press(w, key::kEnter);   // OK
    desktop::DatabaseSource one(a);
    CHECK(!d.showing() && d.accepted() && sources.count() == 1 && sources.at(0, &one) && one.name.view().equals("db.test/shop") && sources.has_password(one.id));
    CHECK(q.navigator().source_connected(one.id) && q.navigator().selected() && q.navigator().selected()->source == one.id);   // (a new connection is opened right away)
    CHECK(q.active().source() == one.id);

    // Editing keeps the password that was typed before, and Cancel changes nothing.
    q.menu_bar().find_item("Connection", "Edit Connection...")->on_click(q);
    CHECK(d.showing() && d.host_box().text().equals("db.test") && d.password_box().text().empty() && d.database_box().text().equals("shop"));
    d.name_box().set_text("Other");
    d.cancel_button().click();
    CHECK(!d.showing() && sources.at(0, &one) && one.name.view().equals("db.test/shop"));
    q.menu_bar().find_item("Connection", "Edit Connection...")->on_click(q);
    d.name_box().set_text("Shop");
    d.ok_button().click();
    CHECK(sources.at(0, &one) && one.name.view().equals("Shop") && sources.has_password(one.id) && q.navigator().tree().node_text(q.navigator().node_of_source(one.id)).equals("Shop") && postgres.sessions == 0);

    // A kind of server with strict encryption and Windows accounts: both can be chosen, are used and saved, and go with the kind.
    CHECK(!d.login_box().enabled() && d.encryption_box().item_count() == 4);
    postgres.strict_and_windows = true;
    q.tool(0).click();
    CHECK(d.login_box().enabled() && d.login_box().selected_index() == 0 && d.encryption_box().item_count() == 5 && d.user_box().text().equals("postgres"));
    d.login_box().set_selected_index(1);
    CHECK(d.user_box().text().empty() && d.message().contains("DOMAIN\\name"));
    d.login_box().set_selected_index(0);
    CHECK(d.user_box().text().equals("postgres") && d.message().empty());
    d.login_box().set_selected_index(1);
    d.encryption_box().set_selected_index(4);
    d.host_box().set_text("win.test");
    d.user_box().set_text("CORP\\alice");
    d.password_box().set_text("pw");
    d.test_button().click();
    CHECK(postgres.last_login == database::LoginKind::Windows && postgres.last_tls == database::TlsMode::Strict && postgres.last_user == "CORP\\alice");
    d.ok_button().click();
    CHECK(sources.count() == 2 && sources.at(1, &one) && one.login == database::LoginKind::Windows && one.tls == database::TlsMode::Strict);
    q.navigator().tree().select(q.navigator().node_of_source(one.id));
    q.menu_bar().find_item("Connection", "Edit Connection...")->on_click(q);
    CHECK(d.login_box().selected_index() == 1 && d.encryption_box().selected_index() == 4 && d.user_box().text().equals("CORP\\alice"));
    d.type_box().set_selected_index(1);
    CHECK(!d.login_box().enabled() && d.login_box().selected_index() == 0 && d.encryption_box().item_count() == 4 && d.encryption_box().selected_index() == 1);
    d.cancel_button().click();
    q.menu_bar().find_item("Connection", "Delete Connection...")->on_click(q);
    q.delete_question().accept_button().click();
    CHECK(sources.count() == 1);
    postgres.strict_and_windows = false;

    // A database file: no host and no user; one that does not exist can be made.
    q.tool(0).click();
    d.type_box().set_selected_index(1);
    CHECK(!d.host_box().enabled() && !d.user_box().enabled() && !d.password_box().enabled() && !d.encryption_box().enabled() && d.browse_button().enabled());
    d.database_box().set_text("/new.db");
    d.ok_button().click();
    CHECK(d.create_question().showing() && d.showing());
    d.create_question().decline_button().click();
    CHECK(d.showing() && sqlite.created == 0);
    d.ok_button().click();
    d.create_question().accept_button().click();
    CHECK(!d.showing() && sqlite.created == 1 && sources.count() == 2 && sources.at(1, &one) && one.name.view().equals("new.db") && one.database.view().equals("/new.db") && one.user.empty());

    // Deleting asks first.
    q.navigator().tree().select(q.navigator().node_of_source(one.id));
    q.menu_bar().find_item("Connection", "Delete Connection...")->on_click(q);
    CHECK(q.delete_question().showing() && sources.count() == 2);
    q.delete_question().decline_button().click();
    CHECK(sources.count() == 2);
    q.menu_bar().find_item("Connection", "Delete Connection...")->on_click(q);
    q.delete_question().accept_button().click();
    CHECK(sources.count() == 1 && q.navigator().tree().child_count(-1) == 1 && q.connection_box().item_count() == 1);
    mgr.remove_window(&q);
  }
  CHECK(a.live == 0);
}

// The window works with the system's own database like with any other, and remembers which connection was used last.
static void test_database_query_system() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    database::local::LocalDatabase system_db(a, &fs, "/AppStore/System/system.db");
    system_db.open();
    database::local::SystemSettings settings(a, system_db);
    database::local::LocalDriver driver(a);
    driver.add_database("system", &system_db);
    database::DatabaseManager databases(a);   // no network
    databases.add_driver(&driver);
    desktop::DatabaseSources sources(a, &system_db);
    sources.set_system_database("system://localhost/system");
    Screen screen(a, 1000, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {1000, 700});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    gui::NoticeDialog notices(a);
    uint64_t clock = 0;
    desktop::DatabaseQuery q(a);
    q.set_notices(&notices);
    q.set_clock(&clock);
    q.set_databases(&databases);
    q.set_sources(&sources);
    q.set_settings(&settings);
    CHECK(mgr.add_window(&q));
    w.layout();
    CHECK(q.active().source() == desktop::DatabaseSources::kSystemId && !q.menu_bar().find_item("Connection", "Delete Connection...")->enabled());
    q.editor().set_text("CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT);\nINSERT INTO notes VALUES (1, 'kept; or not');\nSELECT * FROM notes;");
    CHECK(q.run_script() && q.active().shown_result() && q.active().shown_result()->grid().row_count() == 1 && q.info_label().text().contains("1"));
    CHECK(settings.get_int("database-query", "connection", 0) == desktop::DatabaseSources::kSystemId);
    q.editor().set_text("SELECT nope FROM notes");
    CHECK(q.run_script() && q.active().log().text().contains("42703"));
    q.navigator().connect_source();
    gui::TreeView& tree = q.navigator().tree();
    const int32_t top = tree.child_at(-1, 0);
    bool found = false;
    CHECK(tree.child_count(top) > 0);
    tree.set_expanded(tree.child_at(top, 0), true);
    for (uint32_t i = 0; i < tree.child_count(tree.child_at(top, 0)); ++i) found |= tree.node_text(tree.child_at(tree.child_at(top, 0), i)).equals("notes");
    CHECK(found);
    q.split().set_position(300);
    mgr.remove_window(&q);
  }
  CHECK(a.live == 0);
}

// The windows that were open when the system shut down come back: same places and states, same tabs, same files - and a file that is gone just
// leaves its tab empty.
static void test_session_restore() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/a.txt", "alpha");
    make_file(fs, "/b.txt", "beta");
    make_file(fs, "/gone.txt", "soon gone");
    make_file(fs, "/q.sql", "SELECT 1");
    make_file(fs, "/r.sql", "SELECT 2");
    CHECK(fs.create_directory("/docs") == filesystem::Status::Ok);
    filesystem::RamFileSystem system_files(a);
    database::local::LocalDatabase system_db(a, &system_files, "/AppStore/System/system.db");
    system_db.open();
    database::local::SystemSettings settings(a, system_db);
    auto same = [](const Rect2D& x, const Rect2D& y) { return x.x == y.x && x.y == y.y && x.width == y.width && x.height == y.height; };
    const Rect2D notes_at{40, 50, 420, 300}, files_at{300, 100, 400, 350}, query_at{60, 60, 380, 280}, term_at{120, 120, 360, 240}, manager_at{10, 10, 500, 400};
    {
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      d.set_settings(&settings);
      CHECK(d.restore_session() == 0 && d.save_session() == 0);   // nothing is open, nothing was saved
      desktop::Notepad* n1 = d.open_text_editor();
      CHECK(n1->open_file("/a.txt"));
      gui::TabFrame* notes = static_cast<gui::TabFrame*>(n1->host());
      desktop::Notepad* n2 = d.open_text_editor(notes);
      CHECK(n2->open_file("/gone.txt"));
      desktop::Notepad* n3 = d.open_text_editor(notes);
      CHECK(n3->open_file("/b.txt"));
      notes->select_tab(n2);
      notes->set_bounds(notes_at);
      desktop::FileExplorer* ex = d.open_explorer();
      CHECK(ex->open_folder("/docs"));
      ex->host()->set_bounds(files_at);
      desktop::DatabaseQuery* q = d.open_database_query();
      CHECK(q->open_file("/r.sql") && q->open_file("/q.sql") && q->query_count() == 2);
      q->host()->set_bounds(query_at);
      q->host()->maximize();
      desktop::Terminal* t = d.open_terminal();
      t->host()->set_bounds(term_at);
      t->host()->minimize();
      d.open_computer_manager();
      d.computer_manager().set_bounds(manager_at);
      d.open_about();   // not a program window: it is not kept
      ex->activate();
      CHECK(d.save_session() == 5);
    }
    CHECK(fs.remove("/gone.txt") == filesystem::Status::Ok);
    {
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      d.set_settings(&settings);
      CHECK(d.restore_session() == 5);
      CHECK(d.windows().window_count() == 5 && d.text_editor_count() == 3 && d.explorer_count() == 1 && d.database_query_count() == 1 && d.terminal_count() == 1);
      CHECK(d.notepad().path().equals("/a.txt") && d.notepad().editor().text().equals("alpha"));
      gui::TabFrame* notes = static_cast<gui::TabFrame*>(d.notepad().host());
      CHECK(notes && notes->tab_count() == 3 && same(notes->bounds(), notes_at) && notes->index_of(notes->selected()) == 1);
      desktop::Notepad* gone = static_cast<desktop::Notepad*>(notes->tab_at(1));
      desktop::Notepad* b = static_cast<desktop::Notepad*>(notes->tab_at(2));
      CHECK(gone->path().empty() && gone->editor().text().empty() && b->path().equals("/b.txt") && b->editor().text().equals("beta"));
      CHECK(d.explorer().path().equals("/docs") && same(d.explorer().host()->bounds(), files_at));
      CHECK(d.database_query().active().path().equals("/q.sql") && d.database_query().query_count() == 2 && d.database_query().query_of("/r.sql") == 1 && d.database_query().host()->state() == gui::Frame::State::Maximized && same(d.database_query().host()->normal_bounds(), query_at));
      CHECK(d.terminal().host()->state() == gui::Frame::State::Minimized && same(d.terminal().host()->normal_bounds(), term_at));
      CHECK(same(d.computer_manager().bounds(), manager_at) && d.computer_manager().manager());
      CHECK(d.windows().stacking_index(d.explorer().host()) == d.windows().window_count() - 1);   // the one that was in front is in front
      CHECK(!d.notice_dialog().showing());
      // Closing everything and shutting down again keeps an empty session; the setting turns the restoring off.
      CHECK(d.save_session() == 5);
    }
    {
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_file_system(&fs);
      CHECK(settings.set_bool("desktop", "restore_session", false));
      d.set_settings(&settings);
      CHECK(d.restore_session() == 0 && d.windows().window_count() == 0);
      CHECK(settings.set_bool("desktop", "restore_session", true));
      CHECK(d.restore_session() == 5);
    }
    // A broken session (no file system, rows from a newer version) opens what it can and does not stop.
    {
      database::local::LocalConnection c(a, system_db);
      CHECK(c.execute("INSERT INTO session_windows VALUES (99, 'tabs', 0, 0, 5, 5, 'normal', 'normal', 'none', 7)") == database::DbStatus::Ok);
      CHECK(c.execute("INSERT INTO session_tabs VALUES (99, 0, 'nothing', NULL), (99, 1, 'editor', '/nowhere/x.txt')") == database::DbStatus::Ok);
      Screen screen(a, 800, 600);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_settings(&settings);   // (no file system at all)
      CHECK(d.restore_session() == 6 && d.text_editor_count() == 4);   // the five saved windows and the odd one (its tab of a kind nobody knows is skipped)
    }
  }
  CHECK(a.live == 0);
}

static void test_database_query_tabs() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/a.sql", "SELECT 1");
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    NoTransport transport;
    database::DatabaseManager databases(a, &transport);
    d.set_databases(&databases);
    Window& w = d.window();
    gui::WindowManager& m = d.windows();

    bool in_menu = false;
    for (uint32_t i = 0; i < d.start_button().menu().item_count(); ++i) in_menu = in_menu || d.start_button().menu().item(i)->text.view().equals("Database");
    CHECK(in_menu);

    desktop::DatabaseQuery* q1 = d.open_database_query();
    auto* h1 = static_cast<gui::TabFrame*>(q1->host());
    CHECK(q1 == &d.database_query() && h1 && q1->embedded() && h1->tab_count() == 1 && d.database_query_count() == 1 && q1->app_kind() == desktop::Desktop::kAppDatabase);
    put(h1, {20, 20, 600, 420});
    w.layout();

    // "+": another query tab, not another kind of program.
    const Rect2D plus = h1->new_tab_button_rect();
    const Point po = h1->window_origin();
    click(w, po.x + plus.x + 8, po.y + plus.y + 6);
    CHECK(h1->tab_count() == 2 && d.database_query_count() == 2);
    auto* q2 = static_cast<desktop::DatabaseQuery*>(h1->tab_at(1));
    CHECK(q2 != q1 && q2->app_kind() == desktop::Desktop::kAppDatabase && h1->selected() == q2 && q2->visible() && !q1->visible());
    q2->editor().set_text("SELECT 2");
    CHECK(q1->editor().text().empty());

    // Dragged out, it becomes a window of its own and keeps its text.
    Point tp = tab_point(h1, 1);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    w.mouse_move(tp.x + 100, tp.y + 300);
    CHECK(w.dragging());
    w.mouse_button(tp.x + 100, tp.y + 300, MouseButton::Left, false);
    CHECK(m.window_count() == 2 && h1->tab_count() == 1 && q2->host() && q2->host() != h1 && q2->editor().text().equals("SELECT 2"));

    // Dropped on the strip of a text editor's window it joins it.
    desktop::Notepad* editor = d.open_text_editor();
    auto* h3 = static_cast<gui::TabFrame*>(editor->host());
    put(h3, {20, 450, 500, 230});
    put(q2, {620, 20, 360, 400});
    w.layout();
    tp = tab_point(q2->host(), 0);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    const Point strip = tab_point(h3, 0, 4);
    w.mouse_move(strip.x + 30, strip.y);
    w.mouse_move(strip.x, strip.y);
    CHECK(w.dragging());
    w.mouse_button(strip.x, strip.y, MouseButton::Left, false);
    CHECK(h3->tab_count() == 2 && h3->tab_at(0) == q2 && q2->host() == h3 && q2->editor().text().equals("SELECT 2"));

    // A .sql file opens in the Database window that is open, in the empty query there is.
    CHECK(d.open_path("/a.sql"));
    bool found = q1->active().path().equals("/a.sql") && q1->editor().text().equals("SELECT 1");
    CHECK(found && d.text_editor_count() == 1 && d.database_query_count() == 2);
    CHECK(q2->open_file("/a.sql") && d.open_path("/a.sql") && q1->query_count() == 1);
    d.step(1000000);
  }
  CHECK(a.live == 0);
}

// --- Web browser -----------------------------------------------------------------------------------------------

// Hands out a few canned pages and remembers what was asked for.
struct FakeLoader final : browser::IPageLoader {
  std::vector<std::string> asked, posted;   // posted: "address [content type] body"
  bool post(StringView address, StringView content_type, StringView body, browser::PageResult* r) override {
    posted.push_back(std::string(address.data(), address.size()) + " [" + std::string(content_type.data(), content_type.size()) + "] " + std::string(body.data(), body.size()));
    r->status = 200;
    r->final_address.assign(address);
    r->content_type.assign("text/html");
    const char* html = "<html><head><title>Posted</title></head><body><p>thanks</p></body></html>";
    r->body.append(ConstByteView(reinterpret_cast<const uint8_t*>(html), strlen(html)));
    return true;
  }
  std::map<std::string, std::pair<std::string, std::string>> files;   // address -> (content type, body)
  bool fetch(StringView address, browser::PageResult* r) override {
    asked.emplace_back(address.data(), address.size());
    auto found = files.find(std::string(address.data(), address.size()));
    if (found != files.end()) {
      r->status = 200;
      r->final_address.assign(address);
      r->content_type.assign(found->second.first.c_str());
      r->body.append(ConstByteView(reinterpret_cast<const uint8_t*>(found->second.second.data()), found->second.second.size()));
      return true;
    }
    if (address.equals("http://down.test/")) {
      r->error.assign("connection refused");
      return false;
    }
    r->status = 200;
    r->final_address.assign(address);
    r->content_type.assign("text/html; charset=utf-8");
    const char* html = "<html><head><title>Plain</title></head><body><p>Page <a href=\"/next\">next</a></p></body></html>";
    if (address.equals("http://old.test/")) r->final_address.assign("http://new.test/");
    if (address.equals("http://one.test/next")) html = "<title>Two</title><h1>Two</h1>";
    if (address.equals("http://missing.test/")) {
      r->status = 404;
      html = "<p>gone</p>";
    }
    if (address.equals("http://js.test/")) {
      html = "<html><head><title>Plain</title><script src=\"/app.js\"></script></head><body><script>document.write('<p>written</p>'); console.log('hi', 1 + 1); "
             "document.title = 'Scripted: ' + location.href; undefinedFunction();</script><p>text</p></body></html>";
    }
    if (address.equals("http://dom.test/")) {
      html = "<html><head><title>Dom</title><style>#out{color:#ff0000} @media (max-width: 300px){.wide{display:none}}</style></head><body><p id=out>start</p>"
             "<a id=btn href=\"/skip\">go</a><span class=wide>wide</span><script>"
             "var mq = matchMedia('(prefers-color-scheme: dark)'); document.title = mq.matches ? 'dark' : 'light'; "
             "mq.addEventListener('change', function() { document.title = mq.matches ? 'dark' : 'light'; });"
             "document.getElementById('btn').addEventListener('click', function(e) { e.preventDefault(); document.getElementById('out').textContent = 'clicked'; });"
             "setTimeout(function() { document.getElementById('out').textContent += ' timer'; }, 50);</script></body></html>";
    }
    if (address.equals("http://late.test/"))   // (a picture's load event comes while the page is drawn; what it changes is drawn without a timer to wake it)
      html = "<title>Late</title><p id=out>waiting</p><script>setTimeout(function() { var i = new Image(); i.onload = function() { document.getElementById('out').textContent = 'loaded ' + i.width; };"
             "i.src = 'data:image/svg+xml,' + encodeURIComponent(\"<svg xmlns='http://www.w3.org/2000/svg' width='7' height='3'/>\"); }, 50);</script>";
    if (address.equals("http://scroll.test/")) html = "<title>Scroll</title><div style='height:3000px'></div><p>end</p>";
    if (address.equals("http://boxes.test/")) html = "<title>Boxes</title><style>body{margin:0}</style><div style='width:200px;height:200px;overflow:auto'><div style='height:900px'></div></div><div style='height:2000px'></div>";
    if (address.equals("http://frames.test/"))
      html = "<title>Frames</title><style>body{margin:0}</style><iframe style='border:0;display:block;width:200px;height:200px' srcdoc=\"<!doctype html><body style='margin:0'><a href=x.html>linked</a>"
             "<p id=p onclick='this.textContent = 1 + 1 + &quot; pressed&quot;'>press</p><input id=i style='display:block;width:100px'><div style='height:900px'></div><script>1</script>\"></iframe>"
             "<div style='height:2000px'></div>";
    if (address.equals("http://manual.test/")) html = "<title>Manual</title><script>history.scrollRestoration = 'manual'</script><div style='height:3000px'></div><p>end</p>";
    if (address.equals("http://frag.test/") || address.equals("http://frag.test/#t")) html = "<title>Frag</title><div style='height:2000px'></div><h1 id=t>target</h1><div style='height:2000px'></div>";
    if (address.equals("http://leave.test/"))
      html = "<title>Leave</title><script>addEventListener('beforeunload', function (e) { e.preventDefault() }); addEventListener('pagehide', function () { localStorage.setItem('hid', '1') }); "
             "addEventListener('unload', function () { localStorage.setItem('left', 'yes') })</script><p>stay</p>";
    if (address.equals("http://leave.test/after")) html = "<script>document.title = 'left=' + localStorage.getItem('left') + ' hid=' + localStorage.getItem('hid')</script>";
    if (address.equals("http://refresh.test/")) html = "<title>Refresh</title><meta http-equiv=refresh content=\"0; url=/next\"><p>wait</p>";
    if (address.equals("http://ref.test/")) html = "<title>Ref</title><a href=\"/to\">to</a><script>document.title = 'first=[' + document.referrer + ']'</script>";
    if (address.equals("http://ref.test/to")) html = "<script>document.title = 'ref=[' + document.referrer + ']'</script>";
    if (address.equals("http://ref.test/other")) html = "<script>document.title = 'other=[' + document.referrer + ']'</script>";
    if (address.equals("http://open.test/")) html = "<title>Opener</title><script>open('http://closer.test/', 'pop')</script>";
    if (address.equals("http://closer.test/")) html = "<title>Closer</title><p>bye</p>";
    if (address.equals("http://closer.test/now")) html = "<title>Closing</title><script>close()</script>";
    if (address.equals("http://localhost/clip"))
      html = "<title>Clip</title><button id=b>go</button><script>document.getElementById('b').onclick = function () { navigator.clipboard.write([new ClipboardItem({ 'text/plain': 'plain!', 'text/html': '<b>rich</b>' })])"
             ".then(function () { return navigator.clipboard.read() }).then(function (items) { document.title = items[0].types.join('+') }) }</script>";
    if (address.equals("http://localhost/img"))
      html = "<title>Img</title><button id=b>go</button><script>document.getElementById('b').onclick = function () { var blob; navigator.clipboard.read().then(function (items) { return items[0].getType('image/png') })"
             ".then(function (b) { blob = b; return navigator.clipboard.writeText('in between') }).then(function () { return navigator.clipboard.write([new ClipboardItem({ 'image/png': blob })]) })"
             ".then(function () { document.title = 'png ' + (blob.size > 20) }, function (e) { document.title = 'failed ' + e.name }) }</script>";
    if (address.equals("http://localhost/full"))
      html = "<title>Full</title><div id=d>content</div><button id=b>go</button><script>var d = document.getElementById('d');"
             "document.addEventListener('fullscreenchange', function () { document.title = 'fs ' + (document.fullscreenElement ? document.fullscreenElement.id : 'none') + ' ' + matchMedia('(display-mode: fullscreen)').matches });"
             "document.getElementById('b').onclick = function () { d.requestFullscreen() }; document.title = 'enabled ' + document.fullscreenEnabled</script>";
    if (address.equals("http://js.test/app.js")) {
      r->content_type.assign("application/javascript");
      html = "document.write('<p>from file</p>'); var answer = 6 * 7; document.write('<p>' + answer + '</p>');";
    }
    if (address.equals("http://data.test/")) {
      r->content_type.assign("image/png");
      html = "\x89PNG\r\n\x1a\n";
    }
    r->body.append(ConstByteView(reinterpret_cast<const uint8_t*>(html), strlen(html)));
    return true;
  }
};

// What the page shows is a display list now: the text it paints, where, and in what colour.
static const paint::Op* find_text_op(desktop::WebBrowser& b, const char* text) {
  const browser::PagePicture* picture = b.page().picture();
  for (uint64_t i = 0; picture && i < picture->list.count(); ++i) {
    const paint::Op& op = picture->list.op(i);
    if (op.kind == paint::OpKind::Text && picture->list.text(op).contains(text)) return &op;
  }
  return nullptr;
}
static bool run_contains(desktop::WebBrowser& b, const char* text) { return find_text_op(b, text) != nullptr; }
// The centre of the first text that contains `text`, in the coordinates of the window the browser is in (scrolled to the top).
static bool text_point(desktop::WebBrowser& b, const char* text, int32_t* x, int32_t* y) {
  const paint::Op* op = find_text_op(b, text);
  if (!op) return false;
  const Point o = b.page().window_origin();
  *x = o.x + op->rect.x + op->rect.width / 2;
  *y = o.y + op->rect.y + op->rect.height / 2 - b.page().scroll_y();
  return true;
}
// The rectangles of the pictures, videos and canvases of the page, in order.
static int object_rects(desktop::WebBrowser& b, paint::IRect* out, int max) {
  const browser::PagePicture* picture = b.page().picture();
  int n = 0;
  for (uint64_t i = 0; picture && i < picture->list.count() && n < max; ++i)
    if (picture->list.op(i).kind == paint::OpKind::Object) out[n++] = picture->list.op(i).rect;
  return n;
}

static void test_web_browser() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    CHECK(fs.create_directory("/docs") == filesystem::Status::Ok);
    make_file(fs, "/docs/index.html", "<title>Index</title><p>Local <a href=\"two.html\">two</a> <a href=\"/notes.txt\">notes</a></p>");
    make_file(fs, "/docs/two.html", "<title>Second</title><p>second page</p>");
    make_file(fs, "/notes.txt", "plain  text\nline two");
    make_file(fs, "/css.html", "<style>body{background:#000080;color:#ffff00} .box{background:#ff0000;display:block} .c{text-align:center}</style><body><p class=box>red block</p><p class=c>mid</p></body>");
    std::string many = "<title>Long</title>";
    for (int i = 0; i < 100; ++i) many += "<p>paragraph " + std::to_string(i) + "</p>";
    make_file(fs, "/long.html", many.c_str());
    make_file(fs, "/rtl.html", "<title>From the right</title><body dir=rtl style='margin:0'><div style='width:3000px;height:20px'>wide</div><div style='height:3000px'></div></body>");
    make_file(fs, "/wide.html", "<title>Wide</title><body style='margin:0'><div style='width:3000px;height:20px'>wide</div><div style='height:3000px'></div></body>");
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    kernel::Clipboard clipboard(a);
    w.set_clipboard(&clipboard);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::WebBrowser b(a);
    FakeLoader loader;
    CHECK(mgr.add_window(&b));
    b.set_file_system(&fs);
    b.set_page_loader(&loader);
    w.layout();

    // It starts on a welcome page, with nowhere to go back to.
    CHECK(b.title().equals("New Tab - Web Browser"));
    CHECK(b.address().empty() && !b.can_go_back() && !b.can_go_forward() && !b.back_button().enabled() && !b.forward_button().enabled());
    CHECK(b.page().picture() && b.page().picture()->height() > 80 && run_contains(b, "TheoryCraftOS Web Browser"));

    // Typing an address and pressing Enter opens it.
    w.set_focus(&b.address_box());
    b.address_box().set_text("one.test");
    press(w, key::kEnter);
    CHECK(loader.asked.size() == 1 && loader.asked[0] == "http://one.test/" && b.address().equals("http://one.test/") && !b.loading());
    CHECK(b.title().equals("Plain - Web Browser") && b.address_box().text().equals("http://one.test/") && b.status_label().text().equals("Done."));
    CHECK(run_contains(b, "Page ") && !b.can_go_back());

    // Moving over the link shows where it leads; a click follows it, and the way back opens.
    const Point origin = b.page().window_origin();
    int32_t link_x = 0, link_y = 0;
    CHECK(text_point(b, "next", &link_x, &link_y));
    w.mouse_move(link_x, link_y);
    CHECK(b.page().hovered_link().equals("/next") && b.status_label().text().equals("/next"));
    w.mouse_move(origin.x + 300, origin.y + 200);
    CHECK(b.page().hovered_link().empty() && b.status_label().text().equals("Done."));
    click(w, link_x, link_y);
    CHECK(loader.asked.size() == 2 && loader.asked[1] == "http://one.test/next" && b.address().equals("http://one.test/next") && b.title().equals("Two - Web Browser"));
    CHECK(b.can_go_back() && !b.can_go_forward() && b.back_button().enabled());
    click_center(w, b.back_button());
    CHECK(b.address().equals("http://one.test/") && b.can_go_forward() && !b.can_go_back() && b.title().equals("Plain - Web Browser"));
    click_center(w, b.forward_button());
    CHECK(b.address().equals("http://one.test/next") && b.can_go_back() && !b.can_go_forward());
    press(w, key::kLeft, hardware::modifier::kLeftAlt);
    CHECK(b.address().equals("http://one.test/") && b.can_go_forward());
    press(w, key::kRight, hardware::modifier::kLeftAlt);
    CHECK(b.address().equals("http://one.test/next"));
    const size_t before_reload = loader.asked.size();
    press(w, key::kF1 + 4);   // F5
    CHECK(loader.asked.size() == before_reload + 1 && b.address().equals("http://one.test/next") && b.can_go_back() && !b.can_go_forward());
    // Opening something new drops the pages that were ahead.
    CHECK(choose(w, b.menu_bar(), "Go", "Back"));
    CHECK(b.navigate("http://old.test/") && b.address().equals("http://new.test/") && !b.can_go_forward());

    // Pages that fail, pages with an error status, and things that are not pages.
    CHECK(b.navigate("http://down.test/"));
    CHECK(b.status_label().text().equals("\"down.test\" could not be opened because connection refused. Check the address and the network connection, then try again.") && b.address().equals("http://new.test/") && b.address_box().text().equals("http://new.test/"));
    CHECK(b.navigate("http://missing.test/") && b.status_label().text().equals("Done. The server reported a problem with this page (status 404).") && run_contains(b, "gone"));
    CHECK(b.navigate("http://data.test/") && run_contains(b, "cannot be shown") && run_contains(b, "image/png"));
    const size_t asked = loader.asked.size();
    CHECK(!b.navigate("ftp://files.test/x") && !b.navigate("   ") && loader.asked.size() == asked);
    b.set_page_loader(nullptr);
    CHECK(b.navigate("http://one.test/") && b.status_label().text().contains("not connected to a network") && b.address().equals("http://data.test/"));
    b.set_page_loader(&loader);

    // Scripts: a file the page names and its own, run as it is read; what they write is in the page, the title they set is the page's, a script that
    // throws is counted and the others carry on, and the log has what they printed.
    CHECK(b.scripts_enabled() && b.navigate("http://js.test/") && b.address().equals("http://js.test/"));
    CHECK(b.title().equals("Scripted: http://js.test/ - Web Browser"));
    CHECK(run_contains(b, "from file") && run_contains(b, "42") && run_contains(b, "written") && run_contains(b, "text"));
    CHECK(b.script_errors() == 1 && b.script_log().contains("hi 2\n") && b.script_log().contains("script error: ReferenceError: undefinedFunction is not defined"));
    CHECK(b.status_label().text().contains("A script on this page stopped early: ReferenceError"));
    b.set_scripts_enabled(false);
    CHECK(b.navigate("http://js.test/") && !run_contains(b, "written") && !run_contains(b, "from file") && run_contains(b, "text") && b.script_errors() == 0 && b.script_log().empty());
    CHECK(b.title().equals("Plain - Web Browser"));
    b.set_scripts_enabled(true);
    CHECK(b.navigate("http://one.test/") && b.script_errors() == 0 && b.script_log().empty());

    // The page is a tree scripts can change: a click reaches its listeners (and preventDefault keeps the link from being followed), timers run from
    // tick(), the colour scheme is a media query the page watches, and the page is drawn again each time.
    {
      CHECK(b.navigate("http://dom.test/") && run_contains(b, "start") && run_contains(b, "wide") && b.title().equals("light - Web Browser"));
      CHECK(find_text_op(b, "start") && find_text_op(b, "start")->color == 0xFFFF0000);
      int32_t link_px = 0, link_py = 0;
      CHECK(text_point(b, "go", &link_px, &link_py));
      const size_t asked_before = loader.asked.size();
      click(w, link_px, link_py);
      CHECK(run_contains(b, "clicked") && !run_contains(b, "start") && loader.asked.size() == asked_before && b.address().equals("http://dom.test/"));
      b.tick(10 * 1000);
      CHECK(!run_contains(b, "timer"));
      b.tick(500 * 1000);
      CHECK(run_contains(b, "clicked timer"));
      b.set_dark(true);
      CHECK(b.title().equals("dark - Web Browser"));
      b.set_dark(false);
      CHECK(b.title().equals("light - Web Browser"));
      CHECK(b.live_page() && b.live_page()->scripting());
    }
    {   // what a picture's load event changes is drawn, with no timer left to wake the page
      CHECK(b.navigate("http://late.test/") && run_contains(b, "waiting"));
      b.tick(1000 * 1000);
      for (uint64_t ms = 1100; ms < 3000; ms += 300) b.tick(ms * 1000);
      CHECK(run_contains(b, "loaded 7") && !run_contains(b, "waiting"));
    }

    // Files on the system's own volumes: pages (links resolve against the folder), plain text, and files that are not there.
    CHECK(b.navigate("/docs/index.html") && b.title().equals("Index - Web Browser") && b.address().equals("/docs/index.html") && run_contains(b, "Local"));
    int32_t cx = 0, cy = 0;
    CHECK(text_point(b, "two", &cx, &cy));
    click(w, cx, cy);   // "two"
    CHECK(b.address().equals("/docs/two.html") && b.title().equals("Second - Web Browser") && run_contains(b, "second page"));
    CHECK(b.go_back());
    CHECK(text_point(b, "notes", &cx, &cy));
    click(w, cx, cy);   // "notes"
    CHECK(b.address().equals("/notes.txt") && run_contains(b, "plain  text") && run_contains(b, "line two"));
    CHECK(b.navigate("/nothing.html") && b.status_label().text().contains("\"nothing.html\" could not be opened") && b.address().equals("/notes.txt"));
    CHECK(b.navigate("file:///docs/two.html") && b.address().equals("/docs/two.html"));
    // A file dragged from an explorer opens.
    CHECK(b.accepts_drop("/notes.txt", 0, 0, nullptr) && !b.accepts_drop("x", 0, 0, nullptr));
    b.on_drop("/docs/index.html", 0, 0, nullptr);
    CHECK(b.address().equals("/docs/index.html"));

    // Stylesheets show: the page's background, a block's background across its lines, and coloured text.
    CHECK(b.navigate("/css.html") && b.page().picture() && b.page().picture()->list.background() == 0xFF000080);
    w.render();
    const Point po = b.page().window_origin();
    CHECK(screen.px(po.x + 300, po.y + 150) == 0xFF000080);       // the page
    CHECK(screen.px(po.x + 300, po.y + 24) == 0xFFFF0000);        // the block, beyond its text
    bool yellow = false;                                           // the text itself
    for (int32_t x = 0; x < 160 && !yellow; ++x)
      for (int32_t y = 0; y < 48 && !yellow; ++y) yellow = (screen.px(po.x + x, po.y + y) & 0xFFFFFF00u) == 0xFFFFFF00u && (screen.px(po.x + x, po.y + y) & 0xFF) < 0x60;
    CHECK(yellow);

    // Long pages scroll: wheel, keys and the scroll bar.
    CHECK(b.navigate("/long.html") && b.page().picture() && b.page().picture()->height() > b.page().viewport_height() && b.page().scroll_y() == 0);
    const int32_t screen_step = b.page().viewport_height() - 40;
    w.set_focus(&b.page());
    press(w, 0x4E);   // Page Down
    CHECK(b.page().scroll_y() == screen_step);
    press(w, key::kDown);
    CHECK(b.page().scroll_y() == screen_step + 40);
    press(w, 0x4D);   // End
    CHECK(b.page().scroll_y() == b.page().picture()->height() - b.page().viewport_height());
    press(w, 0x4A);   // Home
    CHECK(b.page().scroll_y() == 0);
    w.mouse_wheel(origin.x + 100, origin.y + 100, -1);
    CHECK(b.page().scroll_y() == 48);
    w.render();
    // A page wider than the window goes sideways too, and comes back to where it was.
    const int32_t tall = b.page().viewport_height();
    CHECK(b.navigate("/wide.html") && b.page().picture()->width() == 3000 && b.page().viewport_height() < tall && b.page().scroll_x() == 0);
    w.mouse_wheel_x(origin.x + 100, origin.y + 100, 1);
    CHECK(b.page().scroll_x() == 48 && b.page().scroll_y() == 0);
    b.page().scroll_to(500, 200);
    CHECK(b.navigate("/long.html") && b.page().scroll_x() == 0 && b.page().viewport_height() == tall);
    CHECK(b.go_back() && b.page().scroll_x() == 500 && b.page().scroll_y() == 200);
    // One from right to left starts at its right end and goes to the left.
    CHECK(b.navigate("/rtl.html") && b.page().scroll_x() == 0 && b.page().picture()->left() < -1000);
    w.mouse_wheel_x(origin.x + 100, origin.y + 100, 1);
    CHECK(b.page().scroll_x() == 0);
    w.mouse_wheel_x(origin.x + 100, origin.y + 100, -1);
    CHECK(b.page().scroll_x() == -48);
    b.page().scroll_to(-500, 200);
    CHECK(b.navigate("/long.html") && b.page().scroll_x() == 0 && b.go_back() && b.page().scroll_x() == -500 && b.page().scroll_y() == 200);
    CHECK(b.navigate("/long.html"));
    w.set_focus(&b.page());

    // Ctrl+L goes to the address box, the menu opens files.
    press(w, key::kA + 11, hardware::modifier::kLeftControl);
    CHECK(w.focus() == &b.address_box());
    CHECK(b.page().picture() && !b.loading());
  }
  CHECK(a.live == 0);
}


// Pictures, canvases and videos in the browser window: they take their place in the page, are drawn there, follow the scripts, and the video follows the clock.
static void test_web_browser_media() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::WebBrowser b(a);
    FakeLoader loader;
    NoPci pci;
    hardware::SystemVideoCodecs codecs(pci, a);
    codecs.initialize();
    FixedClock clock;
    b.set_page_loader(&loader);
    b.set_file_system(&fs);
    b.set_media_services(nullptr, &codecs, &clock);
    CHECK(mgr.add_window(&b));
    w.layout();
    // the files: a green picture, a two frame animation (red, then blue)
    {
      media::Image png(a);
      png.create(40, 20);
      for (uint32_t i = 0; i < 40 * 20; ++i) png.frame(0)[i] = 0xFF00AA00u;
      ByteBuffer bytes(a);
      CHECK(media::encode_png(png, 6, &bytes));
      loader.files["http://media.test/green.png"] = {"image/png", std::string(reinterpret_cast<const char*>(bytes.view().data()), bytes.size())};
      media::Image gif(a);
      gif.create(16, 16, 2);
      for (uint32_t i = 0; i < 256; ++i) {
        gif.frame(0)[i] = 0xFFFF0000u;
        gif.frame(1)[i] = 0xFF0000FFu;
      }
      gif.set_delay_ms(0, 500);
      gif.set_delay_ms(1, 500);
      ByteBuffer gif_bytes(a);
      CHECK(media::encode_gif(gif, &gif_bytes));
      loader.files["http://media.test/clip.gif"] = {"image/gif", std::string(reinterpret_cast<const char*>(gif_bytes.view().data()), gif_bytes.size())};
    }
    loader.files["http://media.test/"] = {"text/html",
        "<html><head><title>Media</title></head><body><img src=green.png width=40 height=20 alt=green>"
        "<canvas id=c width=60 height=32></canvas><video src=clip.gif width=32 height=32 autoplay loop></video>"
        "<script>var ctx = document.getElementById('c').getContext('2d'); ctx.fillStyle = '#ff0000'; ctx.fillRect(4, 4, 20, 10); ctx.fillStyle = '#0000ff'; ctx.beginPath(); ctx.arc(44, 16, 10, 0, 7); ctx.fill();"
        "document.getElementById('c').addEventListener('click', function(e) { document.title = 'canvas clicked'; });</script></body></html>"};
    CHECK(b.navigate("http://media.test/") && b.title().equals("Media - Web Browser"));
    CHECK(b.script_errors() == 0);
    w.render();
    const Point po = b.page().window_origin();
    // the picture (40 x 20), the canvas (60 x 32) and the video (32 x 32) sit side by side in one line
    paint::IRect obj[4];
    CHECK(object_rects(b, obj, 4) == 3 && obj[0].width == 40 && obj[0].height == 20 && obj[1].width == 60 && obj[1].height == 32 && obj[2].width == 32 && obj[2].height == 32);
    CHECK(screen.px(po.x + obj[0].x + 5, po.y + obj[0].y + 5) == 0xFF00AA00u && screen.px(po.x + obj[0].x + 39, po.y + obj[0].y + 19) == 0xFF00AA00u);
    CHECK(screen.px(po.x + obj[1].x + 6, po.y + obj[1].y + 6) == 0xFFFF0000u && screen.px(po.x + obj[1].x + 44, po.y + obj[1].y + 16) == 0xFF0000FFu &&
          screen.px(po.x + obj[1].x + 2, po.y + obj[1].y + 2) == 0xFFFFFFFFu);
    CHECK(!b.canvas_accelerated());   // (this screen is drawn by the CPU)
    const uint32_t first_frame = screen.px(po.x + obj[2].x + 8, po.y + obj[2].y + 8);
    CHECK(first_frame == 0xFFFF0000u || first_frame == 0xFF0000FFu);
    // the video follows the clock: the timers are run from tick(), half a second moves it to the next picture
    clock.now += 600000;
    b.tick(700000);
    b.tick(740000);
    w.render();
    const uint32_t second_frame = screen.px(po.x + obj[2].x + 8, po.y + obj[2].y + 8);
    CHECK(second_frame != first_frame && (second_frame == 0xFFFF0000u || second_frame == 0xFF0000FFu));
    // a click on the canvas reaches its script
    click(w, po.x + obj[1].x + 30, po.y + obj[1].y + 16);
    CHECK(b.title().equals("canvas clicked - Web Browser"));
    // scripts off: the canvas has nothing on it, the picture is still there
    b.set_scripts_enabled(false);
    CHECK(b.navigate("http://media.test/"));
    w.render();
    CHECK(object_rects(b, obj, 4) == 3 && screen.px(po.x + obj[0].x + 5, po.y + obj[0].y + 5) == 0xFF00AA00u && screen.px(po.x + obj[1].x + 6, po.y + obj[1].y + 6) == 0xFFFFFFFFu);
    b.set_scripts_enabled(true);
    // a picture that does not arrive is its alternative text
    loader.files["http://media.test/broken.html"] = {"text/html", "<html><body><img src=nothing.png alt='no picture here'></body></html>"};
    CHECK(b.navigate("http://media.test/broken.html"));
    CHECK(run_contains(b, "no picture here"));
  }
  CHECK(a.live == 0);
}

// Forms in the browser window: a click focuses a field, keys type into it, Enter sends the form (POST here), Tab moves on, and the page scrolls with the
// keys again when nothing is focused.
static void test_web_form() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    desktop::WebBrowser b(a);
    FakeLoader loader;
    b.set_page_loader(&loader);
    b.set_file_system(&fs);
    CHECK(mgr.add_window(&b));
    w.layout();
    loader.files["http://form.test/"] = {"text/html",
        "<html><head><title>Form</title></head><body><form action=/submit method=post><input name=user size=8> <input type=checkbox name=ok> <button>Go</button></form>"
        "<p>one</p><p>two</p></body></html>"};
    CHECK(b.navigate("http://form.test/") && b.title().equals("Form - Web Browser"));
    CHECK(run_contains(b, "Go"));
    const Point po = b.page().window_origin();
    // Tab focuses the first field (the page view has the keyboard focus after a click on the page)
    click(w, po.x + 300, po.y + 150);
    press(w, key::kTab);
    CHECK(b.live_page() && b.live_page()->has_focus());
    type_char(w, 'b');
    type_char(w, 'o');
    type_char(w, 'b');
    CHECK(run_contains(b, "bob"));
    press(w, key::kBackspace);
    type_char(w, 'b');
    // Tab to the box, Space checks it
    press(w, key::kTab);
    type_char(w, ' ');
    // a click on the button sends the form
    int32_t gx = 0, gy = 0;
    CHECK(text_point(b, "Go", &gx, &gy));
    click(w, gx, gy);
    CHECK(loader.posted.size() == 1 && loader.posted[0] == "http://form.test/submit [application/x-www-form-urlencoded] user=bob&ok=on");
    CHECK(b.title().equals("Posted - Web Browser") && run_contains(b, "thanks"));
    // with nothing focused the keys scroll the page again
    press(w, key::kEscape);
    press(w, key::kDown);
    CHECK(b.page().scroll_y() == 0 || b.page().scroll_y() == 40);
  }
  CHECK(a.live == 0);
}

// History and navigation in the browser window: where a page was scrolled to comes back with Back, a fragment scrolls to its element, a page that asks
// before it is left is asked about, pagehide / unload run, <meta refresh> follows, document.referrer, the list under Back, and pages opening windows.
static void test_web_navigation() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    FakeLoader loader;
    d.set_page_loader(&loader);
    Window& w = d.window();
    desktop::WebBrowser* b = d.open_web_browser();
    auto* host = static_cast<gui::TabFrame*>(b->host());
    put(host, {20, 20, 700, 500});
    w.layout();

    // Back comes back to where the page was left; a page that asked for "manual" is left to the page (it starts at the top)
    CHECK(b->navigate("http://scroll.test/") && b->page().picture()->height() > 2500);
    b->page().scroll_to(0, 900);
    CHECK(b->page().scroll_y() == 900);
    CHECK(b->navigate("http://one.test/") && b->page().scroll_y() == 0);
    CHECK(b->go_back() && b->address().equals("http://scroll.test/") && b->page().scroll_y() == 900);
    CHECK(b->go_forward() && b->address().equals("http://one.test/"));
    CHECK(b->navigate("http://manual.test/"));
    b->page().scroll_to(0, 700);
    CHECK(b->navigate("http://one.test/next") && b->go_back() && b->address().equals("http://manual.test/") && b->page().scroll_y() == 0);
    // A box on the page that scrolls by itself: the wheel over it moves it, and the page once it is at its end; the bar; the keys
    CHECK(b->navigate("http://boxes.test/") && b->page().picture()->scroll_areas.count() == 1);
    {
      auto area = [&]() -> const paint::ScrollArea& { return b->page().picture()->scroll_areas[0]; };
      const Point at = b->page().window_origin();
      w.mouse_wheel(at.x + 50, at.y + 50, -1);
      CHECK(area().y > 0 && area().y < area().max_y && b->page().scroll_y() == 0);
      for (int i = 0; i < 40; ++i) w.mouse_wheel(at.x + 50, at.y + 50, -1);
      CHECK(area().y == area().max_y && b->page().scroll_y() > 0);
      b->page().scroll_to(0, 0);
      w.mouse_wheel(at.x + 400, at.y + 50, -1);
      CHECK(area().y == area().max_y && b->page().scroll_y() > 0);
      b->page().scroll_to(0, 0);
      const paint::IRect track = area().track(true, paint::kScrollBarThickness), thumb = area().thumb(true, paint::kScrollBarThickness);
      w.mouse_move(at.x + thumb.x + 5, at.y + thumb.y + 5);
      w.mouse_button(at.x + thumb.x + 5, at.y + thumb.y + 5, MouseButton::Left, true);
      w.mouse_move(at.x + thumb.x + 5, at.y + track.y + 5);
      CHECK(area().y == 0);
      w.mouse_button(at.x + thumb.x + 5, at.y + track.y + 5, MouseButton::Left, false);
      w.mouse_move(at.x + thumb.x + 5, at.y + track.bottom() - 5);
      CHECK(area().y == 0);
      click(w, at.x + track.x + 5, at.y + track.bottom() - 5);
      const int32_t paged = area().y;
      CHECK(paged > 0 && paged < area().max_y);
      press(w, key::kDown);
      CHECK(area().y == paged + 40 && b->page().scroll_y() == 0);
      press(w, 0x4A);   // Home
      CHECK(area().y == 0);
      click(w, at.x + 400, at.y + 50);   // (beside it: the keys are the page's again)
      press(w, key::kDown);
      CHECK(area().y == 0 && b->page().scroll_y() > 0);
      CHECK(b->go_back() && b->address().equals("http://manual.test/"));
    }
    // The page in a frame is used like the page: links, clicks, typing, the wheel, its bar and the keys
    CHECK(b->navigate("http://frames.test/") && b->page().picture()->scroll_areas.count() == 1 && b->page().picture()->frames.count() == 1);
    {
      auto area = [&]() -> const paint::ScrollArea& { return b->page().picture()->scroll_areas[0]; };
      const Point at = b->page().window_origin();
      int32_t x = 0, y = 0;
      CHECK(text_point(*b, "linked", &x, &y));
      w.mouse_move(x, y);
      CHECK(b->page().hovered_link().equals("x.html") && b->page().hovered_link_base().equals("http://frames.test/") && b->status_label().text().equals("x.html"));
      CHECK(text_point(*b, "press", &x, &y));
      click(w, x, y);
      CHECK(run_contains(*b, "2 pressed") && b->page().hovered_link().empty());
      const dom::Document* inside = b->page().picture()->frames[0].document.get();
      uint32_t field = 0;
      for (uint32_t serial = 1; const dom::Node* n = inside->by_serial(serial); ++serial) field = n->is_tag("input") ? serial : field;
      for (uint64_t i = 0; i < b->page().picture()->list.count(); ++i) {
        const paint::Op& op = b->page().picture()->list.op(i);
        if (op.node == dom::framed_serial(b->page().picture()->frames[0].tag, field) && op.rect.width >= 100) x = at.x + op.rect.x + 20, y = at.y + op.rect.y + op.rect.height / 2;
      }
      click(w, x, y);
      type_text(w, "hi");
      CHECK(run_contains(*b, "hi"));
      w.mouse_wheel(at.x + 50, at.y + 150, -1);
      CHECK(area().y > 0 && area().y < area().max_y && b->page().scroll_y() == 0);
      for (int i = 0; i < 40; ++i) w.mouse_wheel(at.x + 50, at.y + 150, -1);
      CHECK(area().y == area().max_y && b->page().scroll_y() > 0);
      b->page().scroll_to(0, 0);
      const paint::IRect track = area().track(true, paint::kScrollBarThickness), thumb = area().thumb(true, paint::kScrollBarThickness);
      w.mouse_move(at.x + thumb.x + 5, at.y + thumb.y + 5);
      w.mouse_button(at.x + thumb.x + 5, at.y + thumb.y + 5, MouseButton::Left, true);
      w.mouse_move(at.x + thumb.x + 5, at.y + track.y + 5);
      w.mouse_button(at.x + thumb.x + 5, at.y + track.y + 5, MouseButton::Left, false);
      CHECK(area().y == 0);
      click(w, at.x + 50, at.y + 150);   // (the keys scroll what was clicked in)
      press(w, key::kDown);
      CHECK(area().y == 40 && b->page().scroll_y() == 0);
      CHECK(b->go_back() && b->address().equals("http://manual.test/"));
    }
    // Reload keeps the place too
    b->page().scroll_to(0, 500);
    CHECK(b->reload() && b->page().scroll_y() == 0);   // (manual: the page decides)
    CHECK(b->navigate("http://scroll.test/"));
    b->page().scroll_to(0, 400);
    CHECK(b->reload() && b->page().scroll_y() == 400);

    // The list under Back names the pages (by their titles once they were left)
    {
      List<String> titles(a);
      CHECK(b->history_titles(-1, 10, &titles) >= 3 && titles[0].view().equals("Manual") && titles[1].view().equals("Plain"));
      List<String> ahead(a);
      CHECK(b->go_back() && b->history_titles(1, 10, &ahead) == 1 && ahead[0].view().equals("Scroll"));
      CHECK(b->go_forward());
      const Point at = center(b->back_button());
      w.mouse_button(at.x, at.y, MouseButton::Right, true);
      w.mouse_button(at.x, at.y, MouseButton::Right, false);
      CHECK(b->back_menu().open());
      press(w, key::kEscape);
      CHECK(!b->back_menu().open());
    }

    // A fragment in the address scrolls to its element
    CHECK(b->navigate("http://frag.test/#t") && b->page().scroll_y() >= 1900 - 200 && b->page().scroll_y() > 0);

    // A page that wants to be asked: the question comes first, "Stay" keeps it, "Leave" goes on; pagehide and unload ran
    CHECK(b->navigate("http://leave.test/"));
    const size_t asked = loader.asked.size();
    CHECK(b->navigate("http://leave.test/after"));
    CHECK(b->leave_dialog().showing() && b->address().equals("http://leave.test/") && loader.asked.size() == asked);
    click_center(w, b->leave_dialog().decline_button());
    CHECK(!b->leave_dialog().showing() && b->address().equals("http://leave.test/") && b->address_box().text().equals("http://leave.test/") && loader.asked.size() == asked);
    CHECK(b->navigate("http://leave.test/after"));
    click_center(w, b->leave_dialog().accept_button());
    CHECK(!b->leave_dialog().showing() && b->address().equals("http://leave.test/after") && b->title().equals("left=yes hid=1 - Web Browser"));
    CHECK(b->go_back() && b->address().equals("http://leave.test/") && !b->leave_dialog().showing());   // (no question about the page that is left now)
    CHECK(b->navigate("http://one.test/") && b->leave_dialog().showing());
    click_center(w, b->leave_dialog().accept_button());
    CHECK(b->address().equals("http://one.test/") && !b->leave_dialog().showing());

    // <meta http-equiv=refresh content="0; url=/next"> follows, and Back does not come back to the page that sent us on
    CHECK(b->navigate("http://refresh.test/") && b->address().equals("http://refresh.test/"));
    b->tick(1000000000ull);
    CHECK(b->address().equals("http://refresh.test/next") && b->title().equals("Plain - Web Browser"));
    CHECK(b->go_back() && b->address().equals("http://one.test/"));

    // document.referrer: set by a link of the page, not by a typed address
    CHECK(b->navigate("http://ref.test/") && b->title().equals("first=[] - Web Browser"));
    int32_t lx = 0, ly = 0;
    CHECK(text_point(*b, "to", &lx, &ly));
    click(w, lx, ly);
    CHECK(b->address().equals("http://ref.test/to") && b->title().equals("ref=[http://ref.test/] - Web Browser"));
    CHECK(b->navigate("http://ref.test/other") && b->title().equals("other=[] - Web Browser"));

    // window.open(): another tab next to this one; a script may close the window it opened
    const uint32_t before = d.web_browser_count();
    CHECK(b->navigate("http://open.test/"));
    CHECK(d.web_browser_count() == before + 1);
    auto* opened = static_cast<desktop::WebBrowser*>(host->tab_at(host->tab_count() - 1));
    CHECK(opened != b && opened->address().equals("http://closer.test/") && opened->title().equals("Closer - Web Browser"));
    CHECK(opened->navigate("http://closer.test/now"));
    d.step(1000000);
    CHECK(d.web_browser_count() == before);
    // (a window the user opened is not closed by its page)
    CHECK(b->navigate("http://closer.test/now") && b->address().equals("http://closer.test/now") && d.web_browser_count() == before);

    // Closing the window lets the page go (its scripts stop, and its videos and sounds with them): the desktop keeps its first browser to open again,
    // and that one starts on the welcome page with no history
    CHECK(b->navigate("http://one.test/") && b->can_go_back());
    host->close();
    CHECK(!b->manager() && b->address().empty() && !b->can_go_back() && b->address_box().text().empty() && run_contains(*b, "TheoryCraftOS Web Browser"));
    d.step(1000000);
    CHECK(d.open_web_browser() == b && b->manager() && b->address().empty() && run_contains(*b, "TheoryCraftOS Web Browser"));
    // (a tab closed on its own is told too)
    CHECK(b->navigate("http://one.test/") && run_contains(*b, "Page "));
    static_cast<gui::TabFrame*>(b->host())->close_tab(b);
    CHECK(!b->manager() && b->address().empty() && run_contains(*b, "TheoryCraftOS Web Browser"));
  }
  CHECK(a.live == 0);
}

// The clipboard in the browser window: a page puts text and html on the real clipboard and reads them back; a picture on the clipboard is read as a PNG and written back.
static void test_web_clipboard() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    FakeLoader loader;
    d.set_page_loader(&loader);
    kernel::Clipboard clipboard(a);
    Window& w = d.window();
    w.set_clipboard(&clipboard);
    desktop::WebBrowser* b = d.open_web_browser();
    auto* host = static_cast<gui::TabFrame*>(b->host());
    put(host, {20, 20, 700, 500});
    w.layout();

    CHECK(b->navigate("http://localhost/clip") && b->title().equals("Clip - Web Browser"));
    int32_t x = 0, y = 0;
    CHECK(text_point(*b, "go", &x, &y));
    click(w, x, y);
    String text(a);
    CHECK(clipboard.get_text(&text) && text.view().equals("plain!"));
    b->tick(1000000);
    CHECK(b->title().equals("text/plain+text/html - Web Browser"));
    // someone else puts text on the clipboard: the html is not theirs
    CHECK(clipboard.set_text("other"));
    CHECK(b->navigate("http://localhost/clip") && text_point(*b, "go", &x, &y));

    uint32_t pixels[4 * 3];
    for (uint32_t i = 0; i < 12; ++i) pixels[i] = 0xFF000000u | (i * 20);
    CHECK(clipboard.set_image(pixels, 4, 3));
    CHECK(b->navigate("http://localhost/img") && text_point(*b, "go", &x, &y));
    click(w, x, y);
    b->tick(2000000);
    b->tick(3000000);
    uint32_t width = 0, height = 0;
    CHECK(clipboard.has_image() && clipboard.image_size(&width, &height) && width == 4 && height == 3 && b->title().equals("png true - Web Browser"));
    uint32_t back[12] = {};
    CHECK(clipboard.get_image(back, 12));
    bool same = true;
    for (uint32_t i = 0; i < 12; ++i) same = same && back[i] == pixels[i];
    CHECK(same);
  }
  CHECK(a.live == 0);
}

// Fullscreen in the browser window: the page's request takes the window's title bar, menu, toolbar, status bar and the tab strip away; Escape brings them back.
static void test_web_fullscreen() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    FakeLoader loader;
    d.set_page_loader(&loader);
    Window& w = d.window();
    desktop::WebBrowser* b = d.open_web_browser();
    auto* host = static_cast<gui::TabFrame*>(b->host());
    put(host, {20, 20, 600, 400});
    w.layout();
    CHECK(b->navigate("http://localhost/full") && b->title().equals("enabled true - Web Browser"));
    CHECK(!b->fullscreen() && b->menu_bar().visible() && host->state() == Frame::State::Normal && host->strip_rect().width > 0);
    const Rect2D before = host->bounds();
    const int32_t small_view = b->page().viewport_width();
    int32_t x = 0, y = 0;
    CHECK(text_point(*b, "go", &x, &y));
    click(w, x, y);
    b->tick(1000000);
    CHECK(b->fullscreen());
    CHECK(host->fullscreen());
    CHECK(!b->menu_bar().visible());
    CHECK(host->state() == Frame::State::Maximized && host->strip_rect().width == 0 && host->client_rect().y == 0);
    CHECK(b->title().equals("fs d true - Web Browser"));
    w.render();
    // the element covers the page area of the window
    CHECK(b->page().viewport_width() > small_view);   // (the page got the room)
    // Escape leaves: everything comes back, and the page hears of it
    press(w, key::kEscape);
    b->tick(2000000);
    b->tick(3000000);
    CHECK(!b->fullscreen());
    CHECK(!host->fullscreen());
    CHECK(b->menu_bar().visible());
    CHECK(host->state() == Frame::State::Normal);
    CHECK(host->strip_rect().width > 0);
    CHECK(host->bounds().width == before.width && host->bounds().height == before.height);
    CHECK(b->title().equals("fs none false - Web Browser"));
    // a new page takes the window back as well
    CHECK(text_point(*b, "go", &x, &y));
    click(w, x, y);
    b->tick(4000000);
    CHECK(b->fullscreen());
    CHECK(b->navigate("http://localhost/full") && !b->fullscreen() && b->menu_bar().visible());
  }
  CHECK(a.live == 0);
}

// Browsers are tabs like the other programs: "+" opens another, they are dragged between windows, and a session brings them back.
static void test_web_browser_tabs() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    make_file(fs, "/page.html", "<title>Page</title>hello");
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&fs);
    FakeLoader loader;
    d.set_page_loader(&loader);
    Window& w = d.window();
    gui::WindowManager& m = d.windows();

    desktop::WebBrowser* b1 = d.open_web_browser();
    auto* h1 = static_cast<gui::TabFrame*>(b1->host());
    CHECK(b1 == &d.web_browser() && h1 && b1->embedded() && h1->tab_count() == 1 && d.web_browser_count() == 1 && b1->app_kind() == desktop::Desktop::kAppBrowser);
    put(h1, {20, 20, 560, 380});
    w.layout();
    bool in_menu = false;
    for (uint32_t i = 0; i < d.start_button().menu().item_count(); ++i) in_menu = in_menu || d.start_button().menu().item(i)->text.view().equals("Web Browser");
    CHECK(in_menu);
    CHECK(b1->navigate("http://one.test/") && loader.asked.size() == 1);

    // "+": another browser in a new tab with a page of its own.
    const Rect2D plus = h1->new_tab_button_rect();
    const Point po = h1->window_origin();
    click(w, po.x + plus.x + 8, po.y + plus.y + 6);
    CHECK(h1->tab_count() == 2 && d.web_browser_count() == 2);
    auto* b2 = static_cast<desktop::WebBrowser*>(h1->tab_at(1));
    CHECK(b2 != b1 && b2->app_kind() == desktop::Desktop::kAppBrowser && h1->selected() == b2 && b2->visible() && !b1->visible() && b2->address().empty());
    CHECK(b2->navigate("/page.html") && b2->address().equals("/page.html") && b1->address().equals("http://one.test/"));
    CHECK(h1->title().equals(b2->title()));

    // Dragged out of the window it keeps its page and keeps working.
    Point tp = tab_point(h1, 1);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    w.mouse_move(tp.x + 100, tp.y + 300);
    CHECK(w.dragging());
    w.mouse_button(tp.x + 100, tp.y + 300, MouseButton::Left, false);
    CHECK(m.window_count() == 2 && h1->tab_count() == 1 && b2->host() && b2->host() != h1 && b2->address().equals("/page.html"));
    auto* h2 = static_cast<gui::TabFrame*>(b2->host());
    put(h2, {600, 20, 380, 380});
    w.layout();

    // And onto the strip of a window with another program in it.
    desktop::Notepad* editor = d.open_text_editor();
    auto* h3 = static_cast<gui::TabFrame*>(editor->host());
    put(h3, {20, 420, 500, 250});
    w.layout();
    tp = tab_point(h2, 0);
    w.mouse_move(tp.x, tp.y);
    w.mouse_button(tp.x, tp.y, MouseButton::Left, true);
    const Point strip = tab_point(h3, 0, 4);
    w.mouse_move(strip.x + 30, strip.y);
    w.mouse_move(strip.x, strip.y);
    CHECK(w.dragging());
    w.mouse_button(strip.x, strip.y, MouseButton::Left, false);
    CHECK(h3->tab_count() == 2 && h3->tab_at(0) == b2 && h3->tab_at(1) == editor && b2->host() == h3 && b2->address().equals("/page.html"));
    // "+" follows the program of the selected tab, and a browser dropped on the strip of a browser's window is a browser tab there.
    const Rect2D plus3 = h3->new_tab_button_rect();
    const Point po3 = h3->window_origin();
    click(w, po3.x + plus3.x + 8, po3.y + plus3.y + 6);
    CHECK(h3->tab_count() == 3 && h3->selected() && h3->selected()->app_kind() == desktop::Desktop::kAppBrowser && d.web_browser_count() == 3);

    // A session keeps the browsers: a local page comes back loaded, a web address is only shown (nothing is fetched at start-up).
    filesystem::RamFileSystem system_files(a);
    database::local::LocalDatabase system_db(a, &system_files, "/AppStore/System/system.db");
    system_db.open();
    database::local::SystemSettings settings(a, system_db);
    d.set_settings(&settings);
    CHECK(d.save_session() == 2);
    {
      Screen screen2(a, 1000, 700);
      desktop::Desktop d2(a, screen2.renderer, nullptr, nullptr);
      d2.set_file_system(&fs);
      FakeLoader loader2;
      d2.set_page_loader(&loader2);
      d2.set_settings(&settings);
      CHECK(d2.restore_session() == 2 && d2.web_browser_count() == 3 && d2.text_editor_count() == 1);
      bool local = false, shown_only = false;
      for (uint32_t i = 0; i < d2.windows().window_count(); ++i) {
        Frame* f = d2.windows().window_at(i);
        gui::TabFrame* tabs = f ? f->as_tabs() : nullptr;
        for (uint32_t t = 0; tabs && t < tabs->tab_count(); ++t) {
          if (tabs->tab_at(t)->app_kind() != desktop::Desktop::kAppBrowser) continue;
          auto* br = static_cast<desktop::WebBrowser*>(tabs->tab_at(t));
          local = local || (br->address().equals("/page.html") && br->title().equals("Page - Web Browser"));
          shown_only = shown_only || (br->address().empty() && br->address_box().text().equals("http://one.test/"));
        }
      }
      CHECK(local && shown_only && loader2.asked.empty());
    }
    d.step(1000000);
  }
  CHECK(a.live == 0);
}

// The App Manager in the desktop, over a stand-in network: the catalog fetched (and kept), searched, an AppImage installed (Start menu entry and all),
// shown as installed, updated, removed.
struct FakeAppNetwork final : desktop::appman::INetwork {
  std::map<std::string, std::string> pages, files;
  bool fetch(StringView url, uint64_t max_bytes, String* body) override {
    auto it = pages.find(std::string(url.data(), url.size()));
    return it != pages.end() && it->second.size() <= max_bytes && body->assign(StringView(it->second.data(), it->second.size()));
  }
  bool download(StringView url, Sink sink, void* context, uint64_t* total) override {
    auto it = files.find(std::string(url.data(), url.size()));
    if (it == files.end()) return false;
    *total = it->second.size();
    for (size_t at = 0; at < it->second.size(); at += 8192)
      if (!sink(context, ConstByteView(reinterpret_cast<const uint8_t*>(it->second.data() + at), std::min<size_t>(8192, it->second.size() - at)))) return false;
    return true;
  }
};

// A file of the stand-in winget source (tests/data/winget, made by make_fixtures.py there).
static std::string winget_fixture(const std::string& name) {
  std::string out;
  FILE* f = fopen(("tests/data/winget/" + name).c_str(), "rb");
  char buf[65536];
  size_t n;
  while (f && (n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
  if (f) fclose(f);
  return out;
}

static void test_app_manager() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    FakeAppNetwork net;
    const std::string bullet = "\xE2\x97\x86 ";
    net.pages[std::string(desktop::appman::kCatalogUrl.data(), desktop::appman::kCatalogUrl.size())] =
        bullet + "notes : Take notes in Markdown. #itsdesktopapp\n" + bullet + "paint-x : A painting program. #itsdesktopapp\n" + bullet + "termtool : For the terminal. #itscliapp\n";
    const std::string scripts(desktop::appman::kScriptsUrl.data(), desktop::appman::kScriptsUrl.size());
    net.pages[scripts + "notes"] = "#!/bin/sh\nAPP=notes\nversion=$(curl -Ls https://example.org/notes/releases | grep -o 'https://[^\"]*AppImage' | head -1)\n";
    net.pages["https://example.org/notes/releases"] = "<a href=\"https://example.org/notes/Notes-1.0-x86_64.AppImage\">";
    squash_writer::WriterOptions o;
    o.compression = squash_writer::first_available() ? squash_writer::first_available() : uint16_t(squash_writer::kGzip);
    o.store_only = squash_writer::first_available() == 0;
    squash_writer::Tree t;
    t.add("/AppRun", squash_writer::TNode::File, "\x7F" "ELF notes");
    t.add("/notes.desktop", squash_writer::TNode::File, "[Desktop Entry]\nName=Notes\nExec=AppRun %F\nIcon=notes\nType=Application\n");
    t.add("/.DirIcon", squash_writer::TNode::File, "\x89PNG notes icon");
    net.files["https://example.org/notes/Notes-1.0-x86_64.AppImage"] = squash_writer::fake_runtime(true, false, 2, true) + squash_writer::write_squash(t, o);

    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_appman_network(&net);
    d.set_file_system(&fs);
    desktop::AppManager* m = d.open_app_manager();
    CHECK(m && m == &d.app_manager() && d.open_app_manager() == m);      // (one window)
    if (!m) return;
    // The catalog came in (the jobs run at once here: no threads), and is kept for next time.
    CHECK(m->catalog_count() == 3 && m->list().item_count() == 3 && !m->busy());
    CHECK(m->status().contains("3 of 3"));
    filesystem::DirectoryEntry e;
    CHECK(fs.stat(filesystem::layout::kAppManCatalog, &e) == filesystem::Status::Ok && e.size > 0);
    String cell(a), name(a);
    CHECK(m->list().item_text(0, 0, &cell) && cell.view().equals("notes"));
    // Searching.
    m->set_query("paint");
    CHECK(m->list().item_count() == 1 && m->row_name(0, &name) && name.view().equals("paint-x"));
    m->set_query("TERMINAL");
    CHECK(m->list().item_count() == 1 && m->row_name(0, &name) && name.view().equals("termtool"));
    m->set_query("");
    CHECK(m->list().item_count() == 3);
    // Nothing chosen: nothing to do.
    CHECK(!m->install_button().enabled() && !m->install_selected());
    // Install.
    m->select_row(0);
    CHECK(m->install_button().enabled() && !m->remove_button().enabled() && m->details().contains("Take notes"));
    CHECK(m->install_selected());
    CHECK(!m->busy() && m->status().contains("is installed"));
    CHECK(m->progress_bar().percent() == 100);
    CHECK(m->list().item_text(0, 3, &cell) && cell.view().equals("Installed"));
    CHECK(m->list().item_text(0, 1, &cell) && cell.view().equals("Linux"));
    CHECK(!m->install_button().enabled() && m->remove_button().enabled() && m->update_button().enabled() && m->details().contains("installed from"));
    CHECK(fs.stat("/Linux/opt/notes/notes", &e) == filesystem::Status::Ok && fs.stat("/Linux/usr/local/share/applications/notes-AM.desktop", &e) == filesystem::Status::Ok);
    List<desktop::InstalledApp> apps(a);
    bool listed = false;
    if (desktop::find_installed_apps(fs, a, &apps))
      for (const desktop::InstalledApp& app : apps.view()) listed |= app.label.view().equals("Notes (Linux)") && app.program.view().equals("/Linux/opt/notes/notes");
    CHECK(listed);
    // Installed only.
    m->set_filter(desktop::AppManager::kShowInstalled);
    CHECK(m->list().item_count() == 1 && m->status().contains("1 application installed"));
    m->select_row(0);
    CHECK(m->update_selected() && m->status().contains("up to date"));
    // Remove.
    CHECK(m->remove_selected() && m->status().contains("was removed") && m->list().item_count() == 0);
    CHECK(fs.stat("/Linux/opt/notes", &e) == filesystem::Status::NotFound);
    m->set_filter(desktop::AppManager::kShowAll);
    // A failure says why.
    m->select_row(1);      // paint-x: AppMan has no script of it here
    CHECK(m->install_selected() && m->status().contains("no install script"));
    CHECK(m->linux_count() == 3 && m->windows_count() == 0);      // (this network has no winget source: the Linux list is there all the same)

    // With winget's source on the network the list has the applications for Windows as well, and says which is which.
    net.pages[std::string(desktop::appman::kWingetIndexUrl.data(), desktop::appman::kWingetIndexUrl.size())] = winget_fixture("source2.msix");
    {
      const std::string listing = winget_fixture("urls.txt");
      size_t at = 0;
      while (at < listing.size()) {
        const size_t end = listing.find('\n', at), tab1 = listing.find('\t', at), tab2 = listing.find('\t', tab1 + 1);
        if (end == std::string::npos || tab1 > end || tab2 > end) break;
        (listing.compare(at, 4, "page") == 0 ? net.pages : net.files)[listing.substr(tab1 + 1, tab2 - tab1 - 1)] = winget_fixture(listing.substr(tab2 + 1, end - tab2 - 1));
        at = end + 1;
      }
    }
    CHECK(m->refresh_catalog() && !m->busy());
    CHECK(m->status().contains("3 applications for Linux and 415 for Windows"));
    CHECK(m->linux_count() == 3 && m->windows_count() == 415 && m->catalog_count() == 418);
    CHECK(fs.stat(filesystem::layout::kWingetCatalog, &e) == filesystem::Status::Ok && e.size > 0);
    CHECK(m->list().item_count() == desktop::AppManager::kMaxRows);
    m->set_query(" ");      // (the list again: the status line counts it)
    CHECK(m->status().contains("418 of 418") && m->status().contains("the first 400 are shown"));
    m->set_query("");
    desktop::AppPlatform platform = desktop::AppPlatform::Linux;
    // Both kinds in one list, the better matches first whichever kind they are.
    m->set_query("tool");
    CHECK(m->list().item_count() == 2);
    CHECK(m->list().item_text(0, 0, &cell) && cell.view().equals("Portable Tool") && m->list().item_text(0, 1, &cell) && cell.view().equals("Windows"));
    CHECK(m->list().item_text(0, 2, &cell) && cell.view().equals("Test.Portable, version 2.0"));
    CHECK(m->row_name(0, &name) && name.view().equals("Test.Portable") && m->row_platform(0, &platform) && platform == desktop::AppPlatform::Windows);
    CHECK(m->list().item_text(1, 0, &cell) && cell.view().equals("termtool") && m->list().item_text(1, 1, &cell) && cell.view().equals("Linux"));
    CHECK(m->row_platform(1, &platform) && platform == desktop::AppPlatform::Linux);
    // One kind only.
    m->set_query("");
    m->set_filter(desktop::AppManager::kShowLinux);
    CHECK(m->list().item_count() == 3 && m->status().contains("3 of 3"));
    m->set_filter(desktop::AppManager::kShowWindows);
    CHECK(m->list().item_count() == desktop::AppManager::kMaxRows && m->status().contains("415 of 415"));
    m->set_filter(desktop::AppManager::kShowAll);
    // Install an application for Windows: the Start menu has it.
    m->set_query("single");
    CHECK(m->list().item_count() == 1 && m->row_name(0, &name) && name.view().equals("Test.Single"));
    m->select_row(0);
    CHECK(m->install_button().enabled() && !m->remove_button().enabled() && m->details().contains("Single App (Test.Single), version 1.5, for Windows"));
    CHECK(m->install_selected() && !m->busy());
    CHECK(m->status().contains("\"Single App\" is installed") && m->progress_bar().percent() == 100);
    CHECK(m->list().item_text(0, 3, &cell) && cell.view().equals("Installed") && m->details().contains("version 1.5 is installed"));
    CHECK(!m->install_button().enabled() && m->remove_button().enabled() && m->update_button().enabled());
    listed = false;
    apps.clear();
    if (desktop::find_installed_apps(fs, a, &apps))
      for (const desktop::InstalledApp& app : apps.view())
        listed |= app.label.view().equals("Single App (Windows)") &&
                  app.program.view().equals("/Windows/Program Files/WinGet/Packages/Test.Single_Microsoft.Winget.Source_8wekyb3d8bbwe/app/Single.exe");
    CHECK(listed);
    CHECK(m->update_selected() && m->status().contains("up to date"));
    // Installed: both kinds (notes is installed again for it).
    m->set_query("");
    m->select_row(0);
    CHECK(m->row_name(0, &name) && !name.view().equals("notes"));
    m->set_query("notes");
    m->select_row(0);
    CHECK(m->install_selected() && m->status().contains("is installed"));
    m->set_query("");
    m->set_filter(desktop::AppManager::kShowInstalled);
    CHECK(m->list().item_count() == 2 && m->status().contains("2 applications installed"));
    CHECK(m->list().item_text(0, 0, &cell) && cell.view().equals("notes") && m->list().item_text(0, 1, &cell) && cell.view().equals("Linux"));
    CHECK(m->list().item_text(1, 0, &cell) && cell.view().equals("Single App") && m->list().item_text(1, 1, &cell) && cell.view().equals("Windows"));
    // Remove the one for Windows; the one for Linux stays.
    m->select_row(1);
    CHECK(m->remove_selected() && m->status().contains("\"Single App\" was removed") && m->list().item_count() == 1);
    CHECK(fs.stat("/Windows/Program Files/WinGet/Packages/Test.Single_Microsoft.Winget.Source_8wekyb3d8bbwe", &e) == filesystem::Status::NotFound);
    CHECK(fs.stat("/Linux/opt/notes/notes", &e) == filesystem::Status::Ok);
    m->set_filter(desktop::AppManager::kShowAll);
    // A download that is not the file the list names (a publisher that changed it at a fixed link): asked, and nothing is installed unless the user says so.
    m->set_query("bad sum");
    CHECK(m->list().item_count() == 1 && m->row_name(0, &name) && name.view().equals("Test.BadSum"));
    m->select_row(0);
    CHECK(m->install_selected() && m->status().contains("not the file the package list describes") && m->remove_dialog().showing());
    CHECK(m->remove_dialog().accept_button().text().equals("Install Anyway") && m->remove_dialog().default_choice() == gui::MessageDialog::Choice::Decline);
    m->remove_dialog().decline_button().click();
    CHECK(!m->remove_dialog().showing() && !m->busy() && !m->remove_button().enabled());
    CHECK(m->install_selected() && m->remove_dialog().showing());
    m->remove_dialog().accept_button().click();
    CHECK(!m->remove_dialog().showing() && m->status().contains("\"Bad Sum\" is installed") && m->remove_button().enabled());
    CHECK(m->remove_selected() && m->status().contains("\"Bad Sum\" was removed"));
    m->set_query("");
    // A package that comes as a setup program says so.
    m->set_query("setup program");
    m->select_row(0);
    CHECK(m->install_selected() && m->status().contains("not a kind of package") && m->status().contains("Inno Setup"));
    m->set_query("");

    // Without a network nothing is offered.
    desktop::AppManager lone(a);
    lone.set_services(&fs, nullptr);
    CHECK(lone.catalog_count() == 418 && lone.windows_count() == 415);      // (the kept copies)
    lone.select_row(0);
    CHECK(!lone.install_button().enabled() && !lone.refresh_button().enabled() && !lone.install_selected());
  }
  CHECK(a.live == 0);
}

// "Install TheoryCraftOS" with a pretend machine: the pages in order, a disk too small to choose, the options a USB stick gets, Install that is
// never the default button and waits for the box, the installation (run at once here: no threads), Stop once the disk was touched, and a failure
// that goes back to the disks.
struct FakeInstallHost final : desktop::IInstallHost {
  bool firmware = true;
  install::InstallStatus answer = install::InstallStatus::Ok;
  bool stop_at_partitioning = false;          // the user presses Stop (and confirms) when the disk is first written
  desktop::SystemInstaller* wizard = nullptr;
  int installs = 0, restarts = 0;
  uint32_t disk = 0;
  desktop::InstallOptions options;
  bool saw_stop_question = false, stop_was_default = true;
  bool list_disks(List<desktop::InstallDisk>* out) override {
    out->clear();
    desktop::InstallDisk usb;
    usb.id = 7;
    (void)usb.name.append("SanDisk Ultra");
    usb.bytes = 16ull << 30;
    usb.removable = true;
    (void)usb.contents.append("USB");
    desktop::InstallDisk tiny;
    tiny.id = 9;
    (void)tiny.name.append("Old Card");
    tiny.bytes = 1ull << 30;
    tiny.removable = true;
    return out->push_back(usb) && out->push_back(tiny);
  }
  bool can_write_boot_entries() override { return firmware; }
  install::InstallStatus install(uint32_t d, const desktop::InstallOptions& o, install::IInstallObserver& observer, install::InstallResult* result,
                                 desktop::InstallOutcome* outcome) override {
    ++installs;
    disk = d;
    options = o;
    observer.stage(install::Stage::Measuring);
    observer.stage(install::Stage::Partitioning);
    if (stop_at_partitioning && wizard) {
      wizard->cancel_button().click();
      saw_stop_question = wizard->stop_dialog().showing() && wizard->cancel_button().text().equals("Stop");
      stop_was_default = wizard->stop_dialog().default_choice() == MessageDialog::Choice::Accept;
      wizard->stop_dialog().accept_button().click();
    }
    observer.stage(install::Stage::Copying);
    observer.file("/Windows/Windows/System32/kernel32.dll");
    observer.bytes(50, 100);
    if (observer.cancelled()) return result->status = install::InstallStatus::Cancelled;
    observer.bytes(100, 100);
    outcome->boot_entry_written = o.boot_entry;
    return result->status = answer;
  }
  void restart() override { ++restarts; }
};

static void test_system_installer() {
  TestAllocator a;
  {
    using Page = desktop::SystemInstaller::Page;
    Screen screen(a, 1000, 700);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    desktop::SystemInstaller& si = d.system_installer();

    // Without a host the wizard says it cannot install, and the disk page cannot go on.
    d.open_system_installer();
    CHECK(si.manager() && si.page() == Page::Welcome && !si.back_button().enabled() && si.next_button().enabled());
    si.next_button().click();
    CHECK(si.page() == Page::Disk && si.disks().count() == 0 && !si.next_button().enabled() && si.disk_note().text().contains("cannot be installed"));
    si.cancel_button().click();
    CHECK(!si.manager());

    FakeInstallHost host;
    host.wizard = &si;
    d.set_install_host(&host);
    d.open_system_installer();
    Window& w = d.window();
    CHECK(si.manager() && si.page() == Page::Welcome);
    press(w, hardware::key::kEnter);                                   // Next is the default button on the ordinary pages
    CHECK(si.page() == Page::Disk && si.disks().count() == 2 && si.disk_list().item_count() == 2 && si.disk_list().selected_item() == 0);
    CHECK(si.next_button().enabled() && si.back_button().enabled());
    si.disk_list().select_item(1);                                 // 1 GB: too small
    CHECK(!si.next_button().enabled() && si.disk_note().text().contains("too small"));
    si.disk_list().select_item(0);
    CHECK(si.next_button().enabled());
    si.next_button().click();

    // A USB stick: no boot entry by default (it is chosen in the boot menu), and the system only.
    CHECK(si.page() == Page::Options && si.boot_box().enabled() && !si.boot_box().checked() && !si.copy_box().checked());
    si.copy_box().set_checked(true);
    si.next_button().click();

    // Confirm: Install waits for the box and is not the default button; Enter goes back.
    CHECK(si.page() == Page::Confirm && si.next_button().text().equals("Install") && !si.next_button().enabled());
    CHECK(!si.next_button().is_default() && si.back_button().is_default() && !si.confirm_box().checked());
    press(w, hardware::key::kEnter);
    CHECK(si.page() == Page::Options && si.copy_box().checked());
    si.next_button().click();
    CHECK(si.page() == Page::Confirm && !si.next_button().enabled());
    si.next_button().click();                                      // (disabled: nothing happens)
    CHECK(si.page() == Page::Confirm && host.installs == 0);
    si.confirm_box().set_checked(true);
    CHECK(si.next_button().enabled());
    si.next_button().click();
    CHECK(host.installs == 1 && host.disk == 7 && host.options.copy_everything && !host.options.boot_entry);
    CHECK(si.page() == Page::Finished && si.last_status() == install::InstallStatus::Ok && !si.busy());
    CHECK(si.result_text().text().contains("SanDisk Ultra") && si.result_text().text().contains("boot menu"));
    CHECK(si.restart_button().visible() && !si.back_button().enabled() && si.next_button().text().equals("Finish") && si.bar().percent() == 100);
    si.restart_button().click();
    CHECK(host.restarts == 1);
    si.next_button().click();                                      // Finish
    CHECK(!si.manager());

    // Stopped once the disk was written: Stop asks first (Continue is the default), and the disk is left empty.
    host.stop_at_partitioning = true;
    d.open_system_installer();
    si.next_button().click();
    si.next_button().click();
    si.next_button().click();
    si.confirm_box().set_checked(true);
    si.next_button().click();
    CHECK(host.installs == 2 && host.saw_stop_question && !host.stop_was_default);
    CHECK(si.page() == Page::Finished && si.last_status() == install::InstallStatus::Cancelled && si.result_text().text().contains("left empty"));
    CHECK(!si.restart_button().visible() && si.back_button().enabled());

    // A failure goes back to the disks to try again.
    host.stop_at_partitioning = false;
    host.answer = install::InstallStatus::DiskFailed;
    si.back_button().click();
    CHECK(si.page() == Page::Disk && si.disks().count() == 2);
    si.next_button().click();
    si.next_button().click();
    si.confirm_box().set_checked(true);
    si.next_button().click();
    CHECK(host.installs == 3 && si.last_status() == install::InstallStatus::DiskFailed && si.result_text().text().contains("could not be written"));

    // A built-in disk with firmware variables gets the boot entry by default; without them the box is off and disabled.
    host.answer = install::InstallStatus::Ok;
    si.close();
    d.set_install_host(&host);
    host.firmware = false;
    d.open_system_installer();
    si.next_button().click();
    si.next_button().click();
    CHECK(si.page() == Page::Options && !si.boot_box().enabled() && !si.boot_box().checked());
    si.cancel_button().click();
    CHECK(!si.manager());
  }
  CHECK(a.live == 0);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);  // a crash must not lose the report of the checks that failed before it
  test_scroll_bar();
  test_system_installer();
  test_start_menu_installed_apps();
  test_video_viewer();
  test_data_grid();
  test_window_rests();
  test_title_buttons();
  test_data_grid_scrolling();
  test_grid_rendering();
  test_image_view();
  test_player_control();
  test_video_control();
  test_list_view();
  test_tab_control();
  test_tool_strip();
  test_color_palette();
  test_drawing_canvas();
  test_paint();
  test_model_editor();
  test_text_clipboard();
  test_canvas_clipboard();
  test_paint_clipboard();
  test_list_copy();
  test_file_dialog();
  test_desktop_file_dialog();
  test_desktop_multiple_windows();
  test_copy_progress();
  test_terminal();
  test_terminal_links();
  test_terminal_programs();
  test_dock_buttons();
  test_tile_button();
  test_wheel_switching();
  test_desktop_shortcuts();
  test_desktop_media_keys();
  test_tabs();
  test_spreadsheet_grid();
  test_spreadsheet_app();
  test_spreadsheet_arrays();
  test_spreadsheet_workbooks();
  test_spreadsheet_tabs();
  test_web_browser();
  test_web_form();
  test_web_navigation();
  test_web_clipboard();
  test_web_fullscreen();
  test_web_browser_media();
  test_web_browser_tabs();
  test_database_sources();
  test_database_query();
  test_database_connection_dialog();
  test_database_query_tabs();
  test_database_query_system();
  test_session_restore();
  test_spin_box();
  test_color_spectrum();
  test_color_dialog();
  test_print_preview();
  test_print_dialog();
  test_print_and_color_flows();
  test_word_processor();
  test_presenter();
  test_video_editor();
  test_app_menus();
  test_context_menu_control();
  test_text_context_menus();
  test_application_context_menus();
  test_window_switcher_menu();
  test_frame_window_menu();
  test_select_all_keys();
  test_breadcrumb_bar();
  test_file_explorer();
  test_explorer_network();
  test_explorer_nfs();
  test_explorer_sftp_ftps();
  test_computer_manager();
  test_tree_view();
  test_tree_view_lazy();
  test_split_view();
  test_tab_control_closing();
  test_hardware_tab();
  test_preferences_tab();
  test_network_properties();
  test_wireless_properties();
  test_wireless_menu();
  test_bluetooth_properties();
  test_bluetooth_menu();
  test_thunderbolt_prompts();
  test_start_menu_search();
  test_caret_blink();
  test_display_settings_entry();
  test_device_properties();
  test_text_editor();
  test_notepad();
  test_calculator();
  test_computer_manager_npu();
  test_computer_manager_usermode();
  test_explorer_copy_paste_properties();
  test_calculator_session();
  test_todo();
  test_email();
  test_app_manager();
  test_calendar();
  test_calendar_recurrence();
  test_calendar_floating_and_occurrences();
  test_media_player();
  if (g_failed) { printf("%d checks failed\n", g_failed); return 1; }
  printf("gui views: all checks passed\n");
  return 0;
}
