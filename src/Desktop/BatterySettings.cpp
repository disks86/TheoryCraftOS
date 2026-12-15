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

#include "Desktop/BatterySettings.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {
constexpr int32_t kLabelWidth = 170;

void row(Panel& panel, Label& label, const char* text) {
  panel.set_style(PanelStyle::Transparent);
  panel.set_size(0, 28);
  panel.set_padding({0, 3, 0, 3});
  label.set_text(text);
  label.set_dock(DockStyle::Left);
  label.set_size(kLabelWidth, 0);
  panel.add(&label);
}
}  // namespace

BatterySettings::BatterySettings(allocators::IAllocator& allocator)
    : Frame(allocator),
      body_(allocator),
      charge_row_(allocator),
      charge_line_row_(allocator),
      indent_(allocator),
      stop_row_(allocator),
      stop_gap_(allocator),
      gap_(allocator),
      filler_(allocator),
      charge_label_(allocator),
      charge_(allocator),
      stop_label_(allocator),
      percent_label_(allocator),
      note_(allocator),
      source_(allocator),
      status_(allocator),
      meter_(allocator),
      limit_check_(allocator),
      stop_(allocator),
      buttons_(allocator),
      spacer_(allocator),
      gap_a_(allocator),
      gap_b_(allocator),
      ok_button_(allocator),
      cancel_button_(allocator),
      apply_button_(allocator),
      text_(allocator) {
  set_title("Battery Settings");
  set_bounds({150, 90, 540, 270});
  set_padding(Insets::all(8));
  set_minimize_enabled(false);   // a secondary frame: no Minimize or Maximize
  set_maximize_enabled(false);

  // The charge: a meter (red when nearly empty, green when well charged; the line under it says the same in words).
  row(charge_row_, charge_label_, "Charge:");
  meter_.set_range(0, 100);
  meter_.set_zones(ZoneDirection::LowIsBad, 15, 40);
  meter_.set_dock(DockStyle::Fill);
  charge_row_.add(&meter_);
  charge_line_row_.set_style(PanelStyle::Transparent);   // (the line in words, under the meter)
  charge_line_row_.set_size(0, 22);
  indent_.set_style(PanelStyle::Transparent);
  indent_.set_dock(DockStyle::Left);
  indent_.set_size(kLabelWidth, 0);
  charge_.set_dock(DockStyle::Fill);
  charge_line_row_.add(&indent_);
  charge_line_row_.add(&charge_);
  gap_.set_style(PanelStyle::Transparent);
  gap_.set_size(0, 10);

  // The limit.
  limit_check_.set_text("Limit charging to protect the battery");
  limit_check_.set_size(0, 26);
  limit_check_.on_changed(Handler::immediate(&BatterySettings::on_changed, this));
  row(stop_row_, stop_label_, "Stop charging at:");
  stop_.set_dock(DockStyle::Left);
  stop_.set_size(70, 0);
  stop_.on_value_changed(Handler::immediate(&BatterySettings::on_changed, this));
  percent_label_.set_text("%");
  percent_label_.set_dock(DockStyle::Fill);
  stop_gap_.set_style(PanelStyle::Transparent);
  stop_gap_.set_dock(DockStyle::Left);
  stop_gap_.set_size(6, 0);
  stop_row_.add(&stop_);
  stop_row_.add(&stop_gap_);
  stop_row_.add(&percent_label_);
  note_.set_size(0, 22);
  source_.set_size(0, 22);
  status_.set_size(0, 22);
  filler_.set_style(PanelStyle::Transparent);
  filler_.set_dock(DockStyle::Fill);

  // OK (the default button: Enter), Cancel and Apply at the right.
  buttons_.set_size(0, 30);
  spacer_.set_style(PanelStyle::Transparent);
  spacer_.set_dock(DockStyle::Fill);
  ok_button_.set_text("OK");
  ok_button_.set_size(80, 0);
  ok_button_.set_default(true);
  ok_button_.on_click({&BatterySettings::on_ok, this});
  cancel_button_.set_text("Cancel");
  cancel_button_.set_size(80, 0);
  cancel_button_.on_click({&BatterySettings::on_cancel, this});
  apply_button_.set_text("Apply");
  apply_button_.set_size(80, 0);
  apply_button_.on_click({&BatterySettings::on_apply, this});
  Panel* const gaps[] = {&gap_a_, &gap_b_};
  for (Panel* gap : gaps) {
    gap->set_style(PanelStyle::Transparent);
    gap->set_size(6, 0);
  }
  buttons_.add(&spacer_);
  buttons_.add(&ok_button_);
  buttons_.add(&gap_a_);
  buttons_.add(&cancel_button_);
  buttons_.add(&gap_b_);
  buttons_.add(&apply_button_);

  body_.set_dock(DockStyle::Fill);   // (reading order is Tab order: the check box, the spin box, then the buttons)
  Control* const parts[] = {&charge_row_, &charge_line_row_, &gap_, &limit_check_, &stop_row_, &note_, &source_, &status_, &filler_, &buttons_};
  for (Control* part : parts) body_.add(part);
  add(&body_);
  reload();
}

void BatterySettings::set_battery(IBatterySettings* battery) {
  UiGuard lock(this);
  battery_ = battery;
  reload();
}

void BatterySettings::reload() {
  const TaskBattery battery = battery_ ? battery_->status() : TaskBattery();   // (firmware reads: before the window's lock)
  const BatteryChargeLimit limit = battery_ ? battery_->charge_limit() : BatteryChargeLimit();
  UiGuard lock(this);
  limit_ = limit;
  status_.set_text(StringView());
  show_charge(battery);
  show_limit();
}

