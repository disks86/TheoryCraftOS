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

// Host test of the static JPEG start and stop of the AMD video unit (AmdVideoJpeg) against docs/Hardware/AMD/VideoCodecs.md section 7.9
// and VideoCodecs.Sequences.md 6.1 to 6.4: the exact register writes of JPEG 2.0, 2.5, 3.0 and 4.0 worked out by hand, the UVDJ tile
// timeouts at start and stop, refused configurations, a dead device and a missing segment base; JPEG 4.0.5, 5.0.0 and 5.3 (Sequences 4.1,
// 6.5, 6.6) static and DPG (LMA window and SRAM image through a fake PSP, the PSP refusing, a full SRAM buffer), the ONO1 island timeouts,
// the 5.3 MMHUB security command, and the JPEG 1.0 ring registers.
#include <stdio.h>
#include <vector>
#include "FakeAmdVideoPsp.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kBase0 = 0x1000, kBase1 = 0x7800;
const uint32_t kBases[2] = {kBase0, kBase1};
constexpr uint64_t S0(uint32_t dword) { return (uint64_t{kBase0} + dword) * 4; }
constexpr uint64_t S1(uint32_t dword) { return (uint64_t{kBase1} + dword) * 4; }
constexpr uint64_t kRing = 0x8000600000ull;

// Register addresses of one version.
struct Map {
  uint64_t pgfsm, pgfsm_status, power, gfx10, wptr, cntl, rptr, size, vmid, bar_lo, bar_hi, jmi, sys_int, gate, ctrl;
};
const Map k20{S1(0), S1(1), S1(0xA), S0(0xA6), S0(0x100), S0(0x101), S0(0x10A), S0(0x113), S0(0x150), S0(0x166), S0(0x167), S0(0x192),
              S0(0x1C1), S0(0x1E0), S0(0x1E1)};
const Map k40{S1(0), S1(1), S1(0x3), S1(0x5E6), S1(0x640), S1(0x641), S1(0x64A), S1(0x653), S1(0x690), S1(0x6A6), S1(0x6A7), S1(0x6D2),
              S1(0x701), S1(0x720), S1(0x721)};

struct Bench {
  const Map& m;
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoJpeg jpeg{regs, time};
  explicit Bench(const Map& map) : m(map) {
    // UVDJ status follows its config: 1 (on) reads 0, 2 (off) reads 2.
    mmio.define(m.pgfsm).on_write([this](uint64_t v) { mmio.poke(m.pgfsm_status, ((v >> 22) & 3) == 2 ? (2u << 22) : 0); });
    mmio.poke(m.pgfsm_status, 2u << 22);   // off, as the last stop left it
    mmio.poke(m.power, 0x11);              // anti-hang on, DPG mode
    mmio.poke(m.gate, 0x1F);
    mmio.poke(m.ctrl, 0x1F0000);           // every mode bit set
    mmio.poke(m.jmi, 1);
  }
};

AmdVideoJpegConfig config(JpegModel model) {
  AmdVideoJpegConfig c;
  c.model = model;
  c.gb_addr_config = 0x242;
  c.ring = kRing;
  c.ring_bytes = 4096;
  return c;
}

std::vector<W> ring_writes(const Map& m) {
  return {{m.jmi, 0}, {m.sys_int, 2}, {m.vmid, 0}, {m.cntl, 3}, {m.bar_lo, 0x00600000}, {m.bar_hi, 0x80}, {m.rptr, 0}, {m.wptr, 0},
          {m.cntl, 2}, {m.size, 1024}};
}

void test_jpeg20() {
  Bench b(k20);
  AmdVideoJpegConfig c = config(JpegModel::Jpeg20);
  CHECK(b.jpeg.start(c) == EngineStatus::Ok);
  std::vector<W> expected = {
      {b.m.pgfsm, 0x400000},    // UVDJ = 1, the value alone
      {b.m.power, 0x10},        // anti-hang off, the other bits kept
      {b.m.ctrl, 0x1F0082},     // gate delay 1, off delay 4 (no MGCG: DYN_CLOCK_MODE left, the modes kept)
      {b.m.gate, 0},            // DEC, DEC2, ENC, JMCIF, JRBBM
      {b.m.gfx10, 0x242},
  };
  for (const W& w : ring_writes(b.m)) expected.push_back(w);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  // Stop: JMI reset, clock gating on (timing again, every gate), anti-hang on, UVDJ off.
  const uint64_t from = b.mmio.write_count();
  CHECK(b.jpeg.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.m.jmi, 1}, {b.m.ctrl, 0x1F0082}, {b.m.gate, 0x1F}, {b.m.power, 0x11}, {b.m.pgfsm, 0x800000}}, from));
  CHECK_EQ(b.time.total_delay_us(), 0);
}

