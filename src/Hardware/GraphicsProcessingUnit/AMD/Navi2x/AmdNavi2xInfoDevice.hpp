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

// The render node's INFO query of a GC 10.3 device (docs/Hardware/AMD/Navi2x.md 17, AmdgpuCore.md 17.1; the ioctl itself is AmdgpuCore's
// amd_info_ioctl): AmdNavi2xInfoDevice is the device's amd_core::IAmdInfoDevice. The device attaches it once its bring-up runs
// (InfoDeviceFacts: what stays fixed until the next stop, suspend or reset; IInfoDeviceHost: the live parts) and detaches it before it
// stops, suspends or resets the engines.
//
//   - HW_IP_INFO / HW_IP_COUNT: the blocks of AmdNavi2xInfo (GFX 10.3, SDMA 5.2, VCN, JPEG), valid while attached; no UVD, VCE or VPE on
//     GC 10.3. The rings open to user submissions are the kernel rings that passed their tests (IInfoDeviceHost::ready_rings). No user
//     queue slots: user queues are a GC 11 feature (AmdgpuCore.md 10.9), GC 10.3 has none.
//   - TIMESTAMP: the GPU clock counter of 15.2 (0 when it cannot be read).
//   - FW_VERSION: InfoFirmwareTable, filled by the device from the files it read and the versions the firmware reported.
//   - NUM_BYTES_MOVED / EVICTIONS / CPU page faults: 0 (the kernel's buffers are pinned and nothing moves them); VRAM_LOST_COUNTER from
//     the host (15.4).
//   - VRAM_GTT / MEMORY from the host.
//   - GDS_CONFIG: 64 KiB of GDS, 64 GWS entries and 16 OA entries on every GC 10.3 chip (status file: looked up, gfx10 GDS init).
//   - READ_MMR_REG: the registers of Navi1x.md 11.11 at their GC 10.3 locations (InfoMmrList); none of them is read per shader engine
//     or array (the instance field of the request selects nothing on this SoC), GB_ADDR_CONFIG answers the value GC init read; GFXOFF
//     is held off from mmr_begin() to mmr_end().
//   - DEV_INFO: InfoDeviceFacts::state; no GFX shadow and no SDMA context save area on GC 10.3 / SDMA 5.2 (those are GC 11 user-queue
//     areas), so UQ_FW_AREAS answers EOPNOTSUPP as the reference does.
//   - VBIOS: the image of AmdNavi2xVbios with its ATOM strings and firmware revision.
//   - SENSOR while DPM runs: InfoSensorReader over the SMU's metrics table and the pstate clocks of info_pstate_clocks.
//   - VIDEO_CAPS: the lists of 13 for the chip's VCN (InfoDeviceFacts::video), converted at attach.
//   - CRTC_FROM_ID (no display block: I1), VCE_CLOCK_TABLE and NUM_HANDLES (no VCE or UVD), RAS_ENABLED_FEATURES (no RAS context in this
//     unit): absent, which the INFO query answers with EINVAL as the reference does for a device without them.
//
// Threads: every query takes the object's lock, so it sees a whole attach or detach, never part of one; attach() and detach() take it
// too. detach() waits for the answers in progress (runtime_resume() to runtime_put()). READ_MMR_REG holds the MMR lock from mmr_begin()
// to mmr_end() (lock order: MMR lock, then the object's lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMemoryInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMetrics.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xFirmwareBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

// --- READ_MMR_REG ------------------------------------------------------------------------------------------------------------------------
// Navi1x.md 11.11 at the GC 10.3 locations (Navi2x.KernelRegisters.md): GRBM_STATUS, GRBM_STATUS2, GRBM_STATUS_SE0..3, SDMA0_STATUS_REG,
// SDMA1_STATUS_REG (only where the chip has a second SDMA instance), CP_STAT, CP_STALLED_STAT1..3, CP_CPF_BUSY_STAT, CP_CPF_STALLED_STAT1,
// CP_CPF_STATUS, CP_CPC_BUSY_STAT, CP_CPC_STALLED_STAT1, CP_CPC_STATUS, GB_ADDR_CONFIG. The dword offsets user mode passes are the
// absolute dword indices: segment base (from the discovery table) + offset.
inline constexpr uint32_t kInfoMmrRegisters = 20;
class InfoMmrList {
 public:
  // Resolves every register with the identity's GC bases and SDMA instances. False (empty list) without an SDMA instance.
  [[nodiscard]] bool build(const Navi2xIdentity& id);
  bool allowed(uint32_t dword) const;
  uint32_t count() const { return count_; }
  uint32_t gb_addr_config_word() const { return gb_addr_config_; }

