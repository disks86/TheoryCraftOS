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
#include "Desktop/VpnProfileDialog.hpp"
#include "Network/Vpn/WireGuard/WireGuard.hpp"
#include "Desktop/Format.hpp"
#include "Desktop/FileStatus.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Painter.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/ByteText.hpp"

namespace desktop {

using namespace gui;
using network::vpn::VpnProtocol;
using network::vpn::VpnProfile;

namespace {

constexpr int32_t kPad = 12, kGap = 6, kLine = 24, kNote = 18, kLinesHeight = 58, kLabelWidth = 200, kCommandWidth = 86,
                  kCommandHeight = kLine;   // (the buttons beside a field are as tall as it)
constexpr uint32_t kMaxFileBytes = 64 * 1024;

uint32_t protocol_count() { return network::vpn::kVpnProtocolCount; }

// The `index`-th "value=Text" of a Choice field's list; false past the end.
bool choice_at(const VpnField& field, uint32_t index, StringView* value, StringView* text) {
  StringView rest(field.choices);
  for (uint32_t i = 0;; ++i) {
    const uint64_t bar = rest.find('|');
    const StringView item = bar == StringView::npos ? rest : rest.substr(0, bar);
    if (item.empty()) return false;
    if (i == index) {
      const uint64_t equals = item.find('=');
      *value = equals == StringView::npos ? item : item.substr(0, equals);
      *text = equals == StringView::npos ? item : item.substr(equals + 1);
      return true;
    }
    if (bar == StringView::npos) return false;
    rest = rest.substr(bar + 1);
  }
}

bool is_secret(VpnFieldKind kind) { return kind == VpnFieldKind::Secret || kind == VpnFieldKind::SecretFile || kind == VpnFieldKind::KeyPair; }
// A field's label as a name in a message: "Largest packet (MTU):" is "Largest packet (MTU)".
StringView label_name(const VpnField& field) {
  StringView label = StringView(field.label).trimmed();
  return label.size() && label[label.size() - 1] == ':' ? label.substr(0, label.size() - 1) : label;
}

}  // namespace

// --- VpnFieldPage

VpnFieldPage::VpnFieldPage(allocators::IAllocator& allocator) : Panel(allocator), rows_(allocator) {
  set_style(PanelStyle::Transparent);
  // Every row is made now and kept: set_fields() only chooses what each shows, so no control goes away while the window may hold it.
  for (uint32_t i = 0; i < kMaxRows; ++i) {
    UniquePointer<Row> row = UniquePointer<Row>::make(allocator, allocator);
    if (!row || !rows_.push_back(util::move(row))) [[unlikely]] break;
    Row& r = *rows_[rows_.count() - 1];
    r.lines.set_max_length(64 * 1024);
    // (in the order Tab visits them: the label, the control that holds the value, its buttons, then the note under it)
    Control* const parts[] = {&r.label, &r.box, &r.lines, &r.check, &r.choice, &r.browse, &r.clear, &r.note};
    for (Control* part : parts) {
      part->set_visible(false);
      static_cast<void>(add(part));
    }
  }
}

bool VpnFieldPage::set_fields(VpnFieldTable table) {
  UiGuard lock(this);
  if (table.count > rows_.count()) [[unlikely]] return false;
  count_ = table.count;
  for (uint32_t i = 0; i < rows_.count(); ++i) {
    Row& r = *rows_[i];
    Control* const parts[] = {&r.label, &r.box, &r.lines, &r.check, &r.choice, &r.browse, &r.clear, &r.note};
    for (Control* part : parts) part->set_visible(false);
    r.field = i < count_ ? &table.fields[i] : nullptr;
    r.main = nullptr;
    r.height = 0;
    if (!r.field) continue;
    const VpnField& f = *r.field;
    r.label.set_text(f.label);
    r.label.set_visible(f.kind != VpnFieldKind::Check);
    r.box.set_password(false);
    r.box.set_read_only(false);
    r.box.set_max_length(f.max_length);
    r.lines.set_max_length(f.max_length);
    r.browse.set_text(f.kind == VpnFieldKind::KeyPair ? "Generate" : "Browse...");
    r.clear.set_text(is_secret(f.kind) ? "Forget" : "Clear");
    r.height = kLine;
    switch (f.kind) {
      case VpnFieldKind::Text:
      case VpnFieldKind::Number: r.main = &r.box; break;
      case VpnFieldKind::Check:
        r.check.set_text(f.label);
        r.main = &r.check;
        break;
      case VpnFieldKind::Choice: {
        r.choice.clear_items();
        StringView value, text;
        for (uint32_t c = 0; choice_at(f, c, &value, &text); ++c) r.choice.add_item(text);
        r.main = &r.choice;
        break;
      }
      case VpnFieldKind::Lines:
        r.main = &r.lines;
        r.height = kLinesHeight;
        break;
      case VpnFieldKind::Pem:
        r.main = &r.lines;
        r.height = kLinesHeight;
        r.browse.set_visible(true);
        r.clear.set_visible(true);
        break;
      case VpnFieldKind::Secret:
        r.box.set_password(true);
        r.main = &r.box;
        r.clear.set_visible(true);
        r.note.set_visible(true);
        r.height = kLine + kNote;
        break;
      case VpnFieldKind::SecretFile:
        r.main = &r.browse;
        r.browse.set_visible(true);
        r.clear.set_visible(true);
        r.note.set_visible(true);
        r.height = kLine + kNote;
        break;
      case VpnFieldKind::KeyPair:
        r.box.set_password(true);
        r.main = &r.box;
        r.browse.set_visible(true);
        r.clear.set_visible(true);
        r.note.set_visible(true);
        r.height = kLine + kNote;
        break;
    }
    // The type's row says whether the type is weak.
    if (StringView(f.key).equals("$protocol")) {
      r.note.set_visible(true);
      r.height = kLine + kNote;
    }
    r.main->set_visible(true);
  }
  layout();
  invalidate();
  return true;
}

VpnFieldPage::Row* VpnFieldPage::find(StringView key) {
  for (uint32_t i = 0; i < count_; ++i)
    if (StringView(rows_[i]->field->key).equals(key)) return rows_[i].get();
  return nullptr;
}

int32_t VpnFieldPage::content_height() const {
  int32_t height = kPad;
  for (uint32_t i = 0; i < count_; ++i) height += rows_[i]->height + kGap;
  return height;
}

void VpnFieldPage::layout() {
  const int32_t width = static_cast<int32_t>(bounds_.width);
  const int32_t x = kPad + kLabelWidth, right = width - kPad;
  int32_t y = kPad;
  for (uint32_t i = 0; i < count_; ++i) {
    Row& r = *rows_[i];
    const VpnFieldKind kind = r.field->kind;
    const bool buttons = r.browse.visible() || r.clear.visible();
    const int32_t buttons_width = (r.browse.visible() ? kCommandWidth + kGap : 0) + (r.clear.visible() ? kCommandWidth + kGap : 0);
    const int32_t main_height = kind == VpnFieldKind::Lines || kind == VpnFieldKind::Pem ? kLinesHeight : kLine;
    r.label.set_bounds({kPad, y + 4, static_cast<uint32_t>(kLabelWidth - kGap), static_cast<uint32_t>(kNote)});
    if (kind == VpnFieldKind::SecretFile) {
      // No box: the buttons stand where the box would, and the note says what is kept.
      r.browse.set_bounds({x, y, static_cast<uint32_t>(kCommandWidth), static_cast<uint32_t>(kCommandHeight)});
      r.clear.set_bounds({x + kCommandWidth + kGap, y, static_cast<uint32_t>(kCommandWidth), static_cast<uint32_t>(kCommandHeight)});
    } else {
      int32_t main_width = right - x - (buttons ? buttons_width : 0);
      if (kind == VpnFieldKind::Number) main_width = main_width < 90 ? main_width : 90;
      if (main_width < 40) main_width = 40;
      if (r.main) r.main->set_bounds({x, y, static_cast<uint32_t>(main_width), static_cast<uint32_t>(main_height)});
      int32_t bx = x + main_width + kGap;
      if (r.browse.visible()) {
        r.browse.set_bounds({bx, y, static_cast<uint32_t>(kCommandWidth), static_cast<uint32_t>(kCommandHeight)});
        bx += kCommandWidth + kGap;
      }
      if (r.clear.visible()) r.clear.set_bounds({bx, y, static_cast<uint32_t>(kCommandWidth), static_cast<uint32_t>(kCommandHeight)});
    }
    r.note.set_bounds({x, y + main_height + 1, static_cast<uint32_t>(right - x > 0 ? right - x : 0), static_cast<uint32_t>(kNote - 2)});
    y += r.height + kGap;
  }
  Panel::layout();
}

// --- VpnProfileDialog

VpnProfileDialog::VpnProfileDialog(allocators::IAllocator& allocator)
    : Frame(allocator), tabs_(allocator), general_(allocator), sign_in_(allocator), network_(allocator), protocol_(allocator), advanced_page_(allocator),
      advanced_label_(allocator), message_(allocator), advanced_(allocator), ok_(allocator), cancel_(allocator), file_dialog_(allocator), typed_(allocator),
      working_(allocator) {
  set_title("New VPN Connection");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_in_taskbar(false);
  set_padding(Insets::all(kPad));
  advanced_page_.set_style(PanelStyle::Transparent);
  advanced_label_.set_text("Other settings, one \"name=value\" a line:");
  advanced_label_.set_bounds({kPad, kPad, 400, static_cast<uint32_t>(kNote)});
  advanced_.set_max_length(network::vpn::VpnSettings::kMaxValueBytes);
  static_cast<void>(advanced_page_.add(&advanced_label_));
  static_cast<void>(advanced_page_.add(&advanced_));
  ok_.set_text("OK");
  ok_.set_default(true);
  cancel_.set_text("Cancel");
  ok_.on_click(Handler::immediate(&call<&VpnProfileDialog::ok_now>, this));
  cancel_.on_click(Handler::immediate(&call<&VpnProfileDialog::cancel_now>, this));
  file_dialog_.on_closed(Handler());   // (show() gives it its result handler)
  if (!build_pages()) [[unlikely]] message_.set_text("There is not enough memory for this window.");
  // (Tab: the tabs and the page, the message, OK, Cancel)
  Control* const parts[] = {&tabs_, &message_, &ok_, &cancel_};
  for (Control* part : parts) static_cast<void>(add(part));
}

bool VpnProfileDialog::build_pages() {
  if (!general_.set_fields(vpn_general_fields()) || !sign_in_.set_fields(vpn_sign_in_fields()) || !network_.set_fields(vpn_network_fields())) [[unlikely]] return false;
  if (VpnFieldPage::Row* type = general_.find("$protocol")) {
    type->choice.clear_items();
    for (uint32_t i = 0; i < protocol_count(); ++i) type->choice.add_item(network::vpn::protocol_name(static_cast<VpnProtocol>(i)));
    type->choice.on_selection_changed(Handler::immediate(&call<&VpnProfileDialog::protocol_changed>, this));
  }
  tabs_.add_page("General", &general_);
  tabs_.add_page("Sign In", &sign_in_);
  tabs_.add_page("Network", &network_);
  tabs_.add_page("Options", &protocol_);
  tabs_.add_page("Advanced", &advanced_page_);
  wire(general_, 0);
  wire(sign_in_, 1);
  wire(network_, 2);
  wire(protocol_, 3);
  return true;
}

// Gives every row of the page its handlers. Each row has a slot of contexts_ of its own, which says which row a button belongs to.
void VpnProfileDialog::wire(VpnFieldPage& page, uint32_t base) {
  for (uint32_t i = 0; i < page.slot_count() && i < VpnFieldPage::kMaxRows; ++i) {
    RowContext& context = contexts_[base * VpnFieldPage::kMaxRows + i];
    VpnFieldPage::Row& row = page.slot(i);
    context = {this, &row};
    row.browse.on_click(Handler::immediate(&VpnProfileDialog::on_browse, &context));
    row.clear.on_click(Handler::immediate(&VpnProfileDialog::on_clear, &context));
    row.box.on_changed(Handler::immediate(&VpnProfileDialog::on_typed, &context));
  }
}

VpnFieldPage::Row* VpnProfileDialog::field(StringView key) {
  VpnFieldPage* const pages[] = {&general_, &sign_in_, &network_, &protocol_};
  for (VpnFieldPage* page : pages)
    if (VpnFieldPage::Row* row = page->find(key)) return row;
  return nullptr;
}

void VpnProfileDialog::set_file_system(filesystem::IFileSystem* fs) {
  UiGuard lock(this);
  fs_ = fs;
  file_dialog_.set_file_system(fs);
  update_controls();
}

bool VpnProfileDialog::show(WindowManager& manager, network::vpn::IVpnControl& vpn, const VpnProfile& profile,
                            const List<network::vpn::VpnImportedSecret>* imported, Handler result, StringView note) {
  UiGuard lock(&manager);
  if (showing()) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  vpn_ = &vpn;
  saved_id_ = 0;
  needs_vault_ = false;
  browsing_ = nullptr;
  forget_typed();
  if (!working_.assign(profile)) [[unlikely]] return false;
  if (imported)
    for (const network::vpn::VpnImportedSecret& secret : imported->view())
      if (!set_typed(secret.name.view(), secret.value.view(), false)) [[unlikely]] return false;
  String title(allocator());
  if (profile.id == 0 ? !title.assign("New VPN Connection") : !format_message(&title, "%1 Properties", profile.name.view())) [[unlikely]] return false;
  set_title(title.view());
  on_closed(result);
  message_.set_text(note);
  loading_ = true;
  if (VpnFieldPage::Row* type = general_.find("$protocol")) type->choice.set_selected_index(static_cast<int32_t>(working_.protocol));
  loading_ = false;
  if (!protocol_.set_fields(vpn_protocol_fields(working_.protocol))) [[unlikely]] return false;
  static_cast<void>(tabs_.set_page_title(kProtocol, network::vpn::protocol_name(working_.protocol)));
  load_pages();
  fill_advanced();
  tabs_.select_page(kGeneral);
  const Rect2D area = manager.dialog_area();
  const int32_t free_w = static_cast<int32_t>(area.width) - kWidth, free_h = static_cast<int32_t>(area.height) - kHeight;
  set_bounds({area.x + (free_w > 0 ? free_w / 2 : 0), area.y + (free_h > 0 ? free_h / 3 : 0), static_cast<uint32_t>(kWidth), static_cast<uint32_t>(kHeight)});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    if (VpnFieldPage::Row* name = general_.find("$name")) {
      win->set_focus(&name->box);
      name->box.select_all();
    }
  }
  return true;
}

