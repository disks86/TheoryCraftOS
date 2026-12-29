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

// Recording the default context image of an engine class (docs/Hardware/Intel/XeHPG.md 10.2):
//
//  1. a kernel context with restore inhibit (IntelMemLogicalContext::create, setup from context_setup);
//  2. the batch built here: one MI_LOAD_REGISTER_IMM for every masked or full-value register of the context workaround list (7.2), and
//     for each read-modify-write register the steered copy into CS_GPR0, the clear and set masks into GPR1 / GPR2, MI_MATH
//     (GPR0 & ~GPR1) | GPR2 and the copy back; then GPR0-2 (and the steering register) zeroed;
//  3. on the render class (every version of this family, Wa_14019789679) the 3D state headers of Workarounds.md section 3 with zero
//     bodies in the same batch;
//  4. the first context's ring runs that batch (emit_recording_ring); a second context of the same engine runs an empty ring
//     (emit_idle_ring) so that the first one is switched out and saved;
//  5. the saved image is the template of every later context (IntelMemGoldenContext::capture, IntelMemLogicalContext::create_from_golden).
//
// XeHpgDefaultContextRecorder keeps the order of those steps; the submission itself (and waiting for the switch-out) is the caller's,
// through the execlist port or the GuC.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkarounds.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xehpg {

// Engine-relative registers the batch uses (XeHPG.Registers.md).
inline constexpr uint32_t kCsGpr0 = 0x600, kCsGpr1 = 0x608, kCsGpr2 = 0x610, kCsMmioGroupInstanceSelect = 0xcc;

// MI_MATH ALU instructions (XeHPG.Structures.md MI_MATH_ALU_INSTRUCTION): opcode 31:20, operand 1 19:10, operand 2 9:0.
constexpr uint32_t alu(uint32_t opcode, uint32_t operand1, uint32_t operand2) { return (opcode << 20) | (operand1 << 10) | operand2; }
inline constexpr uint32_t kAluLoad = 0x080, kAluLoadInv = 0x480, kAluAnd = 0x102, kAluOr = 0x103, kAluStore = 0x180;
inline constexpr uint32_t kAluSrcA = 0x20, kAluSrcB = 0x21, kAluAccu = 0x31;
inline constexpr uint32_t kMiMathHeader = 0x0d000000;   // MI_MATH, DWord Length = instructions - 1

// Whether the render-class default image of this device gets the 3D state headers (Wa_14019789679: 12.55, 12.70 to 20.04).
bool needs_default_state_headers(const XeHpgIdentity& identity, const XeHpgEngine& engine);

// Steps 2 and 3 into `page`, ended with MI_BATCH_BUFFER_END (padded to an even count). `context_list` is the engine class's context
// workaround list (build_context_workarounds, plus add_engine_context_defaults); `topology` gives the steering targets of replicated
// registers on the engine's GT. NoSpace when it does not fit (nothing usable is left in `page` then); BadArgument for an invalid identity;
// Invalid when a replicated register has no live instance to steer to.
[[nodiscard]] XeHpgStatus build_default_context_batch(const XeHpgIdentity& identity, const XeHpgTopology& topology, const XeHpgEngine& engine,
                                                      const WaRegisterList& context_list, ArrayView<uint32_t> page, uint32_t* bytes);
// The dwords build_default_context_batch writes for the list (MI_BATCH_BUFFER_END and the padding included).
uint32_t default_context_batch_dwords(const XeHpgIdentity& identity, const XeHpgTopology& topology, const XeHpgEngine& engine,
                                      const WaRegisterList& context_list);

// The first context's ring (step 4): MI_BATCH_BUFFER_START of the batch from the GGTT (a privileged batch), padded to an even count.
// BadArgument for a batch address that is not dword aligned or not below 4 GiB.
[[nodiscard]] XeHpgStatus emit_recording_ring(uint64_t batch_ggtt, intel_mem::IntelMemCommandWriter& w);
inline constexpr uint32_t kRecordingRingDwords = 4;

class XeHpgDefaultContextRecorder {
 public:
  enum class Stage : uint8_t { Idle, Prepared, Submitted, Captured };

  explicit XeHpgDefaultContextRecorder(allocators::IAllocator& allocator) : golden_(allocator) {}

  // Steps 1 to 3: the recording context's image (fresh, restore inhibit), its ring with the batch, and the batch. `image`, `ring` and
  // `batch` are the CPU's views of the GGTT ranges named in `params` (ring at params.ring_ggtt, the batch at `batch_ggtt`).
  [[nodiscard]] XeHpgStatus prepare(const XeHpgIdentity& identity, const XeHpgTopology& topology, const XeHpgEngine& engine,
                                    const WaRegisterList& context_list, const XeHpgContextParams& params, ArrayView<uint32_t> image,
                                    ArrayView<uint32_t> ring, uint64_t batch_ggtt, ArrayView<uint32_t> batch);
  // The descriptor and tail to submit for the recording context (step 4, first half). NotReady before prepare().
  [[nodiscard]] XeHpgStatus recording_submission(uint32_t software_id, uint64_t* descriptor, uint32_t* tail);
  // Step 5, once the hardware switched the recording context out (the caller submitted the idle context and saw the switch): the
  // template is copied. NotReady before recording_submission(); OutOfMemory.
  [[nodiscard]] XeHpgStatus capture();
  // The same into a template the caller keeps (the device's per-class images outlive the recorder).
  [[nodiscard]] XeHpgStatus capture(intel_mem::IntelMemGoldenContext& into);
  // Forgets the recording context (its image is a view of memory the caller is about to give back). The stage stays.
  void release_context() { context_.reset(); }
  Stage stage() const { return stage_; }
  const intel_mem::IntelMemGoldenContext& golden() const { return golden_; }
  const intel_mem::IntelMemLogicalContext* context() const { return context_.has_value() ? &context_.value() : nullptr; }

 private:
  intel_mem::IntelMemGoldenContext golden_;
  Optional<intel_mem::IntelMemLogicalContext> context_;
  XeHpgIdentity identity_;
  uint64_t image_ggtt_ = 0;
  uint32_t tail_ = 0;
  Stage stage_ = Stage::Idle;
};

// The idle context's descriptor (10.3: "a kernel context whose ring holds two MI_NOOPs, with software context ID 0"). BadArgument for an
// invalid identity or an image address that is not page aligned below 4 GiB.
[[nodiscard]] XeHpgStatus idle_context_descriptor(const XeHpgIdentity& identity, uint64_t image_ggtt, uint64_t* out);

// How long the recording may take on the GPU before the bring-up gives up (each of the two submissions of step 4).
inline constexpr uint64_t kRecordingTimeoutUs = 1000000;

// Step 4 and 5 through the direct execlist port (10.3, one context at a time): the recording context submitted and waited for until it
// switched out complete, then the idle context (`idle_descriptor`, its tail already in its image) submitted and waited for until the
// engine is idle again, then the template captured into `golden`. `port` has its CSB reset (reset_csb) and no submission outstanding.
// Timeout when a switch does not come within kRecordingTimeoutUs; Invalid when a context left the engine without completing (preempted
// or faulted: nothing is captured); the port's error otherwise. The recorder must be Prepared.
[[nodiscard]] XeHpgStatus run_default_context_recording(XeHpgDefaultContextRecorder& recorder, intel_mem::IntelMemExeclistEngine& port,
                                                        uint32_t software_id, uint64_t idle_descriptor, driver::ITimeSource& time,
                                                        intel_mem::IntelMemGoldenContext& golden);

}  // namespace hardware::intel_xehpg
