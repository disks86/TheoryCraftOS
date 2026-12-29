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

// A model of the A8xx render backend for the render-pass tests: it walks a PM4 stream with the A8xx header rules, keeps the register file,
// and carries out what the pass asks of the hardware on a GMEM byte array and a block of system memory:
//
//   CCU_RESOLVE      LOAD (memory to the bin in GMEM), CLEAR (the clear dwords into the bin), STORE (the bin to memory), from
//                    RB_RESOLVE_OPERATION, RB_RESOLVE_SYSTEM_BUFFER_*, RB_RESOLVE_GMEM_BUFFER_BASE, the bin size of RB_RESOLVE_CNTL_3, the
//                    window of RB_RESOLVE_WINDOW_OFFSET clipped to the blit scissor (RB_RESOLVE_CNTL_1/_2)
//   the draw IB2     a CP_INDIRECT_BUFFER to `draw_address` "draws": every pixel of `draw_rect` inside the window scissor gets
//                    draw_color(x, y) in colour buffer 0 and `draw_depth` in the depth buffer, at the GMEM place given by RB_MRT[0].BASE_GMEM /
//                    RB_DEPTH_GMEM_BASE, RB_WINDOW_OFFSET and the RB_MRT_GMEM_DIMENSION[0] / RB_DEPTH_GMEM_DIMENSION width
//
// and refuses (error set, run() false) what the document says the hardware does not do or what would corrupt GMEM:
//
//   - a write to a register the kernel owns (section 11);
//   - RB_CCU_CACHE_CNTL written while a CCU holds data or was not invalidated after its clean (A6xx 11.8: clean, then invalidate), or a CCU
//     invalidated while it holds data;
//   - a bin buffer (resolve or draw) reaching into the CCU colour/depth or VPC caches placed by RB_CCU_CACHE_CNTL and VPC_*_BUF_GMEM_BASE;
//   - a resolve or draw while the units disagree on the bin size (section 11: GRAS_SC_BIN_CNTL, RB_CNTL, TPL1_BIN_SIZE, TPL1_A2D_BIN_SIZE,
//     SP_BIN_SIZE, RB_MRT_GMEM_DIMENSION[0..7], RB_DEPTH/STENCIL_GMEM_DIMENSION, RB_RESOLVE_CNTL_3), or on the window offset (RB, RB_RESOLVE,
//     SP, TPL1);
//   - a load or clear outside an RM6_BIN_RENDER_START marker, a store outside RM6_BIN_RESOLVE, either marker without the A8xx USES_GMEM bit 7
//     (section 10), or a draw outside RENDER_START;
//   - a system address outside the memory block;
//   - finish(): stored data left in the blit cache (no CCU_RESOLVE_CLEAN after the last store) or the CCUs left dirty.
//
// Assumptions of the model (not facts of the document): M1 a bin buffer is stored linearly in GMEM, row after row of bin_w pixels from its
// base (the hardware's GMEM tiling is internal and the same for the draw and the resolve, so a linear model checks the addresses the pass
// gives); M2 a tiled (TILE6_3) system surface is modelled as linear with its pitch (the tests check placement, not the tiling); M3 a clear
// writes the low `cpp` bytes of DW0..DW3 whatever CLEAR_MASK holds when it is non-zero, and nothing when it is zero.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUserInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "ObjectContainer/List.hpp"

namespace drivertest {

class FakeA8xxGmemModel {
 public:
  FakeA8xxGmemModel(uint32_t gmem_bytes, uint64_t memory_base, uint64_t memory_bytes)
      : gmem(gmem_bytes, 0xcd), memory(memory_bytes, 0), memory_base_(memory_base) {}

  std::vector<uint8_t> gmem;
  std::vector<uint8_t> memory;
  std::map<uint32_t, uint32_t> regs;
  const char* error = nullptr;

  // The draw IB2 the model recognises, what it draws and how often it ran.
  uint64_t draw_address = 0;
  struct Rect {
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // inclusive
  } draw_rect;
  uint32_t (*draw_color)(uint32_t x, uint32_t y) = nullptr;
  uint32_t draw_depth = 0;
  uint32_t draws_run = 0;
  uint32_t loads = 0, clears = 0, stores = 0;
  std::vector<uint32_t> markers;

  uint32_t reg(uint32_t r) const {
    auto it = regs.find(r);
    return it == regs.end() ? 0 : it->second;
  }
  uint8_t* at(uint64_t address) { return memory.data() + (address - memory_base_); }
  uint32_t read32(uint64_t address) {
    uint32_t v;
    memcpy(&v, at(address), 4);
    return v;
  }

