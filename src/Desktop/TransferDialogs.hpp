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

// The two questions of the File Transfer application (docs/FileTransfer.md) that need more than two buttons and a line of text.
//
// ServerIdentityDialog: "is this really the server?" - shown before the first connection to a server (its SSH host key or TLS certificate is not
// known yet) and when a server shows another identity than the one that was accepted. It shows the SHA-256 fingerprint to compare with what
// the server's owner says: an SSH key's the way OpenSSH prints it ("SHA256:" and base64), a certificate's as hex pairs. Cancel is the default
// button: trusting a server is not something Enter should do by accident.
//
// FileExistsDialog: what to do with a file whose target is there already - replace it, replace it if the new one is newer, go on where the
// target ends, keep both, or leave it - for this file or for every file in the queue. Skip is chosen at first (it changes nothing). Cancel
// calls the transfer of that file off.
//
// Both are modal, and both run the result handler when they are gone; accepted() says how.
#pragma once
#include "Desktop/TransferEngine.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/RadioButton.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"

namespace desktop {

// "SHA256:" and the 32 bytes in base64 without padding, as `ssh-keygen -l` prints a key's fingerprint. False if memory ran out.
bool format_ssh_fingerprint(const uint8_t* fingerprint, String* out);
// Sixteen of the 32 bytes (the first or the second half) as upper case hex pairs with colons, as `openssl x509 -fingerprint -sha256` prints them.
bool format_certificate_fingerprint(const uint8_t* fingerprint, bool second_half, String* out);

class ServerIdentityDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 470, kHeight = 226;

  explicit ServerIdentityDialog(allocators::IAllocator& allocator);

  // Opens it in the middle of the manager's area. `server` is the server as the user knows it ("example.org"), `fingerprint` the 32 bytes of
  // the identity it showed, `ssh` whether that is an SSH host key (else a certificate), `changed` whether another identity was accepted before.
  bool show(gui::WindowManager& manager, StringView server, const uint8_t* fingerprint, bool ssh, bool changed, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }

  gui::Label& heading_label() { return heading_; }
  gui::Label& advice_label() { return advice_; }
  gui::Label& fingerprint_label() { return line1_; }
  gui::Label& fingerprint_label2() { return line2_; }
  gui::Button& trust_button() { return trust_; }
  gui::Button& cancel_button() { return cancel_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_trust(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);

  gui::Label heading_, advice_, advice2_, kind_, line1_, line2_;
  gui::Button trust_, cancel_;
  bool accepted_ = false;
};

class FileExistsDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 480, kHeight = 318;
  // The choices in the order of their buttons.
  static constexpr uint32_t kChoices = 5;
  static constexpr TransferEngine::IfExists kActions[kChoices] = {TransferEngine::IfExists::Overwrite, TransferEngine::IfExists::OverwriteIfNewer, TransferEngine::IfExists::Resume,
                                                                  TransferEngine::IfExists::KeepBoth, TransferEngine::IfExists::Skip};

  explicit FileExistsDialog(allocators::IAllocator& allocator);

  // Opens it for `item` (one that is Asking: its sizes and times are shown).
  bool show(gui::WindowManager& manager, const TransferEngine::Item& item, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }
  uint32_t item_id() const { return item_id_; }
  TransferEngine::IfExists action() const;
  bool for_all() const { return all_.checked(); }
  void choose(TransferEngine::IfExists action);

  gui::Label& heading_label() { return heading_; }
  gui::Label& source_label() { return source_; }
  gui::Label& target_label() { return target_; }
  gui::RadioButton& choice(uint32_t index) { return choices_[index < kChoices ? index : 0]; }
  gui::CheckBox& all_box() { return all_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_ok(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);

  gui::Label heading_, place_, source_, target_, question_;
  gui::RadioGroup group_;   // (before its buttons: it must outlive them)
  gui::RadioButton choices_[kChoices];
  gui::CheckBox all_;
  gui::Button ok_, cancel_;
  uint32_t item_id_ = 0;
  bool accepted_ = false;
};

}  // namespace desktop
