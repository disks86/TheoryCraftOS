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

// The device bring-up of a GC 11 GPU (Navi3x.md 7.1, 18 items 2 to 5) through AmdgpuCore's block sequencer (amd_core::AmdCoreBringUp,
// AmdgpuCore.md 7.3): the objects of every block built from the IP discovery table, the block list in the order of 7.1, and the device-wide
// steps between the blocks (amd_core::IBringUpPlatform).
//
//   COMMON  7.2 (AmdNavi3xCommonBlock over AmdNavi3xNbio, whose indirect pair is configured first).
//   GMC     9.1 to 9.3 (AmdNavi3xGmcBlock over the MMHUB and AmdNavi3xMemory: the GART table and scratch page in the CPU's view of VRAM).
//   IH      14 (AmdNavi3xIhBlock over AmdNavi3xIh: rings in GTT memory, write pointers in the write-back page).
//   PSP     7.1 step 4 (AmdNavi3xPspBlock over FirmwarePspSmu's PSP, through AmdNavi3xFwDevice), with the files of AmdNavi3xFirmwareSet.
//   SMU     7.1 step 5 (AmdNavi3xSmuBlock over AmdNavi3xSmu: the swsmu start of FirmwarePspSmu 7.3, the power-play table, the APU power-up).
//   GC      7.1 step 7 (AmdNavi3xGcBlock: the 7.3 init with the KIQ, the kernel rings mapped and tested, the GFXHUB; its queue memory from
//           AmdNavi3xMemory, its windows from the GMC block, the clear-state buffer in VRAM).
//   SDMA    7.1 step 8 (AmdNavi3xSdmaBlock: the kernel queue of each SDMA 6 instance, 10.7, its doorbells routed, each ring tested).
//   MES     7.1 step 10 (AmdNavi3xMesBlock: the scheduler pipe's queue mapped through the GC block's KIQ, SET_HW_RESOURCES / _1,
//           QUERY_MES_STATUS; 7.5, 10.2).
//
// The platform steps: the MC scratch page is AmdNavi3xMemory's (placed in GMC's software init, checked here); after GMC's hardware init the
// 32 KiB write-back page in GTT (AmdCoreWriteback; the IH rings and later the kernel rings take their slots from it); the three IB pools
// (1 MiB, 128 KiB, 512 KiB of GTT, AmdgpuCore.md 7.3 step 2); the firmware buffer (the PSP block's); the SMU firmware check of step 5 (on
// the discrete chips the PSP must have loaded the PMFW image; the APUs' PMFW is the platform's); the reset magic of late init (the first 64
// bytes of the GART table, 15.4). GC 11 has no compute partitions (restore_partition_mode has nothing to restore), no XGMI hive and no RAS
// in this unit (finish_init has nothing to register).
//
// Before the sequencer runs, 7.2 step 6: on a discrete chip a PSP bootloader that already ran (MP0_SMN_C2PMSG_81 non-zero) means the chip
// needs a full reset first: the mode-1 reset of 15.4 through the SMU (AmdNavi3xSmu::reset, prepared only), with the PCI steps of the
// caller's IResetHost; the GPU is POSTed again through the caller's IAsicPost (AmdgpuCore.md 7.5 rule 4: ATOM ASIC_Init after the PSP
// bootloader is ready, which the reset waits for); then the check is read again. Without a reset host, or when the chip is still dirty
// after the reset, init() fails with kNeedsReset; a reset that fails gives kResetFailed, a POST that cannot be made kPostFailed.
//
// The rest of 7.1 (display, the multimedia engines) is not in the list (status file, H1 / H2): after init() the firmware is loaded, the
// PMFW runs, the memory, interrupt rings and doorbells are up, the GC runs its kernel rings (mapped through the KIQ), SDMA its kernel
// queues, and the MES scheduler runs with its resources set.
//
// Threads: init(), late_init(), suspend(), resume() and fini() run one at a time (device start, stop and power transitions). The memory
// and the IH may then be used from any thread as their headers say.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIhBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMesBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSdmaBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmuBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSocBlocks.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

