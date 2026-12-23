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

// Unload, suspend and resume of GSP-RM (docs/Hardware/Nvidia/GspRm.md sections 15.1 to 15.3, 8.5.3, 16; GspRm.Features.md 8.5):
//
//   - the UNLOADING_GUEST_DRIVER message, the libos "processor suspended" wait on GSP MAILBOX0 and, on Hopper and Blackwell, the wait for
//     the RISC-V core to halt;
//   - the booter teardown of Turing to Ada in its three modes (driver unload, suspend, GC6 entry): GSP reset, FWSEC-SB, booter_unload
//     with the mode's mailbox arguments, and the WPR2 check of the mode (down, or still up for GC6);
//   - nv_gsp_unload(): the whole of 15.1, best effort (every step runs even after an earlier one failed, so that WPR2 comes down);
//   - NvGspSuspendResume: the suspend/resume buffer with its radix-3 table, GspFwSRMeta of both revisions, FBSR as 535.113.01 does it (the
//     host lists the regions, under a temporary client) and as 570.144 does it (scheduling stopped, raw compression off, the compression
//     backing store sized, the host's objects saved by the family unit, RM's internal client), the unload with newLevel 3 and the booter
//     teardown with the S/R address; then the resume: the GB20x BAR firewall in PCI configuration space, the GFW boot, the flush page, the
//     RM arguments rewritten for resume over the kept queues, booter_load with the S/R address or the FSP COT message with the S/R
//     descriptor, GSP-RM started, INIT_DONE (the CPU sequencer's CORE_RESUME on the way), the 570.144 restore, and the buffers freed.
//
// The host's own video memory (instance memory, the BAR1 and BAR2 page tables) belongs to the family unit: it lends it through
// INvGspPreservedMemory. Every reply is untrusted; every step reports which one failed.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLibos.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPrepare.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspVm.hpp"

namespace hardware::nv_gsp {

// --- constants (15.1 to 15.3)

inline constexpr uint32_t kLibosProcessorSuspended = 0x80000000u;    // GSP MAILBOX0 after the unload (bit 31)
inline constexpr uint64_t kUnloadSuspendedTimeoutUs = 5'000'000;      // 15.1 step 3: 2 s nouveau, 5 s nova (the longer)
inline constexpr uint64_t kSuspendSuspendedTimeoutUs = 2'000'000;     // 15.2 step 5
inline constexpr uint64_t kRiscvHaltTimeoutUs = 5'000'000;            // 15.1 step 5
inline constexpr uint64_t kPowerPollUs = 1'000;
inline constexpr uint64_t kSuspendDelayUs = 200'000;                  // 15.2 step 4 (nouveau's empirical delay, quirk table 16)
inline constexpr uint32_t kPowerLevelSuspend = 3;                     // newLevel / oldLevel of S3 and hibernate
inline constexpr uint64_t kSrMetaMagic = 0x8a3bb9e6c6c39d93ull;
inline constexpr uint64_t kSrMetaRevision = 2;
inline constexpr uint64_t kSrMetaBytes = 256;
inline constexpr uint64_t kBooterUnloadArgument = 0x000000ff000000ffull;   // MAILBOX0 = MAILBOX1 = 0xff (driver unload)
inline constexpr uint64_t kBooterGc6Argument = 0xdeaddeaddeaddeadull;      // MAILBOX0 = MAILBOX1 = 0xdeaddead (GC6 entry)
inline constexpr uint32_t kFbsrSysmemHandle = 0xcaf00003;                  // the FBSR buffer's list object (15.2)
inline constexpr uint32_t kFbsrRegionHandleBase = 0xcaf00004;              // + region index (535.113.01)
inline constexpr uint32_t kFbsrClientIndex = 0xcaf0;                       // the temporary client of the 535.113.01 FBSR (the unit's choice)
inline constexpr uint32_t kMaxFbsrRegions = 1024;
// GB20x BAR firewall (15.3 step 2): NV_EP_PCFG_GPU_VSEC_DEBUG_SEC_2 in PCI configuration space.
inline constexpr uint32_t kPcfgVsecDebugSec2 = 0x2b8;
inline constexpr uint32_t kBarFirewallEngage = 1u << 24;
inline constexpr uint64_t kBarFirewallPollUs = 100;
inline constexpr uint64_t kBarFirewallTimeoutUs = 2'000'000;   // "at least 500 ms"; FSP lifts it about 800 ms after reset

