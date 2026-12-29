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

// The steps of docs/Hardware/Intel/Gen12XeLP.md 7.1, 15.4 and 15.5 on the hardware: the implementation of IXeLpGtSteps (IntelXeLpGt.hpp)
// on the unit's parts and the wave 1 objects under them.
//
//   step 2   XeLpPcode::wait_dg1_init (6.4), probe_memory (4.1)
//   step 3   IntelMemForcewake reset, IntelMemUncore start, every well held; after the fuses the forcewake object is built again with the
//            fused part's wells only (6.1: only domains of engines that exist after fuse decoding are used)
//   step 4   read_topology (7.2); then the objects that depend on it: steering (IntelMemMcr), TLB, interrupts, RC6
//   step 5   engines_running(), RC6 off, interrupts off, reset_full (15.4)
//   step 7   probe_memory (integrated parts), a scratch page, IntelMemGgtt over the GTT half of BAR 0 (9.1)
//   step 8   IntelMemPat::program (9.2)
//   step 9-10 apply_gt_workarounds (6.3, 16.1), program_mocs and verify_mocs (9.5)
//   step 11  the microcontrollers of section 8 through IntelXeLpUc (IntelXeLpUc.hpp): nothing on Tiger Lake and Rocket Lake; on Alder
//            Lake S the GuC for the HuC's authentication (execlists stay; a GuC that cannot be loaded leaves the GT without the HuC);
//            on DG1, Alder Lake P / N and Raptor Lake U/P GuC submission, where GuCHuC.md 7.1 step 6.5 records the default images of
//            step 14 inside the load: one context per class run through the GuC (run_once), checked against 10.2, kept and copied
//            into the ADS. A missing GuC file defers the bring-up there (NotReady).
//   step 12  start_engine (7.3) for every engine with its status page in the GGTT and the wave 1 IntelMemExeclistEngine; under GuC
//            submission start_engine_guc (the host's part of 7.3, the GuC does the execlist steps)
//   step 13  IntelXeLpInterrupts::enable (14.2)
//   step 14  per engine class: a context with restore inhibit (10.2), the context workarounds (16.3) in its ring, submitted through the
//            execlist engine, waited for on the CSB (10.4), the saved register state checked against 10.2 and kept as the default image;
//            under GuC submission the images of step 11 are the default images
//   step 15  enable_rc6 (15.2; RC_CONTROL bit 18 only when the GuC controls RC6), IntelXeLpRps (15.3) unless the GuC's SLPC runs
//
// While the GT runs, run_kernel_batch() runs a batch of the kernel's own (13.3: PXP's termination batch on a video decode context) on the
// first engine of a class: a context made from the class's default image on the kernel's address space, a ring that starts the batch as a
// privileged batch, submitted and waited for as step 14 does.
//
// Memory: every object the GPU reads or writes here (scratch page, status pages, default contexts, rings, the kernel's page tables) is
// system memory from IAllocator::allocate_device(), bound into the GGTT. Nothing is placed in DG1 local memory, so there is nothing to save
// before S3 (save_local_memory).
//
// Threading: IntelXeLpGt calls the steps under its own mutex, one at a time. The accessors for the interrupt path (interrupts()) and the
// default images are valid while the GT runs.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpUc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xelp {

// The 32-bit words of a DMA buffer (status pages, context images, rings are read and written as dwords).
ArrayView<uint32_t> dma_dwords(const driver::DmaBuffer& buffer);

// One block of system memory the GPU reaches through the GGTT: allocated, given a GGTT range and bound; release() undoes both.
class IntelXeLpGpuBuffer {
 public:
  IntelXeLpGpuBuffer() = default;
  ~IntelXeLpGpuBuffer() { release(); }
  IntelXeLpGpuBuffer(const IntelXeLpGpuBuffer&) = delete;
  IntelXeLpGpuBuffer& operator=(const IntelXeLpGpuBuffer&) = delete;

  // `bytes` rounded up to pages. OutOfMemory, or the GGTT's status (NoSpace, ...); nothing is kept on failure.
  [[nodiscard]] intel_mem::MemStatus allocate(allocators::IAllocator& allocator, intel_mem::IntelMemGgtt& ggtt, uint64_t bytes);
  void release();
  bool valid() const { return ggtt_ != nullptr; }
  uint64_t ggtt() const { return address_; }
  ArrayView<uint32_t> dwords() const { return dma_dwords(memory_); }
  const driver::DmaBuffer& memory() const { return memory_; }

