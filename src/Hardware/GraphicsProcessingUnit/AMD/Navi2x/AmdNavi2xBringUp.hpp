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

// The first blocks of the device bring-up of a GFX10.3 GPU (docs/Hardware/AMD/Navi2x.md 7.1 step 4 and 18 items 2 to 4), driven by
// AmdgpuCore's block sequencer (amd_core::AmdCoreBringUp, AmdgpuCore.md 7.3):
//   COMMON  7.2 / 7.2.1: ASPM (NBIO 2.3, when asked), NBIO init registers, HDP flush remap (or the direct flush on a VF), frame-buffer
//           access (NBIO 7.x), doorbell aperture; late: the doorbell self-ring aperture. After BACO, the NBIO 3.3.0 doorbell clear.
//   GMC     9.1, 9.3: the MC location the firmware programmed, the windows, the kernel's GPU memory (GART table, scratch and dummy pages)
//           in software init; the 9.3 enable order of both hubs and the HDP in hardware init, then the GART TLB flush attached.
//   IH      14.1, 14.2: ring 0 (256 KiB, GTT, addressed through the GART as with PSP loading) with its write-pointer slot in the
//           write-back page, the OSSSYS 5.2 bring-up with the IH doorbell, MSI or the dummy read.
// The device-wide steps between them (IBringUpPlatform): the MC scratch page (part of the GPU memory), the write-back page after the
// GMC's hardware init, the three IB pools (1 MiB, 128 KiB, 512 KiB of GTT, AmdgpuCore.md 7.3 step 2), the reset magic of late init.
// Late init turns on the clock gating of 15.3 per block (MMHUB MGCG/LS, HDP MGCG/LS, ATHUB, IH; none of these blocks has power gating
// of its own on GFX10.3: ATHUB and MMHUB PG are SMU features). Every failure part-way is undone by the sequencer's teardown, so nothing
// stays enabled or allocated.
//
//   PSP     8 (18 item 5): AmdNavi2xPspBlock (its own files, see AmdNavi2xFirmwareBlock.hpp); FirmwarePspSmu 7.2 runs as the
//           sequencer's firmware step (AmdgpuCore.md 7.3 step 5; phase 1 on a virtual function).
//   SMU     8, 15.6 (FirmwarePspSmu.md 7.3): the driver table in software init; the PMFW bring-up (versions, driver table, power-play
//           table, features, DPM levels, thermal range) in hardware init, phase 2. The image itself went in with the PSP's step: the
//           platform's load_smu_firmware only checks that it did on a discrete chip.
// The PSP and the SMU join the list when the caller hands them over (BringUpConfig::firmware); without them the sequencer is told the
// PSP does not load firmware and only the first three blocks run. The graphics-core block (AmdNavi2xGcBlock, BringUpConfig::gc) follows
// the display block and takes its ring slots from this bring-up's write-back page, which
// is attached to it once the GMC's hardware init made the page. The SDMA block (AmdNavi2xSdmaBlock, BringUpConfig::sdma) follows the GC
// block; it reaches the NBIO doorbell range and the SMU's GFXOFF holds through sdma_platform(). Both need the firmware blocks (the PSP
// loads their images). The VCN / JPEG block (AmdNavi2xVcnBlock, BringUpConfig::vcn) follows SDMA; its rings are reached through the
// bus window the GMC's software init places when BringUpConfig::bus_window asks for it. The display block (AmdNavi2xDisplayBlock,
// BringUpConfig::display) sits between the SMU and the graphics core (7.1 step 4); it takes the DMCUB file and the PSP version from the
// PSP block through display_platform(). The sequencer suspends it first and resumes it last (15.7 step 2).
//
// S0ix (15.7): the PSP is neither suspended nor loaded again (it is always-on hardware); the SMU suspends and resumes with the S0ix
// reason, so its plan of 15.10 applies (Van Gogh keeps its features, Yellow Carp and Raphael skip PrepareMp1ForUnload).
//
// Threads: init(), late_init(), suspend(), resume() and fini() run one at a time (device start, stop and power transitions). The
// memory, the hubs' flush and the IH processing may then be used from any thread as their own headers say.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio23.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio72.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xFirmwareBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGcBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdmaBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVcn.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kIhRing0Bytes = 256 * 1024;                     // Navi1x.md 14.1
inline constexpr uint64_t kWritebackBytes = amd_core::AmdCoreWriteback::kWords * 4ull;   // 32 KiB
inline constexpr uint32_t kIbPools = 3;
inline constexpr uint64_t kIbPoolBytes[kIbPools] = {1ull << 20, 128ull << 10, 512ull << 10};   // AmdgpuCore.md 7.3 step 2

