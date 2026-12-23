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

// Tiling geometry and the tiler heap (Agx.md 10.13, 10.14; Agx.Firmware.md 5, 7.1, 13.1, 13.2, 13.4): the 10.14 table worked by hand for a
// single-cluster and a clustered render, every validation case, TilingParameters at the table offsets; the heap's Info (offsets typed per
// combination), lists, BlockControl and Stats, growth from the statistics and to a render's minimum while idle and while renders are in
// flight, the absolute limit, slots preferred and reused and all 127 taken, GrowTVB, the TPC reuse, InitBuffer, the scene buffers for one
// and several clusters and G14X, allocation failure at every step, and GrowTVB on one thread against renders on another.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTilerHeap.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

template <class T>
T get(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}
template <class T>
void put(uint8_t* p, T v) {
  memcpy(p, &v, sizeof(T));
}

constexpr uint64_t kKernelStart = 0x4000000000ull, kKernelEnd = 0x4040000000ull;   // 1 GiB: 512 MiB per heap

struct Rig {
  DmaArena arena{448ull << 20};
  NullTlb tlb;
  driver::DmaBuffer pagetables;
  AgxFirmwareSpace space{arena, tlb, 42};
  AgxVm vm{arena, tlb, 42, 3};
  AgxBufferManager manager;
  fw::Combination combination;
  explicit Rig(fw::Combination c) : combination(c) {
    if (!pagetables.allocate(arena, 0x8000, 0x4000) || space.initialize(pagetables.view(), pagetables.bus()) != Status::Ok) abort();
    if (vm.create(kKernelStart, kKernelEnd) != Status::Ok) abort();
  }
  uint8_t* fw(uint64_t gpu) {
    const Optional<uint64_t> p = space.translate(gpu);
    return p.has_value() ? driver::dma_pointer(p.value()) : nullptr;
  }
  uint8_t* user(uint64_t gpu) {
    const Optional<uint64_t> p = vm.translate(gpu);
    return p.has_value() ? driver::dma_pointer(p.value()) : nullptr;
  }
};