 private:
  driver::DmaBuffer memory_;
  intel_mem::IntelMemGgtt* ggtt_ = nullptr;
  uint64_t address_ = 0;
};

// What the instance hands over: the windows and services of one Xe-LP PCI function.
struct XeLpGtHardwareConfig {
  XeLpIdentity identity;
  driver::IRegisterSpace* registers = nullptr;   // the register half of BAR 0 (4.1)
  driver::IRegisterSpace* gtt = nullptr;         // the GGTT half of BAR 0 (entry i at 8 i)
  driver::IRegisterSpace* config = nullptr;      // the PCI configuration space (GMCH control, BDSM)
  uint64_t bar2_bytes = 0;                       // the length of BAR 2 (aperture or DG1 local memory)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::IFirmwareSource* firmware = nullptr;   // the GuC and HuC files (section 8); null: none (a GuC-submission part defers)
  bool execlists_only = false;                   // run without GuC and HuC whatever section 8 says (i915's enable_guc=0)
  intel_uc::IUcGgtt* uc_ggtt = nullptr;          // GGTT memory for the GuC; null: the unit's own over the GGTT (IntelXeLpUcGgtt)
};

// The index of an engine class's default image: render, blitter, video decode, video enhancement. kXeLpClasses for any other class.
inline constexpr uint32_t kXeLpClasses = 4;
uint32_t xelp_class_index(intel_mem::EngineClass engine_class);

// The default-context recording of step 14 for one class, for the status and the tests.
struct XeLpDefaultContextReport {
  bool recorded = false;
  intel_mem::MemStatus status = intel_mem::MemStatus::Ok;
  XeLpImageCheckResult check;     // the check of 10.2 on the saved register state
  uint64_t waited_us = 0;         // from the submission to the completion event
};

class IntelXeLpGtHardware final : public IXeLpGtSteps, private IXeLpUcHost {
 public:
  // How long step 14 waits for one default context to switch out: the engine class's preemption timeout of 10.7 (a context that has not
  // left the engine by then is treated as hung, as 10.7 treats any context). The document gives no limit of its own (status file).
  static uint64_t default_context_timeout_us(intel_mem::EngineClass engine_class);
  static constexpr uint64_t kPollUs = 100;
  static constexpr uint32_t kDefaultRingBytes = 4096;
  // run_kernel_batch(): the largest batch it takes, and the software context ID of its contexts (above the four of step 14).
  static constexpr uint32_t kKernelBatchMaxDwords = 16 * 1024;
  static constexpr uint32_t kKernelBatchTag = 0x20;

  explicit IntelXeLpGtHardware(const XeLpGtHardwareConfig& config);
  ~IntelXeLpGtHardware() { teardown(); }
  IntelXeLpGtHardware(const IntelXeLpGtHardware&) = delete;
  IntelXeLpGtHardware& operator=(const IntelXeLpGtHardware&) = delete;

  // Builds the forcewake, uncore and PCODE objects (no register access). BadArgument for a missing window or service, OutOfMemory.
  [[nodiscard]] intel_mem::MemStatus prepare();

