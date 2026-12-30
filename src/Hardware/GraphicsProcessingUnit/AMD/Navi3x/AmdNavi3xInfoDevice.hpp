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

// The render node's INFO query of a GC 11 device (Navi3x.md 17.1 and 15.6, on AmdgpuCore's amd_info_ioctl, AmdCoreInfo.hpp):
// AmdNavi3xInfoDevice is the device's amd_core::IAmdInfoDevice. The instance attaches it once the bring-up runs (InfoDeviceFacts: what is
// fixed until the next stop or suspend; IInfoDeviceHost: the live parts) and detaches it before it stops, suspends or resets the device.
//
//   - HW_IP_INFO / HW_IP_COUNT: GC 11 and SDMA 6 valid while attached (the block versions of the gfx_v11_0 and sdma_v6_0 blocks, 11.0 and
//     6.0, on every revision); VCN, JPEG and VPE present by the discovery table but not valid (they are the VideoCodecs unit's, H2); no UVD
//     or VCE. The rings open to user submissions are the kernel rings that passed their tests (IInfoDeviceHost::ready_rings); no user-queue
//     slots (user queues are M2).
//   - TIMESTAMP: the golden TSC of 15.6 (0 when it cannot be read).
//   - FW_VERSION: InfoFirmwareTable, from the parsed files, the PSP's sOS version, GetSmuVersion and the MES pipes' version words.
//   - NUM_BYTES_MOVED / EVICTIONS / CPU page faults: 0 (every buffer the kernel holds is pinned; there is no buffer manager that moves
//     memory); VRAM_LOST_COUNTER from the host.
//   - VRAM_GTT / MEMORY from the host (AmdNavi3xMemory's held VRAM and GART pages).
//   - GDS_CONFIG: 4 KiB of GDS (Navi3x.md 7.3 `gds_size`), 64 GWS, 16 OA (looked up, status file).
//   - READ_MMR_REG: the registers of 15.6 (user_readable_register), with the shader engine / array selected through GRBM_GFX_INDEX and
//     broadcast again after the read, GFXOFF disallowed from mmr_begin() to mmr_end(); GB_ADDR_CONFIG answers the value GC init read.
//   - DEV_INFO: InfoDeviceFacts::state (fill_device_state for the GC 11 fields, fill_common_state for the rest); the gfx shadow sizes of
//     17.1 in DEV_INFO and UQ_FW_AREAS (AmdNavi3xInfo.hpp).
//   - VBIOS: the image of AmdNavi3xVbios, its ATOM strings and firmware revision (absent without one).
//   - SENSOR while the SMU runs: SensorReader over the metrics table (MP1 13.0.0 / 13.0.10 / 13.0.7) and the stable / peak clocks of
//     pstate_clocks().
//   - CRTC_FROM_ID, VCE_CLOCK_TABLE, NUM_HANDLES, RAS_ENABLED_FEATURES, VIDEO_CAPS: absent (no display (H1), no VCE or UVD on GC 11, no RAS
//     in this unit, video is H2), which the INFO query answers with EINVAL / ENODATA as the reference does for a device without them.
//
// Threads: every query takes the object's lock, so it sees a whole attach or detach, never part of one; attach() and detach() take it too.
// READ_MMR_REG additionally holds the MMR lock from mmr_begin() to mmr_end() (the lock order is MMR lock, then the object's lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMemoryInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSwsmuMaps.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmu.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

