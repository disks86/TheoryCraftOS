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

// Host test of the section-17 facts through the AmdgpuCore INFO interface (docs/Hardware/AMD/SouthernSeaIslands.md 17,
// AmdgpuCore.md 17.1): the family / revision / CU / RB / memory facts of DEV_INFO, the READ_MMR_REG allow list and its banked reads
// under GRBM_GFX_INDEX (6.3) against the register model, HW_IP_INFO for running and not-running blocks, FW_VERSION, TIMESTAMP (capture,
// then the two halves), the answers of the parts that do not run yet, and snapshots replaced while other threads read them.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
namespace core = hardware::amd_core;
namespace d = hardware::amd_core::uapi::drm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// The calling file: "user memory" is one buffer at address 0x1000; copies elsewhere fail.
class FakeFile final : public core::IAmdInfoFile {
 public:
  static constexpr uint64_t kAddress = 0x1000;
  uint8_t memory[1024] = {};
  bool copy_to_user(uint64_t address, ConstByteView bytes) override {
    if (address != kAddress || bytes.size() > sizeof(memory)) return false;
    memcpy(memory, bytes.data(), bytes.size());
    return true;
  }
  core::AmdInfoGpuvmFault gpuvm_fault() override { return {}; }
  bool in_partition() override { return false; }
  int partition_instances(core::InfoPartitionBlock, uint32_t*) override { return core::info_err::kEinval; }
  uint32_t u32(uint32_t offset) const {
    uint32_t v = 0;
    memcpy(&v, memory + offset, 4);
    return v;
  }
  uint64_t u64(uint32_t offset) const {
    uint64_t v = 0;
    memcpy(&v, memory + offset, 8);
    return v;
  }
};