VpnProtocol VpnProfileDialog::protocol() const { return working_.protocol; }

void VpnProfileDialog::choose_protocol(VpnProtocol protocol) {
  UiGuard lock(this);
  if (VpnFieldPage::Row* type = general_.find("$protocol")) type->choice.set_selected_index(static_cast<int32_t>(protocol));
  protocol_changed();
}

// The type was changed: what was typed so far is kept (a field the new type has too keeps its value), and the type's own page follows.
void VpnProfileDialog::protocol_changed() {
  if (loading_) return;
  UiGuard lock(this);
  VpnFieldPage::Row* type = general_.find("$protocol");
  if (!type) return;
  const int32_t index = type->choice.selected_index();
  if (index < 0 || static_cast<uint32_t>(index) >= protocol_count() || static_cast<VpnProtocol>(index) == working_.protocol) return;
  if (!store_pages()) {   // (something cannot be kept as it is: the type stays until it is put right)
    loading_ = true;
    type->choice.set_selected_index(static_cast<int32_t>(working_.protocol));
    loading_ = false;
    return;
  }
  // The port that was the old type's usual one is not what the user chose: it follows the type.
  const VpnProtocol old = working_.protocol;
  if (working_.port == network::vpn::protocol_default_port(old)) working_.port = 0;
  working_.protocol = static_cast<VpnProtocol>(index);
  if (!protocol_.set_fields(vpn_protocol_fields(working_.protocol))) [[unlikely]] {
    message_.set_text("There is not enough memory to show this type's options.");
    return;
  }
  static_cast<void>(tabs_.set_page_title(kProtocol, network::vpn::protocol_name(working_.protocol)));
  load_pages();
  fill_advanced();
  if (Window* win = window()) win->layout();
}

