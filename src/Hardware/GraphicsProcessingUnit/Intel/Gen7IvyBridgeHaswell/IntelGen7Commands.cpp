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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

// The section 10 encodings against the Commands companion's headers.
static_assert(mi::kStoreDwordIndex == (layout::gen7::mi_store_data_index::kHeader | 1));
static_assert(mi::kBatchBufferStart == layout::gen7::mi_batch_buffer_start::kHeader);
static_assert(mi::kBatchPpgtt == layout::gen75::mi_batch_buffer_start::kAddressSpaceIndicator.mask());
static_assert(mi::kBatchNonSecureHsw == layout::gen75::mi_batch_buffer_start::kNonPrivileged.mask());
static_assert(mi::kSetContext == layout::gen7::mi_set_context::kHeader);
static_assert(mi::kFlushDw == (layout::gen7::mi_flush_dw::kHeader | 1));
static_assert(mi::kFlushDwStoreIndex == layout::gen7::mi_flush_dw::kStoreDataIndex.mask());
static_assert(mi::kFlushDwTlbInvalidate == layout::gen7::mi_flush_dw::kTlbInvalidate.mask());
static_assert(mi::kFlushDwVideoInvalidate == layout::gen7::mi_flush_dw::kVideoPipelineCacheInvalidate.mask());
static_assert(mi::kFlushDwGgtt == layout::gen7::mi_flush_dw::kDestinationAddressType.mask());
static_assert(mi::kStoreRegisterMemGgtt == (layout::gen7::mi_store_register_mem::kHeader | 1 |
                                            layout::gen7::mi_store_register_mem::kUseGlobalGtt.mask()));

// A sequence built in place before it is written, with the positions of its PIPE_CONTROLs (for the every-fourth count).
class Sequence {
 public:
  static constexpr uint32_t kCapacity = 192;
  static constexpr uint32_t kMaxPipeControls = 8;
  void add(uint32_t d) {
    if (n_ < kCapacity) dw_[n_] = d;
    ++n_;
  }
  void add_pipe_control(const uint32_t (&pc)[pc::kDwords]) {
    if (pcs_ < kMaxPipeControls) pc_dw1_[pcs_] = pc[1];
    ++pcs_;
    for (uint32_t d : pc) add(d);
  }
  void lri(uint32_t offset, uint32_t value) {
    add(mi::kLoadRegisterImm | 1);
    add(offset);
    add(value);
  }
  bool ok() const { return n_ <= kCapacity && pcs_ <= kMaxPipeControls; }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(dw_, n_ <= kCapacity ? n_ : 0); }
  ArrayView<const uint32_t> pipe_controls() const { return ArrayView<const uint32_t>(pc_dw1_, pcs_ <= kMaxPipeControls ? pcs_ : 0); }

 private:
  uint32_t dw_[kCapacity] = {};
  uint32_t n_ = 0;
  uint32_t pc_dw1_[kMaxPipeControls] = {};
  uint32_t pcs_ = 0;
};

constexpr uint32_t kRenderFlushBits = pc::kCsStall | pc::kWriteImmediate | pc::kGgtt | pc::kRenderTargetFlush | pc::kDepthCacheFlush |
                                      pc::kDcFlush | pc::kFlushEnable;
constexpr uint32_t kRenderInvalidateBits = pc::kCsStall | pc::kWriteImmediate | pc::kGgtt | pc::kTlbInvalidate |
                                           pc::kInstructionCacheInvalidate | pc::kTextureCacheInvalidate | pc::kVfCacheInvalidate |
                                           pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate | pc::kMediaStateClear;
constexpr uint32_t kPreTlbStall = pc::kCsStall | pc::kStallAtScoreboard;

void make_pipe_control(uint32_t (&out)[pc::kDwords], uint32_t flags, uint32_t address, uint32_t data) {
  out[0] = pc::kHeader;
  out[1] = flags;
  out[2] = address;
  out[3] = data;
}

void add_flush(Sequence& s, Engine engine, uint32_t scratch, bool flush, bool invalidate) {
  if (engine == Engine::Render) {
    uint32_t p[pc::kDwords];
    if (invalidate) {
      make_pipe_control(p, kPreTlbStall, 0, 0);
      s.add_pipe_control(p);
    }
    const uint32_t bits = (flush ? kRenderFlushBits : 0u) | (invalidate ? kRenderInvalidateBits : 0u);
    make_pipe_control(p, bits, scratch + kScratchFlushOffset, 0);
    s.add_pipe_control(p);
    return;
  }
  uint32_t dw0 = mi::kFlushDw | mi::kFlushDwStoreIndex | mi::kFlushDwStoreDword;
  if (invalidate) {
    dw0 |= mi::kFlushDwTlbInvalidate;
    if (engine == Engine::Video) dw0 |= mi::kFlushDwVideoInvalidate;
  }
  s.add(dw0);
  s.add(kFlushScratchOffset | mi::kFlushDwGgtt);
  s.add(0);
  s.add(mi::kNoop);
}

}  // namespace