// --- results

enum class NvGspPowerStatus : uint8_t {
  Ok,
  Rpc,             // an RPC or RM call failed (`rpc`, `rm_status`)
  NotSuspended,    // GSP MAILBOX0 never read 0x80000000 (`code` = the last value)
  NotHalted,       // the GSP RISC-V core did not halt (FMC chips)
  Boot,            // a falcon step failed (`boot`: the GSP reset, FWSEC-SB, booter_unload or booter_load, the RISC-V start)
  Wpr2StillSet,    // WPR2 is up after the unload or suspend teardown (`code` = NV_PFB_PRI_MMU_WPR2_ADDR_HI)
  Wpr2Lost,        // WPR2 went down on GC6 entry, where it must survive
  Fsp,             // the FSP resume failed (`fsp`)
  InitDone,        // the resume did not reach GSP_INIT_DONE (`init`)
  Firewall,        // GB20x: the device did not answer in PCI configuration space, or the BAR firewall stayed engaged (`code`)
  Prepare,         // the GFW boot wait or the flush page failed (`prepare`)
  Objects,         // the family unit could not list, save or restore its preserved memory
  BadArgument,     // an input the step cannot use (a missing image, a malformed WPR metadata, a resume without a suspend)
  OutOfMemory,
  TooLarge,        // a buffer RM cannot be given (more pages than one memory list holds, an S/R buffer above 1 GiB)
  DeviceDead,      // a register read all-ones
};
[[nodiscard]] const char* nv_gsp_power_status_name(NvGspPowerStatus status);

enum class NvGspPowerStep : uint8_t {
  None,
  FreeObjects,        // 15.1 step 1
  UnloadMessage,      // UNLOADING_GUEST_DRIVER
  ProcessorSuspended, // the MAILBOX0 wait
  GspReset,
  FwsecSb,
  BooterUnload,
  Wpr2,               // the WPR2 check after the teardown
  RiscvHalt,          // FMC chips
  SrBuffer,           // 15.2 step 1
  SrMeta,             // step 2
  Scheduling,         // 570.144 FBSR step 1, resume step 4
  RawCompression,     // 570.144 FBSR step 2, resume step 4
  CompbitStore,       // 570.144 FBSR step 3
  SaveObjects,        // 570.144 FBSR step 4
  FbsrBuffer,         // the FBSR system-memory buffer and its list object
  FbsrInit,           // NV2080_CTRL_CMD_INTERNAL_FBSR_INIT
  FbsrRegions,        // 535.113.01: the regions and SEND_REGION_INFO
  BarFirewall,        // 15.3 step 2, GB20x
  GfwBoot,
  FlushPage,
  RmArguments,
  BooterLoad,
  FspResume,
  StartRm,
  InitDone,
  RestoreObjects,     // 570.144 resume step 4
};
[[nodiscard]] const char* nv_gsp_power_step_name(NvGspPowerStep step);

struct NvGspPowerResult {
  NvGspPowerStatus status = NvGspPowerStatus::Ok;
  NvGspPowerStep step = NvGspPowerStep::None;   // the (first) step that failed
  NvGspRpcStatus rpc = NvGspRpcStatus::Ok;
  uint32_t rm_status = 0;
  uint32_t code = 0;
  NvGspBootResult boot;
  NvGspFspResult fsp;
  NvGspPostInitResult init;
  NvGspPrepareStatus prepare = NvGspPrepareStatus::Ok;
  bool booter_skipped = false;   // booter_unload was not run because WPR2 was already down (15.2)
  bool ok() const { return status == NvGspPowerStatus::Ok; }
};

// --- the unload message and the waits (15.1 steps 2, 3, 5)

