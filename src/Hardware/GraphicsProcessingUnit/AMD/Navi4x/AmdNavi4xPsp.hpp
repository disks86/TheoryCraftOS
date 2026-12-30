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

// Firmware loading through the PSP on MP0 14.0.x (docs/Hardware/AMD/Navi4x.md 7.2 step 4, 8.1, 8.2; FirmwarePspSmu.md 6.2-6.4, 7.2, 8.4,
// 8.5, 8.6.1). The PSP protocol itself (bootloader stages, KM ring, LOAD_TOC, TMR, LOAD_IP_FW in microcode-ID order, AUTOLOAD_RLC, the
// register list, the TAs) is FirmwarePspSmu's amd_fw::AmdFwPsp / AmdFwPspLoader (variant v14). This file gives them what is Navi 4x's:
//
//   - AmdNavi4xFwDevice: amd_fw::IAmdFwDevice on this unit: the register BAR, the segment bases of MP0, MP1, SMUIO, GC and NBIO (and THM,
//     PWR from the discovery table), SMN through BIF_BX0_PCIE_INDEX / _DATA, the HDP flush of section 6.5, and GPU buffers in system
//     memory mapped through the GART at the alignment asked for (the PSP takes the private buffer's address >> 20, so it must be 1 MiB
//     aligned in the GPU's address space). Video memory has no CPU view in this unit (the frame-buffer BAR is a register space), so a
//     buffer that must be in VRAM is refused and "VRAM or GTT" is placed in GTT (status file, open gaps).
//   - the GC 12 images in the firmware buffer (8.6.1): which part of each file becomes which driver microcode ID:
//       RS64 PFP / ME: the code as CP_RS64_PFP / _ME, the data once per graphics pipe stack (P0, P1);
//       RS64 MEC: the code as CP_RS64_MEC, the data once per compute pipe stack (P0..P3: four pipes after a PSP load, 8.3);
//       RLC v2.0-2.2: RLC_G (the payload), v2.1 the three restore lists when present, v2.2 RLC_IRAM / RLC_DRAM when present;
//       IMU v1.0: IMU_I (IRAM) and IMU_D (DRAM);
//       SDMA v3.0: SDMA_RS64 (one image for both engines; the PSP firmware type is SDMA_UCODE_TH0);
//       MES v1.0: CP_MES / CP_MES_DATA from the scheduler file, CP_MES1 / CP_MES1_DATA from `_mes1.bin`; with unified MES the
//         `_uni_mes.bin` image serves both pipes, so it is given as both;
//       SMU: SMC, the payload of `smu_14_0_x.bin`;
//     plus images the caller adds (VCN, DMCUB of the display and video units).
//   - MP0 14.0.5: no `_sos` file; the single `psp_14_0_5_toc.bin` (a PSP firmware header v1.0 whose payload is the TOC) gives the TOC of
//     LOAD_TOC, and no bootloader stage runs (8.2).
//   - AmdNavi4xPsp: parse the files, lay the images out, copy them into one GTT buffer, start the PSP and run the load; suspend and stop.
//     With GDDR6 training asked for (PspStartConfig::training, decided by plan_memory_training), step 1 of the load trains the memory
//     (FirmwarePspSmu 8.11): a cold start asks for LONG (the BIST range saved and restored, the training data then saved into the
//     driver's 0x1000-byte cache), a resume for SHORT (the cache restored to the area first). The rules of 8.11 decide the operations;
//     the cache counts as valid after a save that succeeded. The layout of the PSP-to-host header is not documented, so it is never
//     taken as valid (status file): a SAVE then always comes with a LONG training.
//   - the video engines' PSP loads after the boot (amd_video::AmdVideoPsp): the indirect DPG SRAM image of a VCN instance (LOAD_IP_FW with
//     GFX_FW_TYPE_VCN0_RAM / VCN1_RAM, VideoCodecs.md 7.7 step 13) and of JPEG (GFX_FW_TYPE_JPEG_RAM, VideoCodecs.Sequences.md 6.5), while
//     the security OS runs. SET_MMHUB_ECO_SEC_LEVEL is refused: VCN / JPEG 5.3 only, and its command body is not documented.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwMemTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwTrustedApps.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

using amd_fw::UcodeId;

// --- the firmware device ----------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kFwIpCount = static_cast<uint32_t>(amd_fw::Ip::Count);