void VpnProfileDialog::load_pages() {
  loading_ = true;
  VpnFieldPage* const pages[] = {&general_, &sign_in_, &network_, &protocol_};
  for (VpnFieldPage* page : pages)
    for (uint32_t i = 0; i < page->row_count(); ++i) load_row(page->row(i));
  loading_ = false;
  update_controls();
}

void VpnProfileDialog::load_row(VpnFieldPage::Row& row) {
  const VpnField& f = *row.field;
  const StringView key(f.key);
  const network::vpn::VpnSettings& settings = working_.settings;
  String number(allocator());
  if (key.equals("$name")) {
    row.box.set_text(working_.name.view());
  } else if (key.equals("$server")) {
    row.box.set_text(working_.server.view());
  } else if (key.equals("$port")) {
    if (working_.port) static_cast<void>(number.append_uint(working_.port));
    row.box.set_text(number.view());
  } else if (key.equals("$protocol")) {
    row.choice.set_selected_index(static_cast<int32_t>(working_.protocol));
  } else {
    switch (f.kind) {
      case VpnFieldKind::Text:
      case VpnFieldKind::Number: row.box.set_text(settings.has(key) ? settings.get(key) : StringView(f.fallback)); break;
      case VpnFieldKind::Check: row.check.set_checked(settings.get_bool(key, StringView(f.fallback).equals("1"))); break;
      case VpnFieldKind::Choice: {
        const StringView want = settings.has(key) ? settings.get(key) : StringView(f.fallback);
        int32_t chosen = -1, fallback = -1;
        StringView value, text;
        for (uint32_t c = 0; choice_at(f, c, &value, &text); ++c) {
          if (value.equals_ignore_case(want)) chosen = static_cast<int32_t>(c);
          if (value.equals(f.fallback)) fallback = static_cast<int32_t>(c);
        }
        row.choice.set_selected_index(chosen >= 0 ? chosen : fallback >= 0 ? fallback : 0);
        break;
      }
      case VpnFieldKind::Lines:
      case VpnFieldKind::Pem: row.lines.set_text(settings.get(key)); break;
      case VpnFieldKind::Secret:
      case VpnFieldKind::KeyPair: {
        const Typed* t = typed(key);
        row.box.set_text(t && !t->forget ? t->value.view() : StringView());
        break;
      }
      case VpnFieldKind::SecretFile: break;
    }
  }
  update_note(row);
}

