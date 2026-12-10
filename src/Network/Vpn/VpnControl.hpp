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
// What the windows see of the system's VPN: the connection's state, the questions it asks, and the profiles, their secrets and the
// configuration files they can be made from. It has no kernel dependencies, so the desktop (and its host tests) use the VPN through it
// alone; VpnService (VpnService.hpp) is the real one.
#pragma once
#include "Network/Vpn/VpnSettings.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network::vpn {

// The windows' side of a connection: asked from the VPN's thread, which waits for the answer (a call may take as long as the user does).
class IVpnPrompter {
 public:
  // The vault is locked (or has no master password yet, when `create` is true) and a secret is needed: ask for the master password and
  // open the vault with it (IVpnControl::vault_unlock(), or vault_set_master("", ...) when creating). False if the user cancelled.
  virtual bool unlock_vault(bool create) = 0;
  // A secret the profile has not saved: `connection` is the profile's name, `name` the secret's (secrets::). *remember: the user wants it
  // saved in the vault.
  virtual bool ask_secret(StringView connection, StringView name, String* value, bool* remember) = 0;
  // Something the server asks (a one-time code, a group); `hidden` for something not to show as it is typed.
  virtual bool ask(StringView connection, StringView title, StringView prompt, bool hidden, String* answer) = 0;
  // A server nobody vouches for: shown for the first time (`changed` false) or showing another identity than the one accepted before
  // (`changed` true: a warning). True if the user trusts it.
  virtual bool confirm_identity(StringView connection, StringView key, const uint8_t (&fingerprint)[32], StringView description, bool changed) = 0;
  // A single sign-on in a web browser (see ISecretSource::web_sign_in, which this answers for the connection called `connection`). The
  // default: there is no browser to do it in.
  virtual WebSignInResult web_sign_in(StringView connection, StringView title, StringView login_url, StringView final_url, StringView token_cookie,
                                      StringView error_cookie, String* value) {
    (void)connection, (void)title, (void)login_url, (void)final_url, (void)token_cookie, (void)error_cookie, (void)value;
    return WebSignInResult::NoBrowser;
  }
  // The same, giving back the final page's source (see ISecretSource::web_sign_in_page).
  virtual WebSignInResult web_sign_in_page(StringView connection, StringView title, StringView login_url, StringView final_url, StringView marker,
                                           String* page) {
    (void)connection, (void)title, (void)login_url, (void)final_url, (void)marker, (void)page;
    return WebSignInResult::NoBrowser;
  }
  // The same, with the final response's headers as well (see ISecretSource::web_sign_in_response). The default asks web_sign_in_page().
  virtual WebSignInResult web_sign_in_response(StringView connection, StringView title, StringView login_url, StringView final_url, StringView marker,
                                               StringView header_marker, String* page, String* headers) {
    (void)header_marker;
    headers->clear();
    return web_sign_in_page(connection, title, login_url, final_url, marker, page);
  }

 protected:
  IVpnPrompter() = default;
  ~IVpnPrompter() = default;
};

// What the windows show about the connection.
struct VpnStatus {
  VpnState state = VpnState::Disconnected;
  uint32_t profile_id = 0;               // the connection being made or up (0: none)
  char profile_name[VpnProfile::kMaxNameBytes + 1] = {};
  VpnProtocol protocol = VpnProtocol::WireGuard;
  TunnelError error = TunnelError::None; // why the last attempt failed
  char error_text[160] = {};
  char description[96] = {};             // what was negotiated
  TunnelAddresses addresses;             // while connected
  TunnelStatistics statistics;
  bool full_tunnel = false;
  bool kill_switch_blocking = false;     // nothing but the server (and the LAN, if allowed) is reachable
  uint64_t connected_ms = 0;             // when it came up (the transport's clock), while connected
  uint32_t attempt = 0;                  // reconnect attempts since it was last up
  uint32_t retry_in_ms = 0;              // Reconnecting: the wait before the next attempt
  uint64_t now_ms = 0;                   // the transport's clock when this was taken (now_ms - connected_ms: how long it has been up)
};

// A secret that came with an imported configuration file (a WireGuard private key, an OpenVPN inline key, a pre-shared key).
struct VpnImportedSecret {
  explicit VpnImportedSecret(allocators::IAllocator& allocator) : name(allocator), value(allocator) {}
  String name;    // secrets::
  String value;
};

