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

// The render node's INFO ioctl (docs/Hardware/AMD/AmdgpuCore.md 17.1; AmdgpuCore.Uapi.md for drm_amdgpu_info and the answer
// structures). Every query is answered here from the device's state, which the device bring-up supplies through IAmdInfoDevice, and
// the file's (its VM's last fault, its compute partition, the copy to user memory) through IAmdInfoFile.
//
// Common rules: a return_size or return_pointer of 0 is EINVAL before anything else; the answer is built whole in the kernel and the
// first min(return_size, answer size) bytes are copied to return_pointer (EFAULT when that fails); an unknown query is EINVAL.
// The queries that touch the hardware (TIMESTAMP, READ_MMR_REG after its argument checks, DEV_INFO, SENSOR) wake the device through
// runtime PM first and return its error.
//
//  ACCEL_WORKING        u32 0/1.
//  CRTC_FROM_ID         the display's CRTC index of a DRM CRTC object ID; EINVAL when no CRTC has it.
//  HW_IP_INFO           instance >= 1 EINVAL; an unknown IP type EINVAL; an IP type whose block (GFX for GFX and COMPUTE, SDMA, UVD for
//                       UVD and UVD_ENC, VCE, VCN for VCN_DEC/ENC, JPEG (or VCN without a JPEG block) for VCN_JPEG, VPE) is absent or
//                       not valid answers zeros. Otherwise: the block version, the IP-discovery version (major << 16 | minor << 8 |
//                       revision of GC, SDMA0, UVD (UVD/VCN/JPEG), VCE or VPE; 0 before Vega 10), capabilities 0, available_rings
//                       (1 << min(entity slots of the type, rings that are ready and open to users)) - 1, the user-queue slots (GFX,
//                       COMPUTE, DMA: the bits of the MES HQD masks unless user queues are off), and the IB alignments (GFX/COMPUTE
//                       32/32; DMA, VCE, UVD_ENC, VCN_ENC, VPE 256/4; UVD, VCN_DEC, VCN_JPEG 256/64).
//  HW_IP_COUNT          the block of the type must be present and valid (EINVAL). A file in a compute partition: GFX, SDMA, VCN the
//                       instances of the partition (the partition's error), JPEG those of VCN times the JPEG rings, others EINVAL.
//                       Otherwise GFX and VCE 1, SDMA/VCN/UVD/VPE their instances, JPEG instances times rings, anything else 1.
//  TIMESTAMP            u64 GPU clock counter.
//  FW_VERSION           ip_instance != 0 EINVAL; the version and feature of the firmware type (MEC index 0/1, SDMA index below
//                       the instances, TA index XGMI/RAS/HDCP/DTM/RAP/SECUREDISPLAY, else EINVAL; MES and MES_KIQ split the version word
//                       (8): bits 11:0 the version, 31:24 the feature); unknown types EINVAL.
//  NUM_BYTES_MOVED, NUM_EVICTIONS, NUM_VRAM_CPU_PAGE_FAULTS, VRAM_USAGE (0 while the VRAM manager is unused), VIS_VRAM_USAGE,
//  GTT_USAGE            u64 counters.
//  GDS_CONFIG           compute partition and total GDS size, GWS and OA per compute partition; the GFX partition fields 0.
//  VRAM_GTT             VRAM: real size - pinned - the 8 MiB the VMs reserve; CPU-visible: min(visible - visible pinned, that);
//                       GTT: its size - GART pinned.
//  MEMORY               the three heaps (VRAM, CPU-visible VRAM, GTT): total, usable (as VRAM_GTT), usage, max_allocation = 3/4 of
//                       usable.
//  READ_MMR_REG         AmdCoreUapi.hpp's rules (read_mmr_decode/read_mmr_run), with the reset domain held for reading and GFXOFF
//                       disallowed around the reads.
//  DEV_INFO             drm_amdgpu_info_device (440 bytes): see the fields' rules in build_device_info().
//  VCE_CLOCK_TABLE      the six VCE clock states the power manager has (sclk, mclk, eclk) and their count; missing ones zero.
//  VBIOS                SIZE (u32), IMAGE (from `offset`: EINVAL at or past the end; at most what is left), INFO (the ATOM name, part
//                       number, version, version string and date; zeros without an ATOM context); other types EINVAL.
//  NUM_HANDLES          UVD only (others EINVAL): before Polaris 10 the session limit and the sessions in use, from Polaris 10 ENODATA.
//  SENSOR               ENOENT while dynamic power management is off; the sensor's value (clocks in MHz from 10 kHz units, temperature
//                       in millidegrees, load in percent, power in watts from milliwatts (average power falls back to input power),
//                       voltages in millivolts); a failed read or an unknown sensor EINVAL.
//  VRAM_LOST_COUNTER    u32 (15.4).
//  RAS_ENABLED_FEATURES u64; EINVAL without a RAS context.
//  VIDEO_CAPS           DECODE or ENCODE (else EINVAL); EINVAL when the SoC has no codec table; each known codec of the table (MPEG2 to
//                       AV1) marked valid with its limits, codecs of other types left out.
//  MAX_IBS              u32 per IP type (192 GFX, 125 COMPUTE, 16 VCN_JPEG, 49 the others).
//  GPUVM_FAULT          the file's VM's last fault: address, status, hub.
//  UQ_FW_AREAS          GFX: the shadow and CSA sizes and alignments; COMPUTE: the EOP size and alignment (both EOPNOTSUPP without the
//                       GFX block's shadow information); DMA: the SDMA CSA size and alignment (EOPNOTSUPP without it); other types
//                       EINVAL. As in the reference, a failed copy to user memory is not reported (0).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