void test_tiling() {
  AgxTileInfo t;
  AgxTilingInputs in{1920, 1080, 1, 32, 32, 1, 0, 1, false};
  CHECK(agx_tile_info(in, &t) == Status::Ok);
  CHECK(t.clusters == 1 && t.utiles_per_tile == 1 && t.tiles_x == 60 && t.tiles_y == 34 && t.tiles == 2040);
  CHECK(t.tiles_per_mtile_x == 16 && t.tiles_per_mtile_y == 12 && t.tiles_per_mtile == 192 && t.utiles_per_mtile_x == 16 && t.utiles_per_mtile_y == 12);
  CHECK(t.rgn_size == 240 && t.tilemap_size == 15360 && t.tpc_mtile_stride == 384 && t.tpc_size == 24576);
  CHECK(t.meta1_layer_stride == 0 && t.meta1_blocks == 0 && t.layermeta_size == 0 && t.min_tvb_blocks == 16);
  CHECK(t.te_screen == (33u << 12 | 59u) && t.te_mtile1 == (48u | 32u << 9 | 16u << 18) && t.te_mtile2 == (36u | 24u << 9 | 12u << 18) && t.unk_28 == 0x8000);

  // Clustered, layered, 16 x 16 utiles, eight clusters.
  AgxTilingInputs layered{800, 600, 4, 16, 16, 4, 0, 8, false};
  CHECK(agx_tile_info(layered, &t) == Status::Ok);
  CHECK(t.clusters == 8 && t.utiles_per_tile == 4 && t.tiles_x == 25 && t.tiles_y == 19 && t.tiles == 475);
  CHECK(t.tiles_per_mtile_x == 8 && t.tiles_per_mtile_y == 8 && t.utiles_per_mtile_x == 16 && t.utiles_per_mtile_y == 16);
  CHECK(t.rgn_size == 320 && t.tilemap_size == 81920 && t.tpc_mtile_stride == 512 && t.tpc_size == 1048576);
  CHECK(t.meta1_layer_stride == 1 && t.meta1_blocks == 4 && t.layermeta_size == 0x100 && t.min_tvb_blocks == 15 && t.unk_28 == 0xe003);
  layered.g14x = true;
  CHECK(agx_tile_info(layered, &t) == Status::Ok && t.meta1_blocks == 1);
  layered.flags = tiling::kFlagNoVertexClustering;
  CHECK(agx_tile_info(layered, &t) == Status::Ok && t.clusters == 1 && t.tpc_size == 131072 && t.meta1_layer_stride == 0 && t.min_tvb_blocks == 8);
  // 32 x 16 utiles.
  AgxTilingInputs wide{64, 64, 1, 32, 16, 2, 0, 1, false};
  CHECK(agx_tile_info(wide, &t) == Status::Ok && t.utiles_per_tile_x == 1 && t.utiles_per_tile_y == 2 && t.utiles_per_tile == 2 && t.tiles == 4 &&
        t.tiles_per_mtile_x == 4 && t.utiles_per_mtile_y == 8 && t.min_tvb_blocks == 8);
  // The largest render: 16384 x 16384, 2048 layers, eight clusters; the 64-bit sizes do not wrap.
  AgxTilingInputs largest{16384, 16384, 2048, 16, 16, 4, 0, 8, false};
  CHECK(agx_tile_info(largest, &t) == Status::Ok && t.tiles == 512 * 512 && t.tpc_size == uint64_t{4} * t.tpc_mtile_stride * 16 * 2048 * 8 &&
        t.tpc_size > 0xFFFFFFFFull);

  // Validation (10.14).
  const AgxTilingInputs bad[] = {
      {0, 64, 1, 32, 32, 1, 0, 1, false},     {16385, 64, 1, 32, 32, 1, 0, 1, false}, {64, 0, 1, 32, 32, 1, 0, 1, false},
      {64, 16385, 1, 32, 32, 1, 0, 1, false}, {64, 64, 0, 32, 32, 1, 0, 1, false},    {64, 64, 2049, 32, 32, 1, 0, 1, false},
      {64, 64, 1, 16, 32, 1, 0, 1, false},    {64, 64, 1, 8, 8, 1, 0, 1, false},      {64, 64, 1, 64, 64, 1, 0, 1, false},
      {64, 64, 1, 0, 0, 1, 0, 1, false},      {64, 64, 1, 32, 32, 0, 0, 1, false},    {64, 64, 1, 32, 32, 3, 0, 1, false},
      {64, 64, 1, 32, 32, 8, 0, 1, false},
  };
  for (const AgxTilingInputs& b : bad) CHECK(agx_tile_info(b, &t) == Status::Invalid && t.tiles == 0);
  CHECK(agx_tile_info(AgxTilingInputs{16384, 16384, 2048, 32, 32, 1, 0, 1, false}, &t) == Status::Ok);

  // TilingParameters (7.1, 13.2).
  CHECK(agx_tile_info(in, &t) == Status::Ok);
  uint8_t mem[0xa0];
  memset(mem, 0xEE, sizeof(mem));
  AgxFwView p(ByteView(mem, sizeof(mem)), fw::vertex::TilingParameters::kLayout, fw::Combination::G13_V13_5);
  agx_write_tiling_parameters(p, t, 1920, 1080, 0x12345, 0x10000);
  CHECK(p.ok() && get<uint32_t>(mem) == 240 && get<uint32_t>(mem + 4) == 0x88 && get<uint32_t>(mem + 8) == 0x12345 && get<uint16_t>(mem + 0xc) == 1919 &&
        get<uint16_t>(mem + 0xe) == 1079 && get<uint32_t>(mem + 0x10) == t.te_screen && get<uint32_t>(mem + 0x14) == t.te_mtile1 &&
        get<uint32_t>(mem + 0x18) == t.te_mtile2 && get<uint32_t>(mem + 0x1c) == 192 && get<uint32_t>(mem + 0x20) == 384 && get<uint32_t>(mem + 0x24) == 0x100 &&
        get<uint32_t>(mem + 0x28) == 0x8000 && get<uint32_t>(mem + 0x2c) == 0x10000 && mem[0x30] == 0xEE);
}