// The files a configuration names (OpenVPN's ca, cert, key, tls-auth, pkcs12, auth-user-pass, crl-verify ... directives), read for the
// importer by whoever has the file system: the window that imports it.
class IVpnImportFiles {
 public:
  enum class Status : uint8_t { Ok, NotFound, TooLarge, Unreadable };
  static constexpr uint64_t kMaxFileBytes = 1 << 20;
  // The whole file at the absolute `path` into *out (replacing what it held). TooLarge above kMaxFileBytes.
  [[nodiscard]] virtual Status read(StringView path, ByteBuffer* out) const = 0;
  // The names of what the folder at the absolute `path` holds (files and folders, without "." and "..") into *out (replacing what it
  // held), for OpenVPN's crl-verify dir. NotFound if there is no such folder, TooLarge above kMaxFolderEntries. A reader with no
  // folders (the default) answers Unreadable.
  static constexpr uint32_t kMaxFolderEntries = 1 << 16;
  [[nodiscard]] virtual Status list(StringView path, List<String>* out) const {
    (void)path;
    out->clear();
    return Status::Unreadable;
  }

 protected:
  IVpnImportFiles() = default;
  ~IVpnImportFiles() = default;
};

class IVpnControl {
 public:
  // --- The connection (see VpnManager)
  // Connects to the profile, ending another connection first. Returns at once; false if there is no such profile.
  virtual bool connect(uint32_t profile_id) = 0;
  virtual void disconnect() = 0;
  virtual VpnStatus status() const = 0;
  // Counts changes to status().
  virtual uint64_t status_version() const = 0;
  virtual void log_lines(List<String>* out) const = 0;
  // Who answers the connection's questions (nullptr: nobody; a connection that needs an answer then fails as cancelled).
  virtual void set_prompter(IVpnPrompter* prompter) = 0;

  // --- The profiles (see VpnProfiles)
  // Counts changes to the profiles and their secrets.
  virtual uint64_t profiles_version() const = 0;
  // Their numbers in the order of their names (*out is added to).
  virtual void profile_ids(List<uint32_t>* out) const = 0;
  virtual bool profile_summary(uint32_t id, String* name, VpnProtocol* protocol) const = 0;
  virtual bool get_profile(uint32_t id, VpnProfile* out) const = 0;
  // Its number, 0 if refused (`why` says why).
  virtual uint32_t add_profile(const VpnProfile& profile, const char** why) = 0;
  virtual bool update_profile(const VpnProfile& profile, const char** why) = 0;
  // Removes the profile and its secrets; a connection to it is ended first.
  virtual bool remove_profile(uint32_t id) = 0;
  virtual bool unique_profile_name(StringView base, String* out) const = 0;

  // --- The vault the secrets are sealed in
  virtual bool vault_has_master() const = 0;
  virtual bool vault_unlocked() const = 0;
  virtual bool vault_unlock(StringView master) = 0;
  virtual bool vault_set_master(StringView current, StringView fresh) = 0;
  virtual void vault_lock() = 0;
  // Throws every secret away and forgets the master password (for a forgotten one).
  virtual bool vault_reset() = 0;
  virtual bool has_secret(uint32_t profile_id, StringView name) const = 0;
  virtual bool store_secret(uint32_t profile_id, StringView name, StringView value) = 0;
  virtual bool forget_secret(uint32_t profile_id, StringView name) = 0;

  // --- Configuration files and keys
  // Makes a profile from a configuration file another VPN program wrote: a WireGuard .conf (wg-quick), an OpenVPN .ovpn, a strongSwan or
  // NetworkManager file, ... (`file_path`, its absolute path or just its name, helps tell them apart). The profile's name comes from the
  // file's name when the file has none. The files it names (relative to its folder, or absolute) are read through `files` (null: a file
  // that names another one cannot be imported). Secrets the file and those it names hold go into *secrets; *notes gets what in the file was
  // left out (and why), one line each. False with the reason in *why if the file is not one that can be read.
  virtual bool import_profile(StringView file_path, StringView text, const IVpnImportFiles* files, VpnProfile* out, List<VpnImportedSecret>* secrets, String* why,
                              String* notes) const = 0;
  // A new key pair for a protocol that has them (WireGuard: base64 Curve25519 keys). False for a protocol without.
  virtual bool generate_key_pair(VpnProtocol protocol, String* private_key, String* public_key) const = 0;
  // The public key that belongs to `private_key`. False if it is not a key of that protocol.
  virtual bool public_key(VpnProtocol protocol, StringView private_key, String* out) const = 0;

 protected:
  IVpnControl() = default;
  ~IVpnControl() = default;
};

}  // namespace network::vpn