inline constexpr uint32_t kIbPools = 3;
inline constexpr uint64_t kIbPoolBytes[kIbPools] = {1ull << 20, 128ull << 10, 512ull << 10};   // AmdgpuCore.md 7.3 step 2
inline constexpr uint64_t kWritebackBytes = amd_core::AmdCoreWriteback::kWords * 4ull;         // 32 KiB
inline constexpr uint32_t kResetMagicBytes = 64;

enum class BringUpError : uint8_t {
  kNone,
  kBadConfig,      // no chip, discovery table, CPU view of VRAM, doorbell window or firmware source
  kMissingIp,      // the discovery table lacks a block the list needs (GC, NBIO, MMHUB, OSSSYS, MP0, MP1, SDMA), or its version has no model
  kNbio,           // the NBIO indirect pair could not be named (configure_indirect)
  kNeedsReset,     // 7.2 step 6: the PSP bootloader left the discrete chip dirty (no reset host, or still dirty after the reset)
  kResetFailed,    // 7.2 step 6: the mode-1 reset through the SMU failed (reset_status() and reset_report() say how)
  kResetCheck,     // 7.2 step 6 could not be answered (no MP0 base, or an impossible one)
  kPostFailed,     // 7.2 step 6: after the reset the GPU could not be POSTed (no IAsicPost, no video BIOS, or ASIC_Init failed)
  kFirmware,       // a firmware file is missing or bad (firmware() says which)
  kNoMemory,       // an object or buffer of the bring-up could not be allocated
  kSequencer,      // a block or a platform step failed (sequencer_result() and the block's status() say where)
  kSmuImage,       // the PSP's step ended without the PMFW image on a discrete chip
  kNotInitialized, // late_init / suspend / resume before init
};
const char* bring_up_error_name(BringUpError error);

struct BringUpConfig {
  const ChipInfo* chip = nullptr;
  const amd_core::DiscoveryTable* table = nullptr;
  uint16_t device_id = 0;
  uint8_t pci_revision = 0;
  uint32_t vram_mib = 0;                       // NBIO memsize
  ByteView vram_cpu;                           // the CPU's view of VRAM from offset 0 (the mapped part of BAR 0 or the carve-out)
  uint64_t reserved_bytes = 0;                 // VRAM the firmware still scans out of (9.2 step 4)
  driver::IRegisterSpace* doorbells = nullptr; // BAR 2
  uint64_t doorbell_bus = 0;                   // its bus address (7.2 step 5)
  driver::IFirmwareSource* firmware = nullptr;
  amd_core::FirmwareLoadMethod load = amd_core::FirmwareLoadMethod::kPsp;
  bool aspm = false;                           // 7.2 step 1, discrete chips (when the link supports it)
  bool msi = true;                             // 14.3
  bool s3_resume = false;                      // 7.2 step 6: read C2PMSG_81 twice 100 ms apart
  // 16.5 `amdgpu_user_queue` = 2: one kernel gfx ring and no kernel compute rings (3), and every VMID but 0 given to the MES (9.1).
  bool kernel_queues_disabled = false;
  IResetHost* reset_host = nullptr;            // 7.2 step 6: the PCI steps of a mode-1 reset; null: a dirty chip is refused
  IAsicPost* post = nullptr;                   // 7.2 step 6: the POST after that reset (AmdgpuCore.md 7.5 rule 4); null: refused after it
  uint32_t bios_scratch0_dword = 0;            // AtomBios.md 5.1 (BACO resets); 0: not known
  ConstByteView smc_dpm_info;                  // the VBIOS smc_dpm_info table (the SMU's board table); empty: the PMFW's own
  amd_fw::PcieLevel pcie_cap{0xFF, 0xFF};      // the slot's PCIe limit (FirmwarePspSmu 7.3 step 9); generation 0xFF: unknown
  bool display_driver = true;                  // DALNotPresent otherwise
  uint32_t mes_event_log_bytes = 0;            // the MES event log (7.5 step 2.1); 0: off
};

