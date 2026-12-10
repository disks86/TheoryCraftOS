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
// The system's VPN as one object: the profiles and their vault (VpnProfiles), the server identities the user accepted (HostTrust, kept
// in the profiles' database), and the connection (VpnManager). main.cpp makes one and hands it to the desktop as an IVpnControl.
#pragma once
#include "Network/Vpn/VpnControl.hpp"
#include "Network/Vpn/VpnManager.hpp"

namespace network::vpn {

// Reads a configuration file of another VPN program into a profile (VpnImport.cpp): see IVpnControl::import_profile.
bool import_vpn_config(allocators::IAllocator& allocator, StringView file_path, StringView text, const IVpnImportFiles* files, VpnProfile* out,
                       List<VpnImportedSecret>* secrets, String* why, String* notes);
// Key pairs of the protocols that have them (VpnImport.cpp): see IVpnControl::generate_key_pair and public_key.
bool generate_vpn_key_pair(allocators::IAllocator& allocator, crypto::IRandom& random, VpnProtocol protocol, String* private_key, String* public_key);
bool vpn_public_key(allocators::IAllocator& allocator, VpnProtocol protocol, StringView private_key, String* out);

// An IRandom that may be used from several threads: the VPN's thread (tunnels' keys and nonces) and the windows' (the vault, new keys).
class SerializedRandom final : public crypto::IRandom {
 public:
  explicit SerializedRandom(crypto::IRandom& inner) : inner_(inner) {}
  bool fill(ByteView out) override {
    kernel::ScopedMutex lock(mutex_);
    return inner_.fill(out);
  }

 private:
  crypto::IRandom& inner_;
  kernel::Mutex mutex_;
};

class VpnService final : public IVpnControl {
 public:
  // `files` holds the database (nullptr: kept in memory only). `random` is used only through the service (which serializes it). Everything
  // passed must outlive the service.
  VpnService(allocators::IAllocator& allocator, filesystem::IFileSystem* files, NetworkStackSet& stacks, crypto::IRandom& random, const crypto::TrustStore* trust);
  ~VpnService() { stop(); }
  VpnService(const VpnService&) = delete;
  VpnService& operator=(const VpnService&) = delete;

  // Starts the VPN's thread, then connects the profile marked to connect at start-up (if any). False if the thread could not start.
  [[nodiscard]] bool start();
  void stop() { manager_.stop(); }
  // Seconds since 1970, for certificate dates (null: none).
  void set_wall_clock(uint64_t (*clock)(void* context), void* context) { manager_.set_wall_clock(clock, context); }
  // What a host scan is told about this computer (see VpnManager::set_endpoint_info). Before start().
  void set_endpoint_info(IEndpointInfo* endpoint) { manager_.set_endpoint_info(endpoint); }
  // The connection start() connects to: of those that connect at start-up, the one used last, else the first (0: none).
  uint32_t startup_profile() const;
  VpnManager& manager() { return manager_; }
  VpnProfiles& profiles() { return profiles_; }

  // IVpnControl
  bool connect(uint32_t profile_id) override;
  void disconnect() override { manager_.disconnect(); }
  VpnStatus status() const override { return manager_.status(); }
  uint64_t status_version() const override { return manager_.version(); }
  void log_lines(List<String>* out) const override { manager_.log_lines(out); }
  void set_prompter(IVpnPrompter* prompter) override { manager_.set_prompter(prompter); }
  uint64_t profiles_version() const override { return profiles_.version(); }
  void profile_ids(List<uint32_t>* out) const override { profiles_.ids(out); }
  bool profile_summary(uint32_t id, String* name, VpnProtocol* protocol) const override { return profiles_.summary(id, name, protocol); }
  bool get_profile(uint32_t id, VpnProfile* out) const override { return profiles_.get(id, out); }
  uint32_t add_profile(const VpnProfile& profile, const char** why) override { return profiles_.add(profile, why); }
  bool update_profile(const VpnProfile& profile, const char** why) override { return profiles_.update(profile, why); }
  bool remove_profile(uint32_t id) override;
  bool unique_profile_name(StringView base, String* out) const override { return profiles_.unique_name(base, out); }
  bool vault_has_master() const override { return profiles_.has_master(); }
  bool vault_unlocked() const override { return profiles_.unlocked(); }
  bool vault_unlock(StringView master) override { return profiles_.unlock(master); }
  bool vault_set_master(StringView current, StringView fresh) override { return profiles_.set_master(current, fresh); }
  void vault_lock() override { profiles_.lock(); }
  bool vault_reset() override { return profiles_.reset_vault(); }
  bool has_secret(uint32_t profile_id, StringView name) const override { return profiles_.has_secret(profile_id, name); }
  bool store_secret(uint32_t profile_id, StringView name, StringView value) override { return profiles_.store_secret(profile_id, name, value); }
  bool forget_secret(uint32_t profile_id, StringView name) override { return profiles_.forget_secret(profile_id, name); }
  bool import_profile(StringView file_path, StringView text, const IVpnImportFiles* files, VpnProfile* out, List<VpnImportedSecret>* secrets, String* why,
                      String* notes) const override {
    return import_vpn_config(allocator_, file_path, text, files, out, secrets, why, notes);
  }
  bool generate_key_pair(VpnProtocol protocol, String* private_key, String* public_key) const override {
    return generate_vpn_key_pair(allocator_, random_, protocol, private_key, public_key);
  }
  bool public_key(VpnProtocol protocol, StringView private_key, String* out) const override { return vpn_public_key(allocator_, protocol, private_key, out); }

 private:
  allocators::IAllocator& allocator_;
  mutable SerializedRandom random_;   // (new keys are drawn from it by const members)
  VpnProfiles profiles_;
  HostTrust known_servers_;
  VpnManager manager_;
};

}  // namespace network::vpn
