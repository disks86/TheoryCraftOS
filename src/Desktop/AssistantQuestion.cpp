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

#include "Desktop/AssistantQuestion.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {
constexpr int32_t kMargin = 12, kGap = 10, kWide = 104, kHigh = 28;      // (of a button)
}  // namespace

AssistantQuestion::AssistantQuestion(allocators::IAllocator& allocator) : Frame(allocator), text_(allocator), allow_(allocator), refuse_(allocator) {
  set_title("Assistant");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  allow_.set_text("Allow");
  refuse_.set_text("Don't Allow");
  refuse_.set_default(true);
  allow_.on_click(Handler::immediate(&AssistantQuestion::on_allow, this));
  refuse_.on_click(Handler::immediate(&AssistantQuestion::on_refuse, this));
  on_closed({&AssistantQuestion::on_gone, this});
  add(&text_);
  add(&allow_);
  add(&refuse_);
}

bool AssistantQuestion::show(WindowManager& manager, StringView question) {
  UiGuard lock(&manager);
  text_.set_text(question);
  if (showing()) return true;
  __atomic_store_n(&allowed_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&withdrawn_, false, __ATOMIC_RELEASE);
  // As high as the question needs.
  const Rect2D area = manager.dialog_area();
  const int32_t width = kWidth < static_cast<int32_t>(area.width) ? kWidth : static_cast<int32_t>(area.width);
  const int32_t all = Paragraph::height_for(question, width - 2 * kBorder - 2 * kMargin), most = Paragraph::height_of(kMaxLines);
  const int32_t height = 2 * kBorder + kTitleHeight + 2 * kMargin + (all < most ? all : most) + kGap + kHigh;
  const int32_t left = (static_cast<int32_t>(area.width) - width) / 2, top = (static_cast<int32_t>(area.height) - height) / 3;
  set_bounds({area.x + (left > 0 ? left : 0), area.y + (top > 0 ? top : 0), static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* w = window()) {
    w->layout();
    w->set_focus(&refuse_);
  }
  return true;
}

void AssistantQuestion::withdraw() {
  UiGuard lock(this);
  if (!showing()) return;
  __atomic_store_n(&withdrawn_, true, __ATOMIC_RELEASE);
  close();
}

void AssistantQuestion::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t bottom = area.y + static_cast<int32_t>(area.height) - kMargin, right = area.x + static_cast<int32_t>(area.width) - kMargin;
  const auto rect = [](int32_t x, int32_t y, int32_t w, int32_t h) { return Rect2D{x, y, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)}; };
  place(text_, rect(area.x + kMargin, area.y + kMargin, right - area.x - kMargin, bottom - kHigh - kGap - area.y - kMargin));
  place(refuse_, rect(right - kWide, bottom - kHigh, kWide, kHigh));
  place(allow_, rect(right - 2 * kWide - kGap, bottom - kHigh, kWide, kHigh));
}

bool AssistantQuestion::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter) {      // (a button with the focus takes Enter itself)
    refuse_.click();
    return true;
  }
  return Frame::on_key(args);
}

void AssistantQuestion::on_allow(void* self, Control&) {
  auto& q = *static_cast<AssistantQuestion*>(self);
  __atomic_store_n(&q.allowed_, true, __ATOMIC_RELEASE);
  q.close();
}
void AssistantQuestion::on_refuse(void* self, Control&) { static_cast<AssistantQuestion*>(self)->close(); }
void AssistantQuestion::on_gone(void* self, Control&) {
  auto& q = *static_cast<AssistantQuestion*>(self);
  if (!__atomic_load_n(&q.withdrawn_, __ATOMIC_ACQUIRE) && q.answered_) q.answered_(q);
}

}  // namespace desktop
