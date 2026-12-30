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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiCopy.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBlockLinear.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClasses.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 40;
namespace m2mf = cls::fermi_memory_to_memory_format_a;

// A bounded writer over the caller's view: it remembers running out instead of writing past the end.
class Emitter {
 public:
  explicit Emitter(ArrayView<NvFermiMethodWrite> out) : out_(out) {}
  void add(uint32_t method, uint32_t value) {
    if (n_ < out_.size()) {
      out_[n_] = NvFermiMethodWrite{method, value};
    } else {
      full_ = true;
    }
    ++n_;
  }
  NvFermiStatus finish(uint32_t* count) const {
    if (full_) [[unlikely]] return NvFermiStatus::NoSpace;
    *count = static_cast<uint32_t>(n_);
    return NvFermiStatus::Ok;
  }

 private:
  ArrayView<NvFermiMethodWrite> out_;
  uint64_t n_ = 0;
  bool full_ = false;
};

constexpr bool within(uint32_t value, uint32_t mask) { return (value & ~mask) == 0; }

bool tile_mode_ok(uint32_t word) {
  const uint32_t width = word & 0xfu;
  return within(word, ce::kTileModeMask) && (width == 0 || width == ce::kTileModeNarrowGob) && ((word >> 4) & 0xfu) <= 5 &&
         ((word >> 8) & 0xfu) <= 5;
}

bool surface_ok(const NvFermiCeSurface& s) {
  if (s.address >= kAddressLimit) return false;
  if (s.linear) return within(s.pitch, ce::kXMask);
  return tile_mode_ok(s.tile_mode) && within(s.width, ce::kXMask) && within(s.height, ce::kYMask) && within(s.depth, ce::kZSizeMask) &&
         within(s.x, ce::kXMask) && within(s.y, ce::kYMask) && within(s.z, ce::kZOffMask);
}

void emit_surface(Emitter& e, const NvFermiCeSurface& s, bool src) {
  if (!s.linear) {
    const uint32_t base = src ? ce::kSrcTileMode : ce::kDstTileMode;
    const uint32_t values[] = {s.tile_mode, s.width, s.height, s.depth, s.z, s.x, s.y};   // TILE_MODE, X/Y/ZSIZE, ZOFF, XOFF, YOFF
    uint32_t method = base;
    for (uint32_t v : values) {
      e.add(method, v);
      method += 4;
    }
  }
  e.add(src ? ce::kSrcAddressHigh : ce::kDstAddressHigh, static_cast<uint32_t>(s.address >> 32));
  e.add(src ? ce::kSrcAddressLow : ce::kDstAddressLow, static_cast<uint32_t>(s.address));
  if (s.linear) e.add(src ? ce::kSrcPitch : ce::kDstPitch, s.pitch);
}

}  // namespace

NvFermiStatus nvf_ce_copy_methods(const NvFermiCeCopy& c, ArrayView<NvFermiMethodWrite> out, uint32_t* count) {
  const bool counts_ok = c.line_length != 0 && within(c.line_length, ce::kXcntMask) && c.lines != 0 && within(c.lines, ce::kYMask);
  bool format_ok = true;
  uint32_t format = 0;
  if (c.format) {
    const bool sizes_ok = c.component_bytes - 1u < 4u && c.src_components - 1u < 4u && c.dst_components - 1u < 4u;
    format_ok = sizes_ok && c.select[0] < 16 && c.select[1] < 16 && c.select[2] < 16 && c.select[3] < 16;
    format = uint32_t{c.select[0]} | uint32_t{c.select[1]} << 4 | uint32_t{c.select[2]} << 8 | uint32_t{c.select[3]} << 12 |
             (uint32_t{c.component_bytes} - 1u) << 16 | (uint32_t{c.src_components} - 1u) << 20 | (uint32_t{c.dst_components} - 1u) << 24;
  }
  const bool query_ok = c.query == NvFermiCeQuery::None || c.query_address < kAddressLimit;
  const bool query_known = c.query == NvFermiCeQuery::None || c.query == NvFermiCeQuery::Short || c.query == NvFermiCeQuery::Long;
  if (!counts_ok || !format_ok || !query_ok || !query_known || !surface_ok(c.src) || !surface_ok(c.dst)) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  Emitter e(out);
  emit_surface(e, c.src, true);
  emit_surface(e, c.dst, false);
  e.add(ce::kXcnt, c.line_length);
  e.add(ce::kYcnt, c.lines);
  uint32_t exec = (c.src.linear ? ce::kExecSrcLinear : 0u) | (c.dst.linear ? ce::kExecDstLinear : 0u);
  if (c.format) {
    e.add(ce::kFormat, format);
    e.add(ce::kSwzConst0, c.const0);
    e.add(ce::kSwzConst1, c.const1);
    exec |= ce::kExecFormat;
  }
  if (c.query != NvFermiCeQuery::None) {
    e.add(ce::kQueryAddressHigh, static_cast<uint32_t>(c.query_address >> 32));
    e.add(ce::kQueryAddressLow, static_cast<uint32_t>(c.query_address));
    e.add(ce::kQueryCounter, c.query_counter);
    exec |= ce::kExecQuery | (c.query == NvFermiCeQuery::Short ? ce::kExecShortQuery : 0u);
  }
  e.add(ce::kExec, exec);
  return e.finish(count);
}

