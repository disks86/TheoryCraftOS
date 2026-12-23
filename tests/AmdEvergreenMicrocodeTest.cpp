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

// The firmware loaders of docs/Hardware/AMD/EvergreenNorthernIslands.md section 8 against register models: CP microcode (8.2), RLC
// (8.3, discrete, Fusion and Aruba with and without load balancing), MC sequencer (8.4, every branch and the training time-out) and
// the SMC (8.5: upload, vectors, start, messages, time-out, idle wait, header tables).
#include <stdint.h>
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenFirmware.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdEvergreenSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMicrocode.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenFirmwareFiles;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

struct Loaded {
  explicit Loaded(const AmdEvergreenChip& c) : files(c), firmware(allocator) {
    auto source = files.source();
    CHECK(firmware.load(source, c) == FirmwareError::None);
  }
  FakeAmdEvergreenFirmwareFiles files;
  drivertest::DmaArena allocator{16ull << 20};
  AmdEvergreenFirmware firmware;
};

void cp_evergreen() {
  const AmdEvergreenChip c = chip(0x6898);
  Loaded fw(c);
  FakeAmdEvergreenGpu gpu(c);
  CHECK(load_cp_microcode(gpu.hw, fw.firmware));
  CHECK(gpu.mmio.writes_to(0x86D8) == std::vector<uint64_t>{(1u << 28) | (1u << 26)});
  CHECK(gpu.mmio.peek(0xC104) == ((1u << 27) | (15u << 8) | 3u));
  const auto pfp = gpu.mmio.writes_to(0xC154);
  const auto me = gpu.mmio.writes_to(0xC160);
  CHECK(pfp.size() == 1120 && me.size() == 1376);
  if (pfp.size() == 1120) CHECK(pfp[0] == 0xA0000000 && pfp[1119] == (0xA0000000 | 1119));
  if (me.size() == 1376) CHECK(me[5] == (0xB0000000 | 5));
  CHECK(gpu.mmio.writes_to(0xC150).size() == 3 && gpu.mmio.writes_to(0xC15C).size() == 2 && gpu.mmio.writes_to(0xC158).size() == 1);
  CHECK(gpu.mmio.writes_to(0x8540).empty());
  // Order: halt, RB_CNTL, PFP address, ..., ME address, ..., the three resets.
  const auto w = gpu.mmio.writes();
  CHECK(w.size() == 2 + 2 + 1120 + 1 + 1376 + 3);
  if (w.size() > 4) CHECK(w[0].offset == 0x86D8 && w[1].offset == 0xC104 && w[2].offset == 0xC150 && w[3].offset == 0xC154);
  CHECK(w.back().offset == 0xC158);
}

void cp_cayman() {
  const AmdEvergreenChip c = chip(0x9900);
  Loaded fw(c);
  FakeAmdEvergreenGpu gpu(c);
  CHECK(load_cp_microcode(gpu.hw, fw.firmware));
  CHECK(gpu.mmio.writes_to(0x8540) == std::vector<uint64_t>{0});
  CHECK(gpu.mmio.writes_to(0xC104).empty());
  CHECK(gpu.mmio.writes_to(0xC154).size() == 2176 && gpu.mmio.writes_to(0xC160).size() == 2176);
  // No image, or an image of another chip's size: refused, nothing written.
  drivertest::DmaArena allocator(16ull << 20);
  AmdEvergreenFirmware empty(allocator);
  FakeAmdEvergreenGpu gpu2(c);
  CHECK(!load_cp_microcode(gpu2.hw, empty));
  CHECK(gpu2.mmio.write_count() == 0);
  Loaded evergreen(chip(0x6898));
  CHECK(!load_cp_microcode(gpu2.hw, evergreen.firmware));
  CHECK(gpu2.mmio.write_count() == 0);
}