void test_jpeg40_mgcg() {
  Bench b(k40);
  AmdVideoJpegConfig c = config(JpegModel::Jpeg40);
  c.mgcg = true;
  CHECK(b.jpeg.start(c) == EngineStatus::Ok);
  std::vector<W> expected = {
      {b.m.pgfsm, 0x400000},
      {b.m.power, 0x10}, {b.m.power, 0},   // anti-hang off, then static PG mode
      {b.m.ctrl, 0x1E0083},                // DYN_CLOCK_MODE and JPEG_DEC_MODE cleared with the timing
      {b.m.gate, 0x4},                     // JPEG_ENC left
      {b.m.gfx10, 0x242},
  };
  for (const W& w : ring_writes(b.m)) expected.push_back(w);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  const uint64_t from = b.mmio.write_count();
  CHECK(b.jpeg.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.m.jmi, 1}, {b.m.ctrl, 0x1F0083}, {b.m.gate, 0x1F}, {b.m.power, 0x1}, {b.m.pgfsm, 0x800000}}, from));
}

void test_jpeg30_and_25() {
  {
    Bench b(k20);   // JPEG 3.0 has the same offsets as 2.0 for these registers, plus JPEG_ENC_GFX10_ADDR_CONFIG at 0x00EC
    AmdVideoJpegConfig c = config(JpegModel::Jpeg30);
    c.power_gating = false;
    CHECK(b.jpeg.start(c) == EngineStatus::Ok);
    std::vector<W> expected = {
        {b.m.power, 0x10}, {b.m.power, 0},
        {b.m.ctrl, 0x1F0082}, {b.m.gate, 0}, {b.m.ctrl, 0x040082},   // DEC, DEC2, JMCIF, JRBBM modes cleared; ENC_MODE kept
        {b.m.gfx10, 0x242}, {S0(0xEC), 0x242},
    };
    for (const W& w : ring_writes(b.m)) expected.push_back(w);
    CHECK(b.mmio.wrote_exactly(expected));
    if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
    const uint64_t from = b.mmio.write_count();
    CHECK(b.jpeg.stop(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.m.jmi, 1}, {b.m.gate, 0x1F}, {b.m.power, 0x1}}, from));   // no PGFSM without power gating
  }
  {
    Bench b(k20);   // JPEG 2.5: the same offsets, GFX8 address configuration at 0x00A3, no PGFSM even with power gating
    AmdVideoJpegConfig c = config(JpegModel::Jpeg25);
    CHECK(b.jpeg.start(c) == EngineStatus::Ok);
    std::vector<W> expected = {
        {b.m.power, 0x10},
        {b.m.ctrl, 0x1F0082}, {b.m.gate, 0x4}, {b.m.ctrl, 0x040082},
        {S0(0xA3), 0x242}, {b.m.gfx10, 0x242},
    };
    for (const W& w : ring_writes(b.m)) expected.push_back(w);
    CHECK(b.mmio.wrote_exactly(expected));
    if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
    const uint64_t from = b.mmio.write_count();
    CHECK(b.jpeg.stop(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.m.jmi, 1}, {b.m.gate, 0x1F}, {b.m.power, 0x11}}, from));   // PG mode was never cleared on 2.5
  }
}

