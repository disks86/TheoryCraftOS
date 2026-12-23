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

// The ADS, the "additional data structure" the GuC reads at boot (docs/Hardware/Intel/GuCHuC.md 8.4), with what hangs off it:
//   - guc_policies (8.4) and guc_gt_system_info: the logical-to-physical mapping table, the per-class enabled masks, generic_gt_sysinfo;
//   - the save/restore register list of every engine (8.4): the family unit's workaround and tuning registers for that engine, plus
//     RING_HWS_PGA and RING_IMR, CCS_MODE on the engine the caller names, the 32 LNCFCMOCS registers on the render engine where
//     Wa_1607983814 applies, RING_IDLEDLY where Wa_16023105232 or Wa_14025941587 applies. Each list is sorted by offset without duplicates;
//   - the golden context images, one per engine class that has one, page aligned (the family unit copies its default context in);
//   - the workaround KLV list of 16.3 (one page; the ADS points at it only when it is not empty);
//   - the state-capture register lists of 15.5 (first page: the empty "null" list every unused slot points at);
//   - the GuC's private data area (`private_data_size` of the CSS header, page aligned, zero);
//   - guc_um_init_params and its three 64 KiB queues, only on GTs with recoverable page faults.
//
// The layout is fixed by UcAdsConfig at create(); fill() (re)writes every part except the golden images, before every GuC load. Offsets of
// registers in other units' documents: engine-relative ring registers and FORCEWAKE_GT, RCU_MODE, CCS_MODE, LNCFCMOCS, SC_INSTDONE*,
// SFC_DONE from Xe2Xe3.Registers.md and Gen12XeLP.Registers.md (the same offsets on every generation the GuC runs on).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWorkarounds.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// --- GuC engine classes (8.4) and capture classes (15.5)
inline constexpr uint32_t kUcEngineClasses = 16, kUcMaxEngineInstances = 32;
inline constexpr uint8_t kUcClassRender = 0, kUcClassVideoDecode = 1, kUcClassVideoEnhance = 2, kUcClassCopy = 3, kUcClassCompute = 4,
                         kUcClassOther = 5, kUcClassPaging = 6;
inline constexpr uint32_t kUcCaptureClasses = 16, kUcCaptureOwners = 2;   // owners: 0 PF, 1 VF
inline constexpr uint8_t kUcCaptureRenderCompute = 0, kUcCaptureVideo = 1, kUcCaptureVideoEnhance = 2, kUcCaptureBlitter = 3, kUcCaptureOther = 4,
                         kUcCapturePaging = 5, kUcCaptureNone = 0xFF;
// The capture class of a GuC engine class; kUcCaptureNone for a class the GuC does not capture.
constexpr uint8_t uc_capture_class(uint8_t guc_class) {
  constexpr uint8_t kMap[7] = {kUcCaptureRenderCompute, kUcCaptureVideo, kUcCaptureVideoEnhance, kUcCaptureBlitter,
                               kUcCaptureRenderCompute, kUcCaptureOther, kUcCapturePaging};
  return guc_class < 7 ? kMap[guc_class] : kUcCaptureNone;
}

// --- guc_mmio_reg (8.4): offset, value (0 here), flags, mask (0)
inline constexpr uint32_t kUcRegMasked = 1u << 0, kUcRegSteeringNeeded = 1u << 1, kUcRegMaskedWithValue = 1u << 2, kUcRegRestoreOnly = 1u << 3;
constexpr uint32_t uc_reg_steering(uint32_t group, uint32_t instance) {
  return kUcRegSteeringNeeded | ((group & 0x1F) << 12) | ((instance & 0xF) << 20);
}
struct UcMmioReg {
  uint32_t offset = 0;
  uint32_t flags = 0;
};
struct UcGucMmioReg {   // the 16-byte entry as the GuC reads it
  uint32_t offset, value, flags, mask;
};
static_assert(sizeof(UcGucMmioReg) == 16 && alignof(UcGucMmioReg) == 4, "guc_mmio_reg is 16 bytes");

// --- Layout of the fixed part (8.4)
inline constexpr uint32_t kUcAdsBytes = 0x11DC;
inline constexpr uint32_t kUcAdsPoliciesOffset = 0x11DC;
inline constexpr uint32_t kUcAdsSystemInfoOffset = 0x123C, kUcAdsSystemInfoBytes = 0x280;
inline constexpr uint32_t kUcAdsEngineUsageOffset = 0x14BC, kUcAdsEngineUsageBytes = 0x4000;
inline constexpr uint32_t kUcAdsUmInitOffset = 0x54BC, kUcAdsUmInitBytes = 0x80;
inline constexpr uint32_t kUcAdsRegsetOffset = 0x553C;
inline constexpr uint32_t kUcAdsPage = 4096;
inline constexpr uint32_t kUcAdsUmQueueBytes = 64 * 1024, kUcAdsUmQueues = 3;
inline constexpr uint32_t kUcAdsUnusedMapping = 32;   // mapping_table value of an unused logical instance
inline constexpr uint32_t kUcAdsMaxRegsPerEngine = 1024;

