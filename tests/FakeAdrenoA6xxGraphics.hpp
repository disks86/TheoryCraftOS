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

// A model of the A6xx CP, RB and 2D engine as far as AdrenoA6xxGraphicsDevice's jobs need them, for its tests: the queue the device runs
// jobs on (IAdrenoA6xxGdQueue over drivertest::FakeAdrenoGmuGpuMemory). A job is read from GPU memory and walked: register writes go to a
// register file, CP_INDIRECT_BUFFER is followed, CP_SET_DRAW_STATE binds groups, CP_SET_MARKER sets the render mode, a draw records the
// registers the bound groups set (each group applied in the modes its BINNING/GMEM/SYSMEM bits name), CCU_RESOLVE loads, clears and stores
// between a GMEM array and the system surfaces the test registered (linear or TILE6_3 through the unit's tiled_offset), CP_BLIT fills a
// system surface, and CP_COND_WRITE5 may report a VSC overflow once. Draws do not shade: pixels come only from clears and loads.
// Anything malformed (an address outside every buffer, an unknown surface, an IB loop) counts as an error.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormatTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxResolve.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"

namespace fakeadreno6 {

namespace a6 = hardware::adreno_a6xx;
namespace cs = hardware::adreno_cs;

struct Surface {
  uint8_t tile_mode = 0;
  uint32_t cpp = 4;
  uint32_t pitch = 0;                 // linear
  a6::TileAddressing tiles{};         // TILE6_3
};

struct DrawRecord {
  uint32_t mode = 0;                  // the marker mode at the draw
  std::map<uint32_t, uint32_t> regs;  // the registers after the groups of that mode were applied
  std::vector<uint32_t> payload;      // CP_DRAW_INDX_OFFSET
};

class FakeGraphicsQueue final : public a6::IAdrenoA6xxGdQueue {
 public:
  drivertest::FakeAdrenoGmuGpuMemory memory_;
  std::map<uint64_t, Surface> surfaces;   // by base address
  std::vector<uint8_t> gmem = std::vector<uint8_t>(1u << 21, 0xcd);
  std::vector<DrawRecord> draws;
  uint32_t jobs = 0, errors = 0, resolves = 0, blits = 0, cleans = 0, invalidates = 0;
  uint32_t loads = 0, clears = 0, stores = 0;
  bool fail_run = false;
  uint32_t overflow_jobs = 0;             // the next jobs that report a draw-stream overflow at their first check

  hardware::adreno_gmu::IAdrenoGmuGpuMemory& memory() override { return memory_; }
  void clean(ConstByteView) override { ++cleans; }
  void invalidate(ConstByteView) override { ++invalidates; }

  bool run(uint64_t address, uint32_t dwords) override {
    if (fail_run) return false;
    ++jobs;
    regs_.clear();
    groups_.clear();
    mode_ = 0;
    overflow_written_ = overflow_jobs == 0;
    if (overflow_jobs != 0) --overflow_jobs;
    walk(address, dwords, 0);
    return true;
  }

  // GPU memory access: false outside every buffer.
  uint8_t* at(uint64_t address, uint64_t bytes) {
    auto it = memory_.buffers.upper_bound(address);
    if (it == memory_.buffers.begin()) return nullptr;
    --it;
    const uint64_t offset = address - it->first;
    if (offset > it->second.size() || bytes > it->second.size() - offset) return nullptr;
    return it->second.data() + offset;
  }
  bool read32(uint64_t address, uint32_t* out) {
    const uint8_t* p = at(address, 4);
    if (!p) return false;
    *out = uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
    return true;
  }
  void write32(uint64_t address, uint32_t v) {
    uint8_t* p = at(address, 4);
    if (!p) {
      ++errors;
      return;
    }
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
  }
  uint32_t reg(uint32_t r) const {
    auto it = regs_.find(r);
    return it == regs_.end() ? 0 : it->second;
  }
  // The byte offset of pixel (x, y) of `s`.
  static uint64_t pixel(const Surface& s, uint32_t x, uint32_t y) {
    if (s.tile_mode == a6::kTile6_3) return a6::tiled_offset(s.tiles, x, y);
    return uint64_t{y} * s.pitch + uint64_t{x} * s.cpp;
  }

 private:
  std::map<uint32_t, uint32_t> regs_;
  struct Group {
    uint32_t flags = 0;
    uint64_t address = 0;
    uint32_t dwords = 0;
  };
  std::map<uint8_t, Group> groups_;
  uint32_t mode_ = 0;
  bool overflow_written_ = true;

  uint64_t reg64(uint32_t r) const { return uint64_t{reg(r)} | uint64_t{reg(r + 1)} << 32; }