void rlc_discrete() {
  const AmdEvergreenChip c = chip(0x6718);
  Loaded fw(c);
  FakeAmdEvergreenGpu gpu(c);
  CHECK(load_rlc(gpu.hw, fw.firmware, nullptr));
  const auto w = gpu.mmio.writes();
  CHECK(w.size() >= 9);
  if (w.size() >= 9) {
    CHECK(w[0].offset == 0x3F00 && w[0].value == 0 && w[1].offset == 0x3F0C && w[1].value == 0);
    CHECK(w[2].offset == 0x3F10 && w[3].offset == 0x3F20 && w[4].offset == 0x3F1C && w[5].offset == 0x3F14 && w[6].offset == 0x3F18);
    CHECK(w[7].offset == 0x3F44 && w[8].offset == 0x3F48);
  }
  const auto addr = gpu.mmio.writes_to(0x3F2C);
  const auto data = gpu.mmio.writes_to(0x3F30);
  CHECK(addr.size() == 1025 && data.size() == 1024);
  if (addr.size() == 1025 && data.size() == 1024) {
    CHECK(addr[7] == 7 && data[7] == (0xC0000000 | 7) && addr[1024] == 0);
  }
  CHECK(gpu.mmio.peek(0x3F00) == 1);
  stop_rlc(gpu.hw);
  CHECK(gpu.mmio.peek(0x3F00) == 0);
}

void rlc_fusion() {
  const AmdEvergreenChip c = chip(0x9640);
  Loaded fw(c);
  FakeAmdEvergreenGpu gpu(c);
  CHECK(!load_rlc(gpu.hw, fw.firmware, nullptr));   // an IGP needs its buffers
  CHECK(gpu.mmio.write_count() == 0);
  const RlcBufferAddresses buffers{0x0000001234567800ull, 0x00000000ABCDEF00ull};
  CHECK(load_rlc(gpu.hw, fw.firmware, &buffers));
  CHECK(gpu.mmio.writes_to(0x3F14) == std::vector<uint64_t>{0});
  CHECK(gpu.mmio.writes_to(0x3F18) == std::vector<uint64_t>{0});
  CHECK(gpu.mmio.peek(0x3F10) == 0x12345678 && gpu.mmio.peek(0x3F20) == 0x00ABCDEF);
  CHECK(gpu.mmio.writes_to(0x3F1C).empty());
  CHECK(gpu.mmio.writes_to(0x3F30).size() == 768);
  CHECK(gpu.mmio.peek(0x3F00) == (1u | (1u << 7) | (1u << 8)));
  CHECK(gpu.mmio.writes_to(0x3FEC).empty());
}

void rlc_aruba() {
  const RlcBufferAddresses buffers{0x100000, 0x200000};
  {  // Every SIMD active: load balancing.
    const AmdEvergreenChip c = chip(0x9900);
    Loaded fw(c);
    FakeAmdEvergreenGpu gpu(c);
    gpu.mmio.poke(0x8950, 0);
    CHECK(load_rlc(gpu.hw, fw.firmware, &buffers));
    CHECK(gpu.mmio.peek(0x3FE8) == 0x00030003 && gpu.mmio.peek(0x3FEC) == 0x00601004 && gpu.mmio.peek(0x3FE4) == 0xFFFFFFFF);
    CHECK(gpu.mmio.writes_to(0x3F18) == std::vector<uint64_t>{0});
    CHECK(gpu.mmio.writes_to(0x3F14) == std::vector<uint64_t>{0x2000});
    CHECK(gpu.mmio.peek(0x3F10) == 0x1000 && gpu.mmio.peek(0x3F20) == 0x2000);
    CHECK(gpu.mmio.writes_to(0x3F30).size() == 1536);
  }
  {  // A fused-off SIMD: the load-balancing registers are left alone.
    const AmdEvergreenChip c = chip(0x9900);
    Loaded fw(c);
    FakeAmdEvergreenGpu gpu(c);
    gpu.set_simd_config(drivertest::FakeAmdEvergreenGpu::kBroadcast, 0x00200000);   // what a read with broadcast selected returns
    CHECK(load_rlc(gpu.hw, fw.firmware, &buffers));
    CHECK(gpu.mmio.writes_to(0x3FE8).empty() && gpu.mmio.writes_to(0x3FEC).empty() && gpu.mmio.writes_to(0x3FE4).empty());
    CHECK(gpu.mmio.writes_to(0x3F14).empty() && gpu.mmio.writes_to(0x3F18).empty());
  }
}

