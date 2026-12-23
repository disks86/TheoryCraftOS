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

// The frame buffer of the Maxwell/Pascal unit against sections 5.5 and 7.4 of docs/Hardware/Nvidia/MaxwellPascal.md: the RAM size of every
// register scheme (GM107 FBPA count and mask, GM200/GP100 per-FBP counts and disables, GP102+ 0x100ce0 with the ECC rule), the GP106 scrub
// wait, mixed-density boards (heaps, the 0x100800 bit, the VRAM allocator keeping scan-out and compression in the lower region), the GP100
// RAM scripts (shadow sets, the final writes, every failure, truncations and bit flips of the memory clock table), and the MMU set-up of
// 7.4 steps 4-8 in the document's order on every chip class.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using hardware::nv_memfifo::NvMemFifoAperture;
using nvmaxtest::chip;
using nvvbiostest::VbiosBuilder;

namespace {

constexpr uint64_t kMiB = 1ull << 20, kGiB = 1ull << 30;

void test_memfifo_bridge() {
  for (uint16_t c : {0x117, 0x118, 0x120, 0x124, 0x126, 0x12b, 0x130, 0x132, 0x134, 0x136, 0x137, 0x138, 0x13b}) {
    hardware::nv_memfifo::NvMemFifoChip mf;
    const NvMaxwellChip ch = chip(c);
    CHECK(nvmaxwell_memfifo_chip(ch, &mf) == NvMaxwellStatus::Ok);
    CHECK_EQ(mf.chipset, c);
    CHECK_EQ(mf.tegra, ch.tegra);
    CHECK_EQ(mf.channel_class, ch.class_channel);
  }
  CHECK(nvmaxwell_memfifo_chip(chip(0x117), nullptr) == NvMaxwellStatus::BadArgument);
}

// --- 7.4 step 1 ---

void test_detect_gm107_mixed() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.poke(reg::kTopFbpCount, 2);
  bar0.poke(reg::kTopFbpaCount, 4);            // two FBPAs per FBP
  bar0.poke(reg::kFuseFbpaDisable, 0x4);       // FBPA 2 off
  for (uint32_t i = 0; i < 4; ++i) bar0.poke(0x11020c + 0x1000 * i, 1024);
  NvMaxwellFbInfo fb;
  CHECK(nvmaxwell_fb_detect(chip(0x117), bar0, time, &fb) == NvMaxwellStatus::Ok);
  CHECK(fb.has_vram);
  CHECK(!fb.scrub_waited);
  CHECK_EQ(fb.vram.size, 3 * kGiB);
  CHECK(fb.vram.mixed);
  // lcomm = smallest FBP size per LTC = 1 GiB; lower = lcomm x 2 LTCs; the rest at lcomm + 64 GiB (7.4 step 2).
  CHECK_EQ(fb.vram.lower, 2 * kGiB);
  CHECK_EQ(fb.vram.heap_count, 2u);
  CHECK(fb.vram.heaps[0].start < 2 * kGiB);
  CHECK(fb.vram.heaps[0].compressible && fb.vram.heaps[0].scanout);
  CHECK_EQ(fb.vram.heaps[1].start, kGiB + 0x1000000000ull);
  CHECK(!fb.vram.heaps[1].compressible);
  CHECK(!fb.vram.heaps[1].scanout);
  CHECK(bar0.writes().empty());   // detection only reads

  // 7.4 step 2: MIXED_MEM_DENSITY, other bits of 0x100800 kept.
  bar0.poke(reg::kFbActiveLtcs, 0x3);
  CHECK(nvmaxwell_fb_mixed_density(chip(0x117), bar0, fb) == NvMaxwellStatus::Ok);
  CHECK_EQ(bar0.peek(reg::kFbActiveLtcs), 0x13u);

