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

// Render commands (Agx.md 10.14, 10.11, 10.13, 10.16, 17.4; Agx.Firmware.md 3.7 to 3.10, 4.1, 5.6, 7, 8, 13.2 to 13.4, 14.1 and 14.2): the
// 240-byte user command decoder (every field, zero-extension at every length, bit flips), the validation of 10.14, the derived values worked
// by hand, the two work items for all five firmware combinations read back at offsets typed from the tables (RunVertex, RunFragment, their
// JobParameters, TilingParameters, the four Start/Finalize operations, the Barrier and the InitBuffer), the G14X register lists entry by entry
// (57 and 67), the microsequences walked with and without user timestamps and attachments, single-cluster and clustered scenes, missing
// inputs, allocation failure at every step, and both passes on real vertex and fragment work queues: ring entries in order (Barrier before
// RunFragment, InitBuffer before RunVertex), completion through the stamps, the ring room the prefixes take and give back.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRender.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

struct Doorbells final : IAgxFirmwareSender {
  std::vector<uint64_t> sent;
  Status send(uint8_t endpoint, uint64_t payload) override {
    sent.push_back((uint64_t{endpoint} << 56) | payload);
    return Status::Ok;
  }
};

struct Sink final : IAgxCompletionSink {
  std::vector<std::pair<uint64_t, Status>> done;
  void completed(uint64_t cookie, Status error) override { done.push_back({cookie, error}); }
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

constexpr uint32_t kNo = 0xFFFFFFFFu;

struct Case {
  FirmwareLayout layout;
  uint32_t index;
  Soc soc;
};
constexpr Case kCases[] = {
    {{GpuLayout::G13, FirmwareVersion::V12_3}, 0, Soc::T8103}, {{GpuLayout::G14, FirmwareVersion::V12_4}, 1, Soc::T8112},
    {{GpuLayout::G13, FirmwareVersion::V13_5}, 2, Soc::T6000}, {{GpuLayout::G14, FirmwareVersion::V13_5}, 3, Soc::T8112},
    {{GpuLayout::G14X, FirmwareVersion::V13_5}, 4, Soc::T6022},
};

constexpr uint64_t kKernelStart = 0x4000000000ull, kKernelEnd = 0x4040000000ull;

struct Rig {
  DmaArena arena{512ull << 20};
  NullTlb tlb;
  FakeDriverTime time;
  driver::DmaBuffer pagetables, pipe_state, pipe_ring;
  AgxFirmwareSpace space{arena, tlb, 42};
  AgxVm vm{arena, tlb, 42, 3};
  AgxBufferManager manager;
  AgxAllocation shared, firmware;
  Optional<AgxEventSlots> slots;
  Optional<AgxEventRouter> router;
  Optional<AgxTxChannel> pipe;
  Doorbells doorbells;
  Sink sink;
  FirmwareLayout layout;
  fw::Combination combination;

  explicit Rig(FirmwareLayout l) : layout(l), combination(combination_of(l)) {
    if (!pagetables.allocate(arena, 0x8000, 0x4000) || space.initialize(pagetables.view(), pagetables.bus()) != Status::Ok) abort();
    if (vm.create(kKernelStart, kKernelEnd) != Status::Ok) abort();
    if (space.allocate(AgxKernelHeap::Shared, 512, 0x80, &shared) != Status::Ok || space.allocate(AgxKernelHeap::Private, 512, 0x80, &firmware) != Status::Ok) abort();
    slots.emplace(shared.cpu, shared.gpu, firmware.cpu, firmware.gpu);
    slots->initialize();
    router.emplace(*slots);
    const uint32_t bytes = run_work_queue_message_bytes(l);
    if (!pipe_state.allocate(arena, 0x30, 0x80) || !pipe_ring.allocate(arena, 0x100 * bytes, 0x80)) abort();
    pipe.emplace(pipe_state.view(), pipe_ring.view(), AgxRingState::channel(), bytes, 0x100, time);
  }
  const uint8_t* cpu(uint64_t gpu) {
    const Optional<uint64_t> physical = space.translate(gpu);
    return physical.has_value() ? driver::dma_pointer(physical.value()) : nullptr;
  }
  void stamp(uint32_t slot, uint32_t value) { __atomic_store_n(reinterpret_cast<uint32_t*>(shared.cpu.data() + slot * 4), value, __ATOMIC_RELEASE); }
};

AgxRenderCommand sample_command() {
  AgxRenderCommand c;
  c.flags = tiling::kFlagVertexScratch | tiling::kFlagProcessEmptyTiles | tiling::kFlagDbiasIsInt;
  c.isp_zls_pixels = 0x00770077;
  c.vdm_ctrl_stream_base = 0x1500000000ull;
  c.vertex_helper = AgxHelperProgram{0x20001, 0x10000, 0x1700000040ull};
  c.fragment_helper = AgxHelperProgram{0x30001, 0x20000, 0x1700000080ull};
  c.isp_scissor_base = 0x1510000000ull;
  c.isp_dbias_base = 0x1520000000ull;
  c.isp_oclqry_base = 0x1530000000ull;
  c.depth = AgxZlsBuffer{0x1600000000ull, 0x1610000000ull, 0x400, 0x40};
  c.stencil = AgxZlsBuffer{0x1620000000ull, 0x1630000000ull, 0x100, 0x10};
  c.zls_ctrl = 0x0000000c00030001ull;
  c.ppp_multisamplectl = 0x88888888ull;
  c.sampler_heap = 0x1800000000ull;
  c.ppp_ctrl = 0x12345;
  c.width = 1920;
  c.height = 1080;
  c.layers = 1;
  c.sampler_count = 7;
  c.utile_width = 32;
  c.utile_height = 32;
  c.samples = 1;
  c.sample_size = 8;
  c.isp_merge_upper_x = 0x3f800000;
  c.isp_merge_upper_y = 0x40000000;
  c.bg = AgxBgEot{0x1101, 0x2202};
  c.eot = AgxBgEot{0x3303, 0x4404};
  c.partial_bg = AgxBgEot{0x5505, 0x6606};
  c.partial_eot = AgxBgEot{0x7707, 0x8808};
  c.isp_bgobjdepth = 0x3f000000;
  c.isp_bgobjvals = 0x12;
  return c;
}

// --- Decoder and validation

void test_decode() {
  uint8_t bytes[260] = {};
  for (uint32_t i = 0; i < 240; ++i) bytes[i] = static_cast<uint8_t>(i + 1);
  memset(bytes + 240, 0xEE, 20);   // past the structure: ignored
  const AgxRenderCommand c = agx_decode_render_command(ConstByteView(bytes, sizeof(bytes)));
  // Offsets of 17.4.
  CHECK(c.flags == get<uint32_t>(bytes) && c.isp_zls_pixels == get<uint32_t>(bytes + 4) && c.vdm_ctrl_stream_base == get<uint64_t>(bytes + 8));
  CHECK(c.vertex_helper.binary == get<uint32_t>(bytes + 16) && c.vertex_helper.cfg == get<uint32_t>(bytes + 20) && c.vertex_helper.data == get<uint64_t>(bytes + 24));
  CHECK(c.fragment_helper.binary == get<uint32_t>(bytes + 32) && c.fragment_helper.data == get<uint64_t>(bytes + 40));
  CHECK(c.isp_scissor_base == get<uint64_t>(bytes + 48) && c.isp_dbias_base == get<uint64_t>(bytes + 56) && c.isp_oclqry_base == get<uint64_t>(bytes + 64));
  CHECK(c.depth.base == get<uint64_t>(bytes + 72) && c.depth.comp_base == get<uint64_t>(bytes + 80) && c.depth.stride == get<uint32_t>(bytes + 88) &&
        c.depth.comp_stride == get<uint32_t>(bytes + 92));
  CHECK(c.stencil.base == get<uint64_t>(bytes + 96) && c.stencil.comp_stride == get<uint32_t>(bytes + 116));
  CHECK(c.zls_ctrl == get<uint64_t>(bytes + 120) && c.ppp_multisamplectl == get<uint64_t>(bytes + 128) && c.sampler_heap == get<uint64_t>(bytes + 136));
  CHECK(c.ppp_ctrl == get<uint32_t>(bytes + 144) && c.width == get<uint16_t>(bytes + 148) && c.height == get<uint16_t>(bytes + 150) &&
        c.layers == get<uint16_t>(bytes + 152) && c.sampler_count == get<uint16_t>(bytes + 154));
  CHECK(c.utile_width == 157 && c.utile_height == 158 && c.samples == 159 && c.sample_size == 160);
  CHECK(c.isp_merge_upper_x == get<uint32_t>(bytes + 160) && c.isp_merge_upper_y == get<uint32_t>(bytes + 164));
  CHECK(c.bg.usc == get<uint32_t>(bytes + 168) && c.bg.rsrc_spec == get<uint32_t>(bytes + 172) && c.eot.usc == get<uint32_t>(bytes + 176) &&
        c.partial_bg.rsrc_spec == get<uint32_t>(bytes + 188) && c.partial_eot.usc == get<uint32_t>(bytes + 192));
  CHECK(c.isp_bgobjdepth == get<uint32_t>(bytes + 200) && c.isp_bgobjvals == get<uint32_t>(bytes + 204));
  CHECK(c.ts_vertex[0] == get<uint32_t>(bytes + 208) && c.ts_vertex[3] == get<uint32_t>(bytes + 220) && c.ts_fragment[0] == get<uint32_t>(bytes + 224) &&
        c.ts_fragment[3] == get<uint32_t>(bytes + 236));
  // Every truncation zero-extends.
  for (uint32_t n = 0; n <= 240; ++n) {
    const AgxRenderCommand t = agx_decode_render_command(ConstByteView(bytes, n));
    CHECK(t.width == (n >= 150 ? c.width : n == 149 ? (c.width & 0xff) : 0));
    CHECK(t.ts_fragment[3] == (n == 240 ? c.ts_fragment[3] : n > 236 ? (c.ts_fragment[3] & ((1u << (8 * (n - 236))) - 1)) : 0u));
    CHECK(t.flags == (n >= 4 ? c.flags : n == 0 ? 0u : (c.flags & ((1u << (8 * n)) - 1))));
  }
}

void test_validate() {
  AgxRenderCommand c = sample_command();
  AgxTileInfo t;
  CHECK(agx_validate_render_command(c, 1, false, &t) == Status::Ok && t.tiles == 2040);
  // Flags: only bits 0, 1, 2 and 18.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    c = sample_command();
    c.flags = 1u << bit;
    const bool known = bit == 0 || bit == 1 || bit == 2 || bit == 18;
    CHECK((agx_validate_render_command(c, 1, false, &t) == Status::Ok) == known);
  }
  const auto refused = [&](void (*edit)(AgxRenderCommand&)) {
    AgxRenderCommand e = sample_command();
    edit(e);
    AgxTileInfo info;
    return agx_validate_render_command(e, 1, false, &info) == Status::Invalid;
  };
  CHECK(refused([](AgxRenderCommand& e) { e.width = 0; }));
  CHECK(refused([](AgxRenderCommand& e) { e.height = 0; }));
  CHECK(refused([](AgxRenderCommand& e) { e.width = 16385; }));
  CHECK(refused([](AgxRenderCommand& e) { e.height = 16385; }));
  CHECK(refused([](AgxRenderCommand& e) { e.utile_width = 16; }));    // 16 x 32
  CHECK(refused([](AgxRenderCommand& e) { e.utile_height = 8; }));
  CHECK(refused([](AgxRenderCommand& e) { e.samples = 3; }));
  CHECK(refused([](AgxRenderCommand& e) { e.samples = 8; }));
  CHECK(refused([](AgxRenderCommand& e) { e.layers = 0; }));
  AgxRenderCommand edge = sample_command();
  edge.width = edge.height = 16384;
  CHECK(agx_validate_render_command(edge, 1, false, &t) == Status::Ok);
  // Every single-bit flip of the 240 bytes either validates or is refused; it never reads past the structure.
  const AgxRenderCommand base = sample_command();
  uint8_t raw[240] = {};
  put<uint32_t>(raw, base.flags);
  put<uint16_t>(raw + 148, base.width);
  put<uint16_t>(raw + 150, base.height);
  put<uint16_t>(raw + 152, base.layers);
  raw[156] = 32;
  raw[157] = 32;
  raw[158] = 1;
  CHECK(agx_validate_render_command(agx_decode_render_command(ConstByteView(raw, 240)), 1, false, &t) == Status::Ok);
  uint32_t refusals = 0;
  for (uint32_t bit = 0; bit < 240 * 8; ++bit) {
    uint8_t f[240];
    memcpy(f, raw, 240);
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    refusals += agx_validate_render_command(agx_decode_render_command(ConstByteView(f, 240)), 1, false, &t) != Status::Ok;
  }
  CHECK(refusals > 40 && refusals < 240 * 8);
}

