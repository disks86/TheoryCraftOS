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

// The engines of an Xe-LP GT (docs/Hardware/Intel/Gen12XeLP.md sections 6.1, 7.3, 10.2, 10.7, 15.4):
//
//  - which engines a part has after fusing, and the forcewake wells of the wave 1 unit that exist for them (6.1: only the domains of
//    engines that exist after fuse decoding are used);
//  - the execlist bring-up of 7.3, steps 1 to 9, on the wave 1 IntelMemExeclistEngine (steps 2 to 7) with this unit's workarounds and
//    whitelist (steps 1 and 8) and the engine's RING_IMR (step 9), with the checklist test of 18 item 2 (RING_MODE reads back);
//  - the stop sequence of 15.4 (preempt dword, STOP_RING, Wa_22011802037's pre-parser stop and MI_FORCE_WAKEUP wait);
//  - the context set-up of 10.2 (initial values, descriptor, the indirect-context batch page) and a check of a register-state page against
//    the layout of 10.2 (generated: IntelXeLpContextState.hpp), so a recorded default image is verified before it is used as a template;
//  - the scheduling parameters of 10.7.
//
// Threading: the functions take no lock of their own; the wave 1 objects they call lock themselves. One engine is brought up, stopped or
// reset by one thread at a time (the GT's bring-up or reset path).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
class IntelMemMcr;
}