 private:
  uint32_t words_[kInfoMmrRegisters] = {};
  uint32_t count_ = 0;
  uint32_t gb_addr_config_ = 0;
};

// --- FW_VERSION --------------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kInfoFirmwareKinds = static_cast<uint32_t>(amd_core::InfoFirmware::kVpe) + 1;
// The answers of FW_VERSION. The device sets what it knows (the CP images of the files the PSP staged, the one SDMA 5.2 image every
// instance runs, the SMU's GetSmuVersion, the VCN image); the second MEC reports the first one's image (one MEC image on GC 10.3). Images
// this SoC does not have (UVD, VCE, CE on GC 10.3 without a CE file, MES, IMU, VPE, ...) answer zeros, as the reference does.
class InfoFirmwareTable {
 public:
  void set(amd_core::InfoFirmware which, uint32_t version, uint32_t feature);
  void set_cp(const CpFirmwareVersions& cp);
  void set_sdma(uint32_t version, uint32_t feature, uint32_t instances);
  // `index` is the SDMA instance for kSdma (zeros at or past the instances); other kinds ignore it.
  amd_core::AmdInfoFirmware get(amd_core::InfoFirmware which, uint32_t index) const;

 private:
  amd_core::AmdInfoFirmware entries_[kInfoFirmwareKinds] = {};
  uint32_t sdma_instances_ = 0;
};

// --- SENSOR ------------------------------------------------------------------------------------------------------------------------------
// The stable (UMD "profiling") and peak clocks in MHz of the discrete chips (status file: looked up, sienna_cichlid populate_umd_state_clk):
// peak = the highest GFXCLK / UCLK DPM level; standard = 1825 / 1000 on MP1 11.0.7 and 11.0.11 (Navi 21, 22), 1950 / 676 on 11.0.12
// (Navi 23), 2200 / 1000 on 11.0.13 (Navi 24).
struct InfoPstateClocks {
  uint32_t gfx_standard = 0, gfx_peak = 0, uclk_standard = 0, uclk_peak = 0;
};
// The APUs (MP1 11.5.0 / 11.5.2, 13.0.1 / 3 / 5 / 8) keep no such table: all four clocks are 0, as the reference answers (status file).
// False for an MP1 version that is not a GC 10.3 one.
[[nodiscard]] bool info_pstate_clocks(IpVersion mp1, const DpmClockTable& gfx, const DpmClockTable& uclk, InfoPstateClocks* out);