  bool run(const List<uint32_t>& stream) {
    std::vector<uint32_t> words(stream.count());
    for (uint64_t i = 0; i < stream.count(); ++i) words[i] = stream[i];
    size_t i = 0;
    while (i < words.size()) {
      using namespace hardware::adreno_cs;
      const PacketHeader h = decode_header(Generation::A8xx, words[i]);
      if (!h.ok() || h.total_dwords() > words.size() - i) return fail("bad packet");
      const uint32_t* p = words.data() + i + 1;
      if (h.is_register_write()) {
        for (uint32_t k = 0; k < h.count; ++k) {
          if (hardware::adreno_a8xx::kernel_owned(h.reg + k)) return fail("write to a kernel-owned register");
          if (h.reg + k == hardware::adreno_a8xx::reg::gpu::kRbCcuCacheCntl && !ccu_ready()) return fail("CCU placement on a CCU that is not clean and invalidated");
          regs[h.reg + k] = p[k];
        }
      } else if (h.is_opcode()) {
        if (!packet(h.opcode, p, h.count)) return false;
      } else {
        return fail("unexpected packet type");
      }
      i += h.total_dwords();
    }
    return true;
  }

  // The end of the job: nothing may be left in the blit cache or the CCUs.
  bool finish() {
    if (blit_dirty_) return fail("stores left in the blit cache");
    if (color_ != Ccu::Invalid || depth_ != Ccu::Invalid) return fail("CCU left holding data");
    return true;
  }

 private:
  enum class Ccu : uint8_t { Invalid, Dirty, Clean };
  Ccu color_ = Ccu::Invalid, depth_ = Ccu::Invalid;
  bool blit_dirty_ = false;
  uint32_t marker_ = 0;
  uint64_t memory_base_;

  bool fail(const char* why) {
    if (!error) error = why;
    return false;
  }
  bool ccu_ready() const { return color_ == Ccu::Invalid && depth_ == Ccu::Invalid; }

  static uint32_t cpp_of(uint32_t format) {
    namespace f = hardware::adreno_a8xx::hw::a6xx_format;
    switch (format) {
      case f::kFmt6_8Uint: case f::kFmt6_8Unorm: return 1;
      case f::kFmt6_8_8_8_8Unorm: case f::kFmt6_32Float: return 4;
      case f::kFmt6_16_16_16_16Float: return 8;
      case f::kFmt6_32_32_32_32Float: return 16;
      default: return 0;
    }
  }

  bool packet(uint8_t opcode, const uint32_t* p, uint32_t count) {
    namespace op = hardware::adreno_cs::op;
    namespace ev = hardware::adreno_cs::event;
    if (opcode == op::kCpSetMarker) {
      if (count != 1) return fail("bad marker");
      marker_ = p[0];
      markers.push_back(p[0]);
      return true;
    }
    if (opcode == op::kCpEventWrite7) {
      if (count < 1) return fail("bad event");
      const uint8_t e = p[0] & 0xff;
      switch (e) {
        case ev::kCcuCleanColor: color_ = color_ == Ccu::Dirty ? Ccu::Clean : color_; return true;
        case ev::kCcuCleanDepth: depth_ = depth_ == Ccu::Dirty ? Ccu::Clean : depth_; return true;
        case ev::kCcuInvalidateColor:
          if (color_ == Ccu::Dirty) return fail("colour CCU invalidated while it holds data");
          color_ = Ccu::Invalid;
          return true;
        case ev::kCcuInvalidateDepth:
          if (depth_ == Ccu::Dirty) return fail("depth CCU invalidated while it holds data");
          depth_ = Ccu::Invalid;
          return true;
        case ev::kCcuResolveClean: blit_dirty_ = false; return true;
        case ev::kCcuResolve: return resolve();
        default: return true;
      }
    }
    if (opcode == op::kCpIndirectBuffer) {
      if (count != 3) return fail("bad IB");
      const uint64_t address = p[0] | uint64_t{p[1]} << 32;
      if (address != draw_address) return fail("unknown IB");
      return draw();
    }
    return true;
  }