// One row into working_. Rows of fields the type does not have take their settings away (secrets are kept: Forget is for that).
bool VpnProfileDialog::store_row(VpnFieldPage::Row& row) {
  const VpnField& f = *row.field;
  const StringView key(f.key);
  network::vpn::VpnSettings& settings = working_.settings;
  const bool applies = (f.protocols & vpn_protocol_bit(working_.protocol)) != 0;
  if (key.equals("$name")) {
    if (!working_.name.assign(row.box.text().trimmed())) [[unlikely]] return false;
    return true;
  }
  if (key.equals("$server")) {
    if (!working_.server.assign(row.box.text().trimmed())) [[unlikely]] return false;
    return true;
  }
  if (key.equals("$port")) {
    const StringView text = row.box.text().trimmed();
    uint64_t number = 0;
    if (text.empty()) {
      working_.port = 0;
    } else if (!text.parse_uint(&number) || number == 0 || number > 65535) {
      complain(kGeneral, &row.box, "The port must be a number from 1 to 65535, or empty for the usual one.");
      return false;
    } else {
      working_.port = static_cast<uint16_t>(number);
    }
    return true;
  }
  if (key.equals("$protocol") || is_secret(f.kind)) return true;
  if (!applies) {
    settings.remove(key);
    return true;
  }
  bool good = true;
  switch (f.kind) {
    case VpnFieldKind::Text: good = settings.set(key, row.box.text().trimmed()); break;
    case VpnFieldKind::Number: {
      const StringView text = row.box.text().trimmed();
      uint64_t number = 0;
      if (!text.empty() && !text.parse_uint(&number)) {
        String line(allocator());
        static_cast<void>(format_message(&line, "\"%1\" must be a number, or empty for the usual one.", label_name(f)));
        complain(page_of(row), &row.box, line.view());
        return false;
      }
      good = settings.set(key, text);
      break;
    }
    case VpnFieldKind::Check: good = settings.set_bool(key, row.check.checked()); break;
    case VpnFieldKind::Choice: {
      StringView value, text;
      const int32_t index = row.choice.selected_index();
      good = index >= 0 && choice_at(f, static_cast<uint32_t>(index), &value, &text) ? settings.set(key, value) : true;
      break;
    }
    case VpnFieldKind::Lines:
    case VpnFieldKind::Pem: good = settings.set(key, row.lines.text().trimmed()); break;
    default: break;
  }
  if (!good) [[unlikely]] {
    String line(allocator());
    static_cast<void>(format_message(&line, "\"%1\" is too long or has characters it cannot have.", label_name(f)));
    complain(page_of(row), row.main, line.view());
    return false;
  }
  return true;
}