uint32_t nvf_ce_move_method_count(uint64_t bytes) {
  const uint64_t pages = bytes / kNvfCePage;
  return static_cast<uint32_t>((pages + kNvfCeMaxLines - 1) / kNvfCeMaxLines * 9);
}

NvFermiStatus nvf_ce_move_methods(uint64_t src, uint64_t dst, uint64_t bytes, ArrayView<NvFermiMethodWrite> out, uint32_t* count) {
  const bool size_ok = bytes != 0 && bytes % kNvfCePage == 0 && bytes < kAddressLimit;
  const bool ranges_ok = size_ok && src < kAddressLimit && dst < kAddressLimit && bytes <= kAddressLimit - src && bytes <= kAddressLimit - dst;
  if (!ranges_ok) [[unlikely]] return NvFermiStatus::BadArgument;
  if (out.size() < nvf_ce_move_method_count(bytes)) [[unlikely]] return NvFermiStatus::NoSpace;
  Emitter e(out);
  uint64_t pages = bytes / kNvfCePage;
  while (pages != 0) {
    const uint32_t lines = static_cast<uint32_t>(pages < kNvfCeMaxLines ? pages : kNvfCeMaxLines);
    e.add(ce::kSrcAddressHigh, static_cast<uint32_t>(src >> 32));
    e.add(ce::kSrcAddressLow, static_cast<uint32_t>(src));
    e.add(ce::kDstAddressHigh, static_cast<uint32_t>(dst >> 32));
    e.add(ce::kDstAddressLow, static_cast<uint32_t>(dst));
    e.add(ce::kSrcPitch, kNvfCePage);
    e.add(ce::kDstPitch, kNvfCePage);
    e.add(ce::kXcnt, kNvfCePage);
    e.add(ce::kYcnt, lines);
    e.add(ce::kExec, ce::kExecSrcLinear | ce::kExecDstLinear);
    const uint64_t moved = uint64_t{lines} * kNvfCePage;
    src += moved;
    dst += moved;
    pages -= lines;
  }
  return e.finish(count);
}

NvFermiStatus nvf_m2mf_upload_methods(uint64_t dst, ArrayView<const uint8_t> data, bool flush, ArrayView<NvFermiMethodWrite> out,
                                      uint32_t* count) {
  const uint64_t size = data.size();
  if (size == 0 || size > 0xffffffffu || dst >= kAddressLimit || size > kAddressLimit - dst) [[unlikely]] return NvFermiStatus::BadArgument;
  if (out.size() < nvf_m2mf_upload_method_count(size)) [[unlikely]] return NvFermiStatus::NoSpace;
  Emitter e(out);
  e.add(m2mf::kOffsetOutUpper, m2mf::kOffsetOutUpper_Value.place(static_cast<uint32_t>(dst >> 32)));
  e.add(m2mf::kOffsetOut, static_cast<uint32_t>(dst));
  e.add(m2mf::kLineLengthIn, static_cast<uint32_t>(size));
  e.add(m2mf::kLineCount, 1);
  const uint32_t completion = flush ? m2mf::kLaunchDma_CompletionType_FLUSH_ONLY : m2mf::kLaunchDma_CompletionType_FLUSH_DISABLE;
  e.add(m2mf::kLaunchDma, m2mf::kLaunchDma_SrcInline.place(m2mf::kLaunchDma_SrcInline_TRUE) |
                              m2mf::kLaunchDma_DstMemoryLayout.place(m2mf::kLaunchDma_DstMemoryLayout_PITCH) |
                              m2mf::kLaunchDma_CompletionType.place(completion));
  uint32_t word = 0;
  uint32_t shift = 0;
  for (uint8_t byte : data) {
    word |= uint32_t{byte} << shift;
    shift += 8;
    if (shift == 32) {
      e.add(m2mf::kLoadInlineData, word);
      word = 0;
      shift = 0;
    }
  }
  if (shift != 0) e.add(m2mf::kLoadInlineData, word);
  return e.finish(count);
}

