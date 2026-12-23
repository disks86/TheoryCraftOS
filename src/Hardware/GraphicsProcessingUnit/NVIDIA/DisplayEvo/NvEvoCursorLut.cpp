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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCursorLut.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_evo {
namespace {

namespace e5 = evo::c507d;
namespace e8 = evo::c827d;
namespace e9 = evo::c907d;
namespace e91 = evo::c917d;
namespace n3 = nvd::cc37d;
namespace n5 = nvd::cc57d;
namespace na = nvd::cca7d;

// The classes that share a layout agree in the methods used here (companions); these checks keep it so.
static_assert(evo::c887d::HeadSetContextDmaCursor::offset(1) == e8::HeadSetContextDmaCursor::offset(1) &&
              evo::c887d::HeadSetContextDmaLut::offset(1) == e8::HeadSetContextDmaLut::offset(1) &&
              evo::c887d::HeadSetBaseLutLo::offset(1) == e5::HeadSetBaseLutLo::offset(1));
static_assert(evo::c987d::HeadSetOffsetsCursor::offset(3, 0) == e91::HeadSetOffsetsCursor::offset(3, 0) &&
              evo::c987d::HeadSetContextDmasCursor::offset(3, 0) == e91::HeadSetContextDmasCursor::offset(3, 0) &&
              evo::c987d::HeadSetOutputLutLo::offset(3) == e9::HeadSetOutputLutLo::offset(3));
static_assert(e91::HeadSetOffsetsCursor::offset(2, 0) == e9::HeadSetOffsetCursor::offset(2) &&
              e91::HeadSetContextDmasCursor::offset(2, 0) == e9::HeadSetContextDmaCursor::offset(2) &&
              e91::HeadSetContextDmaLut::offset(2) == e9::HeadSetContextDmaLut::offset(2) &&
              e91::HeadSetOutputLutLo::kMode.mask() == e9::HeadSetOutputLutLo::kMode.mask());
static_assert(nvd::cc77d::HeadSetOlutControl::offset(7) == n5::HeadSetOlutControl::offset(7) &&
              nvd::cc77d::HeadSetControlCursorComposition::offset(7) == n3::HeadSetControlCursorComposition::offset(7) &&
              n5::HeadSetControlCursor::offset(7) == n3::HeadSetControlCursor::offset(7) &&
              n5::HeadSetContextDmaCursor::offset(7, 0) == n3::HeadSetContextDmaCursor::offset(7, 0));
static_assert(evo::c917a::SetCursorHotSpotPointsOut::offset(0) == evo::c507a::SetCursorHotSpotPointOut::offset() &&
              nvd::cca7a::SetCursorHotSpotPointOut::offset(0) == nvd::cc37a::SetCursorHotSpotPointOut::offset(0));

bool is_nvd(NvEvoHeadLayout l) { return l >= NvEvoHeadLayout::Lc37d; }
bool is_evo1(NvEvoHeadLayout l) { return l == NvEvoHeadLayout::L507d || l == NvEvoHeadLayout::L827d; }

NvEvoStatus head_ok(const NvEvoChip& chip, uint32_t head) {
  if (chip.head_layout == NvEvoHeadLayout::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (head >= nv_evo_head_method_count(chip.head_layout)) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

// A ctxdma offset in the >> 8 form the OFFSET methods take: 256-byte aligned and below 2^40.
bool offset_ok(uint64_t offset) { return (offset & 0xffu) == 0 && (offset >> 40) == 0; }
// A GB202 SURFACE_ADDRESS: 16-byte aligned (ADDRESS_LO 31:4) and a valid TARGET.
bool address_ok(const NvEvoSurfaceRef& s) { return (s.offset & 0xfu) == 0 && s.target <= surface_target::kPciCoherent; }

// The size code of CONTROL_CURSOR (the same in every class: 0 32x32, 1 64x64, 2 128x128, 3 256x256), or 4 for a bad size.
uint32_t cursor_size_code(uint32_t size) {
  switch (size) {
    case 32: return 0;
    case 64: return 1;
    case 128: return 2;
    case 256: return 3;
    default: return 4;
  }
}

struct LutEncoding {
  uint32_t bits = 0;     // value width before encoding
  uint32_t bias = 0;     // added after rounding (907d to c37d: 0x6000)
  uint32_t shift = 0;    // shifted after (507d/827d: << 3)
  uint32_t header = 0;   // zero bytes before the first entry (c57d on: 32)
};

LutEncoding lut_encoding(NvEvoHeadLayout l) {
  if (is_evo1(l)) return {11, 0, 3, 0};
  if (l == NvEvoHeadLayout::Lc57d || l == NvEvoHeadLayout::Lca7d) return {16, 0, 0, 32};
  return {14, 0x6000, 0, 0};
}

uint16_t encode(const LutEncoding& e, uint16_t value) { return static_cast<uint16_t>((nv_evo_lut_extract(value, e.bits) + e.bias) << e.shift); }

void put_entry(ByteWriter& w, const LutEncoding& e, uint16_t r, uint16_t g, uint16_t b) {
  w.le16(encode(e, r));
  w.le16(encode(e, g));
  w.le16(encode(e, b));
  w.le16(0);
}

// The three entries inserted after `a` on the way to `b` (c57d's 256-to-1024 expansion): a + (b - a) * k / 4, k = 1 to 3.
uint16_t lerp4(uint16_t a, uint16_t b, uint32_t k) {
  const int32_t d = static_cast<int32_t>(b) - static_cast<int32_t>(a);
  return static_cast<uint16_t>(static_cast<int32_t>(a) + d * static_cast<int32_t>(k) / 4);
}

}  // namespace

uint32_t nv_evo_cursor_max_size(const NvEvoChip& chip) {
  switch (chip.head_layout) {
    case NvEvoHeadLayout::L507d:
    case NvEvoHeadLayout::L827d:
    case NvEvoHeadLayout::L907d: return 64;
    case NvEvoHeadLayout::L917d: return chip.display == NvEvoDisplayImpl::Gk104 || chip.display == NvEvoDisplayImpl::Gk110 ? 128u : 256u;
    case NvEvoHeadLayout::Lc37d:
    case NvEvoHeadLayout::Lc57d:
    case NvEvoHeadLayout::Lca7d: return 256;
    default: return 0;
  }
}

NvEvoStatus nv_evo_head_cursor(const NvEvoChip& chip, uint32_t head, const NvEvoCursor& c, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoHeadLayout l = chip.head_layout;
  const uint32_t size = cursor_size_code(c.size);
  const bool gb202 = l == NvEvoHeadLayout::Lca7d;
  if (c.enable) {
    if (size > 3 || c.size > nv_evo_cursor_max_size(chip)) [[unlikely]] return NvEvoStatus::BadArgument;
    if (gb202 ? !address_ok(c.image) : !offset_ok(c.image.offset)) [[unlikely]] return NvEvoStatus::BadArgument;
  }
  NvEvoStatus s = NvEvoStatus::Ok;
  const auto add = [&](uint32_t offset, uint32_t data) {
    if (s == NvEvoStatus::Ok) s = out.add(offset, data);
  };
  const uint32_t offset8 = static_cast<uint32_t>(c.image.offset >> 8);
  if (!is_nvd(l)) {
    // CONTROL_CURSOR: the same fields from 507d to 987d (917d widens SIZE and the hot spot); hot spot 0, alpha blend, sub-owner none.
    using C = e5::HeadSetControlCursor;
    static_assert(e91::HeadSetControlCursor::kFormat.mask() == C::kFormat.mask() && e91::HeadSetControlCursor::kSize.shift == C::kSize.shift);
    const uint32_t format = c.a1r5g5b5 ? C::kFormatA1r5g5b5 : C::kFormatA8r8g8b8;
    const uint32_t control = C::kEnable.place(c.enable ? C::kEnableEnable : C::kEnableDisable) | C::kFormat.place(format) |
                             e91::HeadSetControlCursor::kSize.place(c.enable ? size : 0u) | C::kComposition.place(C::kCompositionAlphaBlend);
    if (is_evo1(l)) {
      add(C::offset(head), control);
      if (c.enable) add(e5::HeadSetOffsetCursor::offset(head), offset8);
      // NV50 uses the core's VRAM ctxdma for the cursor; 827d on name it (9.2).
      if (l == NvEvoHeadLayout::L827d) add(e8::HeadSetContextDmaCursor::offset(head), c.enable ? c.image.ctxdma : 0u);
    } else {
      add(e9::HeadSetControlCursor::offset(head), control);
      if (c.enable) add(e9::HeadSetOffsetCursor::offset(head), offset8);
      add(e9::HeadSetContextDmaCursor::offset(head), c.enable ? c.image.ctxdma : 0u);
    }
    return s;
  }
  // NVDisplay: format is the window format code (A8R8G8B8 0xcf, A1R5G5B5 0xe9); de-gamma none (c37d's field, 0).
  using C = n3::HeadSetControlCursor;
  static_assert(na::HeadSetControlCursor::kFormat.mask() == C::kFormat.mask() && na::HeadSetControlCursor::kSize.mask() == C::kSize.mask());
  const uint32_t control = C::kEnable.place(c.enable ? C::kEnableEnable : C::kEnableDisable) |
                           C::kFormat.place(c.a1r5g5b5 ? C::kFormatA1r5g5b5 : C::kFormatA8r8g8b8) | C::kSize.place(c.enable ? size : 0u);
  using K = n3::HeadSetControlCursorComposition;
  const uint32_t composition = K::kK1.place(0xff) | K::kCursorColorFactorSelect.place(K::kCursorColorFactorSelectK1) |
                               K::kViewportColorFactorSelect.place(K::kViewportColorFactorSelectNegK1TimesSrc) | K::kMode.place(K::kModeBlend);
  if (!gb202) {
    add(C::offset(head), control);
    add(K::offset(head), composition);
    add(n3::HeadSetContextDmaCursor::offset(head, 0), c.enable ? c.image.ctxdma : 0u);
    if (c.enable) add(n3::HeadSetOffsetCursor::offset(head, 0), offset8);
    return s;
  }
  using L = na::HeadSetSurfaceAddressLoCursor;
  add(na::HeadSetControlCursor::offset(head), control);
  add(na::HeadSetControlCursorComposition::offset(head), composition);
  if (c.enable) {
    add(na::HeadSetSurfaceAddressHiCursor::offset(head, 0), static_cast<uint32_t>(c.image.offset >> 32));
    add(L::offset(head, 0), L::kAddressLo.place(static_cast<uint32_t>(c.image.offset >> 4)) | L::kTarget.place(c.image.target) |
                                L::kKind.place(L::kKindPitch) | L::kEnable.place(L::kEnableEnable));
  } else {
    add(L::offset(head, 0), 0);
  }
  return s;
}

NvEvoStatus nv_evo_cursor_position_methods(const NvEvoChip& chip, int32_t x, int32_t y, NvEvoPioMethod (&out)[2]) {
  if (chip.family != NvEvoFamily::Evo1 && chip.family != NvEvoFamily::Evo2 && chip.family != NvEvoFamily::NvDisplay) [[unlikely]] {
    return NvEvoStatus::Unsupported;
  }
  if (x < -32768 || x > 32767 || y < -32768 || y > 32767) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t position = (static_cast<uint32_t>(y) & 0xffffu) << 16 | (static_cast<uint32_t>(x) & 0xffffu);
  if (chip.family == NvEvoFamily::NvDisplay) {
    out[0] = {nvd::cc37a::SetCursorHotSpotPointOut::offset(0), position};
    out[1] = {nvd::cc37a::Update::offset(), 1};   // 10.2: cursor PIO UPDATE = 1
  } else {
    out[0] = {evo::c507a::SetCursorHotSpotPointOut::offset(), position};
    out[1] = {evo::c507a::Update::offset(), evo::c507a::Update::kInterlockWithCoreDisable};
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_cursor_move(NvEvoEngine& engine, const NvEvoChip& chip, uint32_t head, int32_t x, int32_t y) {
  NvEvoPioMethod methods[2];
  if (const NvEvoStatus s = nv_evo_cursor_position_methods(chip, x, y, methods); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoChannelId channel;
  if (const NvEvoStatus s = nv_evo_channel(chip, NvEvoChannelKind::Cursor, head, channel); s != NvEvoStatus::Ok) [[unlikely]] return s;
  for (const NvEvoPioMethod& m : methods) {
    const uint32_t word[1] = {m.data};
    if (const NvEvoStatus s = engine.pio_write(channel, m.method, ArrayView<const uint32_t>(word)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_nv04_cursor_convert(ArrayView<const uint32_t> argb, ArrayView<uint16_t> out) {
  if (argb.size() != out.size()) [[unlikely]] return NvEvoStatus::BadArgument;
  for (uint64_t i = 0; i < argb.size(); ++i) out[i] = nv_evo_nv04_cursor_pixel(argb[i]);   // (parallel arrays)
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_nv11_cursor_convert(ArrayView<const uint32_t> argb, bool swap, ArrayView<uint32_t> out) {
  if (argb.size() != out.size()) [[unlikely]] return NvEvoStatus::BadArgument;
  for (uint64_t i = 0; i < argb.size(); ++i) out[i] = nv_evo_nv11_cursor_pixel(argb[i], swap);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_lut_shape(const NvEvoChip& chip, uint32_t gamma_entries, NvEvoLutShape& out) {
  const NvEvoHeadLayout l = chip.head_layout;
  if (l == NvEvoHeadLayout::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gamma_entries != 0 && gamma_entries != 256 && gamma_entries != 1024) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool olut16 = l == NvEvoHeadLayout::Lc57d || l == NvEvoHeadLayout::Lca7d;
  if (gamma_entries == 0 && !olut16) [[unlikely]] return NvEvoStatus::BadArgument;   // only c57d on keep an identity table loaded
  if (gamma_entries == 1024 && is_evo1(l)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t entries = olut16 ? 1024u : gamma_entries;
  out.entries = entries;
  out.bytes = lut_encoding(l).header + (entries + 1u) * 8u;
  return NvEvoStatus::Ok;
}

uint32_t nv_evo_lut_max_bytes(const NvEvoChip& chip) {
  NvEvoLutShape shape;
  if (nv_evo_lut_shape(chip, is_evo1(chip.head_layout) ? 256u : 1024u, shape) != NvEvoStatus::Ok) [[unlikely]] return 0;
  return shape.bytes;
}

NvEvoStatus nv_evo_lut_fill(const NvEvoChip& chip, ArrayView<const NvEvoGammaEntry> gamma, ArrayView<uint8_t> out) {
  NvEvoLutShape shape;
  if (gamma.size() > 1024) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = nv_evo_lut_shape(chip, static_cast<uint32_t>(gamma.size()), shape); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (out.size() < shape.bytes) [[unlikely]] return NvEvoStatus::BadArgument;
  const LutEncoding e = lut_encoding(chip.head_layout);
  ByteWriter w(out.first(shape.bytes));
  w.zeros(e.header);
  NvEvoGammaEntry last;
  if (gamma.size() == 0) {
    // The c57d identity: a linear ramp over the 16-bit range, rounded.
    for (uint32_t i = 0; i < shape.entries; ++i) {
      const uint16_t v = static_cast<uint16_t>((i * 0xffffu + (shape.entries - 1) / 2) / (shape.entries - 1));
      last = {v, v, v};
      put_entry(w, e, v, v, v);
    }
  } else if (gamma.size() == shape.entries) {
    for (const NvEvoGammaEntry& g : gamma) put_entry(w, e, g.red, g.green, g.blue);
    last = gamma[gamma.size() - 1];
  } else {
    // c57d on with a 256-entry table: each input entry, then three entries interpolated towards the next one (the last towards itself).
    for (uint64_t i = 0; i < gamma.size(); ++i) {
      const NvEvoGammaEntry& a = gamma[i];
      const NvEvoGammaEntry& b = gamma[i + 1 < gamma.size() ? i + 1 : i];
      put_entry(w, e, a.red, a.green, a.blue);
      for (uint32_t k = 1; k < 4; ++k) put_entry(w, e, lerp4(a.red, b.red, k), lerp4(a.green, b.green, k), lerp4(a.blue, b.blue, k));
    }
    last = gamma[gamma.size() - 1];
  }
  put_entry(w, e, last.red, last.green, last.blue);   // interpolating modes read one entry more (9.3)
  return w.ok() && w.position() == shape.bytes ? NvEvoStatus::Ok : NvEvoStatus::BadArgument;
}

NvEvoStatus nv_evo_head_lut(const NvEvoChip& chip, uint32_t head, const NvEvoHeadLut& lut, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoHeadLayout l = chip.head_layout;
  const bool olut16 = l == NvEvoHeadLayout::Lc57d || l == NvEvoHeadLayout::Lca7d;
  if (lut.enable || olut16) {
    NvEvoLutShape shape;
    if (const NvEvoStatus s = nv_evo_lut_shape(chip, lut.gamma_entries, shape); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (!lut.enable) [[unlikely]] return NvEvoStatus::BadArgument;   // c57d on: always an (identity) table
    if (l == NvEvoHeadLayout::Lca7d ? !address_ok(lut.table) || (lut.table.offset & 0xffu) != 0 : !offset_ok(lut.table.offset)) [[unlikely]] {
      return NvEvoStatus::BadArgument;
    }
  }
  const uint32_t offset8 = static_cast<uint32_t>(lut.table.offset >> 8);
  const bool large = lut.gamma_entries == 1024;
  NvEvoStatus s = NvEvoStatus::Ok;
  const auto add = [&](uint32_t offset, uint32_t data) {
    if (s == NvEvoStatus::Ok) s = out.add(offset, data);
  };
  switch (l) {
    case NvEvoHeadLayout::L507d:
    case NvEvoHeadLayout::L827d: {
      using Lo = e5::HeadSetBaseLutLo;
      add(Lo::offset(head), lut.enable ? Lo::kEnable.place(Lo::kEnableEnable) | Lo::kMode.place(lut.indexed ? Lo::kModeLores : Lo::kModeHires) : 0u);
      if (lut.enable) add(e5::HeadSetBaseLutHi::offset(head), offset8);
      if (l == NvEvoHeadLayout::L827d) add(e8::HeadSetContextDmaLut::offset(head), lut.enable ? lut.table.ctxdma : 0u);
      break;
    }
    case NvEvoHeadLayout::L907d:
    case NvEvoHeadLayout::L917d: {
      using Lo = e9::HeadSetOutputLutLo;
      const uint32_t mode = large ? Lo::kModeInterpolate1025UnityRange : Lo::kModeInterpolate257UnityRange;
      add(Lo::offset(head), lut.enable ? Lo::kEnable.place(Lo::kEnableEnable) | Lo::kMode.place(mode) : 0u);
      if (lut.enable) add(e9::HeadSetOutputLutHi::offset(head), offset8);
      add(e9::HeadSetContextDmaLut::offset(head), lut.enable ? lut.table.ctxdma : 0u);
      break;
    }
    case NvEvoHeadLayout::Lc37d: {
      using C = n3::HeadSetControlOutputLut;
      if (lut.enable) {
        add(C::offset(head), C::kSize.place(large ? C::kSizeSize1025 : C::kSizeSize257) | C::kRange.place(C::kRangeUnity) |
                                 C::kOutputMode.place(C::kOutputModeInterpolate));
        add(n3::HeadSetOffsetOutputLut::offset(head), offset8);
      }
      add(n3::HeadSetContextDmaOutputLut::offset(head), lut.enable ? lut.table.ctxdma : 0u);
      break;
    }
    case NvEvoHeadLayout::Lc57d:
    case NvEvoHeadLayout::Lca7d: {
      using C = n5::HeadSetOlutControl;
      static_assert(na::HeadSetOlutControl::kSize.mask() == C::kSize.mask() && na::HeadSetOlutControl::kMode.mask() == C::kMode.mask());
      // SIZE counts 8-byte entries including the 32-byte header: 1025 + 4.
      const uint32_t control = C::kInterpolate.place(C::kInterpolateEnable) | C::kMirror.place(C::kMirrorDisable) | C::kMode.place(C::kModeDirect10) |
                               C::kSize.place(1029);
      if (l == NvEvoHeadLayout::Lc57d) {
        add(C::offset(head), control);
        add(n5::HeadSetOlutFpNormScale::offset(head), 0xffffffffu);
        add(n5::HeadSetContextDmaOlut::offset(head), lut.table.ctxdma);
        add(n5::HeadSetOffsetOlut::offset(head), offset8);
      } else {
        using A = na::HeadSetSurfaceAddressLoOlut;
        add(na::HeadSetOlutControl::offset(head), control);
        add(na::HeadSetOlutFpNormScale::offset(head), 0xffffffffu);
        add(na::HeadSetSurfaceAddressHiOlut::offset(head), static_cast<uint32_t>(lut.table.offset >> 32));
        add(A::offset(head), A::kAddressLo.place(static_cast<uint32_t>(lut.table.offset >> 4)) | A::kTarget.place(lut.table.target) |
                                 A::kEnable.place(A::kEnableEnable));
      }
      break;
    }
    default: return NvEvoStatus::Unsupported;
  }
  return s;
}

}  // namespace hardware::nv_evo