// Info offsets typed from Agx.Firmware.md 5.4: page_list, page_list_size, page_count, max_blocks, block_count, block_list, block_ctl,
// last_page, block_size, counter, unk_80, max_pages, max_pages_nomemless.
struct InfoOffsets {
  fw::Combination combination;
  uint32_t size, page_list, page_list_size, page_count, max_blocks, block_count, block_list, block_ctl, last_page, block_size, counter, unk_80,
      max_pages, max_pages_nomemless;
};
constexpr InfoOffsets kInfo[] = {
    {fw::Combination::G13_V12_3, 0xc0, 0x20, 0x28, 0x2c, 0x30, 0x34, 0x3c, 0x44, 0x4c, 0x5c, 0x68, 0x80, 0x84, 0x88},
    {fw::Combination::G13_V13_5, 0xbc, 0x1c, 0x24, 0x28, 0x2c, 0x30, 0x38, 0x40, 0x48, 0x58, 0x64, 0x7c, 0x80, 0x84},
    {fw::Combination::G14X_V13_5, 0xc0, 0x20, 0x28, 0x2c, 0x30, 0x34, 0x3c, 0x44, 0x4c, 0x5c, 0x68, 0x80, 0x84, 0x88},
};

void check_blocks(Rig& rig, AgxTilerHeap& heap, uint32_t blocks) {
  const uint8_t* block_list = rig.user(heap.block_list_gpu());
  const uint8_t* page_list = rig.user(heap.page_list_gpu());
  const uint8_t* control = rig.fw(heap.block_control_gpu());
  CHECK(block_list && page_list && control);
  if (!block_list || !page_list || !control) return;
  CHECK(heap.block_count() == blocks && get<uint32_t>(control) == blocks && get<uint32_t>(control + 4) == blocks);
  for (uint32_t b = 0; b < blocks; ++b) {
    const uint64_t gpu = heap.block_gpu(b);
    CHECK(gpu >= kKernelStart && gpu + tvb::kBlockBytes <= kKernelStart + (kKernelEnd - kKernelStart) / 2 && (gpu & 0x7fff) == 0);
    const uint32_t page = static_cast<uint32_t>(gpu >> 15);
    CHECK(get<uint32_t>(block_list + 8 * b) == page && get<uint32_t>(block_list + 8 * b + 4) == 0);
    for (uint32_t j = 0; j < 4; ++j) CHECK(get<uint32_t>(page_list + 4 * (4 * b + j)) == page + j);
    CHECK(rig.user(gpu + tvb::kBlockBytes - 1) != nullptr);
  }
  CHECK(heap.block_gpu(blocks) == 0);
}

