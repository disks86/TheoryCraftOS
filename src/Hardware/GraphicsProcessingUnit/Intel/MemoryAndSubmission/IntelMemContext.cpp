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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint32_t kPage = 4096;
constexpr uint32_t kPageDwords = kPage / 4;
constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }

// Register offsets from the engine base used in the image (5.1, 10.4.2).
constexpr uint32_t kContextControl = 0x244, kHead = 0x34, kTail = 0x30, kStart = 0x38, kStartHigh = 0x48, kControl = 0x3c;
constexpr uint32_t kIndirectRingStateReg = 0x108, kPdp0Low = 0x270, kCtxTimestamp = 0x3a8, kPowerClock = 0xc8, kAsid = 0x278;
constexpr uint32_t kPerContextPtr = 0x1c0, kIndirectCtx = 0x1c4, kIndirectCtxOffset = 0x1c8, kMiMode = 0x9c;
constexpr uint32_t kGpr0 = 0x600, kCmdBufCctl = 0x84;

bool render_like(EngineClass c, DriverFlavour flavour) {
  return c == EngineClass::Render || (c == EngineClass::Compute && flavour == DriverFlavour::I915);
}

void clean(ArrayView<uint32_t> words) { driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(words))); }

// The flushes a request needs when the family unit gives no recipe of its own (10.3.5 steps 2 and 4, the xe flag sets).
constexpr uint32_t kInvalidateFlags = cmd::kPipeControlInstructionCacheInvalidate | cmd::kPipeControlTextureCacheInvalidate |
                                      cmd::kPipeControlVfCacheInvalidate | cmd::kPipeControlConstCacheInvalidate |
                                      cmd::kPipeControlStateCacheInvalidate | cmd::kPipeControlCsStall | cmd::kPipeControlQwWrite;
constexpr uint32_t kRenderCacheFlush = cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlDepthCacheFlush |
                                       cmd::kPipeControlDcFlushEnable | cmd::kPipeControlCsStall;

uint32_t invalidate_flags(uint16_t version) {
  // The command-cache invalidate bit (29) is an Xe_LP and later flag (the xe set); older parts leave it reserved.
  return kInvalidateFlags | cmd::kPipeControlTlbInvalidate | (version >= 1200 ? cmd::kPipeControlCommandCacheInvalidate : 0u);
}

}  // namespace

// ---------------------------------------------------------------- layout and tables

const layout::Table* context_register_table(const IntelMemDevice& device, EngineClass c, DriverFlavour flavour) {
  const uint32_t v = device.graphics_version;
  const bool render = render_like(c, flavour);
  if (flavour == DriverFlavour::I915) {
    if (v < 800 || v >= 2000) return nullptr;
    if (v < 900) return render ? &layout::kI915Gen8RcsOffsets : &layout::kI915Gen8XcsOffsets;
    if (v < 1100) return render ? &layout::kI915Gen9RcsOffsets : &layout::kI915Gen9XcsOffsets;
    if (v < 1200) return render ? &layout::kI915Gen11RcsOffsets : &layout::kI915Gen9XcsOffsets;
    if (v < 1250) return render ? &layout::kI915Gen12RcsOffsets : &layout::kI915Gen12XcsOffsets;
    if (v < 1255) return render ? &layout::kXeXehpRcsOffsets : &layout::kI915Gen12XcsOffsets;   // 12.50: see the status file
    if (v < 1270) return render ? &layout::kI915Dg2RcsOffsets : &layout::kI915Dg2XcsOffsets;
    return render ? &layout::kI915MtlRcsOffsets : &layout::kI915Dg2XcsOffsets;
  }
  if (v < 1200) return nullptr;
  if (v >= 2000) {
    if (c == EngineClass::Render) return &layout::kXeXe2RcsOffsets;
    if (c == EngineClass::Copy) return &layout::kXeXe2BcsOffsets;
    return &layout::kXeXe2XcsOffsets;
  }
  if (c == EngineClass::Copy) return &layout::kXeGen12XcsOffsets;   // the copy engine of every version before 20
  if (v < 1250) return c == EngineClass::Render ? &layout::kXeGen12RcsOffsets : &layout::kXeGen12XcsOffsets;
  if (v < 1255) return c == EngineClass::Render ? &layout::kXeXehpRcsOffsets : &layout::kXeGen12XcsOffsets;   // 12.50: see the status file
  if (v < 1270) return c == EngineClass::Render ? &layout::kXeDg2RcsOffsets : &layout::kXeDg2XcsOffsets;
  return c == EngineClass::Render ? &layout::kXeMtlRcsOffsets : &layout::kXeDg2XcsOffsets;
}

