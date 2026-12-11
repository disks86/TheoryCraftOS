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
#include "Desktop/RemotePrintDialog.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;
using hardware::Duplex;
using hardware::PaperSize;
using hardware::PaperSource;

namespace {

constexpr struct {
  uint16_t dpi;
  const char* name;
} kQualities[] = {{300, "Draft (300 dpi)"}, {600, "Normal (600 dpi)"}, {1200, "Best (1200 dpi)"}};
// The paper sources, in the order of the list (indexed by PaperSource).
constexpr const char* kSources[] = {"Automatically select", "Tray 1", "Manual feed", "Tray 2"};

}  // namespace

RemotePrintDialog::RemotePrintDialog(allocators::IAllocator& allocator)
    : Frame(allocator),
      paper_row_(allocator),
      orientation_row_(allocator),
      sides_row_(allocator),
      color_row_(allocator),
      quality_row_(allocator),
      source_row_(allocator),
      copies_row_(allocator),
      toner_row_(allocator),
      button_row_(allocator),
      gap_(allocator),
      printer_(allocator),
      paper_label_(allocator),
      orientation_label_(allocator),
      sides_label_(allocator),
      quality_label_(allocator),
      source_label_(allocator),
      copies_label_(allocator),
      paper_(allocator),
      sides_(allocator),
      quality_(allocator),
      source_(allocator),
      portrait_(allocator),
      landscape_(allocator),
      color_(allocator),
      toner_(allocator),
      copies_(allocator),
      ok_(allocator),
      cancel_(allocator),
      title_(allocator) {
  set_title("Printing Preferences");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_padding(Insets::all(8));

  // OK (the default button) and Cancel along the bottom, right-aligned.
  button_row_.set_style(PanelStyle::Transparent);
  button_row_.set_dock(DockStyle::Bottom);
  button_row_.set_size(0, 32);
  button_row_.set_padding(Insets{0, 4, 0, 0});
  cancel_.set_text("Cancel");
  cancel_.set_dock(DockStyle::Right);
  cancel_.set_size(92, 0);
  cancel_.on_click({&RemotePrintDialog::on_cancel, this});
  gap_.set_style(PanelStyle::Transparent);
  gap_.set_dock(DockStyle::Right);
  gap_.set_size(8, 0);
  ok_.set_text("OK");
  ok_.set_dock(DockStyle::Right);
  ok_.set_size(92, 0);
  ok_.set_default(true);
  ok_.on_click({&RemotePrintDialog::on_ok, this});
  button_row_.add(&cancel_);
  button_row_.add(&gap_);
  button_row_.add(&ok_);

  printer_.set_dock(DockStyle::Top);
  printer_.set_size(0, 24);

  struct Row {
    Panel& row;
    Label* label;
    const char* text;
    int32_t height;
  };
  const Row rows[] = {{paper_row_, &paper_label_, "Paper size:", 30},     {orientation_row_, &orientation_label_, "Orientation:", 30},
                      {sides_row_, &sides_label_, "Print on:", 30},        {color_row_, nullptr, nullptr, 26},
                      {quality_row_, &quality_label_, "Quality:", 30},     {source_row_, &source_label_, "Paper source:", 30},
                      {copies_row_, &copies_label_, "Copies:", 30},        {toner_row_, nullptr, nullptr, 26}};
  for (const Row& r : rows) {
    r.row.set_style(PanelStyle::Transparent);
    r.row.set_dock(DockStyle::Top);
    r.row.set_size(0, r.height);
    r.row.set_padding(Insets{0, 2, 0, 2});
    if (r.label) {
      r.label->set_text(r.text);
      r.label->set_dock(DockStyle::Left);
      r.label->set_size(112, 0);
      r.row.add(r.label);
    } else {
      r.row.set_padding(Insets{112, 2, 0, 2});   // a check box lines up with the controls
    }
  }
  paper_.set_dock(DockStyle::Left);
  paper_.set_size(200, 0);
  paper_row_.add(&paper_);
  portrait_.set_text("Portrait");
  portrait_.set_dock(DockStyle::Left);
  portrait_.set_size(100, 0);
  portrait_.set_group(&orientation_group_);
  landscape_.set_text("Landscape");
  landscape_.set_dock(DockStyle::Left);
  landscape_.set_size(120, 0);
  landscape_.set_group(&orientation_group_);
  orientation_row_.add(&portrait_);
  orientation_row_.add(&landscape_);
  sides_.set_dock(DockStyle::Left);
  sides_.set_size(260, 0);
  sides_row_.add(&sides_);
  color_.set_text("Print in color");
  color_.set_dock(DockStyle::Fill);
  color_row_.add(&color_);
  quality_.set_dock(DockStyle::Left);
  quality_.set_size(200, 0);
  quality_row_.add(&quality_);
  source_.set_dock(DockStyle::Left);
  source_.set_size(200, 0);
  for (const char* s : kSources) source_.add_item(s);
  source_row_.add(&source_);
  copies_.set_range(1, 999);
  copies_.set_dock(DockStyle::Left);
  copies_.set_size(84, 0);
  copies_row_.add(&copies_);
  toner_.set_text("Save toner");
  toner_.set_dock(DockStyle::Fill);
  toner_row_.add(&toner_);

  // Top to bottom (Top docks stack in the order added), the buttons last so that Tab reaches them last.
  add(&printer_);
  for (const Row& r : rows) add(&r.row);
  add(&button_row_);
}