bool VpnProfileDialog::store_pages() {
  VpnFieldPage* const pages[] = {&general_, &sign_in_, &network_, &protocol_};
  for (VpnFieldPage* page : pages)
    for (uint32_t i = 0; i < page->row_count(); ++i)
      if (!store_row(page->row(i))) return false;
  // Advanced: the settings no page shows are replaced by what its box says.
  network::vpn::VpnSettings other(allocator());
  if (!other.parse(advanced_.text())) {
    complain(kAdvanced, &advanced_, "Each line under Advanced must be a name, \"=\" and a value, and no name may be there twice.");
    return false;
  }
  for (uint32_t i = 0; i < other.count(); ++i)
    if (covered(other.key(i))) {
      String line(allocator());
      static_cast<void>(format_message(&line, "\"%1\" is set on another page. Take it out of Advanced.", other.key(i)));
      complain(kAdvanced, &advanced_, line.view());
      return false;
    }
  // (the uncovered settings go first: their names are collected before any is removed)
  List<String> stale(allocator());
  for (uint32_t i = 0; i < working_.settings.count(); ++i) {
    const StringView key = working_.settings.key(i);
    if (covered(key)) continue;
    String name(allocator());
    if (!name.assign(key) || !stale.push_back(util::move(name))) [[unlikely]] return false;
  }
  for (const String& key : stale.view()) working_.settings.remove(key.view());
  for (uint32_t i = 0; i < other.count(); ++i)
    if (!working_.settings.set(other.key(i), other.value(i))) [[unlikely]] {
      complain(kAdvanced, &advanced_, "There are too many settings, or one is too long.");
      return false;
    }
  return true;
}

// The settings no field shows, for the Advanced page.
void VpnProfileDialog::fill_advanced() {
  network::vpn::VpnSettings other(allocator());
  for (uint32_t i = 0; i < working_.settings.count(); ++i)
    if (!covered(working_.settings.key(i))) static_cast<void>(other.set(working_.settings.key(i), working_.settings.value(i)));
  String text(allocator());
  static_cast<void>(other.serialize(&text));
  advanced_.set_text(text.view());
}

bool VpnProfileDialog::covered(StringView key) const {
  const VpnFieldPage* const pages[] = {&general_, &sign_in_, &network_, &protocol_};
  for (const VpnFieldPage* page : pages)
    if (const_cast<VpnFieldPage*>(page)->find(key)) return true;
  return false;
}

