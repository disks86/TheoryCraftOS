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

// The ATOM table calls of the Radeon display path (RadeonKmsCore/AmdRadeonAtomCall, AmdRadeonAtomI2c) against
// docs/Hardware/AMD/RadeonKmsCore.md 12.5 and 12.11 and AtomBios.md 12.7: the parameter block (little-endian fields, refusals of a
// field outside the structure or a value too wide for it), the runner over the real interpreter (hardware::AtomBios running made-up
// tables from tests/AtomBiosImage.hpp: the bytes reach the table as dwords, what the table writes comes back, the scratch is copied
// out, a missing table, a failing table, a scratch read outside the scratch, four threads sharing one interpreter), the generated
// table indexes and structure offsets, and ProcessI2cChannelTransaction (write chunks of 3 with the first byte in ucRegIndex, read
// chunks of 255 from the scratch, the bus probe, a failure status, a failed run, four threads on one bus).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "AtomBiosImage.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomI2c.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};

// The card as the interpreter sees it: registers that remember writes, a clock.
struct Host final : IAtomHost {
  std::mutex m;
  std::map<uint32_t, uint32_t> regs;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  uint64_t us = 0;
  uint32_t read_register(uint32_t reg) override { std::lock_guard<std::mutex> g(m); return regs.count(reg) ? regs[reg] : 0; }
  void write_register(uint32_t reg, uint32_t value) override {
    std::lock_guard<std::mutex> g(m);
    regs[reg] = value;
    writes.push_back({reg, value});
  }
  uint32_t read_mc(uint32_t) override { return 0; }
  void write_mc(uint32_t, uint32_t) override {}
  uint32_t read_pll(uint32_t) override { return 0; }
  void write_pll(uint32_t, uint32_t) override {}
  void delay_us(uint32_t) override {}
  void delay_ms(uint32_t) override {}
  uint64_t now_us() override { return ++us; }
};

using namespace atomimage;

struct Bios {
  TestAllocator alloc;
  Host host;
  std::vector<uint8_t> image;
  std::unique_ptr<AtomBios> bios;
  std::unique_ptr<AmdRadeonAtomRunner> runner;
  explicit Bios(const Image& img) : image(img.build()) {
    bios.reset(new AtomBios(host, ConstByteView(image.data(), image.size()), alloc));
    runner.reset(new AmdRadeonAtomRunner(*bios));
  }
};

void args_block() {
  AtomArgs a(8);
  a.put8(0, 0x12);
  a.put16(1, 0x3456);
  a.put32(4, 0x89abcdef);
  CHECK(!a.bad() && a.get8(0) == 0x12 && a.get16(1) == 0x3456 && a.get32(4) == 0x89abcdef && a.size() == 8);
  CHECK(a.view()[1] == 0x56 && a.view()[2] == 0x34 && a.view()[4] == 0xef && a.view()[7] == 0x89);
  a.put_bits(0, 4, 0x70, 3);
  CHECK(!a.bad() && a.get8(0) == 0x32);
  // Outside the structure, a value wider than the field, bits outside the mask: the block is refused from then on.
  AtomArgs b(8);
  b.put32(5, 1);
  CHECK(b.bad());
  AtomArgs c(8);
  c.put8(0, 0x100);
  CHECK(c.bad());
  AtomArgs d(8);
  d.put16(6, 0x10000);
  CHECK(d.bad());
  AtomArgs e(8);
  e.put_bits(0, 1, 0x6, 4);
  CHECK(e.bad());
  AtomArgs f(AtomArgs::kMaxBytes + 1);
  CHECK(f.bad());
  AtomArgs g(4);
  CHECK(g.get32(2) == 0);   // a read outside gives 0
  FakeAmdRadeonAtom fake;
  fake.table(5, 1, 1);
  CHECK(fake.run(5, b) == AtomCall::BadArgument && fake.runs.empty());
}

