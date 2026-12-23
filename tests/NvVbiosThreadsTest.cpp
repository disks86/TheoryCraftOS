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

// Threaded host test of the NvVbios unit (contract section 7.3, concurrency): the unit keeps no shared mutable state, so several GPUs
// (or several family units reading one GPU's copied image) may use it at once. Six threads share one read-only image and each, in a
// loop, opens the image chain, the BIT directory and the DCB, scores the image as a shadow source into its own buffer, and runs a
// devinit script with its own interpreter on its own BAR0 model. Every thread must see exactly the results and the register writes a
// single-threaded run gives. Links tests/HostThreads.cpp (real threads); also run under -fsanitize=thread (see the status file).
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvVbiosBar0.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosShadow.hpp"

using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvvbiostest::FakeBar0;
using nvvbiostest::VbiosBuilder;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kChipset = 0xe4;
constexpr uint32_t kBit = 0x100, kInit = 0x180, kScriptTable = 0x200, kDcb = 0x400, kScript = 0x1000;

// One PC-AT image of 16 KiB with a BIT ('I' init table), a DCB 4.0 with two outputs, and one boot script.
VbiosBuilder build_image() {
  VbiosBuilder b(0x4000);
  b.image(0, 0x20, 0x00, true);
  b.u16(0x36, kDcb);
  b.bit(kBit, {{'I', 1, 0x10, kInit}});
  b.u16(kInit + 0x00, kScriptTable);
  b.u16(kScriptTable, kScript);
  // DCB 4.0: header 0x17 bytes, two 8-byte entries.
  b.u8(kDcb + 0, 0x40);
  b.u8(kDcb + 1, 0x17);
  b.u8(kDcb + 2, 2);
  b.u8(kDcb + 3, 8);
  b.u32(kDcb + 6, 0x4edcbdcb);
  b.u32(kDcb + 0x17, 0x01000300);   // CRT, I2C 0, heads 3, OR 1
  b.u32(kDcb + 0x1b, 0x00000000);
  b.u32(kDcb + 0x1f, 0x02011312);   // TMDS, I2C 1, heads 3, connector 1, OR 2
  b.u32(kDcb + 0x23, 0x00000010);   // link A
  // The script: ZM_REG, NV_REG, ZM_REG_SEQUENCE, DONE.
  uint32_t at = kScript;
  b.u8(at++, 0x7a); b.u32(at, 0x003000); at += 4; b.u32(at, 0xdeadbeef); at += 4;
  b.u8(at++, 0x6e); b.u32(at, 0x003004); at += 4; b.u32(at, 0xffff0000); at += 4; b.u32(at, 0x00001234); at += 4;
  b.u8(at++, 0x58); b.u32(at, 0x003010); at += 4; b.u8(at++, 2); b.u32(at, 7); at += 4; b.u32(at, 8); at += 4;
  b.u8(at++, 0x71);
  b.fix_checksum(0, 0x20 * 512, 0x3fff);
  return b;
}

struct Outcome {
  uint32_t images = 0, image0 = 0, bit_offset = 0, tokens = 0, dcb_outputs = 0, score = 0, score_bytes = 0;
  uint16_t first_hasht = 0, second_hashm = 0;
  bool checksum = false;
  NvVbiosScriptStatus script = NvVbiosScriptStatus::TooLong;
  uint32_t opcodes = 0;
  std::vector<RegisterModel::Write> writes;
};

bool same(const Outcome& a, const Outcome& b) {
  if (a.writes.size() != b.writes.size()) return false;
  for (size_t i = 0; i < a.writes.size(); ++i)
    if (a.writes[i].offset != b.writes[i].offset || a.writes[i].value != b.writes[i].value) return false;
  return a.images == b.images && a.image0 == b.image0 && a.bit_offset == b.bit_offset && a.tokens == b.tokens &&
         a.dcb_outputs == b.dcb_outputs && a.score == b.score && a.score_bytes == b.score_bytes && a.first_hasht == b.first_hasht &&
         a.second_hashm == b.second_hashm && a.checksum == b.checksum && a.script == b.script && a.opcodes == b.opcodes;
}

