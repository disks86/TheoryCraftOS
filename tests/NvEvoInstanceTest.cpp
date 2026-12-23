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

// The display instance memory of the NvEvo unit (DisplayEvo.md 6.5, 7.5, 9.4): the RAMHT hash and probing, context words, ctxdma words of
// every generation with their failure cases, the instance block allocator, and the notifier formats.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"

using namespace hardware::nv_evo;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

void hash() {
  CHECK(nv_evo_ramht_hash(0xf0000000u, 0, 9) == 0x1e);
  CHECK(nv_evo_ramht_hash(0xf0000000u, 1, 9) == 0x3e);
  CHECK(nv_evo_ramht_hash(0xf0000001u, 1, 9) == 0x3f);
  CHECK(nv_evo_ramht_hash(0xf0000000u, 0, 10) == 0x303);
  CHECK(nv_evo_ramht_hash(0xf0000000u, 1, 10) == 0x343);
  CHECK(nv_evo_ramht_hash(0, 0, 9) == 0);
  // A user index that would reach past the table stays inside it.
  CHECK(nv_evo_ramht_hash(0, 33, 10) < 1024 && nv_evo_ramht_hash(0, 20, 9) < 512);
}

void context_words() {
  CHECK(nv_evo_ramht_context(chip(0x50), 0x1000, 3) == 0x30400003u);
  CHECK(nv_evo_ramht_context(chip(0xd9), 0x1010, 1) == 0x08202001u);
  CHECK(nv_evo_ramht_context(chip(0x140), 0x2000, 33) == 0x42400040u);
  CHECK(nv_evo_ramht_context(chip(0x10), 0x2000, 1) == 0);
}