// The clock- and power-gating flags of 15.3 for this function: every flag cleared on a Navi 21 virtual function, the table's otherwise.
uint32_t effective_cg_flags(const Navi2xIdentity& id, bool virtual_function);
uint32_t effective_pg_flags(const Navi2xIdentity& id, bool virtual_function);

enum class BringUpError : uint8_t {
  kNone,
  kBadArgument,      // a configuration the sequence cannot use (no identity, no CPU view of VRAM, no doorbell window)
  kNbioUnsupported,  // neither NBIO class covers the reported version
  kNbio,             // the NBIO did not answer, or refused a step
  kAspm,             // the ASPM programming of 7.2 step 1 failed
  kMcLocation,       // 9.1: the FB location registers (all-ones, or a window smaller than VRAM)
  kWindows,          // the MC windows could not be placed
  kGpuMemory,        // the GART table and scratch page did not fit in the CPU view, or out of memory
  kGmc,              // 9.3: a hub step failed (gmc_step() names it)
  kWriteback,        // the write-back page
  kIbPools,
  kIhUnsupported,    // the OSSSYS version is not one of 14.2
  kIhRing,           // ring 0's memory or its write-back slots
  kIh,               // 14.2 refused (ih_status() names it)
  kGartRestore,      // resume: the GART entries could not be written back or flushed
  kSelfRing,         // late init without the doorbell BAR address
  kNotInitialized,   // late_init / suspend / resume before init
  kPsp,              // 8: a firmware file, the PSP's ring or a load step (the PSP block's status() and report() say which)
  kSmuImage,         // the PSP's step ended without the SMU image on a discrete chip on bare metal
  kSmu,              // the SMU's driver table or its bring-up (smu_status() and smu_report() say where)
  kSdma,             // the SDMA block's ring memory, start or ring test (its step() and sdma_status() say which)
  kGc,               // the graphics-core block: a buffer, a 7.3 step, a ring or IB test (its step(), gfx_status() and cp_status() say which)
  kVcn,              // the VCN block: a buffer, a start, a ring or IB test (its step(), engine_status() and ring_status() say which)
  kDisplay,          // the display block: the DMCUB file, a buffer, the engine's start, suspend or resume (its step() and engine_report())
};
const char* bring_up_error_name(BringUpError error);

// The firmware blocks (PSP, SMU). The objects are the caller's and outlive the bring-up; the PSP and the SMU reach the chip through an
// AmdNavi2xFwDevice whose IFwMemory is this bring-up's memory() (both allocate in their software init, which runs after the GMC's).
// Both or neither.
struct FirmwareBlocks {
  IAmdNavi2xPspBlock* psp = nullptr;  // AmdNavi2xPspBlock over the device's AmdNavi2xPsp
  AmdNavi2xSmu* smu = nullptr;
  SmuStartInputs smu_inputs;          // the power-play table (the caller's bytes, kept until fini) and its thermal range
  uint64_t smu_table_bytes = 0;       // the power-play table's size where the back end sizes the driver table at run time
  bool attached() const { return psp != nullptr && smu != nullptr; }
};