void generated_tables() {
  // Command table indexes (AtomBios.md: SetPixelClock 12, AdjustDisplayPll 17, ProcessI2cChannelTransaction 54, the AUX table 78) and
  // the aliases of atombios.h.
  CHECK(atom::cmd::kSetPixelClock == 12 && atom::cmd::kAdjustDisplayPll == 17 && atom::cmd::kProcessI2cChannelTransaction == 54);
  CHECK(atom::cmd::kProcessAuxChannelTransaction == 78 && atom::cmd::kEnableScaler == 33 && atom::cmd::kBlankCRTC == 34);
  CHECK(atom::cmd::kEnableCRTC == 35 && atom::cmd::kSetCRTCOverScan == 40 && atom::cmd::kSelectCRTCSource == 42);
  CHECK(atom::cmd::kUpdateCRTCDoubleBufferRegisters == 44 && atom::cmd::kSetCRTCUsingDTDTiming == 49 && atom::cmd::kEnableDispPowerGating == 13);
  CHECK(atom::cmd::kUNIPHYTransmitterControl == 76 && atom::cmd::kLVTMATransmitterControl == 77 && atom::cmd::kDIGxEncoderControl == 4);
  CHECK(atom::cmd::kTMDS1EncoderControl == atom::cmd::kTMDSAEncoderControl && atom::cmd::kEnableSpreadSpectrumOnPPLL == 65);
  // Structure layouts.
  CHECK(atom::ps::PixelClockParametersV5::kSize == 16 && atom::ps::PixelClockParametersV5::kUlFbDivDecFrac == 12);
  CHECK(atom::ps::SetCrtcUsingDtdTimingParameters::kSize == 24 && atom::ps::SetCrtcUsingDtdTimingParameters::kUcCRTC == 0x14);
  CHECK(atom::ps::ProcessI2cChannelTransactionParameters::kUcStatus == 1 && atom::ps::ProcessI2cChannelTransactionParameters::kUcLineNumber == 7);
  CHECK(atom::ps::AtomDigTransmitterConfigV2::kUcTransmitterSelShift == 6 && atom::ps::AtomDigTransmitterConfigV2::kUcTransmitterSelMask == 0xc0);
  CHECK(atom::def::kHwAssistedI2cStatusSuccess == 1 && atom::def::kAtomS6CriticalState == 0x100 && atom::def::kAtomEncoderModeHdmi == 3);
}

void real_interpreter() {
  Image img;
  // Table 12: register 0x100 = PS[0], register 0x101 = PS[3], PS[1] = 0x11223344, scratch dword 2 = 0xa1b2c3d4.
  Table t{12, 0, 16, {}, 1, 5};
  t.code.move(REG, 0x100, PS, 0).move(REG, 0x101, PS, 3).move(PS, 1, IMM, 0x11223344).move(FB, 2, IMM, 0xa1b2c3d4).eot();
  img.tables.push_back(t);
  // Table 20 calls itself until the depth limit stops it.
  Table loop{20, 0, 0, {}, 1, 1};
  loop.code.u8(CALLTABLE).u8(20).eot();
  img.tables.push_back(loop);
  Bios b(img);
  CHECK(b.bios->valid());
  uint8_t frev = 0, crev = 0;
  CHECK(b.runner->table_revision(12, &frev, &crev) && frev == 1 && crev == 5);
  CHECK(!b.runner->table_revision(13, &frev, &crev));
  AtomArgs a(16);
  a.put8(0, 0x01);
  a.put16(1, 0x0302);
  a.put8(3, 0x04);
  a.put32(12, 0xcafef00d);
  uint8_t out[4] = {};
  CHECK(b.runner->run(12, a, 8, ByteView(out, 4)) == AtomCall::Ok);
  CHECK(b.host.regs[0x100] == 0x04030201 && b.host.regs[0x101] == 0xcafef00d);
  CHECK(a.get32(4) == 0x11223344);
  CHECK(out[0] == 0xd4 && out[1] == 0xc3 && out[2] == 0xb2 && out[3] == 0xa1);
  // Missing table, failing table, a scratch read outside the scratch, a bad block: nothing runs for the refusals.
  AtomArgs none(4);
  CHECK(b.runner->run(13, none) == AtomCall::NoTable);
  CHECK(b.runner->run(20, none) == AtomCall::Failed && b.runner->failures() == 1);
  const size_t writes = b.host.writes.size();
  uint8_t big[8];
  CHECK(b.runner->run(12, a, b.bios->scratch_bytes() - 4, ByteView(big, 8)) == AtomCall::BadArgument);
  AtomArgs bad(4);
  bad.put8(4, 1);
  CHECK(b.runner->run(12, bad) == AtomCall::BadArgument && b.host.writes.size() == writes);
  CHECK(atom_call_name(AtomCall::NoTable)[0] != '?' && atom_call_name(static_cast<AtomCall>(99))[0] == '?');
  AtomRevision rev;
  CHECK(atom_revision(*b.runner, 12, &rev) == AtomCall::Ok && rev.crev == 5 && atom_revision(*b.runner, 99, &rev) == AtomCall::NoTable);
}

