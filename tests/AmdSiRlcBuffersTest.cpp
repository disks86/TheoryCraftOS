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

// Host test of the RLC buffers of docs/Hardware/AMD/SouthernSeaIslands.md section 15.3: the buffer contents read back through the GART
// (save/restore list, the GFX6 descriptor and the clear-state words of 7.12, the GFX7 CP table of CE, PFP, ME, MEC and Kaveri's MEC2 jump
// tables), the exact register writes of both generations, the GFX7 gating set-up with the always-on CU mask, missing firmware, and memory
// running out at every allocation with nothing left behind.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdSiFirmware.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRlcBuffers.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVram;
using amdsitest::Gen;
using hardware::driver::MemoryFirmwareSource;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGartStart = 0x100000000ull;

struct Rig {
  explicit Rig(Chip chip)
      : gen(chip_info(chip).generation == Generation::Gfx6 ? Gen::Gfx6 : Gen::Gfx7), gpu(gen), access(gpu.bar, chip_info(chip).generation, time),
        vm(access, chip), window(0, 4 << 20), vram(window, 0, 1ull << 30), gart(vram, vm), firmware(heap), chip(chip) {
    if (!vram.reset(0x10000) || !gart.create(kGartStart, 16 << 20)) abort();
  }
  // A GPU read through the GART (what the RLC sees).
  uint32_t gpu_word(uint64_t address) {
    uint64_t entry = 0;
    if (!gart.entry(address, &entry) || (entry & 1) == 0) return 0xBADBAD;
    const uint8_t* p = hardware::driver::dma_pointer((entry & 0xFFFFFFF000ull) | (address & 0xFFF));
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{p[i]} << (8 * i);
    return v;
  }
  void load_firmware() {
    const std::string p = std::string("amdgpu/") + chip_info(chip).firmware + "_";
    amdsitest::FirmwareFiles f;
    if (gen == Gen::Gfx6) {
      for (const char* n : {"pfp", "me", "ce"}) f.add(p + n + ".bin", amdsitest::firmware_container({1, 0, 0}, 8, 1, 0x100));
      f.add(p + "rlc.bin", amdsitest::firmware_container({1, 0, 0, 0, 0}, 8, 1, 0x400));
      f.add(p + "mc.bin", amdsitest::firmware_container({0, 0}, 8, 1, 0x500));
      f.add(p + "smc.bin", amdsitest::firmware_container({0x10000}, 8, 1, 0x600));
    } else {
      // gfx v1.0 fields: feature version, jt_offset, jt_size. Payload words are base + i.
      f.add(p + "pfp.bin", amdsitest::firmware_container({1, 2, 3}, 8, 1, 0x01000000));
      f.add(p + "me.bin", amdsitest::firmware_container({1, 1, 2}, 8, 1, 0x02000000));
      f.add(p + "ce.bin", amdsitest::firmware_container({1, 4, 4}, 8, 1, 0x03000000));
      f.add(p + "mec.bin", amdsitest::firmware_container({1, 0, 5}, 8, 1, 0x05000000));
      f.add(p + "mec2.bin", amdsitest::firmware_container({1, 6, 1}, 8, 1, 0x06000000));
      f.add(p + "rlc.bin", amdsitest::firmware_container({1, 0, 0, 0, 0}, 8, 1, 0x04000000));
      f.add(p + "sdma.bin", amdsitest::firmware_container({9, 1, 2, 3}, 8, 1, 0x07000000));
      if (!chip_info(chip).apu) {
        f.add(p + "mc.bin", amdsitest::firmware_container({0, 0}, 8, 1, 0x500));
        f.add(p + "smc.bin", amdsitest::firmware_container({0x20000}, 8, 1, 0x600));
      }
    }
    MemoryFirmwareSource source = f.source();
    FirmwareSelection s;
    s.chip = chip;
    const AmdSiFirmware::Result r = firmware.load(source, s, true);
    if (r.error != FirmwareError::None) printf("firmware: %s %s\n", firmware_error_name(r.error), r.name.c_str());
  }
  Gen gen;
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVm vm;
  FakeAmdSiVram window;
  AmdSiVram vram;
  AmdSiGart gart;
  drivertest::DmaArena arena;
  amdsitest::TestAllocator heap;
  AmdSiFirmware firmware;
  Chip chip;
};

std::vector<uint32_t> clear_state_of(Chip chip) {
  std::vector<uint32_t> words(clear_state_words(chip_info(chip).generation));
  AmdSiPm4Writer w(chip_info(chip).generation, ArrayView<uint32_t>(words.data(), words.size()));
  emit_clear_state(w, chip);
  return words;
}