void put(uint8_t* args, const hardware::amd_core::uapi::UapiField& field, uint64_t value) {
  for (uint32_t i = 0; i < field.size; ++i) args[field.offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

struct Query {
  uint8_t args[d::drm_amdgpu_info::kSize] = {};
  Query(uint32_t query, uint32_t size) {
    put(args, d::drm_amdgpu_info::return_pointer, FakeFile::kAddress);
    put(args, d::drm_amdgpu_info::return_size, size);
    put(args, d::drm_amdgpu_info::query, query);
  }
  ConstByteView view() const { return ConstByteView(args, sizeof(args)); }
};

// Bonaire after a bring-up: 2 SEs of 1 SH, 7 CUs each, 2 RBs per SE (geometry of section 3).
InfoFacts bonaire_facts() {
  InfoFacts f;
  f.identity.chip = Chip::Bonaire;
  f.identity.device = 0x6650;
  f.identity.revision = 0x00;
  f.internal_revision = 1;
  f.external_revision = external_revision(Chip::Bonaire, 0x6650, 1);
  f.memory.type = MemoryType::Gddr5;
  f.mc_shared_chmap = 2u << 12;     // 4 channels
  f.mc_arb_ramcfg = 1u << 8;        // 64-bit channels
  f.gfx.gb_addr_config = 0x12010001;
  f.gfx.rbs.enabled_mask = 0xB;     // one RB of SE 1 fused off
  f.gfx.active_cus[0][0] = 0x7F;
  f.gfx.active_cus[1][0] = 0x76;    // CUs 0 and 3 off
  f.gfx.active_cu_count = 7 + 5;
  f.vm.pages = (8ull << 30) >> 12;  // 8 GiB (9.1 default)
  f.reference_khz = 10000;          // 100 MHz crystal, no divide
  f.default_sclk_10khz = 100000;    // 1 GHz
  f.default_mclk_10khz = 150000;
  f.vram_bytes = 2ull << 30;
  f.visible_vram_bytes = 256ull << 20;
  f.vram_pinned = 80ull << 20;
  f.visible_pinned = 70ull << 20;
  f.gtt_bytes = 1ull << 30;
  f.gtt_pinned = 4ull << 20;
  f.vram_lost = 2;
  f.engines_running = true;
  f.gfx_ring_ready = true;
  f.compute_rings_ready = 2;
  f.dma_rings_ready = 2;
  return f;
}

void test_family_and_helpers() {
  CHECK_EQ(info_family(Chip::Tahiti), d::kAmdgpuFamilySi);
  CHECK_EQ(info_family(Chip::Hainan), d::kAmdgpuFamilySi);
  CHECK_EQ(info_family(Chip::Bonaire), d::kAmdgpuFamilyCi);
  CHECK_EQ(info_family(Chip::Hawaii), d::kAmdgpuFamilyCi);
  CHECK_EQ(info_family(Chip::Kaveri), d::kAmdgpuFamilyKv);
  CHECK_EQ(info_family(Chip::Kabini), d::kAmdgpuFamilyKv);
  CHECK_EQ(info_family(Chip::Mullins), d::kAmdgpuFamilyKv);

  CHECK_EQ(always_on_cus(0), 0);
  CHECK_EQ(always_on_cus(0x1), 0x1);
  CHECK_EQ(always_on_cus(0xB), 0x3);
  CHECK_EQ(always_on_cus(0x76), 0x6);
  CHECK_EQ(always_on_cus(0x80000000u), 0x80000000u);
  CHECK_EQ(always_on_cus(0xC0000000u), 0xC0000000u);

  MemoryInfo m;
  m.type = MemoryType::Ddr3;
  CHECK_EQ(info_vram_type(chip_info(Chip::Oland), m), d::kAmdgpuVramTypeDdr3);
  m.type = MemoryType::Unknown;
  CHECK_EQ(info_vram_type(chip_info(Chip::Oland), m), d::kAmdgpuVramTypeUnknown);
  m.type = MemoryType::Gddr5;
  CHECK_EQ(info_vram_type(chip_info(Chip::Kaveri), m), d::kAmdgpuVramTypeUnknown);   // APU: the VBIOS knows
  // 9.7: 4 channels of 64 bits; GFX6 CHANSIZE_OVERRIDE: 16-bit channels; an unlisted channel code gives 0.
  CHECK_EQ(info_vram_bit_width(Generation::Gfx7, 2u << 12, 1u << 8), 256);
  CHECK_EQ(info_vram_bit_width(Generation::Gfx6, 3u << 12, (1u << 8) | (1u << 11)), 128);
  CHECK_EQ(info_vram_bit_width(Generation::Gfx7, 3u << 12, (1u << 8) | (1u << 11)), 512);
  CHECK_EQ(info_vram_bit_width(Generation::Gfx6, 9u << 12, 0), 0);
}

void test_allow_list() {
  bool banked = true;
  // GB_TILE_MODE0..31 on both generations; GB_MACROTILE_MODE0..15 (right after them) on GFX7 only.
  for (uint32_t i = 0; i < 32; ++i) {
    CHECK(read_mmr_allowed(Generation::Gfx6, 0x9910 / 4 + i, &banked));
    CHECK(!banked);
    CHECK(read_mmr_allowed(Generation::Gfx7, 0x9910 / 4 + i, &banked));
  }
  CHECK(!read_mmr_allowed(Generation::Gfx6, 0x9990 / 4, &banked));
  for (uint32_t i = 0; i < 16; ++i) CHECK(read_mmr_allowed(Generation::Gfx7, 0x9990 / 4 + i, &banked));
  CHECK(!read_mmr_allowed(Generation::Gfx7, 0x9990 / 4 + 16, &banked));
  CHECK(!read_mmr_allowed(Generation::Gfx7, 0x9910 / 4 - 1, &banked));
  // Banked: the render-backend disables and the raster configuration.
  for (const uint32_t offset : {0x98F4u, 0x9B7Cu, 0x28350u}) {
    banked = false;
    CHECK(read_mmr_allowed(Generation::Gfx6, offset / 4, &banked));
    CHECK(banked);
    banked = false;
    CHECK(read_mmr_allowed(Generation::Gfx7, offset / 4, &banked));
    CHECK(banked);
  }
  // Status registers: GFX7 has SE 2 / 3 and the CP status words; GFX6 has neither.
  CHECK(read_mmr_allowed(Generation::Gfx6, 0x8010 / 4, &banked));
  CHECK(read_mmr_allowed(Generation::Gfx6, 0xD834 / 4, &banked));   // DMA engine 1
  CHECK(!read_mmr_allowed(Generation::Gfx6, 0x8038 / 4, &banked));
  CHECK(read_mmr_allowed(Generation::Gfx7, 0x8038 / 4, &banked));
  CHECK(read_mmr_allowed(Generation::Gfx7, 0x8680 / 4, &banked));
  CHECK(!read_mmr_allowed(Generation::Gfx6, 0x8680 / 4, &banked));
  // Anything else: registers that write state when read, the index pairs, wrapping offsets.
  for (const uint32_t dword : {0u, 1u, 0x200u / 4, 0x5428u / 4, 0xFFFFFFFFu, 0x40000000u, 0x9910u / 4 + 0x40000000u}) {
    CHECK(!read_mmr_allowed(Generation::Gfx6, dword, &banked));
    CHECK(!read_mmr_allowed(Generation::Gfx7, dword, &banked));
  }
}

void test_read_mmr() {
  for (const Gen gen : {Gen::Gfx6, Gen::Gfx7}) {
    FakeAmdSiGpu gpu(gen);
    drivertest::FakeDriverTime time;
    const Generation generation = gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7;
    AmdSiRegisterAccess access(gpu.bar, generation, time);
    const uint32_t index_reg = access.grbm_gfx_index_offset();
    // CC_RB_BACKEND_DISABLE answers by the GRBM_GFX_INDEX selection: SE in 23:16, SH in 15:8, broadcast bit 31.
    gpu.bar.define(0x98F4).on_read([&gpu, index_reg](uint64_t) -> uint64_t {
      const uint32_t v = static_cast<uint32_t>(gpu.bar.peek(index_reg));
      if (v & (1u << 31)) return 0xBBBB0000;
      return 0x10000000u | ((v >> 16) & 0xFF) << 4 | ((v >> 8) & 0xFF);
    });
    for (uint32_t i = 0; i < 32; ++i) gpu.bar.poke(0x9910 + 4 * i, 0x1000 + i);
    if (gen == Gen::Gfx7) {
      for (uint32_t i = 0; i < 16; ++i) gpu.bar.poke(0x9990 + 4 * i, 0x2000 + i);
    }
    AmdSiInfo info(access, nullptr);
    info.set_facts(bonaire_facts());
    FakeFile file;

    // The tile words (and on GFX7 the macro-tile words after them) in one query.
    const uint32_t count = gen == Gen::Gfx7 ? 48 : 32;
    Query q(d::kAmdgpuInfoReadMmrReg, count * 4);
    put(q.args, d::drm_amdgpu_info::read_mmr_reg_dword_offset, 0x9910 / 4);
    put(q.args, d::drm_amdgpu_info::read_mmr_reg_count, count);
    put(q.args, d::drm_amdgpu_info::read_mmr_reg_instance, 0xFFFFFFFF);
    CHECK_EQ(core::amd_info_ioctl(q.view(), info, file), 0);
    for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(file.u32(4 * i), 0x1000 + i);
    if (gen == Gen::Gfx7) {
      for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(file.u32(128 + 4 * i), 0x2000 + i);
    }
    // Unbanked reads never touch GRBM_GFX_INDEX.
    CHECK(gpu.bar.writes_to(index_reg).empty());

    // One more word than the list holds on GFX6 (the macro-tile words do not exist there): EFAULT, nothing copied.
    if (gen == Gen::Gfx6) {
      memset(file.memory, 0xEE, sizeof(file.memory));
      put(q.args, d::drm_amdgpu_info::read_mmr_reg_count, 33);
      put(q.args, d::drm_amdgpu_info::return_size, 33 * 4);
      CHECK_EQ(core::amd_info_ioctl(q.view(), info, file), static_cast<uint64_t>(int64_t{core::info_err::kEfault}));
      CHECK_EQ(file.memory[0], 0xEE);
    }

    // A banked register on SE 1, SH 0: selected, read, broadcast restored.
    Query b(d::kAmdgpuInfoReadMmrReg, 4);
    put(b.args, d::drm_amdgpu_info::read_mmr_reg_dword_offset, 0x98F4 / 4);
    put(b.args, d::drm_amdgpu_info::read_mmr_reg_count, 1);
    put(b.args, d::drm_amdgpu_info::read_mmr_reg_instance, 0x0001);   // SE 1 (bits 7:0), SH 0 (bits 15:8)
    CHECK_EQ(core::amd_info_ioctl(b.view(), info, file), 0);
    CHECK_EQ(file.u32(0), 0x10000010);
    std::vector<uint64_t> w = gpu.bar.writes_to(index_reg);
    CHECK_EQ(w.size(), 2);
    if (w.size() == 2) {
      CHECK_EQ(w[0], (1u << 30) | (1u << 16));
      CHECK_EQ(w[1], 0xE0000000);
    }
    // SE broadcast, SH 1.
    put(b.args, d::drm_amdgpu_info::read_mmr_reg_instance, 0x01FF);
    CHECK_EQ(core::amd_info_ioctl(b.view(), info, file), 0);
    CHECK_EQ(file.u32(0), 0xBBBB0000);
    w = gpu.bar.writes_to(index_reg);
    CHECK_EQ(w.size(), 4);
    if (w.size() == 4) CHECK_EQ(w[2], (1u << 31) | (1u << 30) | (1u << 8));
    CHECK_EQ(gpu.bar.peek(index_reg), 0xE0000000);

    // Not on the list: EFAULT and no access at all.
    const uint64_t accesses = gpu.bar.accesses().size();
    put(b.args, d::drm_amdgpu_info::read_mmr_reg_dword_offset, 0x5428 / 4);
    CHECK_EQ(core::amd_info_ioctl(b.view(), info, file), static_cast<uint64_t>(int64_t{core::info_err::kEfault}));
    CHECK_EQ(gpu.bar.accesses().size(), accesses);
    // Direct source calls: refused offset leaves the value alone.
    uint32_t value = 0x55;
    CHECK(!info.read(0xFFFFFFFF, 0xFFFFFFFF, 0, &value));
    CHECK_EQ(value, 0x55);
  }
}

void test_dev_info() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiInfo info(access, nullptr);
  InfoFacts facts = bonaire_facts();
  info.set_facts(facts);
  FakeFile file;
  namespace f = d::drm_amdgpu_info_device;
  Query q(d::kAmdgpuInfoDevInfo, f::kSize);
  CHECK_EQ(core::amd_info_ioctl(q.view(), info, file), 0);
  CHECK_EQ(file.u32(f::device_id.offset), 0x6650);
  CHECK_EQ(file.u32(f::chip_rev.offset), 1);
  CHECK_EQ(file.u32(f::external_rev.offset), 0x15);   // 1.2: Bonaire rev + 0x14
  CHECK_EQ(file.u32(f::family.offset), d::kAmdgpuFamilyCi);
  CHECK_EQ(file.u32(f::num_shader_engines.offset), 2);
  CHECK_EQ(file.u32(f::num_shader_arrays_per_engine.offset), 1);
  CHECK_EQ(file.u32(f::gpu_counter_freq.offset), 10000);   // kHz: the reference clock, no divide (15.5)
  CHECK_EQ(file.u64(f::max_engine_clock.offset), 1000000);   // kHz from the 10 kHz default (DPM off)
  CHECK_EQ(file.u64(f::max_memory_clock.offset), 1500000);
  CHECK_EQ(file.u32(f::enabled_rb_pipes_mask.offset), 0xB);
  CHECK_EQ(file.u32(f::num_rb_pipes.offset), 4);
  CHECK_EQ(file.u32(f::num_hw_gfx_contexts.offset), 8);
  CHECK_EQ(file.u32(f::cu_active_number.offset), 12);
  CHECK_EQ(file.u32(f::cu_bitmap.offset + 0 * 4), 0x7F);    // [SE 0][SH 0]
  CHECK_EQ(file.u32(f::cu_bitmap.offset + 4 * 4), 0x76);    // [SE 1][SH 0]
  CHECK_EQ(file.u32(f::cu_ao_mask.offset), 0x3 | 0x6u << 16);
  CHECK_EQ(file.u32(f::ce_ram_size.offset), 0x8000);
  CHECK_EQ(file.u32(f::vram_type.offset), d::kAmdgpuVramTypeGddr5);
  CHECK_EQ(file.u32(f::vram_bit_width.offset), 256);
  CHECK_EQ(file.u32(f::wave_front_size.offset), 64);
  CHECK_EQ(file.u32(f::num_shader_visible_vgprs.offset), 256);
  CHECK_EQ(file.u32(f::num_cu_per_sh.offset), 7);
  CHECK_EQ(file.u32(f::num_tcc_blocks.offset), 4);
  CHECK_EQ(file.u32(f::gs_vgt_table_depth.offset), 32);
  CHECK_EQ(file.u32(f::pte_fragment_size.offset), 64 * 1024);   // 7.5 fragment limit 4
  // 9.1: 8 GiB space below the hole; the VA starts above the reserved bottom and stops below the reserved top.
  const uint64_t va_max = file.u64(f::virtual_address_max.offset);
  CHECK(va_max <= (8ull << 30));
  CHECK(va_max > (8ull << 30) - (64ull << 20));
  CHECK_EQ(file.u64(f::high_va_offset.offset), 0);
  // APU flag: none on Bonaire; on Kaveri the fusion bit, KV family and unknown memory type.
  CHECK_EQ(file.u64(f::ids_flags.offset) & 1, 0);
  facts.identity.chip = Chip::Kaveri;
  facts.identity.device = 0x1312;
  info.set_facts(facts);
  CHECK_EQ(core::amd_info_ioctl(q.view(), info, file), 0);
  CHECK_EQ(file.u32(f::family.offset), d::kAmdgpuFamilyKv);
  CHECK_EQ(file.u64(f::ids_flags.offset) & 1, 1);
  CHECK_EQ(file.u32(f::vram_type.offset), d::kAmdgpuVramTypeUnknown);
  // GFX6 (Tahiti): SI family, no CE RAM size from the document, 15.5's fixed TCLK when MUX_TCLK_TO_XCLK is set.
  facts = bonaire_facts();
  facts.identity.chip = Chip::Tahiti;
  facts.identity.device = 0x6798;
  facts.reference_khz = 0;                 // VBIOS not read
  facts.cg_clkpin_cntl_2 = 1u << 8;
  info.set_facts(facts);
  CHECK_EQ(core::amd_info_ioctl(q.view(), info, file), 0);
  CHECK_EQ(file.u32(f::family.offset), d::kAmdgpuFamilySi);
  CHECK_EQ(file.u32(f::ce_ram_size.offset), 0);
  CHECK_EQ(file.u32(f::gpu_counter_freq.offset), 10000);
  facts.cg_clkpin_cntl_2 = 0;
  info.set_facts(facts);
  CHECK_EQ(core::amd_info_ioctl(q.view(), info, file), 0);
  CHECK_EQ(file.u32(f::gpu_counter_freq.offset), 0);   // no reference clock until the VBIOS (D4b)
}

void test_blocks_and_firmware() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiInfo info(access, nullptr);
  InfoFacts facts = bonaire_facts();
  info.set_facts(facts);
  FakeFile file;
  namespace h = d::drm_amdgpu_info_hw_ip;
  auto hw_ip = [&](uint32_t type) {
    Query q(d::kAmdgpuInfoHwIpInfo, h::kSize);
    put(q.args, d::drm_amdgpu_info::query_hw_ip_type, type);
    memset(file.memory, 0xEE, sizeof(file.memory));
    return core::amd_info_ioctl(q.view(), info, file);
  };
  CHECK_EQ(hw_ip(d::kAmdgpuHwIpGfx), 0);
  CHECK_EQ(file.u32(h::hw_ip_version_major.offset), 7);
  CHECK_EQ(file.u32(h::available_rings.offset), 1);
  CHECK_EQ(file.u32(h::ip_discovery_version.offset), 0);
  CHECK_EQ(hw_ip(d::kAmdgpuHwIpCompute), 0);
  CHECK_EQ(file.u32(h::available_rings.offset), 3);
  CHECK_EQ(hw_ip(d::kAmdgpuHwIpDma), 0);
  CHECK_EQ(file.u32(h::hw_ip_version_major.offset), 2);
  CHECK_EQ(file.u32(h::available_rings.offset), 3);
  // UVD and VCE: in the chip table but not running: zeros.
  CHECK_EQ(hw_ip(d::kAmdgpuHwIpUvd), 0);
  CHECK_EQ(file.u32(h::hw_ip_version_major.offset), 0);
  CHECK_EQ(file.u32(h::available_rings.offset), 0);
  CHECK_EQ(hw_ip(d::kAmdgpuHwIpVce), 0);
  CHECK_EQ(file.u32(h::available_rings.offset), 0);

  // HW_IP_COUNT: GFX 1, DMA 2; UVD present but not valid: EINVAL.
  auto count = [&](uint32_t type) {
    Query q(d::kAmdgpuInfoHwIpCount, 4);
    put(q.args, d::drm_amdgpu_info::query_hw_ip_type, type);
    return core::amd_info_ioctl(q.view(), info, file);
  };
  CHECK_EQ(count(d::kAmdgpuHwIpGfx), 0);
  CHECK_EQ(file.u32(0), 1);
  CHECK_EQ(count(d::kAmdgpuHwIpDma), 0);
  CHECK_EQ(file.u32(0), 2);
  CHECK_EQ(count(d::kAmdgpuHwIpUvd), static_cast<uint64_t>(int64_t{core::info_err::kEinval}));

  // A chip without UVD / VCE (Hainan) lists neither block.
  CHECK(!info_block(facts, core::InfoBlock::kVcn).present);
  facts.identity.chip = Chip::Hainan;
  CHECK(!info_block(facts, core::InfoBlock::kUvd).present);
  CHECK(!info_block(facts, core::InfoBlock::kVce).present);
  CHECK_EQ(info_block(facts, core::InfoBlock::kSdma).major, 1);
  CHECK_EQ(info_block(facts, core::InfoBlock::kGfx).major, 6);
  // Engines stopped: nothing valid, no rings, accel not working.
  facts.engines_running = false;
  info.set_facts(facts);
  CHECK(!info_block(facts, core::InfoBlock::kGfx).valid);
  CHECK_EQ(info_user_rings(facts, d::kAmdgpuHwIpGfx), 0);
  CHECK_EQ(core::amd_info_ioctl(Query(d::kAmdgpuInfoAccelWorking, 4).view(), info, file), 0);
  CHECK_EQ(file.u32(0), 0);

  // FW_VERSION without loaded firmware: zeros; an image these chips do not have: zeros.
  core::AmdInfoFirmware fw = info_firmware(nullptr, core::InfoFirmware::kMe, 0);
  CHECK_EQ(fw.version, 0);
  CHECK_EQ(fw.feature, 0);
  fw = info.firmware(core::InfoFirmware::kVcn, 0);
  CHECK_EQ(fw.version, 0);
}