class AmdNavi3xBringUp final : private amd_core::IBringUpPlatform, private IIhWritebackSource, private IHdpFlush {
 public:
  static constexpr uint32_t kBlocks = 8;   // COMMON, GMC, IH, PSP, SMU, GC, SDMA, MES
  static constexpr uint32_t kPspIndex = 3;
  static constexpr uint32_t kSmuIndex = 4;
  static constexpr uint32_t kGcIndex = 5;
  static constexpr uint32_t kSdmaIndex = 6;
  static constexpr uint32_t kMesIndex = 7;

  // `registers` the register BAR, `mmio` AmdCore's access over it, `bus` switches the function's bus mastering on (14.3); all outlive
  // this object.
  AmdNavi3xBringUp(amd_core::AmdCoreMmio& mmio, driver::IRegisterSpace& registers, IIhBusMaster& bus, driver::ITimeSource& time,
                   allocators::IAllocator& allocator);
  ~AmdNavi3xBringUp() { fini(); }
  AmdNavi3xBringUp(const AmdNavi3xBringUp&) = delete;
  AmdNavi3xBringUp& operator=(const AmdNavi3xBringUp&) = delete;

  // 7.1 steps 1 to 4. False: error() and sequencer_result() say where; everything it did is undone.
  [[nodiscard]] bool init(const BringUpConfig& config);
  // 7.1 step 11 for these blocks: the self-ring aperture, the MMHUB fault interrupts, clock and power gating, the reset magic.
  [[nodiscard]] bool late_init();
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();
  // Teardown of whatever init() reached; safe to call more than once.
  void fini();

  bool initialized() const { return initialized_; }
  bool running() const { return initialized_ && !suspended_; }
  BringUpError error() const { return error_; }
  amd_core::BringUpResult sequencer_result() const { return result_; }
  // Why the 7.2 step 6 check asked for a reset (the C2PMSG_81 value read).
  uint32_t c2pmsg81() const { return c2pmsg81_; }
  // Whether 7.2 step 6 reset the chip, and how the reset went.
  bool reset_before_init() const { return reset_done_; }
  ResetStatus reset_status() const { return reset_status_; }
  const ResetReport& reset_report() const { return reset_report_; }

  const AmdNavi3xFirmwareSet& firmware() const { return firmware_; }
  FirmwareSetError firmware_error() const { return firmware_error_; }
  AmdNavi3xMemory& memory() { return memory_; }
  AmdNavi3xNbio* nbio() { return nbio_.get(); }
  AmdNavi3xCommonBlock* common() { return common_.get(); }
  AmdNavi3xGmcBlock* gmc() { return gmc_.get(); }
  AmdNavi3xHub* mmhub() { return mmhub_.get(); }
  AmdNavi3xIhBlock* ih_block() { return ih_block_.get(); }
  AmdNavi3xIh* ih() { return ih_.get(); }
  AmdNavi3xPspBlock* psp() { return psp_.get(); }
  AmdNavi3xFwDevice* fw_device() { return fw_device_.get(); }
  AmdNavi3xSmu* smu() { return smu_.get(); }
  AmdNavi3xSmuBlock* smu_block() { return smu_block_.get(); }
  AmdNavi3xGcBlock* gc_block() { return gc_block_.get(); }
  AmdNavi3xSdmaBlock* sdma_block() { return sdma_block_.get(); }
  AmdNavi3xMesBlock* mes_block() { return mes_block_.get(); }
  // The configurations the last init() gave the GC and MES blocks (kept after a failed init, for the owner's report).
  const GcBlockConfig& gc_config() const { return gc_config_; }
  const MesBlockConfig& mes_config() const { return mes_config_; }
  amd_core::AmdCoreWriteback* writeback() { return writeback_.get(); }
  const GttBuffer& ib_pool(uint32_t index) const { return ib_pools_[index < kIbPools ? index : 0]; }
  // The reset magic of late init (15.4): recorded, and whether the GART table still holds it (false: VRAM was lost). The recovery of 15.4
  // records a new one through magic() after VRAM was lost.
  bool reset_magic_recorded() const { return magic_.recorded(); }
  bool reset_magic_intact() const;
  amd_core::ResetMagic& magic() { return magic_; }
  // The first bytes of the GART table as the CPU maps it (the magic's source).
  ConstByteView gart_table() const { return memory_.reset_magic(); }
  // AmdCore's block sequencer over the list (the recovery of 15.4 suspends and resumes through it); null before init().
  amd_core::AmdCoreBringUp* sequencer() { return sequencer_.get(); }