// --- FW_VERSION ---------------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kInfoFirmwareKinds = static_cast<uint32_t>(amd_core::InfoFirmware::kVpe) + 1;
// The MES version word (CP_MES_GP3_LO, 8.2): bits 11:0 the version, 31:24 the feature (AmdCore splits it).
struct FirmwareVersionInputs {
  const Gc11Firmware* gc = nullptr;            // the parsed GC images (AmdNavi3xFirmwareSet::gc()); null: no file was read
  const amd_fw::PspContainer* sos = nullptr;   // the `_sos` (or APU `_toc`) container
  const amd_fw::TaContainer* ta = nullptr;     // the `_ta` container
  uint32_t sos_version = 0;                    // the running sOS (PspLoadReport::sos_version); 0: the container's
  uint32_t smu_version = 0;                    // GetSmuVersion (AmdNavi3xSmu::firmware_version)
  uint32_t mes_word = 0, mes_kiq_word = 0;     // the scheduler and MES KIQ pipes' version words (AmdNavi3xMesBlock)
  uint32_t sdma_instances = 0;                 // every SDMA 6 instance runs the one `_sdma` image
};
// The answers of FW_VERSION (amdgpu's amdgpu_firmware_info for a GC 11 device; status file "FW_VERSION facts"):
//   ME / PFP / MEC: the RS64 (v2.0) or F32 (v1.0) header's ucode_version and ucode_feature_version; MEC index 1 (MEC2) 0: GC 11 loads
//   no second MEC image. RLC: the rlc v2 header; its v2.1 restore lists (SRLC / SRLG / SRLS) and v2.3 RLCP / RLCV parts. SDMA: the sdma
//   v2.0 header for each instance below `sdma_instances`. IMU: its header's ucode_version, feature 0. SOS: the running version (else the
//   container's header ucode_version) with the container's sOS descriptor version as the feature. TOC: the container's TOC descriptor
//   version for both. ASD and the TAs: their descriptor's version for both. SMC: GetSmuVersion, feature 0. MES / MES_KIQ: the raw words.
//   CE, GMC, VCE, UVD, MP5, DMCU, CAP: 0 (GC 11 has none of them); VCN, DMCUB, VPE: 0 (their engines are H1 / H2, not loaded here).
class InfoFirmwareTable {
 public:
  void fill(const FirmwareVersionInputs& in);
  // `index` is the MEC (0 or 1) or the SDMA instance; other kinds ignore it. Zeros for an index past the table.
  amd_core::AmdInfoFirmware get(amd_core::InfoFirmware which, uint32_t index) const;

 private:
  amd_core::AmdInfoFirmware entries_[kInfoFirmwareKinds] = {};
  uint32_t sdma_instances_ = 0;
};

// --- SENSOR -------------------------------------------------------------------------------------------------------------------------------
// The stable and peak clocks (MHz) of amdgpu's UMD pstate table for MP1 13.0.0 / 13.0.7: gfx peak = SkuTable.DriverReportedClocks.GameClockAc
// and standard = BaseClockAc when non-zero and below the highest GFXCLK level, else that level; UCLK standard and peak = the highest UCLK
// level. A clock without a DPM table counts 0 (its DPM feature is off).
struct PstateClocks {
  uint32_t gfx_standard = 0, gfx_peak = 0, uclk_standard = 0, uclk_peak = 0;
};
// False: a back end without these tables (the APUs), or a power-play copy too short for the field.
[[nodiscard]] bool pstate_clocks(amd_fw::swsmu::Backend backend, ConstByteView pptable, const DpmClockTable* gfx, const DpmClockTable* uclk,
                                 PstateClocks* out);
// The highest level of a DPM table (0 for none).
uint32_t dpm_max_mhz(const DpmClockTable* table);
uint32_t dpm_min_mhz(const DpmClockTable* table);

// The sensors of the metrics table (SmuMetricsExternal_t.SmuMetrics) of MP1 13.0.0 / 13.0.10 / 13.0.7, in amd_core::InfoSensor's units
// (looked up in the reference's read_sensor, status file "SENSOR facts"): GFX_SCLK the average gfx clock (AverageGfxclkFrequencyPostDs while
// AverageGfxActivity is at most 15 %, else PreDs) x 100, GFX_MCLK CurrClock[UCLK] x 100, GPU_LOAD AverageGfxActivity, GPU_AVG_POWER
// AverageSocketPower x 1000 (W to mW), VDDGFX AvgVoltage[GFX]; GPU_TEMP, GPU_INPUT_POWER and VDDNB are not reported (the reference
// answers EOPNOTSUPP for them on these back ends); the pstate sensors come from PstateClocks x 100.
inline constexpr uint32_t kGfxBusyThresholdPercent = 15;
class SensorReader {
 public:
  // False (not ready) for a back end without these fields: the GC 11 APUs (their metrics are not described yet: status file) and anything
  // the companions do not list.
  [[nodiscard]] bool init(amd_fw::swsmu::Backend backend);
  bool ready() const { return ready_; }
  // 0 and the value; kEinval for a sensor the back end does not report, a metrics copy shorter than the table, or before init.
  [[nodiscard]] int read(ConstByteView metrics, amd_core::InfoSensor sensor, const PstateClocks& pstates, uint32_t* value) const;
  // Whether `sensor` comes from the metrics table (the pstate ones do not).
  static bool from_metrics(amd_core::InfoSensor sensor);