void test_timestamp_and_absent_parts() {
  for (const Gen gen : {Gen::Gfx6, Gen::Gfx7}) {
    FakeAmdSiGpu gpu(gen);
    drivertest::FakeDriverTime time;
    const bool gfx6 = gen == Gen::Gfx6;
    AmdSiRegisterAccess access(gpu.bar, gfx6 ? Generation::Gfx6 : Generation::Gfx7, time);
    const uint32_t capture = gfx6 ? 0xC340 : 0xC398, lsb = gfx6 ? 0xC338 : 0xC390, msb = gfx6 ? 0xC33C : 0xC394;
    // The counter halves only hold the new value after the capture write.
    bool captured = false;
    gpu.bar.define(capture).on_write([&captured](uint64_t v) { captured = v == 1; });
    gpu.bar.define(lsb).on_read([&captured](uint64_t) -> uint64_t { return captured ? 0x89ABCDEF : 0; });
    gpu.bar.define(msb).on_read([&captured](uint64_t) -> uint64_t { return captured ? 0x01234567 : 0; });
    AmdSiInfo info(access, nullptr);
    info.set_facts(bonaire_facts());
    FakeFile file;
    CHECK_EQ(core::amd_info_ioctl(Query(d::kAmdgpuInfoTimestamp, 8).view(), info, file), 0);
    CHECK_EQ(file.u64(0), 0x0123456789ABCDEFull);
    CHECK(gpu.bar.wrote_in_order({{capture, 1}}));

    // Dynamic power management is off (J5): SENSOR is ENOENT.
    Query s(d::kAmdgpuInfoSensor, 4);
    CHECK_EQ(core::amd_info_ioctl(s.view(), info, file), static_cast<uint64_t>(int64_t{core::info_err::kEnoent}));
    // No CRTC object exists before the display (I1): EINVAL.
    CHECK_EQ(core::amd_info_ioctl(Query(d::kAmdgpuInfoCrtcFromId, 4).view(), info, file),
             static_cast<uint64_t>(int64_t{core::info_err::kEinval}));
    // No codec table before the video engines (I2): EINVAL.
    Query v(d::kAmdgpuInfoVideoCaps, 4);
    put(v.args, d::drm_amdgpu_info::video_cap_type, d::kAmdgpuInfoVideoCapsDecode);
    CHECK_EQ(core::amd_info_ioctl(v.view(), info, file), static_cast<uint64_t>(int64_t{core::info_err::kEinval}));
    // No RAS block.
    CHECK_EQ(core::amd_info_ioctl(Query(d::kAmdgpuInfoRasEnabledFeatures, 8).view(), info, file),
             static_cast<uint64_t>(int64_t{core::info_err::kEinval}));
    // No GDS partition offered.
    CHECK_EQ(core::amd_info_ioctl(Query(d::kAmdgpuInfoGdsConfig, 32).view(), info, file), 0);
    for (uint32_t i = 0; i < 32; i += 4) CHECK_EQ(file.u32(i), 0);
    // The VRAM-lost counter and the memory heaps from the snapshot.
    CHECK_EQ(core::amd_info_ioctl(Query(d::kAmdgpuInfoVramLostCounter, 4).view(), info, file), 0);
    CHECK_EQ(file.u32(0), 2);
    core::AmdInfoMemory m = info.memory();
    CHECK_EQ(m.real_vram, 2ull << 30);
    CHECK_EQ(m.vram_usage, 80ull << 20);
    CHECK_EQ(m.gtt_size, 1ull << 30);
    CHECK_EQ(info.userq_slots(d::kAmdgpuHwIpGfx), 0);
  }
}

