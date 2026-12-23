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
// A context of an Xe2/Xe3 engine (docs/Hardware/Intel/Xe2Xe3.md 10.2 to 10.5): where its parts lie in its buffer, the
// MI_LOAD_REGISTER_IMM skeleton of its register image, the values written when it is created (from scratch or from the class's
// golden image), the indirect ring state page of Xe3P, the context descriptor, the first ring content, the sequence-number buffer
// and the workaround batch run after every restore.
//
// The functions fill memory the caller owns (the context buffer as views of its parts) and allocate nothing. GGTT addresses are 32
// bits: the GGTT ends below 4 GiB (9.2). A view that is too small, an address that is not aligned as its slot needs, or a ring size
// the ring control register cannot hold makes a function return false and leave the memory unspecified (the caller frees it).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

// --- 10.2 layout

inline constexpr uint32_t kContextPageBytes = 4096;
inline constexpr uint32_t kRingDefaultBytes = 16 * 1024;
inline constexpr uint32_t kRingMinBytes = 4096;           // RING_CTL holds (size - 4096)
inline constexpr uint32_t kRingMaxBytes = 2u << 20;       // the tail field (bits 20:3) reaches 2 MiB
// Driver-defined bytes of the per-process status page.
inline constexpr uint32_t kPphwspFlushScratch = 0xD0;     // dummy post-sync target of the invalidating PIPE_CONTROL
inline constexpr uint32_t kPphwspJobTimestamp = 512;
inline constexpr uint32_t kPphwspEngineId = 1024;
inline constexpr uint32_t kPphwspParallelScratch = 2048;
// The per-context sequence-number buffer (its own 4 KiB).
inline constexpr uint32_t kSeqnoBufferBytes = 4096;
inline constexpr uint32_t kSeqnoCompleted = 0;
inline constexpr uint32_t kSeqnoStarted = 8;

// Pages of the register image (after the status page): render 3 (7 from 35.10), compute 2 (5 from 35.10), every other class 1.
uint32_t context_image_pages(EngineClass engine_class, uint16_t graphics_version);

// Whether a GT's contexts use the indirect ring state page (10.5): graphics IP with the feature (35.10, 35.11) on the primary GT,
// unless workaround 14025515070 applies there and the GuC submission interface is older than 1.26.
bool indirect_ring_state_usable(const Xe2Identity& identity, Gt gt, bool wa_14025515070, uint32_t guc_submission_major,
                                uint32_t guc_submission_minor);

struct Xe2ContextLayout {
  uint32_t ring_bytes = 0;            // the ring starts the buffer
  uint32_t pphwsp_offset = 0;
  uint32_t image_offset = 0;
  uint32_t image_bytes = 0;
  bool has_indirect_ring = false;
  uint32_t indirect_ring_offset = 0;
  bool has_indirect_context = false;
  uint32_t indirect_context_offset = 0;
  uint32_t wa_batch_offset = 0;       // the last page
  uint32_t total_bytes = 0;
};
// The layout of 10.2 for a class. False when `ring_bytes` is not a power of two from kRingMinBytes to kRingMaxBytes.
[[nodiscard]] bool context_layout(EngineClass engine_class, uint16_t graphics_version, uint32_t ring_bytes, bool indirect_ring_state,
                                  bool indirect_context, Xe2ContextLayout* out);

// --- 10.3 image

// The skeleton of 10.3 for `id`'s class, into a zeroed image (whole image dwords, after the status page): the MI_NOOPs, the
// MI_LOAD_REGISTER_IMM headers (force posted where 10.3 says so, always engine-relative) with each slot's register as the engine's
// base plus the offset, then MI_BATCH_BUFFER_END with bit 0. With `memory_interrupts` the interrupt loads of 10.3 are added too
// (`msix`: three report registers, CS_INT_VEC among them; without, two). False when the image is smaller than the class's pages.
[[nodiscard]] bool write_image_skeleton(ArrayView<uint32_t> image, EngineId id, uint16_t graphics_version, bool memory_interrupts,
                                        bool msix);