uint32_t engine_base(Engine engine) {
  switch (engine) {
    case Engine::Render: return kRenderBase;
    case Engine::Video: return kVideoBase;
    case Engine::Blitter: return kBlitterBase;
    case Engine::VideoEnhance: return kVideoEnhanceBase;
  }
  return kRenderBase;
}

bool has_engine(const Gen7Variant& variant, Engine engine) { return engine != Engine::VideoEnhance || variant.hsw(); }

namespace {
MemStatus write_sequence(intel_mem::IntelMemCommandWriter& w, const Sequence& s, IntelGen7PipeControl* stream) {
  if (!s.ok()) [[unlikely]] return MemStatus::Invalid;   // a sequence longer than its builder allows: a bug, never written half
  if (!w.room(s.view().size())) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(s.view())) [[unlikely]] return MemStatus::NoSpace;
  if (stream != nullptr)
    for (uint32_t dw1 : s.pipe_controls()) stream->observe(dw1);
  return MemStatus::Ok;
}
}  // namespace

MemStatus IntelGen7Commands::flush(intel_mem::IntelMemCommandWriter& w, Engine engine) {
  if (!has_engine(variant_, engine)) [[unlikely]] return MemStatus::BadArgument;
  Sequence s;
  add_flush(s, engine, scratch_, true, false);
  return write_sequence(w, s, engine == Engine::Render ? stream_ : nullptr);
}

MemStatus IntelGen7Commands::invalidate(intel_mem::IntelMemCommandWriter& w, Engine engine) {
  if (!has_engine(variant_, engine)) [[unlikely]] return MemStatus::BadArgument;
  Sequence s;
  add_flush(s, engine, scratch_, false, true);
  return write_sequence(w, s, engine == Engine::Render ? stream_ : nullptr);
}

MemStatus IntelGen7Commands::flush_and_invalidate(intel_mem::IntelMemCommandWriter& w, Engine engine) {
  if (!has_engine(variant_, engine)) [[unlikely]] return MemStatus::BadArgument;
  Sequence s;
  add_flush(s, engine, scratch_, true, true);
  return write_sequence(w, s, engine == Engine::Render ? stream_ : nullptr);
}

MemStatus IntelGen7Commands::breadcrumb(intel_mem::IntelMemCommandWriter& w, Engine engine, uint32_t status_page, uint32_t seqno) {
  if (!has_engine(variant_, engine)) [[unlikely]] return MemStatus::BadArgument;
  if ((status_page & 0xfffu) != 0) [[unlikely]] return MemStatus::BadArgument;
  Sequence s;
  if (engine == Engine::Render) {
    uint32_t p[pc::kDwords];
    make_pipe_control(p, kRenderFlushBits, status_page + kSeqnoOffset, seqno);
    s.add_pipe_control(p);
    s.add(mi::kUserInterrupt);
    s.add(mi::kNoop);
    return write_sequence(w, s, stream_);
  }
  s.add(mi::kFlushDw | mi::kFlushDwTlbInvalidate | mi::kFlushDwStoreDword | mi::kFlushDwStoreIndex);
  s.add(kSeqnoOffset | mi::kFlushDwGgtt);
  s.add(seqno);
  // The workaround of section 10: 32 more stores of the same value delay the interrupt until the store is visible.
  for (uint32_t i = 0; i < 32; ++i) {
    s.add(mi::kStoreDwordIndex);
    s.add(kSeqnoOffset);
    s.add(seqno);
  }
  s.add(mi::kFlushDw);
  s.add(0);
  s.add(0);
  s.add(mi::kUserInterrupt);
  s.add(mi::kNoop);
  return write_sequence(w, s, nullptr);
}

