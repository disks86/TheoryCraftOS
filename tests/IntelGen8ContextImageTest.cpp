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

// The logical ring context image of docs/Hardware/Intel/Gen8Broadwell.md 10.5, checked against the document's own tables (typed in
// here from the document, not taken from the generated layouts):
//  - the RCS and the VCS / BCS / VECS layouts of a context built from nothing, every dword of page 1 up to MI_BATCH_BUFFER_END, page 0
//    zero, the values of the "values to store" table (CONTEXT_CONTROL 0x000f0009, RING_CTL, RING_START, the PDPs of Broadwell's PML4 and
//    Cherryview's four directories, INDIRECT_CTX with the batch length in cache lines, INDIRECT_CTX_OFFSET 0x5c0);
//  - a context from a default image: CONTEXT_CONTROL 0x000f0008, every batch-buffer slot, CTX_TIMESTAMP and the unused PDPs cleared,
//    MI_MODE's saved value with STOP_RING cleared and its mask set, BB_OFFSET 0, at the fixed dwords or found by search when moved, the
//    rest of the saved state kept;
//  - the failures: a default image of the wrong size, an engine the device lacks, page-table roots of the wrong platform, a short image.
#include <stdio.h>
#include <vector>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextImage.hpp"

using namespace hardware::intel_gen8;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Slot {
  uint32_t dword, offset;
};
// 10.5, render engine.
constexpr Slot kRcsRegs[] = {{0x02, 0x244}, {0x04, 0x34},  {0x06, 0x30},  {0x08, 0x38},  {0x0a, 0x3c},  {0x0c, 0x168}, {0x0e, 0x140},
                             {0x10, 0x110}, {0x12, 0x11c}, {0x14, 0x114}, {0x16, 0x118}, {0x18, 0x1c0}, {0x1a, 0x1c4}, {0x1c, 0x1c8},
                             {0x22, 0x3a8}, {0x24, 0x28c}, {0x26, 0x288}, {0x28, 0x284}, {0x2a, 0x280}, {0x2c, 0x27c}, {0x2e, 0x278},
                             {0x30, 0x274}, {0x32, 0x270}, {0x42, 0xc8}};
// 10.5, the other engines.
constexpr Slot kXcsRegs[] = {{0x02, 0x244}, {0x04, 0x34},  {0x06, 0x30},  {0x08, 0x38},  {0x0a, 0x3c},  {0x0c, 0x168}, {0x0e, 0x140},
                             {0x10, 0x110}, {0x12, 0x11c}, {0x14, 0x114}, {0x16, 0x118}, {0x22, 0x3a8}, {0x24, 0x28c}, {0x26, 0x288},
                             {0x28, 0x284}, {0x2a, 0x280}, {0x2c, 0x27c}, {0x2e, 0x278}, {0x30, 0x274}, {0x32, 0x270}, {0x42, 0x200},
                             {0x44, 0x28}};

uint32_t value_of(const uint32_t* state, const Slot* regs, size_t n, uint32_t offset) {
  for (size_t i = 0; i < n; ++i)
    if (regs[i].offset == offset) return state[regs[i].dword + 1];
  return 0xdeadbeef;
}

constexpr uint64_t kImage = 0x00100000, kRing = 0x00200000, kWa = 0x00300040;

Gen8ContextParams params(Gen8Engine engine, bool cherryview) {
  Gen8ContextParams p;
  p.engine = engine;
  p.image_ggtt = kImage;
  p.ring_ggtt = kRing;
  p.ring_size = 32 * 1024;
  if (cherryview) {
    p.page_directories[0] = 0x1000000;
    p.page_directories[1] = 0x1001000;
    p.page_directories[2] = 0x1002000;
    p.page_directories[3] = 0x12345f000ull;
  } else {
    p.pml4 = 0x87654000ull | (0x5ull << 32);
  }
  if (engine == Gen8Engine::Rcs) {
    p.wa_batch_ggtt = kWa;
    p.wa_batch_bytes = 192;
  }
  return p;
}