void BatterySettings::update() {
  if (!battery_) return;
  const TaskBattery battery = battery_->status();
  UiGuard lock(this);
  show_charge(battery);
}

void BatterySettings::show_charge(const TaskBattery& battery) {
  if (!battery_charge_text(battery, &text_)) [[unlikely]] text_.clear();
  if (!battery.present) text_.assign("No battery");
  else if (text_.empty()) text_.assign("The charge is not known.");
  meter_.set_level(battery.present && battery.percent > 0 ? (battery.percent > 100 ? 100 : battery.percent) : 0);
  charge_.set_text(text_.view());
}

// The controls as the firmware has the limit now.
void BatterySettings::show_limit() {
  const BatteryChargeLimit& l = limit_;
  stop_.set_range(l.minimum, 99);
  limit_check_.set_checked(l.available && l.known && l.limited);
  stop_.set_value(l.known && l.limited && l.percent < 100 ? l.percent : kDefaultLimit);
  stop_row_.set_visible(!l.available || l.takes_percent);
  if (!battery_ || !l.available) {
    note_.set_text("This computer's firmware has no charge limit.");
    source_.set_text(StringView());
  } else {
    note_.set_text(l.takes_percent ? "A battery kept below full while plugged in lasts longer."
                                   : "The firmware chooses where charging stops (60 to 80%, depending on the model).");
    format_message(&text_, "The charge limit is kept by the %1 firmware.", l.source);
    source_.set_text(text_.view());
  }
  update_controls();
}

uint8_t BatterySettings::wanted() const {
  if (!limit_check_.checked()) return 100;
  if (!limit_.takes_percent) return kDefaultLimit;   // (on: any value below 100)
  const int32_t value = stop_.value();
  return static_cast<uint8_t>(value < limit_.minimum ? limit_.minimum : value > 99 ? 99 : value);
}

bool BatterySettings::pending() const {
  if (!battery_ || !limit_.available) return false;
  const bool on = limit_check_.checked();
  if (!limit_.known) return true;                    // (anything chosen is news to a firmware that cannot be read)
  if (on != limit_.limited) return true;
  return on && limit_.takes_percent && wanted() != limit_.percent;
}

void BatterySettings::update_controls() {
  const bool available = battery_ && limit_.available;
  limit_check_.set_enabled(available);
  stop_label_.set_enabled(available && limit_check_.checked());
  stop_.set_enabled(available && limit_check_.checked());
  percent_label_.set_enabled(available && limit_check_.checked());
  apply_button_.set_enabled(pending() && !asking_);   // (nothing to apply: unavailable)
}

bool BatterySettings::apply() {
  if (!battery_ || !limit_.available) [[unlikely]] return false;
  const uint8_t percent = wanted();
  if (!battery_->set_charge_limit(percent)) [[unlikely]] {
    UiGuard lock(this);
    status_.set_text("The firmware did not accept the charge limit. Try another value.");
    if (Window* w = window()) w->set_focus(&limit_check_);
    update_controls();
    return false;
  }
  reload();
  return true;
}

void BatterySettings::on_changed(void* self, Control&) {
  auto* s = static_cast<BatterySettings*>(self);
  s->status_.set_text(StringView());
  s->update_controls();
}

void BatterySettings::on_ok(void* self, Control&) {
  auto* s = static_cast<BatterySettings*>(self);
  if (s->asking_) return;
  if (s->pending() && !s->apply()) return;   // (refused: the window stays, saying why)
  s->close();
}

void BatterySettings::on_cancel(void* self, Control&) {
  auto* s = static_cast<BatterySettings*>(self);
  if (s->asking_) return;
  s->show_limit();   // (what was not applied is dropped)
  s->close();
}

void BatterySettings::on_apply(void* self, Control&) {
  auto* s = static_cast<BatterySettings*>(self);
  if (!s->asking_ && s->pending()) (void)s->apply();
}

bool BatterySettings::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {   // (a focused button takes Enter itself)
    ok_button_.click();
    return true;
  }
  if (args.usage == hardware::key::kEscape) {
    cancel_button_.click();
    return true;
  }
  return Frame::on_key(args);
}

// The close button is not Cancel: with a limit that was not applied it asks what to do with it.
bool BatterySettings::close_requested() {
  if (asking_) return false;
  if (!pending() || !confirm_ || !manager()) return true;
  confirm_->set_texts("Battery Settings", "Apply the new charge limit?", "It has not been applied yet.", "Apply", "Cancel");
  confirm_->set_alternate("Don't Apply");
  confirm_->on_result({&BatterySettings::on_confirm_result, this});
  asking_ = true;
  if (!confirm_->show(*manager())) {
    asking_ = false;
    return true;
  }
  update_controls();
  return false;
}

void BatterySettings::on_confirm_result(void* self, Control&) {
  auto* s = static_cast<BatterySettings*>(self);
  if (!s->asking_) return;
  s->asking_ = false;
  const MessageDialog::Choice choice = s->confirm_ ? s->confirm_->choice() : MessageDialog::Choice::Decline;
  if (choice == MessageDialog::Choice::Accept) on_ok(self, *s);              // apply, then close
  else if (choice == MessageDialog::Choice::Alternate) on_cancel(self, *s);  // close without applying
  else s->update_controls();                                                 // (Cancel: the window stays, the choice too)
}

}  // namespace desktop