  // The allocator over those heaps keeps scan-out and compressed surfaces in the lower region, other buffers may go above.
  drivertest::DmaArena arena;
  hardware::nv_memfifo::NvMemFifoChip mf;
  CHECK(nvmaxwell_memfifo_chip(chip(0x117), &mf) == NvMaxwellStatus::Ok);
  hardware::nv_memfifo::NvMemFifoVramAllocator vram(arena);
  CHECK(vram.initialize(mf, fb.vram));
  hardware::nv_memfifo::NvMemFifoVramRequest big;
  big.bytes = fb.vram.heaps[0].bytes;   // fills the lower heap
  const Optional<hardware::nv_memfifo::NvMemFifoVramBlock> lower = vram.allocate(big);
  CHECK(lower.has_value() && lower.value().heap == 0);
  hardware::nv_memfifo::NvMemFifoVramRequest scanout;
  scanout.bytes = 0x100000;
  scanout.scanout = true;
  CHECK(!vram.allocate(scanout).has_value());   // the upper heap may not carry it
  hardware::nv_memfifo::NvMemFifoVramRequest compressed;
  compressed.bytes = 0x100000;
  compressed.compressed = true;
  CHECK(!vram.allocate(compressed).has_value());
  hardware::nv_memfifo::NvMemFifoVramRequest plain;
  plain.bytes = 0x100000;
  const Optional<hardware::nv_memfifo::NvMemFifoVramBlock> upper = vram.allocate(plain);
  CHECK(upper.has_value() && upper.value().heap == 1 && upper.value().address >= 0x1000000000ull);
}

void test_detect_gm107_uniform() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.poke(reg::kTopFbpCount, 2);
  bar0.poke(reg::kTopFbpaCount, 2);
  for (uint32_t i = 0; i < 2; ++i) bar0.poke(0x11020c + 0x1000 * i, 1024);
  NvMaxwellFbInfo fb;
  CHECK(nvmaxwell_fb_detect(chip(0x118), bar0, time, &fb) == NvMaxwellStatus::Ok);
  CHECK_EQ(fb.vram.size, 2 * kGiB);
  CHECK(!fb.vram.mixed);
  CHECK_EQ(fb.vram.heap_count, 1u);
  bar0.poke(reg::kFbActiveLtcs, 0x2);
  CHECK(nvmaxwell_fb_mixed_density(chip(0x118), bar0, fb) == NvMaxwellStatus::Ok);
  CHECK(bar0.writes().empty());   // not mixed: nothing written
}

void test_detect_gm200_gp100() {
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    bar0.poke(reg::kTopFbpCount, 4);
    bar0.poke(reg::kTopFbpasPerFbp, 1);
    bar0.poke(reg::kTopLtcsPerFbp, 2);
    bar0.poke(reg::kFuseFbpDisable, 0x8);          // FBP 3 floorswept
    bar0.poke(reg::kFuseLtcDisable + 4 * 1, 0x1);   // FBP 1 has one of its two LTCs
    for (uint32_t i = 0; i < 4; ++i) bar0.poke(0x11020c + 0x1000 * i, 1024);
    NvMaxwellFbInfo fb;
    CHECK(nvmaxwell_fb_detect(chip(0x124), bar0, time, &fb) == NvMaxwellStatus::Ok);
    CHECK_EQ(fb.vram.size, 3 * kGiB);
    CHECK_EQ(fb.vram.ltcs, 5u);
    CHECK(fb.vram.mixed);   // FBP 1 covers 1 GiB with one LTC, the others 512 MiB per LTC
    CHECK_EQ(fb.vram.lower, 512 * kMiB * 5);
    CHECK_EQ(bar0.read_count(0x11020c + 0x3000), 0u);   // the disabled FBP is not read
  }
  {
    // GP100: the Pascal FBPA window 0x90020c + 0x4000 * fbpa, two HBM FBPAs per logical FBP.
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    bar0.poke(reg::kTopFbpCount, 4);
    bar0.poke(reg::kTopFbpasPerFbp, 2);
    bar0.poke(reg::kTopLtcsPerFbp, 2);
    for (uint32_t i = 0; i < 8; ++i) bar0.poke(0x90020c + 0x4000 * i, 2048);
    NvMaxwellFbInfo fb;
    CHECK(nvmaxwell_fb_detect(chip(0x130), bar0, time, &fb) == NvMaxwellStatus::Ok);
    CHECK_EQ(fb.vram.size, 16 * kGiB);
    CHECK(!fb.vram.mixed);
    CHECK_EQ(bar0.read_count(0x11020c), 0u);
  }
}

