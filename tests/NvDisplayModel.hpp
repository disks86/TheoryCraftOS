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

// The display engine model of the NVIDIA display host tests (NvDisplayTest, NvidiaSecondaryGpuTest): registers (ownership handshake, channel
// control, the user areas' PUT/GET, the readback of assembly and armed state, the supervisor) and memory (the model fetches the push buffers
// from the fake video memory and decodes methods and data as EVO does, looks context DMA handles up through the RAMHT in the instance memory
// and writes notifiers where the context DMA points); on Volta+ (c37d/c57d/c67d) the window channels (chid 1 + w, user 0x690000 + w * 0x1000)
// and their immediate channels (c37b: chid 33 + w, user 0x690000 + (32 + w) * 0x1000), the 8 KiB RAMHT and the supervisor at 0x611c30 /
// 0x611860 / 0x6107ac / 0x6107a8; a pixel clock, a GPIO and a DisplayPort sink that record what they are asked. The
// register and method numbers are typed in here separately from NvDisplayHw.hpp, as literals read out of the nouveau module of Linux 7.2 (for
// the takeover's part: nv50/gf119/gp102/gv100/tu102_disp*, the dmaobj binds, dispnv50's core, window and immediate pushes). What the engine
// does with them is this model's idea of it: nouveau says what is written, not how the hardware answers.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplayMode.hpp"

using namespace hardware;
using namespace hardware::nv;

namespace {

constexpr uint64_t kVramBytes = 32ull << 20;
constexpr uint64_t kFirstAllocation = 8ull << 20;    // below it: the firmware's framebuffer(s)

struct FakeMemory final : INvMemory {
  std::vector<uint8_t> vram = std::vector<uint8_t>(kVramBytes, 0);
  uint64_t next = kFirstAllocation;
  bool fail = false;
  int allocations = 0, releases = 0, flushes = 0;
  std::vector<uint64_t> released;
  GpuMemory allocate(MemoryTarget target, uint64_t bytes, uint64_t alignment) override {
    if (fail || target != MemoryTarget::Vram) return GpuMemory();
    const uint64_t at = (next + alignment - 1) & ~(alignment - 1);
    if (at + bytes > vram.size()) return GpuMemory();
    next = at + bytes;
    memset(vram.data() + at, 0, bytes);
    ++allocations;
    GpuMemory m;
    m.gpu_address = at;
    m.bytes = bytes;
    m.target = target;
    m.cpu = ByteView(vram.data() + at, bytes);
    return m;
  }
  void release(GpuMemory& memory) override {
    ++releases;
    released.push_back(memory.gpu_address);
    memory = GpuMemory();
  }
  void flush(const GpuMemory&) override { ++flushes; }
  uint64_t vram_bytes() const override { return kVramBytes; }
  uint32_t rd(uint64_t a) const { uint32_t v; memcpy(&v, vram.data() + a, 4); return v; }
  void wr(uint64_t a, uint32_t v) { memcpy(vram.data() + a, &v, 4); }
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// The display engine model
// ---------------------------------------------------------------------------------------------------------------------------------------
struct Model final : INvRegisters {
  DisplayClass cls;
  FakeMemory& mem;
  std::map<uint32_t, uint32_t> regs;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  struct Chan {
    std::map<uint32_t, uint32_t> assy, arm;
    uint32_t put = 0, get = 0;
    std::vector<std::pair<uint32_t, uint32_t>> methods;   // decoded, in order
    uint32_t updates = 0, jumps = 0;
  };
  Chan core;
  Chan win[40];                           // 0..31 the window channels, 32 + w the window immediate channel of window w
  static constexpr uint32_t kWimm = 32;
  // behaviour
  bool vbios_never_releases = false, never_start = false, never_fetch = false, never_notify = false, never_latch = false;
  bool sor_power_stuck = false;           // a SOR never reports its power change done
  bool raster_stopped = false;            // the heads' raster does not advance
  bool raster_stops_after_update = false;
  bool assembly_lost = false;             // starting the core (Volta+: a window) channel resets its assembly state
  bool pascal_gp102 = false;              // GP102..GP108: the core channel's push registers are at 0x611494
  uint64_t bar1_shift = 0;                // what the CPU writes at a VRAM address X lands at X + this as far as the engine is concerned
  uint32_t raster = 0;
  uint32_t ctxdma_word0 = 0;              // of the last context DMA an image was looked up through
  bool supervisor = true;                 // GF119: a mode set UPDATE goes through supervisor stages 1..3
  // results
  int errors = 0;
  uint64_t scanout[8] = {};               // per head: the VRAM address the armed ISO + offset resolves to (~0 unknown)
  uint64_t window_scanout[32] = {};
  uint32_t super_stage = 0;               // 0 none, 1..3 the stage waiting for its ack
  bool super_commit_notify = false;
  uint64_t super_notify_at = 0;
  uint32_t super_acks = 0;