void test_failures() {
  {
    // UVDJ never powers up: PowerTimeout, nothing after the config write.
    Bench b(k40);
    b.mmio.define(b.m.pgfsm_status).on_read([](uint64_t) { return uint64_t{1u << 22}; });
    CHECK(b.jpeg.start(config(JpegModel::Jpeg40)) == EngineStatus::PowerTimeout);
    CHECK_EQ(b.mmio.write_count(), 1);
    CHECK_EQ(b.time.total_delay_us(), 99999);
    // ... or never powers down at stop.
    CHECK(b.jpeg.stop(config(JpegModel::Jpeg40)) == EngineStatus::PowerTimeout);
  }
  {
    Bench b(k20);
    AmdVideoJpegConfig c = config(JpegModel::Jpeg20);
    CHECK(b.jpeg.check(c) == EngineStatus::Ok);
    c.model = JpegModel::Jpeg403;
    CHECK(b.jpeg.check(c) == EngineStatus::Unsupported);
    CHECK(b.jpeg.stop(c) == EngineStatus::Unsupported);
    CHECK(b.jpeg.set_clock_gating(JpegModel::Jpeg10, false, true) == EngineStatus::Unsupported);
    c = config(JpegModel::Jpeg20);
    c.ring = kRing + 32;
    CHECK(b.jpeg.check(c) == EngineStatus::BadConfig);
    c = config(JpegModel::Jpeg20);
    c.ring_bytes = 100;
    CHECK(b.jpeg.check(c) == EngineStatus::BadConfig);
    c.ring_bytes = 0x400000;   // 0x100000 dwords: one more than RB_SIZE holds
    CHECK(b.jpeg.check(c) == EngineStatus::BadConfig);
    c.ring_bytes = 0x3FFFC0;
    CHECK(b.jpeg.check(c) == EngineStatus::Ok);
    c.ring = 0;
    CHECK(b.jpeg.start(c) == EngineStatus::BadConfig);
    CHECK_EQ(b.mmio.write_count(), 0);
  }
  {
    Bench b(k20);
    b.mmio.set_dead(true);
    CHECK(b.jpeg.start(config(JpegModel::Jpeg20)) == EngineStatus::PowerTimeout);
  }
  {
    // Only segment 0 has a base: JPEG 2.0's power registers (segment 1) fault.
    RegisterModel mmio{"mmio", 0x40000};
    drivertest::FakeDriverTime time;
    const uint32_t one[1] = {kBase0};
    AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(one, 1)};
    AmdVideoJpeg jpeg{regs, time};
    AmdVideoJpegConfig c = config(JpegModel::Jpeg25);
    CHECK(jpeg.start(c) == EngineStatus::RegisterFault);
    CHECK(jpeg.stop(c) == EngineStatus::RegisterFault);
    CHECK(jpeg.set_clock_gating(JpegModel::Jpeg20, true, false) == EngineStatus::Ok);   // segment 0 only
  }
}


// ---- JPEG 4.0.5, 5.0.0, 5.3 and 1.0

// Segment-1 dwords of the VCN 4.0.5 header (JPEG block at the same places as 4.0, plus the DLDO and the doorbell control).
constexpr uint32_t k405Dldo = 0x64, k405DldoStatus = 0x65, k405Db = 0x71;
// VCN 5.0.0: the DLDO at 0x0000/0x0001, the doorbell at 0x68, the ring registers as 4.0.3.
struct Map50 {
  uint64_t dldo, dldo_status, power, db, gfx10, wptr, cntl, rptr, size, vmid, bar_lo, bar_hi, jmi, sys_int, gate, ctrl;
};
const Map50 k50{S1(0x0), S1(0x1), S1(0x3), S1(0x68), S1(0x60A), S1(0x640), S1(0x641), S1(0x64A), S1(0x653), S1(0x665), S1(0x669),
                S1(0x66A), S1(0x6CE), S1(0x701), S1(0x720), S1(0x721)};
const Map50 k53{S1(0xE6), S1(0x1), S1(0x3), S1(0x68), S1(0x60A), S1(0x640), S1(0x641), S1(0x64A), S1(0x653), S1(0x665), S1(0x669),
                S1(0x66A), S1(0x6CE), S1(0x701), S1(0x720), S1(0x721)};
constexpr uint64_t kLmaCtl = S1(0x11), kLmaData = S1(0x12), kLmaMask = S1(0x13);
constexpr uint64_t kSramAddress = 0x8000900000ull;

std::vector<W> ring_writes50(const Map50& m) {
  return {{m.vmid, 0}, {m.cntl, 3}, {m.bar_lo, 0x00600000}, {m.bar_hi, 0x80}, {m.rptr, 0}, {m.wptr, 0}, {m.cntl, 2}, {m.size, 1024}};
}

// A register model where the ONO1 island's status bit 2 follows the last value written to its config field (bits 5:4): 2 = off.
void model_island(RegisterModel& mmio, uint64_t config, uint64_t status, bool* stuck = nullptr) {
  mmio.define(config).on_write([&mmio, status, stuck](uint64_t v) {
    if (stuck != nullptr && *stuck) return;
    const uint64_t s = mmio.peek(status);
    mmio.poke(status, ((v >> 4) & 3) == 2 ? (s | 4) : (s & ~uint64_t{4}));
  });
}