void test_detect_gp102_range() {
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    bar0.poke(hardware::nv_memfifo::kNvmfLocalMemoryRange, (8u << 4) | 10);   // 8 << 30
    NvMaxwellFbInfo fb;
    CHECK(nvmaxwell_fb_detect(chip(0x134), bar0, time, &fb) == NvMaxwellStatus::Ok);
    CHECK_EQ(fb.vram.size, 8 * kGiB);
    CHECK_EQ(fb.vram.heap_count, 1u);
    CHECK(!fb.scrub_waited);
    CHECK_EQ(bar0.read_count(kFbNisoScrubStatus), 0u);
    bar0.poke(hardware::nv_memfifo::kNvmfLocalMemoryRange, (1u << 30) | (8u << 4) | 10);   // ECC: 15/16
    CHECK(nvmaxwell_fb_detect(chip(0x132), bar0, time, &fb) == NvMaxwellStatus::Ok);
    CHECK_EQ(fb.vram.size, 8 * kGiB / 16 * 15);
  }
  {
    // GP106: the scrub bit is waited for first, then the size.
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    bar0.define(kFbNisoScrubStatus).script({0, 0, 0});
    bar0.poke(kFbNisoScrubStatus, 1);
    bar0.poke(hardware::nv_memfifo::kNvmfLocalMemoryRange, (6u << 4) | 10);
    NvMaxwellFbInfo fb;
    CHECK(nvmaxwell_fb_detect(chip(0x136), bar0, time, &fb) == NvMaxwellStatus::Ok);
    CHECK(fb.scrub_waited);
    CHECK_EQ(fb.vram.size, 6 * kGiB);
    CHECK_EQ(bar0.read_count(kFbNisoScrubStatus), 4u);
  }
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    bar0.poke(hardware::nv_memfifo::kNvmfLocalMemoryRange, (6u << 4) | 10);
    NvMaxwellFbInfo fb;
    CHECK(nvmaxwell_fb_detect(chip(0x136), bar0, time, &fb) == NvMaxwellStatus::Timeout);   // the scrub never ends
    CHECK(!fb.has_vram);
    CHECK_EQ(bar0.read_count(hardware::nv_memfifo::kNvmfLocalMemoryRange), 0u);
    CHECK(time.total_delay_us() >= 2000000);
  }
}

void test_detect_tegra_and_failures() {
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    NvMaxwellFbInfo fb;
    for (uint16_t c : {0x12b, 0x13b}) {
      CHECK(nvmaxwell_fb_detect(chip(c), bar0, time, &fb) == NvMaxwellStatus::Ok);
      CHECK(!fb.has_vram);
      CHECK(nvmaxwell_fb_mixed_density(chip(c), bar0, fb) == NvMaxwellStatus::Ok);
    }
    CHECK(bar0.accesses().empty());
    CHECK(nvmaxwell_fb_detect(chip(0x117), bar0, time, nullptr) == NvMaxwellStatus::BadArgument);
  }
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    NvMaxwellFbInfo fb;
    bar0.set_dead(true);
    CHECK(nvmaxwell_fb_detect(chip(0x117), bar0, time, &fb) == NvMaxwellStatus::DeviceLost);
    CHECK(nvmaxwell_fb_detect(chip(0x134), bar0, time, &fb) == NvMaxwellStatus::DeviceLost);
  }
  {
    // A PRI error where a count is read is reported as such, not as a bad count.
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    NvMaxwellFbInfo fb;
    bar0.poke(reg::kTopFbpCount, 0xbadf1100);
    CHECK(nvmaxwell_fb_detect(chip(0x124), bar0, time, &fb) == NvMaxwellStatus::PrivError);
    CHECK(!fb.has_vram);
    bar0.poke(reg::kTopFbpCount, 0);   // no FBP at all
    CHECK(nvmaxwell_fb_detect(chip(0x124), bar0, time, &fb) == NvMaxwellStatus::BadArgument);
    // Memory behind an FBP whose L2 slices are all off.
    bar0.poke(reg::kTopFbpCount, 1);
    bar0.poke(reg::kTopFbpasPerFbp, 1);
    bar0.poke(reg::kTopLtcsPerFbp, 2);
    bar0.poke(reg::kFuseLtcDisable, 0x3);
    bar0.poke(0x11020c, 1024);
    CHECK(nvmaxwell_fb_detect(chip(0x124), bar0, time, &fb) == NvMaxwellStatus::BadArgument);
  }
  {
    // Mixed density on a dead GPU.
    nvmaxtest::Bar0 bar0;
    NvMaxwellFbInfo fb;
    fb.has_vram = true;
    fb.vram.mixed = true;
    bar0.set_dead(true);
    CHECK(nvmaxwell_fb_mixed_density(chip(0x117), bar0, fb) == NvMaxwellStatus::DeviceLost);
  }
}