struct BringUpConfig {
  uint64_t vram_bytes = 0;            // RCC_CONFIG_MEMSIZE << 20
  ByteView vram_cpu;                  // the CPU view of BAR 0 (VRAM offset 0 onwards; its length is the CPU-visible size)
  uint64_t reserved_low = 0;          // the pre-OS frame buffer kept at the bottom (9.1)
  uint64_t extra_gart_bytes = 0;      // the SMU's private buffer (a multiple of 4 KiB), 0 without one
  uint32_t shader_arrays = 0;         // SE x SA of the chip (discovery GC record), for the UTCL2 harvest of 9.3
  driver::IRegisterSpace* doorbells = nullptr;   // the doorbell BAR (BAR 2), written by the IH ring
  uint64_t doorbell_bar_physical = 0; // its bus address, for the self-ring aperture of late init
  bool virtual_function = false;
  bool msi = true;                    // 14.2: RPTR_REARM and no dummy read with MSI
  bool direct_hdp_flush = false;      // 7.2 step 3: flush through the NBIO register (forced on a VF)
  bool aspm = false;                  // 7.2 step 1 (NBIO 2.3 only; the APUs' link belongs to the SoC)
  bool aspm_removable = false;        // a removable (Thunderbolt) slot: the long L1 inactivity
  bool ltr_on_path = false;           // every bridge above supports LTR
  bool s0ix = false;                  // resume from S0ix (APU): the GFXHUB kept its state (9.3)
  bool after_baco = false;            // resume from BACO: the NBIO 3.3.0 doorbell-interrupt clear of 7.2
  FirmwareBlocks firmware;            // empty: only COMMON, GMC and IH
  AmdNavi2xGcBlock* gc = nullptr;     // after the SMU; built over memory(); its write-back page is attached here; needs `firmware`
  AmdNavi2xSdmaBlock* sdma = nullptr; // after the GC block; built over sdma_platform() and memory(); needs `firmware`
  // The identity AGP aperture of place_bus_window (bus addresses below VRAM reached as themselves in VMID 0): the VCN block's rings are
  // DMA memory given to the engines by bus address. Not on a VF.
  bool bus_window = false;
  AmdNavi2xVcnBlock* vcn = nullptr;   // after SDMA; built over vcn_platform() and memory(); needs `firmware` and `bus_window`
  AmdNavi2xDisplayBlock* display = nullptr;   // after the SMU; built over display_platform() and memory(); needs `firmware`
};

class AmdNavi2xBringUp final : private amd_core::IBringUpPlatform {
 public:
  // `id` from identify_from_discovery(), `pci` the GPU's function; all must outlive this object.
  AmdNavi2xBringUp(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id, amd_core::AmdCorePciFunction& pci,
                   allocators::IAllocator& allocator);
  AmdNavi2xBringUp(const AmdNavi2xBringUp&) = delete;
  AmdNavi2xBringUp& operator=(const AmdNavi2xBringUp&) = delete;
  ~AmdNavi2xBringUp() { fini(); }

  // 7.1 step 4 for COMMON, GMC and IH. False: error() and sequencer_result() say where; everything it did is undone.
  [[nodiscard]] bool init(const BringUpConfig& config);
  // 7.1 step 5 (and AmdgpuCore.md 7.1 step 12): the self-ring aperture, clock gating per 15.3, the reset magic.
  [[nodiscard]] bool late_init();
  // Gating off, then the blocks down from the end of the list (the sequencer's suspend order). `s0ix`: the APU enters S0ix (15.7).
  [[nodiscard]] bool suspend(bool s0ix = false);
  // COMMON, GMC (with the GART written back), IH; gating on again when late init had run. `s0ix` / `after_baco` as in the config.
  [[nodiscard]] bool resume(bool s0ix, bool after_baco);
  // Teardown of whatever init() reached; safe to call more than once.
  void fini();

