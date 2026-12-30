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

// The kernel-to-user facts of docs/Hardware/AMD/SouthernSeaIslands.md section 17, answered through the AmdgpuCore unit's INFO
// interface (AmdCoreInfo.hpp: IAmdInfoDevice, the READ_MMR_REG source IReadMmrSource):
//   - DEV_INFO: family ("SI" 110, "CI" 120 for Bonaire / Hawaii, "KV" 125 for Kaveri / Kabini / Mullins), external revision (1.2), SE and
//     SH counts, the enabled render-backend mask (7.6 step 5), CU bitmaps and the always-on CUs (7.6 step 6, 15.3), memory type and bus
//     width (1.2, 9.7), the VM range of 9.1 and the fragment limit of 7.5, the timer clock of 15.5;
//   - READ_MMR_REG: the registers whose facts section 17 lists (GB_ADDR_CONFIG, MC_ARB_RAMCFG, the 32 GB_TILE_MODE and, on GFX7, the 16
//     GB_MACROTILE_MODE words, the render-backend disables and PA_SC_RASTER_CONFIG per SE / SH) and the status registers of 5.2, read from
//     the hardware with the GRBM_GFX_INDEX selection of 6.3 for the banked ones;
//   - HW_IP_INFO / HW_IP_COUNT: GFX and DMA (two engines) when the engines run; UVD and VCE are listed by the chip table but not valid
//     until their engines run (checklist I2), so they answer zeros;
//   - FW_VERSION: the ucode and feature versions of the loaded images (8.2; 0 for legacy radeon files);
//   - TIMESTAMP: the RLC GPU clock counter (capture, then LSB and MSB).
// The facts are a snapshot the device hands over after its bring-up (and again after a resume); the VBIOS ones (reference clock, default
// engine and memory clocks) are AmdSiVbios::facts(), and VBIOS SIZE / IMAGE / INFO answer from the image set_vbios() hands
// over; dynamic power management is off until J5.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmSensors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVm.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_si {

// What the device knows after its bring-up.
struct InfoFacts {
  Identity identity;                       // device ID and PCI revision
  uint32_t internal_revision = 0;          // CC_DRM_ID_STRAPS bits 31:28 (1.2)
  uint32_t external_revision = 0;
  MemoryInfo memory;                       // MC_SEQ_MISC0 (discrete cards)
  uint32_t mc_arb_ramcfg = 0, mc_shared_chmap = 0;
  GfxConfig gfx;                           // 7.6 (tile words, RB masks, active CUs)
  VmSpaceLayout vm;                        // the per-process space (9.1)
  // 15.5 timer clock inputs: the reference clock of the VBIOS firmware-info table (VbiosFacts::reference_khz()) and the three registers the rule reads.
  uint32_t reference_khz = 0;
  uint32_t cg_clkpin_cntl = 0, cg_clkpin_cntl_2 = 0, general_pwrmgt = 0;
  uint32_t default_sclk_10khz = 0, default_mclk_10khz = 0;   // VBIOS firmware-info table (VbiosFacts)
  uint64_t vram_bytes = 0, visible_vram_bytes = 0;
  uint64_t vram_pinned = 0, visible_pinned = 0;              // what the kernel's own buffers hold
  uint64_t gtt_bytes = 0, gtt_pinned = 0;                    // the GART range and what the kernel mapped in it
  uint32_t vram_lost = 0;                                    // resumes that lost video memory (15.7)
  bool engines_running = false;
  bool gfx_ring_ready = false;
  uint8_t compute_rings_ready = 0;                           // GFX6 CP rings 1 and 2, GFX7 the two MEC queues
  uint8_t dma_rings_ready = 0;                               // DMA / SDMA engines whose ring and IB tests passed
};

// 17: AMDGPU_FAMILY_SI for GFX6, _CI for Bonaire and Hawaii, _KV for the GFX7 APUs.
uint32_t info_family(Chip chip);
// AMDGPU_VRAM_TYPE_* of MC_SEQ_MISC0 (1.2): GDDR5 or DDR3; unknown for anything else and on the APUs (whose memory type is in the VBIOS).
uint32_t info_vram_type(const ChipInfo& info, const MemoryInfo& memory);
// 9.7: channels times channel width; 0 when the channel code is not listed.
uint32_t info_vram_bit_width(Generation generation, uint32_t mc_shared_chmap, uint32_t mc_arb_ramcfg);
// 15.3: the first two active CUs of an SH's bitmap.
constexpr uint32_t always_on_cus(uint32_t active) {
  const uint32_t first = active & (0u - active);
  const uint32_t rest = active ^ first;
  return first | (rest & (0u - rest));
}
// DEV_INFO's input from the facts.
void fill_info_state(const InfoFacts& facts, amd_core::AmdInfoDeviceState& out);
// The IP blocks of HW_IP_INFO / HW_IP_COUNT.
amd_core::AmdInfoBlock info_block(const InfoFacts& facts, amd_core::InfoBlock which);
// The rings of an IP type that are ready (HW_IP_INFO available_rings).
uint32_t info_user_rings(const InfoFacts& facts, uint32_t hw_ip);
// FW_VERSION of one image (zeros when it is not loaded or has no such image); for kSdma `index` 1 is engine 1 (its own image or the
// shared one).
amd_core::AmdInfoFirmware info_firmware(const AmdSiFirmware* firmware, amd_core::InfoFirmware which, uint32_t index);