void VpnProfileDialog::update_controls() {
  const uint16_t bit = vpn_protocol_bit(working_.protocol);
  VpnFieldPage* const pages[] = {&general_, &sign_in_, &network_, &protocol_};
  for (VpnFieldPage* page : pages)
    for (uint32_t i = 0; i < page->row_count(); ++i) {
      VpnFieldPage::Row& row = page->row(i);
      const VpnField& f = *row.field;
      const bool applies = (f.protocols & bit) != 0;
      Control* const parts[] = {&row.label, &row.box, &row.lines, &row.check, &row.choice, &row.note};
      for (Control* part : parts) part->set_enabled(applies);
      const bool files = fs_ != nullptr;
      const bool secret = is_secret(f.kind);
      const Typed* t = secret ? typed(f.key) : nullptr;
      switch (f.kind) {
        case VpnFieldKind::Pem:
          row.browse.set_enabled(applies && files);
          row.clear.set_enabled(applies);
          break;
        case VpnFieldKind::SecretFile:
          row.browse.set_enabled(applies && files);
          row.clear.set_enabled(applies && ((t && !t->forget) || (saved_secret(f.key) && !(t && t->forget))));
          break;
        case VpnFieldKind::KeyPair:
          row.browse.set_enabled(applies && vpn_ != nullptr);
          row.clear.set_enabled(applies && ((t && !t->forget) || (saved_secret(f.key) && !(t && t->forget))));
          break;
        case VpnFieldKind::Secret:
          row.clear.set_enabled(applies && ((t && !t->forget) || (saved_secret(f.key) && !(t && t->forget))));
          break;
        default: break;
      }
    }
}

// What the note under a row says: for a secret, whether one is kept; for the type, whether it is weak.
void VpnProfileDialog::update_note(VpnFieldPage::Row& row) {
  const VpnField& f = *row.field;
  const StringView key(f.key);
  String text(allocator());
  if (key.equals("$protocol")) {
    if (network::vpn::protocol_is_weak(working_.protocol)) static_cast<void>(text.assign("PPTP's encryption can be broken. Use it only with a server that offers nothing else."));
  } else if (is_secret(f.kind)) {
    const Typed* t = typed(key);
    const bool saved = saved_secret(key);
    if (t && t->forget) {
      static_cast<void>(text.assign("The saved one is forgotten when you choose OK."));
    } else if (t && f.kind == VpnFieldKind::KeyPair) {
      String open(allocator());
      if (vpn_ && vpn_->public_key(working_.protocol, t->value.view(), &open)) static_cast<void>(format_message(&text, "Public key: %1", open.view()));
      else static_cast<void>(text.assign("This is not a key of this type."));
    } else if (t) {
      static_cast<void>(text.assign(f.kind == VpnFieldKind::SecretFile ? "A key was read. It is saved when you choose OK." : "It is saved when you choose OK."));
    } else if (saved) {
      static_cast<void>(text.assign(f.kind == VpnFieldKind::SecretFile ? "A key is saved. Browse for another one to replace it." : "One is saved. Type another one to replace it."));
    } else {
      static_cast<void>(text.assign(f.kind == VpnFieldKind::KeyPair ? "None is saved. Type one, or choose Generate to make one." : "None is saved: it is asked for when you connect."));
    }
  }
  if (!row.note.text().equals(text.view())) row.note.set_text(text.view());
}

VpnProfileDialog::Page VpnProfileDialog::page_of(const VpnFieldPage::Row& row) {
  const StringView key(row.field ? row.field->key : "");
  return sign_in_.find(key) == &row ? kSignIn : network_.find(key) == &row ? kNetwork : protocol_.find(key) == &row ? kProtocol : kGeneral;
}

void VpnProfileDialog::complain(Page page, Control* control, StringView text) {
  message_.set_text(text);
  tabs_.select_page(static_cast<int32_t>(page));
  if (Window* win = window())
    if (control) win->set_focus(control);
}

VpnProfileDialog::Typed* VpnProfileDialog::typed(StringView name) {
  for (Typed& t : typed_.view())
    if (t.name.view().equals(name)) return &t;
  return nullptr;
}

bool VpnProfileDialog::set_typed(StringView name, StringView value, bool forget) {
  Typed* t = typed(name);
  if (!t) {
    if (value.empty() && !forget) return true;
    if (!typed_.push_back(Typed(allocator()))) [[unlikely]] return false;
    t = &typed_[typed_.count() - 1];
    if (!t->name.assign(name)) [[unlikely]] return false;
  }
  t->value.wipe();
  t->forget = forget;
  if (!forget && value.empty()) {   // (nothing typed any more: as if nothing had been)
    for (uint64_t i = 0; i < typed_.count(); ++i)
      if (&typed_[i] == t) {
        typed_.remove_at(i);
        break;
      }
    return true;
  }
  return t->value.assign(value);
}

void VpnProfileDialog::forget_typed() {
  for (Typed& t : typed_.view()) t.value.wipe();
  typed_.clear();
}

bool VpnProfileDialog::saved_secret(StringView name) const { return vpn_ && working_.id != 0 && vpn_->has_secret(working_.id, name); }