  bool running() const { return running_; }
  bool initialized() const { return initialized_; }
  // What the last init / late_init / suspend / resume call failed on (kNone when it succeeded).
  BringUpError error() const { return error_; }
  amd_core::BringUpResult sequencer_result() const { return result_; }
  GmcStep gmc_step() const { return gmc_step_; }
  IhStatus ih_status() const { return ih_status_; }
  // Gating requests a block could not carry out (they are reported, not fatal: the clocks stay ungated).
  uint32_t gating_failures() const { return gating_failures_; }
  // The SMU block's last outcome (Ok before it ran); the PSP block keeps its own.
  amd_fw::SmuStatus smu_status() const { return smu_status_; }
  const amd_fw::SwsmuStartReport& smu_report() const { return smu_report_; }
  // Whether the PSP's firmware and the SMU's PMFW bring-up are in place (set by hardware init and resume, cleared by suspend and fini).
  bool psp_loaded() const { return config_.firmware.psp != nullptr && config_.firmware.psp->loaded(); }
  bool smu_started() const { return smu_up_; }
  // GFXOFF holds of the SDMA engines the SMU refused (10.3, Van Gogh).
  uint32_t sdma_refused_gfxoff_votes() const { return sdma_platform_.refused_votes(); }
  uint32_t sdma_gfxoff_holds() const { return sdma_platform_.holds(); }

  AmdNavi2xGpuMemory& memory() { return memory_; }
  AmdNavi2xGmc& gmc() { return gmc_; }
  AmdNavi2xIh& ih() { return ih_; }
  // What the SDMA engines need from the other blocks (10.3): the NBIO doorbell range of an instance (7.2; NBIO 7.x has one range
  // register, for instance 0) and, on Van Gogh, the GFXOFF hold, taken and given back through the SMU's CPU-access holds (15.4).
  ISdmaPlatform& sdma_platform() { return sdma_platform_; }
  // What the VCN block needs (13): the SMU's VCN and JPEG power messages, the PSP block's VCN image and SRAM load, the bus window.
  IVcnPlatform& vcn_platform() { return vcn_platform_; }
  // What the display block needs (12): the PSP block's DMCUB file and the PSP version.
  IDisplayPlatform& display_platform() { return display_platform_; }
  const amd_core::McLayout& windows() const { return windows_; }
  amd_core::AmdCoreWriteback* writeback() { return writeback_ ? writeback_.get() : nullptr; }
  amd_core::AmdCoreIhRing* ih_ring0() { return ring0_ ? ring0_.get() : nullptr; }
  const amd_fw::GpuBuffer& ib_pool(uint32_t index) const { return ib_pools_[index < kIbPools ? index : 0]; }
  // The first 64 bytes of the GART table recorded by late init (AmdgpuCore.md 7.1 step 12, 15.4).
  ConstByteView reset_magic() const { return ConstByteView(magic_, magic_bytes_); }
  // Whether the GART table still holds the recorded magic (false: VRAM was lost).
  bool reset_magic_intact() const;

 private:
  class CommonBlock final : public amd_core::IAmdBlock {
   public:
    explicit CommonBlock(AmdNavi2xBringUp& up) : up_(up) {}
    amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kCommon; }
    [[nodiscard]] bool sw_init() override;
    [[nodiscard]] bool hw_init() override;
    [[nodiscard]] bool late_init() override;
    void set_clock_gating(bool enable) override;
    void set_power_gating(bool enable) override;
    [[nodiscard]] bool suspend() override;
    [[nodiscard]] bool resume() override;
    void hw_fini() override;
    void sw_fini() override { self_ring_ = false; }

