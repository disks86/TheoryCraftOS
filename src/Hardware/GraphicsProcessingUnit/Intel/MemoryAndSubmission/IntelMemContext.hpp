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

// Logical ring contexts, gen 8 and later (docs/Hardware/Intel/MemoryAndSubmission.md 10.3.5, 10.4):
//
//  - the image: its size per generation, engine and driver flavour (10.4.1), the register state built from the generated layouts of the
//    ContextLayout companion with the ring, page-table, context-control, MI_MODE and workaround-batch slots (10.4.2), and the Xe2 indirect
//    ring state page (10.4.3);
//  - IntelMemGoldenContext: the default image captured once per engine class and the new contexts made from it (10.4.4);
//  - the indirect-context and per-context batches, with the gen 12 timestamp restore (10.4.5);
//  - the request framing in a context's ring, in the i915 and xe forms, and completion by sequence number (10.3.5).
//
// An image is written by the CPU through `image`, a view of the whole context object (status page first), mapped as the GPU sees it.
// Not synchronized: a context's owner serializes its use (submission holds the context).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContextLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_mem {

// ---------------------------------------------------------------- image size and layout (10.4, 10.4.1)

struct ContextImageLayout {
  uint32_t image_pages = 0;          // the hardware's image, status page included (the 10.4.1 table)
  uint32_t register_state = 4096;    // byte offset of the register-state page
  uint32_t indirect_ring_state = 0;  // byte offset of the Xe2 indirect ring state page; 0: none
  uint32_t per_context_batch = 0;    // byte offset of the driver's per-context workaround batch page; 0: none
  uint32_t indirect_context_batch = 0;   // byte offset of the indirect-context batch page; 0: none
  uint32_t total_bytes = 0;          // what to allocate
};

// The layout of the context object. The extra pages (indirect ring state, the two batches) follow the image in that order: the i915 flavour
// adds the two batch pages from gen 12, the xe flavour the batch pages always and the indirect ring state from Xe2 (10.4.1). A compute
// engine uses the render engine's size (and, in the i915 flavour, its register layout). Unsupported before gen 8 or for an engine class the
// table has no row for.
[[nodiscard]] MemStatus context_image_layout(const IntelMemDevice& device, EngineClass engine_class, DriverFlavour flavour, ContextImageLayout* out);
// The register-state table of the ContextLayout companion for an engine (null if none).
const layout::Table* context_register_table(const IntelMemDevice& device, EngineClass engine_class, DriverFlavour flavour);
// The dword index of the value of register `offset` (from the engine base) in a table, or -1. The first row wins.
int32_t context_value_slot(const layout::Table& table, uint32_t offset);
// The value slots of 10.4.2 that the hardware's own image holds beyond the driver's tables. -1 where the document knows no slot.
int32_t context_mi_mode_slot(const IntelMemDevice& device, EngineClass engine_class);
int32_t context_gpr0_slot(const IntelMemDevice& device, EngineClass engine_class);
int32_t context_cmd_buf_cctl_slot(const IntelMemDevice& device, EngineClass engine_class);
// The default RING_INDIRECT_CTX_OFFSET (the value before the << 6): 0x17 gen 8, 0x26 gen 9/10, 0x1a gen 11, 0x0d gen 12 and later.
uint32_t context_indirect_offset_default(const IntelMemDevice& device);

// ---------------------------------------------------------------- preemption granularity (10.5)

// How far a running compute walker may go before it yields (CS_CHICKEN1 bits 2:1, masked): between threads, between thread groups, or
// only between commands.
enum class PreemptGranularity : uint8_t { MidThread = 0, ThreadGroup = 1, Command = 2 };
inline constexpr uint32_t kCsChicken1 = 0x580, kCsChicken1Slot = 0x12F;
uint32_t preemption_granularity_value(PreemptGranularity level);
// An MI_LOAD_REGISTER_IMM of the render (or compute) engine's CS_CHICKEN1 with the level, for the context's ring or its indirect-context
// batch. Gen 9 and later; Unsupported for other engine classes.
[[nodiscard]] MemStatus emit_preemption_granularity(const IntelMemDevice& device, EngineClass engine_class, uint8_t instance,
                                                    PreemptGranularity level, IntelMemCommandWriter& w);

// ---------------------------------------------------------------- one logical context