// The segment bases amd_fw asks for, by amd_fw::Ip.
struct FwSegments {
  uint32_t base[kFwIpCount][kMaxSegments] = {};
  uint8_t count[kFwIpCount] = {};
};
// MP0, MP1, SMUIO, GC and NBIO from the unit's bases.
FwSegments fw_segments(const SegmentBases& bases);
// THM and PWR (not in the unit's register table) from the discovery table; absent blocks stay absent.
void fw_segments_add_discovery(FwSegments& segments, const amd_core::DiscoveryTable& table);

class AmdNavi4xFwDevice final : public amd_fw::IAmdFwDevice {
 public:
  static constexpr uint32_t kMaxBuffers = 32;

  AmdNavi4xFwDevice(AmdNavi4xMmio& mmio, allocators::IAllocator& allocator, AmdNavi4xGart& gart, const HdpRemap& hdp, const FwSegments& segments,
                    uint64_t vram_bytes)
      : mmio_(mmio), allocator_(allocator), gart_(gart), hdp_(hdp), segments_(segments), vram_bytes_(vram_bytes) {}
  ~AmdNavi4xFwDevice();
  AmdNavi4xFwDevice(const AmdNavi4xFwDevice&) = delete;
  AmdNavi4xFwDevice& operator=(const AmdNavi4xFwDevice&) = delete;

  driver::IRegisterSpace& registers() override { return mmio_.space(); }
  [[nodiscard]] bool segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const override;
  // SMN through AmdNavi4xMmio::smn_read32 / smn_write32 (BIF_BX0_PCIE_INDEX / _DATA under the lock every SMN user shares).
  uint32_t smn_read32(uint32_t address) override;
  void smn_write32(uint32_t address, uint32_t value) override;
  // Every live buffer cleaned from the CPU caches, then the HDP flush of 6.5.
  void hdp_flush() override;
  // Every live buffer invalidated in the CPU caches. HDP 7.0 has no read cache to invalidate (AmdgpuCore: HDP 5.2, 6 and 7 need none).
  void hdp_invalidate() override;
  // GTT: system memory, zeroed, mapped into consecutive GART pages whose first GPU address is a multiple of `alignment` (a power of two,
  // at least 4 KiB). Placement::Vram is refused (no CPU view of video memory). False, with nothing kept: out of memory, GART pages or
  // buffer slots, a size of 0 or larger than the GART.
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override;
  void release(amd_fw::GpuBuffer& buffer) override;
  uint64_t vram_bytes() const override { return vram_bytes_; }

  uint32_t live_buffers() const;

 private:
  struct Slot {
    driver::DmaBuffer memory;
    uint64_t first_page = 0;    // as the GART allocator handed it out
    uint64_t mapped_page = 0;   // the first page mapped (aligned)
    uint64_t pages = 0;         // pages mapped
    bool live = false;
  };
  void free_slot(Slot& slot);

  AmdNavi4xMmio& mmio_;
  allocators::IAllocator& allocator_;
  AmdNavi4xGart& gart_;
  HdpRemap hdp_;
  FwSegments segments_;
  uint64_t vram_bytes_;
  mutable kernel::Mutex lock_;
  Slot slots_[kMaxBuffers];
};

// --- the firmware buffer (8.6.1) --------------------------------------------------------------------------------------------------------
// The parsed GC 12 files (views into the files).
struct Gc12Firmware {
  Rs64Image pfp, me, mec;
  RlcImage rlc;
  ImuImage imu;
  SdmaImage sdma;
  MesImage mes[2];        // scheduler pipe, KIQ pipe (the unified image in both with unified MES)
  ConstByteView smu;      // the SMC payload
};

enum class PspPlanError : uint8_t {
  kNone,
  kMissingImage,     // a part every PSP load needs is empty (a CP / MES code or data part, RLC_G, IMU, SDMA, SMU)
  kTooMany,          // more images than the plan holds, or an extra image with an ID given twice
  kLayout,           // the firmware buffer layout overflowed
  kBufferTooSmall,   // fill_psp_buffer: the buffer or the list is smaller than the plan
};
const char* psp_plan_error_name(PspPlanError error);

struct PspPlanImage {
  UcodeId id = UcodeId::Maximum;
  ConstByteView bytes;
};
inline constexpr uint32_t kMaxPspImages = 40;
inline constexpr uint32_t kMecPspStacks = 4;   // 8.3: MEC pipes 0..3 after a PSP load

