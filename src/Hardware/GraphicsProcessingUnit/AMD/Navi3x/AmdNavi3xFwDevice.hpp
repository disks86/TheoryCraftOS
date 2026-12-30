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

// What the FirmwarePspSmu unit needs from a GC 11 device (FirmwarePspSmu.md section 4), over the parts of this unit:
//
//   - registers: the register BAR; segment bases from the IP discovery table (MP0, MP1, THM, SMUIO, GC, PWR, NBIO);
//   - SMN: the NBIO model's PCIe index/data pair (AmdNavi3xNbio::smn_read / smn_write; GC 11 has no SMC_IND pair). A read the pair cannot
//     carry (no pair indexed on this NBIO model) answers 0xFFFFFFFF, the value of a register that does not answer; such a write is dropped
//     and counted (smn_failures()), since the interface has no error return;
//   - HDP: the flush of the device (IHdpFlush, the COMMON block's policy); HDP 6 has no read-cache invalidate (AmdgpuCore.md 6.9), so
//     hdp_invalidate() has nothing to write;
//   - memory: GTT buffers from AmdNavi3xMemory (GART addresses, zeroed), VRAM buffers from its CPU-visible VRAM after the scratch page.
//     Placement::VramOrGtt goes to VRAM on the discrete chips (where the PSP's TMR lives in VRAM, the "system physical address" of
//     FirmwarePspSmu.md 7.2 step 9) and to GTT on the APUs (whose VRAM is a carve-out of system memory), falling back to GTT when VRAM is
//     full; Placement::Vram has no fallback.
//
// Thread-safe as far as its parts are: AmdNavi3xMemory locks itself, the NBIO pair is serialised by AmdCoreMmio.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"

namespace hardware::amd_navi3x {

// The discovery IP of a firmware-unit IP (false for one the table does not model).
[[nodiscard]] bool discovery_ip(amd_fw::Ip ip, amd_core::Ip* out);

class AmdNavi3xFwDevice final : public amd_fw::IAmdFwDevice {
 public:
  // The cookie bit that marks a VRAM buffer (the rest is the GTT buffer id or the VRAM offset >> 12).
  static constexpr uint64_t kVramCookie = 1ull << 63;

  AmdNavi3xFwDevice(driver::IRegisterSpace& registers, const amd_core::DiscoveryTable& table, AmdNavi3xNbio& nbio, IHdpFlush& hdp,
                    AmdNavi3xMemory& memory, uint64_t vram_bytes, bool apu)
      : registers_(registers), table_(table), nbio_(nbio), hdp_(hdp), memory_(memory), vram_bytes_(vram_bytes), apu_(apu) {}

  driver::IRegisterSpace& registers() override { return registers_; }
  [[nodiscard]] bool segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const override;
  uint32_t smn_read32(uint32_t address) override;
  void smn_write32(uint32_t address, uint32_t value) override;
  void hdp_flush() override;
  void hdp_invalidate() override {}   // HDP 6: no read cache to invalidate (see the header comment)
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override;
  void release(amd_fw::GpuBuffer& buffer) override;
  uint64_t vram_bytes() const override { return vram_bytes_; }

  uint32_t smn_failures() const { return __atomic_load_n(&smn_failures_, __ATOMIC_RELAXED); }
  uint32_t hdp_failures() const { return __atomic_load_n(&hdp_failures_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] bool allocate_gtt(uint64_t bytes, uint64_t alignment, amd_fw::GpuBuffer* out);
  [[nodiscard]] bool allocate_vram(uint64_t bytes, uint64_t alignment, amd_fw::GpuBuffer* out);

  driver::IRegisterSpace& registers_;
  const amd_core::DiscoveryTable& table_;
  AmdNavi3xNbio& nbio_;
  IHdpFlush& hdp_;
  AmdNavi3xMemory& memory_;
  uint64_t vram_bytes_;
  bool apu_;
  uint32_t smn_failures_ = 0;   // atomics: counted from any thread
  uint32_t hdp_failures_ = 0;
};

}  // namespace hardware::amd_navi3x