  Model(DisplayClass c, FakeMemory& m) : cls(c), mem(m) {
    for (auto& s : scanout) s = ~0ull;
    for (auto& s : window_scanout) s = ~0ull;
    switch (cls) {
      case DisplayClass::Nv50:
        regs[0x610184] = 0x03000000;      // two SORs
        regs[0x610024] = 0x100;           // the VBIOS owns the display
        regs[0x6194e8] = 0x3;
        break;
      case DisplayClass::Gf119:
        regs[0x022448] = 4;
        regs[0x612004] = 0x0f | 0x10 | 0x0f00;   // four heads, a DAC, four SORs
        regs[0x6100ac] = 0x100;
        regs[0x000000] = 0x0e4000a1;      // PMC_BOOT_0: GK104 (the SOR's registers depend on the chip; a test of another sets its own)
        regs[0x6194e8] = 0x3;
        break;
      default:
        regs[0x610074] = 4 | 4 << 8 | 8 << 20;
        regs[0x610060] = 0x0f | 0x0f00;
        regs[0x610064] = 0xff;
        regs[0x6254e8] = 0x3;
        regs[0x610068] = 0x1234;
        break;
    }
  }

  bool pre() const { return cls == DisplayClass::Nv50 || cls == DisplayClass::Gf119; }

  // NV50's per-method state registers (assembly; armed = +4), head stride 0x540
  static uint32_t nv50_state(uint32_t method) {
    switch (method) {
      case 0x0860: return 0x610a84;
      case 0x0868: return 0x610b18;
      case 0x086c: return 0x610b20;
      case 0x0870: return 0x610ac8;
      case 0x0874: return 0x610a38;
      case 0x08c0: return 0x610b28;
      case 0x0840: return 0x610a24;
      case 0x0880: return 0x610a58;
      case 0x0814: return 0x610af8;
      case 0x0804: return 0x610ad0;
      default: return 0;
    }
  }

  uint64_t delayed_us = 0;
  void delay_us(uint32_t us) override { delayed_us += us; }

