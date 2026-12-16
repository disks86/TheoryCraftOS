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

#include "Desktop/MapAreaDialog.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {

// What the tiles of a zoom show, in words.
struct Detail {
  uint32_t zoom;
  StringView text;
};
constexpr Detail kDetails[] = {{6, "Cities and motorways"}, {8, "Towns and main roads"}, {10, "Villages and roads"}, {12, "Larger streets"}, {13, "Most streets"}, {14, "All streets"}, {15, "Everything: buildings, shops, paths"}};

}  // namespace

MapAreaDialog::MapAreaDialog(allocators::IAllocator& allocator)
    : Frame(allocator), note_(allocator), title_label_(allocator), detail_label_(allocator), title_row_(allocator), detail_row_(allocator), space_(allocator), spacer_(allocator), gap_(allocator), buttons_(allocator),
      title_(allocator), detail_(allocator), download_(allocator), cancel_(allocator) {
  set_title("Download Visible Area");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_padding(Insets::all(10));

  note_.set_dock(DockStyle::Top);
  note_.set_size(0, 44);
  note_.set_lines(2);
  add(&note_);
  struct Row {
    Panel& panel;
    Label& label;
    Control& field;
    const char* text;
  };
  title_.set_max_length(kMaxTitle);
  title_.on_changed(Handler::immediate(&MapAreaDialog::on_title, this));
  space_.set_style(PanelStyle::Transparent);
  space_.set_dock(DockStyle::Top);
  space_.set_size(0, 6);
  const Row rows[] = {{title_row_, title_label_, title_, "Name:"}, {detail_row_, detail_label_, detail_, "Detail:"}};
  for (const Row& r : rows) {
    r.label.set_text(r.text);
    r.label.set_dock(DockStyle::Left);
    r.label.set_size(70, 0);
    r.field.set_dock(DockStyle::Fill);
    r.panel.set_style(PanelStyle::Transparent);
    r.panel.set_dock(DockStyle::Top);
    r.panel.set_size(0, 28);
    r.panel.add(&r.label);
    r.panel.add(&r.field);
  }
  add(&title_row_);
  add(&space_);
  add(&detail_row_);

  buttons_.set_dock(DockStyle::Bottom);
  buttons_.set_size(0, 28);
  spacer_.set_style(PanelStyle::Transparent);
  spacer_.set_dock(DockStyle::Fill);
  download_.set_text("Download");
  download_.set_size(96, 0);
  download_.set_default(true);
  gap_.set_style(PanelStyle::Transparent);
  gap_.set_size(10, 0);
  cancel_.set_text("Cancel");
  cancel_.set_size(96, 0);
  download_.on_click(Handler::immediate(&MapAreaDialog::on_download, this));
  cancel_.on_click(Handler::immediate(&MapAreaDialog::on_cancel, this));
  Control* const along[] = {&spacer_, &download_, &gap_, &cancel_};
  for (Control* c : along) buttons_.add(c);
  add(&buttons_);
}

bool MapAreaDialog::show(WindowManager& manager, StringView title, const maps::GeoBounds& area, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  on_closed(result);
  area_ = area;
  known_ = false;
  detail_.clear_items();
  note_.set_text("Asking the server how large the map of this area is...");
  title_.set_text(title);
  title_.select_all();
  update();
  const Rect2D all = manager.dialog_area();
  const int32_t x = (static_cast<int32_t>(all.width) - kWidth) / 2, y = (static_cast<int32_t>(all.height) - kHeight) / 3;
  set_bounds({all.x + (x > 0 ? x : 0), all.y + (y > 0 ? y : 0), static_cast<uint32_t>(kWidth), static_cast<uint32_t>(kHeight)});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus(&title_);
  }
  return true;
}

void MapAreaDialog::set_sizes(const maps::AreaSizes& sizes) {
  UiGuard lock(this);
  if (!showing() || known_) return;
  if (sizes.result != maps::MapResult::Ok) {
    note_.set_text(maps::result_text(sizes.result));
    return;
  }
  uint32_t count = 0;
  int32_t chosen = 0;
  uint64_t before = 0;
  const auto put = [&](uint32_t zoom, StringView what) {
    String size(allocator()), text(allocator());
    // (a detail that adds nothing is no choice)
    if (sizes.bytes[zoom] == before || !format_size(sizes.bytes[zoom], &size) || !format_message(&text, "%1 (%2)", what, size) || detail_.add_item(text) < 0) return;
    before = sizes.bytes[zoom];
    zooms_[count] = zoom;
    if (sizes.bytes[zoom] <= kModest) chosen = static_cast<int32_t>(count);
    ++count;
  };
  for (const Detail& d : kDetails)
    if (d.zoom <= sizes.max_zoom && d.zoom <= maps::kMaxZoom) put(d.zoom, d.text);
  if (count == 0) put(sizes.max_zoom, "Everything there is");
  known_ = count != 0;
  if (known_) detail_.set_selected_index(chosen);
  note_.set_text(!known_                 ? maps::result_text(maps::MapResult::NothingThere)
                 : sizes.max_zoom < 15 ? StringView("The area is large, so not every detail can be had. Show a smaller one to get all of it.")
                                       : StringView("The map of this area will be kept on this computer and work without a network."));
  update();
}

uint32_t MapAreaDialog::max_zoom() const {
  const int32_t i = detail_.selected_index();
  return i >= 0 && static_cast<uint32_t>(i) <= maps::kMaxZoom ? zooms_[i] : 0;
}

void MapAreaDialog::update() {
  detail_.set_enabled(known_);
  download_.set_enabled(known_ && !title_.text().trimmed().empty());
}

void MapAreaDialog::on_title(void* self, Control&) {
  UiGuard lock(static_cast<MapAreaDialog*>(self));
  static_cast<MapAreaDialog*>(self)->update();
}

void MapAreaDialog::on_download(void* self, Control&) {
  MapAreaDialog& d = *static_cast<MapAreaDialog*>(self);
  if (!d.download_.enabled()) return;
  __atomic_store_n(&d.accepted_, true, __ATOMIC_RELEASE);
  d.close();
}

void MapAreaDialog::on_cancel(void* self, Control&) { static_cast<MapAreaDialog*>(self)->close(); }

bool MapAreaDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter && download_.enabled()) {      // (in the text box too)
    download_.click();
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