MemStatus context_image_layout(const IntelMemDevice& device, EngineClass c, DriverFlavour flavour, ContextImageLayout* out) {
  const uint32_t v = device.graphics_version;
  if (!context_register_table(device, c, flavour)) [[unlikely]] return MemStatus::Unsupported;
  ContextImageLayout l;
  const bool render = c == EngineClass::Render, compute = c == EngineClass::Compute;
  if (flavour == DriverFlavour::I915) {
    const bool big = render || compute;
    if (v < 900) l.image_pages = big ? 20 : 2;
    else if (v < 1100) l.image_pages = big ? 22 : 2;
    else l.image_pages = big ? 14 : 2;
  } else {
    if (v < 2000) l.image_pages = (render || compute) ? 14 : 2;
    else if (v < 3510) l.image_pages = render ? 4 : (compute ? 3 : 2);
    else l.image_pages = render ? 8 : (compute ? 6 : 2);
  }
  uint32_t next = l.image_pages * kPage;
  if (flavour == DriverFlavour::Xe && v >= 2000) {
    l.indirect_ring_state = next;
    next += kPage;
  }
  if (flavour == DriverFlavour::Xe || v >= 1200) {
    l.per_context_batch = next;
    l.indirect_context_batch = next + kPage;
    next += 2 * kPage;
  }
  l.total_bytes = next;
  *out = l;
  return MemStatus::Ok;
}

int32_t context_value_slot(const layout::Table& table, uint32_t offset) {
  for (uint32_t i = 0; i < table.row_count; ++i) {
    const layout::Row& r = table.rows[i];
    if (r.kind == layout::Kind::Reg && r.offset == offset) return r.dword + 1;
  }
  return -1;
}

int32_t context_mi_mode_slot(const IntelMemDevice& device, EngineClass c) {
  const uint32_t v = device.graphics_version;
  if (v < 800) return -1;
  if (v < 900) return c == EngineClass::Render || c == EngineClass::Compute ? 0x59 : -1;
  if (v < 1200) return 0x55;
  if (v < 1255) return 0x61;
  return 0x71;
}

int32_t context_gpr0_slot(const IntelMemDevice& device, EngineClass c) {
  const uint32_t v = device.graphics_version;
  if (v < 800) return -1;
  if (v < 900) return c == EngineClass::Render || c == EngineClass::Compute ? 0xd9 : -1;
  if (v < 1200) return 0x69;
  if (v < 1255) return 0x75;
  return 0x85;
}

int32_t context_cmd_buf_cctl_slot(const IntelMemDevice& device, EngineClass c) {
  const uint32_t v = device.graphics_version;
  const bool render = c == EngineClass::Render || c == EngineClass::Compute;
  if (v >= 1255) return 0xc7;
  if (v >= 1200) return render ? 0xb7 : -1;
  if (v >= 1100) return render ? 0xab : -1;
  return -1;
}

uint32_t context_indirect_offset_default(const IntelMemDevice& device) {
  const uint32_t v = device.graphics_version;
  if (v < 900) return 0x17;
  if (v < 1100) return 0x26;
  if (v < 1200) return 0x1a;
  return 0x0d;
}

// ---------------------------------------------------------------- IntelMemLogicalContext