void test_jpeg405_static() {
  Bench b(k40);
  model_island(b.mmio, S1(k405Dldo), S1(k405DldoStatus));
  b.mmio.poke(S1(k405DldoStatus), 4);   // off
  AmdVideoJpegConfig c = config(JpegModel::Jpeg405);
  c.mgcg = true;
  c.doorbell = true;
  c.doorbell_index = 0x123;
  CHECK(b.jpeg.start(c) == EngineStatus::Ok);
  std::vector<W> expected = {
      {S1(k405Db), 0x4000048C},           // doorbell 0x123 << 2 | EN, first (hardware init)
      {S1(k405Dldo), 0x10},               // ONO1 on, the value alone
      {b.m.power, 0x10}, {b.m.power, 0},  // anti-hang off, static PG mode
      {b.m.ctrl, 0x1E0083},               // as 4.0 with MGCG
      {b.m.gate, 0x4},
      {b.m.gfx10, 0x242},
  };
  for (const W& w : ring_writes(b.m)) expected.push_back(w);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK_EQ(b.jpeg.read_wptr(JpegModel::Jpeg405), 0);
  const uint64_t from = b.mmio.write_count();
  CHECK(b.jpeg.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.m.jmi, 1}, {b.m.ctrl, 0x1F0083}, {b.m.gate, 0x1F}, {b.m.power, 0x1}, {S1(k405Dldo), 0x20}}, from));
  CHECK_EQ(b.mmio.peek(S1(k405DldoStatus)), 4);
  // Without power gating the island is left alone in both directions.
  Bench nb(k40);
  c.power_gating = false;
  c.doorbell = false;
  CHECK(nb.jpeg.start(c) == EngineStatus::Ok);
  CHECK(nb.mmio.writes_to(S1(k405Dldo)).empty());
  CHECK(nb.jpeg.stop(c) == EngineStatus::Ok);
  CHECK(nb.mmio.writes_to(S1(k405Dldo)).empty());
}

struct Bench50 {
  const Map50& m;
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoJpeg jpeg{regs, time};
  drivertest::FakeAmdVideoPsp psp;
  uint32_t sram_words[32] = {};
  DpgSramRecorder sram{ArrayView<uint32_t>(sram_words, 32)};
  explicit Bench50(const Map50& map) : m(map) {
    model_island(mmio, m.dldo, m.dldo_status);
    mmio.poke(m.dldo_status, 4);
    mmio.poke(m.power, 0x11);
    mmio.poke(m.ctrl, 0x07FF0083);
    mmio.poke(m.gate, 0x701);
    mmio.poke(m.jmi, 1);
    psp.sram = sram_words;
    psp.sram_dwords = 32;
  }
};

void test_jpeg50_static() {
  Bench50 b(k50);
  AmdVideoJpegConfig c = config(JpegModel::Jpeg50);
  c.power_gating = false;   // 5.0.0 powers ONO1 on whatever the flag
  c.doorbell = true;
  c.doorbell_index = 0x40;
  CHECK(b.jpeg.start(c) == EngineStatus::Ok);
  std::vector<W> expected = {
      {b.m.dldo, 0x10},
      {b.m.power, 0x10},                  // anti-hang off; no PG-mode write on 5.0.0
      {b.m.gate, 0},                      // every gate open (a write)
      {b.m.ctrl, 0x06FE0083},             // JPEG0_DEC_MODE and JPEG_ENC_MODE cleared, no timing writes
      {b.m.gfx10, 0x242},
      {b.m.jmi, 0},
      {b.m.sys_int, 0x100},               // DJRBC0
      {b.m.db, 0x40000100},               // the doorbell just before the ring
  };
  for (const W& w : ring_writes50(b.m)) expected.push_back(w);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  const uint64_t from = b.mmio.write_count();
  CHECK(b.jpeg.stop(c) == EngineStatus::Ok);   // no island off without power gating
  CHECK(b.mmio.wrote_exactly({{b.m.jmi, 1}, {b.m.ctrl, 0x06FF0083}, {b.m.gate, 0x701}, {b.m.power, 0x11}}, from));
  c.power_gating = true;
  const uint64_t again = b.mmio.write_count();
  CHECK(b.jpeg.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.m.jmi, 1}, {b.m.ctrl, 0x06FF0083}, {b.m.gate, 0x701}, {b.m.power, 0x11}, {b.m.dldo, 0x20}}, again));
  CHECK(b.jpeg.set_clock_gating(JpegModel::Jpeg50, false, false) == EngineStatus::Ok);
  CHECK_EQ(b.mmio.peek(b.m.gate), 0);
  CHECK_EQ(b.psp.mmhub_calls, 0);
}