  uint32_t read32(uint32_t off) override {
    if (off >= 0x700000 && off < 0x800000) {   // PRAMIN
      const uint64_t a = (uint64_t{regs[0x001700]} << 16) + (off - 0x700000) - bar1_shift;
      return a + 4 <= mem.vram.size() ? mem.rd(a) : 0xffffffffu;
    }
    for (uint32_t h = 0; h < 4; ++h)
      if (off == (pre() ? 0x616340u : 0x616330u) + h * 0x800) return 0x00050000 | (raster_stopped ? raster : (raster = (raster + 1) % 806));
    if (cls == DisplayClass::Nv50) {
      for (uint32_t h = 0; h < 2; ++h)
        for (uint32_t m = 0x0800; m < 0x0900; m += 4) {
          const uint32_t reg = nv50_state(m);
          if (!reg) continue;
          if (off == reg + h * 0x540) return value(core.assy, m + h * 0x400);
          if (off == reg + h * 0x540 + 4) return value(core.arm, m + h * 0x400);
        }
      if (off == 0x640000) return core.put;
      if (off == 0x640004) return core.get;
    } else if (cls == DisplayClass::Gf119) {
      if (off == 0x640000) return core.put;
      if (off == 0x640004) return core.get;
      if (off >= 0x640000 && off < 0x660000) return value(core.arm, off - 0x640000);
      if (off >= 0x660000 && off < 0x680000) return value(core.assy, off - 0x660000);
    } else {
      if (off == 0x680000) return core.put;
      if (off == 0x680004) return core.get;
      if (off >= 0x680000 && off < 0x688000) return value(core.assy, off - 0x680000);
      if (off >= 0x688000 && off < 0x690000) return value(core.arm, off - 0x688000);
      if (off >= 0x690000 && off < 0x690000 + 40 * 0x1000) {
        Chan& w = win[(off - 0x690000) / 0x1000];
        const uint32_t rel = off & 0xfff;
        if (rel == 0) return w.put;
        if (rel == 4) return w.get;
        return rel < 0x800 ? value(w.assy, rel) : value(w.arm, rel - 0x800);
      }
    }
    auto it = regs.find(off);
    return it == regs.end() ? 0 : it->second;
  }
  static uint32_t value(const std::map<uint32_t, uint32_t>& m, uint32_t k) {
    auto it = m.find(k);
    return it == m.end() ? 0 : it->second;
  }

  void write32(uint32_t off, uint32_t v) override {
    writes.push_back({off, v});
    // ownership
    if ((cls == DisplayClass::Nv50 && off == 0x610024) || (cls == DisplayClass::Gf119 && off == 0x6100ac)) {
      if (v & 0x100) regs[off] &= ~0x100u;
      regs[off] &= ~(v & 0x7);           // the supervisor status bits are cleared by writing them
      return;
    }
    if (off == 0x6194e8 || off == 0x6254e8) {
      regs[off] = v;
      if (!(v & 1) && !vbios_never_releases) regs[off] &= ~2u;
      return;
    }
    // channel control
    const uint32_t core_ctrl = cls == DisplayClass::Nv50 ? 0x610200 : 0x610490;
    if (pre() && off == core_ctrl) {
      if ((v & 3) == 3 && assembly_lost) core.assy.clear();
      regs[off] = (v & 3) == 3 ? (never_start ? (v | 0x80000000) : (v & ~0x80000000u)) : v;
      return;
    }
    // Volta+: the control words at 0x6104e0 + channel * 4; up with 0x13; idle in 0x610630 (the core) and 0x610660 + channel * 4
    if (!pre() && off >= 0x6104e0 && off < 0x6104e0 + 41 * 4) {
      const uint32_t c = (off - 0x6104e0) / 4;
      if (regs[off] & 0x10 ? (v & 0x10) == 0 && (v & 2) == 0 : (v & 0x10) == 0 && (regs[off] & 2) && regs[0x610630 + (c ? 0x30 + c * 4 : 0)] == 0) ++errors;
      regs[off] = v;
      const uint32_t status = c == 0 ? 0x610630 : 0x610660 + c * 4;
      if (!never_start) regs[status] = c == 0 ? 0xb0000 : 0x40000;
      if (v == 0x13 && assembly_lost && c != 0) win[c - 1].assy.clear();
      return;
    }
    // PUT
    if (pre() && off == 0x640000) {
      // (written while the channel is being set up again, PUT-enable on but not started: the channel's pointers start over, GET with PUT)
      const uint32_t ctrl = regs[cls == DisplayClass::Nv50 ? 0x610200 : 0x610490];
      if ((ctrl & 0x10) && (ctrl & 3) != 3) { core.put = core.get = v; return; }
      core.put = v;
      process(core, push_address(0), false, 0);
      return;
    }
    // (Volta+: PUT written while the channel is not enabled, as *_init does before starting it: the pointers start over, GET with PUT)
    if (!pre() && off == 0x680000) {
      if (!(regs[0x6104e0] & 2)) {
        if (!(regs[0x6104e0] & 0x10)) ++errors;         // PUT is written with PUT enabled only
        core.put = core.get = v; return; }
      core.put = v;
      process(core, push_address(0), false, 0);
      return;
    }
    if (!pre() && off >= 0x690000 && off < 0x690000 + 40 * 0x1000 && (off & 0xfff) == 0) {
      const uint32_t w = (off - 0x690000) / 0x1000;
      if (!(regs[0x6104e0 + (1 + w) * 4] & 2)) {
        if (!(regs[0x6104e0 + (1 + w) * 4] & 0x10)) ++errors;
        win[w].put = win[w].get = v; return; }
      win[w].put = v;
      process(win[w], push_address(1 + w), true, w);
      return;
    }
    // SOR power (nv50_sor_power: 0x61c004, bit 31 pending, then 0x61c030 bit 28 busy): at once, unless the test says never
    if (off >= 0x61c004 && off < 0x61c004 + 8 * 0x800 && (off - 0x61c004) % 0x800 == 0) { regs[off] = sor_power_stuck ? v : v & ~0x80000000u; return; }
    // DP lane power: the change takes effect at once
    if (off >= 0x61c034 && off < 0x61c034 + 8 * 0x800 && (off - 0x61c034) % 0x800 == 0) { regs[off] = v & ~0x80000000u; return; }
    // Volta+: the supervisor's pending bits are cleared through 0x611860
    if (!pre() && off == 0x611860) { regs[0x611c30] &= ~(v & 7); return; }
    // the supervisor's final handshake (GF119: 0x6101d0, its status 0x6100ac and masks 0x6101d4 + h * 0x800; Volta+: 0x6107a8, 0x611c30, 0x6107ac + h * 4)
    if (((cls == DisplayClass::Gf119 && off == 0x6101d0) || (!pre() && off == 0x6107a8)) && v == 0x80000000 && super_stage) {
      ++super_acks;
      if (super_stage < 3) {
        ++super_stage;
        regs[pre() ? 0x6100ac : 0x611c30] |= 1u << (super_stage - 1);
        for (uint32_t h = 0; h < 4; ++h) regs[mask_reg(h)] = pending_masks[h];
      } else {
        super_stage = 0;
        commit(core, false, 0);
        if (super_commit_notify) notify_at(super_notify_at, !pre());
      }
      return;
    }
    regs[off] = v;
  }

