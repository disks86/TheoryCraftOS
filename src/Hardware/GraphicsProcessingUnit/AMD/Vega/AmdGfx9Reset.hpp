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

// The full resets of docs/Hardware/AMD/Vega.md 15.6 and their recovery (AmdgpuCore.md 15.3, 15.4; FirmwarePspSmu.md 15.9;
// AtomBios.md 7.6 and 5.1):
//   - PciConfigSnapshot: the PCI configuration space a reset loses (the type-0 header and the Resizable BAR controls), saved before and
//     written back after, in the order D51 gives;
//   - AmdGfx9AtomHost: the ATOM interpreter's view of a GFX9 GPU (registers through the register BAR, PCI configuration through the
//     bus; no PLL or MC spaces, as on every amdgpu chip, AtomBios.md 6.1);
//   - gfx9_mode1_reset: AmdgpuCore's MODE1 sequence (amd_core::mode1_reset) with the PSP form of FirmwarePspSmu.md 15.9;
//   - gfx9_mode2_reset: the APU mode 2 of 15.6 (the SMU message of FirmwarePspSmu.md 15.9) with the engine-hung flag around it;
//   - post_after_gfx9_reset: the ATOM asic_init (v2.1 form) after a reset (AmdgpuCore.md 15.4 step 4), which clears the flag again.
// The device (AmdGfx9Device::reset_asic) puts these together with the 7.12 fini before and the bring-up after (15.4 steps 2-9).
// BACO is not reachable: it needs the started discrete SMU (FirmwarePspSmu.md 15.8), which needs VRAM tables (G-SMUVRAM, R3).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"

namespace hardware::amd_gfx9 {

enum class ResetStatus : uint8_t {
  kOk,
  kDropped,            // 15.6: this part does not carry out an ASIC reset (device 0x15DD; 0x15D8 rev >= 8 outside an aborted S3)
  kNotRunning,         // the engines were never started: no PSP or SMU to reset through
  kNotSupported,       // the method cannot run on this chip (BACO: G-SMUVRAM; mode 2 on a discrete chip; no method)
  kSaveFailed,         // the PCI configuration space did not answer
  kResetFailed,        // the PSP or SMU refused or did not answer the reset
  kRestoreFailed,      // the configuration space could not be written back (the device stayed off the bus)
  kMemsizeTimeout,     // the memory controller did not come back (RCC_CONFIG_MEMSIZE stayed all ones)
  kNoVbios,            // no video BIOS to POST with (AmdGfx9Device::vbios() was null)
  kPostFailed,         // ASIC_Init failed (the report has the run)
  kResumeFailed,       // the bring-up after the reset stopped (the report has the stage)
};
const char* reset_status_name(ResetStatus status);
const char* reset_method_name(ResetMethod method);

// --- PCI configuration ---------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kPciHeaderDwords = 16;       // the type-0 header, 0x00-0x3F
inline constexpr uint32_t kMaxRebarControls = 6;       // PCIe: at most six resizable BARs

class PciConfigSnapshot {
 public:
  // Reads the header and every Resizable BAR control. False (nothing kept) when the device reads all ones (it is off the bus).
  [[nodiscard]] bool save(const IPciBus& pci, PciAddress address);
  // D51: the Resizable BAR sizes first (a BAR takes its size before its address), then header dwords 15 down to 1 that read back
  // different, the command dword with the status half 0 (its write-one-to-clear bits are left alone); the identification (dword 0) and
  // class (dword 2) are read-only. False when nothing was saved, the device reads all ones, or a BAR or the command's memory and
  // bus-master bits do not read back as saved.
  [[nodiscard]] bool restore(const IPciBus& pci, PciAddress address) const;
  bool saved() const { return saved_; }
  uint32_t header(uint32_t dword) const { return dword < kPciHeaderDwords ? header_[dword] : 0; }
  uint32_t rebar_controls() const { return rebar_count_; }