// --- 7.4 step 3: GP100 RAM scripts ---

constexpr uint32_t kRammap = 0x1000, kScriptList = 0x1100, kRomBytes = 0x2000;

struct ScriptRecorder final : INvVbiosScriptCall {
  explicit ScriptRecorder(nvmaxtest::Bar0& b) : bar0(b) {}
  bool run_script_at(uint32_t address) override {
    calls.push_back(address);
    sets.push_back(static_cast<uint32_t>(bar0.peek(kFbpaBroadcastFbioDelay)));
    return fail_at == 0 || calls.size() != fail_at;
  }
  nvmaxtest::Bar0& bar0;
  std::vector<uint32_t> calls, sets;
  size_t fail_at = 0;
};

VbiosBuilder rammap_image(uint8_t header_length, uint8_t count, uint32_t first_script = 0x1800) {
  VbiosBuilder b(kRomBytes);
  b.image(0, kRomBytes / 512, kImageTypePcAt, true);
  b.bytes(kRammap, {0x11, header_length, 0x10, 0x00, 0x00, 0x01});
  if (header_length >= 0x15) {
    b.u32(kRammap + 0x10, kScriptList);
    b.u8(kRammap + 0x14, count);
  }
  for (uint32_t i = 0; i < count && i < 32; ++i) b.u32(kScriptList + 4 * i, first_script + 0x20 * i);
  return b;
}