// READ_MMR_REG allow list. `dword` is the register's dword offset; `banked` says whether it is selected per SE / SH (6.3).
[[nodiscard]] bool read_mmr_allowed(Generation generation, uint32_t dword, bool* banked);

class AmdSiInfo final : public amd_core::IAmdInfoDevice, public amd_core::IReadMmrSource {
 public:
  AmdSiInfo(AmdSiRegisterAccess& access, const AmdSiFirmware* firmware) : access_(access), firmware_(firmware) {}
  AmdSiInfo(const AmdSiInfo&) = delete;
  AmdSiInfo& operator=(const AmdSiInfo&) = delete;

  // A new snapshot (after the bring-up and after each resume).
  void set_facts(const InfoFacts& facts);
  InfoFacts facts();
  // The video BIOS image and its identification strings (AtomBios.md 7.7) with the firmware revision. Both must outlive this object, or be
  // replaced first (an empty view and null strings: no VBIOS).
  void set_vbios(ConstByteView image, const amd_atom::AtomStrings* strings, uint32_t firmware_revision);
  // The running DPM's sensors (AmdSiSiPower on GFX6), or null without DPM. Must outlive this object, or be replaced with null first.
  void set_dpm_sensors(IAmdSiDpmSensors* sensors) { __atomic_store_n(&sensors_, sensors, __ATOMIC_RELEASE); }

  // IAmdInfoDevice.
  bool accel_working() override;
  Optional<uint32_t> crtc_index(uint32_t object_id) override;
  amd_core::AmdInfoBlock block(amd_core::InfoBlock which) override;
  uint32_t user_rings(uint32_t hw_ip) override;
  uint32_t userq_slots(uint32_t hw_ip) override;
  bool before_vega10() override { return true; }
  bool before_polaris10() override { return true; }
  [[nodiscard]] int runtime_resume() override { return 0; }
  void runtime_put() override {}
  uint64_t gpu_clock_counter() override;
  amd_core::AmdInfoFirmware firmware(amd_core::InfoFirmware which, uint32_t index) override;
  amd_core::AmdInfoCounters counters() override;
  amd_core::AmdInfoMemory memory() override;
  amd_core::AmdInfoGds gds() override;
  void mmr_begin() override { mmr_mutex_.lock(); }
  void mmr_end() override { mmr_mutex_.unlock(); }
  amd_core::IReadMmrSource& mmr() override { return *this; }
  void device_state(amd_core::AmdInfoDeviceState& out) override;
  Optional<amd_core::AmdInfoGfxShadow> gfx_shadow(bool required) override;
  Optional<amd_core::AmdInfoSdmaCsa> sdma_csa() override;
  Optional<amd_core::AmdInfoVceClock> vce_clock_state(uint32_t index) override;
  ConstByteView vbios() override;
  Optional<amd_core::AmdInfoVbiosAtom> vbios_atom() override;
  uint32_t uvd_max_handles() override { return 0; }
  uint32_t uvd_used_handles() override { return 0; }
  // amdgpu's adev->pm.dpm_enabled: SENSOR answers ENOENT without it.
  bool dpm_enabled() override;
  [[nodiscard]] int read_sensor(amd_core::InfoSensor sensor, uint32_t* value) override;
  Optional<uint64_t> ras_features() override;
  Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> video_codecs(bool encode) override;

  // IReadMmrSource.
  [[nodiscard]] bool read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) override;

 private:
  AmdSiRegisterAccess& access_;
  const AmdSiFirmware* firmware_;
  kernel::Mutex facts_mutex_;     // the snapshot
  kernel::Mutex clock_mutex_;     // capture then read of the clock counter
  kernel::Mutex mmr_mutex_;       // held from mmr_begin() to mmr_end()
  InfoFacts facts_;
  ConstByteView vbios_image_;
  const amd_atom::AtomStrings* vbios_strings_ = nullptr;
  uint32_t vbios_revision_ = 0;
  IAmdSiDpmSensors* sensors_ = nullptr;   // atomic
};

}  // namespace hardware::amd_si