namespace info_err {
inline constexpr int kEnoent = -2, kEfault = -14, kEinval = -22, kEnodata = -61, kEopnotsupp = -95;
}  // namespace info_err

// The IP blocks (1.4) the render node's IP types map to.
enum class InfoBlock : uint8_t { kGfx, kSdma, kUvd, kVce, kVcn, kJpeg, kVpe };
inline constexpr uint32_t kInfoBlocks = 7;

struct AmdInfoBlock {
  bool present = false;          // in the device's block list
  bool valid = false;            // and its status is valid
  uint32_t major = 0, minor = 0; // the block's version
  uint32_t discovery = 0;        // IP discovery major << 16 | minor << 8 | revision of its hardware IP, instance 0
  uint32_t instances = 0;        // SDMA, UVD, VCN, VPE, JPEG instances
  uint32_t rings_per_instance = 0;   // JPEG: decode rings per instance
};

// The blocks a compute partition (XCP) counts instances of.
enum class InfoPartitionBlock : uint8_t { kGfx, kSdma, kVcn };

// The firmware images INFO FW_VERSION reports.
enum class InfoFirmware : uint8_t {
  kVce, kUvd, kVcn, kGmc, kMe, kPfp, kCe, kRlc, kRlcSrlc, kRlcSrlg, kRlcSrls, kRlcp, kRlcv, kMec1, kMec2, kSmc, kMp5,
  kTaXgmi, kTaRas, kTaHdcp, kTaDtm, kTaRap, kTaSecureDisplay, kSdma, kSos, kAsd, kDmcu, kDmcub, kToc, kCap,
  kMesKiq, kMes,   // the raw MES version word (8)
  kImu, kVpe,
};
struct AmdInfoFirmware {
  uint32_t version = 0, feature = 0;
};

// The power manager's sensors (AMDGPU_PP_SENSOR_*) INFO SENSOR reads, in their native units.
enum class InfoSensor : uint8_t {
  kGfxSclk,           // 10 kHz
  kGfxMclk,           // 10 kHz
  kGpuTemp,           // millidegrees C
  kGpuLoad,           // percent
  kGpuAvgPower,       // milliwatts
  kGpuInputPower,     // milliwatts
  kVddnb,             // millivolts
  kVddgfx,            // millivolts
  kStablePstateSclk,  // 10 kHz
  kStablePstateMclk,
  kPeakPstateSclk,
  kPeakPstateMclk,
};

struct AmdInfoMemory {
  uint64_t real_vram = 0, visible_vram = 0;
  uint64_t vram_pinned = 0, visible_pinned = 0;
  uint64_t gtt_size = 0, gart_pinned = 0;
  bool vram_manager_used = true;   // false: VRAM usage reads 0
  uint64_t vram_usage = 0, visible_vram_usage = 0, gtt_usage = 0;
};
// The VRAM every VM reserves (AMDGPU_VM_RESERVED_VRAM), taken off the usable VRAM sizes.
inline constexpr uint64_t kInfoVmReservedVram = 8ull << 20;

