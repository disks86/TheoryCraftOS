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

// Host tests only: a model of the A3xx render backend around GMEM, written from docs/Hardware/Qualcomm/AdrenoA3xx.md 11.10 and 9.4. It runs a
// decoded top-level stream (FakeAdrenoA3xxStream.hpp) in order: register writes update the register file; CP_MEM_WRITE writes memory; CP_LOAD_STATE
// of FS textures keeps texture 0's descriptor and first mip address; CP_SET_BIN / CP_SET_BIN_DATA record the bin; CP_INDIRECT_BUFFER_PFD calls the
// test's callback (the binning or rendering stream: the model does not run shaders); CP_DRAW_INDX of a RECTLIST is
//
//   - in RB_RESOLVE_PASS: a copy of the bin (CP_SET_BIN, clipped to the window scissor) from GMEM at RB_COPY_CONTROL.GMEM_BASE, pitch BIN_WIDTH *
//     cpp, to RB_COPY_DEST_BASE / PITCH at the bin's framebuffer position, which must equal RB_WINDOW_OFFSET;
//   - in RB_RENDERING_PASS with RB_DEPTH_CONTROL.FRAG_WRITES_Z: a 32-bit depth restore into RB_DEPTH_INFO's GMEM buffer (pitch RB_DEPTH_PITCH);
//   - in RB_RENDERING_PASS otherwise: a restore into RB_MRT[0] (BUF_BASE, BUF_INFO pitch) from texture 0 at the texture coordinates of vertex
//     fetch slot 1 (four floats s0 t0 s1 t1), over the screen scissor (0, 0)-(w - 1, h - 1) with RB_WINDOW_OFFSET 0.
//
// GMEM is modelled linear per buffer (TILE_32X32's swizzle is not documented, 19): the model checks that restore, rendering and resolve agree on
// each buffer's base and pitch, which is what the hardware needs. Anything inconsistent is appended to `errors`.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "FakeAdrenoA3xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace drivertest {

namespace a3 = hardware::adreno_a3xx;

class A3xxGmemModel {
 public:
  A3xxGmemModel(uint32_t memory_base, uint32_t memory_bytes, uint32_t gmem_bytes)
      : base_(memory_base), memory(memory_bytes, 0), gmem(gmem_bytes, 0xcd) {}

  uint32_t base_;
  std::vector<uint8_t> memory;
  std::vector<uint8_t> gmem;
  std::map<uint32_t, uint32_t> regs;
  std::vector<std::string> errors;
  uint32_t bin[4] = {};                   // CP_SET_BIN x1 y1 x2 y2
  std::vector<uint32_t> bin_data;         // the last CP_SET_BIN_DATA
  uint32_t tex_descriptor[4] = {}, tex_mip0 = 0;
  uint32_t resolves = 0, restores = 0, depth_restores = 0, workaround_draws = 0;
  // Called for CP_INDIRECT_BUFFER_PFD with (address, dwords).
  std::function<void(A3xxGmemModel&, uint32_t, uint32_t)> on_ib;

  uint32_t reg(uint32_t r) const { return regs.count(r) ? regs.at(r) : 0; }
  uint8_t* at(uint32_t address, uint32_t bytes) {
    if (address < base_ || uint64_t{address} + bytes > uint64_t{base_} + memory.size()) {
      errors.push_back("memory access out of range");
      return nullptr;
    }
    return memory.data() + (address - base_);
  }
  uint8_t* gmem_at(uint32_t offset, uint32_t bytes) {
    if (uint64_t{offset} + bytes > gmem.size()) {
      errors.push_back("GMEM access out of range");
      return nullptr;
    }
    return gmem.data() + offset;
  }
  uint32_t read32(uint32_t address) {
    uint32_t v = 0;
    if (uint8_t* p = at(address, 4)) memcpy(&v, p, 4);
    return v;
  }

