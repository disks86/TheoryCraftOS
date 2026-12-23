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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxResolve.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::WriterError;
using formats::ChannelKind;
using formats::HwChannels;
namespace fmt6 = formats::fmt6;

namespace {

constexpr bool fits(uint64_t v, uint32_t bits) { return bits >= 64 || v < (uint64_t{1} << bits); }

// Memory channel i of a swap takes API component kSwapOrder[swap][i] (0 R, 1 G, 2 B, 3 A): the swap names list components from the most
// significant end, so WZYX stores X (R) lowest, WXYZ stores Z (B) lowest, ZYXW and XYZW store W (A) lowest.
constexpr uint8_t kSwapOrder[4][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 0, 1, 2}, {3, 2, 1, 0}};

bool is_integer(const HwChannels& c) { return c.kind == ChannelKind::Uint || c.kind == ChannelKind::Sint; }


}  // namespace

bool resolve_can_average(uint8_t code, bool srgb) {
  const HwChannels* c = hw_channels(code);
  // YUV, compressed and shared-exponent codes have no channel layout (ChannelKind::Other) and fail the kind test below.
  if (c == nullptr || srgb || code == fmt6::kZ24_UNORM_S8_UINT || code == fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8) return false;
  if (code == fmt6::k8_8_UNORM || code == fmt6::k4_4_4_4_UNORM || code == fmt6::k5_5_5_1_UNORM || code == fmt6::k1_5_5_5_UNORM) return false;
  if (c->kind != ChannelKind::Unorm && !is_integer(*c)) return false;
  for (uint32_t i = 0; i < c->channels; ++i) {
    if (c->bits[i] > 10) return false;
  }
  return c->channels != 0;
}

Optional<ChannelValues> resolve_clear_value(uint8_t code, uint8_t swap, const ChannelValues& api) {
  ChannelValues out;
  if (code == fmt6::kZ24_UNORM_S8_UINT || code == fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8) {
    if (!fits(api.value[0], 24) || !fits(api.value[1], 8)) [[unlikely]] return {};
    out.value[0] = api.value[0] | api.value[1] << 24;
    return out;
  }
  const HwChannels* c = hw_channels(code);
  if (c == nullptr || c->channels == 0 || swap > 3 || c->kind == ChannelKind::Other || c->kind == ChannelKind::Fixed) [[unlikely]] return {};
  uint32_t bit = 0;
  for (uint32_t i = 0; i < c->channels; ++i) {
    const uint32_t width = c->bits[i];
    const uint32_t v = api.value[kSwapOrder[swap][i]];
    if (width == 0 || width > 32 || !fits(v, width)) [[unlikely]] return {};
    const uint32_t dword = bit / 32, shift = bit % 32;
    if (dword > 3 || shift + width > 32) [[unlikely]] return {};   // a channel never straddles a dword in the A6xx formats
    out.value[dword] |= width == 32 ? v : v << shift;
    bit += width;
  }
  return out;
}