struct AmdInfoCounters {
  uint64_t bytes_moved = 0, evictions = 0, vram_cpu_page_faults = 0;
  uint32_t vram_lost = 0;
};

struct AmdInfoGds {
  uint32_t gds_size = 0, gws_size = 0, oa_size = 0;
};

// The shadow areas of a GFX queue (UQ_FW_AREAS, DEV_INFO) and the SDMA context save area.
struct AmdInfoGfxShadow {
  uint32_t shadow_size = 0, shadow_alignment = 0, csa_size = 0, csa_alignment = 0, eop_size = 0, eop_alignment = 0;
};
struct AmdInfoSdmaCsa {
  uint32_t size = 0, alignment = 0;
};

struct AmdInfoVceClock {
  uint32_t sclk = 0, mclk = 0, eclk = 0;
};

struct AmdInfoVbiosAtom {
  ConstByteView name, part_number, version_string, date;   // copied up to their field sizes (64, 64, 32, 32)
  uint32_t version = 0;
};

struct AmdInfoVideoCodec {
  uint32_t type = 0;   // AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_*; other values are left out
  uint32_t max_width = 0, max_height = 0, max_pixels_per_frame = 0, max_level = 0;
};

struct AmdInfoGpuvmFault {
  uint64_t address = 0;
  uint32_t status = 0, vmhub = 0;
};

// What DEV_INFO is built from (the device's configuration; build_device_info() derives the rest).
struct AmdInfoDeviceState {
  uint32_t device_id = 0, chip_rev = 0, external_rev = 0, pci_rev = 0, family = 0;
  uint32_t max_shader_engines = 0, max_sh_per_se = 0;
  uint32_t xclk_10khz = 0;                     // the GPU counter clock in 10 kHz units
  bool dpm_enabled = false;
  uint32_t dpm_sclk_max = 0, dpm_mclk_max = 0, dpm_sclk_min = 0, dpm_mclk_min = 0;   // 10 kHz (with DPM)
  uint32_t default_sclk = 0, default_mclk = 0; // 10 kHz (without DPM)
  uint32_t backend_enable_mask = 0, max_backends_per_se = 0, max_hw_contexts = 0;
  bool apu = false, mcbp = false, tmz = false, trunc_coord = false, sriov_vf = false, passthrough = false;
  uint64_t max_pfn = 0;                        // GPU pages of the VM
  uint8_t va_bits = 48;                        // 48, or 57 with five page-table levels (the VA hole, 9.1)
  uint32_t vce_fw_version = 0;
  uint32_t fragment_size = 0;                  // log2 of GPU pages
  uint32_t cpu_page_size = 4096;
  uint32_t cu_active_number = 0, cu_ao_mask = 0, ce_ram_size = 0;
  uint32_t cu_bitmap[16] = {}, cu_ao_bitmap[16] = {};   // [4][4]
  uint32_t vram_type = 0, vram_bit_width = 0, vce_harvest_config = 0, double_offchip_lds_buf = 0;
  uint32_t wave_front_size = 0, max_gprs = 0, max_cu_per_sh = 0, max_texture_channel_caches = 0;
  uint32_t gs_vgt_table_depth = 0, gs_prim_buffer_depth = 0, max_gs_threads = 0;
  uint32_t pa_sc_tile_steering_override = 0;   // reported from the Navi family on
  uint64_t tcc_disabled_mask = 0;
  uint32_t pcie_gen_mask = 0, pcie_mlw_mask = 0;   // CAIL masks: ASIC support low 16 bits, platform support high 16 bits
  uint32_t tcp_cache_size = 0, num_sqc_per_wgp = 0, sqc_data_cache_size = 0, sqc_inst_cache_size = 0;
  uint32_t gl1c_size_per_instance = 0, gl1c_per_sa = 0, gl2c_per_gpu = 0;
  uint64_t mall_size = 0;
  uint32_t userq_ip_mask = 0;
};