struct NvGspUnloadMessage {
  bool pm_transition = false;   // bInPMTransition: 1 for suspend and GC6
  bool gc6_entering = false;    // bGc6Entering
  uint32_t new_level = 0;       // 0 driver unload, 3 suspend
};
// UNLOADING_GUEST_DRIVER (47) with rpc_unloading_guest_driver_v1F_07, waiting for the reply.
[[nodiscard]] NvGspRpcStatus nv_gsp_send_unloading_guest_driver(NvGspRpc& rpc, const NvGspUnloadMessage& message,
                                                                uint64_t timeout_us = NvGspRpc::kReplyTimeoutUs);
// Polls GSP MAILBOX0 until it reads 0x80000000. Ok, NotSuspended (code = last value) or DeviceDead.
[[nodiscard]] NvGspPowerResult nv_gsp_wait_processor_suspended(NvGspFalcon& gsp, driver::ITimeSource& time, uint64_t timeout_us);
// FMC chips: polls until GSP HWCFG2 is readable (not 0xbadf41xx), then until RISCV_CPUCTL bit 4 (halted). Ok, NotHalted or DeviceDead.
[[nodiscard]] NvGspPowerResult nv_gsp_wait_riscv_halt(NvGspFalcon& gsp, driver::ITimeSource& time, uint64_t timeout_us = kRiscvHaltTimeoutUs);

// --- the booter teardown (15.1 step 4, 15.2 step 6, GspRm.Features.md 8.5)

enum class NvGspTeardownMode : uint8_t {
  Unload,    // mailboxes 0xff / 0xff after FWSEC-SB; WPR2 must be down
  Suspend,   // mailboxes = the S/R metadata address after FWSEC-SB; WPR2 must be down
  Gc6,       // mailboxes 0xdeaddead, no GSP reset and no FWSEC-SB; WPR2 must still be up
};

struct NvGspTeardownInputs {
  const NvGspChip* chip = nullptr;
  NvGspFwsecInputs fwsec;                     // FWSEC-SB (Unload, Suspend)
  const NvGspHsImage* booter_unload = nullptr;
  uint64_t sr_meta_address = 0;               // Suspend
};
// Turing to Ada. Unload and Suspend: reset the GSP falcon and run FWSEC-SB; then, unless WPR2 is already down (booter_skipped), run
// booter_unload with the mode's mailboxes (SEC2 mailbox0 must read 0 after it) even if FWSEC-SB failed; then check WPR2. The first failure
// is reported, every step runs.
[[nodiscard]] NvGspPowerResult nv_gsp_booter_teardown(const NvGspTeardownInputs& inputs, NvGspTeardownMode mode, NvGspFalcon& gsp, NvGspFalcon& sec2,
                                                      driver::IRegisterSpace& bar0, allocators::IAllocator& allocator);

// --- 15.1 the whole unload

struct NvGspPowerContext {
  const NvGspChip* chip = nullptr;
  NvGspRpc* rpc = nullptr;
  NvGspFalcon* gsp = nullptr;
  NvGspFalcon* sec2 = nullptr;                // booter chips
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  NvGspFwsecInputs fwsec;                     // booter chips (FWSEC-SB)
  const NvGspHsImage* booter_unload = nullptr;
  const NvGspHsImage* booter_load = nullptr;  // booter chips, for the resume
  bool valid() const;
};

// 15.1: destroys `clients` from the last to the first (each frees its objects newest first, then itself), sends UNLOADING_GUEST_DRIVER
// (bInPMTransition 0, newLevel 0), waits for "processor suspended", then runs the booter teardown (Turing to Ada) or waits for the RISC-V
// halt (Hopper, Blackwell). Every step runs even when an earlier one failed, because only the last ones take WPR2 down; the first failure
// is reported.
[[nodiscard]] NvGspPowerResult nv_gsp_unload(const NvGspPowerContext& context, ArrayView<NvGspRmClient* const> clients);

// --- 8.5.3: the region offsets FMC chips report