void test_gp100_ram_scripts() {
  {
    const VbiosBuilder image = rammap_image(0x15, 4);
    NvVbiosRom rom;
    CHECK(rom.open(image.view()) == NvVbiosRomStatus::Ok);
    nvmaxtest::Bar0 bar0;
    bar0.poke(kFbpaBroadcastFbioDelay, 0x0000a022);   // active set 2, writes to set 2
    bar0.poke(kFbpaBroadcast0584, 0x11000011);
    bar0.poke(kFbpaBroadcast0160, 0x3);
    ScriptRecorder scripts(bar0);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom, kRammap, scripts) == NvMaxwellStatus::Ok);
    CHECK(scripts.calls == (std::vector<uint32_t>{0x1800, 0x1820, 0x1860}));   // set 2 (the active one) is skipped
    CHECK(scripts.sets == (std::vector<uint32_t>{0xa002, 0xa012, 0xa032}));
    CHECK_EQ(bar0.peek(kFbpaBroadcastFbioDelay), 0xa022u);   // restored
    CHECK_EQ(bar0.peek(kFbpaBroadcast0584), 0x00000011u);
    CHECK_EQ(bar0.peek(kFbGp100RamInit), 0xffffffffu);
    CHECK_EQ(bar0.peek(kFbpaBroadcast0160), 0x13u);
    CHECK(bar0.wrote_in_order({{kFbpaBroadcastFbioDelay, 0xa022}, {kFbpaBroadcast0584, 0x11}, {kFbGp100RamInit, 0xffffffff},
                               {kFbpaBroadcast0160, 0x13}}));
  }
  {
    // A script that fails: the shadow field is restored and nothing after it is written.
    const VbiosBuilder image = rammap_image(0x15, 3);
    NvVbiosRom rom;
    CHECK(rom.open(image.view()) == NvVbiosRomStatus::Ok);
    nvmaxtest::Bar0 bar0;
    bar0.poke(kFbpaBroadcastFbioDelay, 0x5);
    ScriptRecorder scripts(bar0);
    scripts.fail_at = 2;
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom, kRammap, scripts) == NvMaxwellStatus::FirmwareError);
    CHECK_EQ(bar0.peek(kFbpaBroadcastFbioDelay), 0x5u);
    CHECK(bar0.writes_to(kFbGp100RamInit).empty());
    CHECK(bar0.writes_to(kFbpaBroadcast0160).empty());
  }
  {
    // Firmware faults, all caught before the first write.
    nvmaxtest::Bar0 bar0;
    const VbiosBuilder good = rammap_image(0x15, 2);
    NvVbiosRom rom;
    CHECK(rom.open(good.view()) == NvVbiosRomStatus::Ok);
    ScriptRecorder scripts(bar0);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x132), bar0, rom, kRammap, scripts) == NvMaxwellStatus::Unsupported);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom, 0, scripts) == NvMaxwellStatus::NoFirmware);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom, kRomBytes - 2, scripts) == NvMaxwellStatus::BadFirmware);   // truncated
    const VbiosBuilder short_header = rammap_image(0x10, 0);
    NvVbiosRom rom2;
    CHECK(rom2.open(short_header.view()) == NvVbiosRomStatus::Ok);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom2, kRammap, scripts) == NvMaxwellStatus::BadFirmware);
    const VbiosBuilder too_many = rammap_image(0x15, 17);
    NvVbiosRom rom3;
    CHECK(rom3.open(too_many.view()) == NvVbiosRomStatus::Ok);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom3, kRammap, scripts) == NvMaxwellStatus::BadFirmware);
    VbiosBuilder zero = rammap_image(0x15, 3);
    zero.u32(kScriptList + 8, 0);
    NvVbiosRom rom4;
    CHECK(rom4.open(zero.view()) == NvVbiosRomStatus::Ok);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom4, kRammap, scripts) == NvMaxwellStatus::BadFirmware);
    VbiosBuilder past_end = rammap_image(0x15, 2);
    past_end.u32(kRammap + 0x10, kRomBytes - 4);   // the second pointer lies outside the image
    NvVbiosRom rom5;
    CHECK(rom5.open(past_end.view()) == NvVbiosRomStatus::Ok);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom5, kRammap, scripts) == NvMaxwellStatus::BadFirmware);
    CHECK(scripts.calls.empty());
    CHECK(bar0.writes().empty());
    bar0.set_dead(true);
    CHECK(nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom, kRammap, scripts) == NvMaxwellStatus::DeviceLost);
    CHECK(scripts.calls.empty());
  }
  {
    // Every truncation of the table and every single-bit flip of its header: no crash, no access outside the image, and either a
    // clean refusal or a run whose script calls are pointers read from the list.
    const VbiosBuilder image = rammap_image(0x15, 3);
    for (uint32_t cut = 0; cut <= kRammap + 0x15; cut += 3) {
      VbiosBuilder b = image;
      b.rom.resize(cut < 0x200 ? 0x200 : cut);
      NvVbiosRom rom;
      if (rom.open(b.view()) != NvVbiosRomStatus::Ok) continue;
      nvmaxtest::Bar0 bar0;
      ScriptRecorder scripts(bar0);
      const NvMaxwellStatus s = nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom, kRammap, scripts);
      CHECK(s == NvMaxwellStatus::BadFirmware || s == NvMaxwellStatus::Ok);
    }
    for (uint32_t bit = 0; bit < 0x18 * 8; ++bit) {
      VbiosBuilder b = image;
      b.rom[kRammap + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      NvVbiosRom rom;
      if (rom.open(b.view()) != NvVbiosRomStatus::Ok) continue;
      nvmaxtest::Bar0 bar0;
      ScriptRecorder scripts(bar0);
      const NvMaxwellStatus s = nvmaxwell_gp100_ram_scripts(chip(0x130), bar0, rom, kRammap, scripts);
      CHECK(s == NvMaxwellStatus::Ok || s == NvMaxwellStatus::BadFirmware);
      CHECK(scripts.calls.size() <= kRamScriptsMax);
      for (uint32_t call : scripts.calls) CHECK(call != 0);
      CHECK(bar0.violations().empty());
    }
  }
}

// --- 7.4 steps 4-8 ---

NvMaxwellMmuSetup setup_for(NvMaxwellBigPage big) {
  NvMaxwellMmuSetup s;
  s.flush_page = 0x12345000;
  s.debug_write = {NvMemFifoAperture::Vram, 0x200000, false};
  s.debug_read = {NvMemFifoAperture::Vram, 0x210000, false};
  s.debug_bytes = 0x10000;
  s.big_page = big;
  return s;
}

