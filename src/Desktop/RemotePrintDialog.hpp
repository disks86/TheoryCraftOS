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

// The printing preferences a remote computer asks for through Remote Desktop Easy Print (MS-RDPEXPS): when a program on the server opens
// the printing preferences or the properties of a printer redirected from this computer, this dialog shows them here, on the local
// printer, and the answer goes back to the server's program (network::remote::PrintPrompts carries the question and the answer).
//
// One dialog, modeless (the remote program waits for it; nothing else on this computer does). It offers what the printer can do and
// nothing else: its paper sizes, the orientation, printing on both sides (when it has a duplexer), colour (when it prints in colour), the
// quality (its resolutions), the paper source, the copies and toner saving. "Printing Preferences" is the document's settings; the
// printer's "Properties" opened without permission to change the printer shows the same values unavailable, with Close alone.
// OK (Enter, the default button) accepts; Cancel, Escape and the close button cancel. Tab goes through the options from the top, then OK
// and Cancel.
#pragma once
#include "Document/Xps/XpsPrintDriver.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/RadioButton.hpp"
#include "Gui/Controls/SpinBox.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Network/RemoteDesktop/EasyPrint.hpp"

namespace desktop {

class RemotePrintDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 420, kHeight = 340;

  explicit RemotePrintDialog(allocators::IAllocator& allocator);

  // Shows `prompt` in `manager` (centred, or where the server put it), running `result` once it is closed. False if it is already up.
  bool show(gui::WindowManager& manager, const network::remote::PrintPrompts::Prompt& prompt, StringView computer, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  // The server moved it (to a point on this computer's desktop).
  void move_to(int32_t x, int32_t y);

  // The question shown, and (once closed) the answer.
  uint32_t prompt_id() const { return prompt_id_; }
  bool accepted() const { return accepted_; }
  const document::xps::DriverSettings& settings() const { return settings_; }

  gui::DropDown& paper_box() { return paper_; }
  gui::RadioButton& portrait_button() { return portrait_; }
  gui::RadioButton& landscape_button() { return landscape_; }
  gui::DropDown& sides_box() { return sides_; }
  gui::CheckBox& color_box() { return color_; }
  gui::DropDown& quality_box() { return quality_; }
  gui::DropDown& source_box() { return source_; }
  gui::SpinBox& copies_box() { return copies_; }
  gui::CheckBox& toner_box() { return toner_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }

  bool on_key(const gui::KeyArgs& args) override;

 private:
  static void on_ok(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  void gather();

  gui::Panel paper_row_, orientation_row_, sides_row_, color_row_, quality_row_, source_row_, copies_row_, toner_row_, button_row_, gap_;
  gui::Label printer_, paper_label_, orientation_label_, sides_label_, quality_label_, source_label_, copies_label_;
  gui::DropDown paper_, sides_, quality_, source_;
  gui::RadioGroup orientation_group_;
  gui::RadioButton portrait_, landscape_;
  gui::CheckBox color_, toner_;
  gui::SpinBox copies_;
  gui::Button ok_, cancel_;
  String title_;

  hardware::PaperSize papers_[static_cast<uint8_t>(hardware::PaperSize::Count)] = {};
  uint32_t paper_count_ = 0;
  uint16_t dpis_[3] = {};
  uint32_t dpi_count_ = 0;
  hardware::Duplex duplexes_[3] = {};
  uint32_t duplex_count_ = 0;
  uint32_t prompt_id_ = 0;
  bool read_only_ = false, accepted_ = false;
  document::xps::DriverSettings settings_;
};

}  // namespace desktop
