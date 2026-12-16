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

// The assistant's question whether it may use a tool, as a dialog of its own: for when its window is not where the user is looking, because a click or key of the
// assistant's brought another one to the front, or cannot be used, because that one opened a dialog. Don't Allow is the default, and what Escape means.
#pragma once
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Windows/Frame.hpp"

namespace desktop {

class AssistantQuestion : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 460, kMaxLines = 14;

  explicit AssistantQuestion(allocators::IAllocator& allocator);
  // Opens it with this question (or puts the question into the open one). False: it could not be opened.
  bool show(gui::WindowManager& manager, StringView question);
  bool showing() const { return manager() != nullptr; }
  // Takes it away without an answer.
  void withdraw();
  // Runs after the dialog has closed with an answer.
  void on_answer(gui::Handler handler) { answered_ = handler; }
  bool allowed() const { return __atomic_load_n(&allowed_, __ATOMIC_ACQUIRE); }
  StringView question() const { return text_.text(); }
  gui::Button& allow_button() { return allow_; }
  gui::Button& refuse_button() { return refuse_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_allow(void* self, gui::Control&);
  static void on_refuse(void* self, gui::Control&);
  static void on_gone(void* self, gui::Control&);

  gui::Paragraph text_;
  gui::Button allow_, refuse_;
  gui::Handler answered_;
  bool allowed_ = false;        // (atomic)
  bool withdrawn_ = false;      // (atomic)
};

}  // namespace desktop
