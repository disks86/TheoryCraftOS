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

// What a Navi 4x tells user space through the render node's INFO query (docs/Hardware/AMD/Navi4x.md section 17, on AmdgpuCore's
// amd_info_ioctl, AmdCoreInfo.hpp). AmdNavi4xInfo is the device's amd_core::IAmdInfoDevice, answered from the running device:
//
//   - HW_IP_INFO / HW_IP_COUNT: GFX 12.0 and SDMA 7.0 (valid while the engines run), VCN 5.0.0 and JPEG 5.0.0 present by the discovery
//     table but not valid (the video engines are the VideoCodecs unit's: checklist H6), no UVD, VCE or VPE. The rings open to user
//     submissions are the kernel rings that passed their tests (graphics ring 0, the compute rings, both SDMA engines); no user-queue
//     slots (user queues are not offered: status file).
//   - TIMESTAMP: the SMUIO golden TSC (6.6), counting at the gfx_info reference clock DEV_INFO reports.
//   - FW_VERSION: the 8.1 headers' versions and features (PFP, ME, MEC, RLC and its v2.1 restore lists, SDMA, IMU), the MES pipes' version
//     words (CP_MES_GP3_LO, 7.4 step 5: pipe 0 MES, pipe 1 MES_KIQ), the PMFW's GetSmuVersion, the PSP files' sOS, TOC and TA
//     versions (PspVersions); zeros for images a GC 12 board does not have (CE, GMC, UVD, VCE, MP5, RLCP/RLCV, CAP) and for the
//     display and video units' firmware (DMCUB, VCN).
//   - NUM_BYTES_MOVED / EVICTIONS / CPU page faults 0 (every kernel buffer is pinned); VRAM_LOST_COUNTER: resumes and resets that lost
//     video memory (15.5 takes it as lost on every resume).
//   - VRAM_GTT / MEMORY: the video memory size, the CPU-visible part (the frame-buffer BAR), the 512 MiB GART; pinned and used are what
//     the kernel holds (AmdNavi4xVram::usage, AmdNavi4xGart::pages_in_use).
//   - GDS_CONFIG: zeros (GC 12 has no GDS, GWS or OA).
//   - READ_MMR_REG: AmdNavi4xUserRegisters (15.6) under the GRBM_GFX_INDEX selection, one query at a time.
//   - DEV_INFO: AmdNavi4xDevice::device_state with the 7.6 topology, the counter clock, the DPM range or the video BIOS boot clocks, the
//     memory type and width of the video BIOS umc_info 4.0, TA_CNTL2.TRUNCATE_COORD_MODE.
//   - UQ_FW_AREAS / DEV_INFO shadow: the 10.3 user-queue buffer sizes (shadow 73728, work area 484, end-of-pipe 2048, each aligned to 256;
//     SDMA context save area 32 aligned to 4); DEV_INFO leaves the shadow fields 0 (kernel rings do not shadow their registers).
//   - VBIOS: the image read at start (AmdNavi4xVbios), its ATOM strings and firmware revision.
//   - SENSOR (with the SMU running): graphics and memory clocks, edge temperature, graphics load, socket power, VDDGFX from the 15.7
//     metrics table; the stable and peak clocks from the DPM tables (PstateClocks); no input power and no VDDNB (the 14.0.2 metrics have
//     neither).
//   - RAS_ENABLED_FEATURES: the blocks 15.8 services (UMC with its counters, DF with the ATHUB fatal-error event), absent without RAS.
//   - VIDEO_CAPS: the codec table of 13.1.
//
// Every query takes the device's life-cycle lock, so it sees a whole start, stop, suspend or resume, never part of one.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMemoryInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi4x {

class AmdNavi4xDevice;

// errno values the device answers with besides AmdCoreInfo's.
namespace info_errno {
inline constexpr int kEbusy = -16, kEnodev = -19, kEopnotsupp = -95;
}  // namespace info_errno

// 13.1: the codecs advertised for this chip (levels as amdgpu encodes them: H.264 5.2 = 52, HEVC 6.2 = 186; 0 where none is given).
ArrayView<const amd_core::AmdInfoVideoCodec> video_decode_codecs();
ArrayView<const amd_core::AmdInfoVideoCodec> video_encode_codecs();

// 10.3 user-queue buffers.
amd_core::AmdInfoGfxShadow gfx_shadow_info();
amd_core::AmdInfoSdmaCsa sdma_csa_info();
inline constexpr uint32_t kSdmaCsaBytes = 32, kSdmaCsaAlignment = 4;