void test_heap_structures() {
  CHECK(tvb::kMaxBlocks == 6579 && tvb::kMaxPages == 26316 && tvb::kMaxBlocksNomemless == 2193 && tvb::kMaxPagesNomemless == 8772);
  for (const InfoOffsets& o : kInfo) {
    Rig rig(o.combination);
    AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, o.combination);
    AgxTilerHeapConfig config{&chip_config(Soc::T8103), 1, tvb::kInitialBlocks};
    CHECK(fw::buffer::Info::kLayout.bytes(o.combination) == o.size);
    CHECK(heap.create(config) == Status::Ok && heap.created() && heap.create(config) == Status::Invalid);
    CHECK(heap.info_gpu() >= fwspace::kPrivateBase && heap.info_gpu() < fwspace::kGpuReadOnlyBase);
    CHECK(heap.stats_gpu() >= fwspace::kSharedBase && heap.counter_gpu() >= fwspace::kSharedBase && heap.block_control_gpu() >= fwspace::kSharedBase);
    // The lists in the upper (firmware-private) half of the VM's kernel range.
    const uint64_t middle = kKernelStart + (kKernelEnd - kKernelStart) / 2;
    CHECK(heap.page_list_gpu() >= middle && heap.block_list_gpu() >= middle && heap.page_list_gpu() < kKernelEnd);
    const uint8_t* info = rig.fw(heap.info_gpu());
    CHECK(info != nullptr);
    if (!info) continue;
    CHECK(get<uint32_t>(info) == 0 && get<int32_t>(info + 8) == 0 && get<int32_t>(info + 0xc) == -1);
    CHECK(get<uint64_t>(info + o.page_list) == heap.page_list_gpu() && get<uint32_t>(info + o.page_list_size) == 4 * 26316 &&
          get<uint32_t>(info + o.max_blocks) == 6579 && get<uint64_t>(info + o.block_list) == heap.block_list_gpu() &&
          get<uint64_t>(info + o.block_ctl) == heap.block_control_gpu() && get<uint32_t>(info + o.block_size) == 0x20000 &&
          get<uint64_t>(info + o.counter) == heap.counter_gpu() && get<uint32_t>(info + o.unk_80) == 1 && get<uint32_t>(info + o.max_pages) == 26316 &&
          get<uint32_t>(info + o.max_pages_nomemless) == 8772);
    // The initial eight blocks, Info up to date (no render in flight).
    CHECK(get<uint32_t>(info + o.page_count) == 32 && get<uint32_t>(info + o.block_count) == 8 && get<uint32_t>(info + o.last_page) == 31);
    check_blocks(rig, heap, 8);
    const uint8_t* stats = rig.fw(heap.stats_gpu());
    CHECK(stats && get<uint32_t>(stats + 0x20) == 1);
    // Growth while idle updates Info too.
    bool grew = false;
    CHECK(heap.ensure_blocks(20, &grew) == Status::Ok && grew);
    CHECK(heap.ensure_blocks(12, &grew) == Status::Ok && !grew);
    check_blocks(rig, heap, 20);
    CHECK(get<uint32_t>(info + o.page_count) == 80 && get<uint32_t>(info + o.block_count) == 20 && get<uint32_t>(info + o.last_page) == 79);
    // The absolute limit: nothing added.
    CHECK(heap.ensure_blocks(6580, &grew) == Status::OutOfMemory && !grew && heap.block_count() == 20);
    // InitBuffer (5.6, 13.4).
    uint8_t cmd[0x20];
    memset(cmd, 0xEE, sizeof(cmd));
    AgxFwView ib(ByteView(cmd, sizeof(cmd)), fw::buffer::InitBuffer::kLayout, o.combination);
    agx_write_init_buffer(ib, 5, AgxRenderBinding{17, true, 20, heap.info_gpu()}, 0x03000500);
    CHECK(ib.ok() && get<uint32_t>(cmd) == 6 && get<uint32_t>(cmd + 4) == 5 && get<uint32_t>(cmd + 8) == 17 && get<uint32_t>(cmd + 0xc) == 0 &&
          get<uint32_t>(cmd + 0x10) == 20 && get<uint64_t>(cmd + 0x14) == heap.info_gpu() && get<uint32_t>(cmd + 0x1c) == 0x03000500);
    CHECK(heap.destroy() == Status::Ok && !heap.created());
  }
  // Bad configurations.
  Rig rig(fw::Combination::G13_V13_5);
  AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, rig.combination);
  CHECK(heap.create(AgxTilerHeapConfig{nullptr, 1, 8}) == Status::Invalid);
  CHECK(heap.create(AgxTilerHeapConfig{&chip_config(Soc::T8103), 0, 8}) == Status::Invalid);
  CHECK(heap.create(AgxTilerHeapConfig{&chip_config(Soc::T8103), 1, 6580}) == Status::Invalid);
  AgxRenderBinding binding;
  CHECK(heap.prepare_render(8, &binding) == Status::Invalid && heap.sync_grow() == Status::Invalid);
}