void test_gfx6(Chip chip) {
  Rig rig(chip);
  rig.load_firmware();
  AmdSiRlcBuffers buffers(chip);
  rig.gpu.bar.clear_log();
  buffers.program(rig.access);   // before create: nothing
  CHECK(rig.gpu.bar.writes().empty());
  CHECK(buffers.create(rig.arena, rig.gart, rig.firmware) == RlcBufferStatus::Ready);
  const ArrayView<const uint32_t> list = rlc_save_restore_list(chip);
  if (chip == Chip::CapeVerde) {
    CHECK(list.size() > 0);
    CHECK(buffers.save_restore_gpu() != 0);
    for (uint32_t i = 0; i < list.size(); ++i) CHECK_EQ(rig.gpu_word(buffers.save_restore_gpu() + 4 * i), list[i]);
  } else {
    CHECK_EQ(buffers.save_restore_gpu(), 0);
  }
  // The descriptor: data address high, low, size; the data 256 bytes in.
  const uint64_t cs = buffers.clear_state_gpu();
  CHECK_EQ(cs & 0xFF, 0);
  CHECK_EQ(buffers.clear_state_data_gpu(), cs + 256);
  CHECK_EQ(rig.gpu_word(cs), (cs + 256) >> 32);
  CHECK_EQ(rig.gpu_word(cs + 4), static_cast<uint32_t>(cs + 256));
  const std::vector<uint32_t> state = clear_state_of(chip);
  CHECK_EQ(rig.gpu_word(cs + 8), state.size() * 4);
  CHECK_EQ(buffers.clear_state_bytes(), state.size() * 4);
  for (uint32_t i = 0; i < state.size(); ++i) CHECK_EQ(rig.gpu_word(cs + 256 + 4 * i), state[i]);
  CHECK_EQ(buffers.cp_table_gpu(), 0);   // GFX7 only
  rig.gpu.bar.clear_log();
  buffers.program(rig.access);
  std::vector<Write> expected;
  if (chip == Chip::CapeVerde) expected.push_back({0xC310, static_cast<uint32_t>(buffers.save_restore_gpu() >> 8)});
  expected.push_back({0xC320, static_cast<uint32_t>(cs >> 8)});
  CHECK(rig.gpu.bar.wrote_exactly(expected));
  // The gating set-up is GFX7's.
  rig.gpu.bar.clear_log();
  AmdSiRlcBuffers::program_gating_setup(rig.access, chip_info(chip), GfxConfig());
  CHECK(rig.gpu.bar.writes().empty());
  buffers.destroy();
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

void test_gfx7(Chip chip) {
  Rig rig(chip);
  rig.load_firmware();
  AmdSiRlcBuffers buffers(chip);
  CHECK(buffers.create(rig.arena, rig.gart, rig.firmware) == RlcBufferStatus::Ready);
  const bool kaveri = chip == Chip::Kaveri;
  // CE (offset 4, 4 words), PFP (2, 3), ME (1, 2), MEC (0, 5), Kaveri MEC2 (6, 1).
  std::vector<uint32_t> table;
  for (uint32_t i = 0; i < 4; ++i) table.push_back(0x03000004 + i);
  for (uint32_t i = 0; i < 3; ++i) table.push_back(0x01000002 + i);
  for (uint32_t i = 0; i < 2; ++i) table.push_back(0x02000001 + i);
  for (uint32_t i = 0; i < 5; ++i) table.push_back(0x05000000 + i);
  if (kaveri) table.push_back(0x06000006);
  CHECK_EQ(buffers.cp_table_words(), table.size());
  for (uint32_t i = 0; i < table.size(); ++i) CHECK_EQ(rig.gpu_word(buffers.cp_table_gpu() + 4 * i), table[i]);
  const std::vector<uint32_t> state = clear_state_of(chip);
  const uint64_t cs = buffers.clear_state_gpu();
  CHECK_EQ(buffers.clear_state_data_gpu(), cs);
  for (uint32_t i = 0; i < state.size(); ++i) CHECK_EQ(rig.gpu_word(cs + 4 * i), state[i]);
  const ArrayView<const uint32_t> list = rlc_save_restore_list(chip);
  rig.gpu.bar.clear_log();
  buffers.program(rig.access);
  std::vector<Write> expected;
  if (list.size() != 0) {
    expected.push_back({0xC4B0, 0x90});
    for (const uint32_t w : list) expected.push_back({0xC4B4, w});
    expected.push_back({0xC374, static_cast<uint32_t>(buffers.save_restore_gpu() >> 8)});
  }
  expected.insert(expected.end(), {{0xC4B0, 0x3D}, {0xC4B4, cs >> 32}, {0xC4B4, static_cast<uint32_t>(cs)}, {0xC4B4, state.size() * 4},
                                   {0xC378, static_cast<uint32_t>(buffers.cp_table_gpu() >> 8)}});
  CHECK(rig.gpu.bar.wrote_exactly(expected));
  CHECK_EQ(list.size() != 0, chip == Chip::Kaveri || chip == Chip::Kabini || chip == Chip::Mullins);
}

void test_gating_setup() {
  Rig rig(Chip::Hawaii);
  GfxConfig config;
  config.active_cus[0][0] = 0b1011000;   // first two: bits 3 and 4
  config.active_cus[1][0] = 0b1;         // only one
  config.active_cus[2][0] = 0;
  config.active_cus[3][0] = 0xFF;        // bits 0 and 1
  config.active_cu_count = 44;
  CHECK_EQ(rlc_always_on_cu_mask(config, chip_info(Chip::Hawaii)), 0x18u | (0x1u << 16));   // SEs 2 and 3 lie beyond the register
  rig.gpu.bar.define(0x8708).reset_value(0x12345678);
  rig.gpu.bar.define(0xC37C).reset_value(0xAABBCCDD);
  rig.gpu.bar.define(0xC450).reset_value(0xFFFFFF00);
  AmdSiRlcBuffers::program_gating_setup(rig.access, chip_info(Chip::Hawaii), config);
  CHECK(rig.gpu.bar.wrote_in_order({{0x8708, 0x00605678}, {0xC434, 0x10101010}, {0xC37C, 0xAABBCC03},
                                    {0xC44C, rlc_always_on_cu_mask(config, chip_info(Chip::Hawaii))}, {0xC450, 0xFFFFFF2C}}));
  // Kaveri: one SE, one SH.
  GfxConfig k;
  k.active_cus[0][0] = 0b1100;
  k.active_cus[0][1] = 0b1111;   // no second SH on Kaveri: ignored
  CHECK_EQ(rlc_always_on_cu_mask(k, chip_info(Chip::Kaveri)), 0b1100);
}

void test_failures() {
  // GFX7 without the CP images.
  {
    Rig rig(Chip::Bonaire);
    AmdSiRlcBuffers buffers(Chip::Bonaire);
    CHECK(buffers.create(rig.arena, rig.gart, rig.firmware) == RlcBufferStatus::NoFirmware);
    CHECK(!buffers.ready());
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  // Memory running out at every allocation (device memory and the heap list), for a chip with all three buffers.
  for (const Chip chip : {Chip::Kaveri, Chip::CapeVerde}) {
    bool reached = false;
    for (uint32_t n = 0; n < 16 && !reached; ++n) {
      Rig rig(chip);
      rig.load_firmware();
      const uint64_t before_device = rig.arena.live_device_allocations();
      const uint64_t before_heap = rig.arena.live_heap_allocations();
      rig.arena.fail_after(n);
      AmdSiRlcBuffers buffers(chip);
      const RlcBufferStatus status = buffers.create(rig.arena, rig.gart, rig.firmware);
      rig.arena.fail_after(~0u);
      if (status == RlcBufferStatus::Ready) {
        buffers.destroy();
        CHECK_EQ(rig.arena.live_device_allocations(), before_device);
        CHECK(n >= 3);   // three device buffers and the heap list at least
        reached = true;
        continue;
      }
      CHECK(status == RlcBufferStatus::NoMemory);
      CHECK(!buffers.ready());
      CHECK_EQ(rig.arena.live_device_allocations(), before_device);
      CHECK_EQ(rig.arena.live_heap_allocations(), before_heap);
    }
    CHECK(reached);
  }
  // The GART full: nothing kept.
  {
    Rig rig(Chip::CapeVerde);
    rig.load_firmware();
    std::vector<uint64_t> held;
    for (;;) {
      const Optional<uint64_t> a = rig.gart.map_buffer(0x1000, 1 << 20, true);
      if (!a.has_value()) break;
      held.push_back(a.value());
    }
    AmdSiRlcBuffers buffers(Chip::CapeVerde);
    CHECK(buffers.create(rig.arena, rig.gart, rig.firmware) == RlcBufferStatus::NoMemory);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    for (const uint64_t a : held) CHECK(rig.gart.unmap_buffer(a));
  }
  CHECK(strcmp(rlc_buffer_status_name(RlcBufferStatus::BadJumpTable), "?") != 0);
}

}  // namespace

int main() {
  test_gfx6(Chip::CapeVerde);
  test_gfx6(Chip::Tahiti);
  test_gfx6(Chip::Hainan);
  test_gfx7(Chip::Bonaire);
  test_gfx7(Chip::Hawaii);
  test_gfx7(Chip::Kaveri);
  test_gfx7(Chip::Kabini);
  test_gfx7(Chip::Mullins);
  test_gating_setup();
  test_failures();
  if (g_failed != 0) {
    printf("AmdSiRlcBuffersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiRlcBuffersTest: all passed\n");
  return 0;
}