 private:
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
  // --- IIhWritebackSource, IHdpFlush
  amd_core::AmdCoreWriteback* ih_writeback() override { return writeback_.get(); }
  [[nodiscard]] bool flush_hdp() override;

  [[nodiscard]] bool fail(BringUpError error) {
    if (error_ == BringUpError::kNone) error_ = error;
    return false;
  }
  [[nodiscard]] bool build(const BringUpConfig& config);
  [[nodiscard]] bool check_reset_before_init();
  [[nodiscard]] Optional<bool> dirty(uint32_t mp0_base);
  void release_ib_pools();
  void release_writeback();
  void destroy();

  amd_core::AmdCoreMmio& mmio_;
  driver::IRegisterSpace& registers_;
  IIhBusMaster& bus_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  BringUpConfig config_;
  AmdNavi3xMemory memory_;
  AmdNavi3xFirmwareSet firmware_;
  FirmwareSetError firmware_error_ = FirmwareSetError::kNone;

  // Built by init() from the discovery table; their configurations are members the blocks keep references to.
  UniquePointer<AmdNavi3xNbio> nbio_;
  UniquePointer<AmdNavi3xHub> mmhub_;
  UniquePointer<GatingBlock> hdp_gating_, mmhub_gating_, athub_gating_;
  UniquePointer<AmdNavi3xIh> ih_;
  UniquePointer<AmdNavi3xCommonBlock> common_;
  UniquePointer<AmdNavi3xGmcBlock> gmc_;
  UniquePointer<AmdNavi3xIhBlock> ih_block_;
  UniquePointer<AmdNavi3xFwDevice> fw_device_;
  UniquePointer<AmdNavi3xPspBlock> psp_;
  UniquePointer<AmdNavi3xSmu> smu_;
  UniquePointer<AmdNavi3xSmuBlock> smu_block_;
  UniquePointer<AmdNavi3xGcBlock> gc_block_;
  UniquePointer<AmdNavi3xSdmaBlock> sdma_block_;
  UniquePointer<AmdNavi3xMesBlock> mes_block_;
  UniquePointer<amd_core::AmdCoreBringUp> sequencer_;
  CommonBlockConfig common_config_;
  GmcBlockConfig gmc_config_;
  IhBlockConfig ih_config_;
  PspBlockConfig psp_config_;
  SmuBlockConfig smu_config_;
  GcBlockConfig gc_config_;
  SdmaBlockConfig sdma_config_;
  MesBlockConfig mes_config_;
  PspImages psp_images_;
  amd_core::IAmdBlock* list_[kBlocks] = {};

  GttBuffer writeback_buffer_;
  UniquePointer<amd_core::AmdCoreWriteback> writeback_;
  GttBuffer ib_pools_[kIbPools];
  amd_core::ResetMagic magic_;
  uint32_t c2pmsg81_ = 0;
  bool reset_done_ = false;
  ResetStatus reset_status_ = ResetStatus::kOk;
  ResetReport reset_report_;
  BringUpError error_ = BringUpError::kNone;
  amd_core::BringUpResult result_;
  bool initialized_ = false;
  bool suspended_ = false;
};

}  // namespace hardware::amd_navi3x