void test_renders() {
  Rig rig(fw::Combination::G13_V13_5);
  AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, rig.combination);
  CHECK(heap.create(AgxTilerHeapConfig{&chip_config(Soc::T8103), 1, 8}) == Status::Ok);
  uint8_t* info = rig.fw(heap.info_gpu());
  uint8_t* stats = rig.fw(heap.stats_gpu());
  const uint8_t* counter = rig.fw(heap.counter_gpu());
  CHECK(info && stats && counter);
  if (!info || !stats || !counter) return;
  // First render: a slot, and InitBuffer (the firmware has never seen the heap).
  AgxRenderBinding a;
  CHECK(heap.prepare_render(16, &a) == Status::Ok);
  CHECK(a.slot < tvb::kSlots && a.init_buffer && a.block_count == 16 && a.info_gpu == heap.info_gpu() && heap.in_flight() == 1 && heap.slot() == a.slot);
  CHECK(rig.manager.owner(a.slot) == &heap && rig.manager.free_count() == 126);
  CHECK(get<uint32_t>(info + 0x30) == 16);   // grown while idle (before the slot was taken): Info updated
  CHECK(get<uint32_t>(stats + 0x20) == 1);   // reset
  heap.render_queued();
  CHECK(get<uint32_t>(counter) == 1);
  // Second render while the first is in flight: the same slot, no InitBuffer.
  AgxRenderBinding b;
  CHECK(heap.prepare_render(16, &b) == Status::Ok && b.slot == a.slot && !b.init_buffer && b.block_count == 16 && heap.in_flight() == 2);
  heap.render_queued();
  CHECK(get<uint32_t>(counter) == 2);
  // The firmware reports 100 pages used: 2 x 100 / 4 = 50 blocks > 16, so grow to 3 x 100 / 4 = 75. In flight: Info keeps 16.
  put<uint32_t>(stats, 100);
  put<uint32_t>(stats + 0x20, 0);
  AgxRenderBinding c;
  CHECK(heap.prepare_render(8, &c) == Status::Ok && c.slot == a.slot && c.init_buffer && c.block_count == 75);
  CHECK(get<uint32_t>(stats + 0x20) == 1 && get<uint32_t>(info + 0x30) == 16 && get<uint32_t>(info + 0x28) == 64);
  check_blocks(rig, heap, 75);
  // Used below half the heap: no growth.
  put<uint32_t>(stats, 140);   // 70 blocks needed < 75
  AgxRenderBinding d;
  CHECK(heap.prepare_render(8, &d) == Status::Ok && !d.init_buffer && d.block_count == 75);
  // The nomemless cap: 100000 pages would need 50000 blocks; both need and want are capped at 2193.
  put<uint32_t>(stats, 100000);
  AgxRenderBinding e;
  CHECK(heap.prepare_render(8, &e) == Status::Ok && e.block_count == 2193 && e.init_buffer);
  // A huge value from the firmware does not wrap.
  put<uint32_t>(stats, 0xFFFFFFFFu);
  AgxRenderBinding f;
  CHECK(heap.prepare_render(8, &f) == Status::Ok && f.block_count == 2193 && !f.init_buffer);
  // A render minimum past the limit fails and leaves the heap and its in-flight count as they were.
  AgxRenderBinding g;
  CHECK(heap.prepare_render(7000, &g) == Status::OutOfMemory && heap.block_count() == 2193 && heap.in_flight() == 6 && g.slot == tvb::kNoSlot);
  for (int i = 0; i < 6; ++i) heap.render_retired();
  CHECK(heap.in_flight() == 0 && heap.slot() == tvb::kNoSlot && rig.manager.free_count() == 127 && rig.manager.owner(a.slot) == nullptr);
  heap.render_retired();   // an extra retirement is ignored
  CHECK(heap.in_flight() == 0);
  // Idle again: the next render gets its previous slot back and Info is brought up to date (it held 16 blocks).
  AgxRenderBinding h;
  CHECK(heap.prepare_render(8, &h) == Status::Ok && h.slot == a.slot && !h.init_buffer && get<uint32_t>(info + 0x30) == 2193);
  CHECK(heap.destroy() == Status::Busy);
  heap.render_retired();
  // GrowTVB: ten blocks for the heap that holds the slot.
  AgxRenderBinding i;
  CHECK(heap.prepare_render(8, &i) == Status::Ok);
  CHECK(rig.manager.grow(i.slot) == Status::Ok && heap.block_count() == 2203);
  CHECK(rig.manager.grow((i.slot + 1) % tvb::kSlots) == Status::NotFound && rig.manager.grow(127) == Status::Invalid);
  heap.render_retired();
  CHECK(rig.manager.grow(i.slot) == Status::NotFound);   // a late event for a released slot
  // After GrowTVB the firmware has not been told the new size by Info: the next render puts an InitBuffer.
  AgxRenderBinding j;
  CHECK(heap.prepare_render(8, &j) == Status::Ok && j.init_buffer && j.block_count == 2203);
  heap.render_retired();
  CHECK(heap.destroy() == Status::Ok);
}