void test_jpeg53_static() {
  Bench50 b(k53);
  AmdVideoJpegConfig c = config(JpegModel::Jpeg53);
  c.psp_firmware = true;
  c.psp = &b.psp;
  CHECK(b.jpeg.start(c) == EngineStatus::Ok);
  CHECK_EQ(b.psp.mmhub_calls, 1);
  std::vector<W> expected = {{b.m.dldo, 0x10}, {b.m.power, 0x10}, {b.m.gate, 0}, {b.m.ctrl, 0x06FE0083}, {b.m.gfx10, 0x242},
                             {b.m.jmi, 0},     {b.m.sys_int, 0x100}};
  for (const W& w : ring_writes50(b.m)) expected.push_back(w);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  // The PSP refuses the security level: nothing after the anti-hang write.
  Bench50 r(k53);
  r.psp.accept_mmhub = false;
  c.psp = &r.psp;
  CHECK(r.jpeg.start(c) == EngineStatus::LoadFailed);
  CHECK(r.mmio.wrote_exactly({{r.m.dldo, 0x10}, {r.m.power, 0x10}}));
  // Without PSP-loaded firmware no command is sent; with it but no PSP the configuration is refused.
  Bench50 n(k53);
  c.psp_firmware = false;
  c.psp = nullptr;
  CHECK(n.jpeg.start(c) == EngineStatus::Ok);
  c.psp_firmware = true;
  CHECK(n.jpeg.check(c) == EngineStatus::BadConfig);
}

void test_jpeg405_dpg() {
  {
    // Indirect: five records, the PSP loads 40 bytes from the buffer's address.
    Bench b(k40);
    model_island(b.mmio, S1(k405Dldo), S1(k405DldoStatus));
    b.mmio.poke(b.m.power, 0);
    drivertest::FakeAmdVideoPsp psp;
    uint32_t words[16] = {};
    DpgSramRecorder sram{ArrayView<uint32_t>(words, 16)};
    sram.record(0x1234, 0x5678);   // a previous start's record: restarted
    psp.sram = words;
    psp.sram_dwords = 16;
    AmdVideoJpegConfig c = config(JpegModel::Jpeg405);
    c.dpg = true;
    c.sram = &sram;
    c.psp = &psp;
    c.sram_address = kSramAddress;
    c.instance = 1;
    c.doorbell = true;
    c.doorbell_index = 2;
    CHECK(b.jpeg.start(c) == EngineStatus::Ok);
    std::vector<W> expected = {{S1(k405Db), 0x40000008}, {b.m.power, 0x1}, {S1(k405Dldo), 0x20}, {b.m.power, 0x11}};
    for (const W& w : ring_writes(b.m)) {
      if (w.offset != b.m.jmi && w.offset != b.m.sys_int) expected.push_back(w);   // the JMI and interrupt are DPG records
    }
    CHECK(b.mmio.wrote_exactly(expected));
    if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
    CHECK_EQ(psp.jpeg_calls, 1);
    CHECK_EQ(psp.calls, 0);
    CHECK_EQ(psp.jpeg_instance, 1);
    CHECK_EQ(psp.jpeg_address, kSramAddress);
    CHECK_EQ(psp.jpeg_bytes, kJpegDpgRecords * 8);
    const std::vector<uint32_t> records = {0x4161, 0x82, 0x4160, 0, 0x4026, 0x242, 0x4141, 0x2, 0x29, 0};
    CHECK(psp.jpeg_records == records);
    // DPG stop: PG mode cleared, nothing else.
    const uint64_t from = b.mmio.write_count();
    CHECK(b.jpeg.stop(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.m.power, 0x1}}, from));
  }
  {
    // LMA window, MGCG, no power gating: DATA then CTL per record, the no-op included, no island write.
    Bench b(k40);
    b.mmio.poke(b.m.power, 0);
    AmdVideoJpegConfig c = config(JpegModel::Jpeg405);
    c.dpg = true;
    c.mgcg = true;
    c.power_gating = false;
    CHECK(b.jpeg.start(c) == EngineStatus::Ok);
    std::vector<W> expected = {{b.m.power, 0x1}, {b.m.power, 0x11}};
    const uint32_t records[5][2] = {{0x4161, 0x83}, {0x4160, 0}, {0x4026, 0x242}, {0x4141, 0x2}, {0x29, 0}};
    for (const auto& rec : records) {
      expected.push_back({kLmaData, rec[1]});
      expected.push_back({kLmaCtl, 1u | (rec[0] << 14)});
    }
    for (const W& w : ring_writes(b.m)) {
      if (w.offset != b.m.jmi && w.offset != b.m.sys_int) expected.push_back(w);
    }
    CHECK(b.mmio.wrote_exactly(expected));
    if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  }
}

