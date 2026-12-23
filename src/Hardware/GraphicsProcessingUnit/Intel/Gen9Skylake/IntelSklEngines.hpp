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

// The engines of a Gen9 GT in execlist mode (docs/Hardware/Intel/Gen9Skylake.md 7.2 and 7.3):
//
//  - IntelSklEngine: one engine's start sequence of 7.2 through the memory-and-submission unit's execlist engine (HWSTAM, execlist
//    enable, STOP_RING cleared, the status page with its posting read, the error registers with the ESR check, the context status
//    pointers at entry 5 and their software copy in status-page dword 0x1F), then this unit's engine workarounds (16.3, read back)
//    and the twelve whitelist slots (16.4, read back). The same sequence runs after an engine or GT reset and on resume.
//  - gen9_context_setup(): the ContextSetup a Gen9 context image is built from through IntelMemLogicalContext (7.3): the ring slots, the
//    PML4 in PDP0, the render engine's R_PWR_CLK_STATE from the topology (15.4) and the indirect-context batch at offset 0x26 (10.4).
//    The image is 22 pages for the render engine and 2 for the others, plus one guard page.
//
// Threading: an IntelSklEngine is started by the GT's bring-up thread; afterwards its execlist engine has its own lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

// Section 7.2 values, as the start sequence writes them (engine relative).
inline constexpr uint32_t kHwstam = 0x98, kRingMode = 0x29C, kMiMode = 0x9C, kHwsPga = 0x80;
inline constexpr uint32_t kEmr = 0xB4, kEir = 0xB0, kEsr = 0xB8, kContextStatusPtr = 0x3A0;
inline constexpr uint32_t kRingModeExeclist = 0x80008000u;   // masked set of bit 15
inline constexpr uint32_t kMiModeRestart = 0x01000000u;      // masked clear of STOP_RING (bit 8)
inline constexpr uint32_t kEmrInstructionErrorOnly = 0xFFFFFFFEu;
inline constexpr uint32_t kCsbPointerReset = 0xFFFF0000u | (5u << 8) | 5u;
inline constexpr uint32_t kCsbWritePointerDword = 0x1F;

enum class EngineStartStep : uint8_t { None, Execlists, ErrorStatus, Workarounds, Whitelist };
const char* engine_start_step_name(EngineStartStep step);

class IntelSklEngine {
 public:
  // `status_page` is the CPU's view of the engine's global status page (1024 dwords) and `status_page_ggtt` its GGTT address.
  IntelSklEngine(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, Engine engine, ArrayView<uint32_t> status_page,
                 uint64_t status_page_ggtt);
  IntelSklEngine(const IntelSklEngine&) = delete;
  IntelSklEngine& operator=(const IntelSklEngine&) = delete;

  // Section 7.2. Unsupported for an engine the GT size does not have (nothing written). Invalid with failed_step() ErrorStatus when ESR does not read zero after the error registers were cleared, Workarounds or
  // Whitelist when a value did not stick; the execlist engine's status otherwise (BadArgument for a bad status page, NoWake, Dead).
  [[nodiscard]] intel_mem::MemStatus start();

  Engine engine() const { return engine_; }
  const EngineInfo& info() const { return engine_info(engine_); }
  intel_mem::IntelMemExeclistEngine& execlists() { return execlists_; }
  const IntelSklWaList& workarounds() const { return workarounds_; }
  const IntelSklWhitelist& whitelist() const { return whitelist_; }
  EngineStartStep failed_step() const { return failed_step_; }
  uint32_t last_esr() const { return last_esr_; }
  uint32_t bad_register() const { return bad_register_; }
  bool started() const { return started_; }

 private:
  intel_mem::MemStatus fail(EngineStartStep step, intel_mem::MemStatus status);

  intel_mem::IntelMemUncore& uncore_;
  IntelSklIdentity identity_;
  Engine engine_;
  intel_mem::IntelMemExeclistEngine execlists_;
  IntelSklWaList workarounds_;
  IntelSklWhitelist whitelist_;
  bool whitelist_ok_ = false;
  EngineStartStep failed_step_ = EngineStartStep::None;
  uint32_t last_esr_ = 0;
  uint32_t bad_register_ = 0;
  bool started_ = false;
};

// 7.3: what one context is made of.
struct IntelSklContextConfig {
  Engine engine = Engine::Rcs0;
  uint64_t image_ggtt = 0;              // the context object (page 0: per-process status page; page 1: register state)
  uint64_t ring_ggtt = 0;
  uint32_t ring_size = 0;               // 4 KiB to 2 MiB, a multiple of 4 KiB
  uint64_t pml4 = 0;                    // physical address of the PML4 page (4-level PPGTT)
  uint64_t indirect_batch_ggtt = 0;     // render: the shared indirect-context batch page (IntelSklContextBatches); 0: none
  uint32_t indirect_batch_bytes = 0;    // its size, a multiple of 64
};
inline constexpr uint32_t kContextGuardPages = 1;
// Pages to allocate for a context of this engine: the image (22 render, 2 others) and the guard page.
uint32_t context_pages(const IntelSklIdentity& identity, Engine engine);
// The setup for IntelMemLogicalContext. BadArgument for an indirect batch on another engine than the render engine, or one whose slot
// value cannot be encoded (unaligned, above 4 GiB, or over 63 cache lines).
[[nodiscard]] intel_mem::MemStatus gen9_context_setup(const IntelSklIdentity& identity, const IntelSklTopology& topology,
                                                      const IntelSklContextConfig& config, intel_mem::ContextSetup* out);

}  // namespace hardware::intel_skl