  void walk(uint64_t address, uint32_t dwords, uint32_t depth) {
    if (depth > 4) {
      ++errors;
      return;
    }
    std::vector<uint32_t> w(dwords);
    for (uint32_t i = 0; i < dwords; ++i) {
      if (!read32(address + uint64_t{i} * 4, &w[i])) {
        ++errors;
        return;
      }
    }
    for (uint32_t i = 0; i < dwords;) {
      const cs::PacketHeader h = cs::decode_header(cs::Generation::A6xx, w[i]);
      if (!h.ok() || h.count > dwords - i - 1) {
        ++errors;
        return;
      }
      const uint32_t* p = w.data() + i + 1;
      if (h.type == cs::PacketType::Type4) {
        for (uint32_t k = 0; k < h.count; ++k) regs_[h.reg + k] = p[k];
      } else if (h.type == cs::PacketType::Type7) {
        packet(h.opcode, std::vector<uint32_t>(p, p + h.count), depth);
      } else {
        ++errors;
        return;
      }
      i += 1 + h.count;
    }
  }

  void packet(uint8_t opcode, const std::vector<uint32_t>& p, uint32_t depth) {
    switch (opcode) {
      case cs::op::kCpIndirectBuffer:
        if (p.size() != 3) return void(++errors);
        walk(uint64_t{p[0]} | uint64_t{p[1]} << 32, p[2] & 0xfffff, depth + 1);
        return;
      case cs::op::kCpSetMarker:
        if (!p.empty()) mode_ = p[0] & 0xf;
        return;
      case cs::op::kCpSetDrawState: {
        const ArrayView<const uint32_t> payload(p.data(), p.size());
        for (uint32_t g = 0; g * 3 < p.size(); ++g) {
          const Optional<cs::DrawStateGroup> d = cs::decode_draw_state_group(payload, g, cs::Generation::A6xx, 32);
          if (!d.has_value()) return void(++errors);
          if (d->flags & cs::kDrawStateFlagDisableAll) {
            groups_.clear();
          } else if (d->flags & cs::kDrawStateFlagDisable) {
            groups_.erase(d->id);
          } else {
            groups_[d->id] = Group{d->flags, d->address, d->dwords};
          }
        }
        return;
      }
      case cs::op::kCpDrawIndxOffset: draw(p, depth); return;
      case cs::op::kCpEventWrite:
        if (!p.empty() && (p[0] & 0xff) == static_cast<uint32_t>(a6::Event::CcuResolve)) resolve();
        return;
      case cs::op::kCpBlit: blit(); return;
      case cs::op::kCpCondWrite5:
        // The first overflow check of a job told to overflow writes its value (the draw stream at the current pitch).
        if (p.size() == 8 && !overflow_written_) {
          overflow_written_ = true;
          write32(uint64_t{p[5]} | uint64_t{p[6]} << 32, p[7]);
        }
        return;
      default: return;
    }
  }

  void draw(const std::vector<uint32_t>& p, uint32_t depth) {
    // The groups of this mode applied over the register file (the CP replays them before the draw).
    const uint32_t bit = mode_ == 2 ? cs::kDrawStateFlagBinning : mode_ == 1 ? cs::kDrawStateFlagSysmem : cs::kDrawStateFlagGmem;
    const uint32_t all = cs::kDrawStateFlagBinning | cs::kDrawStateFlagGmem | cs::kDrawStateFlagSysmem;
    for (const auto& g : groups_) {
      if ((g.second.flags & all) != 0 && (g.second.flags & bit) == 0) continue;
      walk(g.second.address, g.second.dwords, depth + 1);
    }
    DrawRecord r;
    r.mode = mode_;
    r.regs = regs_;
    r.payload = p;
    draws.push_back(r);
  }

  uint32_t gmem_cpp(uint32_t format) const { return format == a6::formats::fmt6::k8_UINT ? 1 : 4; }