 private:
  enum Slot : uint8_t { kGfxPostDs, kGfxPreDs, kGfxActivity, kUclk, kSocketPower, kVddgfx, kSlots };
  amd_fw::SmuField fields_[kSlots] = {};
  bool ready_ = false;
};

// --- the DEV_INFO fields outside GC (AmdgpuCore.md 17.1) -----------------------------------------------------------------------------
// AMDGPU_VRAM_TYPE_* of a memory kind (AtomBios.md 9.2).
uint32_t vram_type_code(amd_atom::AtomMemoryKind kind);
// GC 11 VM: 48-bit addresses with four page-table levels (9.1), 2 MiB fragments (log2 9 of 4 KiB pages).
inline constexpr uint8_t kVmVaBits = 48;
inline constexpr uint64_t kVmMaxPfn = 1ull << (kVmVaBits - 12);
inline constexpr uint32_t kVmFragmentLog2 = 9;
struct CommonStateInputs {
  uint32_t xclk_khz = 0;                       // reference_clock_khz() of the video BIOS gfx_info / smu_info value
  const DpmClockTable* gfx = nullptr;          // GFXCLK and UCLK DPM tables (with DPM: the SMU runs)
  const DpmClockTable* uclk = nullptr;
  bool dpm = false;
  uint32_t boot_sclk_10khz = 0, boot_mclk_10khz = 0;   // firmware_info boot clocks (without DPM)
  amd_atom::AtomMemoryKind memory = amd_atom::AtomMemoryKind::Unknown;
  uint32_t memory_width_bits = 0;
  uint32_t pcie_gen_mask = 0, pcie_mlw_mask = 0;       // CAIL masks (AmdCoreInfo.hpp)
};
// The fields of `out` that are not GC's: the counter clock, the DPM clock range (10 kHz) or the boot clocks, the VA layout of 9.1, the CPU
// page size, the memory type and width, the PCIe masks. ce_ram_size and the GS table depths stay 0 (GC 11 has no CE and no legacy GS).
void fill_common_state(const CommonStateInputs& in, amd_core::AmdInfoDeviceState* out);

// --- the device ---------------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kGdsBytes = 0x1000, kGwsEntries = 64, kOaEntries = 16;
inline constexpr uint32_t kMaxMetricsBytes = 1024;   // the largest metrics table of the GC 11 back ends is 0x188 bytes

// What does not change while the device runs; copied by attach().
struct InfoDeviceFacts {
  amd_core::AmdInfoDeviceState state;          // DEV_INFO (fill_device_state and fill_common_state)
  amd_core::IpVersion gc, sdma, vcn, jpeg, vpe;   // discovery versions; a zero major means absent
  uint32_t sdma_instances = 0, vcn_instances = 0, jpeg_instances = 0, vpe_instances = 0;
  uint32_t jpeg_rings_per_instance = 0;
  InfoFirmwareTable firmware;
  uint32_t gb_addr_config = 0;                 // the value GC init read (7.3 step 4)
  ConstByteView vbios;                         // the video BIOS image (empty: none); it must outlive the attachment
  const amd_atom::AmdAtomImage* atom = nullptr;   // its opened ATOM image (null: none)
  amd_fw::swsmu::Backend smu_backend = amd_fw::swsmu::Backend::Count;   // Count: no SMU (no DPM, no sensors)
  PstateClocks pstates;
};

// The live parts, implemented by the instance over the running bring-up. Called with the object's lock held.
class IInfoDeviceHost {
 public:
  [[nodiscard]] virtual Optional<uint64_t> timestamp() = 0;
  virtual uint32_t ready_rings(uint32_t hw_ip) = 0;
  virtual amd_core::AmdInfoMemory memory() = 0;
  virtual uint32_t vram_lost() = 0;
  // The GC registers (non-null while attached).
  virtual AmdNavi3xGc* gc() = 0;
  [[nodiscard]] virtual amd_fw::SmuStatus set_gfxoff(bool allow) = 0;
  // The metrics table into `out` (exactly metrics_bytes(); AmdNavi3xSmu::read_metrics); metrics_bytes() 0: none.
  virtual uint32_t metrics_bytes() = 0;
  [[nodiscard]] virtual amd_fw::SmuStatus read_metrics(ByteView out) = 0;

