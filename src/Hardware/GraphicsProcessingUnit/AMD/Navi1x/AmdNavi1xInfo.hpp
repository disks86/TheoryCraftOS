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

// What a Navi1x kernel reports to user mode through the render node's INFO ioctl (docs/Hardware/AMD/Navi1x.md section 17; the ioctl
// itself is AmdgpuCore's amd_info_ioctl over IAmdInfoDevice):
//
//   - the device fields of drm_amdgpu_info_device: family NV (0x8F), the external revision of 1.2, the PCI ids, the SE/array counts,
//     the active render-backend bitmap, CUs per array and the per-array CU bitmaps after harvest (7.5, 7.7), eight hardware contexts,
//     the GC information of 7.5, the tile-steering value, a 48-bit VA with 4 KiB pages;
//   - HW_IP_INFO's blocks: graphics 10.1 (user mode treats every Navi1x as 10.1), SDMA 5.0 with two instances, VCN 2.0 and JPEG 2.0
//     with one instance each (none on Cyan Skillfish, whose VCN the reference does not enable);
//   - FW_VERSION for ME, PFP, CE, MEC (both), RLC and its lists, SDMA (each instance), VCN, SMC, SOS and ASD;
//   - VIDEO_CAPS: the decode and encode limits of section 13;
//   - READ_MMR_REG: the 11.11 registers through AmdNavi1xGc, on one SE/array or broadcast;
//   - the remapped HDP flush page (MMIO 0x7F000, bare metal only; 7.2 step 5).
//
// AmdNavi1xInfoDevice answers IAmdInfoDevice from these plus a snapshot of the state the bring-up owns (memory sizes and counters,
// ring readiness, the video BIOS); its live answers are the clock counter (15.2), the 11.11 registers and the SMU's sensors.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xConfig.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// 17: the graphics IP version user mode sees, and the SDMA, VCN and JPEG block versions (1.3, 13).
inline constexpr uint32_t kInfoGfxMajor = 10, kInfoGfxMinor = 1;
inline constexpr uint32_t kInfoJpegMajor = 2, kInfoJpegMinor = 0;
inline constexpr uint32_t kInfoVaBits = 48;
inline constexpr uint32_t kInfoPageBytes = 4096;
// 7.2 step 5 / 17: the page whose first word flushes HDP, offered to user mode on bare metal.
inline constexpr uint32_t kInfoHdpFlushPage = 0x7F000;

// What the bring-up read besides the chip table and the GC configuration.
struct InfoChipInput {
  uint16_t device_id = 0;
  uint8_t pci_revision = 0;
  uint8_t strap_revision = 0;      // 1.2 (0 on a virtual function)
  bool virtual_function = false;
  uint32_t xclk_10khz = 0;         // the GPU counter clock (the video BIOS's reference clock), 10 kHz units
  uint64_t tcc_disabled_mask = 0;  // the harvested GL2 channels
};

enum class InfoStatus : uint8_t {
  kOk,
  kBadTopology,   // GC information unknown or zero, or more SEs or arrays than the CU-bitmap layout holds
};

// Fills the chip and graphics fields of `out` from the chip table, the GC information (the chip's 7.5 values, or the discovery
// table's on Cyan Skillfish 2) and the measured configuration. The memory, clock and PCI Express fields are left as they are; `out` is
// not changed on a failure.
[[nodiscard]] InfoStatus info_device_state(const ChipInfo& chip, const GcInfo& gc, const GcConfig& config, const InfoChipInput& input,
                                           amd_core::AmdInfoDeviceState& out);

// HW_IP_INFO's block of the chip (`ready`: the block came up). Absent (all zero) for UVD, VCE and VPE, and for VCN/JPEG on Cyan
// Skillfish.
amd_core::AmdInfoBlock info_block(const ChipInfo& chip, amd_core::InfoBlock which, bool ready);

// FW_VERSION's answer for one image (`index`: the MEC or SDMA instance). Absent for images Navi1x does not have; the caller then
// reports zeros, as the reference does for an image that was not loaded.
Optional<amd_core::AmdInfoFirmware> info_firmware(const FirmwareVersions& versions, amd_core::InfoFirmware which, uint32_t index);

// VIDEO_CAPS: the decode or encode list of section 13 in the UAPI's form. Absent on Cyan Skillfish (no codec table).
Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> info_video_codecs(const ChipInfo& chip, bool encode);

// The HDP flush page offered to user mode: absent on a virtual function, which does not remap it (7.2 step 5).
Optional<uint32_t> info_hdp_flush_page(bool virtual_function);

// READ_MMR_REG's register source: the 11.11 registers, read broadcast or on one SE and array under GRBM_GFX_INDEX.
class AmdNavi1xMmrSource final : public amd_core::IReadMmrSource {
 public:
  explicit AmdNavi1xMmrSource(AmdNavi1xGc& gc) : gc_(gc) {}
  [[nodiscard]] bool read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) override;

 private:
  AmdNavi1xGc& gc_;
};