void test_slots() {
  Rig rig(fw::Combination::G13_V13_5);
  std::vector<std::unique_ptr<AgxTilerHeap>> heaps;
  std::vector<uint32_t> slots;
  for (uint32_t n = 0; n < 128; ++n) {
    heaps.emplace_back(new AgxTilerHeap(rig.space, rig.vm, rig.manager, rig.arena, rig.combination));
    CHECK(heaps.back()->create(AgxTilerHeapConfig{&chip_config(Soc::T8103), 1, 0}) == Status::Ok);
  }
  for (uint32_t n = 0; n < 127; ++n) {
    AgxRenderBinding b;
    CHECK(heaps[n]->prepare_render(0, &b) == Status::Ok && b.slot == n && b.init_buffer);
    slots.push_back(b.slot);
  }
  AgxRenderBinding full;
  CHECK(heaps[127]->prepare_render(1, &full) == Status::Busy && rig.manager.free_count() == 0 && heaps[127]->in_flight() == 0);
  CHECK(heaps[127]->block_count() == 1);   // its growth happened before the slot wait; the blocks stay
  // Releasing slot 40 lets heap 127 in; it gets 40 (the only free one), and heap 40 later gets the least recently released.
  heaps[40]->render_retired();
  CHECK(heaps[127]->prepare_render(1, &full) == Status::Ok && full.slot == 40);
  heaps[10]->render_retired();
  heaps[20]->render_retired();
  AgxRenderBinding back;
  CHECK(heaps[40]->prepare_render(0, &back) == Status::Ok && back.slot == 10 && back.init_buffer);   // its previous (40) is taken
  CHECK(heaps[10]->prepare_render(0, &back) == Status::Ok && back.slot == 20);                       // 10 taken by heap 40 now
  for (uint32_t n = 0; n < 128; ++n) {
    while (heaps[n]->in_flight() != 0) heaps[n]->render_retired();
    CHECK(heaps[n]->destroy() == Status::Ok);
  }
  CHECK(rig.manager.free_count() == 127);
}