struct ContextSetup {
  EngineClass engine_class = EngineClass::Render;
  uint8_t instance = 0;
  DriverFlavour flavour = DriverFlavour::I915;
  uint64_t image_ggtt = 0;       // GGTT address of the context object (page aligned, below 4 GiB)
  uint64_t ring_ggtt = 0;        // the context's ring (page aligned, below 4 GiB)
  uint32_t ring_size = 0;        // 4 KiB to 2 MiB, a multiple of 4 KiB
  // Page tables: 4 and 5 levels: `root` goes to PDP0. Three levels (legacy 32-bit): the four directories in `pdp`.
  uint32_t levels = 4;
  uint64_t root = 0;
  uint64_t pdp[4] = {};
  // RING_CONTEXT_CONTROL options (10.4.2).
  bool run_alone = false;        // 12.70 and later, protected content
  bool pxp = false;              // bit 10
  bool indirect_ring_state = true;   // xe flavour, Xe2 and later: ring registers in the indirect page (bit 4)
  uint32_t power_clock_state = 0;    // render: R_PWR_CLK_STATE (0 = default)
  uint32_t asid = 0;             // Xe2: CS_CTX_ASID
  // Batches the restore runs (10.4.5): GGTT addresses inside the context object or anywhere in the GGTT; 0: none.
  uint64_t per_context_batch = 0;
  uint64_t indirect_context_batch = 0;
  uint32_t indirect_context_bytes = 0;   // a multiple of 64, at most 63 cache lines
};

class IntelMemLogicalContext {
 public:
  // Restore-control bits of RING_CONTEXT_CONTROL (masked).
  static constexpr uint32_t kRestoreInhibit = 1u << 0, kResourceStreamer = 1u << 1, kSaveInhibit = 1u << 2, kInhibitSyncSwitch = 1u << 3;
  static constexpr uint32_t kIndirectRingState = 1u << 4, kRunAlone = 1u << 7, kPxp = 1u << 10;
  static constexpr uint32_t kMiModeValue = 0x01000000;   // masked clear of STOP_RING

  explicit IntelMemLogicalContext(const IntelMemDevice& device) : device_(device) {}

  // A fresh image (10.4.2): the status page and every page cleared, the register state written from the table with its headers, offsets and
  // values, restore inhibit set (the engine state is not valid yet). `image` covers ContextImageLayout::total_bytes.
  [[nodiscard]] MemStatus create(const ContextSetup& setup, ArrayView<uint32_t> image);
  // A new context from the engine class's default image (10.4.4): the golden copy goes after the status page, then the ring, page-table and
  // control slots are rewritten with restore inhibit clear, and RING_MI_MODE is set to restart a ring saved while stopping.
  [[nodiscard]] MemStatus create_from_golden(const ContextSetup& setup, ArrayView<uint32_t> image, ConstByteView golden);

  // Before every submission (10.3.3): writes the ring's new tail into the image (the indirect page on Xe2) and says whether the hardware
  // must reload the context (the tail did not move forward since the last submission, or reset_ring() was called). BadArgument if the tail
  // is outside the ring or not 8-byte aligned.
  [[nodiscard]] MemStatus set_tail(uint32_t tail, bool* force_restore);
  // After an engine reset of this context (or a ring rewind): HEAD = TAIL = `head`, MI_MODE restart, and the next submission forces a restore.
  [[nodiscard]] MemStatus reset_ring(uint32_t head);
  // HEAD as the hardware saved it.
  uint32_t saved_head() const;
  // RING_CTX_TIMESTAMP as saved (10.5: busyness in command-streamer ticks).
  uint32_t saved_timestamp() const;

  // Xe2 and later (10.4.2): CS_CHICKEN1's preemption granularity in the image slot 0x12f (render and compute). The slot lies in the part the
  // hardware saves, so it is written only where the image already names CS_CHICKEN1 one dword before (a golden-based image): NotReady
  // otherwise. Unsupported for other engines and generations (use emit_preemption_granularity()).
  [[nodiscard]] MemStatus set_preemption_granularity(PreemptGranularity level);

  // The descriptor of this context with the force-restore decision of set_tail().
  [[nodiscard]] MemStatus descriptor(DescriptorFields fields, bool force_restore, uint64_t* out) const;

  const ContextImageLayout& layout() const { return layout_; }
  const layout::Table* table() const { return table_; }
  ArrayView<uint32_t> register_state() const { return state_; }
  ArrayView<uint32_t> image() const { return image_; }
  // GGTT address of register-state dword `index` (for MI_LOAD_REGISTER_MEM from the image).
  uint64_t state_ggtt(uint32_t index) const { return setup_.image_ggtt + layout_.register_state + uint64_t{index} * 4; }

 private:
  [[nodiscard]] MemStatus prepare(const ContextSetup& setup, ArrayView<uint32_t> image);
  void write_table(const layout::Table& table, ArrayView<uint32_t> page);
  [[nodiscard]] bool set_value(uint32_t offset, uint32_t value);   // in the main register state; false if the table has no such row
  void write_values(bool restore_inhibit);
  uint32_t context_control(bool restore_inhibit) const;
  bool uses_indirect_ring_state() const { return layout_.indirect_ring_state != 0; }
  uint32_t engine_base() const { return base_; }

  IntelMemDevice device_;
  ContextSetup setup_;
  ContextImageLayout layout_;
  const layout::Table* table_ = nullptr;
  ArrayView<uint32_t> image_;
  ArrayView<uint32_t> state_;
  ArrayView<uint32_t> indirect_;
  uint32_t base_ = 0;
  uint32_t last_tail_ = 0;
  bool submitted_ = false;
  bool force_next_ = false;
};