void mc_paths() {
  const AmdEvergreenChip barts = chip(0x6738);
  {
    Loaded fw(barts);
    FakeAmdEvergreenGpu gpu(barts);
    gpu.mmio.poke(0x2A00, 0x50000000);
    gpu.mmio.poke(0x29D0, 0x100);
    const McFirmwareOutcome o = load_mc_firmware(gpu.hw, fw.firmware);
    CHECK(o.result == McFirmwareResult::Loaded && o.training_complete);
    CHECK(gpu.mmio.writes_to(0x28C8) == (std::vector<uint64_t>{0x8, 0x10, 0x8, 0x4, 0x1}));
    const auto index = gpu.mmio.writes_to(0x2A44);
    const auto data = gpu.mmio.writes_to(0x2A48);
    CHECK(index.size() == 29 && data.size() == 29);
    if (index.size() == 29) CHECK(index[0] == tables::kBartsIoDebug[0].index && data[28] == tables::kBartsIoDebug[28].data);
    const auto pgm = gpu.mmio.writes_to(0x28CC);
    CHECK(pgm.size() == 6024);
    if (pgm.size() == 6024) CHECK(pgm[6023] == (0xD0000000 | 6023));
    // The I/O debug pairs come before the program, the program before the start.
    const auto w = gpu.mmio.writes();
    uint64_t first_pgm = 0, last_debug = 0, run = 0;
    for (uint64_t i = 0; i < w.size(); ++i) {
      if (w[i].offset == 0x28CC && first_pgm == 0) first_pgm = i;
      if (w[i].offset == 0x2A48) last_debug = i;
      if (w[i].offset == 0x28C8 && w[i].value == 1) run = i;
    }
    CHECK(last_debug < first_pgm && first_pgm < run);
  }
  {  // Training never completes: still loaded, the time-out only reported.
    Loaded fw(barts);
    FakeAmdEvergreenGpu gpu(barts);
    gpu.mmio.poke(0x2A00, 0x5FFFFFFF);
    const McFirmwareOutcome o = load_mc_firmware(gpu.hw, fw.firmware);
    CHECK(o.result == McFirmwareResult::Loaded && !o.training_complete);
    CHECK(gpu.time.total_delay_us() >= 100000);
  }
  {  // Not GDDR5.
    Loaded fw(barts);
    FakeAmdEvergreenGpu gpu(barts);
    gpu.mmio.poke(0x2A00, 0x40000000);
    CHECK(load_mc_firmware(gpu.hw, fw.firmware).result == McFirmwareResult::NotGddr5);
    CHECK(gpu.mmio.write_count() == 0);
  }
  {  // Already running.
    Loaded fw(barts);
    FakeAmdEvergreenGpu gpu(barts);
    gpu.mmio.poke(0x2A00, 0x50000000);
    gpu.mmio.poke(0x28C8, 1);
    CHECK(load_mc_firmware(gpu.hw, fw.firmware).result == McFirmwareResult::AlreadyRunning);
    CHECK(gpu.mmio.write_count() == 0);
  }
  {  // No image; chips without MC firmware.
    drivertest::DmaArena allocator(16ull << 20);
    AmdEvergreenFirmware empty(allocator);
    FakeAmdEvergreenGpu gpu(barts);
    CHECK(load_mc_firmware(gpu.hw, empty).result == McFirmwareResult::NoImage);
    FakeAmdEvergreenGpu cypress(chip(0x6898));
    CHECK(load_mc_firmware(cypress.hw, empty).result == McFirmwareResult::NotApplicable);
    FakeAmdEvergreenGpu aruba(chip(0x9900));
    CHECK(load_mc_firmware(aruba.hw, empty).result == McFirmwareResult::NotApplicable);
    CHECK(cypress.mmio.write_count() == 0 && aruba.mmio.write_count() == 0 && gpu.mmio.write_count() == 0);
  }
  {  // Cayman: its own table and the 6037-word program.
    const AmdEvergreenChip cayman = chip(0x6718);
    Loaded fw(cayman);
    FakeAmdEvergreenGpu gpu(cayman);
    gpu.mmio.poke(0x2A00, 0x50000000);
    gpu.mmio.poke(0x29D0, 0x100);
    CHECK(load_mc_firmware(gpu.hw, fw.firmware).result == McFirmwareResult::Loaded);
    CHECK(gpu.mmio.writes_to(0x28CC).size() == 6037);
    CHECK(gpu.mmio.writes_to(0x2A48).size() == 29 && gpu.mmio.writes_to(0x2A48)[0] == tables::kCaymanIoDebug[0].data);
  }
  CHECK(mc_io_debug_table(chip(0x6758)).data() == tables::kTurksIoDebug && mc_io_debug_table(chip(0x6779)).size() == 29);
  CHECK(mc_io_debug_table(chip(0x68E8)).empty());
}