// VBIOS SIZE / IMAGE / INFO (17): nothing before set_vbios(); then the image the device fetched and its identification strings and
// FirmwareInfo revision; and nothing again once the view is withdrawn.
void test_vbios() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiInfo info(access, nullptr);
  info.set_facts(bonaire_facts());
  FakeFile file;
  const auto query = [&](uint32_t type, uint32_t offset, uint32_t size) {
    Query q(d::kAmdgpuInfoVbios, size);
    put(q.args, d::drm_amdgpu_info::vbios_info_type, type);
    put(q.args, d::drm_amdgpu_info::vbios_info_offset, offset);
    memset(file.memory, 0xEE, sizeof(file.memory));
    return core::amd_info_ioctl(q.view(), info, file);
  };
  namespace f = d::drm_amdgpu_info_vbios;
  CHECK_EQ(query(d::kAmdgpuInfoVbiosSize, 0, 4), 0);
  CHECK_EQ(file.u32(0), 0);
  CHECK_EQ(query(d::kAmdgpuInfoVbiosImage, 0, 16), static_cast<uint64_t>(int64_t{core::info_err::kEinval}));
  CHECK_EQ(query(d::kAmdgpuInfoVbiosInfo, 0, f::kSize), 0);
  for (uint32_t i = 0; i < f::kSize; ++i) CHECK_EQ(file.memory[i], 0);   // no ATOM context: zeros

  uint8_t image[96];
  for (uint32_t i = 0; i < sizeof(image); ++i) image[i] = static_cast<uint8_t>(0x30 + i);
  hardware::amd_atom::AtomStrings strings;
  memcpy(strings.name, "TEST BONAIRE", 13);
  memcpy(strings.part_number, "113-C4430100-O06", 17);
  memcpy(strings.version, "015.039.000.006", 16);
  memcpy(strings.date, "2014/01/02 03:04", 17);
  info.set_vbios(ConstByteView(image, sizeof(image)), &strings, 0x0F2700A1);
  CHECK_EQ(query(d::kAmdgpuInfoVbiosSize, 0, 4), 0);
  CHECK_EQ(file.u32(0), sizeof(image));
  CHECK_EQ(query(d::kAmdgpuInfoVbiosImage, 0, sizeof(image)), 0);
  CHECK(memcmp(file.memory, image, sizeof(image)) == 0);
  CHECK_EQ(query(d::kAmdgpuInfoVbiosImage, 90, 64), 0);   // from an offset to the end
  CHECK(memcmp(file.memory, image + 90, 6) == 0);
  CHECK_EQ(query(d::kAmdgpuInfoVbiosImage, sizeof(image), 4), static_cast<uint64_t>(int64_t{core::info_err::kEinval}));
  CHECK_EQ(query(d::kAmdgpuInfoVbiosInfo, 0, f::kSize), 0);
  CHECK(memcmp(file.memory + f::name.offset, "TEST BONAIRE", 13) == 0);
  CHECK(memcmp(file.memory + f::vbios_pn.offset, "113-C4430100-O06", 17) == 0);
  CHECK(memcmp(file.memory + f::vbios_ver_str.offset, "015.039.000.006", 16) == 0);
  CHECK(memcmp(file.memory + f::date.offset, "2014/01/02 03:04", 17) == 0);
  CHECK_EQ(file.u32(f::version.offset), 0x0F2700A1);
  CHECK_EQ(file.memory[f::name.offset + 40], 0);   // the rest of the field is zero
  info.set_vbios({}, nullptr, 0);
  CHECK_EQ(query(d::kAmdgpuInfoVbiosSize, 0, 4), 0);
  CHECK_EQ(file.u32(0), 0);
}