struct PspPlan {
  PspPlanImage images[kMaxPspImages];
  amd_fw::FirmwareBufferLayout::Placement placement[kMaxPspImages];
  uint32_t count = 0;
  uint32_t buffer_bytes = 0;   // a multiple of 4 KiB
  const PspPlanImage* find(UcodeId id) const;
};

// The images of `firmware` and the `extra` ones (each ID once), each placed 4 KiB aligned.
[[nodiscard]] PspPlanError plan_psp_images(const Gc12Firmware& firmware, ArrayView<const PspPlanImage> extra, PspPlan* out);
// Copies every image to its placement in `buffer` (the CPU view of plan.buffer_bytes at `gpu_address`), zero-filling the gaps, and
// writes the loader's list (plan.count entries) to `out`.
[[nodiscard]] PspPlanError fill_psp_buffer(const PspPlan& plan, ByteView buffer, uint64_t gpu_address, ArrayView<amd_fw::PspUcode> out);

// --- MP0 14.0.5 TOC image (8.2) ---------------------------------------------------------------------------------------------------------
// `psp_14_0_5_toc.bin`: a PSP firmware header v1.0 (common header, major 1) whose payload is the TOC. The result is a container with only
// the TOC image (its version is the header's microcode version).
[[nodiscard]] amd_fw::HeaderError parse_psp_toc_file(ConstByteView file, amd_fw::PspContainer* out);

// --- the load ----------------------------------------------------------------------------------------------------------------------------
// The files as read (untrusted). `mes1` is empty with unified MES (then `mes` is `_uni_mes.bin`); `sos` is empty on 14.0.5 and `toc` is
// used only there; `ta` is optional.
struct PspFiles {
  ConstByteView sos, toc, ta;
  ConstByteView pfp, me, mec, rlc, imu, sdma, mes, mes1, smu;
};

// The files of section 8.1 a PSP load reads, as owned buffers.
class PspFileSet {
 public:
  explicit PspFileSet(allocators::IAllocator& allocator)
      : sos_(allocator), toc_(allocator), ta_(allocator), pfp_(allocator), me_(allocator), mec_(allocator), rlc_(allocator),
        imu_(allocator), sdma_(allocator), mes_(allocator), mes1_(allocator), smu_(allocator) {}
  // Reads every file the target needs (the kicker names where 8.1 says, the unified or the two MES files, the 14.0.5 TOC instead of the
  // `_sos` file). False with `missing` naming the first image that is absent; the TA file is optional.
  [[nodiscard]] bool read(driver::IFirmwareSource& source, const FirmwareTarget& target, bool unified_mes, Image* missing);
  PspFiles views() const;

 private:
  ByteBuffer sos_, toc_, ta_, pfp_, me_, mec_, rlc_, imu_, sdma_, mes_, mes1_, smu_;
  bool has_ta_ = false, has_toc_ = false, has_sos_ = false, unified_ = false;
};

// The RAS TA of a Navi 48 (MP0 14.0.3; Navi4x.md 15.8, FirmwarePspSmu.md 8.9): what start() needs to bring it up after the load.
struct RasTaConfig {
  bool enabled = false;               // RAS active on bare metal (ras_supported) with memory ECC: start the TA when the TA file has it
  bool dynamic_boot_config = false;   // firmware capability DYNAMIC_BOOT_CFG_ENABLE: the GECC boot configuration is read (and set)
  bool default_ecc_enabled = false;   // umc_info: ECC on by default
  bool df = false;                    // the DF block is covered as well as UMC
  uint64_t active_umc_mask = 0;       // one bit per UMC instance of the discovery table
  uint8_t vram_type = 0;              // AMDGPU_VRAM_TYPE_* of the board memory
};

// What the RAS TA bring-up did. A failure is not fatal to the load: RAS then runs without the TA (the UMC counters still work).
enum class RasTaState : uint8_t {
  kOff,          // not asked for (RasTaConfig::enabled false)
  kNoImage,      // the TA file has no RAS image (or there is no TA file)
  kLoadFailed,   // LOAD_TA or the TA's init status failed (outcome in `ras_outcome`)
  kRunning,      // loaded; `ras_features` holds the blocks whose features were enabled
};
const char* ras_ta_state_name(RasTaState state);
// The blocks of PspBootReport::ras_features, as AMDGPU_INFO_RAS_ENABLED_* bits (section 17 RAS_ENABLED_FEATURES).
inline constexpr uint32_t kRasFeatureUmc = 1u << 0, kRasFeatureDf = 1u << 8;