void smc() {
  const AmdEvergreenChip turks = chip(0x6758);
  Loaded fw(turks);
  FakeAmdEvergreenGpu gpu(turks);
  drivertest::FakeAmdEvergreenSmc sram_model(gpu.mmio, turks.smc_sram_bytes());
  AmdEvergreenSmcSram sram(gpu.mmio, turks.smc_sram_bytes());
  AmdEvergreenSmc smc(gpu.hw, sram);
  gpu.mmio.poke(0x208, (1u << 0) | (1u << 11) | (1u << 5));
  sram_model.set_word(0x7FFC, 0x11111111);
  CHECK(smc.running());
  CHECK(smc.upload(fw.firmware));
  CHECK(gpu.mmio.peek(0x208) == (1u << 5));   // reset held, clock off, other bits kept
  CHECK(!smc.running());
  CHECK(sram_model.word(0x7FFC) == 0);        // cleared
  CHECK(sram_model.word(0x0) == 0);
  const uint32_t bytes = turks.firmware_size(FirmwareImage::Smc);   // 0x605B: 3 bytes in the last dword
  auto expect = [](uint32_t i) { return FakeAmdEvergreenFirmwareFiles::smc_byte(i); };
  CHECK(sram_model.word(0x100) == ((expect(0) << 24) | (expect(1) << 16) | (expect(2) << 8) | expect(3)));
  const uint32_t last = (bytes / 4) * 4;
  CHECK(sram_model.word(0x100 + last) == ((expect(last) << 24) | (expect(last + 1) << 16) | (expect(last + 2) << 8)));
  CHECK(sram_model.word(0x100 + last + 4) == 0);
  CHECK(sram_model.bad_accesses() == 0);
  for (uint32_t i = 0; i < 10; ++i) CHECK(gpu.mmio.peek(0x218 + 4 * i) == tables::kTurksSmcVectors[i]);
  CHECK(gpu.mmio.writes_to(0x214).empty() && gpu.mmio.writes_to(0x240).empty());
  // Messages only while running.
  SmcResponse r = smc.send(0x10);
  CHECK(!r.sent && gpu.mmio.writes_to(0x20C).empty());
  smc.start();
  const auto io = gpu.mmio.writes_to(0x208);
  CHECK(io.size() >= 2 && io[io.size() - 2] == ((1u << 5) | (1u << 11)) && io.back() == ((1u << 5) | (1u << 11) | 1u));
  CHECK(smc.running());
  gpu.mmio.poke(0x20C, 0xAB0000FF);
  gpu.mmio.define(0x20C).on_write([&gpu](uint64_t v) { gpu.mmio.poke(0x20C, (v & 0xFFFF00FF) | 0x0100); });
  r = smc.send(0x5C);
  CHECK(r.sent && r.ok() && r.value == 1);
  CHECK(gpu.mmio.writes_to(0x20C).back() == 0xAB00005C);   // read-modify-write of bits 7:0
  gpu.mmio.define(0x20C).on_write([&gpu](uint64_t v) { gpu.mmio.poke(0x20C, (v & 0xFFFF00FF) | 0xFF00); });
  r = smc.send(0x5D);
  CHECK(r.sent && !r.ok() && r.value == 0xFF);
  gpu.mmio.define(0x20C).on_write([&gpu](uint64_t v) { gpu.mmio.poke(0x20C, v & 0xFFFF00FF); });
  const uint64_t before = gpu.time.total_delay_us();
  r = smc.send(0x5E);
  CHECK(r.sent && r.value == 0 && !r.ok());
  CHECK(gpu.time.total_delay_us() - before >= 100000);
  // Idle wait.
  CHECK(!smc.wait_for_inactive());
  gpu.mmio.poke(0x208, gpu.mmio.peek(0x208) | (1u << 2));
  CHECK(smc.wait_for_inactive());
  // Header tables.
  sram_model.set_word(0x108, 0x00001234);
  sram_model.set_word(0x10C, 0xFFFF2000);
  uint16_t a = 0;
  CHECK(smc.table_address(AmdEvergreenSmc::kSoftRegisters, &a) && a == 0x1234);
  CHECK(smc.table_address(AmdEvergreenSmc::kStateTable, &a) && a == 0x2000);
  CHECK(!smc.table_address(AmdEvergreenSmc::kSpllTable, &a));   // Cayman only
  CHECK(!smc.table_address(0x04, &a));
  smc.halt();
  CHECK(!smc.running());
}