namespace {

// A side of an M2MF copy is valid for `line_bytes` x `lines`.
bool m2mf_side_ok(const NvFermiM2mfSurface& s, uint32_t line_bytes, uint32_t lines) {
  if (s.address >= kAddressLimit) [[unlikely]] return false;
  if (s.pitch) {
    if (s.pitch_bytes < line_bytes) [[unlikely]] return false;
    const uint64_t span = uint64_t{s.pitch_bytes} * (lines - 1) + line_bytes;
    return span <= kAddressLimit - s.address;
  }
  if ((s.address & (kNvfGobBytes - 1)) != 0 || s.block_height > kNvfMaxTileLog2 || s.block_depth > kNvfMaxTileLog2 || s.width_bytes == 0 ||
      s.height == 0 || s.depth == 0 || s.layer >= s.depth || s.x_bytes > 0xfffffu || s.y > 0xffffu) [[unlikely]]
    return false;
  // The copy stays inside the surface's rows and bytes.
  return s.x_bytes <= s.width_bytes && line_bytes <= s.width_bytes - s.x_bytes && s.y <= s.height && lines <= s.height - s.y;
}

void m2mf_side(Emitter& e, const NvFermiM2mfSurface& s, bool source) {
  if (s.pitch) {
    e.add(source ? m2mf::kPitchIn : m2mf::kPitchOut, s.pitch_bytes);
    return;
  }
  const uint32_t block = m2mf::kSetSrcBlockSize_Height.place(s.block_height) | m2mf::kSetSrcBlockSize_Depth.place(s.block_depth);
  e.add(source ? m2mf::kSetSrcBlockSize : m2mf::kSetDstBlockSize, block);
  e.add(source ? m2mf::kSetSrcWidth : m2mf::kSetDstWidth, s.width_bytes);
  e.add(source ? m2mf::kSetSrcHeight : m2mf::kSetDstHeight, s.height);
  e.add(source ? m2mf::kSetSrcDepth : m2mf::kSetDstDepth, s.depth);
  e.add(source ? m2mf::kSetSrcLayer : m2mf::kSetDstLayer, s.layer);
  e.add(source ? m2mf::kSetSrcOriginBytesX : m2mf::kSetDstOriginBytesX, s.x_bytes);
  e.add(source ? m2mf::kSetSrcOriginSamplesY : m2mf::kSetDstOriginSamplesY, s.y);
}

}  // namespace

NvFermiStatus nvf_m2mf_copy_methods(const NvFermiM2mfCopy& copy, ArrayView<NvFermiMethodWrite> out, uint32_t* count) {
  if (copy.line_bytes == 0 || copy.lines == 0 || !m2mf_side_ok(copy.src, copy.line_bytes, copy.lines) ||
      !m2mf_side_ok(copy.dst, copy.line_bytes, copy.lines)) [[unlikely]]
    return NvFermiStatus::BadArgument;
  if (copy.semaphore && (copy.semaphore_address >= kAddressLimit - 4 || (copy.semaphore_address & 3) != 0)) [[unlikely]]
    return NvFermiStatus::BadArgument;
  Emitter e(out);
  e.add(m2mf::kOffsetInUpper, m2mf::kOffsetInUpper_Value.place(static_cast<uint32_t>(copy.src.address >> 32)));
  e.add(m2mf::kOffsetIn, static_cast<uint32_t>(copy.src.address));
  e.add(m2mf::kOffsetOutUpper, m2mf::kOffsetOutUpper_Value.place(static_cast<uint32_t>(copy.dst.address >> 32)));
  e.add(m2mf::kOffsetOut, static_cast<uint32_t>(copy.dst.address));
  m2mf_side(e, copy.src, true);
  m2mf_side(e, copy.dst, false);
  e.add(m2mf::kLineLengthIn, copy.line_bytes);
  e.add(m2mf::kLineCount, copy.lines);
  uint32_t completion = copy.flush ? m2mf::kLaunchDma_CompletionType_FLUSH_ONLY : m2mf::kLaunchDma_CompletionType_FLUSH_DISABLE;
  uint32_t size = 0;
  if (copy.semaphore) {
    e.add(m2mf::kSetSemaphoreA, m2mf::kSetSemaphoreA_OffsetUpper.place(static_cast<uint32_t>(copy.semaphore_address >> 32)));
    e.add(m2mf::kSetSemaphoreB, static_cast<uint32_t>(copy.semaphore_address));
    e.add(m2mf::kSetSemaphoreC, copy.payload);
    completion = m2mf::kLaunchDma_CompletionType_RELEASE_SEMAPHORE;
    size = m2mf::kLaunchDma_SemaphoreStructSize_ONE_WORD;
  }
  const uint32_t src_layout = copy.src.pitch ? m2mf::kLaunchDma_SrcMemoryLayout_PITCH : m2mf::kLaunchDma_SrcMemoryLayout_BLOCKLINEAR;
  const uint32_t dst_layout = copy.dst.pitch ? m2mf::kLaunchDma_DstMemoryLayout_PITCH : m2mf::kLaunchDma_DstMemoryLayout_BLOCKLINEAR;
  e.add(m2mf::kLaunchDma, m2mf::kLaunchDma_SrcMemoryLayout.place(src_layout) | m2mf::kLaunchDma_DstMemoryLayout.place(dst_layout) |
                              m2mf::kLaunchDma_CompletionType.place(completion) | m2mf::kLaunchDma_SemaphoreStructSize.place(size));
  return e.finish(count);
}

}  // namespace hardware::nv_fermi