// Snapshots replaced while readers build DEV_INFO: each answer is one whole snapshot (family and device ID agree).
void test_snapshot_threads() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiInfo info(access, nullptr);
  InfoFacts a = bonaire_facts();
  InfoFacts b = bonaire_facts();
  b.identity.chip = Chip::Tahiti;
  b.identity.device = 0x6798;
  info.set_facts(a);
  std::atomic<bool> stop{false};
  std::atomic<int> torn{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&] {
      while (!stop.load(std::memory_order_relaxed)) {
        core::AmdInfoDeviceState s;
        info.device_state(s);
        const bool bonaire = s.device_id == 0x6650 && s.family == d::kAmdgpuFamilyCi;
        const bool tahiti = s.device_id == 0x6798 && s.family == d::kAmdgpuFamilySi;
        if (!bonaire && !tahiti) torn.fetch_add(1);
      }
    });
  }
  for (int i = 0; i < 20000; ++i) info.set_facts(i & 1 ? a : b);
  stop.store(true);
  for (std::thread& r : readers) r.join();
  CHECK_EQ(torn.load(), 0);
}

}  // namespace

// SENSOR with a DPM sensor source (J5d2b): the clocks of the current level in MHz, the temperature, ENOENT while DPM is off, EINVAL for
// the sensors these parts do not have and for a source that cannot answer; a source swapped while readers run.
struct FakeSensors final : IAmdSiDpmSensors {
  std::atomic<bool> running{true};
  std::atomic<bool> clocks_ok{true};
  std::atomic<int32_t> temp{45000};
  bool dpm_running() override { return running.load(); }
  bool current_clocks(uint32_t* sclk, uint32_t* mclk) override {
    if (!clocks_ok.load()) return false;
    *sclk = 92500;
    *mclk = 137500;
    return true;
  }
  bool temperature(int32_t* milli) override {
    *milli = temp.load();
    return true;
  }
};