void smc_refusals() {
  // IGP: no SMC. Missing image. An image that does not fit (made-up SRAM size).
  drivertest::DmaArena allocator(16ull << 20);
  {
    const AmdEvergreenChip palm = chip(0x9802);
    Loaded fw(palm);
    FakeAmdEvergreenGpu gpu(palm);
    AmdEvergreenSmcSram sram(gpu.mmio, 0x8000);
    AmdEvergreenSmc smc(gpu.hw, sram);
    CHECK(!smc.upload(fw.firmware));
    CHECK(gpu.mmio.write_count() == 0);
  }
  {
    const AmdEvergreenChip cayman = chip(0x6718);
    AmdEvergreenFirmware empty(allocator);
    FakeAmdEvergreenGpu gpu(cayman);
    AmdEvergreenSmcSram sram(gpu.mmio, cayman.smc_sram_bytes());
    AmdEvergreenSmc smc(gpu.hw, sram);
    CHECK(!smc.upload(empty));
    CHECK(gpu.mmio.write_count() == 0);
  }
  {
    const AmdEvergreenChip cayman = chip(0x6718);
    Loaded fw(cayman);
    FakeAmdEvergreenGpu gpu(cayman);
    drivertest::FakeAmdEvergreenSmc model(gpu.mmio, 0x7A00);
    AmdEvergreenSmcSram sram(gpu.mmio, 0x7A00);   // a made-up limit: Cayman's 0x79EC bytes at 0x100 end at 0x7AEC
    AmdEvergreenSmc smc(gpu.hw, sram);
    CHECK(!smc.upload(fw.firmware));
    CHECK(gpu.mmio.write_count() == 0);   // refused before the SMC is touched
    CHECK(model.bad_accesses() == 0);
    // With the real limit it fits, and the Cayman-only tables are readable.
    FakeAmdEvergreenGpu gpu2(cayman);
    drivertest::FakeAmdEvergreenSmc model2(gpu2.mmio, 0xC000);
    AmdEvergreenSmcSram sram2(gpu2.mmio, 0xC000);
    AmdEvergreenSmc smc2(gpu2.hw, sram2);
    CHECK(smc2.upload(fw.firmware));
    model2.set_word(0x130, 0x0000ABCD);
    uint16_t a = 0;
    CHECK(smc2.table_address(AmdEvergreenSmc::kSpllTable, &a) && a == 0xABCD);
  }
}

}  // namespace

int main() {
  cp_evergreen();
  cp_cayman();
  rlc_discrete();
  rlc_fusion();
  rlc_aruba();
  mc_paths();
  smc();
  smc_refusals();
  if (g_failed) {
    printf("AmdEvergreenMicrocodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenMicrocodeTest: all passed\n");
  return 0;
}
