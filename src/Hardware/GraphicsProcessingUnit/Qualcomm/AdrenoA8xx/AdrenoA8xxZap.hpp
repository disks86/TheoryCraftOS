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

// The zap shader (docs/Hardware/Qualcomm/AdrenoA8xx.md section 8 "Files": an MDT/MBN image loaded through the secure monitor with PAS id 13;
// the procedure is AdrenoGmu.md section 8.6). Loaded once per system boot: after a success every later init gets Loaded without a call (A6xx and
// later have no resume call, only CP_SET_SECURE_MODE is repeated). A platform without a zap shader (no `zap-shader` node, no `memory-region`, no
// secure world, or "not supported" from it) takes the "no zap" path at once and on every later init, as section 8.6 recommends instead of Linux's
// one failed init. "Not ready" is not remembered: the next init asks again.
//
// Locking: the device calls it from its init path, which its own lock serializes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a8xx {

struct ZapNode {
  bool present = false;          // the GPU node has a `zap-shader` child
  bool memory_region = false;    // the child has a `memory-region`
  StringView firmware_name;      // its `firmware-name`, empty when absent (requested directly when present)
};

class AdrenoA8xxZap {
 public:
  // `catalog_name`: the chip table's zap name (AdrenoA8xxFirmware's firmware_names().zap), used through the loader fallbacks when the node has no
  // `firmware-name`. `secure` may be null (no SCM conduit).
  [[nodiscard]] adreno_cs::ZapResult load(adreno_gmu::IAdrenoGmuSecureWorld* secure, const ZapNode& node, StringView catalog_name);
  bool loaded() const { return state_ == State::Loaded; }
  bool absent() const { return state_ == State::Absent; }
  // What the secure world answered last (for the log).
  adreno_gmu::SecureStatus last_status() const { return last_; }

 private:
  enum class State : uint8_t { Unknown, Loaded, Absent };
  State state_ = State::Unknown;
  adreno_gmu::SecureStatus last_ = adreno_gmu::SecureStatus::Ok;
};

}  // namespace hardware::adreno_a8xx
