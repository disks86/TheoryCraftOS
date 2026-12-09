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
#include "Network/Vpn/VpnService.hpp"

namespace network::vpn {

VpnService::VpnService(allocators::IAllocator& allocator, filesystem::IFileSystem* files, NetworkStackSet& stacks, crypto::IRandom& random,
                       const crypto::TrustStore* trust)
    : allocator_(allocator), random_(random), profiles_(allocator, files), known_servers_(allocator),
      manager_(allocator, stacks, profiles_, random_, trust, known_servers_) {
  profiles_.set_random(&random_);
  profiles_.load_known_servers(known_servers_);
}

bool VpnService::start() {
  if (!manager_.start()) [[unlikely]] return false;
  const uint32_t first = startup_profile();
  if (first) static_cast<void>(manager_.connect(first));   // (its failure shows in status(), like any connection's)
  return true;
}

uint32_t VpnService::startup_profile() const {
  List<uint32_t> ids(allocator_);
  profiles_.auto_connect_ids(&ids);
  String last(allocator_);
  uint64_t last_id = 0;
  if (profiles_.text(VpnProfiles::kSettingLastProfile, &last))
    for (char c : last.view()) last_id = (uint32_t(c - '0') < 10 && last_id < 0xFFFFFFFFull) ? last_id * 10 + uint32_t(c - '0') : 0;
  uint32_t first = ids.count() ? ids[0] : 0;
  for (uint32_t id : ids.view()) first = id == last_id ? id : first;
  return first;
}

bool VpnService::connect(uint32_t profile_id) {
  if (!manager_.connect(profile_id)) return false;
  String number(allocator_);
  // (remembered so the windows can offer it first next time)
  if (number.append_uint(profile_id)) static_cast<void>(profiles_.set_text(VpnProfiles::kSettingLastProfile, number.view()));
  return true;
}

bool VpnService::remove_profile(uint32_t id) {
  if (manager_.status().profile_id == id) manager_.disconnect();
  return profiles_.remove(id);
}

}  // namespace network::vpn