void test_mmu_init_gm107() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kFbMmuCtrl, 0x00000400);
  CHECK(nvmaxwell_fb_mmu_init(chip(0x117), bar0, setup_for(NvMaxwellBigPage::Global128K)) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{kFbFlushPage, 0x123450}, {reg::kFbMmuCtrl, 0x400}}));
  bar0.clear_log();
  CHECK(nvmaxwell_fb_mmu_init(chip(0x118), bar0, setup_for(NvMaxwellBigPage::Global64K)) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{kFbFlushPage, 0x123450}, {reg::kFbMmuCtrl, 0x401}}));
  CHECK(bar0.writes_to(kFbMmuDebugCtrl).empty());
  bar0.clear_log();
  CHECK(nvmaxwell_fb_mmu_init(chip(0x117), bar0, setup_for(NvMaxwellBigPage::PerSpace)) == NvMaxwellStatus::BadArgument);
  CHECK(bar0.writes().empty());
  // The PGRAPH debug buffer words.
  const Optional<uint32_t> word = nvmaxwell_gm107_debug_word(chip(0x117), {NvMemFifoAperture::Vram, 0x200000, false});
  CHECK(word.has_value() && word.value() == 0x2000u);
  CHECK(!nvmaxwell_gm107_debug_word(chip(0x117), {NvMemFifoAperture::SystemCoherent, 0x200000, false}).has_value());
  CHECK(!nvmaxwell_gm107_debug_word(chip(0x117), {NvMemFifoAperture::Vram, 0x200800, false}).has_value());
  CHECK(!nvmaxwell_gm107_debug_word(chip(0x117), {NvMemFifoAperture::Vram, 1ull << 40, false}).has_value());
  CHECK(!nvmaxwell_gm107_debug_word(chip(0x124), {NvMemFifoAperture::Vram, 0x200000, false}).has_value());
  CHECK_EQ(nvmaxwell_big_page_bytes(NvMaxwellBigPage::Global128K), 0x20000u);
  CHECK_EQ(nvmaxwell_big_page_bytes(NvMaxwellBigPage::PerSpace), 0x10000u);
}