void test_jpeg50_dpg() {
  {
    // 5.0.0 through the LMA window: DATA, a full MASK, CTL; SRAM_SEL on the address and interrupt records; no no-op record; the doorbell
    // after the records.
    Bench50 b(k50);
    b.mmio.poke(b.m.dldo_status, 0);
    AmdVideoJpegConfig c = config(JpegModel::Jpeg50);
    c.dpg = true;
    c.doorbell = true;
    c.doorbell_index = 1;
    CHECK(b.jpeg.start(c) == EngineStatus::Ok);
    std::vector<W> expected = {{b.m.power, 0x11}, {b.m.dldo, 0x20}, {b.m.power, 0x11}};
    const uint32_t records[4][3] = {{0x4161, 0x82, 0}, {0x4160, 0, 0}, {0x404A, 0x242, 0x10}, {0x4141, 0x100, 0x10}};
    for (const auto& rec : records) {
      expected.push_back({kLmaData, rec[1]});
      expected.push_back({kLmaMask, 0xFFFFFFFFu});
      expected.push_back({kLmaCtl, 1u | (rec[0] << 14) | rec[2]});
    }
    expected.push_back({b.m.db, 0x40000004});
    for (const W& w : ring_writes50(b.m)) expected.push_back(w);
    CHECK(b.mmio.wrote_exactly(expected));
    if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  }
  {
    // 5.3 indirect: the records with the 5.x GFX10 offset and the no-op; the PSP refuses: PG mode cleared again, no doorbell, no ring.
    Bench50 b(k53);
    b.mmio.poke(b.m.power, 0);
    b.psp.accept_jpeg = false;
    AmdVideoJpegConfig c = config(JpegModel::Jpeg53);
    c.dpg = true;
    c.sram = &b.sram;
    c.psp = &b.psp;
    c.sram_address = kSramAddress;
    c.doorbell = true;
    CHECK(b.jpeg.start(c) == EngineStatus::LoadFailed);
    const std::vector<uint32_t> records = {0x4161, 0x82, 0x4160, 0, 0x404A, 0x242, 0x4141, 0x100, 0x29, 0};
    CHECK(b.psp.jpeg_records == records);
    CHECK(b.mmio.wrote_exactly({{b.m.power, 0x1}, {b.m.dldo, 0x20}, {b.m.power, 0x11}, {b.m.power, 0x1}}));
    CHECK_EQ(b.psp.mmhub_calls, 0);   // the DPG start sends no security command
  }
  {
    // An SRAM buffer too small for the five records: BadConfig, nothing written.
    Bench50 b(k50);
    uint32_t small[8] = {};
    DpgSramRecorder sram{ArrayView<uint32_t>(small, 8)};
    AmdVideoJpegConfig c = config(JpegModel::Jpeg50);
    c.dpg = true;
    c.sram = &sram;
    c.psp = &b.psp;
    c.sram_address = kSramAddress;
    CHECK(b.jpeg.start(c) == EngineStatus::BadConfig);
    CHECK_EQ(b.mmio.write_count(), 0);
    CHECK_EQ(b.psp.jpeg_calls, 0);
  }
}