// The sensors of the GC 10.3 metrics tables, in amd_core::InfoSensor's units (status file "SENSOR facts"; the field choices are the
// reference's read_sensor of each back end, looked up because the documents give the layouts but not which field answers which sensor):
//   - Sienna Cichlid (SmuMetrics_t, _V2_t, _V3_t of smu11_driver_if_sienna_cichlid.h, the layout AmdNavi2xSmu chose from the firmware
//     version): GFX_SCLK the average gfx clock after deep sleep while AverageGfxActivity is at most 15 %, before it otherwise, x 100;
//     GFX_MCLK CurrClock[PPCLK_UCLK = 2] x 100; GPU_TEMP the edge temperature (whole degrees x 1000); GPU_LOAD AverageGfxActivity;
//     GPU_AVG_POWER AverageSocketPower x 1000 (W to mW); VDDGFX the SVI telemetry register of FirmwarePspSmu.md 15.4 (not a metrics
//     field: vddgfx_from_svi). GPU_INPUT_POWER and VDDNB are not reported (the reference answers EOPNOTSUPP), so they are EINVAL.
//   - Van Gogh, legacy (SmuMetrics_legacy_t, driver interface below 3) and current (SmuMetrics_t: the Current and Average halves of
//     smu11_driver_if_vangogh.h): GFX_SCLK GfxclkFrequency x 100, GFX_MCLK MemclkFrequency x 100 (MHz), GPU_TEMP GfxTemperature (hundredths
//     of a degree, cut to whole degrees) x 1000, GPU_LOAD GfxActivity / 100 (legacy) or Current.GfxActivity as it stands (current: the
//     firmware reports percent there), GPU_AVG_POWER CurrentSocketPower (legacy) or Average.CurrentSocketPower (mW), GPU_INPUT_POWER
//     Current.CurrentSocketPower (current only; the legacy table has no such reading, EINVAL), VDDGFX Voltage[2], VDDNB Voltage[1] (mV).
//   - Yellow Carp, 13.0.3 and 13.0.8 (smu13_driver_if_yellow_carp.h) and 13.0.5 (smu_v13_0_5_pmfw.h), SmuMetrics_t: GFX_SCLK, GFX_MCLK
//     and GPU_TEMP as Van Gogh; GPU_LOAD GfxActivity / 100; GPU_INPUT_POWER CurrentSocketPower (mW; GPU_AVG_POWER is not reported, EINVAL,
//     so the INFO query falls back to the input power); VDDGFX Voltage[0]; VDDNB Voltage[1].
// The pstate sensors are InfoPstateClocks x 100 on every chip (0 on the APUs, which keep no pstate table: info_pstate_clocks).
inline constexpr uint32_t kInfoGfxBusyThresholdPercent = 15;
inline constexpr uint32_t kInfoMaxMetricsBytes = 512;   // the largest GC 10.3 metrics layout is Van Gogh's 0xA8 bytes
class InfoSensorReader {
 public:
  // False (not ready) for a back end and layout pair GC 10.3 does not have, or a companion field missing.
  [[nodiscard]] bool init(amd_fw::swsmu::Backend backend, amd_fw::MetricsLayout layout);
  bool ready() const { return ready_; }
  amd_fw::swsmu::Backend backend() const { return backend_; }
  amd_fw::MetricsLayout layout() const { return layout_; }
  // The pstate sensors, answered from InfoPstateClocks without the metrics table.
  static bool is_pstate(amd_core::InfoSensor sensor);
  // Whether the back end reads VDDGFX from the SVI telemetry register rather than from its metrics table (Sienna Cichlid).
  static bool vddgfx_from_svi(amd_fw::swsmu::Backend backend) { return backend == amd_fw::swsmu::Backend::SiennaCichlid; }
  // Whether the layout of init() reports `sensor` from its metrics table.
  bool reports(amd_core::InfoSensor sensor) const;
  // 0 and the value; kEinval for a sensor the layout does not report, a metrics copy shorter than a field, a conversion overflow, or a
  // metrics sensor before init.
  [[nodiscard]] int read(ConstByteView metrics, amd_core::InfoSensor sensor, const InfoPstateClocks& pstates, uint32_t* value) const;

 private:
  enum Slot : uint8_t { kGfxClk, kGfxPreDs, kGfxActivity, kUclk, kAvgPower, kInputPower, kEdge, kVddgfx, kVddnb, kSlots };
  [[nodiscard]] bool resolve(Slot slot, const char* path);
  [[nodiscard]] int read_slot(ConstByteView metrics, Slot slot, uint32_t* value) const;
  amd_fw::SmuField fields_[kSlots] = {};
  uint16_t present_ = 0;                   // bit per Slot
  uint8_t activity_divisor_ = 1;           // GfxActivity in hundredths of a percent (100) or percent (1)
  uint16_t power_factor_ = 1;              // to milliwatts: 1000 for watts, 1 for milliwatts
  bool centidegrees_ = false;              // the temperature in hundredths of a degree (cut to whole degrees), else whole degrees
  bool deep_sleep_rule_ = false;           // Sienna Cichlid: GFX_SCLK picks the post- or pre-deep-sleep average by the activity
  // Where the fields live: a back end's SMU_METRICS table (header empty) or a named layout (Van Gogh's legacy table).
  const char* header_ = "";
  const char* layout_name_ = "";
  amd_fw::swsmu::Backend backend_ = amd_fw::swsmu::Backend::Count;
  amd_fw::MetricsLayout layout_ = amd_fw::MetricsLayout::None;
  bool ready_ = false;
};

// --- the device --------------------------------------------------------------------------------------------------------------------------
// GDS of GC 10.3 (status file).
inline constexpr uint32_t kInfoGdsBytes = 0x10000, kInfoGwsEntries = 64, kInfoOaEntries = 16;
inline constexpr uint32_t kInfoMaxVideoCodecs = 8;   // one entry per codec of 13 at most