  // IXeLpGtSteps
  bool dg1() const override { return features_.local_memory; }
  [[nodiscard]] intel_mem::MemStatus wait_pcode() override;
  [[nodiscard]] intel_mem::MemStatus probe_local_memory() override;
  [[nodiscard]] intel_mem::MemStatus forcewake_hold() override;
  void forcewake_release() override;
  [[nodiscard]] intel_mem::MemStatus read_fuses() override;
  bool engines_running() override;
  [[nodiscard]] intel_mem::MemStatus disable_rc6() override;
  [[nodiscard]] intel_mem::MemStatus disable_interrupts() override;
  [[nodiscard]] intel_mem::MemStatus enable_interrupts() override;
  [[nodiscard]] intel_mem::MemStatus full_reset(bool after_hang) override;
  [[nodiscard]] intel_mem::MemStatus sanitize() override;
  [[nodiscard]] intel_mem::MemStatus setup_ggtt(bool restore) override;
  [[nodiscard]] intel_mem::MemStatus program_pat() override;
  [[nodiscard]] intel_mem::MemStatus apply_gt_workarounds() override;
  [[nodiscard]] intel_mem::MemStatus program_mocs() override;
  [[nodiscard]] intel_mem::MemStatus restore_address_spaces() override;
  [[nodiscard]] intel_mem::MemStatus load_firmware(bool resume) override;
  void unload_firmware() override;
  bool firmware_in_use() const override;
  [[nodiscard]] intel_mem::MemStatus suspend_firmware() override;
  [[nodiscard]] intel_mem::MemStatus resume_firmware() override;
  [[nodiscard]] intel_mem::MemStatus start_engines() override;
  void stop_engines() override;
  [[nodiscard]] intel_mem::MemStatus record_default_contexts() override;
  [[nodiscard]] intel_mem::MemStatus enable_rc6() override;
  [[nodiscard]] intel_mem::MemStatus enable_rps() override;
  [[nodiscard]] intel_mem::MemStatus disable_rps() override;
  bool wait_idle(uint64_t timeout_us) override;
  void wedge() override;
  [[nodiscard]] intel_mem::MemStatus save_local_memory() override;
  // BadArgument for an empty batch, one above kKernelBatchMaxDwords, a zero timeout or a class without default image; NotReady when no
  // engine of the class runs, its default image is missing or the GT is wedged; Timeout when it did not finish within `timeout_us` (the
  // engine is stopped and reset_wanted() set); Invalid when it was switched out without completing; OutOfMemory or the GGTT's status.
  [[nodiscard]] intel_mem::MemStatus run_kernel_batch(intel_mem::EngineClass engine_class, ArrayView<const uint32_t> batch,
                                                      uint64_t timeout_us) override;

  // What the steps found and built.
  const XeLpIdentity& identity() const { return identity_; }
  const XeLpFeatures& features() const { return features_; }
  const XeLpTopology& topology() const { return topology_; }
  const XeLpMemory& memory() const { return memory_; }
  bool memory_probed() const { return memory_probed_; }
  bool pcode_retried() const { return pcode_retried_; }
  bool held() const { return held_; }
  uint32_t engine_count() const { return engine_count_; }
  const XeLpEngine& engine(uint32_t i) const { return engines_[i].engine; }
  bool engine_started(uint32_t i) const { return i < engine_count_ && engines_[i].started; }
  intel_mem::IntelMemExeclistEngine* execlist(uint32_t i) const { return i < engine_count_ ? engines_[i].execlist.get() : nullptr; }
  uint64_t status_page_ggtt(uint32_t i) const { return i < engine_count_ ? engines_[i].status_page.ggtt() : 0; }
  const XeLpEngineStartReport& start_report() const { return start_report_; }
  const XeLpResetReport& reset_report() const { return reset_report_; }
  const XeLpDefaultContextReport& default_context_report(uint32_t class_index) const { return default_reports_[class_index]; }
  // The default image of a class (everything after the status page, as the hardware saved it); empty when not recorded.
  ConstByteView default_image(intel_mem::EngineClass engine_class) const;
  intel_mem::IntelMemUncore* uncore() const { return uncore_.get(); }
  intel_mem::IntelMemForcewake* forcewake() const { return forcewake_.get(); }
  intel_mem::IntelMemGgtt* ggtt() const { return ggtt_.get(); }
  IntelXeLpInterrupts* interrupts() const { return interrupts_.get(); }
  IntelXeLpRps* rps() const { return rps_.get(); }
  XeLpPpgtt* kernel_address_space() const { return kernel_vm_.get(); }
  bool wedged() const { return wedged_; }
  // Section 8 as this GT runs it (None when execlists_only), the GuC object while one is loaded, and whether the GuC submits.
  GucPolicy guc_policy() const { return policy_; }
  IntelXeLpUc* uc() const { return uc_.get(); }
  // What the last load of step 11 ended in (Off: none tried). A HuC-only part keeps running when it is Missing or Failed.
  XeLpUcState uc_load_state() const { return uc_load_state_; }
  bool guc_submission() const;
  // The GuC's SLPC runs the frequency (15.3): the host's RPS was not started.
  bool rps_by_slpc() const { return rps_by_slpc_; }
  // The GuC asked for a GT reset (a crash, a fatal error, a broken channel, a context that would not finish), or a kernel batch hung:
  // recover() is due.
  bool reset_wanted() const { return __atomic_load_n(&reset_wanted_, __ATOMIC_ACQUIRE) != 0; }