MemStatus IntelGen7Commands::batch_start(intel_mem::IntelMemCommandWriter& w, uint32_t address, intel_mem::BatchMode mode) const {
  if ((address & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
  uint32_t dw0 = mi::kBatchBufferStart;
  if (mode == intel_mem::BatchMode::User) dw0 |= mi::kBatchPpgtt | (hsw_ ? mi::kBatchNonSecureHsw : 0u);
  const uint32_t d[2] = {dw0, address};
  if (!w.room(2)) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(ArrayView<const uint32_t>(d))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelGen7Commands::batch_end(intel_mem::IntelMemCommandWriter& w) const {
  const uint32_t pad = (w.count() + 1) % 2;   // after the end command the count must be even
  if (!w.room(1 + pad)) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(mi::kBatchBufferEnd)) [[unlikely]] return MemStatus::NoSpace;
  if (pad != 0 && !w.emit(mi::kNoop)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelGen7Commands::switch_address_space(intel_mem::IntelMemCommandWriter& w, Engine engine, uint32_t pp_dir) {
  if (!has_engine(variant_, engine)) [[unlikely]] return MemStatus::BadArgument;
  if ((pp_dir & 0xffffu) != 0) [[unlikely]] return MemStatus::BadArgument;   // bits 31:16 only (section 9)
  const uint32_t base = engine_base(engine);
  Sequence s;
  add_flush(s, engine, scratch_, true, false);
  s.lri(base + reg::kRingPpDirDclv, 0xffffffffu);
  s.lri(base + reg::kRingPpDirBase, pp_dir);
  s.add(mi::kStoreRegisterMemGgtt);
  s.add(base + reg::kRingPpDirBase);
  s.add(scratch_ + kScratchStoreOffset);
  s.lri(base + reg::kRingInstpm, masked_bit_enable(1u << 9));
  add_flush(s, engine, scratch_, true, false);
  add_flush(s, engine, scratch_, false, true);
  return write_sequence(w, s, engine == Engine::Render ? stream_ : nullptr);
}

MemStatus IntelGen7Commands::switch_context(intel_mem::IntelMemCommandWriter& w, const ContextSwitch& c) {
  if (c.image == 0 || (c.image & 0xfffu) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (c.force_reload && (c.default_image == 0 || (c.default_image & 0xfffu) != 0)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t slices = facts(variant_).l3_parity_slices;
  if (c.l3_remap.size() > slices) [[unlikely]] return MemStatus::BadArgument;
  for (const L3RemapSlice& r : c.l3_remap)
    if (r.slice >= slices) [[unlikely]] return MemStatus::BadArgument;

  // The other engines' RING_PSMI_CTL (Haswell), in the order of section 10.
  constexpr uint32_t kPsmi[3] = {kVideoBase + reg::kRingPsmiCtl, kBlitterBase + reg::kRingPsmiCtl, kVideoEnhanceBase + reg::kRingPsmiCtl};
  Sequence s;
  s.add(mi::kArbOff);
  if (hsw_) {
    s.add(mi::kLoadRegisterImm | (2 * 3 - 1));
    for (uint32_t r : kPsmi) {
      s.add(r);
      s.add(masked_bit_enable(1u << 0));
    }
  }
  if (c.force_reload) {
    s.add(mi::kSetContext | 1);
    s.add(c.default_image | mi::kSetContextGgtt | mi::kRestoreInhibit);
  }
  s.add(mi::kNoop);
  s.add(mi::kSetContext | 1);
  s.add(c.image | mi::kSetContextGgtt | mi::kSaveExtended | (c.image_valid ? mi::kRestoreExtended : mi::kRestoreInhibit));
  s.add(mi::kNoop);
  if (hsw_) {
    s.add(mi::kLoadRegisterImm | (2 * 3 - 1));
    for (uint32_t r : kPsmi) {
      s.add(r);
      s.add(masked_bit_disable(1u << 0));
    }
    s.add(mi::kStoreRegisterMemGgtt);
    s.add(kPsmi[2]);
    s.add(scratch_ + kScratchStoreOffset);
    s.add(mi::kNoop);
  }
  s.add(mi::kArbOn);
  for (const L3RemapSlice& r : c.l3_remap) {
    s.add(mi::kLoadRegisterImm | (2 * 32 - 1));
    for (uint32_t i = 0; i < 32; ++i) {
      s.add(reg::gen7_l3log(r.slice, i));
      s.add(r.log[i]);
    }
    s.add(mi::kNoop);
  }
  return write_sequence(w, s, stream_);
}

MemStatus IntelGen7Commands::sol_reset(intel_mem::IntelMemCommandWriter& w, Engine engine) const {
  if (engine != Engine::Render) [[unlikely]] return MemStatus::BadArgument;
  Sequence s;
  s.add(mi::kLoadRegisterImm | (2 * 4 - 1));
  for (uint32_t n = 0; n < 4; ++n) {
    s.add(reg::gen7_so_write_offset(n));
    s.add(0);
  }
  s.add(mi::kNoop);
  return write_sequence(w, s, nullptr);
}

}  // namespace hardware::intel_gen7