  uint32_t pending_masks[4] = {};
  uint32_t mask_reg(uint32_t head) const { return pre() ? 0x6101d4 + head * 0x800 : 0x6107ac + head * 4; }

  uint64_t push_address(uint32_t chid) {
    uint32_t v = 0;
    if (cls == DisplayClass::Nv50) v = regs[0x610204];
    else if (cls == DisplayClass::Gf119) v = regs[pascal_gp102 ? 0x611494 : 0x610494];
    else v = regs[0x610b24 + chid * 0x10];
    return uint64_t{v & ~3u} << 8;
  }

  void process(Chan& c, uint64_t push, bool window, uint32_t w) {
    if (never_fetch) return;
    uint32_t guard = 0;
    while (c.get != c.put && ++guard < 100000) {
      const uint32_t header = mem.rd(push + c.get);
      // before Volta the last 12 words of the push buffer, and the word for the jump, are not to be used
      if (c.get / 4 > (pre() ? 0x3f3u : 0x3ffu)) ++errors;
      if (header == 0x20000000) { c.get = 0; ++c.jumps; continue; }
      const uint32_t count = (header >> 18) & 0x7ff, method = header & 0xfffc;
      if (count == 0 || (header & 0xe0000000)) { ++errors; c.get = c.put; return; }
      for (uint32_t i = 0; i < count; ++i) apply(c, method + i * 4, mem.rd(push + c.get + 4 + i * 4), window, w);
      c.get += 4 + count * 4;
    }
  }