 private:
  // IXeLpUcHost
  bool uc_record_golden(IntelXeLpUc& uc, intel_uc::UcAds& ads) override;
  bool uc_reset_gt() override;
  void uc_reset_wanted() override { __atomic_store_n(&reset_wanted_, 1u, __ATOMIC_RELEASE); }

  struct EngineState {
    XeLpEngine engine;
    IntelXeLpGpuBuffer status_page;
    UniquePointer<intel_mem::IntelMemExeclistEngine> execlist;
    bool started = false;
  };
  [[nodiscard]] intel_mem::MemStatus build_uncore(const XeLpTopology* fused);
  [[nodiscard]] intel_mem::MemStatus build_fused_parts();
  [[nodiscard]] intel_mem::MemStatus prepare_engine(EngineState& state);
  // `guc` null: through the engine's execlist port (step 14); otherwise through GuC submission on logical instance `logical`.
  [[nodiscard]] intel_mem::MemStatus record_default_context(EngineState& state, XeLpDefaultContextReport* report, IntelXeLpUc* guc,
                                                            uint8_t logical);
  [[nodiscard]] intel_mem::MemStatus submit_and_wait(EngineState& state, const IntelXeLpGpuBuffer& image, const IntelXeLpGpuBuffer& ring,
                                                     intel_mem::IntelMemLogicalContext& context, intel_mem::IntelMemCommandWriter& writer,
                                                     uint32_t tag, uint64_t timeout_us, IntelXeLpUc* guc, uint8_t logical, uint64_t* waited_us);
  [[nodiscard]] intel_mem::MemStatus keep_default_image(EngineState& state, const IntelXeLpGpuBuffer& image, intel_mem::IntelMemLogicalContext& context,
                                                        XeLpDefaultContextReport* report);
  [[nodiscard]] intel_mem::MemStatus ensure_kernel_vm();
  void drop_uc();
  [[nodiscard]] intel_mem::MemStatus first_load();
  ArrayView<uint32_t> preempt_dword(EngineState& state) const;
  void drop_fused_parts();
  void teardown();
  bool engine_idle(EngineState& state);

  XeLpIdentity identity_;
  XeLpFeatures features_;
  intel_mem::IntelMemDevice device_;
  XeLpGtHardwareConfig config_;
  XeLpTopology topology_;
  XeLpMemory memory_;
  bool memory_probed_ = false;
  bool pcode_retried_ = false;
  bool held_ = false;
  bool wedged_ = false;
  bool fused_ = false;
  XeLpMocsTable mocs_;

  UniquePointer<intel_mem::IntelMemForcewake> forcewake_;
  UniquePointer<intel_mem::IntelMemUncore> uncore_;
  UniquePointer<intel_mem::IntelMemPcode> pcode_;
  UniquePointer<intel_mem::IntelMemMcr> mcr_;
  UniquePointer<intel_mem::IntelMemTlb> tlb_;
  UniquePointer<IntelXeLpInterrupts> interrupts_;
  UniquePointer<intel_mem::IntelMemRc6> rc6_;
  UniquePointer<IntelXeLpRps> rps_;
  UniquePointer<intel_mem::IntelMemGgtt> ggtt_;
  driver::DmaBuffer scratch_;
  UniquePointer<XeLpPpgtt> kernel_vm_;
  EngineState engines_[kMaxXeLpEngines];
  uint32_t engine_count_ = 0;
  UniquePointer<intel_mem::IntelMemGoldenContext> golden_[kXeLpClasses];
  XeLpDefaultContextReport default_reports_[kXeLpClasses];
  XeLpEngineStartReport start_report_;
  XeLpResetReport reset_report_;
  GucPolicy policy_ = GucPolicy::None;
  UniquePointer<IntelXeLpUcGgtt> uc_ggtt_;
  UniquePointer<IntelXeLpUcForcewake> uc_forcewake_;
  UniquePointer<IntelXeLpUc> uc_;
  bool gt_reset_since_load_ = false;
  bool rps_by_slpc_ = false;
  bool rc6_guc_ = false;
  bool guc_suspended_ = false;
  XeLpUcState uc_load_state_ = XeLpUcState::Off;
  uint32_t reset_wanted_ = 0;
};

}  // namespace hardware::intel_xelp