void test_tpc_and_scene() {
  struct Case {
    fw::Combination combination;
    Soc soc;
    uint32_t clusters;
    AgxTilingInputs tiling;
  };
  const Case cases[] = {
      {fw::Combination::G13_V12_3, Soc::T8103, 1, {1920, 1080, 1, 32, 32, 1, 0, 1, false}},
      {fw::Combination::G13_V13_5, Soc::T6002, 8, {800, 600, 4, 16, 16, 4, 0, 8, false}},
      {fw::Combination::G14X_V13_5, Soc::T6022, 8, {800, 600, 2, 32, 32, 1, 0, 8, true}},
  };
  for (const Case& cs : cases) {
    Rig rig(cs.combination);
    AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, cs.combination);
    const ChipConfig& chip = chip_config(cs.soc);
    CHECK(heap.create(AgxTilerHeapConfig{&chip, cs.clusters, 8}) == Status::Ok);
    const uint64_t factor = cs.clusters > 1 ? cs.clusters + 1 : 1;
    CHECK(heap.preempt_size(0) == chip.preempt1_size * factor && heap.preempt_size(1) == chip.preempt2_size * factor &&
          heap.preempt_size(2) == chip.preempt3_size * factor && heap.preempt_size(3) == 0);
    // TPC reuse.
    uint64_t t1 = 0, t2 = 0, t3 = 0;
    CHECK(heap.tpc(100, &t1) == Status::Ok && heap.tpc(0x4000, &t2) == Status::Ok && t1 == t2);
    CHECK(heap.tpc(0x4001, &t3) == Status::Ok && t3 != t1 && heap.tpc(0, &t2) == Status::Invalid);
    AgxTileInfo info;
    CHECK(agx_tile_info(cs.tiling, &info) == Status::Ok);
    AgxScene scene(rig.space, rig.vm, cs.combination);
    CHECK(scene.create(heap, info) == Status::Ok && scene.created() && scene.create(heap, info) == Status::Invalid);
    CHECK(scene.scene_gpu() >= fwspace::kSharedBase && scene.scene_gpu() < fwspace::kSharedReadOnlyBase);
    const uint64_t middle = kKernelStart + (kKernelEnd - kKernelStart) / 2;
    for (uint64_t gpu : {scene.user_buffer_gpu(), scene.heap_meta_gpu(), scene.tilemap_gpu(), scene.preempt_gpu(), scene.aux_framebuffer_gpu()})
      CHECK(gpu >= kKernelStart && gpu < middle);
    CHECK(scene.tpc_gpu() >= middle && scene.tpc_gpu() < kKernelEnd && scene.tpc_size() == (info.tpc_size + 0x3fff) / 0x4000 * 0x4000);
    CHECK(scene.preempt2_offset() == heap.preempt_size(0) && scene.preempt3_offset() == heap.preempt_size(0) + heap.preempt_size(1));
    CHECK(rig.user(scene.tilemap_gpu() + info.tilemap_size - 1) != nullptr && rig.user(scene.aux_framebuffer_gpu() + 0x7fff) != nullptr);
    CHECK(rig.user(scene.user_buffer_gpu() + (cs.clusters > 1 ? 0x1007f : 0x7f)) != nullptr);
    CHECK(rig.user(scene.heap_meta_gpu() + 0x200 + info.layermeta_size - 1) != nullptr);
    if (cs.clusters > 1) {
      const uint64_t layermeta = uint64_t{info.layermeta_size} * chip.max_splits;
      const uint64_t meta1 = (uint64_t{info.meta1_blocks} * chip.meta1_blocksize + 0x7f) / 0x80 * 0x80;
      const uint64_t meta2 = (chip.meta2_size + 0x7full) / 0x80 * 0x80, meta3 = (chip.meta3_size + 0x7full) / 0x80 * 0x80;
      CHECK(scene.meta_offset(1) == layermeta && scene.meta_offset(2) == layermeta + meta1 && scene.meta_offset(3) == layermeta + meta1 + meta2 &&
            scene.meta_offset(4) == layermeta + meta1 + meta2 + meta3 && scene.meta_offset(5) == 0);
      CHECK(rig.user(scene.cluster_meta_gpu() + scene.meta_offset(4) + chip.meta4_size - 1) != nullptr);
      CHECK(rig.user(scene.cluster_tilemaps_gpu() + chip.max_splits * info.tilemap_size - 1) != nullptr);
    } else {
      CHECK(scene.cluster_meta_gpu() == 0 && scene.cluster_tilemaps_gpu() == 0);
    }
    const bool g14x = cs.combination == fw::Combination::G14X_V13_5;
    CHECK((scene.control_word_gpu() != 0) == g14x);
    if (g14x) CHECK(scene.control_word_gpu() >= fwspace::kGpuBase && scene.control_word_gpu() < fwspace::kRtkitBase);
    // The Scene structure (5.5, 13.1).
    const uint8_t* s = rig.fw(scene.scene_gpu());
    CHECK(s != nullptr);
    if (s) {
      if (g14x) {
        CHECK(get<uint64_t>(s) == scene.control_word_gpu() && get<uint64_t>(s + 8) == scene.control_word_gpu() && get<uint64_t>(s + 0x28) == scene.user_buffer_gpu() &&
              get<uint64_t>(s + 0x3c) == heap.stats_gpu() && get<uint32_t>(s + 0x44) == 0);
      } else {
        const bool v13 = cs.combination == fw::Combination::G13_V13_5;
        CHECK(get<uint32_t>(s) == 0 && get<uint64_t>(s + 0x18) == scene.user_buffer_gpu() && get<uint64_t>(s + (v13 ? 0x2c : 0x24)) == heap.stats_gpu());
      }
    }
    scene.release();
    CHECK(!scene.created() && scene.tpc_gpu() == 0);
    CHECK(heap.destroy() == Status::Ok);
  }
  // A clustered render on a chip without a clustering configuration.
  Rig rig(fw::Combination::G13_V13_5);
  AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, rig.combination);
  CHECK(heap.create(AgxTilerHeapConfig{&chip_config(Soc::T8103), 2, 8}) == Status::Ok);
  AgxTileInfo info;
  CHECK(agx_tile_info(AgxTilingInputs{64, 64, 1, 32, 32, 1, 0, 2, false}, &info) == Status::Ok);
  AgxScene scene(rig.space, rig.vm, rig.combination);
  CHECK(scene.create(heap, info) == Status::Invalid);
  AgxTilerHeap uncreated(rig.space, rig.vm, rig.manager, rig.arena, rig.combination);
  CHECK(scene.create(uncreated, info) == Status::Invalid);
}