void VpnProfileDialog::on_typed(void* context, Control&) {
  auto* c = static_cast<RowContext*>(context);
  if (c->row) c->dialog->typed_changed(*c->row);
}

void VpnProfileDialog::on_browse(void* context, Control&) {
  auto* c = static_cast<RowContext*>(context);
  if (c->row) c->dialog->browse(*c->row);
}

void VpnProfileDialog::on_clear(void* context, Control&) {
  auto* c = static_cast<RowContext*>(context);
  if (c->row) c->dialog->clear(*c->row);
}

// A secret's box changed: what it holds now is what is saved on OK.
void VpnProfileDialog::typed_changed(VpnFieldPage::Row& row) {
  if (loading_ || !row.field || !is_secret(row.field->kind)) return;
  UiGuard lock(this);
  const StringView text = row.field->kind == VpnFieldKind::KeyPair ? row.box.text().trimmed() : row.box.text();
  if (!set_typed(row.field->key, text, false)) [[unlikely]] message_.set_text("There is not enough memory to keep what was typed.");
  update_note(row);
  update_controls();
}

void VpnProfileDialog::browse(VpnFieldPage::Row& row) {
  UiGuard lock(this);
  if (!row.field || !manager()) return;
  if (row.field->kind == VpnFieldKind::KeyPair) {   // Generate
    String secret(allocator()), open(allocator());
    if (!vpn_ || !vpn_->generate_key_pair(working_.protocol, &secret, &open)) {
      message_.set_text("A key could not be made.");
      return;
    }
    row.box.set_text(secret.view());   // (on_changed keeps it)
    secret.wipe();
    return;
  }
  static constexpr FileDialog::Filter kCertificates[] = {{"Certificates", "pem;crt;cer"}, {"All files", "*"}};
  static constexpr FileDialog::Filter kKeys[] = {{"Keys", "pem;key"}, {"All files", "*"}};
  const bool key = row.field->kind == VpnFieldKind::SecretFile;
  browsing_ = &row;
  static_cast<void>(file_dialog_.show(*manager(), FileDialog::Mode::Open, key ? "Choose the Private Key" : "Choose the Certificate", key ? kKeys : kCertificates, 2,
                                      filesystem::layout::kDocuments, {&call<&VpnProfileDialog::file_picked>, this}));
}

void VpnProfileDialog::file_picked() {
  UiGuard lock(this);
  VpnFieldPage::Row* row = browsing_;
  browsing_ = nullptr;
  if (!row || !row->field || !file_dialog_.accepted() || !fs_) return;
  const StringView path = file_dialog_.selected_path();
  UniquePointer<filesystem::IFile> file;
  filesystem::Status status = fs_->open_file(path, filesystem::OpenMode::Read, &file);
  ByteBuffer bytes(allocator());
  if (status == filesystem::Status::Ok && (file->size() == 0 || file->size() > kMaxFileBytes)) status = filesystem::Status::Corrupt;
  if (status == filesystem::Status::Ok) {
    uint64_t got = 0;
    if (!bytes.put_zeros(file->size())) [[unlikely]] status = filesystem::Status::OutOfMemory;
    else status = file->read(0, bytes.writable_view(), &got);
    if (status == filesystem::Status::Ok && got != bytes.size()) status = filesystem::Status::Corrupt;
  }
  String line(allocator());
  if (status != filesystem::Status::Ok) {
    static_cast<void>(describe_failure(&line, "\"%1\" could not be read because %2.", path, status));
    message_.set_text(line.view());
  } else {
    const StringView text = bytes_as_text(bytes.view());
    if (!text.contains("-----BEGIN ")) {
      static_cast<void>(format_message(&line, row->field->kind == VpnFieldKind::SecretFile ? "\"%1\" does not hold a private key in PEM form." : "\"%1\" does not hold a certificate in PEM form.", path));
      message_.set_text(line.view());
    } else if (row->field->kind == VpnFieldKind::SecretFile) {
      if (!set_typed(row->field->key, text, false)) [[unlikely]] message_.set_text("There is not enough memory to keep the key.");
      update_note(*row);
      update_controls();
    } else {
      row->lines.set_text(text);
    }
  }
  bytes.writable_view().fill(0);   // (it may have been a key)
  if (Window* win = window()) win->set_focus(row->main ? row->main : &ok_);
}

void VpnProfileDialog::clear(VpnFieldPage::Row& row) {
  UiGuard lock(this);
  if (!row.field) return;
  if (row.field->kind == VpnFieldKind::Pem) {
    row.lines.set_text(StringView());
    return;
  }
  // Forget: what was typed goes, and the saved one goes on OK.
  loading_ = true;
  row.box.set_text(StringView());
  loading_ = false;
  if (!set_typed(row.field->key, StringView(), saved_secret(row.field->key))) [[unlikely]] message_.set_text("There is not enough memory.");
  update_note(row);
  update_controls();
}