void test_derived() {
  // G13, 1920 x 1080, one layer, 32 x 32 utiles, one sample of 8 bytes, PROCESS_EMPTY_TILES and DBIAS_IS_INT, no clustering.
  const AgxRenderCommand c = sample_command();
  AgxTileInfo t;
  CHECK(agx_validate_render_command(c, 1, false, &t) == Status::Ok);
  AgxRenderDerived d = agx_render_derived(c, t, chip_config(Soc::T8103), fw::Combination::G13_V13_5);
  CHECK(!d.clustering && d.tile_config == 0x10280 && d.utile_config == (2u << 12 | 2u << 14) && d.blocks_per_utile == 4);
  CHECK(d.isp_mtile_size == (12u | 16u << 16) && d.isp_ctl == (0xc000u | 1u << 18) && d.load_bgobjvals == 0x412 && d.g14_unk == 0);
  CHECK(d.tiling_control == 0xa041 && d.tiling_control_2 == 0 && d.vtx_unk_f0 == 0x1c);
  // G14X, 800 x 600, four layers, 16 x 16 utiles, four samples of 4 bytes, clustered on a T6022.
  AgxRenderCommand l = sample_command();
  l.flags = 0;
  l.width = 800;
  l.height = 600;
  l.layers = 4;
  l.utile_width = l.utile_height = 16;
  l.samples = 4;
  l.sample_size = 4;
  const ChipConfig& big = chip_config(Soc::T6022);
  CHECK(agx_validate_render_command(l, big.max_num_clusters, true, &t) == Status::Ok && t.clusters == big.max_num_clusters);
  d = agx_render_derived(l, t, big, fw::Combination::G14X_V13_5);
  CHECK(d.clustering && d.tile_config == 0x281 && d.utile_config == (1u << 12 | 1u << 14 | 2u) && d.blocks_per_utile == 2);
  CHECK(d.load_bgobjvals == 0x12 && d.g14_unk == 0x04040404 && d.tiling_control == big.tiling_control && d.tiling_control_2 == 4 && d.vtx_unk_f0 == 0x1c);
  CHECK(d.frg_tilecfg == (0x36011ull | 24ull << 44 | 18ull << 53 | 0x2000000000ull | 0x100000000ull | uint64_t{0x5000} << 28));
  // G13 clustered (T6000): vtx_unk_f0 = 0x1c + align(meta1_blocks, 4); the tiling control without the no-clustering bit.
  l.width = 1920;
  l.height = 1080;
  CHECK(agx_validate_render_command(l, 2, false, &t) == Status::Ok && t.meta1_blocks > 0);
  d = agx_render_derived(l, t, chip_config(Soc::T6000), fw::Combination::G13_V13_5);
  CHECK(d.tiling_control == 0xa540 && d.vtx_unk_f0 == 0x1c + ((t.meta1_blocks + 3) & ~3u));
  l.flags = tiling::kFlagNoVertexClustering;
  CHECK(agx_validate_render_command(l, 2, false, &t) == Status::Ok);
  d = agx_render_derived(l, t, chip_config(Soc::T6000), fw::Combination::G13_V13_5);
  CHECK(!d.clustering && d.tiling_control == 0xa541 && d.vtx_unk_f0 == 0x1c);
}

// --- The work items