void test_jpeg_island_failures() {
  {
    // ONO1 never powers up: PowerTimeout after the config write, nothing else (4.0.5 writes its doorbell before).
    Bench b(k40);
    bool stuck = true;
    model_island(b.mmio, S1(k405Dldo), S1(k405DldoStatus), &stuck);
    b.mmio.poke(S1(k405DldoStatus), 4);
    AmdVideoJpegConfig c = config(JpegModel::Jpeg405);
    CHECK(b.jpeg.start(c) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.wrote_exactly({{S1(k405Dldo), 0x10}}));
    CHECK(b.time.total_delay_us() >= 99999);
    // ... nor off at stop or at the DPG start (everything before the island write is done, nothing after it).
    b.mmio.poke(S1(k405DldoStatus), 0);
    CHECK(b.jpeg.stop(c) == EngineStatus::PowerTimeout);
    c.dpg = true;
    const uint64_t from = b.mmio.write_count();
    CHECK(b.jpeg.start(c) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.wrote_exactly({{b.m.power, 0x11}, {S1(k405Dldo), 0x20}}, from));
  }
  {
    Bench50 b(k50);
    b.mmio.set_dead(true);
    CHECK(b.jpeg.start(config(JpegModel::Jpeg50)) == EngineStatus::PowerTimeout);
  }
  {
    // Refused configurations.
    Bench b(k40);
    AmdVideoJpegConfig c = config(JpegModel::Jpeg40);
    c.doorbell = true;   // JPEG 4.0 has no VCN_JPEG_DB_CTRL write
    CHECK(b.jpeg.check(c) == EngineStatus::BadConfig);
    c = config(JpegModel::Jpeg405);
    c.doorbell = true;
    c.doorbell_index = 1u << 26;   // wider than OFFSET
    CHECK(b.jpeg.check(c) == EngineStatus::BadConfig);
    c.doorbell_index = (1u << 26) - 1;
    CHECK(b.jpeg.check(c) == EngineStatus::Ok);
    c = config(JpegModel::Jpeg40);
    c.dpg = true;   // DPG belongs to 4.0.5, 5.0.0, 5.3
    CHECK(b.jpeg.check(c) == EngineStatus::BadConfig);
    CHECK(b.jpeg.stop(c) == EngineStatus::BadConfig);
    uint32_t words[16] = {};
    DpgSramRecorder sram{ArrayView<uint32_t>(words, 16)};
    c = config(JpegModel::Jpeg405);
    c.dpg = true;
    c.sram = &sram;   // no PSP
    CHECK(b.jpeg.check(c) == EngineStatus::BadConfig);
    drivertest::FakeAmdVideoPsp psp;
    c.psp = &psp;     // no buffer address
    CHECK(b.jpeg.check(c) == EngineStatus::BadConfig);
    c.sram_address = kSramAddress;
    CHECK(b.jpeg.check(c) == EngineStatus::Ok);
    CHECK_EQ(b.mmio.write_count(), 0);
  }
}

void test_jpeg10() {
  // JPEG 1.0: the ring registers of the VCN 1.0 header (segment 1), no RB_SIZE; stop writes nothing; clock gating is VCN 1.0's.
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoJpeg jpeg{regs, time};
  AmdVideoJpegConfig c = config(JpegModel::Jpeg10);
  CHECK(jpeg.start(c) == EngineStatus::Ok);
  CHECK(mmio.wrote_exactly({{S1(0x508), 0}, {S1(0x50A), 3}, {S1(0x503), 0x00600000}, {S1(0x504), 0x80}, {S1(0x457), 0}, {S1(0x509), 0},
                            {S1(0x50A), 2}}));
  mmio.poke(S1(0x509), 0x40);
  CHECK_EQ(jpeg.read_wptr(JpegModel::Jpeg10), 0x40);
  CHECK_EQ(jpeg10_patch_position(0x40, 0x100, 2), 0x240);
  CHECK(jpeg.stop(c) == EngineStatus::Ok);
  CHECK_EQ(mmio.write_count(), 7);
  CHECK(jpeg.set_clock_gating(JpegModel::Jpeg10, false, true) == EngineStatus::Unsupported);
  CHECK_EQ(jpeg.read_wptr(JpegModel::Jpeg403), 0xFFFFFFFFu);
}

}  // namespace

int main() {
  test_jpeg20();
  test_jpeg40_mgcg();
  test_jpeg30_and_25();
  test_failures();
  test_jpeg405_static();
  test_jpeg50_static();
  test_jpeg53_static();
  test_jpeg405_dpg();
  test_jpeg50_dpg();
  test_jpeg_island_failures();
  test_jpeg10();
  if (g_failed != 0) {
    printf("AmdVideoJpegTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoJpegTest: all passed\n");
  return 0;
}