// What DEV_INFO takes from the video BIOS (AtomBios.md 15.1, 9.2; Navi4x.md 18 step 2).
struct VbiosInfoFacts {
  uint32_t xclk_10khz = 0;                     // gfx_info's GPU timer reference, else smu_info's core reference clock
  uint32_t boot_sclk_10khz = 0, boot_mclk_10khz = 0;   // firmware_info boot clocks (0 when the table has none)
  uint32_t vram_type = 0, vram_bit_width = 0;  // umc_info 4.0 (AMDGPU_VRAM_TYPE_*), 0 when the table is absent or unreadable
};
// `bios_scratch4` is BIOS_SCRATCH_4 (the memory vendor in bits 3:0). Fields the image lacks stay 0.
VbiosInfoFacts read_vbios_info_facts(const amd_atom::AmdAtomImage& image, uint32_t bios_scratch4);
// AMDGPU_VRAM_TYPE_* of an AtomBios memory kind (9.2); unknown for kinds the uapi has no value for.
uint32_t info_vram_type(amd_atom::AtomMemoryKind kind);

// The IP blocks of HW_IP_INFO / HW_IP_COUNT from the identification facts.
amd_core::AmdInfoBlock info_block(const IpVersion& gc, const IpVersion& sdma, uint32_t sdma_engines, const IpVersion& vcn,
                                  uint32_t vcn_instances, bool engines_running, amd_core::InfoBlock which);

class AmdNavi4xInfo final : public amd_core::IAmdInfoDevice {
 public:
  explicit AmdNavi4xInfo(AmdNavi4xDevice& device) : device_(device) {}
  AmdNavi4xInfo(const AmdNavi4xInfo&) = delete;
  AmdNavi4xInfo& operator=(const AmdNavi4xInfo&) = delete;

  bool accel_working() override;
  Optional<uint32_t> crtc_index(uint32_t object_id) override;
  amd_core::AmdInfoBlock block(amd_core::InfoBlock which) override;
  uint32_t user_rings(uint32_t hw_ip) override;
  uint32_t userq_slots(uint32_t hw_ip) override;
  bool before_vega10() override { return false; }
  bool before_polaris10() override { return false; }
  // 0 while the engines run; kEbusy while suspended, kEnodev without running engines (an identification probe, or stopped).
  [[nodiscard]] int runtime_resume() override;
  void runtime_put() override {}
  uint64_t gpu_clock_counter() override;
  amd_core::AmdInfoFirmware firmware(amd_core::InfoFirmware which, uint32_t index) override;
  amd_core::AmdInfoCounters counters() override;
  amd_core::AmdInfoMemory memory() override;
  amd_core::AmdInfoGds gds() override { return {}; }
  void mmr_begin() override { mmr_mutex_.lock(); }
  void mmr_end() override { mmr_mutex_.unlock(); }
  amd_core::IReadMmrSource& mmr() override { return mmr_; }
  void device_state(amd_core::AmdInfoDeviceState& out) override;
  Optional<amd_core::AmdInfoGfxShadow> gfx_shadow(bool required) override;
  Optional<amd_core::AmdInfoSdmaCsa> sdma_csa() override { return sdma_csa_info(); }
  Optional<amd_core::AmdInfoVceClock> vce_clock_state(uint32_t) override { return {}; }
  ConstByteView vbios() override;
  Optional<amd_core::AmdInfoVbiosAtom> vbios_atom() override;
  uint32_t uvd_max_handles() override { return 0; }
  uint32_t uvd_used_handles() override { return 0; }
  bool dpm_enabled() override;
  [[nodiscard]] int read_sensor(amd_core::InfoSensor sensor, uint32_t* value) override;
  Optional<uint64_t> ras_features() override;
  Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> video_codecs(bool encode) override;

 private:
  // READ_MMR_REG's register source: the user-readable list of 15.6 on the running device.
  class Mmr final : public amd_core::IReadMmrSource {
   public:
    explicit Mmr(AmdNavi4xDevice& device) : device_(device) {}
    [[nodiscard]] bool read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) override;

   private:
    AmdNavi4xDevice& device_;
  };

  AmdNavi4xDevice& device_;
  Mmr mmr_{device_};
  kernel::Mutex mmr_mutex_;   // held from mmr_begin() to mmr_end()
};

}  // namespace hardware::amd_navi4x