// guc_ads field offsets
inline constexpr uint32_t kAdsRegStateList = 0x0000, kAdsSchedulerPolicies = 0x1004, kAdsGtSystemInfo = 0x1008, kAdsControlData = 0x1010,
                          kAdsGoldenContextLrca = 0x1014, kAdsEngStateSize = 0x1054, kAdsPrivateData = 0x1094, kAdsUmInitData = 0x1098,
                          kAdsCaptureInstance = 0x109C, kAdsCaptureClass = 0x111C, kAdsCaptureGlobal = 0x119C, kAdsWaKlvLo = 0x11A4,
                          kAdsWaKlvHi = 0x11A8, kAdsWaKlvSize = 0x11AC;
// guc_gt_system_info field offsets (relative to it)
inline constexpr uint32_t kSysInfoMappingTable = 0x000, kSysInfoEnabledMasks = 0x200, kSysInfoGeneric = 0x240;
inline constexpr uint32_t kSysInfoGenericSlices = 0, kSysInfoGenericVdboxSfc = 1, kSysInfoGenericDoorbellsPerSqidi = 2;

// --- Register offsets the ADS lists (engine-relative ones are added to the engine's MMIO base in save/restore lists; capture lists keep them
// relative, the GuC adds the base per instance, 15.5).
namespace ads_reg {
inline constexpr uint32_t kRingTail = 0x30, kRingHead = 0x34, kRingStart = 0x38, kRingCtl = 0x3C, kRingStartUdw = 0x48, kRingActhdUdw = 0x5C,
                          kRingDmaFaddUdw = 0x60, kRingIpehr = 0x68, kRingInstdone = 0x6C, kRingActhd = 0x74, kRingDmaFadd = 0x78,
                          kRingHwsPga = 0x80, kRingHwstam = 0x98, kRingMiMode = 0x9C, kRingImr = 0xA8, kRingEir = 0xB0, kRingEmr = 0xB4,
                          kRingEsr = 0xB8, kIndirectRingState = 0x108, kRingBbaddr = 0x140, kRingBbaddrUdw = 0x168,
                          kRingExeclistStatusLo = 0x234, kRingExeclistStatusHi = 0x238, kRingIdledly = 0x23C, kRingCurrentLrca = 0x240,
                          kGfxMode = 0x29C, kRingCsmqdebug = 0x2B0, kRingExeclistSqContentsLo = 0x510, kRingExeclistSqContentsHi = 0x514;
inline constexpr uint32_t kForcewakeGt = 0xA188, kRcuMode = 0x14800, kCcsMode = 0x14804, kScInstdone = 0x7100, kScInstdoneExtra = 0x7104,
                          kScInstdoneExtra2 = 0x7108, kLncfcmocs0 = 0xB020, kLncfcmocsCount = 32, kSfcDone0 = 0x1CC000, kSfcDoneStride = 0x1000;
}  // namespace ads_reg

// --- Inputs
struct UcAdsEngine {
  uint8_t guc_class = 0;
  uint8_t physical = 0;           // physical instance (fuse position)
  uint8_t logical = 0;            // logical instance (the numbering submit masks use)
  uint32_t mmio_base = 0;         // the engine's ring base (absolute)
  bool holds_ccs_mode = false;    // compute dispatch mode is enabled and this engine carries CCS_MODE in its list
  ArrayView<const UcMmioReg> registers;   // the family unit's workaround and tuning registers for this engine (absolute offsets)
};

struct UcAdsGolden {
  uint32_t context_bytes = 0;          // replayable context image of the class (0: the class has none)
  uint32_t register_state_bytes = 0;   // its leading register-state block (eng_state_size = context - register state)
};

// Fixed at create(): decides the layout.
//
// `minimal`: the ADS of the minimal load (7.1 step 4), made before the engines are known: guc_policies, guc_gt_system_info with an
// all-invalid mapping table and no enabled engines (doorbell count included), every class's golden context address pointing at one zeroed
// page with an engine-state size of 0, and the private data area. No save/restore or capture lists, no workaround KLVs, no um queues:
// `engines`, `golden`, `page_faults` and `capture_steered` must be left empty.
struct UcAdsConfig {
  const UcPlatform* platform = nullptr;
  bool minimal = false;
  ArrayView<const UcAdsEngine> engines;
  UcAdsGolden golden[kUcEngineClasses];
  uint32_t private_data_size = 0;               // from the GuC's CSS header
  bool page_faults = false;                     // unified shared memory: guc_um_init_params and its queues
  ArrayView<const UcMmioReg> capture_steered;   // steered render-class registers (per-slice INSTDONE copies) with steering flags set
};

