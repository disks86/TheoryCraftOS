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

// Resets and the decisions around them (docs/Hardware/AMD/AmdgpuCore.md 7.4, 7.5, 15.3, 15.4): the reset method chosen per SMU version,
// whether a device left running must be reset before init, whether it must be POSTed, the MODE1 sequence, and the "reset magic" test that
// tells whether VRAM survived.
//
// The SMU and PSP messages, the ATOM BIOS scratch flags and the PCI configuration space belong to other units (FirmwarePspSmu.md,
// AtomBios.md, the PCI layer); the MODE1 sequence reaches them through IMode1Platform.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// The SoC generation the reset rules are written for: SI/CIK/VI, then SOC15 (GC 9), NV (GC 10), SOC21 (GC 11), SOC24 (GC 12).
enum class SocClass : uint8_t { kLegacy, kSoc15, kNv, kSoc21, kSoc24, kUnknown };
SocClass soc_class(Family family, IpVersion gc);

// --- 15.3 reset methods --------------------------------------------------------------------------------------------------------------------
enum class ResetMethod : uint8_t { kLegacy, kMode1, kMode2, kBaco, kLink, kPci };
const char* reset_method_name(ResetMethod method);

struct ResetMethodInputs {
  SocClass soc = SocClass::kUnknown;
  IpVersion mp1;                          // the SMU's IP version
  bool apu = false;
  bool baco_supported = false;            // the SMU reports BACO (Vega 20: see vega20_baco_supported)
  bool hub_on_cpu_xgmi = false;           // the GPU's hub is attached to the CPU over XGMI
  bool pcie_link_reset_in_progress = false;
  int32_t gpu_recovery_option = -1;       // the GPU-recovery module option (-1 automatic)
  Optional<ResetMethod> forced;           // the reset-method module option
};
// The default of the 15.3 table, after the forced method where the family takes it (MODE1, MODE2, BACO everywhere; PCI on SOC15 and NV;
// any forced method becomes MODE2 on SOC15 with the hub on XGMI). SI, CIK and VI always use LEGACY.
ResetMethod select_reset_method(const ResetMethodInputs& inputs);
// Vega 20 supports BACO with PSP secure OS 0x80067 or later, and not with RAS enabled on SMU firmware up to 0x283400.
bool vega20_baco_supported(uint32_t psp_sos_version, bool ras_enabled, uint32_t smu_firmware_version);

// --- 15.3, 15.4: the reset magic -------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kResetMagicBytes = 64;
// Methods after which VRAM is always lost (LEGACY, LINK, BACO, MODE1); MODE2 and PCI decide by the magic.
bool reset_always_loses_vram(ResetMethod method);
class ResetMagic {
 public:
  // The first 64 bytes of the GART table as the CPU maps it (7.1 step 12, 15.4 step 7). False when fewer than 64 bytes are given.
  [[nodiscard]] bool record(ConstByteView gart_table);
  bool recorded() const { return recorded_; }
  // True when `gart_table` begins with the recorded bytes. A magic never recorded matches nothing.
  bool matches(ConstByteView gart_table) const;

 private:
  uint8_t bytes_[kResetMagicBytes] = {};
  bool recorded_ = false;
};
// 15.4 step 5: whether VRAM was lost through the reset just done.
bool vram_lost_after_reset(ResetMethod method, const ResetMagic& magic, ConstByteView gart_table);

// --- 7.4 reset before init -----------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kMp0C2pmsg81 = 0x0091;   // MP0 segment 0 (MPASP_SMN_C2PMSG_81 on SOC24): non-zero = the PSP secure OS runs
struct ResetOnInitInputs {
  SocClass soc = SocClass::kUnknown;
  bool apu = false;
  uint32_t psp_sign_of_life = 0;      // MP0_SMN_C2PMSG_81
  bool mc_needs_reset = false;        // SOC15: the memory controller reports that it needs a reset
  bool psp_tos_reload_needed = false; // SOC15: the PSP trusted OS must be reloaded
  bool passed_through = false;
};
bool need_reset_on_init(const ResetOnInitInputs& inputs);

// --- 7.5 POST ----------------------------------------------------------------------------------------------------------------------------------
inline constexpr const char* kFijiSmcFirmware = "amdgpu/fiji_smc.bin";
inline constexpr uint32_t kFijiSmcMinimumVersion = 0x00160E00;
// Rule 2 of 7.5: POST is forced when the image could not be loaded (null), is too short to hold word 69, or its version word (32-bit word 69,
// little-endian) is below 0x00160E00.
bool fiji_smc_forces_post(const ConstByteView* smc_image);
struct PostInputs {
  bool virtual_function = false;
  bool bios_skipped = false;              // the video BIOS is to be skipped, or optional and absent
  bool fiji_passed_through = false;
  bool fiji_smc_forces_post = false;      // fiji_smc_forces_post()
  bool minimal_xgmi_bringup = false;      // the bring-up before a whole hive is reset
  bool reset_just_done = false;
  Family family = Family::kUnknown;
  bool atom_scratch_uninitialized = false;   // Bonaire and later: the ATOM BIOS scratch register (AtomBios.md)
  uint32_t config_memsize = 0;               // before Bonaire: CONFIG_MEMSIZE
};
bool need_post(const PostInputs& inputs);
// GC 9.4.3, 9.4.4, 9.5.0 and 11.0.0 and later wait for the PSP boot loader before the ATOM asic_init.
bool post_waits_for_psp_bootloader(IpVersion gc);

// --- 15.3 MODE1 ----------------------------------------------------------------------------------------------------------------------------------
class IMode1Platform {
 public:
  virtual void set_engine_hung_flag(bool hung) = 0;   // the ATOM BIOS "engine hung" scratch flag (AtomBios.md)
  [[nodiscard]] virtual bool save_pci_config() = 0;
  [[nodiscard]] virtual bool restore_pci_config() = 0;
  virtual void set_bus_master(bool enabled) = 0;
  [[nodiscard]] virtual bool send_mode1() = 0;        // the SMU MODE1 message where supported, otherwise the PSP reset command
  [[nodiscard]] virtual bool wait_psp_bootloader() = 0;

 protected:
  constexpr IMode1Platform() = default;
  ~IMode1Platform() = default;
};
enum class Mode1Status : uint8_t { kOk, kSaveFailed, kResetFailed, kRestoreFailed, kBootloaderTimeout, kMemsizeTimeout };
inline constexpr uint32_t kDefaultUsecTimeout = 100'000;
// The sequence of 15.3: hung flag, save configuration space, bus mastering off, MODE1, restore, PSP boot loader, NBIO memory size no longer
// all-ones (polled every microsecond up to `timeout_us`), hung flag cleared. The flag stays set when the sequence fails.
[[nodiscard]] Mode1Status mode1_reset(AmdCoreMmio& mmio, IMode1Platform& platform, uint32_t memsize_word,
                                      uint32_t timeout_us = kDefaultUsecTimeout);

}  // namespace hardware::amd_core