void test_mmu_init_gm200() {
  const uint32_t w = hardware::nv_memfifo::nvmf_debug_buffer_word({NvMemFifoAperture::Vram, 0x200000, false}).value();
  const uint32_t r = hardware::nv_memfifo::nvmf_debug_buffer_word({NvMemFifoAperture::Vram, 0x210000, false}).value();
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(reg::kFbMmuCtrl, 0x00000401);
    bar0.poke(kFbMmuDebugCtrl, 0x00010000 | (3u << 17));
    CHECK(nvmaxwell_fb_mmu_init(chip(0x124), bar0, setup_for(NvMaxwellBigPage::PerSpace)) == NvMaxwellStatus::Ok);
    // Bit 0 stays as it was in the per-space mode (9.1).
    CHECK(bar0.wrote_exactly({{kFbFlushPage, 0x123450}, {kFbMmuDebugWrite, w}, {kFbMmuDebugRead, r}, {kFbMmuDebugCtrl, 0x00010000 | (1u << 17)},
                              {reg::kFbMmuCtrl, 0x1c01}}));
  }
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(reg::kFbMmuCtrl, 0x1c01);
    NvMaxwellMmuSetup s = setup_for(NvMaxwellBigPage::Global128K);
    s.debug_bytes = 0x40000;   // the size field saturates at 2
    CHECK(nvmaxwell_fb_mmu_init(chip(0x126), bar0, s) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.peek(kFbMmuDebugCtrl), 2u << 17);
    CHECK_EQ(bar0.peek(reg::kFbMmuCtrl), 0x400u);
    s.big_page = NvMaxwellBigPage::Global64K;
    s.debug_bytes = 0x1000;
    CHECK(nvmaxwell_fb_mmu_init(chip(0x126), bar0, s) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.peek(kFbMmuDebugCtrl), 0u);
    CHECK_EQ(bar0.peek(reg::kFbMmuCtrl), 0x1401u);
    CHECK(bar0.writes_to(kFbRemapper).empty());   // Maxwell: no remapper write
    CHECK(bar0.writes_to(kFbHsmmuCtrl).empty());
  }
  {
    // GM20B: system-memory buffers; VRAM and peer buffers refused.
    nvmaxtest::Bar0 bar0;
    NvMaxwellMmuSetup s = setup_for(NvMaxwellBigPage::PerSpace);
    CHECK(nvmaxwell_fb_mmu_init(chip(0x12b), bar0, s) == NvMaxwellStatus::BadArgument);
    s.debug_write.aperture = NvMemFifoAperture::SystemNonCoherent;
    s.debug_read.aperture = NvMemFifoAperture::SystemNonCoherent;
    CHECK(nvmaxwell_fb_mmu_init(chip(0x12b), bar0, s) == NvMaxwellStatus::Ok);
    bar0.clear_log();
    s.debug_read.aperture = NvMemFifoAperture::Peer;
    CHECK(nvmaxwell_fb_mmu_init(chip(0x124), bar0, s) == NvMaxwellStatus::BadArgument);
    s = setup_for(NvMaxwellBigPage::PerSpace);
    s.debug_bytes = 0x800;
    CHECK(nvmaxwell_fb_mmu_init(chip(0x124), bar0, s) == NvMaxwellStatus::BadArgument);
    s.debug_bytes = 0x1800;
    CHECK(nvmaxwell_fb_mmu_init(chip(0x124), bar0, s) == NvMaxwellStatus::BadArgument);
    s = setup_for(NvMaxwellBigPage::PerSpace);
    s.debug_write.address = 0x200800;
    CHECK(nvmaxwell_fb_mmu_init(chip(0x124), bar0, s) == NvMaxwellStatus::BadArgument);
    s = setup_for(NvMaxwellBigPage::PerSpace);
    s.flush_page = 0x12345080;
    CHECK(nvmaxwell_fb_mmu_init(chip(0x124), bar0, s) == NvMaxwellStatus::BadArgument);
    s.flush_page = 1ull << 40;
    CHECK(nvmaxwell_fb_mmu_init(chip(0x124), bar0, s) == NvMaxwellStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
}

void test_mmu_init_pascal() {
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(reg::kFbMmuCtrl, 0x00000001);
    bar0.poke(kFbRemapper, 0x00040003);
    CHECK(nvmaxwell_fb_mmu_init(chip(0x130), bar0, setup_for(NvMaxwellBigPage::PerSpace)) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.peek(kFbRemapper), 0x3u);
    CHECK_EQ(bar0.peek(reg::kFbMmuCtrl), 0x1801u);
    // GP100: the high-speed hub copies come last, after the big page write.
    CHECK(bar0.wrote_in_order({{kFbFlushPage, 0x123450}, {kFbMmuDebugCtrl, 1u << 17}, {kFbRemapper, 0x3}, {reg::kFbMmuCtrl, 0x1801},
                               {kFbHsmmuCtrl, 0x1801}, {kFbHsmmuDebugCtrl, 1u << 17}}));
    CHECK_EQ(bar0.peek(kFbHsmmuDebugWrite), bar0.peek(kFbMmuDebugWrite));
    CHECK_EQ(bar0.peek(kFbHsmmuDebugRead), bar0.peek(kFbMmuDebugRead));
  }
  for (uint16_t c : {0x132, 0x134, 0x136, 0x137, 0x138}) {
    nvmaxtest::Bar0 bar0;
    bar0.poke(kFbRemapper, 0x00040000);
    CHECK(nvmaxwell_fb_mmu_init(chip(c), bar0, setup_for(NvMaxwellBigPage::PerSpace)) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.peek(kFbRemapper), 0u);
    CHECK(bar0.writes_to(kFbHsmmuCtrl).empty());   // GP100 only (7.4 step 8)
    CHECK(nvmaxwell_fb_mmu_init(chip(c), bar0, setup_for(NvMaxwellBigPage::Global64K)) == NvMaxwellStatus::BadArgument);
  }
  {
    // Dead in the middle of the read-modify-writes.
    nvmaxtest::Bar0 bar0;
    bar0.set_dead(true);
    CHECK(nvmaxwell_fb_mmu_init(chip(0x134), bar0, setup_for(NvMaxwellBigPage::PerSpace)) == NvMaxwellStatus::DeviceLost);
  }
}

}  // namespace

int main() {
  test_memfifo_bridge();
  test_detect_gm107_mixed();
  test_detect_gm107_uniform();
  test_detect_gm200_gp100();
  test_detect_gp102_range();
  test_detect_tegra_and_failures();
  test_gp100_ram_scripts();
  test_mmu_init_gm107();
  test_mmu_init_gm200();
  test_mmu_init_pascal();
  return nvmaxtest::report("NvMaxwellFbTest");
}