// May change between loads (fill()).
struct UcAdsFill {
  UcVersion guc_release;               // the loaded GuC's release (workaround KLV gates)
  UcWaKlvOptions wa_options;
  bool disable_engine_reset = false;   // guc_policies.global_flags bit 0
  uint32_t slice_count = 0;            // generic_gt_sysinfo[0] (i915 platforms only; xe leaves it 0)
  uint32_t vdbox_sfc_mask = 0;         // generic_gt_sysinfo[1] (i915 platforms only), from uc_vdbox_sfc_mask
  uint32_t dist_dbs_populated = 0;     // DIST_DBS_POPULATED register value (Gen12+ integrated): doorbells per SQIDI = bits 23:16 + 1
};

// --- generic_gt_sysinfo helpers (8.4)
struct UcMediaEngineMasks {
  uint32_t vdbox = 0, vebox = 0;   // physical instances present
};
// From the media fuse register 0x9140: VDBOX bits 7:0, VEBOX bits 19:16; disable masks below media IP 12.55 (inverted here).
UcMediaEngineMasks uc_media_engine_masks(const UcPlatform& p, uint32_t fuse_9140);
// generic_gt_sysinfo[1]: the VDBOX instances that reach an SFC. `sfc_fuse_911c` is register 0x911c (bits 27:24: SFC enable, media 12.55+).
uint32_t uc_vdbox_sfc_mask(const UcPlatform& p, uint32_t vdbox_mask, uint32_t sfc_fuse_911c);

enum class UcAdsStatus : uint8_t { Ok, BadConfig, TooManyRegisters, OutOfMemory, NotCreated, KlvListTooLong };
const char* uc_ads_status_name(UcAdsStatus status);

struct UcAdsLayout {
  uint32_t regset = kUcAdsRegsetOffset, regset_bytes = 0;
  uint32_t golden[kUcEngineClasses] = {};   // offsets (0: none)
  uint32_t minimal_golden = 0;              // minimal ADS: the one page every golden context address points at
  uint32_t wa_klv = 0;
  uint32_t capture = 0, capture_bytes = 0;  // the first page is the null list
  uint32_t private_data = 0, private_bytes = 0;
  uint32_t total = 0;
};

class UcAds {
 public:
  // Validates `config`, lays the buffer out and allocates it (system memory, GuC-reachable range) and the page-fault queues. The engines
  // view must stay valid until fill() has run.
  [[nodiscard]] UcAdsStatus create(IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, const UcAdsConfig& config);
  // Zeroes and writes every part except the golden images, then tells the GGTT owner the CPU wrote the buffer.
  [[nodiscard]] UcAdsStatus fill(const UcAdsFill& fill);
  void release();

  bool created() const { return memory_.valid(); }
  bool minimal() const { return minimal_; }
  uint64_t ggtt() const { return memory_.ggtt(); }   // boot parameter 4
  const UcAdsLayout& layout() const { return layout_; }
  // The golden image of a class (empty when it has none) for the family unit to copy its default context into; golden_written() after.
  ByteView golden_context(uint8_t guc_class) const;
  void golden_written(uint8_t guc_class) const;
  uint64_t um_queue_ggtt() const { return um_queues_.ggtt(); }   // the page-fault queue (0), response queue (+64 KiB), access counters (+128 KiB)
  ConstByteView bytes() const { return memory_.cpu(); }

 private:
  [[nodiscard]] UcAdsStatus create_minimal(IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, const UcAdsConfig& config);
  [[nodiscard]] bool write_regsets(const UcSharedDwords& words);
  void write_system_info(const UcSharedDwords& words, const UcAdsFill& fill);
  void write_capture(const UcSharedDwords& words);
  uint32_t engine_register_bound(const UcAdsEngine& engine) const;

  UcGgttAllocation memory_, um_queues_;
  UcPlatform platform_;
  ArrayView<const UcAdsEngine> engines_;
  UcAdsGolden golden_[kUcEngineClasses] = {};
  ArrayView<const UcMmioReg> capture_steered_;
  bool page_faults_ = false;
  bool minimal_ = false;
  UcAdsLayout layout_;
};

// The xe capture lists of 15.5, exposed for tests and the state-capture parser: writes the entries of one list into `out` and returns the
// count (or the count needed when `out` is too short: nothing is written then).
uint32_t uc_capture_global_list(ArrayView<UcMmioReg> out);
uint32_t uc_capture_class_list(const UcPlatform& p, uint8_t capture_class, ArrayView<const UcMmioReg> steered, ArrayView<UcMmioReg> out);
uint32_t uc_capture_instance_list(const UcPlatform& p, uint8_t capture_class, ArrayView<UcMmioReg> out);

}  // namespace hardware::intel_uc