  // RAMHT lookup as the hardware does it, with the model's own hash and context decoding
  bool resolve(uint32_t chid, uint32_t handle, uint64_t* start, uint64_t* limit) {
    uint64_t inst = 0;
    if (pre()) inst = uint64_t{regs[0x610010] & ~0xfu} << 8;
    else inst = uint64_t{regs[0x610014]} << 16;
    const uint32_t bits = pre() ? 9 : 10, entries = 1u << bits;   // 4 KiB / 8 KiB of 8-byte entries
    uint32_t hash = 0;
    for (uint32_t h = handle; h; h >>= bits) hash ^= h & (entries - 1);
    hash ^= chid << (bits - 4);
    hash &= entries - 1;
    for (uint32_t i = 0; i < entries; ++i) {
      const uint32_t slot = (hash + i) & (entries - 1);
      const uint32_t hd = mem.rd(inst + slot * 8), ctx = mem.rd(inst + slot * 8 + 4);
      if (ctx == 0) return false;
      uint32_t c_chid = 0, object = 0;
      if (cls == DisplayClass::Nv50) { c_chid = ctx >> 28; object = (ctx >> 10) & 0x3ffff; if ((ctx & 0xf) != c_chid) ++errors; }
      else if (cls == DisplayClass::Gf119) { c_chid = ctx >> 27; object = (ctx >> 9) & 0x3ffff; if (!(ctx & 1)) ++errors; }
      else { c_chid = ctx >> 25; object = (ctx >> 9) & 0xffff; if (!(ctx & 0x40)) ++errors; }
      if (hd != handle || c_chid != chid) continue;
      const uint64_t o = inst + object;
      // (the layouts: nv50_dmaobj_bind, gf119_dmaobj_bind, gv100_dmaobj_bind)
      const uint32_t w0 = mem.rd(o), w1 = mem.rd(o + 4), w2 = mem.rd(o + 8), w3 = mem.rd(o + 12), w4 = mem.rd(o + 16);
      ctxdma_word0 = w0;
      if (cls == DisplayClass::Nv50) {
        if (w0 != 0x0019003d && w0 != 0x0009003d) { ++errors; return false; }
        if (mem.rd(o + 20) != ctxdma_word5(w0)) ++errors;
        *start = w2 | uint64_t{w3 & 0xff} << 32;
        *limit = w1 | uint64_t{w3 >> 24} << 32;
      } else if (cls == DisplayClass::Gf119) {
        if (w0 != 0x49 && w0 != 0x09) { ++errors; return false; }
        *start = uint64_t{w1} << 8;
        *limit = uint64_t{w2} << 8 | 0xff;
      } else {
        if (w0 != 0x45 && w0 != 0x05) { ++errors; return false; }
        *start = (w1 | uint64_t{w2} << 32) << 8;
        *limit = ((w3 | uint64_t{w4} << 32) << 8) | 0xff;
      }
      return true;
    }
    return false;
  }

  bool fermi = false;                     // GF100..GF110: Tesla's display with Fermi's DMA objects
  uint32_t ctxdma_word5(uint32_t word0) const { return !fermi ? 0x00010000 : word0 & 0x00100000 ? 0x00020000 : 0; }

  // EVO: bit 0. NVDisplay: FINISHED (2) for the core channel, BEGUN (1) for a window, whose image is only then on the screen.
  void notify_at(uint64_t address, bool c37, bool window = false) {
    if (never_notify) return;
    mem.wr(address, !c37 ? 0x00000001u : window ? 0x40000000u : 0x80000000u);
  }