void ctxdma_words() {
  uint32_t w[6];
  NvEvoCtxDma dma;
  dma.kind = 0x70;
  dma.compression = 1;
  dma.start = 0x1000;
  dma.limit = 0x1234567fffull;
  CHECK(nv_evo_encode_ctxdma(chip(0x50), dma, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok);
  CHECK(w[0] == 0x3c19003du && w[1] == 0x34567fffu && w[2] == 0x1000 && w[3] == 0x12000000u && w[4] == 0 && w[5] == 0x10000);
  // GF100: no compression field, flags5 = 2 << 16 for a non-VM ctxdma.
  CHECK(nv_evo_encode_ctxdma(chip(0xc0), dma, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok);
  CHECK(w[0] == 0x1c19003du && w[5] == 0x20000);
  NvEvoCtxDma vm = dma;
  vm.memory = NvEvoMemory::Vm;
  vm.read_only = true;
  CHECK(nv_evo_encode_ctxdma(chip(0xc0), vm, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok);
  CHECK((w[0] & 0x30000u) == 0 && (w[0] & 0xc0000u) == 0x40000u && w[5] == 0);
  NvEvoCtxDma sys = dma;
  sys.memory = NvEvoMemory::SysCoherent;
  CHECK(nv_evo_encode_ctxdma(chip(0x50), sys, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok && (w[0] & 0x30000u) == 0x20000u);
  sys.memory = NvEvoMemory::SysNonCoherent;
  CHECK(nv_evo_encode_ctxdma(chip(0x50), sys, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok && (w[0] & 0x30000u) == 0x30000u);
  // Start above bits 39:32.
  NvEvoCtxDma high = dma;
  high.start = 0xab00000000ull;
  high.limit = 0xcdffffffffull;
  CHECK(nv_evo_encode_ctxdma(chip(0x50), high, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok && w[3] == 0xcd0000abu);

  // GF119: kind << 20 | page << 6 | 9; VRAM only.
  NvEvoCtxDma gf = {};
  gf.kind = 0xfe;
  gf.small_pages = false;
  gf.start = 0;
  gf.limit = 0xffffffffull;
  CHECK(nv_evo_encode_ctxdma(chip(0xd9), gf, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok);
  CHECK(w[0] == 0x0fe00009u && w[1] == 0 && w[2] == 0x00ffffffu && w[3] == 0 && w[4] == 0 && w[5] == 0);
  gf.small_pages = true;
  CHECK(nv_evo_encode_ctxdma(chip(0xd9), gf, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok && w[0] == 0x0fe00049u);
  gf.memory = NvEvoMemory::SysCoherent;
  CHECK(nv_evo_encode_ctxdma(chip(0xd9), gf, ArrayView<uint32_t>(w)) == NvEvoStatus::Unsupported);

  // GV100: 47-bit addresses >> 8 over two words each; word 5 untouched.
  NvEvoCtxDma gv = {};
  gv.kind = 0xfe;
  gv.start = 0x100000000ull;
  gv.limit = 0x7fffffffffffull;
  w[5] = 0xdeadbeefu;
  CHECK(nv_evo_encode_ctxdma(chip(0x140), gv, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok);
  CHECK(w[0] == 0x100045u && w[1] == 0x01000000u && w[2] == 0 && w[3] == 0xffffffffu && w[4] == 0x7f && w[5] == 0xdeadbeefu);
  NvEvoCtxDma gvsys = {};
  gvsys.memory = NvEvoMemory::SysCoherent;
  gvsys.read_only = true;
  gvsys.small_pages = false;
  gvsys.limit = 0xfff;
  CHECK(nv_evo_encode_ctxdma(chip(0x172), gvsys, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok && w[0] == 3u);
  gvsys.memory = NvEvoMemory::SysNonCoherent;
  CHECK(nv_evo_encode_ctxdma(chip(0x172), gvsys, ArrayView<uint32_t>(w)) == NvEvoStatus::Ok && w[0] == 2u);

  // Failure cases.
  NvEvoCtxDma bad = dma;
  bad.start = 0x2000;
  bad.limit = 0x1000;
  CHECK(nv_evo_encode_ctxdma(chip(0x50), bad, ArrayView<uint32_t>(w)) == NvEvoStatus::BadArgument);
  bad = dma;
  bad.limit = 1ull << 40;
  CHECK(nv_evo_encode_ctxdma(chip(0x50), bad, ArrayView<uint32_t>(w)) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_encode_ctxdma(chip(0xd9), bad, ArrayView<uint32_t>(w)) == NvEvoStatus::BadArgument);
  bad.limit = 1ull << 47;
  CHECK(nv_evo_encode_ctxdma(chip(0x140), bad, ArrayView<uint32_t>(w)) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_encode_ctxdma(chip(0x140), vm, ArrayView<uint32_t>(w)) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_encode_ctxdma(chip(0x50), dma, ArrayView<uint32_t>(w).first(5)) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_encode_ctxdma(chip(0x1a2), dma, ArrayView<uint32_t>(w)) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_encode_ctxdma(chip(0x10), dma, ArrayView<uint32_t>(w)) == NvEvoStatus::Unsupported);

  // Framebuffer ctxdma arguments by chipset.
  CHECK(nv_evo_framebuffer_ctxdma(chip(0x50), 256u << 20, 0x70).kind == 0);
  CHECK(nv_evo_framebuffer_ctxdma(chip(0x84), 256u << 20, 0x70).kind == 0x70);
  CHECK(nv_evo_framebuffer_ctxdma(chip(0xc0), 256u << 20, 0xfe).small_pages);
  CHECK(!nv_evo_framebuffer_ctxdma(chip(0xd9), 256u << 20, 0xfe).small_pages);
  CHECK(nv_evo_framebuffer_ctxdma(chip(0xd9), 256u << 20, 0xfe).limit == (256u << 20) - 1);
}

void instance_block(uint32_t chipset, uint32_t first, uint32_t align) {
  const NvEvoChip c = chip(chipset);
  std::vector<uint32_t> memory(kNvEvoInstanceBytes / 4, 0xffffffffu);
  NvEvoInstance inst(c, ArrayView<uint32_t>(memory.data(), memory.size()));
  uint32_t object = 0;
  NvEvoCtxDma dma;
  dma.limit = 0xfff;
  CHECK(inst.create_ctxdma(dma, object) == NvEvoStatus::BadArgument);   // before reset
  CHECK(inst.bind(0x1234, 1, first) == NvEvoStatus::BadArgument);
  CHECK(!inst.lookup(0x1234, 1).has_value());
  CHECK(inst.reset() == NvEvoStatus::Ok);
  CHECK(memory[0] == 0 && memory[nv_evo_ramht_bytes(c) / 4 - 1] == 0 && memory[nv_evo_ramht_bytes(c) / 4] == 0xffffffffu);
  CHECK(inst.first_object() == first && inst.object_alignment() == align);

  CHECK(inst.create_ctxdma(dma, object) == NvEvoStatus::Ok && object == first);
  uint32_t second = 0;
  CHECK(inst.create_ctxdma(dma, second) == NvEvoStatus::Ok && second == first + 32);

  // Bind and look up; the same handle on another channel is a separate entry; a second bind on the same channel is refused.
  const uint32_t entries = nv_evo_ramht_entries(c);
  const uint32_t bits = static_cast<uint32_t>(__builtin_ctz(entries));
  CHECK(inst.bind(kNvEvoHandleSyncBuffer, 1, object) == NvEvoStatus::Ok);
  const uint32_t slot = nv_evo_ramht_hash(kNvEvoHandleSyncBuffer, 1, bits);
  CHECK(memory[slot * 2] == kNvEvoHandleSyncBuffer && memory[slot * 2 + 1] == nv_evo_ramht_context(c, object, 1));
  CHECK(inst.lookup(kNvEvoHandleSyncBuffer, 1).has_value() && *inst.lookup(kNvEvoHandleSyncBuffer, 1) == slot);
  CHECK(*inst.context(kNvEvoHandleSyncBuffer, 1) == nv_evo_ramht_context(c, object, 1));
  CHECK(!inst.lookup(kNvEvoHandleSyncBuffer, 2).has_value());
  CHECK(inst.bind(kNvEvoHandleSyncBuffer, 2, second) == NvEvoStatus::Ok);
  CHECK(inst.bind(kNvEvoHandleSyncBuffer, 1, second) == NvEvoStatus::BadArgument);
  CHECK(inst.bind(0, 1, object) == NvEvoStatus::BadArgument);
  CHECK(inst.bind(0x55, 1, first - 16) == NvEvoStatus::BadArgument);
  CHECK(inst.bind(0x55, 1, second + 64) == NvEvoStatus::BadArgument);

  // Collision and wrap: handles 0x1ff.. fold to the last entry (chid 0); the next goes to entry 0.
  const uint32_t last = entries - 1;
  const uint32_t h1 = last, h2 = last << bits;
  CHECK(nv_evo_ramht_hash(h1, 0, bits) == last && nv_evo_ramht_hash(h2, 0, bits) == last);
  CHECK(inst.bind(h1, 0, object) == NvEvoStatus::Ok && inst.bind(h2, 0, object) == NvEvoStatus::Ok);
  CHECK(*inst.lookup(h1, 0) == last && *inst.lookup(h2, 0) == 0);

  // Fill the table: the entry after the last free one is refused.
  uint32_t bound = 4;
  for (uint32_t handle = 0x10000; bound < entries; ++handle) {
    if (inst.bind(handle, 3, object) != NvEvoStatus::Ok) break;
    ++bound;
  }
  CHECK(bound == entries);
  CHECK(inst.bind(0x7777777u, 3, object) == NvEvoStatus::NoSpace);
  CHECK(!inst.lookup(0x7777777u, 3).has_value());   // a full table with no match ends the probe after one round

  // The object area runs out.
  uint32_t made = 2;
  while (inst.create_ctxdma(dma, object) == NvEvoStatus::Ok) ++made;
  CHECK(made == (kNvEvoInstanceBytes - first - 24) / 32 + 1);
  CHECK(inst.used_bytes() <= kNvEvoInstanceBytes);

  // A view that is not the 64 KiB block.
  NvEvoInstance small(c, ArrayView<uint32_t>(memory.data(), 100));
  CHECK(small.reset() == NvEvoStatus::BadArgument);
}

void notifiers() {
  uint32_t n[4] = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu};
  const NvEvoChip nv50 = chip(0x50), gv100 = chip(0x140);
  nv_evo_core_notifier_reset(nv50, ArrayView<uint32_t>(n));
  CHECK(n[0] == 0 && n[1] == 0xffffffffu);
  CHECK(!nv_evo_core_notifier_done(nv50, ArrayView<const uint32_t>(n)));
  n[0] = 0x00010001u;
  CHECK(nv_evo_core_notifier_done(nv50, ArrayView<const uint32_t>(n)));
  nv_evo_core_notifier_reset(gv100, ArrayView<uint32_t>(n));
  CHECK(n[0] == 0 && n[1] == 0 && n[2] == 0 && n[3] == 0);
  n[0] = 1u << 30;
  CHECK(!nv_evo_core_notifier_done(gv100, ArrayView<const uint32_t>(n)));
  n[0] = 2u << 30;
  CHECK(nv_evo_core_notifier_done(gv100, ArrayView<const uint32_t>(n)));
  CHECK(nv_evo_caps_done_word(nv50) == 1 && nv_evo_caps_done_word(chip(0xc0)) == 1 && nv_evo_caps_done_word(chip(0xd9)) == 4 &&
        nv_evo_caps_done_word(chip(0x132)) == 4);
  CHECK(nv_evo_core_notifier_words(nv50) == 0x54 && nv_evo_core_notifier_words(chip(0xa3)) == 0x124 && nv_evo_core_notifier_words(chip(0x94)) == 0x124 &&
        nv_evo_core_notifier_words(chip(0x84)) == 0x54 && nv_evo_core_notifier_words(chip(0xa0)) == 0x54 && nv_evo_core_notifier_words(chip(0xe4)) == 0x150 &&
        nv_evo_core_notifier_words(gv100) == 4);
  // Flip notifiers.
  n[0] = 0xffffffffu;
  nv_evo_flip_notifier_reset(nv50, ArrayView<uint32_t>(n));
  CHECK(nv_evo_flip_notifier_status(ArrayView<const uint32_t>(n)) == NvEvoNotifierStatus::NotBegun);
  n[0] = (1u << 30) | 0x1234;
  CHECK(nv_evo_flip_notifier_status(ArrayView<const uint32_t>(n)) == NvEvoNotifierStatus::Begun);
  CHECK(nv_evo_flip_notifier_count(nv50, ArrayView<const uint32_t>(n)) == 0x1234 && nv_evo_flip_notifier_count(gv100, ArrayView<const uint32_t>(n)) == 0x34);
  n[0] = 2u << 30;
  CHECK(nv_evo_flip_notifier_status(ArrayView<const uint32_t>(n)) == NvEvoNotifierStatus::Finished);
  // 9.4 sync buffer layout.
  CHECK(sync::semaphore(0, 0) == 0x40 && sync::semaphore(0, 1) == 0x50 && sync::notifier(0, 0) == 0x60 && sync::notifier(0, 1) == 0x70);
  CHECK(sync::notifier(5, 1) == 0x40 * 6 + 0x30);
  CHECK(nv_evo_handle_framebuffer(0xfe) == 0xfb0000feu && nv_evo_handle_crc(3, 1) == 0xfc000007u);
}

}  // namespace

int main() {
  hash();
  context_words();
  ctxdma_words();
  instance_block(0x50, 0x1000, 16);
  instance_block(0xd9, 0x1000, 16);
  instance_block(0x140, 0x2000, 32);
  notifiers();
  if (g_failed) {
    printf("NvEvoInstanceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoInstanceTest: all passed\n");
  return 0;
}