void test_sensors() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  AmdSiInfo info(access, nullptr);
  info.set_facts(bonaire_facts());
  FakeFile file;
  auto sensor = [&](uint32_t type) {
    Query q(d::kAmdgpuInfoSensor, 4);
    put(q.args, d::drm_amdgpu_info::sensor_info_type, type);
    return core::amd_info_ioctl(q.view(), info, file);
  };
  const uint64_t enoent = static_cast<uint64_t>(int64_t{core::info_err::kEnoent});
  const uint64_t einval = static_cast<uint64_t>(int64_t{core::info_err::kEinval});
  CHECK(!info.dpm_enabled());
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), enoent);
  static FakeSensors sensors;
  info.set_dpm_sensors(&sensors);
  CHECK(info.dpm_enabled());
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), 0);
  CHECK_EQ(file.u32(0), 925);    // MHz
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxMclk), 0);
  CHECK_EQ(file.u32(0), 1375);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuTemp), 0);
  CHECK_EQ(file.u32(0), 45000);
  sensors.temp = -3000;
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuTemp), 0);
  CHECK_EQ(file.u32(0), 0);
  // Not on these parts: load, power, voltages, the stable and peak clocks.
  for (const uint32_t type : {d::kAmdgpuInfoSensorGpuLoad, d::kAmdgpuInfoSensorGpuAvgPower, d::kAmdgpuInfoSensorVddnb,
                              d::kAmdgpuInfoSensorVddgfx, d::kAmdgpuInfoSensorStablePstateGfxSclk,
                              d::kAmdgpuInfoSensorPeakPstateGfxMclk}) {
    CHECK_EQ(sensor(type), einval);
  }
  sensors.clocks_ok = false;
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), einval);
  sensors.clocks_ok = true;
  sensors.running = false;
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), enoent);
  sensors.running = true;
  // Readers while the source comes and goes.
  std::atomic<bool> stop{false};
  std::atomic<int> bad{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&] {
      while (!stop.load()) {
        uint32_t v = 0;
        const int r = info.read_sensor(core::InfoSensor::kGfxSclk, &v);
        if (r == 0 && v != 92500) ++bad;
        if (r != 0 && r != core::info_err::kEinval) ++bad;
      }
    });
  }
  for (int i = 0; i < 2000; ++i) info.set_dpm_sensors(i % 2 ? &sensors : nullptr);
  stop = true;
  for (std::thread& t : readers) t.join();
  CHECK_EQ(bad.load(), 0);
  info.set_dpm_sensors(nullptr);
  CHECK(!info.dpm_enabled());
}

int main() {
  test_family_and_helpers();
  test_allow_list();
  test_read_mmr();
  test_dev_info();
  test_blocks_and_firmware();
  test_timestamp_and_absent_parts();
  test_vbios();
  test_snapshot_threads();
  test_sensors();
  if (g_failed) {
    printf("AmdSiInfoTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdSiInfoTest: all passed\n");
  return 0;
}