// ---------------------------------------------------------------- the golden image (10.4.4)

class IntelMemGoldenContext {
 public:
  explicit IntelMemGoldenContext(allocators::IAllocator& allocator) : copy_(allocator) {}

  // Copies everything after the status page of a context image that ran the state-setup request and was switched out. OutOfMemory if the
  // copy cannot be held; BadArgument for an image shorter than the layout says.
  [[nodiscard]] MemStatus capture(const IntelMemLogicalContext& context);
  bool valid() const { return copy_.size() != 0; }
  ConstByteView bytes() const { return copy_.view(); }

 private:
  ByteBuffer copy_;
};

// ---------------------------------------------------------------- restore-time batches (10.4.5)

// Builds one of the batches the restore runs in a page of the context object (or any GGTT page): the caller's commands, then
// MI_BATCH_BUFFER_END; the indirect-context batch is padded with MI_NOOP to a multiple of 64 bytes.
class IntelMemContextBatch {
 public:
  explicit IntelMemContextBatch(ArrayView<uint32_t> page) : writer_(page) {}
  IntelMemCommandWriter& writer() { return writer_; }
  // Ends the batch. `*bytes` gets its length (a multiple of 64 for the indirect batch). NoSpace if it does not fit; BadArgument if the
  // indirect batch would pass the 63 cache lines that RING_INDIRECT_CTX can describe.
  [[nodiscard]] MemStatus finish(bool indirect, uint32_t* bytes);

 private:
  IntelMemCommandWriter writer_;
};

// Gen 12 (10.4.5): the indirect-context commands that reload RING_CTX_TIMESTAMP from the image (CS_GPR0 as the go-between), restore
// RING_CMD_BUF_CCTL on the render engine, and restore CS_GPR0. Engine-relative register offsets (bit 19). Unsupported before gen 12.
[[nodiscard]] MemStatus emit_timestamp_restore(const IntelMemDevice& device, const IntelMemLogicalContext& context, EngineClass engine_class,
                                               IntelMemCommandWriter& w);

// ---------------------------------------------------------------- request framing (10.3.5)

struct ContextRequest {
  EngineClass engine_class = EngineClass::Render;
  uint64_t batch = 0;
  BatchMode mode = BatchMode::User;
  uint32_t sequence = 0;
  uint64_t sequence_address = 0;   // GGTT address of the sequence-number slot (i915: dword 0x40 of the per-process page), 8-byte aligned
  uint64_t scratch_address = 0;    // GGTT address for the invalidating flush's post-sync write (dword 0x34 of the per-process page)
  uint64_t preempt_address = 0;    // GGTT address of dword 0x32 of the engine's global status page (the busy-wait flag)
  // The per-generation flush recipes, when the family unit has them; empty: the document's generic invalidate (step 2) and flush (step 4).
  ArrayView<const uint32_t> flush_before;
  ArrayView<const uint32_t> flush_after;
};

// The i915 framing of one user batch (gen 8 to 12): start breadcrumb, flush/invalidate, the batch with arbitration on, end breadcrumb,
// user interrupt, the preemption busy-wait, padded to an even count. Unsupported before gen 8.
[[nodiscard]] MemStatus emit_i915_request(const IntelMemDevice& device, const ContextRequest& request, IntelMemCommandWriter& w);
uint32_t i915_request_dwords(const IntelMemDevice& device, const ContextRequest& request);

struct XeJob {
  EngineClass engine_class = EngineClass::Render;
  uint64_t batch = 0;
  BatchMode mode = BatchMode::User;
  uint32_t sequence = 0;
  uint64_t status_page = 0;        // GGTT address of the context's per-process status page (slots at bytes 0, 8, 512, 0xd0)
  bool tlb_flush = false;          // the address space changed: invalidate the TLB before the batch
  bool aux_table = false;          // auxiliary-table compression (before flat CCS): a render cache flush first
  bool user_fence = false;         // store `user_fence_value` at `user_fence_address` (PPGTT) after the batch
  uint64_t user_fence_address = 0;
  uint64_t user_fence_value = 0;
};
inline constexpr uint32_t kXeSlotDone = 0, kXeSlotStart = 8, kXeSlotTimestamp = 512, kXeSlotScratch = 0xD0;

// The xe framing of one job (Xe_LP and later). Unsupported before gen 12.
[[nodiscard]] MemStatus emit_xe_job(const IntelMemDevice& device, const XeJob& job, IntelMemCommandWriter& w);
uint32_t xe_job_dwords(const IntelMemDevice& device, const XeJob& job);
// What an xe context's ring starts with: one MI_ARB_ON_OFF (enable).
[[nodiscard]] MemStatus emit_xe_ring_prologue(const IntelMemDevice& device, IntelMemCommandWriter& w);

// The sequence number in a status page slot (dword index), read as the GPU last wrote it.
uint32_t read_sequence(ArrayView<uint32_t> page, uint32_t dword);

}  // namespace hardware::intel_mem