  void commit(Chan& c, bool window, uint32_t w) {
    if (never_latch) return;
    c.arm = c.assy;
    ++c.updates;
    if (raster_stops_after_update && c.updates == 1) raster_stopped = true;
    if (!window) {
      for (uint32_t h = 0; h < 4; ++h) {
        uint32_t off_m = 0, iso_m = 0;
        if (cls == DisplayClass::Nv50) { off_m = 0x860 + h * 0x400; iso_m = 0x874 + h * 0x400; }
        else if (cls == DisplayClass::Gf119) { off_m = 0x460 + h * 0x300; iso_m = 0x474 + h * 0x300; }
        else break;
        uint64_t start = 0, limit = 0;
        if (resolve(0, value(c.arm, iso_m), &start, &limit)) scanout[h] = start + (uint64_t{value(c.arm, off_m)} << 8);
      }
    } else if (w < kWimm) {
      uint64_t start = 0, limit = 0;
      const uint32_t iso = value(c.arm, 0x240);
      if (iso == 0) window_scanout[w] = 0;    // (no image: the window shows nothing)
      else if (resolve(1 + w, iso, &start, &limit)) window_scanout[w] = start + (uint64_t{value(c.arm, 0x260)} << 8);
    }
  }

  void apply(Chan& c, uint32_t m, uint32_t d, bool window, uint32_t w) {
    c.methods.push_back({m, d});
    const bool update = (pre() && m == 0x0080) || (!pre() && m == 0x0200);
    if (!update) { c.assy[m] = d; return; }
    // where the notifier goes, as armed at the UPDATE
    bool notify = false;
    uint32_t offset = 0, handle = 0;
    if (pre()) { notify = value(c.assy, 0x84) & 0x80000000; offset = value(c.assy, 0x84) & 0xffc; handle = value(c.assy, 0x88); }
    else if (!window) { notify = value(c.assy, 0x20c) & 0x1000; offset = value(c.assy, 0x20c) & 0xff0; handle = value(c.assy, 0x208); }
    else if (w < kWimm) { handle = value(c.assy, 0x21c); notify = handle != 0; offset = value(c.assy, 0x220) & 0xff0; }
    uint64_t at = 0;
    if (notify) {
      uint64_t start = 0, limit = 0;
      if (!resolve(window ? 1 + w : 0, handle, &start, &limit) || start + offset + 16 > limit + 1) { ++errors; notify = false; }
      else at = start + offset;
    }
    // GF119 and Volta+: a change of the raster, the clock or an OR goes through the supervisor
    if ((cls == DisplayClass::Gf119 || !pre()) && supervisor && !window) {
      bool modeset = false;
      const uint32_t raster_m = pre() ? 0x414 : 0x2064, clock_m = pre() ? 0x450 : 0x200c, stride = pre() ? 0x300 : 0x400;
      const uint32_t sor_m = pre() ? 0x200 : 0x300;
      for (uint32_t h = 0; h < 4; ++h) {
        pending_masks[h] = 0;
        const uint32_t b = h * stride;
        const bool raster = value(c.assy, raster_m + b) != value(c.arm, raster_m + b);
        const bool clock = value(c.assy, clock_m + b) != value(c.arm, clock_m + b);
        if (raster || clock) { pending_masks[h] = 0x1000 | (clock ? 0x10000 : 0); modeset = true; }
      }
      // (an OR that changes marks the heads it leaves and joins: nv50_disp_super_1_0 and _2_0 run the off scripts by these masks)
      for (uint32_t s = 0; s < 4; ++s) {
        const uint32_t now = value(c.arm, sor_m + s * 0x20), then = value(c.assy, sor_m + s * 0x20);
        if (now == then) continue;
        modeset = true;
        for (uint32_t h = 0; h < 4; ++h) if (((now | then) >> h) & 1) pending_masks[h] |= 0x1000;
      }
      if (modeset) {
        super_stage = 1;
        regs[pre() ? 0x6100ac : 0x611c30] |= 1;
        for (uint32_t h = 0; h < 4; ++h) regs[mask_reg(h)] = pending_masks[h];
        super_commit_notify = notify;
        super_notify_at = at;
        return;
      }
    }
    commit(c, window, w);
    if (notify) notify_at(at, !pre(), window);
  }