// Offsets typed from Agx.Firmware.md 7.4 (RunVertex), 8.8 (RunFragment) and 3.7 to 3.10.
struct Offsets {
  uint32_t v_size, v_counter, v_vm_slot, v_notifier, v_buffer_slot, v_buffer, v_scene, v_kbuf, v_jp1, v_tiling, v_registers, v_tpc, v_tpc_size, v_seq,
      v_seq_size, v_frag_slot, v_frag_value, v_unk_pointee, v_jp2, v_encoder, v_uses_scratch, v_meta, v_unk_buf_0, v_command_time, v_ts, v_user_ts,
      v_client_sequence, v_unk_ts;
  uint32_t f_size, f_counter, f_vm_slot, f_seq, f_seq_size, f_notifier, f_buffer, f_scene, f_kbuf, f_tilemap, f_ppp, f_samples, f_tpm_y, f_merge_x,
      f_tile_count, f_jp1, f_jp2, f_registers, f_jp3, f_unk_758, f_busy, f_overflow, f_encoder, f_empty_tiles, f_no_clear, f_unk_pointee, f_meta,
      f_unk_buf_0, f_unk_buf_10, f_command_time, f_ts, f_user_ts, f_client_sequence, f_unk_ts;
  uint32_t sv_size, fv_size, fv_restart, fv_has_att, sf_size, sf_attachments, ff_size, ff_restart, ff_has_att, ts_size;
};
constexpr Offsets kOffsets[5] = {
    {0x5e0, kNo, 0x4, 0xc, 0x14, 0x1c, 0x24, 0x2c, 0x38, 0x3bc, kNo, 0x45c, 0x464, 0x46c, 0x474, 0x478, 0x47c, 0x480, 0x488, 0x528, 0x560, 0x564, 0x594,
     0x5ac, 0x5b4, 0x5c4, 0x5d4, kNo,
     0x930, kNo, 0x4, 0xc, 0x14, 0x18, 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x4c, 0x60, 0x70, 0x78, 0x3c0, kNo, 0x4b0, 0x758, 0x870, 0x874, 0x87c, 0x8a4,
     0x8a8, 0x8b0, 0x8b4, 0x8e4, 0x8f4, 0x8fc, 0x904, 0x914, 0x924, kNo,
     0x17c, 0x74, 0x6c, 0x70, 0x194, 0x8c, 0x9c, 0x94, 0x98, 0x34},
    {0x5e0, kNo, 0x4, 0xc, 0x14, 0x1c, 0x24, 0x2c, 0x38, 0x3bc, kNo, 0x45c, 0x464, 0x46c, 0x474, 0x478, 0x47c, 0x480, 0x488, 0x528, 0x560, 0x564, 0x594,
     0x5ac, 0x5b4, 0x5c4, 0x5d4, kNo,
     0x930, kNo, 0x4, 0xc, 0x14, 0x18, 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x4c, 0x60, 0x70, 0x78, 0x3c0, kNo, 0x4b0, 0x758, 0x870, 0x874, 0x87c, 0x8a4,
     0x8a8, 0x8b0, 0x8b4, 0x8e4, 0x8f4, 0x8fc, 0x904, 0x914, 0x924, kNo,
     0x17c, 0x7c, 0x74, 0x78, 0x194, 0x8c, 0xa4, 0x9c, 0xa0, 0x34},
    {0x608, 0x4, 0xc, 0x14, 0x1c, 0x24, 0x2c, 0x34, 0x40, 0x3c4, kNo, 0x464, 0x46c, 0x474, 0x47c, 0x480, 0x484, 0x488, 0x490, 0x530, 0x568, 0x56c, 0x59c,
     0x5b4, 0x5bc, 0x5cc, 0x5dc, 0x5e5,
     0x96c, 0x4, 0xc, 0x14, 0x1c, 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x50, 0x54, 0x68, 0x78, 0x80, 0x3c8, kNo, 0x4b8, 0x770, 0x888, 0x88c, 0x894, 0x8bc,
     0x8c0, 0x8c8, 0x8d0, 0x900, 0x910, 0x918, 0x920, 0x930, 0x940, 0x949,
     0x18c, 0x84, 0x6c, 0x70, 0x1ac, 0x94, 0xb4, 0x9c, 0xa0, 0x3c},
    {0x608, 0x4, 0xc, 0x14, 0x1c, 0x24, 0x2c, 0x34, 0x40, 0x3c4, kNo, 0x464, 0x46c, 0x474, 0x47c, 0x480, 0x484, 0x488, 0x490, 0x530, 0x568, 0x56c, 0x59c,
     0x5b4, 0x5bc, 0x5cc, 0x5dc, 0x5e5,
     0x96c, 0x4, 0xc, 0x14, 0x1c, 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x50, 0x54, 0x68, 0x78, 0x80, 0x3c8, kNo, 0x4b8, 0x770, 0x888, 0x88c, 0x894, 0x8bc,
     0x8c0, 0x8c8, 0x8d0, 0x900, 0x910, 0x918, 0x920, 0x930, 0x940, 0x949,
     0x18c, 0x84, 0x6c, 0x70, 0x1ac, 0x94, 0xb4, 0x9c, 0xa0, 0x3c},
    {0x8f4, 0x4, 0xc, 0x14, 0x1c, 0x24, 0x2c, 0x34, kNo, kNo, 0x40, 0x750, 0x758, 0x760, 0x768, 0x76c, 0x770, 0x774, 0x77c, 0x81c, 0x854, 0x858, 0x888,
     0x8a0, 0x8a8, 0x8b8, 0x8c8, 0x8d1,
     0xc44, 0x4, 0xc, 0x14, 0x1c, 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x50, 0x54, 0x68, 0x78, kNo, kNo, 0x80, 0x790, 0xa48, 0xb60, 0xb64, 0xb6c, 0xb94,
     0xb98, 0xba0, 0xba8, 0xbd8, 0xbe8, 0xbf0, 0xbf8, 0xc08, 0xc18, 0xc21,
     0x194, 0x84, 0x6c, 0x70, 0x1b4, 0x9c, 0xb4, 0x9c, 0xa0, 0x3c},
};

// Fragment JobParameters1 offsets (8.5) per combination.
struct FragmentP1 {
  uint32_t zls_pixels, zls_ctrl, g14_unk, z_load, tilemap, mtile_stride, tile_config, aux_fb, usc, helper, unk_158;
};
constexpr FragmentP1 kFragmentP1[5] = {
    {0x40, 0x50, kNo, 0x58, 0xd8, 0xe8, 0xf8, 0x100, 0x138, 0x148, 0x158},
    {0x40, 0x50, 0x58, 0x68, 0x108, 0x118, 0x128, 0x130, 0x168, 0x178, 0x188},
    {0x48, 0x58, kNo, 0x60, 0xe0, 0xf0, 0x100, 0x108, 0x140, 0x150, 0x160},
    {0x48, 0x58, 0x60, 0x70, 0x110, 0x120, 0x130, 0x138, 0x170, 0x180, 0x190},
    {0x48, 0x58, 0x60, 0x70, 0x110, 0x120, 0x130, 0x138, 0x170, 0x180, 0x190},
};

struct Render {
  Rig& rig;
  const Case& cs;
  const ChipConfig& chip;
  AgxRenderCommand command = sample_command();
  AgxTileInfo info;
  AgxTilerHeap heap;
  AgxScene scene;
  AgxRenderBinding binding;
  AgxAttachments vertex_attachments, fragment_attachments;
  AgxRenderInputs in;
  AgxRenderJob job;
  Render(Rig& r, const Case& c, bool clustered)
      : rig(r), cs(c), chip(chip_config(c.soc)), heap(r.space, r.vm, r.manager, r.arena, r.combination), scene(r.space, r.vm, r.combination),
        job(r.space, r.combination) {
    if (!clustered) command.flags |= tiling::kFlagNoVertexClustering;
    if (agx_validate_render_command(command, chip.max_num_clusters, c.layout.gpu == GpuLayout::G14X, &info) != Status::Ok) abort();
    AgxTilerHeapConfig config;
    config.chip = &chip;
    config.clusters = chip.max_num_clusters;
    if (heap.create(config) != Status::Ok || heap.prepare_render(info.min_tvb_blocks, &binding) != Status::Ok || scene.create(heap, info) != Status::Ok) abort();
    vertex_attachments.count = 1;
    vertex_attachments.list[0].address = 0x1900000000ull;
    vertex_attachments.list[0].cache_lines = 4;
    fragment_attachments.count = 2;
    fragment_attachments.list[0].address = 0x1910000000ull;
    fragment_attachments.list[1].address = 0x1920000000ull;
    in.command = &command;
    in.tiling = &info;
    in.chip = &chip;
    in.heap = &heap;
    in.scene = &scene;
    in.binding = binding;
    in.vertex_event = AgxEventInfo{9, 0x09000300, 0xffffffa800000024ull, 0xffffffa000000024ull, 5, 0xffffffa000aaaa00ull};
    in.fragment_event = AgxEventInfo{10, 0x0a000700, 0xffffffa800000028ull, 0xffffffa000000028ull, 11, 0xffffffa000bbbb00ull};
    in.queue_id = 0x2b5;
    in.usc_exec_base = 0x1100000000ull;
    in.vm_slot = 6;
    in.notifier_gpu = 0xffffffa000123400ull;
    in.notifier_buf_gpu = 0xffffffa0001234a8ull;
    in.vertex_stats_gpu = 0xffffffa000456700ull;
    in.fragment_stats_gpu = 0xffffffa000456800ull;
    in.counter = 40;
    in.flush_stamps = true;
    in.core_masks[0] = 0xff;
    in.core_masks[1] = 0x7f;
  }
  ~Render() {
    job.release();
    scene.release();
    heap.render_retired();
    (void)heap.destroy();
  }
};

