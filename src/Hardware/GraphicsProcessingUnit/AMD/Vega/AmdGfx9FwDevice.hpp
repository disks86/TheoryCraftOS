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

// The GFX9 GPU as FirmwarePspSmu sees it (FirmwarePspSmu.md section 4, `IAmdFwDevice`): the register BAR, the segment bases of Vega.md 4.2
// for MP0, MP1, THM, SMUIO, GC, PWR and NBIO, SMN through the NBIO's PCIE index pair (AmdCoreMmio), the HDP flush of 10.4 and the
// invalidate of the GMC, and GPU buffers from the GTT (AmdGfx9Gtt).
//
// Buffers: the shared layer maps BAR 0 only as a register space (no CPU byte view of VRAM, integration request R3), so every buffer is
// GTT memory: Placement::Gtt and VramOrGtt are served from the GTT, Placement::Vram is refused (false; FirmwarePspSmu asks for it only
// for an SR-IOV or XGMI private buffer and for SMU tables marked VRAM-only). Before the GTT exists (the probe) allocate() fails.
//
// Also the thermal reading of 15.7 through FirmwarePspSmu's THM block (`temperature_millicelsius`).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Nbio.hpp"

namespace hardware::amd_gfx9 {

// A 1.3 version in FirmwarePspSmu's form.
constexpr amd_fw::IpVersion fw_version(uint32_t encoded) {
  return amd_fw::IpVersion{static_cast<uint8_t>(encoded >> 24), static_cast<uint8_t>(encoded >> 16), static_cast<uint8_t>(encoded >> 8)};
}

enum class TemperatureSource : uint8_t {
  kCtfTemp,       // 15.7 / FirmwarePspSmu.md 15.4 "powerplay Vega": CG_MULT_THERMAL_STATUS.CTF_TEMP (Vega 10, 12, 20)
  kSmuMetrics,    // FirmwarePspSmu.md 15.4 "SOC15 dGPUs with swsmu" and the APUs: the SMU metrics table (needs the running SMU)
};
TemperatureSource temperature_source(Chip chip);

class AmdGfx9FwDevice final : public amd_fw::IAmdFwDevice {
 public:
  AmdGfx9FwDevice(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, uint64_t vram_bytes)
      : mmio_(mmio), chip_(chip), bases_(bases), vram_bytes_(vram_bytes) {}
  AmdGfx9FwDevice(const AmdGfx9FwDevice&) = delete;
  AmdGfx9FwDevice& operator=(const AmdGfx9FwDevice&) = delete;

  // The parts that come later in the bring-up (null: not there yet). The HDP flush goes through the NBIO, the invalidate through the
  // GMC, buffers through the GTT.
  void attach(AmdGfx9Nbio* nbio, AmdGfx9Gmc* gmc, AmdGfx9Gtt* gtt) {
    nbio_ = nbio;
    gmc_ = gmc;
    gtt_ = gtt;
  }
  void set_vram_bytes(uint64_t bytes) { vram_bytes_ = bytes; }
  amd_core::AmdCoreMmio& mmio() { return mmio_; }
  Chip chip() const { return chip_; }
  const Bases& chip_bases() const { return bases_; }

  // --- IAmdFwDevice
  driver::IRegisterSpace& registers() override { return mmio_.space(); }
  [[nodiscard]] bool segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const override;
  uint32_t smn_read32(uint32_t address) override;
  void smn_write32(uint32_t address, uint32_t value) override;
  void hdp_flush() override;
  void hdp_invalidate() override;
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override;
  void release(amd_fw::GpuBuffer& buffer) override;
  uint64_t vram_bytes() const override { return vram_bytes_; }

  // 15.7: the current temperature in millidegrees C, or false when this chip's reading needs the SMU metrics table (not running here)
  // or the THM block cannot be addressed.
  [[nodiscard]] bool temperature_millicelsius(int32_t* out);

 private:
  amd_core::AmdCoreMmio& mmio_;
  Chip chip_;
  Bases bases_;
  uint64_t vram_bytes_;
  AmdGfx9Nbio* nbio_ = nullptr;
  AmdGfx9Gmc* gmc_ = nullptr;
  AmdGfx9Gtt* gtt_ = nullptr;
};

}  // namespace hardware::amd_gfx9