  // Bytes per pixel of the render formats the tests use.
  static uint32_t color_cpp(uint32_t format) {
    namespace cf = a3::enums::a3xx_color_fmt;
    switch (format) {
      case cf::kRbR8g8b8a8Unorm: case cf::kRbR32Float: case cf::kRbR32Uint: return 4;
      case cf::kRbR8g8Unorm: case cf::kRbR5g6b5Unorm: return 2;
      case cf::kRbR8Unorm: return 1;
      case cf::kRbR16g16b16a16Float: return 8;
      default: return 0;
    }
  }
  static float as_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, 4);
    return f;
  }

  uint32_t bin_width() const { return a3::reg::kRbRenderControl_BinWidth.take(reg(a3::reg::kRbRenderControl)) << 5; }
  uint32_t render_mode() const { return a3::reg::kRbModeControl_RenderMode.take(reg(a3::reg::kRbModeControl)); }
  uint32_t window_x() const { return a3::reg::kRbWindowOffset_X.take(reg(a3::reg::kRbWindowOffset)); }
  uint32_t window_y() const { return a3::reg::kRbWindowOffset_Y.take(reg(a3::reg::kRbWindowOffset)); }
  // RB_MRT[n] in GMEM: base (bytes), pitch (bytes), cpp.
  void mrt(uint32_t n, uint32_t* base, uint32_t* pitch, uint32_t* cpp) const {
    const uint32_t info = reg(a3::reg::kRbMrtBufInfo.at(n));
    *base = a3::reg::kRbMrtBufBase_ColorBufBase.take(reg(a3::reg::kRbMrtBufBase.at(n))) << 5;
    *pitch = a3::reg::kRbMrtBufInfo_ColorBufPitch.take(info) << 5;
    *cpp = color_cpp(a3::reg::kRbMrtBufInfo_ColorFormat.take(info));
  }

  void run(const A3xxStream& stream) {
    if (!stream.error.empty()) errors.push_back("stream: " + stream.error);
    for (const A3xxStep& s : stream.steps) {
      if (s.kind == A3xxStep::Kind::Write) {
        regs[s.reg] = s.value;
        continue;
      }
      if (s.kind != A3xxStep::Kind::Packet) continue;
      const std::vector<uint32_t>& p = s.payload;
      switch (s.opcode) {
        case a3::pkt::kOpMemWrite:
          for (size_t i = 1; i < p.size(); ++i)
            if (uint8_t* d = at(p[0] + 4 * static_cast<uint32_t>(i - 1), 4)) memcpy(d, &p[i], 4);
          break;
        case a3::pkt::kOpLoadState: load_state(p); break;
        case a3::pkt::kOpIndirectBufferPfd:
          if (on_ib) on_ib(*this, p[0], p.size() > 1 ? p[1] : 0);
          break;
        case 0x4c:   // CP_SET_BIN (hardware::adreno_cs::op::kCpSetBin)
          bin[0] = p[1] & 0xffff;
          bin[1] = p[1] >> 16;
          bin[2] = p[2] & 0xffff;
          bin[3] = p[2] >> 16;
          break;
        case a3::pkt::kOpSetBinData: bin_data = p; break;
        case a3::pkt::kOpDrawIndx: draw(p); break;
        case a3::pkt::kOpDrawIndx2: ++workaround_draws; break;
        default: break;
      }
    }
  }

 private:
  void load_state(const std::vector<uint32_t>& p) {
    namespace sb = a3::pkt_enums::adreno_state_block;
    const uint32_t block = a3::pkt::kLoadState_0_StateBlock.take(p[0]);
    const uint32_t dst = a3::pkt::kLoadState_0_DstOff.take(p[0]);
    const uint32_t type = a3::pkt::kLoadState_1_StateType.take(p[1]);
    if (block == sb::kSbFragTex && type == a3::pkt_enums::adreno_state_type::kStConstants && dst == 16 && p.size() >= 6) {
      for (int i = 0; i < 4; ++i) tex_descriptor[i] = p[2 + i];
    } else if (block == sb::kSbFragMipaddr && dst == 16 * 14 && p.size() >= 3) {
      tex_mip0 = p[2];
    }
  }

  void draw(const std::vector<uint32_t>& p) {
    if (p.size() < 3 || p[2] == 0) return;   // the dummy draws
    const uint32_t prim = a3::pkt::kDrawIndx_1_PrimType.take(p[1]);
    if (prim != a3::pkt_enums::pc_di_primtype::kDiPtRectlist) return;
    if (render_mode() == a3::enums::a3xx_render_mode::kRbResolvePass) return resolve();
    if (render_mode() != a3::enums::a3xx_render_mode::kRbRenderingPass) {
      errors.push_back("rectangle in an unexpected render mode");
      return;
    }
    restore();
  }

  void resolve() {
    ++resolves;
    const uint32_t control = reg(a3::reg::kRbCopyControl);
    const uint32_t gmem_base = a3::reg::kRbCopyControl_GmemBase.take(control) << 14;
    const uint32_t mode = a3::reg::kRbCopyControl_Mode.take(control);
    const uint32_t dest = a3::reg::kRbCopyDestBase_Base.take(reg(a3::reg::kRbCopyDestBase)) << 5;
    const uint32_t pitch = reg(a3::reg::kRbCopyDestPitch) << 5;
    const uint32_t info = reg(a3::reg::kRbCopyDestInfo);
    const uint32_t cpp = color_cpp(a3::reg::kRbCopyDestInfo_Format.take(info));
    if (mode != a3::enums::adreno_rb_copy_control_mode::kRbCopyResolve && mode != a3::enums::adreno_rb_copy_control_mode::kRbCopyDepthStencil)
      errors.push_back("resolve with an unknown copy mode");
    if (cpp == 0 || a3::reg::kRbCopyDestInfo_ComponentEnable.take(info) != 0xf) errors.push_back("resolve destination format or mask");
    if (window_x() != bin[0] || window_y() != bin[1]) errors.push_back("resolve: window offset is not the bin's origin");
    const uint32_t br = reg(a3::reg::kGrasScWindowScissorBr);
    const uint32_t right = a3::reg::kGrasScWindowScissorBr_X.take(br), bottom = a3::reg::kGrasScWindowScissorBr_Y.take(br);
    const uint32_t gpitch = bin_width() * cpp;
    for (uint32_t y = bin[1]; y <= bin[3] && y <= bottom; ++y) {
      for (uint32_t x = bin[0]; x <= bin[2] && x <= right; ++x) {
        uint8_t* s = gmem_at(gmem_base + (y - bin[1]) * gpitch + (x - bin[0]) * cpp, cpp);
        uint8_t* d = at(dest + y * pitch + x * cpp, cpp);
        if (!s || !d) return;
        memcpy(d, s, cpp);
      }
    }
  }

  void restore() {
    const uint32_t br = reg(a3::reg::kGrasScScreenScissorBr);
    const uint32_t w = a3::reg::kGrasScScreenScissorBr_X.take(br) + 1, h = a3::reg::kGrasScScreenScissorBr_Y.take(br) + 1;
    if (reg(a3::reg::kRbWindowOffset) != 0 || reg(a3::reg::kGrasScScreenScissorTl) != 0) errors.push_back("restore not at the bin origin");
    if (a3::reg::kRbRenderControl_EnableGmem.take(reg(a3::reg::kRbRenderControl))) errors.push_back("restore with ENABLE_GMEM");
    // The texture: base, pitch, size; the coordinates of vertex fetch slot 1.
    const uint32_t tw = a3::reg::kTexConst1_Width.take(tex_descriptor[1]), th = a3::reg::kTexConst1_Height.take(tex_descriptor[1]);
    const uint32_t tpitch = a3::reg::kTexConst2_Pitch.take(tex_descriptor[2]);
    const uint32_t coords = reg(a3::reg::kVfdFetchInstr1.at(1));
    const float s0 = as_float(read32(coords)), t0 = as_float(read32(coords + 4)), s1 = as_float(read32(coords + 8)), t1 = as_float(read32(coords + 12));
    const uint32_t sx = static_cast<uint32_t>(s0 * tw + 0.5f), sy = static_cast<uint32_t>(t0 * th + 0.5f);
    if (static_cast<uint32_t>((s1 - s0) * tw + 0.5f) != w || static_cast<uint32_t>((t1 - t0) * th + 0.5f) != h)
      errors.push_back("restore: texture coordinates do not span the bin");
    uint32_t gbase, gpitch, cpp;
    const bool depth = a3::reg::kRbDepthControl_FragWritesZ.take(reg(a3::reg::kRbDepthControl)) != 0;
    if (depth) {
      ++depth_restores;
      gbase = a3::reg::kRbDepthInfo_DepthBase.take(reg(a3::reg::kRbDepthInfo)) << 12;
      gpitch = reg(a3::reg::kRbDepthPitch) << 3;
      cpp = 4;
    } else {
      ++restores;
      mrt(0, &gbase, &gpitch, &cpp);
      if (a3::reg::kRbMrtControl_ComponentEnable.take(reg(a3::reg::kRbMrtControl.at(0))) != 0xf) errors.push_back("restore: colour mask");
    }
    if (cpp == 0 || tw == 0) {
      errors.push_back("restore: unknown format");
      return;
    }
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        uint8_t* s = at(tex_mip0 + (sy + y) * tpitch + (sx + x) * cpp, cpp);
        uint8_t* d = gmem_at(gbase + y * gpitch + x * cpp, cpp);
        if (!s || !d) return;
        memcpy(d, s, cpp);
      }
    }
  }
};

}  // namespace drivertest