void check_fresh(uint16_t id, Gen8Engine engine) {
  drivertest::IntelGen8Rig rig(id);
  const bool chv = rig.info.platform == Gen8Platform::Cherryview;
  uint32_t bytes = 0;
  CHECK(IntelGen8ContextImage::image_bytes(rig.device, engine, &bytes) == MemStatus::Ok && bytes >= 2 * 4096 && bytes % 4096 == 0);
  std::vector<uint32_t> image(bytes / 4, 0xa5a5a5a5u);
  IntelGen8ContextImage ctx(rig.info, rig.device);
  CHECK(ctx.create(params(engine, chv), ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok);
  for (uint32_t i = 0; i < 1024; ++i) CHECK(image[i] == 0);   // page 0, the per-process status page
  const uint32_t* s = image.data() + 1024;
  const uint32_t base = gen8_engine_info(engine).base;
  const bool rcs = engine == Gen8Engine::Rcs;
  const Slot* regs = rcs ? kRcsRegs : kXcsRegs;
  const size_t n = rcs ? sizeof(kRcsRegs) / sizeof(Slot) : sizeof(kXcsRegs) / sizeof(Slot);
  // The command dwords.
  CHECK(s[0x00] == 0);
  CHECK(s[0x01] == (rcs ? 0x1100101bu : 0x11000015u));
  CHECK(s[0x21] == (rcs ? 0x11001011u : 0x11000011u));
  CHECK(s[0x41] == (rcs ? 0x11000001u : 0x11000003u));
  CHECK(s[rcs ? 0x44 : 0x46] == 0x05000000u);   // MI_BATCH_BUFFER_END
  for (uint32_t d = rcs ? 0x1e : 0x18; d <= 0x20; ++d) CHECK(s[d] == 0);
  for (uint32_t d = 0x34; d <= 0x40; ++d) CHECK(s[d] == 0);
  for (size_t i = 0; i < n; ++i) CHECK(s[regs[i].dword] == base + regs[i].offset);
  // Nothing written beyond the layout.
  for (uint32_t d = (rcs ? 0x45 : 0x47); d < 1024; ++d) CHECK(s[d] == 0);
  // Values.
  CHECK(value_of(s, regs, n, 0x244) == 0x000f0009u);   // restore inhibit: no valid engine state yet
  CHECK(value_of(s, regs, n, 0x34) == 0 && value_of(s, regs, n, 0x30) == 0);
  CHECK(value_of(s, regs, n, 0x38) == kRing);
  CHECK(value_of(s, regs, n, 0x3c) == ((32u * 1024 - 4096) | 1u));
  for (uint32_t off : {0x168u, 0x140u, 0x110u, 0x11cu, 0x114u, 0x118u, 0x3a8u}) CHECK(value_of(s, regs, n, off) == 0);
  if (chv) {
    CHECK(value_of(s, regs, n, 0x270) == 0x1000000u && value_of(s, regs, n, 0x274) == 0);
    CHECK(value_of(s, regs, n, 0x278) == 0x1001000u && value_of(s, regs, n, 0x280) == 0x1002000u);
    CHECK(value_of(s, regs, n, 0x288) == 0x2345f000u && value_of(s, regs, n, 0x28c) == 0x1u);
  } else {
    CHECK(value_of(s, regs, n, 0x270) == 0x87654000u && value_of(s, regs, n, 0x274) == 0x5u);
    for (uint32_t off : {0x278u, 0x27cu, 0x280u, 0x284u, 0x288u, 0x28cu}) CHECK(value_of(s, regs, n, off) == 0);
  }
  if (rcs) {
    CHECK(value_of(s, regs, n, 0x1c0) == 0);
    CHECK(value_of(s, regs, n, 0x1c4) == (static_cast<uint32_t>(kWa) | 3u));   // 192 bytes = 3 cache lines
    CHECK(value_of(s, regs, n, 0x1c8) == 0x5c0u);
    CHECK(value_of(s, regs, n, 0xc8) == 0);
  } else {
    CHECK(value_of(s, regs, n, 0x200) == 0 && value_of(s, regs, n, 0x28) == 0);
  }
}

void test_fresh_layouts() {
  check_fresh(0x1616, Gen8Engine::Rcs);
  check_fresh(0x1616, Gen8Engine::Vcs0);
  check_fresh(0x1616, Gen8Engine::Bcs);
  check_fresh(0x1616, Gen8Engine::Vecs);
  check_fresh(0x162b, Gen8Engine::Vcs1);
  check_fresh(0x22b0, Gen8Engine::Rcs);
  check_fresh(0x22b0, Gen8Engine::Bcs);
  // The render engine without a workaround batch: INDIRECT_CTX 0, the offset still 0x5c0.
  drivertest::IntelGen8Rig rig(0x1616);
  uint32_t bytes = 0;
  CHECK(IntelGen8ContextImage::image_bytes(rig.device, Gen8Engine::Rcs, &bytes) == MemStatus::Ok);
  std::vector<uint32_t> image(bytes / 4, 0);
  IntelGen8ContextImage ctx(rig.info, rig.device);
  Gen8ContextParams p = params(Gen8Engine::Rcs, false);
  p.wa_batch_ggtt = 0;
  p.power_clock_state = 0x80000000u | (1u << 25);
  CHECK(ctx.create(p, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok);
  CHECK(image[1024 + 0x1b] == 0 && image[1024 + 0x1d] == 0x5c0u && image[1024 + 0x43] == p.power_clock_state);
}

std::vector<uint8_t> as_bytes(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out(words.size() * 4);
  for (size_t i = 0; i < words.size(); ++i)
    for (uint32_t b = 0; b < 4; ++b) out[i * 4 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
  return out;
}

void test_from_default() {
  for (bool moved : {false, true}) {
    drivertest::IntelGen8Rig rig(0x1616);
    uint32_t bytes = 0;
    CHECK(IntelGen8ContextImage::image_bytes(rig.device, Gen8Engine::Rcs, &bytes) == MemStatus::Ok);
    // A default image as the hardware saved it: the layout with real values everywhere, MI_MODE and BB_OFFSET in their slots.
    std::vector<uint32_t> saved(bytes / 4 - 1024, 0);
    for (size_t i = 0; i < saved.size(); ++i) saved[i] = 0x10000000u + static_cast<uint32_t>(i);
    for (const Slot& r : kRcsRegs) saved[r.dword] = 0x2000 + r.offset;
    const uint32_t mi_mode_reg = moved ? 0x60u : 0x58u, bb_offset_reg = moved ? 0xd0u : 0xc4u;
    saved[0x58] = moved ? 0x11111111u : 0x209cu;
    saved[0xc4] = moved ? 0x22222222u : 0x2158u;
    saved[mi_mode_reg] = 0x209c;
    saved[mi_mode_reg + 1] = 0x00000140u;   // STOP_RING (bit 8) saved set, bit 6 too
    saved[bb_offset_reg] = 0x2158;
    saved[bb_offset_reg + 1] = 0x1234u;
    const std::vector<uint8_t> golden = as_bytes(saved);
    std::vector<uint32_t> image(bytes / 4, 0xa5a5a5a5u);
    IntelGen8ContextImage ctx(rig.info, rig.device);
    CHECK(ctx.create_from_default(params(Gen8Engine::Rcs, false), ArrayView<uint32_t>(image.data(), image.size()),
                                  ConstByteView(golden.data(), golden.size())) == MemStatus::Ok);
    for (uint32_t i = 0; i < 1024; ++i) CHECK(image[i] == 0);
    const uint32_t* s = image.data() + 1024;
    const size_t n = sizeof(kRcsRegs) / sizeof(Slot);
    CHECK(value_of(s, kRcsRegs, n, 0x244) == 0x000f0008u);   // the engine state is valid: no restore inhibit
    CHECK(value_of(s, kRcsRegs, n, 0x38) == kRing && value_of(s, kRcsRegs, n, 0x3c) == ((32u * 1024 - 4096) | 1u));
    CHECK(value_of(s, kRcsRegs, n, 0x34) == 0 && value_of(s, kRcsRegs, n, 0x30) == 0);
    for (uint32_t off : {0x168u, 0x140u, 0x110u, 0x11cu, 0x114u, 0x118u, 0x3a8u, 0x1c0u, 0xc8u, 0x278u, 0x27cu, 0x280u, 0x284u, 0x288u, 0x28cu})
      CHECK(value_of(s, kRcsRegs, n, off) == 0);
    CHECK(value_of(s, kRcsRegs, n, 0x270) == 0x87654000u && value_of(s, kRcsRegs, n, 0x274) == 0x5u);
    CHECK(value_of(s, kRcsRegs, n, 0x1c4) == (static_cast<uint32_t>(kWa) | 3u) && value_of(s, kRcsRegs, n, 0x1c8) == 0x5c0u);
    CHECK(ctx.mi_mode_slot() == static_cast<int32_t>(mi_mode_reg + 1) && ctx.bb_offset_slot() == static_cast<int32_t>(bb_offset_reg + 1));
    CHECK(s[mi_mode_reg + 1] == 0x01000040u);   // bit 8 cleared, bit 24 set, bit 6 kept
    CHECK(s[bb_offset_reg + 1] == 0);
    // The rest of the saved state is kept.
    CHECK(s[0x45] == 0x10000045u && s[0x200] == 0x10000200u && s[saved.size() - 1] == 0x10000000u + static_cast<uint32_t>(saved.size() - 1));
    if (moved) CHECK(s[0x59] == 0x10000059u && s[0xc5] == 0x100000c5u);
  }
  // Neither slot anywhere: nothing written for them.
  {
    drivertest::IntelGen8Rig rig(0x1616);
    uint32_t bytes = 0;
    CHECK(IntelGen8ContextImage::image_bytes(rig.device, Gen8Engine::Rcs, &bytes) == MemStatus::Ok);
    std::vector<uint32_t> saved(bytes / 4 - 1024, 0x7);
    const std::vector<uint8_t> golden = as_bytes(saved);
    std::vector<uint32_t> image(bytes / 4, 0);
    IntelGen8ContextImage ctx(rig.info, rig.device);
    CHECK(ctx.create_from_default(params(Gen8Engine::Rcs, false), ArrayView<uint32_t>(image.data(), image.size()),
                                  ConstByteView(golden.data(), golden.size())) == MemStatus::Ok);
    CHECK(ctx.mi_mode_slot() == -1 && ctx.bb_offset_slot() == -1);
    CHECK(image[1024 + 0x59] == 0x7 && image[1024 + 0xc5] == 0x7);
  }
  // A non-render engine: no fixed slots.
  {
    drivertest::IntelGen8Rig rig(0x22b0);
    uint32_t bytes = 0;
    CHECK(IntelGen8ContextImage::image_bytes(rig.device, Gen8Engine::Vcs0, &bytes) == MemStatus::Ok);
    std::vector<uint32_t> saved(bytes / 4 - 1024, 0x9);
    saved[0x58] = 0x1209c;
    const std::vector<uint8_t> golden = as_bytes(saved);
    std::vector<uint32_t> image(bytes / 4, 0);
    IntelGen8ContextImage ctx(rig.info, rig.device);
    CHECK(ctx.create_from_default(params(Gen8Engine::Vcs0, true), ArrayView<uint32_t>(image.data(), image.size()),
                                  ConstByteView(golden.data(), golden.size())) == MemStatus::Ok);
    CHECK(ctx.mi_mode_slot() == -1 && image[1024 + 0x59] == 0x9);
    CHECK(image[1024 + 0x23] == 0);   // CTX_TIMESTAMP
  }
}

void test_failures() {
  drivertest::IntelGen8Rig gt2(0x1616), chv(0x22b0);
  uint32_t bytes = 0;
  CHECK(IntelGen8ContextImage::image_bytes(gt2.device, Gen8Engine::Rcs, &bytes) == MemStatus::Ok);
  CHECK(IntelGen8ContextImage::image_bytes(gt2.device, Gen8Engine::Count, &bytes) == MemStatus::BadArgument);
  std::vector<uint32_t> image(bytes / 4, 0);
  ArrayView<uint32_t> view(image.data(), image.size());
  IntelGen8ContextImage ctx(gt2.info, gt2.device);
  // VCS1 on GT2.
  CHECK(ctx.create(params(Gen8Engine::Vcs1, false), view) == MemStatus::BadArgument);
  // Cherryview directories on Broadwell, a missing PML4, an unaligned one.
  CHECK(ctx.create(params(Gen8Engine::Rcs, true), view) == MemStatus::BadArgument);
  Gen8ContextParams p = params(Gen8Engine::Rcs, false);
  p.pml4 = 0;
  CHECK(ctx.create(p, view) == MemStatus::BadArgument);
  p.pml4 = 0x1234;
  CHECK(ctx.create(p, view) == MemStatus::BadArgument);
  // A workaround batch on a non-render engine.
  p = params(Gen8Engine::Bcs, false);
  p.wa_batch_ggtt = kWa;
  p.wa_batch_bytes = 64;
  CHECK(ctx.create(p, view) == MemStatus::BadArgument);
  // A workaround batch that is not whole cache lines, or misaligned.
  p = params(Gen8Engine::Rcs, false);
  p.wa_batch_bytes = 100;
  CHECK(ctx.create(p, view) == MemStatus::BadArgument);
  p = params(Gen8Engine::Rcs, false);
  p.wa_batch_ggtt = kWa + 4;
  CHECK(ctx.create(p, view) == MemStatus::BadArgument);
  // Broadwell parameters on Cherryview; a missing directory.
  IntelGen8ContextImage cctx(chv.info, chv.device);
  CHECK(cctx.create(params(Gen8Engine::Rcs, false), view) == MemStatus::BadArgument);
  p = params(Gen8Engine::Rcs, true);
  p.page_directories[2] = 0;
  CHECK(cctx.create(p, view) == MemStatus::BadArgument);
  // A short image, an unaligned ring.
  CHECK(ctx.create(params(Gen8Engine::Rcs, false), view.first(view.size() - 1)) == MemStatus::BadArgument);
  p = params(Gen8Engine::Rcs, false);
  p.ring_size = 5000;
  CHECK(ctx.create(p, view) == MemStatus::BadArgument);
  // A default image of the wrong size.
  std::vector<uint8_t> golden(bytes - 4096 - 4, 0);
  CHECK(ctx.create_from_default(params(Gen8Engine::Rcs, false), view, ConstByteView(golden.data(), golden.size())) == MemStatus::BadArgument);
  // find_value_slot on its own.
  const uint32_t state[] = {1, 0x209c, 5, 0x209c, 6};
  CHECK(IntelGen8ContextImage::find_value_slot(ArrayView<const uint32_t>(state, 5), 0x209c, 3) == 4);
  CHECK(IntelGen8ContextImage::find_value_slot(ArrayView<const uint32_t>(state, 5), 0x209c, 0) == 2);
  CHECK(IntelGen8ContextImage::find_value_slot(ArrayView<const uint32_t>(state, 5), 0x2158, 0) == -1);
  CHECK(IntelGen8ContextImage::find_value_slot(ArrayView<const uint32_t>(state, 5), 6, 4) == -1);   // no value dword after it
}

}  // namespace

int main() {
  test_fresh_layouts();
  test_from_default();
  test_failures();
  if (g_failed) {
    printf("IntelGen8ContextImageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8ContextImageTest: all passed\n");
  return 0;
}