bool VpnProfileDialog::save() {
  UiGuard lock(this);
  if (!vpn_ || !store_pages()) return false;
  needs_vault_ = false;
  // WireGuard: a preshared key typed in uses it (the setting says whether the vault holds one).
  if (working_.protocol == network::vpn::VpnProtocol::WireGuard)
    for (const Typed& t : typed_.view())
      if (t.name.view().equals(network::vpn::secrets::kPresharedKey) && !t.forget && !t.value.empty() &&
          !working_.settings.set_bool(network::vpn::wireguard_keys::kPresharedKey, true)) [[unlikely]]
        return false;
  const char* why = nullptr;
  if (!network::vpn::valid_profile(working_, &why)) {
    VpnFieldPage::Row* row = general_.find(working_.name.empty() ? "$name" : "$server");
    complain(kGeneral, row ? row->main : nullptr, why ? StringView(why) : StringView("The connection cannot be saved as it is."));
    return false;
  }
  bool sealing = false;
  for (const Typed& t : typed_.view()) sealing |= !t.forget;
  if (sealing && !vpn_->vault_unlocked()) {
    needs_vault_ = true;
    message_.set_text("Your master password is needed to save the secrets.");
    vault_needed_(*this);
    return false;
  }
  if (working_.id == 0) {
    const uint32_t id = vpn_->add_profile(working_, &why);
    if (!id) {
      complain(kGeneral, nullptr, why ? StringView(why) : StringView("The connection could not be saved."));
      return false;
    }
    working_.id = id;   // (from now on a second OK changes it rather than adding another)
  } else if (!vpn_->update_profile(working_, &why)) {
    complain(kGeneral, nullptr, why ? StringView(why) : StringView("The connection could not be saved."));
    return false;
  }
  bool good = true;
  for (const Typed& t : typed_.view()) good &= t.forget ? vpn_->forget_secret(working_.id, t.name.view()) : vpn_->store_secret(working_.id, t.name.view(), t.value.view());
  if (!good) {
    message_.set_text("The connection was saved, but not every secret could be.");
    return false;
  }
  forget_typed();
  saved_id_ = working_.id;
  return true;
}

void VpnProfileDialog::save_again() {
  UiGuard lock(this);
  if (showing() && needs_vault_) ok_now();
}

void VpnProfileDialog::ok_now() {
  if (!save()) return;
  __atomic_store_n(&accepted_, true, __ATOMIC_RELEASE);
  close();
}

void VpnProfileDialog::cancel_now() {
  forget_typed();
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  close();
}

bool VpnProfileDialog::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  if (args.usage == key::kEnter || args.usage == key::kKeypadEnter) {
    // A box of several lines takes Enter itself: there is no default button while it has the keyboard.
    if (advanced_.focused()) return Frame::on_key(args);
    VpnFieldPage* const pages[] = {&general_, &sign_in_, &network_, &protocol_};
    for (VpnFieldPage* page : pages)
      for (uint32_t i = 0; i < page->row_count(); ++i) {
        VpnFieldPage::Row& row = page->row(i);
        if (row.lines.focused()) return Frame::on_key(args);
        if (row.browse.focused() || row.clear.focused()) {
          (row.browse.focused() ? row.browse : row.clear).click();
          return true;
        }
      }
    (cancel_.focused() ? cancel_ : ok_).click();
    return true;
  }
  return Frame::on_key(args);
}

void VpnProfileDialog::layout() {
  const Rect2D client = client_rect();
  const int32_t width = static_cast<int32_t>(client.width), height = static_cast<int32_t>(client.height);
  const int32_t buttons_y = client.y + height - kCommandHeight;
  tabs_.set_bounds({client.x, client.y, static_cast<uint32_t>(width), static_cast<uint32_t>(height - kCommandHeight - kGap - kNote - kGap > 0 ? height - kCommandHeight - kGap - kNote - kGap : 0)});
  message_.set_bounds({client.x, buttons_y - kGap - kNote, static_cast<uint32_t>(width), static_cast<uint32_t>(kNote)});
  // OK, then Cancel, at the bottom right, the same width.
  cancel_.set_bounds({client.x + width - kCommandWidth, buttons_y, static_cast<uint32_t>(kCommandWidth), static_cast<uint32_t>(kCommandHeight)});
  ok_.set_bounds({client.x + width - 2 * kCommandWidth - kGap, buttons_y, static_cast<uint32_t>(kCommandWidth), static_cast<uint32_t>(kCommandHeight)});
  const Rect2D page = tabs_.page_rect();
  advanced_.set_bounds({kPad, kPad + kNote + 4, static_cast<uint32_t>(page.width > 2 * kPad ? page.width - 2 * kPad : 0),
                        static_cast<uint32_t>(page.height > 2 * kPad + kNote + 4 ? page.height - 2 * kPad - kNote - 4 : 0)});
  Frame::layout();
}

}  // namespace desktop