// Everything one user of the unit does with the shared image; all state but the image is its own.
Outcome use_unit(ConstByteView image, std::vector<uint8_t>& shadow_buffer) {
  Outcome o;
  NvVbiosRom rom;
  CHECK(rom.open(image) == NvVbiosRomStatus::Ok);
  o.images = rom.image_count();
  o.image0 = static_cast<uint32_t>(rom.image0_size());
  o.checksum = rom.image_checksum_ok(0);

  NvVbiosBit bit;
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok);
  o.bit_offset = bit.offset();
  o.tokens = bit.token_count();

  NvVbiosDcb dcb;
  CHECK(dcb.open(rom, kChipset, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
  o.dcb_outputs = dcb.output_count();
  if (dcb.output_count() == 2) {
    o.first_hasht = dcb.output(0)->hasht();
    o.second_hashm = dcb.output(1)->hashm(dcb.header().version);
  }

  NvVbiosViewSource source(NvVbiosShadowKind::Platform, image);
  const NvVbiosShadowScore score = score_source(source, ByteView(shadow_buffer.data(), shadow_buffer.size()));
  o.score = score.score;
  o.score_bytes = score.bytes;

  FakeBar0 bar0;
  FakeDriverTime time;
  bar0.poke(0x003004, 0xabcdef01);
  NvVbiosVga vga{bar0, kChipset};
  NvVbiosInitTable init;
  init.source = NvVbiosInitTable::Source::BitI;
  init.length = 0x10;
  init.script_table = {true, kScriptTable};
  NvVbiosScriptEnvironment env;
  env.rom = &rom;
  env.bar0 = &bar0;
  env.time = &time;
  env.vga = &vga;
  env.chipset = kChipset;
  env.bios_major = 0x80;
  env.init = &init;
  NvVbiosScriptInterpreter interpreter(env);
  const NvVbiosScriptResult r = interpreter.run_boot_scripts();
  o.script = r.status;
  o.opcodes = r.opcodes;
  o.writes = bar0.writes();
  return o;
}

}  // namespace

int main() {
  const VbiosBuilder builder = build_image();
  const ConstByteView image = builder.view();

  // The single-threaded reference, checked against the document's values.
  std::vector<uint8_t> buffer(0x10000);
  const Outcome reference = use_unit(image, buffer);
  CHECK(reference.images == 1 && reference.image0 == 0x4000 && reference.checksum);
  CHECK(reference.bit_offset == kBit && reference.tokens == 1);
  CHECK(reference.dcb_outputs == 2);
  CHECK(reference.first_hasht == kDcbOutputAnalog);                               // location 0: no extdev; type 0
  CHECK(reference.second_hashm == static_cast<uint16_t>(3u << 8 | 1u << 6 | 2u));   // heads 3, link A, OR 2
  CHECK(reference.score == 4 && reference.score_bytes == 0x4000);                   // one PC-AT image with a good checksum: 1 + 3
  CHECK(reference.script == NvVbiosScriptStatus::Ok);
  CHECK(reference.opcodes == 4);
  const std::vector<RegisterModel::Write> wanted = {
      {0x003000, 0xdeadbeef}, {0x003004, 0xabcd1234}, {0x003010, 7}, {0x003014, 8}};
  CHECK(reference.writes.size() == wanted.size());
  for (size_t i = 0; i < wanted.size() && i < reference.writes.size(); ++i)
    CHECK(reference.writes[i].offset == wanted[i].offset && reference.writes[i].value == wanted[i].value);

  constexpr int kThreads = 6;
  constexpr int kRounds = 200;
  std::atomic<int> mismatches{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      std::vector<uint8_t> own(0x10000);
      for (int i = 0; i < kRounds; ++i) {
        if (!same(use_unit(image, own), reference)) ++mismatches;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(mismatches.load() == 0);

  if (g_failed) {
    printf("NvVbiosThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvVbiosThreadsTest: all passed\n");
  return 0;
}
