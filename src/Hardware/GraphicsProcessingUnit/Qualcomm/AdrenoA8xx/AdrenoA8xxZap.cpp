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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxZap.hpp"

namespace hardware::adreno_a8xx {

using adreno_cs::ZapResult;
using adreno_gmu::SecureStatus;

ZapResult AdrenoA8xxZap::load(adreno_gmu::IAdrenoGmuSecureWorld* secure, const ZapNode& node, StringView catalog_name) {
  if (state_ == State::Loaded) return ZapResult::Loaded;
  if (state_ == State::Absent) return ZapResult::NoNode;
  // Steps 1 and 3: no node, no reserved region, or no secure world: the "no zap" path for good.
  if (!node.present || !node.memory_region || secure == nullptr || !secure->present()) {
    state_ = State::Absent;
    return ZapResult::NoNode;
  }
  // Step 2.
  last_ = secure->pas_ready();
  if (last_ == SecureStatus::NotReady) return ZapResult::PasUnavailable;
  if (last_ == SecureStatus::NotSupported) {
    state_ = State::Absent;
    return ZapResult::NoNode;
  }
  if (last_ != SecureStatus::Ok) [[unlikely]] return ZapResult::Failed;
  // Step 4: the node's name directly, else the catalog's through the loader; no name at all is an error.
  const bool direct = !node.firmware_name.empty();
  const StringView name = direct ? node.firmware_name : catalog_name;
  if (name.empty()) [[unlikely]] return ZapResult::Failed;
  // Steps 5 and 6.
  last_ = secure->load_and_start(adreno_gmu::kGpuPasId, name, direct);
  switch (last_) {
    case SecureStatus::Ok: state_ = State::Loaded; return ZapResult::Loaded;
    case SecureStatus::NotReady: return ZapResult::PasUnavailable;
    case SecureStatus::NotSupported: state_ = State::Absent; return ZapResult::NoNode;
    case SecureStatus::TooLarge:
    case SecureStatus::NoImage:
    case SecureStatus::Failed: break;
  }
  return ZapResult::Failed;
}

}  // namespace hardware::adreno_a8xx