struct PspStartConfig {
  IpVersion mp0;                       // 14.0.2, 14.0.3 or 14.0.5
  bool unified_mes = false;
  bool display_hardware = true;        // HDCP and DTM TAs are started only with a display
  bool in_reset = false;               // after a GPU reset
  bool resume = false;                 // resume from suspend (the TMR is kept)
  bool runtime_pm_baco = false;        // resume out of BACO: the PMFW kept running, so the SMU image is not loaded again
  RasTaConfig ras;
  ArrayView<const PspPlanImage> extra; // images of other blocks (VCN, DMCUB)
  // GDDR6 memory training in step 1 of the load (FirmwarePspSmu 8.11). `area_offset`: the training data area (find_training_area);
  // `vram`: CPU access to video memory for the area and the BIST range. Not used unless `enabled` and `vram` is set.
  struct Training {
    bool enabled = false;
    uint64_t area_offset = 0;
    amd_fw::IAmdFwVramAccess* vram = nullptr;
  } training;
};

enum class PspBootError : uint8_t {
  kNone,
  kVersion,      // MP0 is not 14.0.2, 14.0.3 or 14.0.5
  kBadFile,      // a file did not parse (report.file, report.header)
  kPlan,         // report.plan
  kNoMemory,     // the firmware buffer
  kInit,         // AmdFwPsp::init (report.status)
  kLoad,         // AmdFwPspLoader::load (report.status, report.load.failed_step)
  kNotReady,     // suspend before a start
};
const char* psp_boot_error_name(PspBootError error);

struct PspBootReport {
  PspBootError error = PspBootError::kNone;
  Image file = Image::kPspSos;
  amd_fw::HeaderError header = amd_fw::HeaderError::None;
  PspPlanError plan = PspPlanError::kNone;
  amd_fw::PspStatus status = amd_fw::PspStatus::Ok;
  amd_fw::PspLoadReport load;
  RasTaState ras = RasTaState::kOff;
  amd_fw::GeccAction gecc = amd_fw::GeccAction::None;   // what the GECC step changed in the boot configuration
  amd_fw::RasOutcome ras_outcome;                       // the failing RAS TA command (kLoadFailed)
  uint32_t ras_features = 0;                            // kAmdgpuInfoRasEnabled* bits of the blocks whose TA features are on
  // Step 1 (8.11): the operations run (amd_fw::kTrain* bits; 0: no training), where a failed training stopped, and its status.
  uint32_t training_operations = 0;
  amd_fw::TrainingStep training_step = amd_fw::TrainingStep::None;
  amd_fw::PspStatus training_status = amd_fw::PspStatus::Ok;
};

// The TAs the loader starts on a Navi 4x: HDCP and DTM with a display (they need no initialisation of their own, FirmwarePspSmu.md 8.9).
// The RAS TA needs its init flags in the shared buffer before LOAD_TA, so start() brings it up itself after the load (RasTaConfig); RAP
// and secure display are not started (status file).
uint8_t navi4x_psp_tas(bool display_hardware);
amd_fw::PspLoadOptions navi4x_psp_load_options(const PspStartConfig& config);

// Section 17 FW_VERSION: the versions of the parsed PSP files, as the reference reports them (version and feature): a v2 container's
// sOS and TOC descriptors give both words their firmware version; a v1 container (and the 14.0.5 TOC file) the header's microcode
// version and the feature word after the header. Each TA descriptor's firmware version (both words), 0 for a TA the file lacks or
// without a TA file.
struct PspVersions {
  uint32_t sos = 0, sos_feature = 0, toc = 0, toc_feature = 0;
  uint32_t ta[amd_fw::kTaImageCount] = {};
};
[[nodiscard]] PspVersions psp_versions(const amd_fw::PspContainer& container, const amd_fw::TaContainer* ta);

class AmdNavi4xPsp final : public amd_video::AmdVideoPsp, private amd_fw::IPspLoadHooks {
 public:
  AmdNavi4xPsp(AmdNavi4xFwDevice& device, allocators::IAllocator& allocator, driver::ITimeSource& time)
      : device_(device), allocator_(allocator), time_(time), training_cache_(allocator) {}
  ~AmdNavi4xPsp() { stop(); }
  AmdNavi4xPsp(const AmdNavi4xPsp&) = delete;
  AmdNavi4xPsp& operator=(const AmdNavi4xPsp&) = delete;