  // The firmware's picture on `head` (and on Volta+ through `window`)
  void firmware_surface(uint32_t head, uint64_t offset, uint32_t width, uint32_t height, uint32_t pitch, uint32_t window = 0) {
    if (pre()) {
      const uint32_t b = cls == DisplayClass::Nv50 ? head * 0x400 + 0x400 : head * 0x300;   // 507d: head methods at 0x800 + head * 0x400
      const uint32_t off_m = cls == DisplayClass::Nv50 ? 0x860 : 0x460, size_m = cls == DisplayClass::Nv50 ? 0x868 : 0x468;
      const uint32_t base = cls == DisplayClass::Nv50 ? head * 0x400 : b;
      const uint32_t layout = cls == DisplayClass::Nv50 ? 1u << 20 : 1u << 24;
      for (auto* m : {&core.arm, &core.assy}) {
        (*m)[off_m + base] = static_cast<uint32_t>(offset >> 8);
        (*m)[size_m + base] = height << 16 | width;
        (*m)[size_m + 4 + base] = layout | pitch;
        (*m)[size_m + 8 + base] = 0xcfu << 8;
        (*m)[size_m + 12 + base] = 0x00000002;    // the VBIOS's own handle
      }
    } else {
      for (auto* m : {&core.arm, &core.assy}) (*m)[0x1000 + window * 0x80] = head;
      for (auto* m : {&win[window].arm, &win[window].assy}) {
        (*m)[0x224] = height << 16 | width;
        (*m)[0x228] = cls == DisplayClass::Ga102 ? 0 : 1u << 4;
        (*m)[0x22c] = 0xcf;
        (*m)[0x230] = pitch / 64;
        (*m)[0x240] = 0x00000002;
        (*m)[0x260] = static_cast<uint32_t>(offset >> 8);
        (*m)[0x298] = height << 16 | width;
        (*m)[0x2a4] = height << 16 | width;
      }
    }
  }