  // --- checks shared by resolves and draws ---
  bool bin_size(uint32_t* w, uint32_t* h) {
    using namespace hardware::adreno_a8xx::reg::gpu;
    using hardware::adreno_a8xx::reg::kBinCntl_Binh;
    using hardware::adreno_a8xx::reg::kBinCntl_Binw;
    const uint32_t bw = kRbResolveCntl3_Binw.take(reg(kRbResolveCntl3)) << 5, bh = kRbResolveCntl3_Binh.take(reg(kRbResolveCntl3)) << 4;
    bool same = bw != 0 && bh != 0;
    for (uint32_t r : {kGrasScBinCntl, kRbCntl}) same &= (kBinCntl_Binw.take(reg(r)) << 5) == bw && (kBinCntl_Binh.take(reg(r)) << 4) == bh;
    for (uint32_t r : {kTpl1BinSize, kTpl1A2dBinSize, kSpBinSize})
      same &= (kSpBinSize_Binw.take(reg(r)) << 5) == bw && (kSpBinSize_Binh.take(reg(r)) << 4) == bh;
    for (uint32_t i = 0; i < 8; ++i)
      same &= kRbMrtGmemDimension_Width.take(reg(kRbMrtGmemDimension.at(i))) == bw && kRbMrtGmemDimension_Height.take(reg(kRbMrtGmemDimension.at(i))) == bh;
    for (uint32_t r : {kRbDepthGmemDimension, kRbStencilGmemDimension})
      same &= kRbDepthGmemDimension_Width.take(reg(r)) == bw && kRbDepthGmemDimension_Height.take(reg(r)) == bh;
    if (!same) return fail("units disagree on the bin size");
    *w = bw;
    *h = bh;
    return true;
  }

  bool window(uint32_t* x, uint32_t* y) {
    using namespace hardware::adreno_a8xx::reg::gpu;
    const uint32_t v = reg(kRbWindowOffset);
    if (reg(kRbResolveWindowOffset) != v || reg(kSpWindowOffset) != v || reg(kTpl1WindowOffset) != v) return fail("window offsets disagree");
    *x = v & 0x3fff;
    *y = (v >> 16) & 0x3fff;
    return true;
  }

  // [base, base + bytes) must stay below every cache the pass placed.
  bool gmem_range_ok(uint64_t base, uint64_t bytes) {
    using namespace hardware::adreno_a8xx::reg::gpu;
    const uint32_t ccu = reg(kRbCcuCacheCntl);
    uint64_t lowest = gmem.size();
    const uint64_t places[5] = {uint64_t{kRbCcuCacheCntl_ColorOffset.take(ccu)} << 12, uint64_t{kRbCcuCacheCntl_DepthOffset.take(ccu)} << 12,
                                reg(kVpcAttrBufGmemBase), reg(kVpcPosBufGmemBase), reg(kVpcBvPosBufGmemBase)};
    for (uint64_t pl : places) lowest = pl < lowest ? pl : lowest;
    if (ccu == 0 || base + bytes > lowest) return fail("bin buffer overlaps the GMEM caches");
    return true;
  }

  bool uses_gmem_marker(uint32_t mode) const { return (marker_ & 0x1ff) == (mode | 0x80); }