  void resolve() {
    using namespace a6::reg::gpu;
    ++resolves;
    const uint32_t op = reg(kRbResolveOperation);
    const uint32_t type = kRbResolveOperation_Type.take(op), mask = kRbResolveOperation_ClearMask.take(op);
    const uint32_t info = reg(kRbResolveSystemBufferInfo);
    const uint32_t format = kRbResolveSystemBufferInfo_ColorFormat.take(info), swap = kRbResolveSystemBufferInfo_ColorSwap.take(info);
    const uint32_t gbase = kRbResolveGmemBufferBase_Value.take(reg(kRbResolveGmemBufferBase)) << kRbResolveGmemBufferBase_ValueShr;
    const uint32_t c3 = reg(kRbResolveCntl3);
    const uint32_t bw = kRbResolveCntl3_Binw.take(c3) << kRbResolveCntl3_BinwShr, bh = kRbResolveCntl3_Binh.take(c3) << kRbResolveCntl3_BinhShr;
    const uint32_t win = reg(kRbResolveWindowOffset);
    const uint32_t wx = kRbResolveWindowOffset_X.take(win), wy = kRbResolveWindowOffset_Y.take(win);
    const uint32_t c2 = reg(kRbResolveCntl2);
    const uint32_t ex = kRbResolveCntl2_X.take(c2), ey = kRbResolveCntl2_Y.take(c2);
    // A clear carries no format, so the model keeps 4 bytes per GMEM pixel for every buffer (a clear writes the whole clear dword, loads and
    // stores move the surface's bytes). The stencil buffer is the last of a bin, so its wider footprint overlaps nothing.
    const bool clearing = type == static_cast<uint32_t>(a6::ResolveType::Clear);
    if (!clearing && gmem_cpp(format) == 0) return void(++errors);
    if (clearing && mask == 0) return void(++errors);
    if (bw == 0 || bh == 0) return void(++errors);
    const uint64_t base = reg64(kRbResolveSystemBufferBase);
    Surface* s = nullptr;
    if (!clearing) {
      auto it = surfaces.find(base);
      if (it == surfaces.end() || it->second.tile_mode != kRbResolveSystemBufferInfo_TileMode.take(info)) return void(++errors);
      s = &it->second;
      if (s->tile_mode == a6::kTile6Linear && s->pitch != kRbResolveSystemBufferPitch_Value.take(reg(kRbResolveSystemBufferPitch)) << 6)
        return void(++errors);
    }
    const uint32_t clear0 = reg(kRbResolveClearColorDw0);
    clears += clearing;
    loads += type == static_cast<uint32_t>(a6::ResolveType::Load);
    stores += type == static_cast<uint32_t>(a6::ResolveType::Store);
    for (uint32_t ly = 0; ly < bh; ++ly) {
      for (uint32_t lx = 0; lx < bw; ++lx) {
        const uint32_t x = wx + lx, y = wy + ly;
        if (x > ex || y > ey) continue;
        const uint32_t pc = clearing ? 4 : s->cpp;
        const uint64_t g = gbase + (uint64_t{ly} * bw + lx) * 4;
        if (g + 4 > gmem.size()) return void(++errors);
        if (clearing) {
          for (uint32_t b = 0; b < 4; ++b) gmem[g + b] = static_cast<uint8_t>(clear0 >> (8 * b));
          continue;
        }
        uint8_t* m = at(base + pixel(*s, x, y), pc);
        if (!m) continue;   // the aligned blit extent past the surface's last row
        uint8_t px[4];
        if (type == static_cast<uint32_t>(a6::ResolveType::Load)) {
          for (uint32_t b = 0; b < pc; ++b) px[b] = m[b];
          if (pc == 4 && swap == a6::formats::swap::kWXYZ) std::swap(px[0], px[2]);
          for (uint32_t b = 0; b < pc; ++b) gmem[g + b] = px[b];
        } else {
          for (uint32_t b = 0; b < pc; ++b) px[b] = gmem[g + b];
          if (pc == 4 && swap == a6::formats::swap::kWXYZ) std::swap(px[0], px[2]);
          for (uint32_t b = 0; b < pc; ++b) m[b] = px[b];
        }
      }
    }
  }

  void blit() {
    using namespace a6::reg::gpu;
    ++blits;
    const uint32_t info = reg(kRbA2dDestBufferInfo);
    const uint32_t format = kRbA2dDestBufferInfo_ColorFormat.take(info), swap = kRbA2dDestBufferInfo_ColorSwap.take(info);
    const uint64_t base = reg64(kRbA2dDestBufferBase);
    auto it = surfaces.find(base);
    if (it == surfaces.end() || it->second.tile_mode != kRbA2dDestBufferInfo_TileMode.take(info)) return void(++errors);
    const Surface& s = it->second;
    const uint32_t tl = reg(kGrasA2dDestTl), br = reg(kGrasA2dDestBr);
    uint8_t px[4];
    if (format == a6::formats::fmt6::k8_8_8_8_UNORM) {
      for (uint32_t c = 0; c < 4; ++c) px[c] = static_cast<uint8_t>(reg(kRbA2dClearColorDw0 + c));
      if (swap == a6::formats::swap::kWXYZ) std::swap(px[0], px[2]);
    } else {
      const uint32_t v = reg(kRbA2dClearColorDw0);
      for (uint32_t c = 0; c < 4; ++c) px[c] = static_cast<uint8_t>(v >> (8 * c));
    }
    for (uint32_t y = kGrasA2dDestTl_Y.take(tl); y <= kGrasA2dDestBr_Y.take(br); ++y) {
      for (uint32_t x = kGrasA2dDestTl_X.take(tl); x <= kGrasA2dDestBr_X.take(br); ++x) {
        uint8_t* m = at(base + pixel(s, x, y), s.cpp);
        if (!m) return void(++errors);
        for (uint32_t b = 0; b < s.cpp; ++b) m[b] = px[b];
      }
    }
  }
};

}  // namespace fakeadreno6