void test_out_of_memory() {
  // Heap creation.
  bool created = false;
  for (uint32_t n = 0; n < 200 && !created; ++n) {
    Rig rig(fw::Combination::G14X_V13_5);
    AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, rig.combination);
    rig.arena.fail_after(n);
    const Status s = heap.create(AgxTilerHeapConfig{&chip_config(Soc::T6022), 8, 8});
    rig.arena.clear_failures();
    if (s == Status::Ok) {
      created = true;
      check_blocks(rig, heap, 8);
    } else {
      CHECK(s == Status::OutOfMemory && !heap.created());
    }
  }
  CHECK(created);
  // Growth: a failure adds no block.
  {
    Rig rig(fw::Combination::G13_V13_5);
    AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, rig.combination);
    CHECK(heap.create(AgxTilerHeapConfig{&chip_config(Soc::T8103), 1, 8}) == Status::Ok);
    for (uint32_t n = 0; n < 4; ++n) {
      rig.arena.fail_after(n, true);
      const Status s = heap.ensure_blocks(8 + 40);   // 40 blocks: several 512 KiB chunks
      rig.arena.clear_failures();
      CHECK(s == Status::OutOfMemory && heap.block_count() == 8);
      check_blocks(rig, heap, 8);
    }
    AgxRenderBinding b;
    rig.arena.fail_after(0, true);
    CHECK(heap.prepare_render(48, &b) == Status::OutOfMemory && heap.in_flight() == 0);
    rig.arena.clear_failures();
    CHECK(heap.prepare_render(48, &b) == Status::Ok && b.block_count == 48);
    heap.render_retired();
  }
  // Scene creation.
  bool scene_made = false;
  for (uint32_t n = 0; n < 64 && !scene_made; ++n) {
    Rig rig(fw::Combination::G13_V13_5);
    AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, rig.combination);
    CHECK(heap.create(AgxTilerHeapConfig{&chip_config(Soc::T6002), 8, 8}) == Status::Ok);
    AgxTileInfo info;
    CHECK(agx_tile_info(AgxTilingInputs{800, 600, 4, 16, 16, 4, 0, 8, false}, &info) == Status::Ok);
    AgxScene scene(rig.space, rig.vm, rig.combination);
    rig.arena.fail_after(n);
    const Status s = scene.create(heap, info);
    rig.arena.clear_failures();
    if (s == Status::Ok) scene_made = true;
    else CHECK(s == Status::OutOfMemory && !scene.created() && scene.user_buffer_gpu() == 0 && scene.tpc_gpu() == 0);
  }
  CHECK(scene_made);
}

// GrowTVB events on one thread against renders on another (the firmware and the submit path).
void test_threads() {
  Rig rig(fw::Combination::G13_V13_5);
  AgxTilerHeap heap(rig.space, rig.vm, rig.manager, rig.arena, rig.combination);
  CHECK(heap.create(AgxTilerHeapConfig{&chip_config(Soc::T8103), 1, 8}) == Status::Ok);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> grown{0};
  std::thread events([&] {
    while (!stop.load() && grown.load() < 60) {   // 60 x 10 blocks stay well inside the VM's heap
      for (uint32_t slot = 0; slot < 4; ++slot) {
        const Status s = rig.manager.grow(slot);
        CHECK(s == Status::Ok || s == Status::NotFound);
        if (s == Status::Ok) grown.fetch_add(1);
      }
      std::this_thread::yield();
    }
  });
  std::thread submitter([&] {
    for (uint32_t i = 0; i < 300; ++i) {
      AgxRenderBinding b;
      const Status s = heap.prepare_render(8, &b);
      CHECK(s == Status::Ok);
      if (s != Status::Ok) continue;
      heap.render_queued();
      if (i % 3 == 0) heap.render_retired();
      if (i % 3 == 2) {
        while (heap.in_flight() != 0) heap.render_retired();
      }
    }
    while (heap.in_flight() != 0) heap.render_retired();
  });
  submitter.join();
  stop.store(true);
  events.join();
  CHECK(heap.in_flight() == 0 && rig.manager.free_count() == 127);
  CHECK(heap.block_count() == 8 + 10 * grown.load());
  check_blocks(rig, heap, heap.block_count());
  CHECK(heap.destroy() == Status::Ok);
}

}  // namespace

int main() {
  test_tiling();
  test_heap_structures();
  test_renders();
  test_slots();
  test_tpc_and_scene();
  test_out_of_memory();
  test_threads();
  if (g_failed != 0) {
    printf("AgxTilerHeapTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxTilerHeapTest: all passed\n");
  return 0;
}