  bool resolve() {
    using namespace hardware::adreno_a8xx::reg::gpu;
    namespace bt = hardware::adreno_a8xx::hw::a6xx_blit_event_type;
    namespace mk = hardware::adreno_cs::enums::a6xx_marker;
    const uint32_t opr = reg(kRbResolveOperation);
    const uint32_t type = kRbResolveOperation_Type.take(opr);
    if (type == bt::kBlitEventStore) {
      if (!uses_gmem_marker(mk::kRm6BinResolve)) return fail("store outside RM6_BIN_RESOLVE with USES_GMEM");
    } else if (type == bt::kBlitEventLoad || type == bt::kBlitEventClear) {
      if (!uses_gmem_marker(mk::kRm6BinRenderStart)) return fail("load or clear outside RM6_BIN_RENDER_START with USES_GMEM");
    } else {
      return fail("resolve type not modelled");
    }
    uint32_t bw, bh, wx, wy;
    if (!bin_size(&bw, &bh) || !window(&wx, &wy)) return false;
    const uint32_t info = reg(kRbResolveSystemBufferInfo);
    const uint32_t cpp = cpp_of(kRbResolveSystemBufferInfo_ColorFormat.take(info));
    if (cpp == 0) return fail("resolve format not modelled");
    const uint32_t gbase = reg(kRbResolveGmemBufferBase);
    if (!gmem_range_ok(gbase, uint64_t{bw} * bh * cpp)) return false;
    const uint64_t sys = reg(kRbResolveSystemBufferBase) | uint64_t{reg(kRbResolveSystemBufferBase + 1)} << 32;
    const uint32_t pitch = reg(kRbResolveSystemBufferPitch);
    const uint32_t s0 = reg(kRbResolveCntl1), s1 = reg(kRbResolveCntl2);
    const uint32_t sx0 = s0 & 0x3fff, sy0 = (s0 >> 16) & 0x3fff, sx1 = s1 & 0x3fff, sy1 = (s1 >> 16) & 0x3fff;
    const bool depth = kRbResolveOperation_Depth.take(opr) != 0;
    for (uint32_t y = wy; y < wy + bh; ++y) {
      for (uint32_t x = wx; x < wx + bw; ++x) {
        if (x < sx0 || x > sx1 || y < sy0 || y > sy1) continue;
        uint8_t* g = gmem.data() + gbase + (uint64_t{y - wy} * bw + (x - wx)) * cpp;
        if (type == bt::kBlitEventClear) {
          if (kRbResolveOperation_ClearMask.take(opr) == 0) continue;
          uint32_t dw[4];
          for (uint32_t k = 0; k < 4; ++k) dw[k] = reg(kRbResolveClearColorDw0 + k);
          memcpy(g, dw, cpp);
          continue;
        }
        const uint64_t a = sys + uint64_t{y} * pitch + uint64_t{x} * cpp;
        if (a < memory_base_ || a + cpp > memory_base_ + memory.size()) return fail("resolve outside system memory");
        if (type == bt::kBlitEventLoad) memcpy(g, at(a), cpp);
        else memcpy(at(a), g, cpp);
      }
    }
    if (type == bt::kBlitEventStore) {
      blit_dirty_ = true;
      ++stores;
    } else {
      // Loads and clears go into the CCU's GMEM side.
      (depth ? depth_ : color_) = Ccu::Dirty;
      ++(type == bt::kBlitEventLoad ? loads : clears);
    }
    return true;
  }

  bool draw() {
    using namespace hardware::adreno_a8xx::reg::gpu;
    namespace mk = hardware::adreno_cs::enums::a6xx_marker;
    if (!uses_gmem_marker(mk::kRm6BinRenderStart)) return fail("draw outside RM6_BIN_RENDER_START with USES_GMEM");
    uint32_t bw, bh, wx, wy;
    if (!bin_size(&bw, &bh) || !window(&wx, &wy)) return false;
    const uint32_t tl = reg(kGrasScWindowScissorTl), br = reg(kGrasScWindowScissorBr);
    const uint32_t x0 = tl & 0x3fff, y0 = (tl >> 16) & 0x3fff, x1 = br & 0x3fff, y1 = (br >> 16) & 0x3fff;
    if (x0 < wx || y0 < wy || x1 >= wx + bw || y1 >= wy + bh) return fail("window scissor outside the bin");
    const uint32_t mrt_w = kRbMrtGmemDimension_Width.take(reg(kRbMrtGmemDimension.at(0)));
    const uint32_t depth_w = kRbDepthGmemDimension_Width.take(reg(kRbDepthGmemDimension));
    const uint32_t ccpp = cpp_of(kRbMrtBufInfo_ColorFormat.take(reg(kRbMrtBufInfo.at(0))));
    const bool has_depth = kRbDepthBufferInfo_DepthFormat.take(reg(kRbDepthBufferInfo)) != 0;
    const uint32_t cbase = reg(kRbMrtBaseGmem.at(0)), dbase = reg(kRbDepthGmemBase);
    if (ccpp == 0 || !gmem_range_ok(cbase, uint64_t{bw} * bh * ccpp) || (has_depth && !gmem_range_ok(dbase, uint64_t{bw} * bh * 4))) return false;
    for (uint32_t y = y0; y <= y1; ++y) {
      for (uint32_t x = x0; x <= x1; ++x) {
        if (x < draw_rect.x0 || x > draw_rect.x1 || y < draw_rect.y0 || y > draw_rect.y1) continue;
        const uint32_t c = draw_color ? draw_color(x, y) : 0;
        memcpy(gmem.data() + cbase + (uint64_t{y - wy} * mrt_w + (x - wx)) * ccpp, &c, ccpp < 4 ? ccpp : 4);
        if (has_depth) memcpy(gmem.data() + dbase + (uint64_t{y - wy} * depth_w + (x - wx)) * 4, &draw_depth, 4);
      }
    }
    color_ = Ccu::Dirty;
    depth_ = has_depth ? Ccu::Dirty : depth_;
    ++draws_run;
    return true;
  }
};

}  // namespace drivertest