// 570.144 static info (`fwWprLayoutOffset`): the non-WPR heap and FRTS offsets the FMC chose.
struct NvGspFwWprLayout {
  uint64_t non_wpr_heap_offset = 0, frts_offset = 0;
};
// Reads them from a GET_GSP_STATIC_INFO reply of 570.144. False for 535.113.01 (no such field) or a short reply.
[[nodiscard]] bool nv_gsp_parse_fw_wpr_layout(NvGspVersion version, ConstByteView static_info_reply, NvGspFwWprLayout* out);
// Copies them into the host's GspFwWprMeta (as NVIDIA's driver does right after the static info), so the S/R size works on FMC chips.
void nv_gsp_record_fw_wpr_layout(const NvGspFwWprLayout& layout, ByteView wpr_meta);

// --- 15.2 steps 1 and 2

// The S/R buffer size from the host's GspFwWprMeta: gspFwWprEnd - gspFwWprStart (535.113.01) or (frtsOffset + frtsSize) - (nonWprHeapOffset
// + nonWprHeapSize) (570.144). False when the metadata is not GspFwWprMeta, the difference is not positive or the sum wraps.
[[nodiscard]] bool nv_gsp_sr_buffer_size(NvGspVersion version, ConstByteView wpr_meta, uint64_t* bytes);
// Fills the 256 bytes of GspFwSRMeta: magic, revision 2, the level-0 address and size of the S/R buffer; 570.144 also `flags` = the WPR
// metadata's flags byte. Everything else 0.
void nv_gsp_fill_sr_meta(NvGspVersion version, uint64_t radix3_address, uint64_t bytes, uint8_t wpr_flags, ByteView out);

// --- the family unit's video memory

struct NvGspVramRegion {
  uint64_t offset = 0, bytes = 0;   // 4 KiB aligned
};

class INvGspPreservedMemory {
 public:
  // 535.113.01 (15.2 FBSR step 1): appends the host's VRAM RM must preserve: every instance-memory object marked "preserve" and every boot
  // object (the BAR2 page tables and the other objects created before BAR2 was up). The unit appends the non-WPR heap itself.
  virtual bool list_preserved_regions(List<NvGspVramRegion>& out) = 0;
  // 570.144 (FBSR step 4): copies every preserved instance-memory object and every boot object to system memory, then stops using BAR2.
  virtual bool save_objects() = 0;
  // 570.144 (resume step 4): the boot objects back through the BAR0 window (PRAMIN), BAR2 enabled again and its VMM flushed, the other
  // preserved objects (the BAR1 page tables among them) back through BAR2, the BAR1 VMM flushed. Also called when a suspend fails after
  // save_objects(), before the unload message, to return to the running state.
  virtual bool restore_objects() = 0;

 protected:
  ~INvGspPreservedMemory() = default;
};

// What the suspend needs besides the context.
struct NvGspSuspendInputs {
  NvGspVersion version = NvGspVersion::R535;
  ConstByteView wpr_meta;                       // the host's GspFwWprMeta (with the FMC offsets recorded on FMC chips)
  NvGspStaticInfo const* static_info = nullptr; // RM's internal client, device and subdevice
  uint64_t rm_reserved = 0;                     // 9.4 (NvGspVramLayout::rm_reserved)
  bool raw_mode_comptag = false;                // 570.144: bUseRawModeComptaglineAllocation of the memory-system static config (7.5)
  uint64_t delay_us = kSuspendDelayUs;          // 15.2 step 4
};

// What the resume needs besides the context.
struct NvGspResumeInputs {
  NvGspLibos* libos = nullptr;                  // kept from the first boot
  NvGspQueueGeometry queues;                    // the kept queues (NvGspQueue::geometry)
  NvGspFlushPage* flush_page = nullptr;         // registered again
  NvGspEventRouter* router = nullptr;           // the RPC engine's event sink (INIT_DONE, the sequencer)
  NvGspSequencerContext sequencer;              // CORE_RESUME: the falcons, the kept libos page and appVersion
  uint32_t app_version = 0;
  // GB20x: the device's PCI configuration space (15.3 step 2); unused elsewhere.
  driver::IRegisterSpace* pci_config = nullptr;
  // FMC chips: the kept boot parameters and the FMC image the COT message names again.
  NvGspFspBoot* fsp_boot = nullptr;
  const NvGspFmcImage* fmc = nullptr;
  uint64_t init_timeout_us = kInitDoneTimeoutUs;
};

