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

#include "Desktop/BatteryTrayIcon.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Painter.hpp"
#include "Gui/Theme.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {
// The bolt drawn across a charging battery (bit x of row y), from the top right to the bottom left.
constexpr uint16_t kBolt[16] = {0, 0, 0, 0x0100, 0x0180, 0x00C0, 0x0060, 0x03F0, 0x01F8, 0x00C0, 0x0060, 0x0030, 0x0010, 0, 0, 0};
constexpr int32_t kBodyLeft = 0, kBodyTop = 4, kBodyWidth = 14, kBodyHeight = 8;   // the outline; the knob is right of it
constexpr int32_t kFillLeft = 2, kFillTop = 6, kFillWidth = 10, kFillHeight = 4;   // inside, one pixel of space all round

uint16_t span(int32_t left, int32_t width) { return static_cast<uint16_t>(((1u << width) - 1u) << left); }
}  // namespace

BatteryTrayIcon::Picture BatteryTrayIcon::picture(const TaskBattery& battery) {
  Picture p;
  // The outline: the top and bottom edges, the two sides, and the knob (two pixels wide, four high) at the right.
  p.rows[kBodyTop] = p.rows[kBodyTop + kBodyHeight - 1] = span(kBodyLeft, kBodyWidth);
  for (int32_t y = kBodyTop + 1; y < kBodyTop + kBodyHeight - 1; ++y) p.rows[y] = span(kBodyLeft, 1) | span(kBodyLeft + kBodyWidth - 1, 1);
  for (int32_t y = kBodyTop + 2; y < kBodyTop + kBodyHeight - 2; ++y) p.rows[y] |= span(kBodyLeft + kBodyWidth, 2);
  if (battery.percent < 0) {
    // Not known: a bar across the inside, from corner to corner of the fill.
    for (int32_t i = 0; i < kFillHeight; ++i) p.rows[kFillTop + i] |= span(kFillLeft + kFillWidth - 3 - i * 2, 3);
    return p;
  }
  const int32_t percent = battery.percent > 100 ? 100 : battery.percent;
  int32_t filled = (percent * kFillWidth + 50) / 100;
  filled = percent > 0 && filled == 0 ? 1 : filled;   // (anything at all left shows as a sliver)
  if (filled > 0)
    for (int32_t y = kFillTop; y < kFillTop + kFillHeight; ++y) p.rows[y] |= span(kFillLeft, filled);
  if (battery.state == ChargeState::Charging) {
    // The bolt in ink with a pixel of clear space round it, so that it stands out from the fill and the outline it crosses.
    for (int32_t y = 0; y < 16; ++y) {
      uint32_t near = kBolt[y];
      if (y > 0) near |= kBolt[y - 1];
      if (y < 15) near |= kBolt[y + 1];
      const uint16_t halo = static_cast<uint16_t>(near | (near << 1) | (near >> 1));
      p.rows[y] = static_cast<uint16_t>((p.rows[y] & ~halo) | kBolt[y]);
    }
  }
  return p;
}

void BatteryTrayIcon::set_status(const TaskBattery& battery, const BatteryChargeLimit& limit) {
  UiGuard lock(this);
  const bool changed = battery.present != battery_.present || battery.percent != battery_.percent || battery.state != battery_.state;
  battery_ = battery;
  if (changed) invalidate();
  String charge(allocator()), text(allocator()), stop(allocator());
  if (!battery_charge_text(battery, &charge)) [[unlikely]] return;
  if (!battery.present) {
    text.assign("Battery: not present");
  } else if (charge.empty()) {
    text.assign("Battery: charge not known");
  } else if (limit.available && limit.known && limit.limited && limit.takes_percent) {
    stop.append_uint(limit.percent);
    format_message(&text, "Battery: %1 (charging stops at %2%)", charge.view(), stop.view());
  } else if (limit.available && limit.known && limit.limited) {
    format_message(&text, "Battery: %1 (charge limit on)", charge.view());
  } else {
    format_message(&text, "Battery: %1", charge.view());
  }
  if (hint_.view().equals(text.view())) return;
  if (!hint_.assign(text.view())) [[unlikely]] hint_.clear();
  fire(hint_changed_);   // (a tooltip that is showing follows it)
}

void BatteryTrayIcon::click() {
  UiGuard lock(this);
  if (enabled()) fire(click_);
}

void BatteryTrayIcon::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, pressed_ ? t.light : t.face);
  if (pressed_) painter.bevel(all, true);
  const uint32_t ink = enabled() ? t.text : t.disabled_text;
  const int32_t x = (static_cast<int32_t>(bounds_.width) - 16) / 2 + (pressed_ ? 1 : 0), y = (static_cast<int32_t>(bounds_.height) - 16) / 2 + (pressed_ ? 1 : 0);
  const Picture p = picture(battery_);
  for (int32_t row = 0; row < 16; ++row) {
    uint32_t bits = p.rows[row];
    while (bits) {   // each run of ink in the row is one fill
      const int32_t start = __builtin_ctz(bits);
      const uint32_t from_start = bits >> start;
      const int32_t length = (~from_start == 0u) ? 32 - start : __builtin_ctz(~from_start);
      painter.fill({x + start, y + row, static_cast<uint32_t>(length), 1}, ink);
      bits &= ~(((length >= 32 ? 0u : (1u << length)) - 1u) << start);
    }
  }
  if (focused() && bounds_.width > 4 && bounds_.height > 4) painter.focus_frame({2, 2, bounds_.width - 4, bounds_.height - 4});
}

void BatteryTrayIcon::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left) return;
  held_ = pressed_ = true;
  invalidate();
}

void BatteryTrayIcon::on_mouse_move(const MouseArgs& args) {
  const bool now = held_ && inside(args);
  if (now == pressed_) return;
  pressed_ = now;
  invalidate();
}

void BatteryTrayIcon::on_mouse_up(const MouseArgs& args) {
  const bool fire_it = held_ && args.button == MouseButton::Left && inside(args);
  held_ = pressed_ = false;
  invalidate();
  if (fire_it) click();
}

bool BatteryTrayIcon::on_key(const KeyArgs& args) {
  if (args.usage != hardware::key::kSpace && args.usage != hardware::key::kEnter && args.usage != hardware::key::kKeypadEnter) return false;
  click();
  return true;
}

void BatteryTrayIcon::on_mouse_enter() {
  hovering_ = true;
  fire(hint_changed_);
}

void BatteryTrayIcon::on_mouse_leave() {
  hovering_ = false;
  if (held_ && pressed_) {
    pressed_ = false;
    invalidate();
  }
  fire(hint_changed_);
}

void BatteryTrayIcon::on_focus_changed(bool) {
  invalidate();
  fire(hint_changed_);
}

void BatteryTrayIcon::describe(gui::ControlDescription* out) const {
  out->is("icon", hint_);
}

}  // namespace desktop