void emit_resolve(StreamWriter& out, const ResolveJob& job) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  const HwChannels* c = hw_channels(job.format);
  const bool clears = job.type == ResolveType::Clear || job.type == ResolveType::StoreAndClear;
  const bool uses_system = job.type != ResolveType::Clear;
  const ResolveSurface& s = job.system;
  bool ok = c != nullptr && job.width != 0 && job.height != 0 && job.width <= 0x4000 && job.height <= 0x4000;
  ok &= (job.gmem_offset & 0xfff) == 0 && job.gmem_samples_log2 <= 3 && fits(job.clear_mask, 4) && (job.clear_mask != 0) == clears;
  bool sample0 = false;
  if (uses_system) {
    ok &= s.format == job.format && s.base != 0 && (s.base & 63) == 0 && s.pitch != 0 && (s.pitch & 63) == 0 && (s.array_pitch & 63) == 0;
    ok &= fits(s.pitch >> kRbResolveSystemBufferPitch_ValueShr, kRbResolveSystemBufferPitch_Value.bits) &&
          fits(s.array_pitch >> kRbResolveSystemBufferArrayPitch_ValueShr, kRbResolveSystemBufferArrayPitch_Value.bits);
    ok &= s.swap <= 3 && s.yuv_plane <= 3 && s.samples_log2 <= 3 &&
          (s.tile_mode == kTile6Linear || s.tile_mode == kTile6_2 || s.tile_mode == kTile6_3);
    if (s.flag_base != 0) {
      ok &= (s.flag_base & 63) == 0 && (s.flag_pitch & 63) == 0 && (s.flag_array_pitch & 127) == 0 &&
            fits(s.flag_pitch >> kRbResolveSystemFlagBufferPitch_PitchShr, kRbResolveSystemFlagBufferPitch_Pitch.bits) &&
            fits(s.flag_array_pitch >> kRbResolveSystemFlagBufferPitch_ArrayPitchShr, kRbResolveSystemFlagBufferPitch_ArrayPitch.bits);
    }
    if (job.type == ResolveType::Load) {
      ok &= s.samples_log2 == job.gmem_samples_log2;
    } else if (s.samples_log2 != job.gmem_samples_log2) {
      // A store into fewer samples: sample 0 for integer and depth formats, averaging where the event can, otherwise the 2D engine.
      ok &= s.samples_log2 == 0;
      sample0 = job.depth || (c != nullptr && is_integer(*c));
      ok &= sample0 || resolve_can_average(job.format, job.srgb);
    }
  }
  if (!ok) [[unlikely]] return out.reject(WriterError::BadArgument);

  out.write_register(kRbResolveOperation, kRbResolveOperation_Type.place(static_cast<uint32_t>(job.type)) |
                                              kRbResolveOperation_Sample0.place(sample0) | kRbResolveOperation_Depth.place(job.depth) |
                                              kRbResolveOperation_ClearMask.place(job.clear_mask));
  out.write_register(kRbResolveGmemBufferInfo, kRbResolveGmemBufferInfo_Samples.place(job.gmem_samples_log2));
  out.write_register(kRbResolveGmemBufferBase, kRbResolveGmemBufferBase_Value.place(job.gmem_offset >> kRbResolveGmemBufferBase_ValueShr));
  if (uses_system) {
    out.write_register(kRbResolveCntl0, kRbResolveCntl0_YuvPlaneId.place(s.yuv_plane));
    out.write_register(kRbResolveSystemBufferInfo, kRbResolveSystemBufferInfo_TileMode.place(s.tile_mode) |
                                                       kRbResolveSystemBufferInfo_Flags.place(s.flag_base != 0) |
                                                       kRbResolveSystemBufferInfo_Samples.place(s.samples_log2) |
                                                       kRbResolveSystemBufferInfo_ColorSwap.place(s.swap) |
                                                       kRbResolveSystemBufferInfo_ColorFormat.place(s.format));
    out.write_register64(kRbResolveSystemBufferBase, s.base);
    out.write_register(kRbResolveSystemBufferPitch, kRbResolveSystemBufferPitch_Value.place(s.pitch >> kRbResolveSystemBufferPitch_ValueShr));
    out.write_register(kRbResolveSystemBufferArrayPitch,
                       kRbResolveSystemBufferArrayPitch_Value.place(static_cast<uint32_t>(s.array_pitch >> kRbResolveSystemBufferArrayPitch_ValueShr)));
    out.write_register64(kRbResolveSystemFlagBufferBase, s.flag_base);
    out.write_register(kRbResolveSystemFlagBufferPitch,
                       kRbResolveSystemFlagBufferPitch_Pitch.place(s.flag_pitch >> kRbResolveSystemFlagBufferPitch_PitchShr) |
                           kRbResolveSystemFlagBufferPitch_ArrayPitch.place(s.flag_array_pitch >> kRbResolveSystemFlagBufferPitch_ArrayPitchShr));
  }
  if (clears) out.write_registers(kRbResolveClearColorDw0, ArrayView<const uint32_t>(job.clear.value, 4));
  // The blit scissor: (0, 0) to (align(width, 16) - 1, align(height, 4) - 1); sizes up to 0x4000 keep both inside the 14-bit fields.
  const uint32_t x1 = ((job.width + 15) & ~15u) - 1, y1 = ((job.height + 3) & ~3u) - 1;
  out.write_register(kRbResolveCntl1, 0);
  out.write_register(kRbResolveCntl2, kRbResolveCntl2_X.place(x1) | kRbResolveCntl2_Y.place(y1));
  emit_event(out, Event::CcuResolve);
}

}  // namespace hardware::adreno_a6xx
