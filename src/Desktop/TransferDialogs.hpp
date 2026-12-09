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
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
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

// A short form: a heading, up to two lines of explanation, up to kMaxRows boxes with their labels, and OK and Cancel. File Transfer asks
// with it for the master password, for a key's passphrase, for what a server wants to know when somebody signs in, and for its settings.
// OK runs `check` first, which may refuse what was typed with reject(): the form then stays open and says why.
class FormDialog : public gui::Frame {
 public:
  static constexpr uint32_t kMaxRows = 8;
  static constexpr int32_t kWidth = 520, kLabelWidth = 150, kMaxLabelWidth = 320;   // (the labels' column is as wide as the widest label, within these)
  struct Row {
    StringView label;
    StringView value = StringView();
    bool secret = false;          // shown as dots
    uint32_t max_length = 128;
  };

  explicit FormDialog(allocators::IAllocator& allocator);
  ~FormDialog() { clear(); }

  // A third button at the left of the buttons row for the next show() (an empty text: none).
  void set_extra(StringView text, gui::Handler handler);
  // Opens it. False if it is showing already or there are too many rows.
  bool show(gui::WindowManager& manager, StringView title, StringView heading, StringView note, StringView note2, const Row* rows, uint32_t count, StringView ok_text,
            gui::Handler check, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }
  // From `check`: what was typed is not taken. The form stays, shows `message`, and the keyboard goes to the box of `row`.
  void reject(StringView message, uint32_t row);
  uint32_t row_count() const { return count_; }
  StringView value(uint32_t row) const { return row < count_ ? boxes_[row].text() : StringView(); }
  // Empties the boxes (what was typed may be a password).
  void clear();
  // What the form was opened for: whatever the caller wants to remember between show() and the answer.
  void set_purpose(uint32_t purpose) { purpose_ = purpose; }
  uint32_t purpose() const { return purpose_; }

  gui::Label& heading_label() { return heading_; }
  gui::Label& note_label() { return note_; }
  gui::Label& message_label() { return message_; }
  gui::Label& label(uint32_t row) { return labels_[row < kMaxRows ? row : 0]; }
  gui::TextBox& box(uint32_t row) { return boxes_[row < kMaxRows ? row : 0]; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::Button& extra_button() { return extra_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_ok(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_extra(void* self, gui::Control&);

  gui::Label heading_, note_, note2_, message_;
  gui::Label labels_[kMaxRows];
  gui::TextBox boxes_[kMaxRows];
  gui::Button extra_, ok_, cancel_;
  gui::Handler check_, extra_handler_;
  uint32_t count_ = 0, purpose_ = 0;
  bool accepted_ = false, rejected_ = false, has_extra_ = false, has_note_ = false, has_note2_ = false;
};

// The Unix permissions of a file or folder on a server: who may read, write and run it, as nine boxes and as the number chmod takes (the
// two say the same thing and follow each other). For a folder, what is inside it can get them too.
class PermissionsDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 440, kHeight = 318;
  static constexpr uint32_t kBits = 9;   // in the order of the boxes: owner read, write, run; group; others

  explicit PermissionsDialog(allocators::IAllocator& allocator);

  // Opens it for `count` chosen items (`name` is the one, when it is one). `mode` is what they have now (`known`: whether the server said).
  // `folders`: at least one of them is a folder, so the scope can be chosen.
  bool show(gui::WindowManager& manager, StringView name, uint32_t count, uint16_t mode, bool known, bool folders, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }
  uint16_t mode() const { return mode_; }
  TransferEngine::ModeScope scope() const;
  void set_mode(uint16_t mode);

  gui::Label& heading_label() { return heading_; }
  gui::Label& message_label() { return message_; }
  gui::CheckBox& bit_box(uint32_t index) { return bits_[index < kBits ? index : 0]; }
  gui::TextBox& number_box() { return number_; }
  gui::DropDown& scope_box() { return scope_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_ok(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_bit(void* self, gui::Control&);
  static void on_number(void* self, gui::Control&);
  bool read_number(uint16_t* mode) const;

  gui::Label heading_, who_[3], read_, write_, run_, number_label_, scope_label_, message_;
  gui::CheckBox bits_[kBits];
  gui::TextBox number_;
  gui::DropDown scope_;
  gui::Button ok_, cancel_;
  uint16_t mode_ = 0;
  bool accepted_ = false, syncing_ = false;
};

// A key the key agent holds, as its window lists it.
struct TransferAgentKey {
  explicit TransferAgentKey(allocators::IAllocator& allocator) : name(allocator), type(allocator), fingerprint(allocator) {}
  String name;          // what it was added as (the file's name, or the key's own comment)
  String type;          // "ssh-ed25519", "ssh-rsa", ...
  String fingerprint;   // "SHA256:..." as OpenSSH prints it: what tells one key from another
};

// The keys the system's key agent holds: private keys that were opened once and sign in to SSH servers from then on (sites whose logon
// type is "Key agent", and Linux programs through SSH_AUTH_SOCK), until they are removed or the computer is shut down. The window only
// shows and asks; whoever opened it adds and removes (the handlers).
class KeyAgentDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 680, kHeight = 360;

  explicit KeyAgentDialog(allocators::IAllocator& allocator);

  bool show(gui::WindowManager& manager, gui::Handler closed);
  bool showing() const { return manager() != nullptr; }
  // Shows these keys (the one chosen stays chosen if it is still there).
  void set_keys(const List<TransferAgentKey>& keys);
  uint32_t key_count() const { return list_.item_count(); }
  // The fingerprint of the key that is chosen (empty: none).
  StringView selected_fingerprint() const { return selected_.view(); }
  void set_message(StringView text) { message_.set_text(text); }
  void set_clock(const uint64_t* now_us) { list_.set_clock(now_us); }
  void on_add(gui::Handler handler) { add_.on_click(handler); }
  void on_remove(gui::Handler handler) { remove_handler_ = handler; }
  void on_remove_all(gui::Handler handler) { remove_all_.on_click(handler); }

  gui::ListView& list() { return list_; }
  gui::Label& heading_label() { return heading_; }
  gui::Label& message_label() { return message_; }
  gui::Button& add_button() { return add_; }
  gui::Button& remove_button() { return remove_; }
  gui::Button& remove_all_button() { return remove_all_; }
  gui::Button& close_button() { return close_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_close(void* self, gui::Control&);
  static void on_picked(void* self, gui::Control&);
  static void on_remove_click(void* self, gui::Control&);
  void update();

  gui::Label heading_, message_;
  gui::ListView list_;
  gui::Button add_, remove_, remove_all_, close_;
  gui::Handler remove_handler_;
  List<String> fingerprints_;   // beside the list's rows
  String selected_;
};

}  // namespace desktop