void check_render(Render& r, bool timestamps, bool attachments) {
  Rig& rig = r.rig;
  const Case& cs = r.cs;
  const Offsets& o = kOffsets[cs.index];
  const bool g14x = cs.layout.gpu == GpuLayout::G14X, g13 = cs.layout.gpu == GpuLayout::G13, v13 = cs.layout.version == FirmwareVersion::V13_5;
  const AgxRenderCommand& cmd = r.command;
  const AgxTileInfo& t = r.info;
  const AgxRenderInputs& in = r.in;
  const AgxRenderDerived d = agx_render_derived(cmd, t, r.chip, rig.combination);
  const AgxRenderJob& job = r.job;
  const uint64_t vptr = job.vertex_command_gpu(), fptr = job.fragment_command_gpu();
  const uint8_t* v = rig.cpu(vptr);
  const uint8_t* f = rig.cpu(fptr);
  CHECK(v != nullptr && f != nullptr);
  if (v == nullptr || f == nullptr) return;
  CHECK(vptr >= fwspace::kGpuReadOnlyBase && vptr < fwspace::kSharedBase && fptr >= fwspace::kGpuReadOnlyBase && fptr < fwspace::kSharedBase);
  CHECK(job.timestamps_gpu() >= fwspace::kSharedBase && job.timestamps_gpu() < fwspace::kSharedReadOnlyBase);
  const uint64_t info_gpu = r.heap.info_gpu(), scene_gpu = r.scene.scene_gpu(), heapmeta = r.scene.heap_meta_gpu();
  const uint64_t pre1 = r.scene.preempt_gpu(), pre2 = pre1 + r.scene.preempt2_offset(), pre3 = pre1 + r.scene.preempt3_offset();
  // The render clusters when the chip has several clusters and it does not set NO_VERTEX_CLUSTERING; the scene has the clustering buffers
  // whenever the chip has several clusters (the reference allocates them by the chip), and the commands name them whenever they exist.
  const bool render_clustered = t.clusters > 1, clustered = r.chip.max_num_clusters > 1;
  CHECK((r.scene.cluster_meta_gpu() != 0) == clustered);

  // RunVertex (13.4).
  CHECK(get<uint32_t>(v) == 0);
  if (o.v_counter != kNo) CHECK(get<uint64_t>(v + o.v_counter) == in.counter + 1);
  CHECK(get<uint32_t>(v + o.v_vm_slot) == 6 && get<uint64_t>(v + o.v_notifier) == in.notifier_gpu && get<uint32_t>(v + o.v_buffer_slot) == r.binding.slot);
  CHECK(get<uint64_t>(v + o.v_buffer) == info_gpu && get<uint64_t>(v + o.v_scene) == scene_gpu && get<uint64_t>(v + o.v_kbuf) == r.heap.kernel_buffer_gpu());
  CHECK(get<uint64_t>(v + o.v_tpc) == r.scene.tpc_gpu() && get<uint64_t>(v + o.v_tpc_size) == t.tpc_size);
  CHECK(get<uint64_t>(v + o.v_seq) == job.vertex_microsequence_gpu() && get<uint32_t>(v + o.v_seq_size) == job.vertex_microsequence_bytes());
  CHECK(get<uint32_t>(v + o.v_frag_slot) == 10 && get<uint32_t>(v + o.v_frag_value) == 0x0a000800);
  CHECK(get<uint64_t>(v + o.v_jp2 + 0x1c) == pre1);
  CHECK(get<uint32_t>(v + o.v_encoder + 0x14) == 0xffffffffu && get<uint64_t>(v + o.v_encoder + 0x18) == cmd.sampler_heap && get<uint32_t>(v + o.v_encoder + 0x20) == 7 &&
        get<uint32_t>(v + o.v_encoder + 0x24) == 8);
  CHECK(get<uint32_t>(v + o.v_uses_scratch) == 1);
  const uint8_t* vm = v + o.v_meta;
  CHECK(get<uint64_t>(vm + 4) == in.vertex_event.stamp_gpu && get<uint64_t>(vm + 0xc) == in.vertex_event.fw_stamp_gpu && get<uint32_t>(vm + 0x14) == 0x09000400 &&
        get<uint32_t>(vm + 0x18) == 9 && get<uint32_t>(vm + 0x20) == 1 && get<uint32_t>(vm + 0x28) == 5);
  const uint64_t vts = job.timestamps_gpu();
  CHECK(get<uint64_t>(v + o.v_ts) == vts && get<uint64_t>(v + o.v_ts + 8) == vts + 8);
  CHECK(get<uint64_t>(v + o.v_user_ts) == in.vertex_timestamps.start && get<uint64_t>(v + o.v_user_ts + 8) == in.vertex_timestamps.end);
  CHECK(v[o.v_client_sequence] == 0xb5);
  if (!g14x) {
    const uint8_t* p = v + o.v_jp1;
    CHECK(get<uint64_t>(p) == 0x200 && get<uint32_t>(p + 8) == 0x1e3ce508 && get<uint32_t>(p + 0xc) == 0x1e3ce508 && get<uint64_t>(p + 0x10) == r.scene.tilemap_gpu());
    if (g13) {
      CHECK(get<uint64_t>(p + 0x18) == (clustered ? r.scene.cluster_tilemaps_gpu() : 0) && get<uint64_t>(p + 0x20) == r.scene.tpc_gpu() &&
            get<uint64_t>(p + 0x28) == (heapmeta | 0x8000000000000000ull) && get<uint64_t>(p + 0x30) == 0x003a0012006b0003ull && get<uint64_t>(p + 0x38) == 1);
      CHECK(get<uint64_t>(p + 0x40) == (clustered ? (r.scene.cluster_meta_gpu() + r.scene.meta_offset(1)) | uint64_t{t.meta1_layer_stride} << 50 : 0));
      CHECK(get<uint32_t>(p + 0x48) == d.utile_config && get<uint64_t>(p + 0x50) == cmd.ppp_multisamplectl && get<uint64_t>(p + 0x58) == heapmeta + 0x200 &&
            get<uint64_t>(p + 0x60) == (clustered ? r.scene.cluster_meta_gpu() : 0) && get<uint32_t>(p + 0x68) == 0xff && get<uint32_t>(p + 0x6c) == 0x7f);
      CHECK(get<uint64_t>(p + 0x70) == pre1 && get<uint64_t>(p + 0x78) == pre2 && get<uint64_t>(p + 0x80) == 1 && get<uint64_t>(p + 0x88) == (pre3 | 0x4000000000000ull) &&
            get<uint64_t>(p + 0x90) == cmd.vdm_ctrl_stream_base);
      CHECK(get<uint64_t>(p + 0x98) == (clustered ? r.scene.cluster_meta_gpu() + r.scene.meta_offset(2) : 0) &&
            get<uint64_t>(p + 0xa0) == (clustered ? r.scene.cluster_meta_gpu() + r.scene.meta_offset(3) : 0));
      CHECK(get<uint32_t>(p + 0xa8) == d.tiling_control && get<uint32_t>(p + 0xac) == 0 && get<uint64_t>(p + 0xe0) == in.usc_exec_base);
      CHECK(get<uint64_t>(p + 0xe8) == (clustered ? (r.scene.cluster_meta_gpu() + r.scene.meta_offset(4)) | 0x3000000000000000ull : 0));
      CHECK(get<uint64_t>(p + 0xf0) == d.vtx_unk_f0 && get<uint64_t>(p + 0xf8) == 0x8c60 && get<uint32_t>(p + 0x100) == cmd.vertex_helper.binary &&
            get<uint64_t>(p + 0x108) == cmd.vertex_helper.data && get<uint32_t>(p + 0x118) == 0x1c);
    } else {
      CHECK(get<uint64_t>(p + 0x18) == r.scene.tpc_gpu() && get<uint64_t>(p + 0x20) == (heapmeta | 0x8000000000000000ull) && get<uint32_t>(p + 0x38) == d.utile_config &&
            get<uint64_t>(p + 0x40) == cmd.ppp_multisamplectl && get<uint64_t>(p + 0x48) == heapmeta + 0x200 && get<uint64_t>(p + 0x50) == pre1 &&
            get<uint64_t>(p + 0x58) == pre2 && get<uint64_t>(p + 0x60) == 1 && get<uint64_t>(p + 0x68) == (pre3 | 0x4000000000000ull) &&
            get<uint64_t>(p + 0x70) == cmd.vdm_ctrl_stream_base && get<uint64_t>(p + 0xa8) == in.usc_exec_base && get<uint64_t>(p + 0xb0) == 0x8c60 &&
            get<uint32_t>(p + 0xb8) == cmd.vertex_helper.binary && get<uint64_t>(p + 0xc0) == cmd.vertex_helper.data && get<uint32_t>(p + 0xd0) == 0x1c);
    }
    const uint8_t* tp = v + o.v_tiling;
    CHECK(get<uint32_t>(tp) == t.rgn_size && get<uint32_t>(tp + 4) == 0x88 && get<uint32_t>(tp + 8) == cmd.ppp_ctrl && get<uint16_t>(tp + 0xc) == 1919 &&
          get<uint16_t>(tp + 0xe) == 1079 && get<uint32_t>(tp + 0x10) == t.te_screen && get<uint32_t>(tp + 0x2c) == cmd.vertex_helper.cfg);
  } else {
    // 14.2, entry by entry.
    const uint64_t cl_tilemaps = clustered ? r.scene.cluster_tilemaps_gpu() : 0, cl_meta = clustered ? r.scene.cluster_meta_gpu() : 0;
    const auto meta = [&](uint32_t n) { return clustered ? cl_meta + r.scene.meta_offset(n) : 0; };
    const struct {
      uint32_t number;
      uint64_t value;
    } expect[57] = {
        {0x10141, 0x200},           {0x1c039, r.scene.tilemap_gpu()},  {0x1c9c8, r.scene.tilemap_gpu()},  {0x1c041, cl_tilemaps},
        {0x1c9d0, cl_tilemaps},     {0x1c0a1, r.scene.tpc_gpu()},     {0x1c031, heapmeta | 1ull << 63},    {0x1c9c0, heapmeta | 1ull << 63},
        {0x1c051, 0x003a0012006b0003ull}, {0x1c061, 1},               {0x10149, d.utile_config},           {0x10139, cmd.ppp_multisamplectl},
        {0x10111, pre1},            {0x1c9b0, pre1},                  {0x10119, pre2},                     {0x1c9b8, pre2},
        {0x1c958, 1},               {0x1c950, pre3 | 0x4000000000000ull}, {0x1c930, 0},                  {0x1c880, cmd.vdm_ctrl_stream_base},
        {0x1c898, 0},               {0x1c948, meta(2)},               {0x1c888, meta(3)},                  {0x1c890, d.tiling_control},
        {0x1c918, 4},               {0x1c079, heapmeta + 0x200},      {0x1c9d8, heapmeta + 0x200},         {0x1c089, cl_meta},
        {0x1c9e0, cl_meta},         {0x16c41, meta(4)},               {0x1ca40, meta(4)},                  {0x1c9a8, 0x1c},
        {0x1c920, meta(1)},         {0x10151, 0},                     {0x1c199, 0},                        {0x1c1a1, 0},
        {0x1c1a9, 0},               {0x1c1b1, 0},                     {0x1c1b9, 0},                        {0x10061, in.usc_exec_base},
        {0x11801, cmd.vertex_helper.binary}, {0x11809, cmd.vertex_helper.data}, {0x11f71, cmd.vertex_helper.cfg}, {0x1c0b1, t.rgn_size},
        {0x1c850, t.rgn_size},      {0x10131, 0x88},                  {0x10121, cmd.ppp_ctrl},             {0x10129, 1919u | 1079u << 16},
        {0x101b9, t.te_screen},     {0x1c069, t.te_mtile1},           {0x1c071, t.te_mtile2},              {0x1c081, t.tiles_per_mtile},
        {0x1c0a9, t.tpc_mtile_stride}, {0x10171, 0x100},              {0x10169, t.unk_28},                 {0x12099, 0x1c},
        {0x1c9e8, t.unk_28 & 0x4fff},
    };
    const uint8_t* reg = v + o.v_registers;
    for (uint32_t i = 0; i < 57; ++i) CHECK(get<uint32_t>(reg + 12 * i) == expect[i].number && get<uint64_t>(reg + 12 * i + 4) == expect[i].value);
    CHECK(get<uint32_t>(reg + 12 * 57) == 0 && get<uint64_t>(reg + 0x700) == vptr + o.v_registers && get<uint16_t>(reg + 0x708) == 57 && get<uint16_t>(reg + 0x70a) == 684);
  }

  // RunFragment (13.3).
  CHECK(get<uint32_t>(f) == 1);
  if (o.f_counter != kNo) CHECK(get<uint64_t>(f + o.f_counter) == in.counter);
  CHECK(get<uint32_t>(f + o.f_vm_slot) == 6 && get<uint64_t>(f + o.f_seq) == job.fragment_microsequence_gpu() && get<uint32_t>(f + o.f_seq_size) == job.fragment_microsequence_bytes());
  CHECK(get<uint64_t>(f + o.f_notifier) == in.notifier_gpu && get<uint64_t>(f + o.f_buffer) == info_gpu && get<uint64_t>(f + o.f_scene) == scene_gpu &&
        get<uint64_t>(f + o.f_kbuf) == r.heap.kernel_buffer_gpu() && get<uint64_t>(f + o.f_tilemap) == r.scene.tilemap_gpu());
  CHECK(get<uint64_t>(f + o.f_ppp) == cmd.ppp_multisamplectl && get<uint32_t>(f + o.f_samples) == 1 && get<uint16_t>(f + o.f_tpm_y) == t.tiles_per_mtile_y &&
        get<uint16_t>(f + o.f_tpm_y + 2) == t.tiles_per_mtile_x);
  CHECK(get<uint32_t>(f + o.f_merge_x) == 0x3f800000 && get<uint32_t>(f + o.f_merge_x + 4) == 0x40000000 && get<uint64_t>(f + o.f_tile_count) == t.tiles);
  CHECK(get<uint32_t>(f + o.f_empty_tiles) == 1 && get<uint32_t>(f + o.f_no_clear) == 1 && get<uint32_t>(f + o.f_unk_pointee) == 0);
  CHECK(get<uint64_t>(f + o.f_unk_buf_10) == (g14x ? 0u : 1u));
  const uint8_t* fm = f + o.f_meta;
  CHECK(get<uint64_t>(fm + 4) == in.fragment_event.stamp_gpu && get<uint32_t>(fm + 0x14) == 0x0a000800 && get<uint32_t>(fm + 0x18) == 10 && get<uint32_t>(fm + 0x28) == 11);
  const uint64_t fts = job.timestamps_gpu() + 0x10;
  CHECK(get<uint64_t>(f + o.f_ts) == fts && get<uint64_t>(f + o.f_ts + 8) == fts + 8);
  CHECK(f[o.f_client_sequence] == 0xb5);
  const uint64_t rgn = uint64_t{4} * t.rgn_size << 24;
  const uint64_t aux_fb = r.scene.aux_framebuffer_gpu();
  const uint8_t* p3 = f + o.f_jp3;
  CHECK(get<uint64_t>(p3) == cmd.isp_dbias_base && get<uint64_t>(p3 + 0x10) == cmd.isp_scissor_base && get<uint64_t>(p3 + 0x20) == cmd.isp_oclqry_base);
  CHECK(get<uint64_t>(p3 + 0x158) == cmd.partial_bg.rsrc_spec && get<uint64_t>(p3 + 0x160) == cmd.partial_bg.usc && get<uint64_t>(p3 + 0x188) == cmd.partial_bg.rsrc_spec);
  CHECK(get<uint64_t>(p3 + 0x198) == cmd.zls_ctrl && get<uint64_t>(p3 + 0x1a0) == d.g14_unk && get<uint64_t>(p3 + 0x1a8) == cmd.depth.base &&
        get<uint64_t>(p3 + 0x1d0) == cmd.depth.comp_base && get<uint64_t>(p3 + 0x200) == cmd.stencil.comp_base && get<uint32_t>(p3 + 0x218) == d.blocks_per_utile);
  CHECK(get<uint32_t>(p3 + 0x220) == d.isp_ctl && get<uint32_t>(p3 + 0x228) == 1920 && get<uint32_t>(p3 + 0x22c) == 1080);
  if (v13) CHECK(get<uint64_t>(p3 + 0x230) == 0x100000);
  const uint32_t p3_shift = v13 ? 8 : 0;
  CHECK(get<uint64_t>(p3 + 0x230 + p3_shift) == d.tile_config && get<uint32_t>(p3 + 0x260 + p3_shift + 0xc) == cmd.partial_eot.rsrc_spec &&
        get<uint32_t>(p3 + 0x260 + p3_shift + 0x14) == cmd.partial_eot.usc && get<uint32_t>(p3 + 0x284 + p3_shift) == cmd.isp_bgobjvals &&
        get<uint32_t>(p3 + 0x288 + p3_shift) == 8 && get<uint64_t>(p3 + 0x2a0 + (v13 ? 0x10 : 0)) == cmd.isp_zls_pixels);
  if (!g14x) {
    const FragmentP1& q = kFragmentP1[cs.index];
    const uint8_t* p = f + o.f_jp1;
    CHECK(get<uint32_t>(p) == d.utile_config && get<uint64_t>(p + 8) == cmd.bg.rsrc_spec && get<uint64_t>(p + 0x10) == cmd.bg.usc &&
          get<uint64_t>(p + 0x20) == cmd.isp_scissor_base && get<uint64_t>(p + 0x28) == cmd.isp_dbias_base);
    CHECK(get<uint32_t>(p + 0x30) == d.isp_ctl && get<uint32_t>(p + 0x38) == 1920 && get<uint32_t>(p + 0x3c) == 1080);
    CHECK(get<uint64_t>(p + q.zls_pixels) == cmd.isp_zls_pixels && get<uint64_t>(p + q.zls_ctrl) == cmd.zls_ctrl && get<uint64_t>(p + q.z_load) == cmd.depth.base);
    if (q.g14_unk != kNo) CHECK(get<uint64_t>(p + q.g14_unk) == 0x04040404);
    CHECK(get<uint64_t>(p + q.tilemap) == r.scene.tilemap_gpu() && get<uint64_t>(p + q.tilemap + 8) == heapmeta + 0x200 && get<uint64_t>(p + q.mtile_stride) == rgn &&
          get<uint64_t>(p + q.mtile_stride + 8) == heapmeta && get<uint64_t>(p + q.tile_config) == d.tile_config && get<uint64_t>(p + q.aux_fb) == aux_fb);
    CHECK(get<uint64_t>(p + q.usc) == in.usc_exec_base && get<uint64_t>(p + q.usc + 8) == 0x8c60 && get<uint32_t>(p + q.helper) == cmd.fragment_helper.binary &&
          get<uint64_t>(p + q.helper + 8) == cmd.fragment_helper.data && get<uint64_t>(p + q.unk_158) == 0x1c);
    const uint8_t* p2 = f + o.f_jp2;
    CHECK(get<uint32_t>(p2) == cmd.eot.rsrc_spec && get<uint32_t>(p2 + 4) == cmd.eot.usc && get<uint32_t>(p2 + 0x10) == 0x3f800000 &&
          get<uint16_t>(p2 + 0x20) == t.utiles_per_mtile_y && get<uint16_t>(p2 + 0x22) == t.utiles_per_mtile_x && get<uint32_t>(p2 + 0x28) == t.te_screen &&
          get<uint32_t>(p2 + 0x2c) == d.blocks_per_utile && get<uint32_t>(p2 + 0x30) == cmd.isp_bgobjdepth && get<uint32_t>(p2 + 0x34) == d.load_bgobjvals &&
          get<uint32_t>(p2 + 0x3c) == 1 && get<uint32_t>(p2 + 0x40) == cmd.fragment_helper.cfg);
  } else {
    const uint8_t* reg = f + o.f_registers;
    const struct {
      uint32_t number;
      uint64_t value;
    } expect[67] = {
        {0x1739, 1},  {0x10009, d.utile_config}, {0x15379, cmd.eot.rsrc_spec}, {0x15381, cmd.eot.usc}, {0x15369, cmd.bg.rsrc_spec}, {0x15371, cmd.bg.usc},
        {0x15131, cmd.isp_merge_upper_x}, {0x15139, cmd.isp_merge_upper_y}, {0x100a1, 0}, {0x15069, 0}, {0x15071, 0}, {0x16058, 0},
        {0x10019, cmd.ppp_multisamplectl}, {0x100b1, d.isp_mtile_size}, {0x16030, d.isp_mtile_size}, {0x100d9, t.te_screen}, {0x16098, heapmeta},
        {0x15109, cmd.isp_scissor_base}, {0x15101, cmd.isp_dbias_base}, {0x15021, d.isp_ctl}, {0x15211, 1080ull << 32 | 1920}, {0x15049, 0x100000},
        {0x10051, d.blocks_per_utile}, {0x15321, cmd.isp_zls_pixels}, {0x15301, cmd.isp_bgobjdepth}, {0x15309, d.load_bgobjvals},
        {0x15311, cmd.isp_oclqry_base}, {0x15319, cmd.zls_ctrl}, {0x15349, 0x04040404}, {0x15351, 0}, {0x15329, cmd.depth.base},
        {0x15331, cmd.depth.base}, {0x15339, cmd.stencil.base}, {0x15341, cmd.stencil.base}, {0x15231, 0}, {0x15221, 0}, {0x15239, 0}, {0x15229, 0},
        {0x15401, cmd.depth.stride}, {0x15421, cmd.depth.stride}, {0x15409, cmd.stencil.stride}, {0x15429, cmd.stencil.stride},
        {0x153c1, cmd.depth.comp_base}, {0x15411, cmd.depth.comp_stride}, {0x153c9, cmd.depth.comp_base}, {0x15431, cmd.depth.comp_stride},
        {0x153d1, cmd.stencil.comp_base}, {0x15419, cmd.stencil.comp_stride}, {0x153d9, cmd.stencil.comp_base}, {0x15439, cmd.stencil.comp_stride},
        {0x16429, r.scene.tilemap_gpu()}, {0x16060, heapmeta + 0x200}, {0x16431, rgn}, {0x10039, d.tile_config}, {0x16451, 0},
        {0x11821, cmd.fragment_helper.binary}, {0x11829, cmd.fragment_helper.data}, {0x11f79, cmd.fragment_helper.cfg}, {0x15359, 0},
        {0x10069, in.usc_exec_base}, {0x16020, 0}, {0x16461, aux_fb}, {0x16090, aux_fb}, {0x120a1, 0x1c}, {0x160a8, 0}, {0x16068, d.frg_tilecfg},
        {0x160b8, 0},
    };
    for (uint32_t i = 0; i < 67; ++i) CHECK(get<uint32_t>(reg + 12 * i) == expect[i].number && get<uint64_t>(reg + 12 * i + 4) == expect[i].value);
    CHECK(get<uint32_t>(reg + 12 * 67) == 0 && get<uint64_t>(reg + 0x700) == fptr + o.f_registers && get<uint16_t>(reg + 0x708) == 67 && get<uint16_t>(reg + 0x70a) == 804);
  }

  // Barrier (13.3) and InitBuffer (13.4).
  const uint8_t* b = rig.cpu(job.barrier_gpu());
  CHECK(b != nullptr && get<uint32_t>(b) == 4 && get<uint64_t>(b + 4) == in.vertex_event.fw_stamp_gpu && get<uint32_t>(b + 0xc) == 0x09000400 &&
        get<uint32_t>(b + 0x10) == 9 && get<uint32_t>(b + 0x14) == 0x0a000800 && get<uint32_t>(b + 0x18) == 0 && get<uint32_t>(b + 0x1c) == 0 &&
        get<uint32_t>(b + 0x20) == 0);
  CHECK((job.init_buffer_gpu() != 0) == r.binding.init_buffer);
  if (job.init_buffer_gpu() != 0) {
    const uint8_t* ib = rig.cpu(job.init_buffer_gpu());
    CHECK(ib != nullptr && get<uint32_t>(ib) == 6 && get<uint32_t>(ib + 4) == 6 && get<uint32_t>(ib + 8) == r.binding.slot && get<uint32_t>(ib + 0x10) == r.binding.block_count &&
          get<uint64_t>(ib + 0x14) == info_gpu && get<uint32_t>(ib + 0x1c) == 0x09000400);
  }

  // The vertex microsequence (3.7, 3.8).
  const uint8_t* seq = rig.cpu(job.vertex_microsequence_gpu());
  CHECK(seq != nullptr);
  if (seq == nullptr) return;
  const uint32_t ts = timestamps ? o.ts_size : 0;
  CHECK(job.vertex_microsequence_bytes() == o.sv_size + 2 * ts + 4 + o.fv_size + 4);
  std::vector<AgxMicrosequenceOp> ops;
  CHECK(agx_walk_microsequence(ConstByteView(seq, job.vertex_microsequence_bytes()), rig.combination, [&](const AgxMicrosequenceOp& op) { ops.push_back(op); }) == Status::Ok);
  CHECK(ops.size() == (timestamps ? 6u : 4u) && ops[0].opcode == 0x22 && ops.back().opcode == 0x18);
  const uint32_t x = g14x ? 8 : 0;   // the G14X register pointer
  CHECK(get<uint32_t>(seq) == 0x22);
  if (!g14x) CHECK(get<uint64_t>(seq + 4) == vptr + o.v_tiling && get<uint64_t>(seq + 0xc) == vptr + o.v_jp1);
  else CHECK(get<uint64_t>(seq + 4) == 0 && get<uint64_t>(seq + 0xc) == 0 && get<uint64_t>(seq + 0x14) == vptr + o.v_registers);
  CHECK(get<uint64_t>(seq + 0x14 + x) == info_gpu && get<uint64_t>(seq + 0x1c + x) == scene_gpu && get<uint64_t>(seq + 0x24 + x) == in.vertex_stats_gpu &&
        get<uint64_t>(seq + 0x2c + x) == in.vertex_event.queue_info_gpu && get<uint32_t>(seq + 0x34 + x) == 6 && get<uint32_t>(seq + 0x38 + x) == 1 &&
        get<uint32_t>(seq + 0x3c + x) == 0x2b5 && get<uint32_t>(seq + 0x40 + x) == r.binding.slot && get<uint64_t>(seq + 0x48 + x) == 5 &&
        get<uint64_t>(seq + 0x54 + x) == vptr + o.v_unk_pointee && get<uint64_t>(seq + 0x5c + x) == vptr + o.v_unk_buf_0);
  CHECK(get<uint32_t>(seq + 0x70 + x + 0x100) == (attachments ? 1u : 0u));
  if (attachments) CHECK(get<uint64_t>(seq + 0x70 + x) == 0x1900000000ull && get<uint32_t>(seq + 0x70 + x + 8) == 4);
  if (v13) {
    CHECK(get<uint64_t>(seq + 0x178 + x) == in.counter + 1 && get<uint64_t>(seq + 0x180 + x) == in.notifier_buf_gpu && get<uint32_t>(seq + 0x188 + x) == (render_clustered ? 0u : 1u));
  } else {
    CHECK(get<uint32_t>(seq + 0x178) == 0);
  }
  uint32_t at = o.sv_size;
  if (timestamps) {
    CHECK(get<uint32_t>(seq + at) == 0x80000019u && get<uint64_t>(seq + at + 4) == vptr + o.v_command_time && get<uint64_t>(seq + at + 0x14) == vptr + o.v_ts);
    if (o.v_unk_ts != kNo) CHECK(get<uint64_t>(seq + at + 0x2c) == vptr + o.v_unk_ts);
    at += ts;
  }
  CHECK(get<uint32_t>(seq + at) == (g14x ? 0x2u : 0x101u));
  at += 4;
  if (timestamps) {
    CHECK(get<uint32_t>(seq + at) == 0x19u && get<uint64_t>(seq + at + 0x14) == vptr + o.v_ts + 8);
    at += ts;
  }
  const uint8_t* fin = seq + at;
  CHECK(get<uint32_t>(fin) == 0x23 && get<uint64_t>(fin + 4) == scene_gpu && get<uint64_t>(fin + 0xc) == info_gpu && get<uint64_t>(fin + 0x14) == in.vertex_stats_gpu &&
        get<uint64_t>(fin + 0x1c) == in.vertex_event.queue_info_gpu && get<uint32_t>(fin + 0x24) == 6 && get<uint64_t>(fin + 0x2c) == vptr + o.v_unk_pointee &&
        get<uint64_t>(fin + 0x3c) == in.vertex_event.fw_stamp_gpu && get<uint32_t>(fin + 0x44) == 0x09000400);
  CHECK(get<int32_t>(fin + o.fv_restart) == -static_cast<int32_t>(at) && get<uint32_t>(fin + o.fv_has_att) == (attachments ? 1u : 0u));
  CHECK(get<uint32_t>(fin + o.fv_size) == 0x40000018u);

  // The fragment microsequence (3.9, 3.10).
  const uint8_t* fs = rig.cpu(job.fragment_microsequence_gpu());
  CHECK(fs != nullptr);
  if (fs == nullptr) return;
  CHECK(job.fragment_microsequence_bytes() == o.sf_size + 2 * ts + 4 + o.ff_size + 4);
  ops.clear();
  CHECK(agx_walk_microsequence(ConstByteView(fs, job.fragment_microsequence_bytes()), rig.combination, [&](const AgxMicrosequenceOp& op) { ops.push_back(op); }) == Status::Ok);
  CHECK(ops.size() == (timestamps ? 6u : 4u) && ops[0].opcode == 0x24);
  CHECK(get<uint32_t>(fs) == 0x24);
  if (!g14x) CHECK(get<uint64_t>(fs + 4) == fptr + o.f_jp2 && get<uint64_t>(fs + 0xc) == fptr + o.f_jp1);
  else CHECK(get<uint64_t>(fs + 0x14) == fptr + o.f_registers);
  CHECK(get<uint64_t>(fs + 0x14 + x) == scene_gpu && get<uint64_t>(fs + 0x1c + x) == in.fragment_stats_gpu && get<uint64_t>(fs + 0x24 + x) == fptr + o.f_busy &&
        get<uint64_t>(fs + 0x2c + x) == fptr + o.f_overflow && get<uint64_t>(fs + 0x34 + x) == fptr + o.f_unk_pointee &&
        get<uint64_t>(fs + 0x3c + x) == in.fragment_event.queue_info_gpu && get<uint64_t>(fs + 0x44 + x) == fptr && get<uint32_t>(fs + 0x4c + x) == 6 &&
        get<uint32_t>(fs + 0x50 + x) == 1 && get<uint32_t>(fs + 0x54 + x) == 0x2b5 && get<uint32_t>(fs + 0x58 + x) == r.binding.slot &&
        get<uint64_t>(fs + 0x60 + x) == 11 && get<uint64_t>(fs + 0x6c + x) == fptr + o.f_unk_758 && get<uint64_t>(fs + 0x74 + x) == fptr + o.f_unk_buf_0);
  CHECK(get<uint32_t>(fs + o.sf_attachments + 0x100) == (attachments ? 2u : 0u));
  if (attachments) CHECK(get<uint64_t>(fs + o.sf_attachments + 0x10) == 0x1920000000ull);
  if (v13) CHECK(get<uint64_t>(fs + o.sf_size - 0x10) == in.counter && get<uint64_t>(fs + o.sf_size - 8) == in.notifier_buf_gpu);
  at = o.sf_size + ts;
  CHECK(get<uint32_t>(fs + at) == (g14x ? 0x2u : 0x10001u));
  at += 4 + ts;
  const uint8_t* ff = fs + at;
  CHECK(get<uint32_t>(ff) == 0x25 && get<uint64_t>(ff + 0xc) == in.fragment_event.fw_stamp_gpu && get<uint32_t>(ff + 0x14) == 0x0a000800 &&
        get<uint64_t>(ff + 0x1c) == scene_gpu && get<uint64_t>(ff + 0x24) == info_gpu && get<uint64_t>(ff + 0x2c) == 1 && get<uint64_t>(ff + 0x34) == in.fragment_stats_gpu &&
        get<uint64_t>(ff + 0x3c) == fptr + o.f_unk_pointee && get<uint64_t>(ff + 0x44) == fptr + o.f_busy && get<uint64_t>(ff + 0x4c) == in.fragment_event.queue_info_gpu &&
        get<uint64_t>(ff + 0x54) == fptr && get<uint32_t>(ff + 0x5c) == 6 && get<uint64_t>(ff + 0x64) == fptr + o.f_unk_758);
  CHECK(get<int32_t>(ff + o.ff_restart) == -static_cast<int32_t>(at) && get<uint32_t>(ff + o.ff_has_att) == (attachments ? 1u : 0u));
}

