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

// The PSP half of AmdNavi2xBringUpTest: a Navi 21 AmdNavi2xPsp on the firmware unit's PSP model (FakeAmdFwPsp on its own FakeAmdFwGpu)
// with the made-up files of FakeAmdNavi2xPspFiles.hpp, wrapped in an AmdNavi2xPspBlock. It is built in its own file
// (AmdNavi2xBringUpPspSide.cpp) because the PSP's and the SMU's FirmwarePspSmu headers cannot be included together (see
// AmdNavi2xFirmwareBlock.hpp); this header names neither.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <functional>
#include <memory>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xFirmwareBlock.hpp"

namespace navi2xpspside {

// kNoVcnAddress: the PSP loads the VCN images but reports no firmware address for them.
enum class Fault : uint8_t { kNone, kMissingSos, kRingRefused, kNoVcnAddress };

class PspSide {
 public:
  virtual ~PspSide() = default;
  virtual hardware::amd_navi2x::IAmdNavi2xPspBlock& block() = 0;
  // Commands the PSP received (all, and of one GFX command id: 1 LOAD_TA, 4 LOAD_ASD, 6 LOAD_IP_FW).
  virtual size_t commands() const = 0;
  virtual uint32_t commands_of(uint32_t id) const = 0;
  virtual int trainings() const = 0;           // memory-training hook calls
  virtual bool psp_ready() const = 0;          // AmdNavi2xPsp::ready()
  virtual bool buffer_valid() const = 0;       // the firmware buffer is held
  virtual bool loaded_pfp() const = 0;         // the last report lists the PFP image
  virtual bool status_ok() const = 0;
  virtual bool status_missing_file() const = 0;
  virtual bool status_psp_failed() const = 0;
  virtual bool failed_at_ring() const = 0;     // the last report stopped at the KM ring step
  virtual bool report_clean() const = 0;       // the last report has no failed step
  // LOAD_IP_FW commands of one GFX firmware type (0xD VCN, 0x3A VCN1, 0x31 / 0x32 VCN0_RAM / VCN1_RAM), counted over the whole run.
  virtual uint32_t ip_fw_loads_of_type(uint32_t type) const = 0;
  // Called on every PSP command (before it completes).
  std::function<void()> on_command;
};

std::unique_ptr<PspSide> make_navi21_psp_side(Fault fault = Fault::kNone, bool virtual_function = false);

inline constexpr uint32_t kLoadIpFw = 6;
inline constexpr uint32_t kFwTypeVcn = 0xD, kFwTypeVcn1 = 0x3A, kFwTypeVcn0Ram = 0x31, kFwTypeVcn1Ram = 0x32;
// Where the model PSP places the VCN images (inside Navi 21's 16 GiB FB aperture at 0x80'0000'0000).
inline constexpr uint64_t kVcnTmr = 0x0000008300000000ull, kVcnTmrStride = 0x100000;

}  // namespace navi2xpspside
