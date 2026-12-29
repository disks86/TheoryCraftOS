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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFramebuffer.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"

namespace hardware::adreno_a6xx {

using namespace reg::gpu;
using adreno_cs::WriterError;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 49;
constexpr uint32_t kMrtPitchShr = 6, kMrtPitchBits = 16, kMrtArrayPitchBits = 29;

bool fits(uint64_t value, uint32_t bits) { return bits >= 64 || (value >> bits) == 0; }

bool surface_valid(uint64_t base, uint32_t pitch, uint64_t array_pitch, uint32_t gmem_offset, uint32_t pitch_bits, uint32_t array_bits) {
  bool ok = base != 0 && (base & 63) == 0 && base < kAddressLimit;
  ok &= pitch != 0 && (pitch & 63) == 0 && fits(pitch >> 6, pitch_bits);
  ok &= (array_pitch & 63) == 0 && fits(array_pitch >> 6, array_bits);
  ok &= (gmem_offset & 0xfff) == 0;
  return ok;
}

bool depth_format_valid(uint8_t f) {
  return f == formats::depth::kDEPTH6_16 || f == formats::depth::kDEPTH6_24_8 || f == formats::depth::kDEPTH6_32;
}

}  // namespace

void emit_framebuffer(StreamWriter& out, const FramebufferInput& in) {
  if (!out.ok()) [[unlikely]] return;
  bool ok = in.colors <= kMaxColorBuffers;
  for (uint32_t i = 0; ok && i < in.colors; ++i) {
    const FramebufferColor& c = in.color[i];
    ok &= c.format != formats::kNoFormat && c.swap <= 3 && !(c.sint && c.uint);
    ok &= c.tile_mode == kTile6Linear || c.tile_mode == kTile6_2 || c.tile_mode == kTile6_3;
    // RB_MRT[i].PITCH holds bytes >> 6 in bits 15:0 and ARRAY_PITCH bytes >> 6 in bits 28:0. AdrenoA6xx.Registers.md lists both as "whole
    // register: uint" without the shift; the shift is that of every other A6xx pitch (RB_DEPTH_BUFFER_PITCH, RB_RESOLVE_SYSTEM_BUFFER_PITCH)
    // and of the register database the document was made from (status file, open gaps).
    ok &= surface_valid(c.base, c.pitch, c.array_pitch, c.gmem_offset, kMrtPitchBits, kMrtArrayPitchBits);
  }
  if (in.has_depth) {
    const FramebufferDepth& d = in.depth;
    ok &= depth_format_valid(d.format) &&
          surface_valid(d.base, d.pitch, d.array_pitch, d.gmem_offset, kRbDepthBufferPitch_Value.bits, kRbDepthBufferArrayPitch_Value.bits);
  }
  if (in.has_stencil) {
    const FramebufferStencil& s = in.stencil;
    ok &= in.has_depth &&
          surface_valid(s.base, s.pitch, s.array_pitch, s.gmem_offset, kRbStencilBufferPitch_Value.bits, kRbStencilBufferArrayPitch_Value.bits);
  }
  if (!ok) [[unlikely]] return out.reject(WriterError::BadArgument);

  uint32_t srgb = 0;
  for (uint32_t i = 0; i < kMaxColorBuffers; ++i) {
    const bool used = i < in.colors;
    const FramebufferColor c = used ? in.color[i] : FramebufferColor{};
    const uint8_t tile = in.gmem ? kGmemTileMode : c.tile_mode;
    const uint8_t swap = in.gmem ? formats::swap::kWZYX : c.swap;
    const uint32_t format = used ? c.format : 0;
    const uint32_t regs[6] = {
        kRbMrtBufInfo_ColorFormat.place(format) | kRbMrtBufInfo_ColorTileMode.place(used ? tile : 0) |
            kRbMrtBufInfo_ColorSwap.place(used ? swap : 0),
        c.pitch >> kMrtPitchShr,
        static_cast<uint32_t>(c.array_pitch >> kMrtPitchShr),
        static_cast<uint32_t>(c.base),
        static_cast<uint32_t>(c.base >> 32),
        kRbMrtBaseGmem_Value.place(c.gmem_offset >> kRbMrtBaseGmem_ValueShr),
    };
    // BUF_INFO, PITCH, ARRAY_PITCH, BASE (two dwords), BASE_GMEM are consecutive (0x8822 .. 0x8827).
    out.write_registers(kRbMrtBufInfo + i * kRbMrtBufInfoStride, ArrayView<const uint32_t>(regs, 6));
    out.write_register(kSpPsMrt + i * kSpPsMrtStride,
                       kSpPsMrt_ColorFormat.place(format) | kSpPsMrt_ColorSint.place(c.sint) | kSpPsMrt_ColorUint.place(c.uint));
    srgb |= uint32_t{used && c.srgb} << i;
  }
  out.write_register(kRbSrgbCntl, srgb);
  out.write_register(kSpSrgbCntl, srgb);

  const FramebufferDepth d = in.has_depth ? in.depth : FramebufferDepth{};
  const uint32_t depth_info = kRbDepthBufferInfo_DepthFormat.place(in.has_depth ? d.format : formats::depth::kDEPTH6_NONE);
  out.write_register(kRbDepthBufferInfo, depth_info);
  out.write_register(kRbDepthBufferPitch, kRbDepthBufferPitch_Value.place(d.pitch >> kRbDepthBufferPitch_ValueShr));
  out.write_register(kRbDepthBufferArrayPitch,
                     kRbDepthBufferArrayPitch_Value.place(static_cast<uint32_t>(d.array_pitch >> kRbDepthBufferArrayPitch_ValueShr)));
  out.write_register64(kRbDepthBufferBase, d.base);
  out.write_register(kRbDepthGmemBase, kRbDepthGmemBase_Value.place(d.gmem_offset >> kRbDepthGmemBase_ValueShr));
  out.write_register(kGrasSuDepthBufferInfo, kGrasSuDepthBufferInfo_DepthFormat.place(in.has_depth ? d.format : formats::depth::kDEPTH6_NONE));

  const FramebufferStencil s = in.has_stencil ? in.stencil : FramebufferStencil{};
  out.write_register(kRbStencilBufferInfo, kRbStencilBufferInfo_SeparateStencil.place(in.has_stencil));
  out.write_register(kRbStencilBufferPitch, kRbStencilBufferPitch_Value.place(s.pitch >> kRbStencilBufferPitch_ValueShr));
  out.write_register(kRbStencilBufferArrayPitch,
                     kRbStencilBufferArrayPitch_Value.place(static_cast<uint32_t>(s.array_pitch >> kRbStencilBufferArrayPitch_ValueShr)));
  out.write_register64(kRbStencilBufferBase, s.base);
  out.write_register(kRbStencilGmemBase, kRbStencilGmemBase_Value.place(s.gmem_offset >> kRbStencilGmemBase_ValueShr));

  // One sample per pixel (a3xx_msaa_samples MSAA_ONE = 0).
  out.write_register(kGrasScRasMsaaCntl, kGrasScRasMsaaCntl_Samples.place(0));
  out.write_register(kGrasScDestMsaaCntl, kGrasScDestMsaaCntl_Samples.place(0) | kGrasScDestMsaaCntl_MsaaDisable.place(1));
  out.write_register(kRbRasMsaaCntl, kRbRasMsaaCntl_Samples.place(0));
  out.write_register(kRbDestMsaaCntl, kRbDestMsaaCntl_Samples.place(0) | kRbDestMsaaCntl_MsaaDisable.place(1));
  out.write_register(kRbRenderCntl, framebuffer_render_cntl());
}

uint32_t framebuffer_render_cntl() { return kRbRenderCntl_Ccusinglecachelinesize.place(2); }

}  // namespace hardware::adreno_a6xx