// 10.5: the indirect ring state page skeleton (one page of dwords).
[[nodiscard]] bool write_indirect_ring_skeleton(ArrayView<uint32_t> page, EngineId id);

struct Xe2ContextSetup {
  uint32_t ggtt_address = 0;          // the buffer's GGTT address (4 KiB aligned): the ring starts it
  Xe2ContextLayout layout;
  uint32_t ring_tail = 0;             // the ring's current tail (head = tail)
  bool has_vm = false;
  uint64_t root_table_entry = 0;      // the VM's root table as a table entry (9.3)
  bool asid_valid = false;            // page faults supported
  uint32_t asid = 0;
  bool access_counters = false;
  uint32_t access_counter_threshold = 0;
  bool run_alone = false;
  bool protected_content = false;     // PXP
  bool thread_group_preemption = false;   // mid-thread preemption fused off (7.2 step 9): render and compute
  bool memory_interrupts = false;     // the report pointers of 14.6
  uint32_t interrupt_enable_ggtt = 0;
  uint32_t interrupt_status_ggtt = 0;
  uint32_t interrupt_source_ggtt = 0;
  bool msix = false;
  uint16_t msix_vector = 0;
  uint32_t indirect_context_dwords = 0;   // the indirect context batch's length when it exists (a multiple of 16)
};

// The values of 10.3 written at creation into `image` (built by write_image_skeleton, or a copy of the class's golden image when
// `from_golden`) and, with indirect ring state, into `indirect_ring` (the page built by write_indirect_ring_skeleton). A golden
// image already has its engine state, so restore inhibit is cleared rather than set (10.4 step 4).
[[nodiscard]] bool write_context_values(ArrayView<uint32_t> image, ArrayView<uint32_t> indirect_ring, EngineId id,
                                        uint16_t graphics_version, const Xe2Identity& identity, const Xe2ContextSetup& setup,
                                        bool from_golden);

// 10.3: the RING_CTL value of a ring: (size - 4096) | valid.
constexpr uint32_t ring_ctl_value(uint32_t ring_bytes) { return (ring_bytes - kRingMinBytes) | 1u; }

// 10.3: the context descriptor for the GuC: bit 0 valid, bits 4:3 = 3 (64-bit legacy page tables), bit 8 when the context has its own
// VM, bits 10:9 the priority of a multi-queue context (0 low, 1 normal, 2 high). False for an address that is not 4 KiB aligned or a
// priority above 2.
[[nodiscard]] bool context_descriptor(uint32_t ggtt_address, bool has_vm, bool multi_queue, uint8_t priority, uint64_t* out);

// 10.3: the first ring content: MI_ARB_ON_OFF enable, then, with the "disable state cache performance fix" property, the
// MI_LOAD_REGISTER_IMM of COMMON_SLICE_CHICKEN3 (0x7304) = enable bit 13.
[[nodiscard]] bool write_ring_prologue(Xe2CommandWriter& w, bool disable_state_cache_perf_fix);

// 10.2: both sequence numbers = next - 1 (the buffer's qwords 0 and 1 hold dwords).
[[nodiscard]] bool init_seqno_buffer(ArrayView<uint32_t> buffer, uint32_t next_seqno);

// --- 10.4 workaround batch

// The batch run after each restore: the engine id to the status page (byte 1024), 1 and 0 to the image's context timestamp slot and its
// upper half, then MI_BATCH_BUFFER_END. A virtual function writes only the end command.
[[nodiscard]] bool write_wa_batch(Xe2CommandWriter& w, uint32_t ggtt_address, const Xe2ContextLayout& layout, bool virtual_function);

// GGTT addresses of a context's parts.
constexpr uint32_t pphwsp_ggtt(uint32_t ggtt_address, const Xe2ContextLayout& l) { return ggtt_address + l.pphwsp_offset; }
constexpr uint32_t image_slot_ggtt(uint32_t ggtt_address, const Xe2ContextLayout& l, uint32_t dword) {
  return ggtt_address + l.image_offset + dword * 4;
}

}  // namespace hardware::intel_xe2