// The memory of one suspend, from the suspend to the end of the resume.
class NvGspSuspendResume {
 public:
  explicit NvGspSuspendResume(allocators::IAllocator& allocator) : sr_(allocator), radix3_(allocator), fbsr_(allocator), allocator_(allocator) {}
  NvGspSuspendResume(const NvGspSuspendResume&) = delete;
  NvGspSuspendResume& operator=(const NvGspSuspendResume&) = delete;

  // 15.2 in order. On a failure before the unload message, every change made to RM (scheduling, raw compression, list objects) is undone,
  // the family unit's objects are restored (570.144) and the memory is released: the GPU keeps running. On a later failure the memory is
  // kept (a resume or a GPU reset follows) and the result names the step.
  [[nodiscard]] NvGspPowerResult suspend(const NvGspPowerContext& context, const NvGspSuspendInputs& inputs, INvGspPreservedMemory& preserved);
  // 15.3 in order, then 15.3 step 5 (the memory released). BadArgument when there was no suspend.
  [[nodiscard]] NvGspPowerResult resume(const NvGspPowerContext& context, const NvGspResumeInputs& inputs, INvGspPreservedMemory& preserved);
  void release();

  bool suspended() const { return suspended_; }
  uint64_t sr_meta_address() const { return meta_.bus(); }
  ConstByteView sr_meta() const { return meta_.view().first(kSrMetaBytes); }
  uint64_t sr_bytes() const { return sr_.size(); }
  uint64_t sr_radix3_address() const { return radix3_.level0_address(); }
  uint64_t fbsr_bytes() const { return fbsr_.size(); }
  const NvGspPagedMemory& fbsr() const { return fbsr_; }

 private:
  NvGspPowerResult prepare_sr(const NvGspPowerContext& context, const NvGspSuspendInputs& inputs);
  NvGspPowerResult fbsr_535(const NvGspPowerContext& context, const NvGspSuspendInputs& inputs, INvGspPreservedMemory& preserved);
  NvGspPowerResult fbsr_570(const NvGspPowerContext& context, const NvGspSuspendInputs& inputs, INvGspPreservedMemory& preserved);
  NvGspPowerResult describe_fbsr(NvGspRpc& rpc, uint32_t client, uint32_t device, uint64_t bytes);
  void undo_570(const NvGspPowerContext& context, INvGspPreservedMemory& preserved);

  NvGspPagedMemory sr_;
  NvGspRadix3 radix3_;
  driver::DmaBuffer meta_;
  NvGspPagedMemory fbsr_;
  allocators::IAllocator& allocator_;
  NvGspVersion version_ = NvGspVersion::R535;
  NvGspInternal internal_;
  uint32_t internal_device_ = 0;
  bool scheduling_stopped_ = false;
  bool raw_mode_off_ = false;
  bool objects_saved_ = false;
  bool suspended_ = false;
};

// --- 15.3 step 2, GB20x

// Polls PCI configuration space until the vendor ID reads something other than all-ones, then until NV_EP_PCFG_GPU_VSEC_DEBUG_SEC_2 bit 24
// (BAR_FIREWALL_ENGAGE) reads 0, every 100 us. Ok or Firewall (code = the last register value).
[[nodiscard]] NvGspPowerResult nv_gsp_wait_bar_firewall(driver::IRegisterSpace& pci_config, driver::ITimeSource& time,
                                                        uint64_t timeout_us = kBarFirewallTimeoutUs);

// --- 15.2 GC6/GCOFF readiness

struct NvGspGcxReadiness {
  bool gc6 = false, gcoff = false;
};
// NV2080_CTRL_CMD_INTERNAL_GCX_ENTRY_PREREQUISITE (570.144) on the internal subdevice. NotInVersion with 535.113.01.
[[nodiscard]] NvGspRmResult nv_gsp_gcx_entry_prerequisite(NvGspRpc& rpc, NvGspInternal internal, NvGspGcxReadiness* out);

}  // namespace hardware::nv_gsp