MemStatus IntelMemLogicalContext::prepare(const ContextSetup& s, ArrayView<uint32_t> image) {
  const uint32_t v = device_.graphics_version;
  if (v < 800) [[unlikely]] return MemStatus::Unsupported;
  ContextImageLayout l;
  if (MemStatus st = context_image_layout(device_, s.engine_class, s.flavour, &l); st != MemStatus::Ok) [[unlikely]] return st;
  const layout::Table* table = context_register_table(device_, s.engine_class, s.flavour);
  uint32_t base = 0;
  if (!intel_mem::engine_base(device_, s.engine_class, s.instance, &base)) [[unlikely]] return MemStatus::Unsupported;
  if (image.size_bytes() < l.total_bytes) [[unlikely]] return MemStatus::BadArgument;
  if ((s.image_ggtt % kPage) != 0 || s.image_ggtt == 0 || s.image_ggtt >= k4G || k4G - s.image_ggtt < l.total_bytes) [[unlikely]] return MemStatus::BadArgument;
  if ((s.ring_ggtt % kPage) != 0 || s.ring_ggtt >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (s.ring_size < IntelMemRing::kMinSize || s.ring_size > IntelMemRing::kMaxSize || (s.ring_size % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (s.levels == 3) {
    if (v >= 2000) [[unlikely]] return MemStatus::BadArgument;   // Xe2 reuses PDP1..3 for other registers
    for (uint64_t p : s.pdp)
      if ((p % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
  } else if (s.levels == 4 || s.levels == 5) {
    if ((s.root % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
  } else [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (s.run_alone && v < 1270) [[unlikely]] return MemStatus::BadArgument;
  if (s.asid != 0 && (v < 2000 || context_value_slot(*table, kAsid) < 0)) [[unlikely]] return MemStatus::Unsupported;
  if (s.power_clock_state != 0 && context_value_slot(*table, kPowerClock) < 0) [[unlikely]] return MemStatus::Unsupported;
  if (s.per_context_batch != 0) {
    if ((s.per_context_batch % 64) != 0 || s.per_context_batch >= k4G) [[unlikely]] return MemStatus::BadArgument;
    if (context_value_slot(*table, kPerContextPtr) < 0) [[unlikely]] return MemStatus::Unsupported;
  }
  if (s.indirect_context_batch != 0) {
    if ((s.indirect_context_batch % 64) != 0 || s.indirect_context_batch >= k4G) [[unlikely]] return MemStatus::BadArgument;
    if (s.indirect_context_bytes == 0 || (s.indirect_context_bytes % 64) != 0 || s.indirect_context_bytes / 64 > 63) [[unlikely]] return MemStatus::BadArgument;
    if (context_value_slot(*table, kIndirectCtx) < 0 || context_value_slot(*table, kIndirectCtxOffset) < 0) [[unlikely]] return MemStatus::Unsupported;
  }
  setup_ = s;
  layout_ = l;
  if (!(s.flavour == DriverFlavour::Xe && v >= 2000 && s.indirect_ring_state)) layout_.indirect_ring_state = 0;
  table_ = table;
  base_ = base;
  image_ = image.first(l.total_bytes / 4);
  state_ = image_.subview(l.register_state / 4, kPageDwords);
  indirect_ = layout_.indirect_ring_state ? image_.subview(layout_.indirect_ring_state / 4, kPageDwords) : ArrayView<uint32_t>();
  last_tail_ = 0;
  submitted_ = false;
  force_next_ = false;
  return MemStatus::Ok;
}

void IntelMemLogicalContext::write_table(const layout::Table& table, ArrayView<uint32_t> page) {
  const uint32_t relative = device_.graphics_version >= 1100 ? cmd::kMiLriLrmCsMmio : 0u;
  for (uint32_t i = 0; i < table.row_count; ++i) {
    const layout::Row& r = table.rows[i];
    switch (r.kind) {
      case layout::Kind::Skip: break;
      case layout::Kind::Lri:
        page[r.dword] = cmd::kXeMiLoadRegisterImm | (2u * r.count - 1u) | relative | (r.posted ? cmd::kMiLriForcePosted : 0u);
        break;
      case layout::Kind::Reg:
        page[r.dword] = base_ + r.offset;
        page[r.dword + 1u] = 0;
        break;
      case layout::Kind::End:
        page[r.dword] = cmd::kMiBatchBufferEnd | (device_.graphics_version >= 1100 ? 1u : 0u);
        break;
    }
  }
}

bool IntelMemLogicalContext::set_value(uint32_t offset, uint32_t value) {
  const int32_t slot = context_value_slot(*table_, offset);
  if (slot < 0) return false;
  state_[static_cast<uint32_t>(slot)] = value;
  return true;
}

uint32_t IntelMemLogicalContext::context_control(bool restore_inhibit) const {
  const uint32_t v = device_.graphics_version;
  uint32_t value = masked_set(kInhibitSyncSwitch);
  value |= restore_inhibit ? masked_set(kRestoreInhibit) : masked_clear(kRestoreInhibit);
  if (v < 1100) value |= masked_clear(kSaveInhibit | kResourceStreamer);
  if (setup_.run_alone) value |= masked_set(kRunAlone);
  if (setup_.pxp) value |= masked_set(kPxp);
  if (uses_indirect_ring_state()) value |= masked_set(kIndirectRingState);
  return value;
}

void IntelMemLogicalContext::write_values(bool restore_inhibit) {
  const ContextSetup& s = setup_;
  (void)set_value(kContextControl, context_control(restore_inhibit));
  const uint32_t control = (s.ring_size - kPage) | 1u;
  if (uses_indirect_ring_state()) {
    const layout::Table& t = layout::kXeXe2IndirectRingStateOffsets;
    (void)set_value(kIndirectRingStateReg, static_cast<uint32_t>(s.image_ggtt + layout_.indirect_ring_state));
    indirect_[static_cast<uint32_t>(context_value_slot(t, kHead))] = 0;
    indirect_[static_cast<uint32_t>(context_value_slot(t, kTail))] = 0;
    indirect_[static_cast<uint32_t>(context_value_slot(t, kStart))] = static_cast<uint32_t>(s.ring_ggtt);
    indirect_[static_cast<uint32_t>(context_value_slot(t, kStartHigh))] = static_cast<uint32_t>(s.ring_ggtt >> 32);
    indirect_[static_cast<uint32_t>(context_value_slot(t, kControl))] = control;
  } else {
    (void)set_value(kHead, 0);
    (void)set_value(kTail, 0);
    (void)set_value(kStart, static_cast<uint32_t>(s.ring_ggtt));
    (void)set_value(kControl, control);
  }
  if (s.levels == 3) {
    for (uint32_t n = 0; n < 4; ++n) {
      (void)set_value(kPdp0Low + 8 * n, static_cast<uint32_t>(s.pdp[n]));
      (void)set_value(kPdp0Low + 8 * n + 4, static_cast<uint32_t>(s.pdp[n] >> 32));
    }
  } else {
    (void)set_value(kPdp0Low, static_cast<uint32_t>(s.root));
    (void)set_value(kPdp0Low + 4, static_cast<uint32_t>(s.root >> 32));
  }
  if (s.power_clock_state != 0) (void)set_value(kPowerClock, s.power_clock_state);
  if (s.asid != 0) (void)set_value(kAsid, s.asid);
  if (s.per_context_batch != 0) (void)set_value(kPerContextPtr, static_cast<uint32_t>(s.per_context_batch) | (1u << 2) | 1u);
  if (s.indirect_context_batch != 0) {
    (void)set_value(kIndirectCtx, static_cast<uint32_t>(s.indirect_context_batch) | (s.indirect_context_bytes / 64));
    (void)set_value(kIndirectCtxOffset, context_indirect_offset_default(device_) << 6);
  }
  (void)set_value(kMiMode, kMiModeValue);   // only where the table itself has the slot
}

MemStatus IntelMemLogicalContext::create(const ContextSetup& setup, ArrayView<uint32_t> image) {
  if (MemStatus st = prepare(setup, image); st != MemStatus::Ok) [[unlikely]] return st;
  image_.fill(0);
  write_table(*table_, state_);
  if (uses_indirect_ring_state()) write_table(layout::kXeXe2IndirectRingStateOffsets, indirect_);
  write_values(true);
  clean(image_);
  return MemStatus::Ok;
}

MemStatus IntelMemLogicalContext::create_from_golden(const ContextSetup& setup, ArrayView<uint32_t> image, ConstByteView golden) {
  if (MemStatus st = prepare(setup, image); st != MemStatus::Ok) [[unlikely]] return st;
  const uint64_t engine_bytes = uint64_t{layout_.image_pages - 1} * kPage;
  if (golden.size() != engine_bytes) [[unlikely]] return MemStatus::BadArgument;
  image_.fill(0);
  if (!words_as_writable_bytes(image_.subview(layout_.register_state / 4, engine_bytes / 4)).copy_from(golden)) [[unlikely]] return MemStatus::BadArgument;
  if (uses_indirect_ring_state()) write_table(layout::kXeXe2IndirectRingStateOffsets, indirect_);
  write_values(false);
  // MI_MODE lies in the hardware-saved part on most generations: write it where the saved image names RING_MI_MODE one dword before.
  const int32_t mi_mode = context_mi_mode_slot(device_, setup.engine_class);
  if (mi_mode > 0 && (state_[static_cast<uint32_t>(mi_mode - 1)] & 0xFFF) == kMiMode) state_[static_cast<uint32_t>(mi_mode)] = kMiModeValue;
  clean(image_);
  return MemStatus::Ok;
}

MemStatus IntelMemLogicalContext::set_tail(uint32_t tail, bool* force_restore) {
  if (!table_) [[unlikely]] return MemStatus::NotReady;
  if (tail >= setup_.ring_size || (tail & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  ArrayView<uint32_t> slot;
  if (uses_indirect_ring_state()) slot = indirect_.subview(static_cast<uint32_t>(context_value_slot(layout::kXeXe2IndirectRingStateOffsets, kTail)), 1);
  else slot = state_.subview(static_cast<uint32_t>(context_value_slot(*table_, kTail)), 1);
  __atomic_store_n(&slot[0], tail, __ATOMIC_RELEASE);
  clean(slot);
  *force_restore = force_next_ || (submitted_ && tail <= last_tail_);
  last_tail_ = tail;
  submitted_ = true;
  force_next_ = false;
  return MemStatus::Ok;
}

MemStatus IntelMemLogicalContext::reset_ring(uint32_t head) {
  if (!table_) [[unlikely]] return MemStatus::NotReady;
  if (head >= setup_.ring_size || (head & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (uses_indirect_ring_state()) {
    const layout::Table& t = layout::kXeXe2IndirectRingStateOffsets;
    indirect_[static_cast<uint32_t>(context_value_slot(t, kHead))] = head;
    indirect_[static_cast<uint32_t>(context_value_slot(t, kTail))] = head;
    clean(indirect_);
  } else {
    (void)set_value(kHead, head);
    (void)set_value(kTail, head);
  }
  const int32_t mi_mode = context_mi_mode_slot(device_, setup_.engine_class);
  if (mi_mode > 0 && (state_[static_cast<uint32_t>(mi_mode - 1)] & 0xFFF) == kMiMode) state_[static_cast<uint32_t>(mi_mode)] = kMiModeValue;
  (void)set_value(kMiMode, kMiModeValue);
  clean(state_);
  last_tail_ = head;
  force_next_ = true;
  return MemStatus::Ok;
}

uint32_t IntelMemLogicalContext::saved_head() const {
  if (!table_) return 0;
  ArrayView<uint32_t> slot;
  if (uses_indirect_ring_state()) slot = indirect_.subview(static_cast<uint32_t>(context_value_slot(layout::kXeXe2IndirectRingStateOffsets, kHead)), 1);
  else slot = state_.subview(static_cast<uint32_t>(context_value_slot(*table_, kHead)), 1);
  driver::dma_invalidate(words_as_bytes(ArrayView<const uint32_t>(slot)));
  return __atomic_load_n(&slot[0], __ATOMIC_ACQUIRE) & IntelMemRing::kHeadMask;
}

uint32_t IntelMemLogicalContext::saved_timestamp() const {
  if (!table_) return 0;
  const int32_t index = context_value_slot(*table_, kCtxTimestamp);
  if (index < 0) return 0;
  ArrayView<uint32_t> slot = state_.subview(static_cast<uint32_t>(index), 1);
  driver::dma_invalidate(words_as_bytes(ArrayView<const uint32_t>(slot)));
  return __atomic_load_n(&slot[0], __ATOMIC_ACQUIRE);
}

MemStatus IntelMemLogicalContext::descriptor(DescriptorFields fields, bool force_restore, uint64_t* out) const {
  if (!table_) [[unlikely]] return MemStatus::NotReady;
  fields.context = setup_.image_ggtt;
  fields.force_restore = fields.force_restore || force_restore;
  fields.legacy_32bit = setup_.levels == 3;
  return encode_descriptor(device_, fields, out);
}

// ---------------------------------------------------------------- preemption granularity

uint32_t preemption_granularity_value(PreemptGranularity level) {
  constexpr uint32_t kLevelMask = 3u << 1;
  return (kLevelMask << 16) | (static_cast<uint32_t>(level) << 1);
}

MemStatus emit_preemption_granularity(const IntelMemDevice& device, EngineClass engine_class, uint8_t instance, PreemptGranularity level,
                                      IntelMemCommandWriter& w) {
  if (device.graphics_version < 900) [[unlikely]] return MemStatus::Unsupported;
  if (engine_class != EngineClass::Render && engine_class != EngineClass::Compute) [[unlikely]] return MemStatus::Unsupported;
  if (static_cast<uint32_t>(level) > 2) [[unlikely]] return MemStatus::BadArgument;
  uint32_t base = 0;
  if (!engine_base(device, engine_class, instance, &base)) [[unlikely]] return MemStatus::Unsupported;
  return IntelMemCommands(device).load_register_imm(w, base + kCsChicken1, preemption_granularity_value(level));
}

MemStatus IntelMemLogicalContext::set_preemption_granularity(PreemptGranularity level) {
  if (!table_) [[unlikely]] return MemStatus::NotReady;
  if (device_.graphics_version < 2000 || setup_.flavour != DriverFlavour::Xe) [[unlikely]] return MemStatus::Unsupported;
  if (setup_.engine_class != EngineClass::Render && setup_.engine_class != EngineClass::Compute) [[unlikely]] return MemStatus::Unsupported;
  if (static_cast<uint32_t>(level) > 2) [[unlikely]] return MemStatus::BadArgument;
  if ((state_[kCsChicken1Slot - 1] & 0xFFF) != kCsChicken1) [[unlikely]] return MemStatus::NotReady;
  state_[kCsChicken1Slot] = preemption_granularity_value(level);
  clean(state_.subview(kCsChicken1Slot, 1));
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- golden image

MemStatus IntelMemGoldenContext::capture(const IntelMemLogicalContext& context) {
  const ContextImageLayout& l = context.layout();
  if (!context.table() || l.image_pages < 2) [[unlikely]] return MemStatus::NotReady;
  const uint64_t bytes = uint64_t{l.image_pages - 1} * kPage;
  ArrayView<uint32_t> image = context.image();
  if (image.size_bytes() < l.register_state + bytes) [[unlikely]] return MemStatus::BadArgument;
  ConstByteView source = words_as_bytes(ArrayView<const uint32_t>(image.subview(l.register_state / 4, bytes / 4)));
  driver::dma_invalidate(source);   // the GPU wrote it on the switch out
  copy_.clear();
  if (!copy_.append(source)) [[unlikely]] {
    copy_.clear();
    return MemStatus::OutOfMemory;
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- restore-time batches

MemStatus IntelMemContextBatch::finish(bool indirect, uint32_t* bytes) {
  if (!writer_.emit(cmd::kMiBatchBufferEnd)) [[unlikely]] return MemStatus::NoSpace;
  if (indirect && !writer_.pad_to(16)) [[unlikely]] return MemStatus::NoSpace;   // 64 bytes
  const uint64_t length = writer_.count() * 4;
  if (indirect && length / 64 > 63) [[unlikely]] return MemStatus::BadArgument;
  clean(writer_.written());
  *bytes = static_cast<uint32_t>(length);
  return MemStatus::Ok;
}

MemStatus emit_timestamp_restore(const IntelMemDevice& device, const IntelMemLogicalContext& context, EngineClass engine_class, IntelMemCommandWriter& w) {
  if (device.graphics_version < 1200) [[unlikely]] return MemStatus::Unsupported;
  if (!context.table()) [[unlikely]] return MemStatus::NotReady;
  const int32_t timestamp = context_value_slot(*context.table(), kCtxTimestamp);
  const int32_t gpr0 = context_gpr0_slot(device, engine_class);
  const int32_t cctl = context_cmd_buf_cctl_slot(device, engine_class);
  if (timestamp < 0 || gpr0 < 0) [[unlikely]] return MemStatus::Invalid;
  const bool render = engine_class == EngineClass::Render || engine_class == EngineClass::Compute;
  const uint32_t dwords = 4 + 3 + 3 + (render && cctl >= 0 ? 4 : 0) + 4;
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  const IntelMemCommands mi(device);
  const RegisterCommandFlags flags{true, true};
  MemStatus st = mi.load_register_mem(w, kGpr0, context.state_ggtt(static_cast<uint32_t>(timestamp)), flags);
  if (st == MemStatus::Ok) st = mi.load_register_reg(w, kGpr0, kCtxTimestamp, true, true);
  if (st == MemStatus::Ok) st = mi.load_register_reg(w, kGpr0, kCtxTimestamp, true, true);
  if (st == MemStatus::Ok && render && cctl >= 0) st = mi.load_register_mem(w, kCmdBufCctl, context.state_ggtt(static_cast<uint32_t>(cctl)), flags);
  if (st == MemStatus::Ok) st = mi.load_register_mem(w, kGpr0, context.state_ggtt(static_cast<uint32_t>(gpr0)), flags);
  return st;
}

// ---------------------------------------------------------------- request framing

namespace {

bool is_render(EngineClass c) { return c == EngineClass::Render || c == EngineClass::Compute; }

}  // namespace

uint32_t i915_request_dwords(const IntelMemDevice& device, const ContextRequest& r) {
  const uint16_t v = device.graphics_version;
  const uint32_t pc = IntelMemCommands::pipe_control_dwords(v), fd = IntelMemCommands::flush_dw_dwords(v, PostSync::Dword);
  const bool render = is_render(r.engine_class);
  uint64_t n = 4 + 2;                                                        // 1. start breadcrumb, MI_NOOP, MI_ARB_CHECK
  n += r.flush_before.empty() ? (render ? pc : fd) : r.flush_before.size();  // 2.
  n += 1 + IntelMemCommands::batch_buffer_start_dwords(v) + 1 + 1;           // 3.
  n += r.flush_after.empty() ? (render ? pc : 0) : r.flush_after.size();     // 4. flush
  n += render ? pc : fd;                                                     //    the sequence number
  n += 2;                                                                    // 5.
  n += 1 + IntelMemCommands::semaphore_wait_dwords(v) + (v < 1200 ? 1 : 0); // 6.
  n += 1;                                                                    // 7. MI_ARB_CHECK
  return static_cast<uint32_t>((n + 1) & ~uint64_t{1});
}

MemStatus emit_i915_request(const IntelMemDevice& device, const ContextRequest& r, IntelMemCommandWriter& w) {
  const uint16_t v = device.graphics_version;
  if (v < 800 || v >= 1255) [[unlikely]] return MemStatus::Unsupported;   // 12.55+: the predicate variant of step 3, see the status file
  if ((r.sequence_address & 7) != 0 || r.sequence_address == 0 || (r.scratch_address & 7) != 0 || r.scratch_address == 0) [[unlikely]]
    return MemStatus::BadArgument;
  if ((r.preempt_address & 3) != 0 || r.preempt_address == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(i915_request_dwords(device, r))) [[unlikely]] return MemStatus::NoSpace;
  const IntelMemCommands mi(device);
  const bool render = is_render(r.engine_class);
  MemStatus st = MemStatus::Ok;
  auto step = [&](MemStatus s) {
    if (st == MemStatus::Ok) st = s;
  };
  // 1. Start breadcrumb.
  step(mi.store_dword(w, r.sequence_address, r.sequence - 1));
  step(mi.noop(w));
  step(mi.arb_check(w));
  // 2. Flush and invalidate, with the TLB.
  if (!r.flush_before.empty()) step(w.emit(r.flush_before) ? MemStatus::Ok : MemStatus::NoSpace);
  else if (render) step(mi.pipe_control(w, invalidate_flags(v), r.scratch_address, 0));
  else step(mi.flush_dw(w, cmd::kMiInvalidateTlb | (r.engine_class == EngineClass::Video ? cmd::kMiInvalidateBsd : 0u), PostSync::Dword, r.scratch_address, 0));
  // 3. The batch, with arbitration on only while it runs.
  step(mi.arb_on_off(w, true));
  step(mi.batch_buffer_start(w, r.batch, r.mode));
  step(mi.arb_on_off(w, false));
  step(mi.noop(w));
  // 4. End breadcrumb.
  if (!r.flush_after.empty()) step(w.emit(r.flush_after) ? MemStatus::Ok : MemStatus::NoSpace);
  else if (render) step(mi.pipe_control(w, kRenderCacheFlush));
  if (render) step(mi.pipe_control(w, cmd::kPipeControlQwWrite | cmd::kPipeControlCsStall, r.sequence_address, r.sequence));
  else step(mi.flush_dw(w, 0, PostSync::Dword, r.sequence_address, r.sequence));
  // 5.
  step(mi.user_interrupt(w));
  step(mi.arb_on_off(w, true));
  // 6. The preemption busy-wait: spin while the engine's status-page flag is non-zero.
  step(mi.arb_check(w));
  step(mi.semaphore_wait(w, r.preempt_address, 0, SemaphoreCompare::Equal));
  if (v < 1200) step(mi.noop(w));
  // 7.
  step(mi.arb_check(w));
  if (st == MemStatus::Ok && !w.pad_to(2)) st = MemStatus::NoSpace;
  return st;
}

uint32_t xe_job_dwords(const IntelMemDevice& device, const XeJob& j) {
  const uint16_t v = device.graphics_version;
  const uint32_t pc = IntelMemCommands::pipe_control_dwords(v), fd = IntelMemCommands::flush_dw_dwords(v, PostSync::Dword);
  const bool render = is_render(j.engine_class);
  uint64_t n = 4;   // 1.
  if (render) n += (j.aux_table ? pc : 0) + 1 + pc + 1 + 4;   // 2., 3.
  else n += j.tlb_flush ? 1 + fd + 1 : 4;
  n += 3 + 1;                                              // 4.
  n += (render ? pc : 0) + (j.user_fence ? 5 : 0);         // 5.
  n += render ? pc : fd;                                   // 6.
  n += 3;                                                  // 7.
  return static_cast<uint32_t>((n + 1) & ~uint64_t{1});
}

MemStatus emit_xe_job(const IntelMemDevice& device, const XeJob& j, IntelMemCommandWriter& w) {
  const uint16_t v = device.graphics_version;
  if (v < 1200) [[unlikely]] return MemStatus::Unsupported;
  if (j.status_page == 0 || (j.status_page % kPage) != 0 || j.status_page >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (j.user_fence && (j.user_fence_address & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(xe_job_dwords(device, j))) [[unlikely]] return MemStatus::NoSpace;
  const IntelMemCommands mi(device);
  const bool render = is_render(j.engine_class);
  MemStatus st = MemStatus::Ok;
  auto step = [&](MemStatus s) {
    if (st == MemStatus::Ok) st = s;
  };
  // 1. The job's start time.
  step(mi.store_register_mem(w, kCtxTimestamp, j.status_page + kXeSlotTimestamp, RegisterCommandFlags{true, true}));
  // 2. and 3. Invalidate, and the start sequence number.
  if (render) {
    if (j.aux_table) step(mi.pipe_control(w, kRenderCacheFlush));
    step(mi.arb_check_pre_parser(w, true));
    const uint32_t flags = kInvalidateFlags | cmd::kPipeControlCommandCacheInvalidate | cmd::kPipeControlStoreDataIndex |
                           (j.tlb_flush ? cmd::kPipeControlTlbInvalidate : 0u);
    step(mi.pipe_control(w, flags, kXeSlotScratch, 0, false));
    step(mi.arb_check_pre_parser(w, false));
    step(mi.store_dword(w, j.status_page + kXeSlotStart, j.sequence));
  } else if (j.tlb_flush) {
    step(mi.arb_check_pre_parser(w, true));
    step(mi.flush_dw(w, cmd::kMiInvalidateTlb, PostSync::Dword, j.status_page + kXeSlotStart, j.sequence));
    step(mi.arb_check_pre_parser(w, false));
  } else {
    step(mi.store_dword(w, j.status_page + kXeSlotStart, j.sequence));
  }
  // 4. The batch; arbitration off after it.
  step(mi.batch_buffer_start(w, j.batch, j.mode));
  step(mi.arb_on_off(w, false));
  // 5. Render cache flush; the user fence.
  if (render) step(mi.pipe_control(w, kRenderCacheFlush));
  if (j.user_fence) step(mi.store_qword(w, j.user_fence_address, j.user_fence_value, false));
  // 6. The done sequence number.
  if (render) step(mi.pipe_control(w, cmd::kPipeControlQwWrite | cmd::kPipeControlFlushEnable | cmd::kPipeControlCsStall, j.status_page + kXeSlotDone, j.sequence));
  else step(mi.flush_dw(w, 0, PostSync::Dword, j.status_page + kXeSlotDone, j.sequence));
  // 7.
  step(mi.user_interrupt(w));
  step(mi.arb_on_off(w, true));
  step(mi.arb_check(w));
  if (st == MemStatus::Ok && !w.pad_to(2)) st = MemStatus::NoSpace;
  return st;
}

MemStatus emit_xe_ring_prologue(const IntelMemDevice& device, IntelMemCommandWriter& w) {
  if (device.graphics_version < 1200) [[unlikely]] return MemStatus::Unsupported;
  return IntelMemCommands(device).arb_on_off(w, true);
}

uint32_t read_sequence(ArrayView<uint32_t> page, uint32_t dword) {
  ArrayView<uint32_t> slot = page.subview(dword, 1);
  driver::dma_invalidate(words_as_bytes(ArrayView<const uint32_t>(slot)));
  return __atomic_load_n(&slot[0], __ATOMIC_ACQUIRE);
}

}  // namespace hardware::intel_mem
