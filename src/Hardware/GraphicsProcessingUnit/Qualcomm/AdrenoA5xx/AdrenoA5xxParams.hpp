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

// The kernel-to-user parameters of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 17) over adreno_cs's GET_PARAM / SET_PARAM decoding
// (docs/Hardware/Qualcomm/AdrenoCommandStream.md 17.1):
//
//   a5xx_device_info()  the fixed values: GPU_ID 505...540, GMEM_SIZE, CHIP_ID (the chip ID only: A5xx always has a GPU_ID), MAX_FREQ (the fast
//                       rate), GMEM_BASE 0x100000, PRIORITIES (rings x 3), HIGHEST_BANK_BIT, UBWC_SWIZZLE / MACROTILE_MODE (UBWC 1.0, see
//                       below), UCHE_TRAP_BASE 0x0001ffffffff0000; no PRR, no ray tracing, no AQE
//   AdrenoA5xxParams    the run-time values from the device: TIMESTAMP (the always-on counter, powering the GPU up), FAULTS (recoveries),
//                       SUSPENDS (runtime suspends); SET_PARAM with SYSPROF 2 holding off runtime suspend while any file asks for it, and
//                       EN_VM_BIND refused (A5xx has no per-process page tables, 17)
//
// UBWC_SWIZZLE and MACROTILE_MODE: the document names the parameters but gives no values. On every SoC with a highest bank bit the A5xx SoCs
// have UBWC 1.0 (all three swizzle levels, 4-channel macrotiling); MSM8956/8976 have none (0). Taken from the reference trees as facts (status file).
//
// Locking: AdrenoA5xxParams keeps the SYSPROF hold count under its own mutex and calls into the device (which locks itself) with it held; the
// device never calls back. Lock order: params mutex -> device mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::adreno_a5xx {

// (kGmemBase and kUcheTrapBase: AdrenoA5xxHwInit.hpp, which programs them.)
inline constexpr uint32_t kUbwc1Swizzle = 0x7;                    // levels 1, 2 and 3
inline constexpr uint32_t kSysprofNoSuspend = 2;

// `chip_id`: the node's chip ID (one of chip.chip_ids). `soc_hbb`: soc_highest_bank_bit() of the machine (0 for MSM8956/8976, which have no UBWC); `highest_bank_bit` the value the device runs with.
adreno_cs::uapi::DeviceInfo a5xx_device_info(const ChipInfo& chip, uint32_t chip_id, uint8_t highest_bank_bit, uint8_t soc_hbb, uint64_t fast_hz, uint32_t rings);

class AdrenoA5xxParams final : public adreno_cs::uapi::IParamSource {
 public:
  AdrenoA5xxParams(AdrenoA5xxDevice& device, const adreno_cs::uapi::DeviceInfo& info) : device_(device), info_(info) {}
  AdrenoA5xxParams(const AdrenoA5xxParams&) = delete;
  AdrenoA5xxParams& operator=(const AdrenoA5xxParams&) = delete;

  // GET_PARAM for one open file.
  [[nodiscard]] adreno_cs::uapi::Err get(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::FileState& file, uint64_t* value);
  // SET_PARAM for one open file. SYSPROF takes effect here (a change to or from 2 moves the hold count); EN_VM_BIND = 1 is Inval; COMM and CMDLINE
  // come back as `action` for the caller to copy (they touch no hardware). On an error the file is unchanged.
  [[nodiscard]] adreno_cs::uapi::Err set(const adreno_cs::uapi::ParamArgs& args, adreno_cs::uapi::FileState& file, adreno_cs::uapi::SetAction* action);
  // The file closes: its SYSPROF hold, if any, goes.
  void close(adreno_cs::uapi::FileState& file);
  uint32_t sysprof_holders() const { return holders_; }
  const adreno_cs::uapi::DeviceInfo& info() const { return info_; }

  // IParamSource.
  [[nodiscard]] bool read_always_on(uint64_t* value) override { return device_.read_always_on(value); }
  uint64_t global_faults() override { return device_.recoveries(); }
  uint64_t suspends() override { return device_.runtime_suspends(); }

 private:
  [[nodiscard]] bool hold(bool on);
  AdrenoA5xxDevice& device_;
  adreno_cs::uapi::DeviceInfo info_;
  kernel::Mutex mutex_;
  uint32_t holders_ = 0;
};

}  // namespace hardware::adreno_a5xx
