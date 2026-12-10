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
// The properties of a VPN connection (a profile), and the form a new one is made with: "<name> Properties" or "New VPN Connection".
//
// Its pages: General (name, type, server, when to connect), Sign In (user name, password, certificates and keys), Network (which traffic
// goes through the VPN, DNS, the kill switch), a page of the type's own options (named after it: "WireGuard", "OpenVPN", ...), and
// Advanced, which shows every other setting the profile has as "name=value" lines. Each page is built from a table of fields
// (VpnFields.cpp); a field that does not apply to the chosen type is disabled, not removed, so the pages keep their shape.
//
// Secrets (passwords, keys) are never shown. A secret's box is empty; its note says whether one is saved. What is typed is kept in the
// vault when OK is chosen; one that is not saved is asked for when the connection is made. Forget takes a saved one away (on OK).
// OK checks the profile and saves it (a problem keeps the dialog open, on the page and field at fault); Cancel and Escape leave it
// exactly as it was.
#pragma once
#include "Desktop/FileDialog.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/TextEditor.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Network/Vpn/VpnControl.hpp"
#include "Utility/UniquePointer.hpp"

namespace desktop {

// What kind of control a field is.
enum class VpnFieldKind : uint8_t {
  Text,        // one line
  Number,      // digits only (empty: the default)
  Check,       // a check box: the setting is "1" or "0"
  Choice,      // a drop-down list of values
  Lines,       // several lines: one item per line (routes, DNS servers)
  Pem,         // several lines of PEM text, which Browse... reads from a file (certificates)
  Secret,      // a secret typed in a password box (the vault's, by `key`)
  SecretFile,  // a secret Browse... reads from a file (a private key)
  KeyPair,     // a secret key typed or made with Generate, and the public key it gives (WireGuard)
};

// One field of a page. `key` is a setting (VpnSettings), a secret's name (Secret, SecretFile, KeyPair), or one of the profile's own
// parts: "$name", "$protocol", "$server", "$port".
struct VpnField {
  const char* key;
  const char* label;              // "User name:", or a check box's text
  VpnFieldKind kind;
  uint16_t protocols;             // the types it applies to, a bit per network::vpn::VpnProtocol
  const char* fallback = "";      // the value when the profile has none (Check: "1" or "0"; Choice: one of its values)
  const char* choices = "";       // Choice: "value=Text|value=Text|..." (an empty value: the setting is left out)
  uint32_t max_length = 255;
};

constexpr uint16_t kAllVpnProtocols = static_cast<uint16_t>((1u << network::vpn::kVpnProtocolCount) - 1);
static_assert(network::vpn::kVpnProtocolCount <= 16, "VpnField::protocols has a bit per protocol");
constexpr uint16_t vpn_protocol_bit(network::vpn::VpnProtocol protocol) { return static_cast<uint16_t>(1u << static_cast<uint32_t>(protocol)); }

// The tables (VpnFields.cpp).
struct VpnFieldTable {
  const VpnField* fields;
  uint32_t count;
};
VpnFieldTable vpn_general_fields();
VpnFieldTable vpn_sign_in_fields();
VpnFieldTable vpn_network_fields();
VpnFieldTable vpn_protocol_fields(network::vpn::VpnProtocol protocol);
// What a secret is called in a question ("Password", "Pre-shared key"); the name itself for one it does not know.
StringView vpn_secret_title(StringView name);
// The same, for a server of its own: an OpenVPN server's own key or proxy password ("tls_auth_3", "proxy_password_3") is the title and
// "for server 3" (its place in the list of servers, the profile's own being 1). False: out of memory.
[[nodiscard]] bool vpn_secret_title_text(StringView name, String* out);

// A page of fields, laid out a row each in the order of the table.
class VpnFieldPage : public gui::Panel {
 public:
  static constexpr uint32_t kMaxRows = 14;
  struct Row {
    explicit Row(allocators::IAllocator& allocator)
        : label(allocator), note(allocator), box(allocator), lines(allocator), check(allocator), choice(allocator), browse(allocator), clear(allocator) {}
    const VpnField* field = nullptr;
    gui::Label label, note;
    gui::TextBox box;
    gui::TextEditor lines;
    gui::CheckBox check;
    gui::DropDown choice;
    gui::Button browse, clear;   // Browse... / Generate, and Clear / Forget
    gui::Control* main = nullptr;   // the control that holds the value
    int32_t height = 0;
  };

  explicit VpnFieldPage(allocators::IAllocator& allocator);
  // Makes the rows for `table` (at most kMaxRows). False if memory ran out.
  [[nodiscard]] bool set_fields(VpnFieldTable table);
  uint32_t row_count() const { return count_; }
  Row& row(uint32_t index) { return *rows_[index < count_ ? index : 0]; }
  // Every row there is, shown or not (index < slot_count()).
  uint32_t slot_count() const { return static_cast<uint32_t>(rows_.count()); }
  Row& slot(uint32_t index) { return *rows_[index]; }
  // The row of `key`, nullptr if the page has none.
  Row* find(StringView key);
  // The page's height with all its rows.
  int32_t content_height() const;
  void layout() override;