  bool wrote(uint32_t off, uint32_t v) const {
    for (auto& w : writes) if (w.first == off && w.second == v) return true;
    return false;
  }
  int write_index(uint32_t off) const {
    for (size_t i = 0; i < writes.size(); ++i) if (writes[i].first == off) return static_cast<int>(i);
    return -1;
  }
  static bool has_method(const Chan& c, uint32_t m, uint32_t d) {
    for (auto& x : c.methods) if (x.first == m && x.second == d) return true;
    return false;
  }
  // Volta+: the window channels' other windows read as unowned
  void unown_windows(uint32_t except) {
    for (uint32_t w = 0; w < 8; ++w)
      if (w != except) { core.arm[0x1000 + w * 0x80] = 0xf; core.assy[0x1000 + w * 0x80] = 0xf; }
  }
};

[[maybe_unused]] Chip chip_of(Family family, uint32_t chipset, bool native = true) {
  Chip c;
  c.family = family;
  c.chipset = chipset;
  c.display_native = native;
  c.needs_gsp = family >= Family::Ampere;
  return c;
}

constexpr DisplayTimeouts kQuick{40, 1};

// A firmware framebuffer of 1024x768 with a recognisable picture, in the fake video memory at `offset`
struct Firmware {
  static constexpr size_t kBytes = 4096 * 768;
  std::vector<uint8_t> pixels = std::vector<uint8_t>(kBytes, 0);
  NvFirmwareFramebuffer fb(FakeMemory& mem, uint64_t offset = 0) const {
    memcpy(mem.vram.data() + offset, pixels.data(), pixels.size());
    NvFirmwareFramebuffer f;
    f.pixels = ByteView(mem.vram.data() + offset, pixels.size());
    f.width = 1024;
    f.height = 768;
    f.pitch_bytes = 4096;
    return f;
  }
  bool intact(const FakeMemory& mem, uint64_t offset = 0) const { return memcmp(mem.vram.data() + offset, pixels.data(), pixels.size()) == 0; }
  Firmware() { for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<uint8_t>(i * 7); }
};

}  // namespace

namespace {
struct Clock final : INvPixelClock {
  std::vector<std::pair<uint32_t, uint32_t>> calls;
  bool set_vpll(uint32_t head, uint32_t khz) override { calls.push_back({head, khz}); return true; }
};
struct Gpio final : INvGpio {
  std::vector<std::pair<uint8_t, bool>> calls;
  bool on = false;                       // what the line reads
  bool set_function(uint8_t function, bool value) override { calls.push_back({function, value}); on = value; return true; }
  Optional<bool> get_function(uint8_t) override { return on; }
};
// The video BIOS's side of a mode set: drive levels that tell which level was asked for (current 0x10 * swing + pre-emphasis + 1, and so on) and
// a record of the scripts.
[[maybe_unused]] DpDriveTable test_drive_table() {
  DpDriveTable t;
  for (uint32_t s = 0; s < 4; ++s)
    for (uint32_t p = 0; p + s < 4; ++p) {
      t.level[s][p].drive_current = static_cast<uint8_t>(s * 0x10 + p + 1);
      t.level[s][p].pre_emphasis = static_cast<uint8_t>(0x80 + s * 0x10 + p);
      t.level[s][p].tx_pu = 0x52;
    }
  return t;
}
struct OutputBios final : INvOutputBios {
  struct Call { bool dp; uint32_t script, head, sor, link, code_or_protocol, flags, khz; };
  std::vector<Call> calls;
  bool has_levels = true;
  bool drive_table(const DcbOutput&, DpDriveTable* out) override { *out = test_drive_table(); return has_levels; }
  void run_dp_script(DpScript script, const DcbOutput&, uint32_t sor, uint8_t link, uint8_t code) override {
    calls.push_back({true, static_cast<uint32_t>(script), 0, sor, link, code, 0, 0});
  }
  void run_output_script(OutputScript script, const DcbOutput&, uint32_t head, uint32_t sor, uint8_t link, uint32_t protocol, uint8_t flags, uint32_t khz) override {
    calls.push_back({false, static_cast<uint32_t>(script), head, sor, link, protocol, flags, khz});
  }
  // The scripts in order: 'S' spread on, 's' off, 'b' before, 'r' rate, 'a' after, 'd' disable; '1' '2' off scripts, '3' '4' on scripts.
  std::string order() const {
    std::string o;
    for (const Call& c : calls) o += (c.dp ? "Ssbrad" : "1234")[c.script];
    return o;
  }
};
// A DisplayPort sink whose clock recovery fails on some lanes at some link rates.
struct Sink final : IDpcdAux {
  std::vector<uint8_t> dpcd = std::vector<uint8_t>(0x800, 0);
  std::map<uint8_t, uint8_t> broken;     // link rate code -> lanes that never recover
  Sink() {
    dpcd[0x000] = 0x12;
    dpcd[0x001] = 0x14;
    dpcd[0x002] = 0x84;
    dpcd[0x003] = 0x01;
    dpcd[0x006] = 0x01;
  }
  void model() {
    const uint8_t rate = dpcd[0x100], lanes = dpcd[0x101] & 0x1f, pattern = dpcd[0x102] & 3;
    bool all = true;
    for (uint32_t l = 0; l < 4; ++l) {
      uint8_t nibble = 0;
      if (l < lanes) {
        const bool ok = pattern != 0 && !(broken[rate] & (1u << l));
        nibble = ok ? (pattern >= 2 ? 7 : 1) : 0;
        if (!ok || pattern < 2) all = false;
      }
      const uint32_t at = 0x202 + l / 2, shift = l % 2 * 4;
      dpcd[at] = static_cast<uint8_t>((dpcd[at] & ~(0xf << shift)) | (nibble << shift));
    }
    dpcd[0x204] = all ? 1 : 0;
    dpcd[0x206] = dpcd[0x207] = 0;
  }
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (address + out.size() > dpcd.size()) return false;
    if (address == 0x200 || address == 0x202) model();
    for (size_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (address + data.size() > dpcd.size()) return false;
    for (size_t i = 0; i < data.size(); ++i) dpcd[address + i] = data[i];
    return true;
  }
};
}  // namespace
