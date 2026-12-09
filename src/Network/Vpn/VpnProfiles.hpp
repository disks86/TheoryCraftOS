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

// The VPN connections the user set up, kept between sessions in the VPN's own storage (one database file, /AppStore/Vpn/profiles.db,
// filesystem::layout::kVpnDatabase):
//
//   profiles (profile_id INTEGER PRIMARY KEY, name TEXT, protocol TEXT, server TEXT, port INTEGER, settings TEXT)
//            protocol is protocol_key() ("wireguard", ...), settings is VpnSettings::serialize()'s text
//   secrets (profile_id INTEGER, name TEXT, secret TEXT)    passwords and keys, encrypted (see below), as hex
//   settings (name TEXT, value TEXT)                         the vault's salt and check value, and what the VPN remembers
//   known_servers (server_key TEXT, fingerprint TEXT)        server identities the user accepted (network::HostTrust), as hex
//
// Secrets (secrets:: in VpnSettings.hpp: passwords, private keys, pre-shared keys) are kept only encrypted, under a master password the
// user chooses (the vault): the key is PBKDF2-HMAC-SHA256 of the master password and a random salt, each secret is sealed with AES-256-GCM
// under a nonce of its own, with the profile's number and the secret's name authenticated with it (a sealed secret cannot be moved to
// another profile or name), and padded so that its length does not show. The master password is not stored; a sealed constant says
// whether one that is typed is right. Without it the secrets cannot be read; reset_vault() throws them away to start over. This is the
// same design as the File Transfer application's vault (desktop::TransferSites).
//
// Every change is on disk when the call returns. Safe to use from any thread.
#pragma once
#include "Crypto/Random.hpp"
#include "Database/Local/LocalDatabase.hpp"
#include "Network/HostTrust.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::vpn {

class VpnProfiles {
 public:
  static constexpr uint32_t kMaxProfiles = 200, kMaxSecretBytes = 16 * 1024, kMaxKnownServers = 1000;
  static constexpr uint32_t kVaultRounds = 600000;       // PBKDF2 rounds for a new master password
  static constexpr uint32_t kVaultKeyBytes = 32, kVaultSaltBytes = 16;
  // What the VPN remembers between sessions (settings by these names).
  static constexpr const char* kSettingLastProfile = "last_profile";     // the number of the profile connected last

  // `files` is the filesystem the database lives on (nullptr: kept in memory only). It must outlive the store.
  VpnProfiles(allocators::IAllocator& allocator, filesystem::IFileSystem* files);
  // A store at another path (tests).
  VpnProfiles(allocators::IAllocator& allocator, filesystem::IFileSystem* files, StringView path);
  VpnProfiles(const VpnProfiles&) = delete;
  VpnProfiles& operator=(const VpnProfiles&) = delete;

  bool persistent() const { return database_.persistent(); }
  uint32_t count() const;
  // Counts changes to the profiles and secrets (for windows that show them).
  uint64_t version() const;

  // Adds a profile (profile.id is ignored); its number, 0 if refused: valid_profile() says no, another profile has the name (case
  // ignored), too many, or the file could not be written. `why` (if not null) gets the reason.
  uint32_t add(const VpnProfile& profile, const char** why = nullptr);
  // Changes the profile numbered profile.id. False if there is none, or as add().
  bool update(const VpnProfile& profile, const char** why = nullptr);
  // Removes a profile and its secrets.
  bool remove(uint32_t id);
  bool get(uint32_t id, VpnProfile* out) const;
  uint32_t find(StringView name) const;
  // The profiles' numbers in the order of their names (case ignored). (*out is added to.)
  void ids(List<uint32_t>* out) const;
  // The profile's name and protocol without copying its settings. False if there is none.
  bool summary(uint32_t id, String* name, VpnProtocol* protocol) const;
  // A name not used yet: `base`, else "base 2", "base 3", ...
  bool unique_name(StringView base, String* out) const;
  // The profiles that connect when the computer starts (keys::kAutoConnect).
  void auto_connect_ids(List<uint32_t>* out) const;

  // --- Settings by name (text).
  bool text(StringView name, String* out) const;
  bool set_text(StringView name, StringView value);

  // --- Server identities the user accepted: load into `trust`, and save what `trust` holds now.
  void load_known_servers(network::HostTrust& trust) const;
  bool save_known_servers(const network::HostTrust& trust);

  // --- The vault (see the top of the file).
  void set_random(crypto::IRandom* random);
  void set_vault_rounds(uint32_t rounds);
  bool has_master() const;
  bool unlocked() const;
  // Chooses or changes the master password (`current` is checked when there is one); every secret is sealed again. False if `current`
  // is wrong, `fresh` is empty, on failure (nothing changes then), or without a random source.
  bool set_master(StringView current, StringView fresh);
  bool unlock(StringView master);
  void lock();
  bool reset_vault();
  // Whether a secret is kept (also while locked).
  bool has_secret(uint32_t profile_id, StringView name) const;
  // Keeps `secret` for a profile that exists. False while locked, for a bad name (VpnSettings::valid_key), too long, or on failure.
  bool store_secret(uint32_t profile_id, StringView name, StringView secret);
  // The kept secret. False while locked, if there is none, or if it does not open (damaged or tampered with).
  bool secret(uint32_t profile_id, StringView name, String* out) const;
  bool forget_secret(uint32_t profile_id, StringView name);
  // The names of the profile's kept secrets. (*out is added to.)
  void secret_names(uint32_t profile_id, List<String>* out) const;

 private:
  struct Secret {
    explicit Secret(allocators::IAllocator& allocator) : name(allocator), sealed(allocator) {}
    uint32_t profile_id = 0;
    String name;
    String sealed;   // nonce | ciphertext | tag, as hex
  };
  void open_database();
  bool run(StringView sql, ArrayView<const database::DbParam> params);
  void load();
  void load_secrets();
  VpnProfile* find_profile(uint32_t id);
  const VpnProfile* find_profile(uint32_t id) const;
  bool name_taken(StringView name, uint32_t except) const;
  bool write_profile(const VpnProfile& profile, bool replace);   // (with mutex_ held)
  int64_t find_secret(uint32_t profile_id, StringView name) const;
  bool text_setting(StringView name, String* out) const;            // (with mutex_ held)
  bool set_text_setting(StringView name, StringView value);
  bool seal(const uint8_t* key, uint32_t profile_id, StringView name, StringView plain, String* hex) const;
  bool open(const uint8_t* key, uint32_t profile_id, StringView name, StringView hex, String* out) const;
  bool write_secret(uint32_t profile_id, StringView name, StringView hex);
  bool check_master(StringView master, uint8_t* key) const;

  allocators::IAllocator& allocator_;
  database::local::LocalDatabase database_;
  mutable database::local::LocalConnection connection_;
  mutable kernel::Mutex mutex_;
  List<UniquePointer<VpnProfile>> profiles_;   // in order of number
  uint32_t next_id_ = 1;
  uint64_t version_ = 0;
  List<Secret> secrets_;
  crypto::IRandom* random_ = nullptr;
  uint32_t vault_rounds_ = kVaultRounds;
  bool unlocked_ = false;
  uint8_t key_[kVaultKeyBytes] = {};
};

}  // namespace network::vpn
