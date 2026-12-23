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

// The VBIOS DEVINIT and PRE_OS runs on the GM200 PMU (Falcon.md 7.8, VideoBios.md "devinit on the PMU") against the falcon model of
// tests/FakeNvFalcon.hpp, with a ROM image built here from the document's layouts. The "DEVINIT firmware" of the model checks what the
// real one relies on (the code and its tags, the BIT 'I' images at the addresses its argument block names, MAILBOX0 = 0x5000 and DMACTL 0
// at the start) and sets MAILBOX0 bit 13. The ROM parsers get every truncated prefix and every single-bit flip of a valid ROM.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconDevinit.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvGpu;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

struct Rom {
  std::vector<uint8_t> bytes;
  void put8(size_t at, uint8_t v) {
    if (bytes.size() < at + 1) bytes.resize(at + 1, 0);
    bytes[at] = v;
  }
  void put16(size_t at, uint16_t v) {
    put8(at, static_cast<uint8_t>(v));
    put8(at + 1, static_cast<uint8_t>(v >> 8));
  }
  void put32(size_t at, uint32_t v) {
    put16(at, static_cast<uint16_t>(v));
    put16(at + 2, static_cast<uint16_t>(v >> 16));
  }
  void fill(size_t at, size_t n, uint8_t seed) {
    for (size_t i = 0; i < n; ++i) put8(at + i, static_cast<uint8_t>(seed + i * 7));
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

bool no_violations(const FakeNvFalcon& falcon) {
  const auto list = falcon.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

// The ROM: the falcon application table at 0x100 (header 4 bytes, entries of 6 bytes: PRE_OS -> 0x600, DEVINIT -> 0x200, an FWSEC entry);
// the DEVINIT descriptor at 0x200: init 0x0140, args 0x0800, IMEM base 0x100, boot 0..0x100 (256 bytes), code 0x180 bytes, data at program +
// 0x200, DMEM 0x400, 0x40 bytes; BIT 'I' images at 0xa00 (opcode tables, 0x22 bytes) and 0xb00 (boot scripts, 0x13 bytes). PRE_OS at 0x600:
// init 0x0, IMEM 0, boot 0x100, code 0x100, data at program + 0x200, DMEM 0x100, 0x10 bytes.
Rom make_rom() {
  Rom r;
  r.bytes.assign(0xc00, 0);
  r.put8(0x100, 2);
  r.put8(0x101, 4);
  r.put8(0x102, 6);
  r.put8(0x103, 3);
  r.put8(0x104, kPmuApplicationPreOs);
  r.put32(0x106, 0x600 + 0x40000);   // biased addresses (the test passes 0x40000 as the bias)
  r.put8(0x10a, 0x85);
  r.put32(0x10c, 0x900 + 0x40000);
  r.put8(0x110, kPmuApplicationDevinit);
  r.put32(0x112, 0x200 + 0x40000);
  // DEVINIT.
  r.put32(0x208, 0x0140);
  r.put32(0x20c, 0x0800);
  r.put32(0x210, 0x0100);
  r.put32(0x218, 0x0000);
  r.put32(0x21c, 0x0100);
  r.put32(0x220, 0x0180);
  r.put32(0x224, 0x0280);
  r.put32(0x228, 0x0400);
  r.put32(0x22c, 0x0040);
  r.fill(0x230, 0x100, 0x11);   // boot
  r.fill(0x330, 0x180, 0x22);   // code
  r.fill(0x4b0, 0x40, 0x33);    // data
  // PRE_OS.
  r.put32(0x608, 0x0000);
  r.put32(0x60c, 0x0080);
  r.put32(0x610, 0x0000);
  r.put32(0x618, 0x0000);
  r.put32(0x61c, 0x0100);
  r.put32(0x620, 0x0100);
  r.put32(0x624, 0x0200);
  r.put32(0x628, 0x0100);
  r.put32(0x62c, 0x0010);
  r.fill(0x630, 0x100, 0x44);
  r.fill(0x730, 0x100, 0x55);
  r.fill(0x830, 0x10, 0x66);
  // BIT 'I' images.
  r.fill(0xa00, 0x22, 0x77);
  r.fill(0xb00, 0x13, 0x88);
  return r;
}

// BIT 'I' version 1, 0x1c bytes: opcode tables at 0xa00 / 0x22, boot scripts at 0xb00 / 0x13.
std::vector<uint8_t> make_bit_i() {
  std::vector<uint8_t> b(0x1c, 0);
  b[0x14] = 0x00;
  b[0x15] = 0x0a;
  b[0x16] = 0x22;
  b[0x18] = 0x00;
  b[0x19] = 0x0b;
  b[0x1a] = 0x13;
  return b;
}

std::vector<uint8_t> slice(const Rom& r, size_t at, size_t n) { return std::vector<uint8_t>(r.bytes.begin() + at, r.bytes.begin() + at + n); }

struct Rig {
  FakeNvGpu gpu{0x12000000};
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<NvFalcon> pmu;
  Rig() {
    NvFalconChip chip;
    (void)nv_falcon_chip(0x120, &chip);
    (void)nv_falcon_config(chip, NvFalconEngine::Pmu, {}, &config);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.pmc_mask = config.pmc_enable;
    o.imem_bytes = 0x4000;
    o.dmem_bytes = 0x2000;
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    pmu = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
  }
};

// --- ROM parsing

void test_parse() {
  const Rom rom = make_rom();
  uint32_t descriptor = 0;
  CHECK(nv_falcon_find_pmu_application(rom.view(), 0x100, 0x40000, kPmuApplicationDevinit, &descriptor) == NvFalconStatus::Ok && descriptor == 0x200);
  CHECK(nv_falcon_find_pmu_application(rom.view(), 0x100, 0x40000, kPmuApplicationPreOs, &descriptor) == NvFalconStatus::Ok && descriptor == 0x600);
  CHECK(nv_falcon_find_pmu_application(rom.view(), 0x100, 0x40000, 0x45, &descriptor) == NvFalconStatus::NoFirmware);
  CHECK(nv_falcon_find_pmu_application(rom.view(), 0x100, 0, kPmuApplicationDevinit, &descriptor) == NvFalconStatus::BadImage);   // outside
  CHECK(nv_falcon_find_pmu_application(rom.view(), 0x100, 0x50000, kPmuApplicationDevinit, &descriptor) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_find_pmu_application(rom.view(), 0xbfe, 0, kPmuApplicationDevinit, &descriptor) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_find_pmu_application(rom.view(), 0x100, 0, kPmuApplicationDevinit, nullptr) == NvFalconStatus::BadArgument);
  {
    Rom short_entries = rom;
    short_entries.put8(0x102, 5);   // an entry cannot hold {type, target, u32}
    CHECK(nv_falcon_find_pmu_application(short_entries.view(), 0x100, 0x40000, kPmuApplicationDevinit, &descriptor) == NvFalconStatus::BadImage);
  }

  NvFalconPmuApplication app;
  CHECK(nv_falcon_parse_pmu_application(rom.view(), 0x200, &app) == NvFalconStatus::Ok);
  CHECK(app.init_address == 0x140 && app.args_address == 0x800 && app.boot_imem_address == 0x100 && app.code_imem_address == 0x200);
  CHECK(app.boot_code.size() == 0x100 && app.boot_code.data() == rom.bytes.data() + 0x230);
  CHECK(app.code.size() == 0x180 && app.code.data() == rom.bytes.data() + 0x330);
  CHECK(app.data_dmem_address == 0x400 && app.data.size() == 0x40 && app.data.data() == rom.bytes.data() + 0x4b0);
  {
    Rom bad = rom;
    bad.put32(0x21c, 0);   // boot end before boot start... (start 0, end 0: empty boot is fine)
    bad.put32(0x218, 4);
    CHECK(nv_falcon_parse_pmu_application(bad.view(), 0x200, &app) == NvFalconStatus::BadImage);
    bad = rom;
    bad.put32(0x22c, 0x1000);   // data past the ROM
    CHECK(nv_falcon_parse_pmu_application(bad.view(), 0x200, &app) == NvFalconStatus::BadImage);
    bad = rom;
    bad.put32(0x210, 0xffffff80);   // IMEM base + boot start + boot size wraps
    bad.put32(0x218, 0x80);
    bad.put32(0x21c, 0x180);
    CHECK(nv_falcon_parse_pmu_application(bad.view(), 0x200, &app) == NvFalconStatus::BadImage);
  }
  CHECK(nv_falcon_parse_pmu_application(rom.view(), 0xbf0, &app) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_parse_pmu_application(rom.view(), 0x200, nullptr) == NvFalconStatus::BadArgument);

  const std::vector<uint8_t> bit_i = make_bit_i();
  NvFalconDevinitTables tables;
  CHECK(nv_falcon_devinit_tables(rom.view(), 1, ConstByteView(bit_i.data(), bit_i.size()), &tables) == NvFalconStatus::Ok);
  CHECK(tables.opcode_tables.data() == rom.bytes.data() + 0xa00 && tables.opcode_tables.size() == 0x22);
  CHECK(tables.boot_scripts.data() == rom.bytes.data() + 0xb00 && tables.boot_scripts.size() == 0x13);
  CHECK(nv_falcon_devinit_tables(rom.view(), 2, ConstByteView(bit_i.data(), bit_i.size()), &tables) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_devinit_tables(rom.view(), 1, ConstByteView(bit_i.data(), 0x1b), &tables) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_devinit_tables(ConstByteView(rom.bytes.data(), 0xb10), 1, ConstByteView(bit_i.data(), bit_i.size()), &tables) ==
        NvFalconStatus::BadImage);
  CHECK(nv_falcon_devinit_tables(rom.view(), 1, ConstByteView(bit_i.data(), bit_i.size()), nullptr) == NvFalconStatus::BadArgument);

  // Every truncated ROM and every single-bit flip: never outside the view, and whatever is found lies inside it.
  for (size_t n = 0; n <= rom.bytes.size(); n += 1) {
    const ConstByteView part(rom.bytes.data(), n);
    uint32_t d = 0;
    if (nv_falcon_find_pmu_application(part, 0x100, 0x40000, kPmuApplicationDevinit, &d) == NvFalconStatus::Ok) CHECK(d < n);
    NvFalconPmuApplication a;
    if (nv_falcon_parse_pmu_application(part, 0x200, &a) == NvFalconStatus::Ok) {
      CHECK(a.data.data() + a.data.size() <= rom.bytes.data() + n && a.code.data() + a.code.size() <= rom.bytes.data() + n);
    }
    NvFalconDevinitTables t;
    if (nv_falcon_devinit_tables(part, 1, ConstByteView(bit_i.data(), bit_i.size()), &t) == NvFalconStatus::Ok) {
      CHECK(t.boot_scripts.data() + t.boot_scripts.size() <= rom.bytes.data() + n);
    }
  }
  for (size_t bit = 0; bit < 0x100 * 8; ++bit) {   // the table and the descriptor area
    Rom flipped = rom;
    flipped.bytes[0x100 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    uint32_t d = 0;
    if (nv_falcon_find_pmu_application(flipped.view(), 0x100, 0x40000, kPmuApplicationDevinit, &d) == NvFalconStatus::Ok) {
      CHECK(d < flipped.bytes.size());
      NvFalconPmuApplication a;
      (void)nv_falcon_parse_pmu_application(flipped.view(), d, &a);
    }
    Rom flipped2 = rom;
    flipped2.bytes[0x200 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    NvFalconPmuApplication a;
    if (nv_falcon_parse_pmu_application(flipped2.view(), 0x200, &a) == NvFalconStatus::Ok) {
      CHECK(a.boot_code.data() >= flipped2.bytes.data() && a.data.data() + a.data.size() <= flipped2.bytes.data() + flipped2.bytes.size());
    }
  }
  for (size_t bit = 0; bit < bit_i.size() * 8; ++bit) {
    std::vector<uint8_t> b = bit_i;
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    NvFalconDevinitTables t;
    if (nv_falcon_devinit_tables(rom.view(), 1, ConstByteView(b.data(), b.size()), &t) == NvFalconStatus::Ok) {
      CHECK(t.opcode_tables.data() + t.opcode_tables.size() <= rom.bytes.data() + rom.bytes.size());
    }
  }
}

// --- 7.8 on the PMU model

void test_devinit_run() {
  const Rom rom = make_rom();
  const std::vector<uint8_t> bit_i = make_bit_i();
  NvFalconPmuApplication devinit;
  NvFalconDevinitTables tables;
  CHECK(nv_falcon_parse_pmu_application(rom.view(), 0x200, &devinit) == NvFalconStatus::Ok);
  CHECK(nv_falcon_devinit_tables(rom.view(), 1, ConstByteView(bit_i.data(), bit_i.size()), &tables) == NvFalconStatus::Ok);

  Rig rig;
  // The application's data holds its argument block: args (0x800) + 0x08 -> T = 0x900; T + 0x08 -> 0x1000 (opcode tables), T + 0x10 ->
  // 0x1100 (boot scripts). The data upload puts the first word at 0x400; the pointers are written into the model before the start by the
  // data image itself, so they are placed at 0x800 / 0x900 through a second data image the DEVINIT descriptor carries.
  Rom with_args = rom;
  // Move the data to DMEM 0x800 (0x40 bytes: args at 0x800) and put the table T inside it at 0x820.
  with_args.put32(0x228, 0x0800);
  with_args.put32(0x20c, 0x0800);
  with_args.put32(0x4b0 + 0x08, 0x0820);         // args + 0x08 = T
  with_args.put32(0x4b0 + 0x20 + 0x08, 0x1000);   // T + 0x08
  with_args.put32(0x4b0 + 0x20 + 0x10, 0x1100);   // T + 0x10
  CHECK(nv_falcon_parse_pmu_application(with_args.view(), 0x200, &devinit) == NvFalconStatus::Ok);

  bool checked = false;
  rig.model->on_start = [&](FakeNvFalcon& f) {
    bool ok = f.boot_vector_at_start() == 0x140 && f.mailbox0_at_start() == kDevinitStart;
    ok &= (rig.gpu.bar.peek(rig.config.base + 0x10c) & 1) == 0;   // DMACTL = 0
    ok &= f.imem(0x100, 0x100) == slice(with_args, 0x230, 0x100) && f.imem_tag(1) == 1 && !f.imem_secure(1);
    ok &= f.imem(0x200, 0x180) == slice(with_args, 0x330, 0x180) && f.imem_tag(2) == 2 && f.imem_secure(2) && f.imem_tag(3) == 3 && f.imem_secure(3);
    ok &= f.imem(0x380, 0x80) == std::vector<uint8_t>(0x80, 0);   // the last code block padded with zeros
    ok &= f.dmem(0x1000, 0x22) == slice(with_args, 0xa00, 0x22) && f.dmem(0x1100, 0x13) == slice(with_args, 0xb00, 0x13);
    ok &= f.dmem(0x808, 4) == std::vector<uint8_t>{0x20, 0x08, 0, 0};
    checked = ok;
    if (ok) rig.gpu.bar.poke(rig.config.base + 0x040, kDevinitStart | kDevinitDone);
  };
  CHECK(nv_falcon_run_devinit(*rig.pmu, devinit, tables) == NvFalconStatus::Ok && checked);
  CHECK(rig.model->resets() == 1 && rig.model->starts() == 1 && !rig.model->started_through_alias());
  CHECK(no_violations(*rig.model));

  // DEVINIT never finishes: Timeout after 2 s.
  rig.model->on_start = nullptr;
  const uint64_t before = rig.gpu.time.now_us();
  CHECK(nv_falcon_run_devinit(*rig.pmu, devinit, tables) == NvFalconStatus::Timeout);
  CHECK(rig.gpu.time.now_us() - before >= kDevinitTimeoutUs);

  // A table pointer the firmware's data gets wrong: unaligned, or an image that does not fit in DMEM.
  Rom bad = with_args;
  bad.put32(0x4b0 + 0x08, 0x0822);
  NvFalconPmuApplication broken;
  CHECK(nv_falcon_parse_pmu_application(bad.view(), 0x200, &broken) == NvFalconStatus::Ok);
  CHECK(nv_falcon_run_devinit(*rig.pmu, broken, tables) == NvFalconStatus::BadImage);
  bad = with_args;
  bad.put32(0x4b0 + 0x20 + 0x10, 0x1ff0);   // 0x13 bytes at 0x1ff0 pass the end of the 8 KiB DMEM
  CHECK(nv_falcon_parse_pmu_application(bad.view(), 0x200, &broken) == NvFalconStatus::Ok);
  CHECK(nv_falcon_run_devinit(*rig.pmu, broken, tables) == NvFalconStatus::OutOfRange);
  bad = with_args;
  bad.put32(0x4b0 + 0x08, 0xfffffffc);   // T + 0x10 wraps
  CHECK(nv_falcon_parse_pmu_application(bad.view(), 0x200, &broken) == NvFalconStatus::Ok);
  CHECK(nv_falcon_run_devinit(*rig.pmu, broken, tables) == NvFalconStatus::BadImage);

  // Code that cannot be tagged (the boot part not a whole number of blocks), code that does not fit.
  NvFalconPmuApplication odd = devinit;
  odd.code_imem_address = 0x1c0;
  CHECK(nv_falcon_run_devinit(*rig.pmu, odd, tables) == NvFalconStatus::BadImage);
  odd = devinit;
  odd.code_imem_address = 0x3f00;
  CHECK(nv_falcon_run_devinit(*rig.pmu, odd, tables) == NvFalconStatus::OutOfRange);

  // A falcon that is not the PMU; a dead GPU.
  {
    FakeNvGpu gpu(0x13200000);
    NvFalconChip chip;
    (void)nv_falcon_chip(0x132, &chip);
    NvFalconEngineSpec spec;
    spec.ptop_base = 0x087000;
    NvFalconConfig sec2;
    (void)nv_falcon_config(chip, NvFalconEngine::Sec2, spec, &sec2);
    NvFalcon falcon(gpu.bar, gpu.time, sec2);
    CHECK(nv_falcon_run_devinit(falcon, devinit, tables) == NvFalconStatus::BadArgument);
  }
  rig.gpu.bar.set_dead(true);
  CHECK(nv_falcon_run_devinit(*rig.pmu, devinit, tables) != NvFalconStatus::Ok);
}

void test_pre_os() {
  const Rom rom = make_rom();
  NvFalconPmuApplication pre_os;
  CHECK(nv_falcon_parse_pmu_application(rom.view(), 0x600, &pre_os) == NvFalconStatus::Ok);
  CHECK(pre_os.boot_imem_address == 0 && pre_os.code_imem_address == 0x100 && pre_os.data_dmem_address == 0x100 && pre_os.data.size() == 0x10);
  Rig rig;
  bool started = false;
  rig.model->on_start = [&](FakeNvFalcon& f) {
    started = f.boot_vector_at_start() == 0 && f.imem(0, 0x100) == slice(rom, 0x630, 0x100) && !f.imem_secure(0) && f.imem_secure(1) &&
              f.dmem(0x100, 0x10) == slice(rom, 0x830, 0x10);
    // PRE_OS keeps running: it never halts and never reports.
  };
  CHECK(nv_falcon_start_pre_os(*rig.pmu, pre_os) == NvFalconStatus::Ok && started);
  CHECK(rig.model->starts() == 1 && (rig.gpu.bar.peek(rig.config.base + 0x10c) & 1) == 0);
  // The PMC write sequence: one reset (disable, enable) before the load.
  CHECK(rig.model->resets() == 1 && no_violations(*rig.model));
}

}  // namespace

int main() {
  test_parse();
  test_devinit_run();
  test_pre_os();
  if (g_failed) {
    printf("NvFalconDevinitTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvFalconDevinitTest: all passed\n");
  return 0;
}