 private:
  uint32_t header_[kPciHeaderDwords] = {};
  uint16_t rebar_at_[kMaxRebarControls] = {};
  uint32_t rebar_control_[kMaxRebarControls] = {};
  uint8_t rebar_count_ = 0;
  bool saved_ = false;
};

// --- ATOM host -------------------------------------------------------------------------------------------------------------------------------
class AmdGfx9AtomHost final : public amd_atom::IAmdAtomHost {
 public:
  // `pci` may be null (configuration space then unreachable: the interpreter counts the access).
  AmdGfx9AtomHost(amd_core::AmdCoreMmio& mmio, const IPciBus* pci, PciAddress address) : mmio_(mmio), pci_(pci), address_(address) {}
  uint32_t read_register(uint32_t index) override { return mmio_.read(index); }
  void write_register(uint32_t index, uint32_t value) override { mmio_.write(index, value); }
  bool read_pll(uint8_t, uint32_t*) override { return false; }
  bool write_pll(uint8_t, uint32_t) override { return false; }
  bool read_mc(uint8_t, uint32_t*) override { return false; }
  bool write_mc(uint8_t, uint32_t) override { return false; }
  // 1, 2 or 4 bytes inside one dword of the 4 KiB space; a write of less than a dword reads, merges and writes the dword.
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override;
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override;

 private:
  [[nodiscard]] static bool fits(uint32_t offset, uint8_t bytes);
  amd_core::AmdCoreMmio& mmio_;
  const IPciBus* pci_;
  PciAddress address_;
};

// --- The reset messages ------------------------------------------------------------------------------------------------------------------
class IResetFirmware {
 public:
  // FirmwarePspSmu.md 15.9 PSP form: C2PMSG_64 = MODE1_RST, 500 ms, then the variant's C2PMSG_33 wait (AmdFwPsp::mode1_reset).
  [[nodiscard]] virtual bool psp_mode1_reset() = 0;
  // FirmwarePspSmu.md 15.9: DeviceDriverReset / GfxDeviceDriverReset with 2 (AmdGfx9ApuSmu::mode2_reset).
  [[nodiscard]] virtual bool smu_mode2_reset() = 0;

 protected:
  constexpr IResetFirmware() = default;
  ~IResetFirmware() = default;
};

struct ResetTarget {
  amd_core::AmdCoreMmio* mmio = nullptr;
  const IPciBus* pci = nullptr;
  PciAddress address{0, 0, 0};
  amd_atom::IAmdAtomHost* atom = nullptr;   // the engine-hung flag of BIOS_SCRATCH_3 (AtomBios.md 5.1); null: no VBIOS, no flag
  uint32_t scratch_base = 0;                // BIOS_SCRATCH_0 (dword index, from the VBIOS firmware_info)
  uint32_t memsize_dword = 0;               // RCC_CONFIG_MEMSIZE (NBIO segment 2 + 0xC3, 7.2 step 3)
};

// AmdgpuCore.md 15.3 MODE1: hung flag, save, bus mastering off, the PSP reset, restore, (the boot loader: the PSP's own C2PMSG_33 wait,
// D51), RCC_CONFIG_MEMSIZE no longer all ones within `timeout_us`, hung flag cleared. The configuration space is restored after a failed
// message too.
[[nodiscard]] ResetStatus gfx9_mode1_reset(const ResetTarget& target, IResetFirmware& firmware,
                                           uint32_t timeout_us = amd_core::kDefaultUsecTimeout);
// 15.6 / FirmwarePspSmu.md 15.9 mode 2 (D51): hung flag, the SMU message; the memory controller and the configuration space are kept
// (15.9 restores the configuration space on the 13.0.6 class only). The flag stays set until the POST clears it.
[[nodiscard]] ResetStatus gfx9_mode2_reset(const ResetTarget& target, IResetFirmware& firmware);

// AmdgpuCore.md 15.4 step 4 / AtomBios.md 7.6: ASIC_Init v2.1 with memflag 0 on an interpreter made for this run (the FB scratch size of
// 7.5 from the image), then the engine-hung flag cleared. kPostFailed when the image has no usable ASIC_Init or it fails; `result` gets
// the interpreter's answer.
[[nodiscard]] ResetStatus post_after_gfx9_reset(allocators::IAllocator& allocator, driver::ITimeSource& time,
                                                const amd_atom::AmdAtomImage& image, amd_atom::IAmdAtomHost& host, uint32_t scratch_base,
                                                amd_atom::AtomPostResult* result);

}  // namespace hardware::amd_gfx9