void interpreter_threads() {
  // Thread i runs table 30 + i, which copies PS[0] to register 0x200 + i, to PS[2] and to scratch dword i; the thread checks both
  // copies it gets back: runs of four threads must never mix their parameter spaces or their scratch reads.
  Image img;
  for (uint32_t i = 0; i < 4; ++i) {
    Table t{30 + i, 0, 16, {}, 1, 1};
    t.code.move(REG, 0x200 + i, PS, 0).move(PS, 2, PS, 0).move(FB, i, PS, 0).eot();
    img.tables.push_back(t);
  }
  Bios b(img);
  std::vector<std::thread> threads;
  int bad = 0;
  std::mutex m;
  for (uint32_t i = 0; i < 4; ++i) {
    threads.emplace_back([&, i] {
      for (uint32_t n = 0; n < 300; ++n) {
        AtomArgs a(16);
        const uint32_t v = (i << 24) | n;
        a.put32(0, v);
        uint8_t out[4];
        const AtomCall r = b.runner->run(30 + i, a, i * 4, ByteView(out, 4));
        const uint32_t back = out[0] | (out[1] << 8) | (out[2] << 16) | (uint32_t{out[3]} << 24);
        if (r != AtomCall::Ok || a.get32(8) != v || back != v) {
          std::lock_guard<std::mutex> g(m);
          ++bad;
        }
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(bad == 0);
  CHECK(b.host.regs[0x200] == 299 && b.host.regs[0x203] == ((3u << 24) | 299));
}

// ProcessI2cChannelTransaction as a made-up table: it records the two parameter dwords in registers 0x10 and 0x11 (appending to the
// host's write log), answers status 1 (or `status`) in byte 1 of PS[0], and leaves (0x40 + i) & 0xff in scratch byte i for reads.
Image i2c_image(uint32_t status) {
  Image img;
  Table t{54, 0, 8, {}, 1, 1};
  t.code.move(REG, 0x10, PS, 0).move(REG, 0x11, PS, 1).move(PS, 0, IMM, status << 8);
  for (uint32_t w = 0; w < 64; ++w) {
    uint32_t word = 0;
    for (uint32_t b = 0; b < 4; ++b) word |= ((0x40 + w * 4 + b) & 0xff) << (8 * b);
    t.code.move(FB, w, IMM, word);
  }
  t.code.eot();
  img.tables.push_back(t);
  return img;
}

// The (PS[0], PS[1]) pairs of the runs, in order.
std::vector<std::pair<uint32_t, uint32_t>> i2c_runs(Host& host) {
  std::vector<std::pair<uint32_t, uint32_t>> v;
  for (size_t i = 0; i + 1 < host.writes.size(); ++i)
    if (host.writes[i].first == 0x10 && host.writes[i + 1].first == 0x11) v.push_back({host.writes[i].second, host.writes[i + 1].second});
  return v;
}

void atom_i2c() {
  Bios b(i2c_image(1));
  AmdRadeonAtomI2c bus(*b.runner, 0x93);
  // A 5-byte write to 0x50: chunks of 3 (first byte in ucRegIndex, two in lpI2CDataOut, ucTransBytes 2) and 2 (ucTransBytes 1).
  uint8_t w[5] = {0x10, 0x20, 0x30, 0x40, 0x50};
  II2cBus::Message m{0x50, false, ByteView(w, 5)};
  CHECK(bus.transfer(ArrayView<II2cBus::Message>(&m, 1)));
  auto runs = i2c_runs(b.host);
  CHECK(runs.size() == 2);
  // PS[0] = speed 50 | ucRegIndex << 8 | lpI2CDataOut << 16; PS[1] = flag 1 | trans << 8 | (0x50 << 1) << 16 | line << 24.
  CHECK(runs[0].first == (50u | 0x10u << 8 | 0x3020u << 16) && runs[0].second == (1u | 2u << 8 | 0xa0u << 16 | 0x93u << 24));
  CHECK(runs[1].first == (50u | 0x40u << 8 | 0x50u << 16) && runs[1].second == (1u | 1u << 8 | 0xa0u << 16 | 0x93u << 24));
  // The EDID read: the offset write (1 byte, ucTransBytes 0), then a 300-byte read in chunks of 255 and 45, each from scratch byte 0.
  b.host.writes.clear();
  uint8_t offset = 0;
  uint8_t edid[300] = {};
  II2cBus::Message pair[2] = {{0x50, false, ByteView(&offset, 1)}, {0x50, true, ByteView(edid, 300)}};
  CHECK(bus.transfer(ArrayView<II2cBus::Message>(pair, 2)));
  runs = i2c_runs(b.host);
  CHECK(runs.size() == 3);
  CHECK(runs[0].first == 50u && runs[0].second == (1u | 0u << 8 | 0xa0u << 16 | 0x93u << 24));
  CHECK(runs[1].first == 50u && runs[1].second == (0u | 255u << 8 | 0xa0u << 16 | 0x93u << 24));
  CHECK(runs[2].first == 50u && runs[2].second == (0u | 45u << 8 | 0xa0u << 16 | 0x93u << 24));
  CHECK(edid[0] == 0x40 && edid[254] == ((0x40 + 254) & 0xff) && edid[255] == 0x40 && edid[299] == 0x40 + 44);
  // The bus probe: one empty message is a write with no data.
  b.host.writes.clear();
  II2cBus::Message probe{0x37, false, ByteView()};
  CHECK(bus.transfer(ArrayView<II2cBus::Message>(&probe, 1)));
  runs = i2c_runs(b.host);
  CHECK(runs.size() == 1 && runs[0].first == 50u && runs[0].second == (1u | 0x6eu << 16 | 0x93u << 24));
  // An empty message among others sends nothing; a 7-bit address only; no messages at all is refused.
  b.host.writes.clear();
  II2cBus::Message mixed[2] = {{0x50, false, ByteView()}, {0x50, false, ByteView(w, 1)}};
  CHECK(bus.transfer(ArrayView<II2cBus::Message>(mixed, 2)) && i2c_runs(b.host).size() == 1);
  II2cBus::Message wide{0x80, false, ByteView(w, 1)};
  CHECK(!bus.transfer(ArrayView<II2cBus::Message>(&wide, 1)));
  CHECK(!bus.transfer(ArrayView<II2cBus::Message>()));
  CHECK(bus.failed_chunks() == 0);

  // A failure status stops the transfer at that chunk.
  Bios f(i2c_image(2));
  AmdRadeonAtomI2c failing(*f.runner, 1);
  CHECK(!failing.transfer(ArrayView<II2cBus::Message>(&m, 1)) && i2c_runs(f.host).size() == 1);
  CHECK(failing.failed_chunks() == 1 && failing.last_error() == AtomCall::Ok);
  // No table: a failed run.
  Image empty;
  Bios n(empty);
  AmdRadeonAtomI2c missing(*n.runner, 1);
  CHECK(!missing.transfer(ArrayView<II2cBus::Message>(&m, 1)) && missing.last_error() == AtomCall::NoTable);
  // The fake runner: a run that fails half-way through a read.
  FakeAmdRadeonAtom fake;
  fake.table(atom::cmd::kProcessI2cChannelTransaction, 1, 1);
  fake.answer = [](uint32_t, AtomArgs& a, std::vector<uint8_t>&) { a.put8(1, 1); };
  fake.fail_run = 1;
  AmdRadeonAtomI2c faked(fake, 4);
  CHECK(!faked.transfer(ArrayView<II2cBus::Message>(pair, 2)) && fake.runs.size() == 2 && faked.last_error() == AtomCall::Failed);
}

void i2c_threads() {
  Bios b(i2c_image(1));
  AmdRadeonAtomI2c bus(*b.runner, 2);
  std::vector<std::thread> threads;
  int bad = 0;
  std::mutex m;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&] {
      for (int n = 0; n < 100; ++n) {
        uint8_t data[20] = {};
        II2cBus::Message r{0x50, true, ByteView(data, 20)};
        if (!bus.transfer(ArrayView<II2cBus::Message>(&r, 1)) || data[0] != 0x40 || data[19] != 0x40 + 19) {
          std::lock_guard<std::mutex> g(m);
          ++bad;
        }
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(bad == 0 && i2c_runs(b.host).size() == 400);
}

}  // namespace

int main() {
  args_block();
  generated_tables();
  real_interpreter();
  interpreter_threads();
  atom_i2c();
  i2c_threads();
  if (g_failed) {
    printf("AmdRadeonAtomCallTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonAtomCallTest: all passed\n");
  return 0;
}