   private:
    AmdNavi2xBringUp& up_;
    bool self_ring_ = false;
  };
  class GmcBlock final : public amd_core::IAmdBlock {
   public:
    explicit GmcBlock(AmdNavi2xBringUp& up) : up_(up) {}
    amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kGmc; }
    [[nodiscard]] bool sw_init() override;
    [[nodiscard]] bool hw_init() override;
    [[nodiscard]] bool late_init() override { return true; }   // the reset magic is the platform's step
    void set_clock_gating(bool enable) override;
    void set_power_gating(bool enable) override;
    [[nodiscard]] bool suspend() override;
    [[nodiscard]] bool resume() override;
    void hw_fini() override;
    void sw_fini() override;

   private:
    [[nodiscard]] bool enable(bool s0ix);
    AmdNavi2xBringUp& up_;
  };
  class SmuBlock final : public amd_core::IAmdBlock {
   public:
    explicit SmuBlock(AmdNavi2xBringUp& up) : up_(up) {}
    amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kSmu; }
    [[nodiscard]] bool sw_init() override;
    [[nodiscard]] bool hw_init() override;
    [[nodiscard]] bool late_init() override { return true; }
    // GFXOFF is the graphics core's power gating (its vote reaches the SMU through IGfxoffControl); the SMU block gates nothing itself.
    void set_clock_gating(bool enable) override { (void)enable; }
    void set_power_gating(bool enable) override { (void)enable; }
    [[nodiscard]] bool suspend() override;
    [[nodiscard]] bool resume() override;
    void hw_fini() override;
    void sw_fini() override;

   private:
    AmdNavi2xBringUp& up_;
  };
  class IhBlock final : public amd_core::IAmdBlock {
   public:
    explicit IhBlock(AmdNavi2xBringUp& up) : up_(up) {}
    amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kIh; }
    [[nodiscard]] bool sw_init() override;
    [[nodiscard]] bool hw_init() override;
    [[nodiscard]] bool late_init() override { return true; }   // nothing of the IH happens late
    void set_clock_gating(bool enable) override;
    void set_power_gating(bool enable) override;
    [[nodiscard]] bool suspend() override;
    [[nodiscard]] bool resume() override { return hw_init(); }
    void hw_fini() override;
    void sw_fini() override;

   private:
    AmdNavi2xBringUp& up_;
  };

  class SdmaPlatform final : public ISdmaPlatform {
   public:
    explicit SdmaPlatform(AmdNavi2xBringUp& up) : up_(up) {}
    [[nodiscard]] bool set_sdma_doorbell_range(uint32_t instance, uint32_t slot, uint32_t size) override;
    void set_gfxoff_allowed(bool allow) override;
    uint32_t refused_votes() const {
      kernel::ScopedMutex guard(lock_);
      return refused_votes_;
    }
    uint32_t holds() const {
      kernel::ScopedMutex guard(lock_);
      return holds_;
    }

   private:
    AmdNavi2xBringUp& up_;
    // The engines vote from their submission paths (any thread, each instance under its own lock).
    mutable kernel::Mutex lock_;
    uint32_t refused_votes_ = 0;
    uint32_t holds_ = 0;   // holds the SMU took for the SDMA rings
  };

  class DisplayPlatform final : public IDisplayPlatform {
   public:
    explicit DisplayPlatform(AmdNavi2xBringUp& up) : up_(up) {}
    ConstByteView dmcub_file() const override;
    uint32_t psp_version() const override;

   private:
    AmdNavi2xBringUp& up_;
  };

  class VcnPlatform final : public IVcnPlatform {
   public:
    explicit VcnPlatform(AmdNavi2xBringUp& up) : up_(up) {}
    [[nodiscard]] bool set_vcn_power(uint32_t instance, bool on) override;
    [[nodiscard]] bool set_jpeg_power(bool on) override;
    [[nodiscard]] bool vcn_image(uint32_t* ucode_bytes, uint32_t* ucode_version) const override;
    uint64_t vcn_tmr_address(uint32_t instance) const override;
    [[nodiscard]] bool load_vcn_sram(uint32_t instance, uint64_t address, uint32_t bytes) override;
    uint64_t bus_window_end() const override;

   private:
    AmdNavi2xBringUp& up_;
  };

  static constexpr uint32_t kPspIndex = 3;   // the PSP's place in the block list (after IH)
  static constexpr uint32_t kSlots = 9;      // COMMON, GMC, IH, PSP, SMU, DISPLAY, GC, SDMA, VCN
  static constexpr uint32_t kDisplaySlot = 5, kGcSlot = 6, kSdmaSlot = 7, kVcnSlot = 8;

  // --- IBringUpPlatform
  [[nodiscard]] bool allocate_mc_scratch_page() override;
  [[nodiscard]] bool after_gmc_hw_init() override;
  [[nodiscard]] bool create_ib_pools() override;
  [[nodiscard]] bool allocate_firmware_buffer() override;
  [[nodiscard]] bool load_smu_firmware() override;
  [[nodiscard]] bool finish_init() override;
  [[nodiscard]] bool record_reset_magic() override;
  [[nodiscard]] bool restore_partition_mode() override;
  void undo_gmc_steps() override;

  // The error of a sequencer step that failed in a block which reports its own (the PSP's), after the step.
  void classify_failure();
  [[nodiscard]] bool fail(BringUpError error) {
    if (error_ == BringUpError::kNone) error_ = error;
    return false;
  }
  bool nbio23() const { return nbio23_.supported(); }
  void release_ib_pools();
  void release_writeback();

  amd_core::AmdCoreMmio& mmio_;
  const Navi2xIdentity& id_;
  amd_core::AmdCorePciFunction& pci_;
  allocators::IAllocator& allocator_;
  AmdNavi2xNbio23 nbio23_;
  AmdNavi2xNbio72 nbio72_;
  AmdNavi2xGmc gmc_;
  AmdNavi2xGpuMemory memory_;
  GmcGartTlb gart_tlb_;
  AmdNavi2xIh ih_;
  CommonBlock common_block_{*this};
  GmcBlock gmc_block_{*this};
  IhBlock ih_block_{*this};
  SmuBlock smu_block_{*this};
  SdmaPlatform sdma_platform_{*this};
  VcnPlatform vcn_platform_{*this};
  DisplayPlatform display_platform_{*this};
  // The block list of 1.4 for GFX10.3 as far as it exists, by place; the PSP's, GC's and SDMA's places are filled from the configuration.
  // init() hands the sequencer the filled places in this order (list_), so a block's index there is its place minus the empty ones
  // before it (gc_index_, sdma_index_).
  amd_core::IAmdBlock* slots_[kSlots] = {&common_block_, &gmc_block_, &ih_block_, nullptr, &smu_block_, nullptr, nullptr, nullptr, nullptr};
  amd_core::IAmdBlock* list_[kSlots] = {};
  int32_t gc_index_ = -1;
  int32_t sdma_index_ = -1;
  int32_t vcn_index_ = -1;
  int32_t display_index_ = -1;
  bool bus_window_ = false;   // GMC software init placed the bus window
  UniquePointer<amd_core::AmdCoreBringUp> sequencer_;

  BringUpConfig config_;
  amd_core::McLayout windows_;
  uint32_t cg_flags_ = 0;
  amd_fw::GpuBuffer writeback_buffer_;
  UniquePointer<amd_core::AmdCoreWriteback> writeback_;
  amd_fw::GpuBuffer ring0_buffer_;
  UniquePointer<amd_core::AmdCoreIhRing> ring0_;
  UniquePointer<AmdNavi2xIhPlatform> ih_platform_;
  amd_fw::GpuBuffer ib_pools_[kIbPools];
  uint8_t magic_[64] = {};
  uint32_t magic_bytes_ = 0;
  BringUpError error_ = BringUpError::kNone;
  amd_core::BringUpResult result_;
  GmcStep gmc_step_ = GmcStep::kNone;
  IhStatus ih_status_ = IhStatus::kOk;
  uint32_t gating_failures_ = 0;
  amd_fw::SmuStatus smu_status_ = amd_fw::SmuStatus::Ok;
  amd_fw::SwsmuStartReport smu_report_;
  bool smu_up_ = false;
  bool initialized_ = false;   // init() ran to its end (fini() still has work)
  bool running_ = false;       // initialized and not suspended
  bool late_done_ = false;
};

}  // namespace hardware::amd_navi2x