// The SMU side of INFO (AmdNavi1xInfoPower.hpp implements it over AmdNavi1xPower).
class IAmdNavi1xInfoPower {
 public:
  virtual bool dpm_enabled() = 0;
  // 0 and the value in the sensor's native unit (AmdCoreInfo.hpp's InfoSensor), or amd_core::info_err::kEinval.
  [[nodiscard]] virtual int read_sensor(amd_core::InfoSensor sensor, uint32_t* value) = 0;
  // The GFXOFF bracket of 15.4 around graphics MMIO: false when the SMU refused the disallow (no end then).
  [[nodiscard]] virtual bool begin_gfx_access() = 0;
  virtual void end_gfx_access() = 0;

 protected:
  constexpr IAmdNavi1xInfoPower() = default;
  ~IAmdNavi1xInfoPower() = default;
};

// The state INFO reports that the bring-up owns.
struct InfoSnapshot {
  amd_core::AmdInfoDeviceState state;   // info_device_state() plus the memory, clock and PCI Express fields
  FirmwareVersions firmware;
  bool accel_working = false;
  bool gfx_ready = false, sdma_ready = false, vcn_ready = false, jpeg_ready = false;
  // Rings open to user submissions per IP type (AMDGPU_HW_IP_*, 0..9).
  uint32_t user_rings[10] = {};
  amd_core::AmdInfoMemory memory;
  amd_core::AmdInfoCounters counters;
  ConstByteView vbios;                  // the image the bring-up read (kept alive by the device)
};

class AmdNavi1xInfoDevice final : public amd_core::IAmdInfoDevice {
 public:
  // `power` is the SMU layer (null without one: DPM off, no sensors, no GFXOFF bracket).
  AmdNavi1xInfoDevice(const ChipInfo& chip, AmdNavi1xGc& gc, IAmdNavi1xInfoPower* power, const InfoSnapshot& snapshot)
      : chip_(chip), gc_(gc), mmr_(gc), power_(power), snapshot_(snapshot) {}

  bool accel_working() override { return snapshot_.accel_working; }
  Optional<uint32_t> crtc_index(uint32_t object_id) override;
  amd_core::AmdInfoBlock block(amd_core::InfoBlock which) override;
  uint32_t user_rings(uint32_t hw_ip) override { return hw_ip < 10 ? snapshot_.user_rings[hw_ip] : 0; }
  uint32_t userq_slots(uint32_t) override { return 0; }   // no MES on Navi1x: no user queues
  bool before_vega10() override { return false; }
  bool before_polaris10() override { return false; }
  [[nodiscard]] int runtime_resume() override { return 0; }   // no runtime power-down: the device stays awake
  void runtime_put() override {}
  uint64_t gpu_clock_counter() override { return gc_.gpu_clock_counter(chip_.chip == Chip::kCyanSkillfish); }
  amd_core::AmdInfoFirmware firmware(amd_core::InfoFirmware which, uint32_t index) override;
  amd_core::AmdInfoCounters counters() override { return snapshot_.counters; }
  amd_core::AmdInfoMemory memory() override { return snapshot_.memory; }
  amd_core::AmdInfoGds gds() override { return amd_core::AmdInfoGds{}; }
  void mmr_begin() override;
  void mmr_end() override;
  amd_core::IReadMmrSource& mmr() override { return mmr_; }
  void device_state(amd_core::AmdInfoDeviceState& out) override { out = snapshot_.state; }
  Optional<amd_core::AmdInfoGfxShadow> gfx_shadow(bool) override { return {}; }   // CP GFX shadowing is GFX11's
  Optional<amd_core::AmdInfoSdmaCsa> sdma_csa() override { return {}; }
  Optional<amd_core::AmdInfoVceClock> vce_clock_state(uint32_t) override { return {}; }   // no VCE
  ConstByteView vbios() override { return snapshot_.vbios; }
  Optional<amd_core::AmdInfoVbiosAtom> vbios_atom() override { return {}; }
  uint32_t uvd_max_handles() override { return 0; }
  uint32_t uvd_used_handles() override { return 0; }
  bool dpm_enabled() override;
  [[nodiscard]] int read_sensor(amd_core::InfoSensor sensor, uint32_t* value) override;
  Optional<uint64_t> ras_features() override { return {}; }   // no RAS on Navi1x
  Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> video_codecs(bool encode) override;

  // How many READ_MMR_REG brackets kept GFXOFF disallowed (for tests).
  uint32_t mmr_brackets() const { return mmr_brackets_; }

 private:
  const ChipInfo& chip_;
  AmdNavi1xGc& gc_;
  AmdNavi1xMmrSource mmr_;
  IAmdNavi1xInfoPower* power_;
  InfoSnapshot snapshot_;
  kernel::Mutex mmr_lock_;
  uint32_t mmr_open_ = 0;       // brackets begun and not yet ended (the power layer counts them too)
  uint32_t mmr_brackets_ = 0;
};

}  // namespace hardware::amd_navi1x