 private:
  List<UniquePointer<Row>> rows_;
  uint32_t count_ = 0;
};

class VpnProfileDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 660, kHeight = 620;
  enum Page : uint32_t { kGeneral, kSignIn, kNetwork, kProtocol, kAdvanced, kPageCount };

  explicit VpnProfileDialog(allocators::IAllocator& allocator);
  ~VpnProfileDialog() { forget_typed(); }

  // Opens it modally for `profile`: a new one when profile.id is 0, else the saved one with that number. `imported` (may be null) are
  // secrets that came with it from a configuration file: they are saved with it on OK. `note` is shown under the pages at first (what an
  // import left out). `result` runs when it is gone.
  bool show(gui::WindowManager& manager, network::vpn::IVpnControl& vpn, const network::vpn::VpnProfile& profile,
            const List<network::vpn::VpnImportedSecret>* imported, gui::Handler result, StringView note = StringView());
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }
  // The number of the profile that was saved.
  uint32_t saved_id() const { return saved_id_; }
  // Where Browse... looks for files (nullptr: the buttons are disabled), and where it shows what went wrong. Both must outlive it.
  void set_file_system(filesystem::IFileSystem* fs);
  void set_notices(gui::NoticeDialog* notices) { file_dialog_.set_notices(notices); }
  // Secrets are kept in the vault, which must be open: when save() finds it locked it keeps the dialog open, sets needs_vault() and runs
  // this handler; whoever listens opens the vault (asks for the master password) and calls save_again().
  void on_vault_needed(gui::Handler handler) { vault_needed_ = handler; }
  bool needs_vault() const { return needs_vault_; }
  void save_again();

  // OK: checks what was typed and saves it. False (the reason in message(), the page and field at fault chosen) if it cannot be saved.
  bool save();
  StringView message() const { return message_.text(); }
  network::vpn::VpnProtocol protocol() const;
  // Changes the type (as the Type list does).
  void choose_protocol(network::vpn::VpnProtocol protocol);

  gui::TabControl& tabs() { return tabs_; }
  VpnFieldPage& page(Page page) { return page == kSignIn ? sign_in_ : page == kNetwork ? network_ : page == kProtocol ? protocol_ : general_; }
  // The row of a field on any page (nullptr: none).
  VpnFieldPage::Row* field(StringView key);
  gui::TextEditor& advanced_box() { return advanced_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }
  FileDialog& file_dialog() { return file_dialog_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  // What was typed into a secret's box (or read from a file, or made), until OK.
  struct Typed {
    explicit Typed(allocators::IAllocator& allocator) : name(allocator), value(allocator) {}
    String name, value;
    bool forget = false;   // Forget was chosen: the saved one goes
  };
  template <auto Method>
  static void call(void* self, gui::Control&) { (static_cast<VpnProfileDialog*>(self)->*Method)(); }
  static void on_browse(void* row, gui::Control&);
  static void on_clear(void* row, gui::Control&);
  struct RowContext { VpnProfileDialog* dialog; VpnFieldPage::Row* row; };

  [[nodiscard]] bool build_pages();
  void wire(VpnFieldPage& page, uint32_t base);
  void protocol_changed();
  void load_pages();                  // working_ (and typed_) into every page
  [[nodiscard]] bool store_pages();   // every page into working_; false with message()
  void load_row(VpnFieldPage::Row& row);
  [[nodiscard]] bool store_row(VpnFieldPage::Row& row);
  void fill_advanced();
  void update_controls();
  void update_note(VpnFieldPage::Row& row);
  void complain(Page page, gui::Control* control, StringView text);
  Page page_of(const VpnFieldPage::Row& row);
  Typed* typed(StringView name);
  [[nodiscard]] bool set_typed(StringView name, StringView value, bool forget);
  void forget_typed();
  bool saved_secret(StringView name) const;
  bool covered(StringView key) const;   // shown by a field of an enabled row
  void typed_changed(VpnFieldPage::Row& row);
  static void on_typed(void* row, gui::Control&);
  void browse(VpnFieldPage::Row& row);
  void clear(VpnFieldPage::Row& row);
  void file_picked();
  void ok_now();
  void cancel_now();

  gui::TabControl tabs_;
  VpnFieldPage general_, sign_in_, network_, protocol_;
  gui::Panel advanced_page_;
  gui::Label advanced_label_, message_;
  gui::TextEditor advanced_;
  gui::Button ok_, cancel_;
  FileDialog file_dialog_;
  RowContext contexts_[kAdvanced * VpnFieldPage::kMaxRows] = {};   // (fixed: the buttons' handlers point at them)
  List<Typed> typed_;
  network::vpn::IVpnControl* vpn_ = nullptr;
  network::vpn::VpnProfile working_;
  gui::Handler vault_needed_;
  VpnFieldPage::Row* browsing_ = nullptr;   // the row Browse... was chosen on
  uint32_t saved_id_ = 0;
  filesystem::IFileSystem* fs_ = nullptr;
  bool needs_vault_ = false, loading_ = false, accepted_ = false;
};

}  // namespace desktop