void test_layouts() {
  for (const Case& cs : kCases) {
    for (uint32_t variant = 0; variant < 4; ++variant) {
      Rig rig(cs.layout);
      const bool clustered = (variant & 1) != 0, extras = (variant & 2) != 0;
      Render r(rig, cs, clustered);
      if (extras) {
        r.in.vertex_attachments = &r.vertex_attachments;
        r.in.fragment_attachments = &r.fragment_attachments;
        r.in.vertex_timestamps = AgxUserTimestamps{0xffffffa0aa000000ull, 0xffffffa0aa000010ull};
        r.in.fragment_timestamps = AgxUserTimestamps{0xffffffa0bb000000ull, 0xffffffa0bb000010ull};
      }
      CHECK(r.job.build(r.in) == Status::Ok);
      check_render(r, extras, extras);
      CHECK(r.job.build(r.in) == Status::Invalid);   // built already
    }
  }
}

void test_invalid() {
  Rig rig(kCases[2].layout);
  Render r(rig, kCases[2], true);
  const auto refused = [&](void (*edit)(AgxRenderInputs&)) {
    AgxRenderInputs in = r.in;
    edit(in);
    AgxRenderJob job(rig.space, rig.combination);
    return job.build(in) == Status::Invalid && !job.built();
  };
  CHECK(refused([](AgxRenderInputs& in) { in.command = nullptr; }));
  CHECK(refused([](AgxRenderInputs& in) { in.tiling = nullptr; }));
  CHECK(refused([](AgxRenderInputs& in) { in.chip = nullptr; }));
  CHECK(refused([](AgxRenderInputs& in) { in.heap = nullptr; }));
  CHECK(refused([](AgxRenderInputs& in) { in.scene = nullptr; }));
  CHECK(refused([](AgxRenderInputs& in) { in.binding.slot = tvb::kNoSlot; }));
  CHECK(refused([](AgxRenderInputs& in) { in.binding.info_gpu = 0; }));
  CHECK(refused([](AgxRenderInputs& in) { in.vertex_event.slot = 128; }));
  CHECK(refused([](AgxRenderInputs& in) { in.fragment_event.queue_info_gpu = 0; }));
  CHECK(refused([](AgxRenderInputs& in) { in.notifier_gpu = 0; }));
  AgxScene empty(rig.space, rig.vm, rig.combination);
  AgxRenderInputs in = r.in;
  in.scene = &empty;
  AgxRenderJob job(rig.space, rig.combination);
  CHECK(job.build(in) == Status::Invalid);
  // A value the layout cannot hold (the stamp value is 32-bit: an event value is never wider, so use the tile count of a u16 field).
  AgxTileInfo wide = r.info;
  wide.tiles_per_mtile_y = 0x10000;
  in = r.in;
  in.tiling = &wide;
  CHECK(job.build(in) == Status::Invalid && !job.built());
}