 protected:
  constexpr IInfoDeviceHost() = default;
  ~IInfoDeviceHost() = default;
};

class AmdNavi3xInfoDevice final : public amd_core::IAmdInfoDevice {
 public:
  AmdNavi3xInfoDevice() = default;
  AmdNavi3xInfoDevice(const AmdNavi3xInfoDevice&) = delete;
  AmdNavi3xInfoDevice& operator=(const AmdNavi3xInfoDevice&) = delete;

  // From now on the queries answer from `facts` and `host` (which must outlive the attachment). False, and nothing attached, when the host
  // has no GC or its metrics table is larger than kMaxMetricsBytes.
  [[nodiscard]] bool attach(const InfoDeviceFacts& facts, IInfoDeviceHost& host);
  // The queries answer as a device without running engines (runtime_resume: kEnodev) until the next attach.
  void detach();
  bool attached() const;

  // --- IAmdInfoDevice
  bool accel_working() override;
  Optional<uint32_t> crtc_index(uint32_t) override { return {}; }
  amd_core::AmdInfoBlock block(amd_core::InfoBlock which) override;
  uint32_t user_rings(uint32_t hw_ip) override;
  uint32_t userq_slots(uint32_t) override { return 0; }
  bool before_vega10() override { return false; }
  bool before_polaris10() override { return false; }
  // 0 while attached; kEnodev otherwise (probe only, stopped, suspended or in reset).
  [[nodiscard]] int runtime_resume() override;
  void runtime_put() override;
  uint64_t gpu_clock_counter() override;
  amd_core::AmdInfoFirmware firmware(amd_core::InfoFirmware which, uint32_t index) override;
  amd_core::AmdInfoCounters counters() override;
  amd_core::AmdInfoMemory memory() override;
  amd_core::AmdInfoGds gds() override;
  void mmr_begin() override;
  void mmr_end() override;
  amd_core::IReadMmrSource& mmr() override { return mmr_; }
  void device_state(amd_core::AmdInfoDeviceState& out) override;
  Optional<amd_core::AmdInfoGfxShadow> gfx_shadow(bool required) override;
  Optional<amd_core::AmdInfoSdmaCsa> sdma_csa() override;
  Optional<amd_core::AmdInfoVceClock> vce_clock_state(uint32_t) override { return {}; }
  ConstByteView vbios() override;
  Optional<amd_core::AmdInfoVbiosAtom> vbios_atom() override;
  uint32_t uvd_max_handles() override { return 0; }
  uint32_t uvd_used_handles() override { return 0; }
  bool dpm_enabled() override;
  [[nodiscard]] int read_sensor(amd_core::InfoSensor sensor, uint32_t* value) override;
  Optional<uint64_t> ras_features() override { return {}; }
  Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> video_codecs(bool) override { return {}; }

  static constexpr int kEnodev = -19;

 private:
  class Mmr final : public amd_core::IReadMmrSource {
   public:
    explicit Mmr(AmdNavi3xInfoDevice& owner) : owner_(owner) {}
    [[nodiscard]] bool read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) override;

   private:
    AmdNavi3xInfoDevice& owner_;
  };
  [[nodiscard]] bool read_register(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value);

  mutable kernel::Mutex lock_;
  kernel::Mutex mmr_lock_;
  InfoDeviceFacts facts_;
  IInfoDeviceHost* host_ = nullptr;
  SensorReader sensors_;
  bool gfxoff_disallowed_ = false;   // by mmr_begin(), given back by mmr_end()
  // runtime_resume() references (the amd_info_ioctl answers built from several calls): detach() refuses new ones and waits for these.
  uint32_t users_ = 0;
  bool detaching_ = false;
  kernel::ConditionVariable drained_;
  uint8_t metrics_[kMaxMetricsBytes] = {};
  Mmr mmr_{*this};
};

}  // namespace hardware::amd_navi3x