// What does not change while the device runs; copied by attach().
struct InfoDeviceFacts {
  amd_core::AmdInfoDeviceState state;          // DEV_INFO (info_device_state and the memory / clock fields of the device)
  amd_core::AmdInfoBlock gfx, sdma, vcn, jpeg;   // AmdNavi2xInfo's blocks (valid: the block's rings passed their tests)
  InfoFirmwareTable firmware;
  uint32_t gb_addr_config = 0;                 // the value GC init read (7.5)
  VideoCaps video;                             // the lists of 13 (empty: no VCN)
  ConstByteView vbios;                         // the video BIOS image (empty: none); it must outlive the attachment
  const amd_atom::AmdAtomImage* atom = nullptr;   // its opened ATOM image (null: none)
  bool sensors = false;                        // the SMU runs DPM: SENSOR reads the metrics (state.dpm_enabled is reported)
  bool pstates_known = false;                  // info_pstate_clocks succeeded (the discrete chips)
  InfoPstateClocks pstates;
  amd_fw::swsmu::Backend smu_backend = amd_fw::swsmu::Backend::Count;   // the MP1 version's back end (navi2x_smu_backend); Count: none
};

// GC 10.3 VM (9.1): 48-bit addresses, four page-table levels, 2 MiB fragments (log2 9 of 4 KiB pages).
inline constexpr uint8_t kInfoVmVaBits = 48;
inline constexpr uint64_t kInfoVmMaxPfn = 1ull << (kInfoVmVaBits - 12);
inline constexpr uint32_t kInfoVmFragmentLog2 = 9;

// AMDGPU_VRAM_TYPE_* of a memory kind (AtomBios.md 9.2).
uint32_t info_vram_type(amd_atom::AtomMemoryKind kind);

// What the running engines know, for build_info_facts.
struct InfoFactsInput {
  const Navi2xIdentity* id = nullptr;
  const amd_core::GcInfo* gc = nullptr;          // the discovery table's GC record
  const GfxTopology* topology = nullptr;         // what GC init measured (AmdNavi2xGcBlock::topology)
  uint16_t device_id = 0;
  uint8_t pci_revision = 0;
  uint32_t strap_revision = 0;
  bool gfx_ready = false, sdma_ready = false, vcn_ready = false;   // the block's rings passed their tests
  CpFirmwareVersions cp;
  uint32_t sdma_firmware = 0;                    // the one SDMA 5.2 image's ucode version
  uint32_t smc_version = 0;                      // GetSmuVersion (0: no SMU)
  uint32_t vcn_firmware = 0;                     // the VCN image's ucode version (0: none)
  const PspFileVersions* files = nullptr;        // the FW_VERSION answers of the files the PSP read (null: none read)
  const DpmClockTable* gfx_dpm = nullptr;        // non-null while DPM runs (AmdNavi2xSmu::dpm_table)
  const DpmClockTable* uclk_dpm = nullptr;
  const amd_atom::AmdAtomImage* atom = nullptr;  // the opened video BIOS (null: none)
  const amd_atom::AtomFirmwareInfo* firmware_info = nullptr;
  uint32_t bios_scratch4 = 0;                    // BIOS_SCRATCH_4 (the vram_info module index of the discrete chips)
  uint32_t pcie_gen_mask = 0, pcie_mlw_mask = 0; // the CAIL masks of pcie_masks() (AmdNavi2xPcieLink.hpp)
};
// The facts of an attachment: info_device_state over the topology, the blocks (JPEG takes VCN's version on these chips, 13), the
// firmware table, the VM layout, the DPM clock range (or the boot clocks without DPM), the memory type and width of the video BIOS,
// the codec lists of 13 (AV1 dropped when VCN instance 0 is harvested), the pstate clocks and the PCI Express masks of the input. On a
// failure `out` is not changed.
[[nodiscard]] InfoStatus build_info_facts(const InfoFactsInput& in, InfoDeviceFacts* out);