void test_out_of_memory() {
  for (const Case& cs : kCases) {
    Rig rig(cs.layout);
    Render r(rig, cs, true);
    const uint64_t device = rig.arena.live_device_allocations();
    bool succeeded = false;
    for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
      AgxRenderJob job(rig.space, rig.combination);
      rig.arena.fail_after(n);
      const Status status = job.build(r.in);
      rig.arena.clear_failures();
      if (status == Status::Ok) {
        succeeded = true;
        job.release();
      } else {
        CHECK(status == Status::OutOfMemory && !job.built());
      }
      // The heaps keep what they grew; a second build reuses it, so nothing new stays allocated past the job.
      job.release();
    }
    CHECK(succeeded);
    // After the first successful build the heaps have their chunks: repeated builds and releases leave no device allocation behind.
    const uint64_t settled = rig.arena.live_device_allocations();
    for (uint32_t i = 0; i < 3; ++i) {
      AgxRenderJob job(rig.space, rig.combination);
      CHECK(job.build(r.in) == Status::Ok);
    }
    CHECK(rig.arena.live_device_allocations() == settled && settled >= device);
  }
}

// Both passes on real work queues: the ring entries in order, completion through the stamps, the ring room.
void test_work_queues() {
  for (const Case& cs : kCases) {
    Rig rig(cs.layout);
    AgxQueueContext context(rig.space, cs.layout);
    AgxWorkQueue vertex(rig.space, rig.arena, cs.layout), fragment(rig.space, rig.arena, cs.layout);
    CHECK(context.create(0x2b5) == Status::Ok && vertex.create(context, wq::kPipeVertex, 2, 0x2b5) == Status::Ok &&
          fragment.create(context, wq::kPipeFragment, 2, 0x2b5) == Status::Ok);
    const uint64_t user_barrier = 0xffffffa000770000ull;   // a user barrier the submit put before the render (any 4-aligned address)
    for (uint32_t round = 0; round < 3; ++round) {
      Render r(rig, cs, false);
      AgxReservation rv, rf;
      const uint32_t vertex_entries = 1 + 1 + (r.binding.init_buffer ? 1 : 0);
      CHECK(vertex.reserve(*rig.router, 1, &rv, vertex_entries) == Status::Ok && fragment.reserve(*rig.router, 1, &rf, 2) == Status::Ok);
      r.in.vertex_event = agx_event_info(rv, 0, vertex.queue_info_gpu());
      r.in.fragment_event = agx_event_info(rf, 0, fragment.queue_info_gpu());
      r.in.notifier_gpu = context.notifier_gpu();
      r.in.notifier_buf_gpu = context.notifier_buf_gpu();
      r.in.counter = context.take_counter(2);
      CHECK(r.in.counter == 2 * round);
      CHECK(r.job.build(r.in) == Status::Ok);
      AgxQueuedCommand vq = r.job.vertex_queued(200 + round, ArrayView<const uint64_t>(&user_barrier, 1));
      AgxQueuedCommand fq = r.job.fragment_queued(300 + round);
      vq.value = rv.value(0);
      fq.value = rf.value(0);
      CHECK(vq.ring_entries() == vertex_entries && fq.ring_entries() == 2 && fq.prefix[0] == r.job.barrier_gpu());
      // Wrong ring-entry counts are refused before anything is written.
      AgxQueuedCommand short_vq = vq;
      short_vq.prefix_count = 0;
      CHECK(vertex.submit(rv, ArrayView<const AgxQueuedCommand>(&short_vq, 1), *rig.pipe, rig.doorbells) == Status::Invalid);
      CHECK(fragment.submit(rf, ArrayView<const AgxQueuedCommand>(&fq, 1), *rig.pipe, rig.doorbells) == Status::Ok);
      CHECK(vertex.submit(rv, ArrayView<const AgxQueuedCommand>(&vq, 1), *rig.pipe, rig.doorbells) == Status::Ok);
      CHECK(vertex.pending() == 1 && fragment.pending() == 1);
      // The vertex pass completes, then the fragment pass.
      rig.sink.done.clear();
      rig.stamp(rv.slot, rv.value(0));
      rig.router->complete_slot(rv.slot, rig.sink);
      rig.stamp(rf.slot, rf.value(0));
      rig.router->complete_slot(rf.slot, rig.sink);
      CHECK(rig.sink.done.size() == 2 && rig.sink.done[0].first == 200 + round && rig.sink.done[1].first == 300 + round);
      CHECK(vertex.pending() == 0 && fragment.pending() == 0);
    }
    // Ring room: each render takes two fragment ring entries; 0x500 entries hold 639 renders' worth before the queue reports Busy.
    AgxReservation r;
    CHECK(fragment.reserve(*rig.router, 1, &r, AgxQueuedCommand::kMaxPrefix + 2) == Status::Invalid);   // more prefixes than a command carries
    CHECK(fragment.reserve(*rig.router, 2, &r, 1) == Status::Invalid);                                  // fewer entries than commands
    CHECK(vertex.release() == Status::Ok && fragment.release() == Status::Ok);
    context.release();
  }
}

}  // namespace

int main() {
  test_decode();
  test_validate();
  test_derived();
  test_layouts();
  test_invalid();
  test_out_of_memory();
  test_work_queues();
  if (g_failed != 0) {
    printf("AgxRenderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxRenderTest: all passed\n");
  return 0;
}