namespace hardware::intel_xelp {

// ---------------------------------------------------------------- engines and wells (1.3, 6.1, 7.2)

struct XeLpEngine {
  intel_mem::EngineClass engine_class = intel_mem::EngineClass::Render;
  uint8_t instance = 0;
  uint32_t base = 0;   // MMIO base (4.2)
};
inline constexpr uint32_t kMaxXeLpEngines = 5;   // RCS0 BCS0 VCS0 VCS2 VECS0 (1.3)

// The engines present after fusing, in the order RCS0, BCS0, VCS0, VCS2, VECS0 (the bring-up order). Returns how many were written to
// `out` (at most its size).
uint32_t present_engines(const XeLpIdentity& identity, const XeLpTopology& topology, ArrayView<XeLpEngine> out);
// The same as the wave 1 unit's engine set.
intel_mem::EngineSet engine_set(const XeLpTopology& topology);
// The wave 1 forcewake configuration (6.1). `fused` null: the boxes the platform can have (1.3), for the fuse read itself; otherwise only
// the boxes present after fusing, so no well of a fused-off box is ever requested.
intel_mem::IntelMemForcewake::Config forcewake_config(const XeLpIdentity& identity, const XeLpTopology* fused);
// The wells an engine's registers need (6.1): render for RCS0, GT for BCS0 (its block is in the GT domain), the box's own well for the
// video engines. 0 for an engine the part does not have.
intel_mem::DomainMask engine_domains(const XeLpEngine& engine);

// ---------------------------------------------------------------- bring-up (7.3)

struct XeLpEngineStartReport {
  uint32_t esr = 0;            // RING_ESR read at step 7 (0 on a healthy engine)
  uint32_t ring_mode = 0;      // RING_MODE read back after step 3 (bit 3 must be set)
  uint32_t failed_workaround = 0;   // the entry of the engine list that failed (step 8)
};

// 7.3 for one engine, in execlist mode:
//   1  CMD_CCTL (the first entry of the engine workaround list, 16.2);
//   2-7 HWSTAM, RING_MODE (execlists on), MI_MODE (STOP_RING cleared), HWS_PGA with its posting read, the error registers and the CSB
//      pointers (the wave 1 engine's start(), which uses the 12 entries of Gen12);
//      then RING_MODE is read back: bit 3 must be set (18 item 2), else Invalid (the well did not hold the write);
//   8  the rest of the engine workaround list, applied and verified, and the 12 whitelist slots (16.4);
//   9  RING_IMR of the engine: context switch and error unmasked, the user interrupt only while someone waits (`interrupts`; null: the
//      engine keeps its interrupts masked, for a polling driver).
// `uncached` is the MOCS index of 9.5 (mocs_table().uncached). Invalid with `report->esr` non-zero when ESR did not read 0 after the
// clear (the engine needs a reset, 7.3 step 7). On any failure after step 3 the ring is stopped again (MI_MODE STOP_RING set), so the
// engine is left as it was found: not running.
[[nodiscard]] intel_mem::MemStatus start_engine(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpIdentity& identity,
                                                const XeLpEngine& engine, uint8_t uncached, intel_mem::IntelMemExeclistEngine& execlist,
                                                intel_mem::IntelMemInterrupts* interrupts, XeLpEngineStartReport* report = nullptr);

// 7.3 for one engine under GuC submission (7.1 step 11: "the per-engine execlist steps are replaced by the GuC's"): the host does what
// is not execlist mode and what the GuC's save/restore list (GuCHuC.md 8.4) expects the host to have programmed:
//   1  CMD_CCTL;
//   2  HWSTAM all-ones;
//   5  HWS_PGA = `status_page_ggtt` with its posting read (the GuC restores RING_HWS_PGA after an engine reset, GuCHuC.md 8.4);
//   7  EMR, EIR, the ESR check, EMR = 0xfffffffe;
//   8  the rest of the engine workaround list, applied and verified, and the whitelist;
//   9  RING_IMR with only the user interrupt unmasked while someone waits (14.2: "with GuC submission only the user interrupt").
// Steps 3 (execlist mode), 4 (STOP_RING) and 6 (the CSB pointers) are the GuC's. Invalid with `report->esr` non-zero when ESR did not read
// 0 after the clear. Nothing is started here, so a failure leaves nothing to stop.
[[nodiscard]] intel_mem::MemStatus start_engine_guc(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpIdentity& identity,
                                                    const XeLpEngine& engine, uint8_t uncached, uint64_t status_page_ggtt,
                                                    intel_mem::IntelMemInterrupts* interrupts, XeLpEngineStartReport* report = nullptr);

// ---------------------------------------------------------------- stopping (15.4, Wa_22011802037)

struct XeLpEngineStopReport {
  bool idle = false;           // MI_MODE bit 9 was seen
  bool head_equals_tail = false;   // the idle wait ran out but RING_HEAD == RING_TAIL, so the stop counts as done
  uint32_t pending_wakes = 0;  // MI_FORCE_WAKEUP domains that were in flight (the idle-message register)
};

// The idle-message register of an engine (15.4 step 4): 0x8000 render, 0x8004 VCS0, 0x800c blitter, 0x8010 VECS0, 0x80c0 VCS2. 0 for
// an engine the document lists none for.
uint32_t idle_message_register(const XeLpEngine& engine);

// 15.4 "Stopping an engine", with every well held: the preempt dword of the engine's status page set (`preempt_dword`, a view of status
// page dword 0x32; empty: skipped), MI_MODE STOP_RING and RING_MODE bit 10 masked-set, the idle wait (1 ms spin, then up to 100 ms),
// accepted when head equals tail, then the MI_FORCE_WAKEUP wait (1 us, up to 5 ms for PWRGT_DOMAIN_STATUS, 1 us). Timeout when the
// engine neither went idle nor has head == tail, or a forced wake-up did not complete; the engine stays stopped either way.
[[nodiscard]] intel_mem::MemStatus stop_engine(intel_mem::IntelMemUncore& uncore, const XeLpEngine& engine, ArrayView<uint32_t> preempt_dword,
                                               XeLpEngineStopReport* report = nullptr);

// ---------------------------------------------------------------- contexts (10.2)

struct XeLpContextParams {
  XeLpEngine engine;
  uint64_t image_ggtt = 0;         // GGTT address of the context object (page aligned, below 4 GiB)
  uint64_t ring_ggtt = 0;
  uint32_t ring_size = 0;          // 4 KiB to 2 MiB in 4 KiB steps
  uint64_t pml4 = 0;               // physical address of the PPGTT's top level (PDP0)
  uint64_t per_context_batch = 0;  // 0: none
  bool force_per_context_batch = false;   // BB_PER_CTX_PTR bit 2
  uint32_t indirect_context_bytes = 0;    // the indirect-context batch (10.6) in the page after the image; 0: none
};

// The wave 1 set-up of 10.2 for Xe-LP: i915 image conventions, four-level tables, R_PWR_CLK_STATE 0 (no slice restriction: 7.2 says the
// slice is the only power-gating unit), the indirect-context batch in its page of the context object. BadArgument for a ring outside the
// document's sizes or an indirect batch that is not whole 64-byte lines or longer than its page.
[[nodiscard]] intel_mem::MemStatus context_setup(const XeLpIdentity& identity, const XeLpContextParams& params, intel_mem::ContextSetup* out);

// 10.2 initial values that set_up / the wave 1 image builder writes, as the document gives them (for the check below and the tests).
inline constexpr uint32_t kContextControlInitial = 0x00090008;        // masked-set bit 3, masked-clear bit 0
inline constexpr uint32_t kContextControlFirstImage = 0x00090009;     // and restore inhibit, before a default image exists
inline constexpr uint32_t kIndirectContextOffsetValue = 0x0d << 6;

enum class XeLpImageCheck : uint8_t {
  Ok,
  Header,     // an MI_LOAD_REGISTER_IMM header differs from 10.2
  Offset,     // a register offset slot does not hold base + the listed offset
  Padding,    // a listed MI_NOOP is not 0
  End,        // the MI_BATCH_BUFFER_END slot holds something else
  Short,      // the view is shorter than the layout
};
struct XeLpImageCheckResult {
  XeLpImageCheck result = XeLpImageCheck::Ok;
  uint32_t dword = 0;   // the first dword that differs
  uint32_t found = 0;
  uint32_t expected = 0;
};

// Checks a register-state page (the page after the status page, as dwords) against 10.2: every listed header, offset (base + offset, as
// the image is self-describing), padding and end dword. `recorded`: a default image the hardware has saved, whose end dword may hold
// MI_BATCH_BUFFER_END with any value of bit 0 (the default image has 0x05000001, 10.2); otherwise the end dword must be exactly that.
XeLpImageCheckResult check_register_state(const XeLpEngine& engine, ArrayView<const uint32_t> state, bool recorded);

// The context descriptor of 10.2 through the wave 1 encoder: valid, four-level 48-bit addressing, privileged, the image address, a
// software ID below 0x7ff, the engine class and instance; priority only on the render engine (0 low, 1 normal, 2 high). BadArgument for
// an ID of 0x7ff or above, a priority above 2 or a priority other than normal on another engine.
[[nodiscard]] intel_mem::MemStatus context_descriptor(const XeLpIdentity& identity, const XeLpEngine& engine, uint64_t image_ggtt, uint32_t software_id,
                                                      uint8_t priority, bool force_restore, uint64_t* descriptor);

// ---------------------------------------------------------------- submission (10.3, 10.4)

// Submission and the 12-entry context status buffer are the wave 1 IntelMemExeclistEngine's (built with the engine's status page; Gen12
// entry format, the 10 us re-read of an all-ones entry). The MMIO copy of CSB entry i on Xe-LP (5.2): base + 0x370 + 8 i for entries 0
// to 5, base + 0x3c0 + 8 (i - 6) for 6 to 11 (CONTEXT_STATUS_PTR sits between them at 0x3a0). The wave 1 engine reads 0x3c0 + 8 i for
// every entry: integration request R3 of the status file. 0 for an index of 12 or more.
constexpr uint32_t csb_mmio_offset(uint32_t index) { return index < 6 ? 0x370u + 8 * index : index < 12 ? 0x3c0u + 8 * (index - 6) : 0u; }
inline constexpr uint32_t kCsbEntries = 12;
inline constexpr uint32_t kCsbStatusPageDword = 0x10, kCsbWritePointerDword = 0x2f;
// kPreemptDword and kSequenceDword (the global status page's preempt flag and sequence) are IntelXeLpCommands.hpp's.
inline constexpr uint32_t kCsbIdleId = 0x7ff;

// ---------------------------------------------------------------- scheduling (10.7)

struct XeLpSchedulingParameters {
  uint32_t heartbeat_ms = 2500;
  uint32_t preempt_timeout_ms = 640;   // 7500 on the render engine (no mid-thread preemption of compute kernels on Gen12)
  uint32_t stop_timeout_ms = 100;
  uint32_t timeslice_ms = 1;
  uint32_t semaphore_spin_us = 8;      // busy-wait before sleeping on a semaphore
};
XeLpSchedulingParameters scheduling_parameters(intel_mem::EngineClass engine_class);

}  // namespace hardware::intel_xelp