bool RemotePrintDialog::show(WindowManager& manager, const network::remote::PrintPrompts::Prompt& prompt, StringView computer, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  prompt_id_ = prompt.id;
  accepted_ = false;
  settings_ = prompt.settings;
  read_only_ = prompt.kind == network::remote::PrintPrompts::Kind::Printer && prompt.read_only;
  const hardware::PrinterInfo& info = prompt.printer;
  const StringView name(prompt.printer_name);

  // The title says what it is for and whose it is: "<printer> Printing Preferences", or "<printer> Properties".
  title_.clear();
  format_message(&title_, prompt.kind == network::remote::PrintPrompts::Kind::Printer ? "%1 Properties" : "%1 Printing Preferences", name);
  set_title(title_.view());
  String line(allocator());
  format_message(&line, "Asked for by %1, printed on this computer", computer);
  printer_.set_text(line.view());

  // What the printer offers, with the setting asked for selected.
  paper_.clear_items();
  paper_count_ = 0;
  int32_t chosen = 0;
  for (uint8_t s = 0; s < static_cast<uint8_t>(PaperSize::Count); ++s) {
    if (info.paper_sizes && !((info.paper_sizes >> s) & 1)) continue;
    papers_[paper_count_] = static_cast<PaperSize>(s);
    if (papers_[paper_count_] == settings_.paper) chosen = static_cast<int32_t>(paper_count_);
    paper_.add_item(hardware::paper_info(static_cast<PaperSize>(s)).name);
    ++paper_count_;
  }
  paper_.set_selected_index(chosen);
  portrait_.set_checked(!settings_.landscape);
  landscape_.set_checked(settings_.landscape);

  sides_.clear_items();
  duplex_count_ = 0;
  duplexes_[duplex_count_++] = Duplex::OneSided;
  sides_.add_item("One side");
  if (info.duplex) {
    duplexes_[duplex_count_++] = Duplex::LongEdge;
    sides_.add_item("Both sides, flip on long edge");
    duplexes_[duplex_count_++] = Duplex::ShortEdge;
    sides_.add_item("Both sides, flip on short edge");
  }
  chosen = 0;
  for (uint32_t i = 0; i < duplex_count_; ++i) chosen = duplexes_[i] == settings_.duplex ? static_cast<int32_t>(i) : chosen;
  sides_.set_selected_index(chosen);

  color_.set_checked(info.color && settings_.color);
  quality_.clear_items();
  dpi_count_ = 0;
  chosen = 0;
  for (const auto& q : kQualities) {
    if (q.dpi > info.max_dpi && dpi_count_ > 0) break;
    dpis_[dpi_count_] = q.dpi;
    if (q.dpi <= settings_.dpi) chosen = static_cast<int32_t>(dpi_count_);
    quality_.add_item(q.name);
    ++dpi_count_;
  }
  quality_.set_selected_index(chosen);
  source_.set_selected_index(static_cast<uint8_t>(settings_.source) < sizeof(kSources) / sizeof(kSources[0]) ? static_cast<int32_t>(settings_.source) : 0);
  copies_.set_value(settings_.copies ? settings_.copies : 1);
  toner_.set_checked(settings_.draft);

  // What does not apply is unavailable: two sides without a duplexer, colour without colour; everything when the printer may not be changed.
  const bool editable = !read_only_;
  paper_.set_enabled(editable && paper_count_ > 1);
  portrait_.set_enabled(editable);
  landscape_.set_enabled(editable);
  sides_.set_enabled(editable && duplex_count_ > 1);
  color_.set_enabled(editable && info.color);
  quality_.set_enabled(editable && dpi_count_ > 1);
  source_.set_enabled(editable);
  copies_.set_enabled(editable);
  toner_.set_enabled(editable);
  ok_.set_text(read_only_ ? "Close" : "OK");
  cancel_.set_visible(!read_only_);

  on_closed(result);
  const Rect2D area = manager.dialog_area();
  const int32_t area_w = static_cast<int32_t>(area.width), area_h = static_cast<int32_t>(area.height);
  const int32_t w = kWidth < area_w ? kWidth : area_w, h = kHeight < area_h ? kHeight : area_h;
  int32_t x = area.x + ((area_w - w) / 2 > 0 ? (area_w - w) / 2 : 0), y = area.y + ((area_h - h) / 3 > 0 ? (area_h - h) / 3 : 0);
  if (prompt.has_position) x = prompt.x, y = prompt.y;
  set_bounds({x, y, static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
  if (prompt.has_position) move_to(x, y);   // (kept on the screen)
  if (!manager.add_window(this, /*modal=*/false)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus(&ok_);   // (as the print dialog: Enter accepts at once; a drop-down with the focus would take Enter to open its list)
  }
  return true;
}

// Where the server put the dialog, but wholly on the screen.
void RemotePrintDialog::move_to(int32_t x, int32_t y) {
  Rect2D b = bounds();
  if (WindowManager* wm = manager()) {
    const Rect2D area = wm->dialog_area();
    const int32_t right = area.x + static_cast<int32_t>(area.width) - static_cast<int32_t>(b.width);
    const int32_t bottom = area.y + static_cast<int32_t>(area.height) - static_cast<int32_t>(b.height);
    x = x > right ? right : x;
    y = y > bottom ? bottom : y;
    x = x < area.x ? area.x : x;
    y = y < area.y ? area.y : y;
  }
  b.x = x;
  b.y = y;
  set_bounds(b);
}

void RemotePrintDialog::gather() {
  if (paper_.selected_index() >= 0 && static_cast<uint32_t>(paper_.selected_index()) < paper_count_) settings_.paper = papers_[paper_.selected_index()];
  if (landscape_.checked() != settings_.landscape) settings_.reverse = false;   // (a new orientation is the plain one)
  settings_.landscape = landscape_.checked();
  if (sides_.selected_index() >= 0 && static_cast<uint32_t>(sides_.selected_index()) < duplex_count_) settings_.duplex = duplexes_[sides_.selected_index()];
  if (color_.enabled()) settings_.color = color_.checked();
  if (quality_.selected_index() >= 0 && static_cast<uint32_t>(quality_.selected_index()) < dpi_count_) settings_.dpi = dpis_[quality_.selected_index()];
  if (source_.selected_index() >= 0 && static_cast<uint32_t>(source_.selected_index()) < sizeof(kSources) / sizeof(kSources[0]))
    settings_.source = static_cast<PaperSource>(source_.selected_index());
  copies_.normalize();
  settings_.copies = static_cast<uint16_t>(copies_.value());
  settings_.draft = toner_.checked();
}

void RemotePrintDialog::on_ok(void* self, Control&) {
  auto* d = static_cast<RemotePrintDialog*>(self);
  if (!d->read_only_) d->gather();
  d->accepted_ = true;
  d->close();
}

void RemotePrintDialog::on_cancel(void* self, Control&) { static_cast<RemotePrintDialog*>(self)->close(); }

bool RemotePrintDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter) {
    ok_.click();
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