// The device's state. Called without locks of this code; the device takes its own.
class IAmdInfoDevice {
 public:
  virtual bool accel_working() = 0;
  // The CRTC index of a DRM CRTC object ID (absent: no such CRTC).
  virtual Optional<uint32_t> crtc_index(uint32_t object_id) = 0;
  virtual AmdInfoBlock block(InfoBlock which) = 0;
  // Rings of the IP type that are ready and open to user submissions (harvested instances skipped).
  virtual uint32_t user_rings(uint32_t hw_ip) = 0;
  // User-queue slots of GFX, COMPUTE or DMA (0 when user queues are off for it).
  virtual uint32_t userq_slots(uint32_t hw_ip) = 0;
  // Before Vega 10: no IP-discovery versions (and the UVD session limit applies before Polaris 10).
  virtual bool before_vega10() = 0;
  virtual bool before_polaris10() = 0;
  // Runtime PM around the hardware queries: 0 or the resume's error; put() after a successful resume.
  [[nodiscard]] virtual int runtime_resume() = 0;
  virtual void runtime_put() = 0;
  virtual uint64_t gpu_clock_counter() = 0;
  // The firmware's version and feature; for kSdma `index` is the instance (checked against the SDMA block's instances first).
  virtual AmdInfoFirmware firmware(InfoFirmware which, uint32_t index) = 0;
  virtual AmdInfoCounters counters() = 0;
  virtual AmdInfoMemory memory() = 0;
  virtual AmdInfoGds gds() = 0;
  // READ_MMR_REG: the reset domain's read side and GFXOFF disallowed (begin), then given back (end); the register source.
  virtual void mmr_begin() = 0;
  virtual void mmr_end() = 0;
  virtual IReadMmrSource& mmr() = 0;
  virtual void device_state(AmdInfoDeviceState& out) = 0;
  // The GFX shadow information: `required` true for DEV_INFO (only while CP GFX shadowing is on). Absent without it.
  virtual Optional<AmdInfoGfxShadow> gfx_shadow(bool required) = 0;
  virtual Optional<AmdInfoSdmaCsa> sdma_csa() = 0;
  virtual Optional<AmdInfoVceClock> vce_clock_state(uint32_t index) = 0;
  virtual ConstByteView vbios() = 0;
  virtual Optional<AmdInfoVbiosAtom> vbios_atom() = 0;
  virtual uint32_t uvd_max_handles() = 0;
  virtual uint32_t uvd_used_handles() = 0;
  virtual bool dpm_enabled() = 0;
  // 0 and the value, or an error (the sensor is not there).
  [[nodiscard]] virtual int read_sensor(InfoSensor sensor, uint32_t* value) = 0;
  // The RAS feature mask (the unified RAS capabilities, or the enabled blocks << 32 | the running features); absent without RAS.
  virtual Optional<uint64_t> ras_features() = 0;
  // The SoC's codec table for decode or encode; absent when the SoC has none (or its query failed).
  virtual Optional<ArrayView<const AmdInfoVideoCodec>> video_codecs(bool encode) = 0;

 protected:
  constexpr IAmdInfoDevice() = default;
  ~IAmdInfoDevice() = default;
};

// The calling file's side.
class IAmdInfoFile {
 public:
  [[nodiscard]] virtual bool copy_to_user(uint64_t address, ConstByteView bytes) = 0;
  virtual AmdInfoGpuvmFault gpuvm_fault() = 0;
  // Whether the file is bound to a compute partition (XCP), and that partition's instance mask of a block (0 or an error).
  virtual bool in_partition() = 0;
  [[nodiscard]] virtual int partition_instances(InfoPartitionBlock block, uint32_t* mask) = 0;

 protected:
  constexpr IAmdInfoFile() = default;
  ~IAmdInfoFile() = default;
};

// Derived DEV_INFO fields, exposed for tests.
// PCI Express generation: the highest bit set of the ASIC and platform speed masks combined (fls; 0 for none).
uint32_t info_pcie_gen(uint32_t pcie_gen_mask);
// Lanes: the widest width both support (32, 16, 12, 8, 4, 2, else 1).
uint32_t info_pcie_lanes(uint32_t pcie_mlw_mask);
// drm_amdgpu_info_device in `out` (at least kSize bytes; zero-filled first).
void build_device_info(const AmdInfoDeviceState& state, Optional<AmdInfoGfxShadow> shadow, ByteView out);

// INFO on the kernel's copy of drm_amdgpu_info (32 bytes). 0 or a negative errno.
[[nodiscard]] int amd_info_ioctl(ConstByteView args, IAmdInfoDevice& device, IAmdInfoFile& file);

}  // namespace hardware::amd_core