  // Hardware init or resume (config.resume): parse the files, lay the images out in a GTT buffer, AmdFwPsp::init, then the loader's 7.2
  // steps 1-14. On failure the PSP ring is destroyed and the firmware buffer given back (on resume the TMR is kept for the next try).
  [[nodiscard]] PspBootError start(const PspFiles& files, const PspStartConfig& config, PspBootReport* report);
  // Suspend (FirmwarePspSmu.md 7.2 last paragraph): TAs and ASD unloaded, DESTROY_TMR, the ring stopped. The TMR stays allocated.
  [[nodiscard]] PspBootError suspend(amd_fw::PspStatus* status = nullptr);
  // Everything given back (the TMR too); a running ring is destroyed first.
  void stop();

  bool running() const { return running_; }
  amd_fw::AmdFwPsp* psp() { return psp_ ? psp_.get() : nullptr; }
  const amd_fw::PspLoadReport& last_load() const { return last_load_; }
  // The versions of the files the last start() parsed.
  const PspVersions& versions() const { return versions_; }
  // The RAS TA while running (state kRunning), else nullptr; and the blocks whose TA features the last start() enabled.
  amd_fw::AmdFwRasTa* ras_ta() const { return ras_ta_ && ras_ta_->initialized() ? ras_ta_.get() : nullptr; }
  uint32_t ras_features() const { return running_ ? ras_features_ : 0; }
  // The GDDR6 training data saved by the last training with SAVE (FirmwarePspSmu 8.11), and whether it is valid (a save succeeded and no
  // training failed since). Empty before the first training start().
  ConstByteView training_cache() const { return training_cache_.view(); }
  bool training_cache_valid() const { return cache_valid_; }

  // --- amd_video::AmdVideoPsp (the DPG starts of the video engines, while running()). False when the PSP is not running, the instance
  // has no image type (VCN 0 and 1, JPEG 0), the image is empty, or the PSP refuses the LOAD_IP_FW (last_video_status() says how).
  [[nodiscard]] bool load_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) override;
  [[nodiscard]] bool load_jpeg_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) override;
  // VCN / JPEG 5.3 only (never asked for on a Navi 4x's VCN 5.0.0): always false, nothing sent. FirmwarePspSmu.Enums.md names the
  // command id (0x5D) but no document gives its body, so the unit cannot send it (status file, open gaps).
  [[nodiscard]] bool set_mmhub_eco_security_level() override;
  amd_fw::PspStatus last_video_status() const { return video_status_; }

 private:
  // --- amd_fw::IPspLoadHooks
  [[nodiscard]] amd_fw::PspStatus train_memory() override;
  [[nodiscard]] bool prepare_mp1_for_unload() override;
  [[nodiscard]] bool ta_started(amd_fw::TaImage ta, uint32_t session, const amd_fw::GpuBuffer& shared) override;

  void release_firmware();
  // After a load: GECC policy, init flags, LOAD_TA, the UMC (and DF) features. Records the outcome in `r`.
  void start_ras_ta(const amd_fw::TaContainer* ta, const RasTaConfig& config, PspBootReport& r);
  void stop_ras_ta();

  AmdNavi4xFwDevice& device_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  UniquePointer<amd_fw::AmdFwPsp> psp_;
  UniquePointer<amd_fw::AmdFwPspLoader> loader_;
  UniquePointer<amd_fw::AmdFwRasTa> ras_ta_;   // destroyed before psp_ (its shared buffer is the device's)
  uint32_t ras_features_ = 0;
  // Step 1 (8.11): what start() asked for, the cache of the training data, and what the last training did.
  PspStartConfig::Training training_;
  bool training_resume_ = false;
  ByteBuffer training_cache_;
  bool cache_valid_ = false;
  uint32_t training_ops_ = 0;
  amd_fw::TrainingStep training_step_ = amd_fw::TrainingStep::None;
  amd_fw::PspStatus training_status_ = amd_fw::PspStatus::Ok;
  amd_fw::GpuBuffer firmware_;
  amd_fw::PspLoadReport last_load_;
  amd_fw::PspStatus video_status_ = amd_fw::PspStatus::Ok;
  PspVersions versions_;
  bool running_ = false;
};

}  // namespace hardware::amd_navi4x