// The live parts, implemented by the device over its running engines. Called with the object's lock held.
class IInfoDeviceHost {
 public:
  [[nodiscard]] virtual Optional<uint64_t> timestamp() = 0;
  virtual uint32_t ready_rings(uint32_t hw_ip) = 0;
  virtual amd_core::AmdInfoMemory memory() = 0;
  virtual uint32_t vram_lost() = 0;
  // One register by its absolute dword index (only offsets InfoMmrList allows are passed).
  virtual uint32_t read_register(uint32_t dword) = 0;
  // GFXOFF held off (true) or the hold given back (false); false when the hold could not be taken.
  [[nodiscard]] virtual bool hold_gfxoff(bool hold) = 0;
  // The metrics table into `out` (AmdNavi2xSmu::copy_metrics), the layout it was read with in `layout`.
  [[nodiscard]] virtual amd_fw::SmuStatus read_metrics(ByteView out, uint32_t* bytes, amd_fw::MetricsLayout* layout) = 0;
  // FirmwarePspSmu.md 15.4: SMUSVI0_TEL_PLANE0 (absent where the chip's SMUIO has no such register).
  [[nodiscard]] virtual Optional<uint32_t> svi_telemetry() = 0;

 protected:
  constexpr IInfoDeviceHost() = default;
  ~IInfoDeviceHost() = default;
};

enum class InfoAttachStatus : uint8_t {
  kOk,
  kAlreadyAttached,
  kNoSdma,          // the MMR list cannot be built (InfoMmrList::build)
  kTooManyCodecs,   // a codec list longer than kInfoMaxVideoCodecs
};

class AmdNavi2xInfoDevice final : public amd_core::IAmdInfoDevice {
 public:
  AmdNavi2xInfoDevice() = default;
  AmdNavi2xInfoDevice(const AmdNavi2xInfoDevice&) = delete;
  AmdNavi2xInfoDevice& operator=(const AmdNavi2xInfoDevice&) = delete;

  // From now on the queries answer from `facts` and `host` (which, like `id`, must outlive the attachment). On a refusal nothing is
  // attached.
  [[nodiscard]] InfoAttachStatus attach(const Navi2xIdentity& id, const InfoDeviceFacts& facts, IInfoDeviceHost& host);
  // Waits for the answers in progress, then the queries answer as a device without running engines (runtime_resume: kEnodev) until the
  // next attach.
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
  Optional<amd_core::AmdInfoGfxShadow> gfx_shadow(bool) override { return {}; }
  Optional<amd_core::AmdInfoSdmaCsa> sdma_csa() override { return {}; }
  Optional<amd_core::AmdInfoVceClock> vce_clock_state(uint32_t) override { return {}; }
  ConstByteView vbios() override;
  Optional<amd_core::AmdInfoVbiosAtom> vbios_atom() override;
  uint32_t uvd_max_handles() override { return 0; }
  uint32_t uvd_used_handles() override { return 0; }
  bool dpm_enabled() override;
  [[nodiscard]] int read_sensor(amd_core::InfoSensor sensor, uint32_t* value) override;
  Optional<uint64_t> ras_features() override { return {}; }
  Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> video_codecs(bool encode) override;

  static constexpr int kEnodev = -19;

 private:
  class Mmr final : public amd_core::IReadMmrSource {
   public:
    explicit Mmr(AmdNavi2xInfoDevice& owner) : owner_(owner) {}
    [[nodiscard]] bool read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) override;

   private:
    AmdNavi2xInfoDevice& owner_;
  };
  [[nodiscard]] bool read_register(uint32_t dword_offset, uint32_t* value);
  void clear_locked();

  mutable kernel::Mutex lock_;
  kernel::Mutex mmr_lock_;
  InfoDeviceFacts facts_;
  IInfoDeviceHost* host_ = nullptr;
  InfoMmrList mmr_list_;
  InfoSensorReader sensors_;
  amd_core::AmdInfoVideoCodec decode_[kInfoMaxVideoCodecs] = {};
  amd_core::AmdInfoVideoCodec encode_[kInfoMaxVideoCodecs] = {};
  uint32_t decode_count_ = 0, encode_count_ = 0;
  bool gfxoff_held_ = false;   // by mmr_begin(), given back by mmr_end()
  // runtime_resume() references (an answer built from several calls): detach() refuses new ones and waits for these.
  uint32_t users_ = 0;
  bool detaching_ = false;
  kernel::ConditionVariable drained_;
  uint8_t metrics_[kInfoMaxMetricsBytes] = {};
  Mmr mmr_{*this};
};

}  // namespace hardware::amd_navi2x
