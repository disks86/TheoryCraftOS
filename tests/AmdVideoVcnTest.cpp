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

// Host test of the VCN power and VCN 1.0/2.0 bring-up of the AMD video unit (AmdVideoVcn) against docs/Hardware/AMD/VideoCodecs.md
// sections 7.6, 9.2, 15.1, 15.2, 15.4 and VideoCodecs.Sequences.md 4.1: the PGFSM values of every version worked out by hand from the
// tile tables, the IPX DLDO island order, the generic poll (budget, restart on change, cap), the exact register writes of the VCN 2.0 and
// VCN 1.0 starts and stops, the fw_shared ring-reset handshakes, boot retries and the boot timeout with nothing left running, refused stops,
// a dead device, a missing segment base and refused configurations.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Segment 1 (VCN) base in dwords; segment 0 at 0.
constexpr uint32_t kBase1 = 0x7800;
const uint32_t kBases[2] = {0, kBase1};
constexpr uint64_t S1(uint32_t dword) { return (uint64_t{kBase1} + dword) * 4; }

// ---- PGFSM tables

void test_pgfsm_tables() {
  PgfsmStep s;
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm10, true, 0, &s));
  CHECK_EQ(s.config, 0x2AAAA5);   // M, U = 1; F C B IL IR TD TE E W = 2
  CHECK_EQ(s.want, 0x2AAAA0);
  CHECK_EQ(s.mask, 0x3FFFFF);
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm20, true, 0, &s));
  CHECK_EQ(s.config, 0xAAAA5);
  CHECK_EQ(s.want, 0xAAAA0);
  CHECK_EQ(s.mask, 0xFFFFF);
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm30, true, 0, &s));
  CHECK_EQ(s.config, 0x2A2A9AA5);   // M U LM = 1 (bits 0, 2, 12)
  CHECK_EQ(s.want, 0x2A2A8AA0);
  CHECK_EQ(s.mask, 0x3F3FFFFF);
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm40, true, 1, &s));
  CHECK_EQ(s.config, 0x2A2A9AA5);
  CHECK_EQ(s.want, 0x2A2A8AA0);
  // Without power gating: every listed tile on, wait for 0 under all ones (VCN 4.0 instance 1: 0x2200800).
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm10, false, 0, &s));
  CHECK_EQ(s.config, 0x155555);
  CHECK_EQ(s.mask, 0xFFFFFFFF);
  CHECK_EQ(s.want, 0);
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm20, false, 0, &s));
  CHECK_EQ(s.config, 0x55555);
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm30, false, 1, &s));
  CHECK_EQ(s.config, 0x15155555);
  CHECK_EQ(s.want, 0);
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm40, false, 0, &s));
  CHECK_EQ(s.want, 0);
  CHECK(pgfsm_ungate_step(VcnTilePower::Pgfsm40, false, 1, &s));
  CHECK_EQ(s.config, 0x15155555);
  CHECK_EQ(s.want, 0x2200800);
  // Gate: every listed field 2 (J untouched).
  CHECK(pgfsm_gate_step(VcnTilePower::Pgfsm10, &s));
  CHECK_EQ(s.config, 0x2AAAAA);
  CHECK_EQ(s.want, 0x2AAAAA);
  CHECK(pgfsm_gate_step(VcnTilePower::Pgfsm20, &s));
  CHECK_EQ(s.config, 0xAAAAA);
  CHECK_EQ(s.mask, 0xFFFFF);
  CHECK(pgfsm_gate_step(VcnTilePower::Pgfsm30, &s));
  CHECK_EQ(s.config, 0x2A2AAAAA);
  CHECK_EQ(s.mask, 0x3F3FFFFF);
  CHECK(!pgfsm_gate_step(VcnTilePower::Dldo405, &s));
  CHECK(!pgfsm_ungate_step(VcnTilePower::None, true, 0, &s));
  // Which versions have which tile power.
  CHECK(vcn_tile_power(VcnModel::Vcn10) == VcnTilePower::Pgfsm10);
  CHECK(vcn_tile_power(VcnModel::Vcn30) == VcnTilePower::Pgfsm30);
  CHECK(vcn_tile_power(VcnModel::Vcn405) == VcnTilePower::Dldo405);
  CHECK(vcn_tile_power(VcnModel::Vcn50) == VcnTilePower::Dldo50);
  CHECK(vcn_tile_power(VcnModel::Vcn25) == VcnTilePower::None);
  CHECK(vcn_tile_power(VcnModel::Vcn403) == VcnTilePower::None);
  CHECK(vcn_tile_power(VcnModel::Vcn501) == VcnTilePower::None);
  CHECK(vcn_tile_power(VcnModel::Vcn502) == VcnTilePower::None);
}

// A PGFSM whose status follows its config: a field written 1 reads 0 (on), a field written 2 reads 2 (off).
struct PgfsmBench {
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  uint64_t config, status, power;
  explicit PgfsmBench(uint32_t config_dword, uint32_t status_dword, uint32_t power_dword)
      : config(S1(config_dword)), status(S1(status_dword)), power(S1(power_dword)) {
    mmio.define(config).on_write([this](uint64_t v) {
      uint64_t s = 0;
      for (uint32_t shift = 0; shift < 32; shift += 2) {
        if (((v >> shift) & 3) == 2) s |= uint64_t{2} << shift;
      }
      mmio.poke(status, s);
    });
  }
};

void test_pgfsm_sequences() {
  {
    PgfsmBench b(0x0000, 0x0001, 0x0004);   // VCN 2.0
    b.mmio.poke(b.power, 0x5);              // PG_MODE and a state of 1
    CHECK(vcn_ungate_tiles(b.regs, b.time, VcnModel::Vcn20, true, 0) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.config, 0xAAAA5}, {b.power, 0x106}}));   // (0x5 & ~0x103) | 2 | PG_EN
    CHECK(vcn_gate_tiles(b.regs, b.time, VcnModel::Vcn20, true) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.power, 0x105}, {b.config, 0xAAAAA}}, 2));
    CHECK_EQ(b.time.total_delay_us(), 0);   // the model answers at once
  }
  {
    PgfsmBench b(0x00C0, 0x00C1, 0x00C4);   // VCN 1.0 without power gating
    b.mmio.poke(b.power, 0x103);
    CHECK(vcn_ungate_tiles(b.regs, b.time, VcnModel::Vcn10, false, 0) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.config, 0x155555}, {b.power, 0}}));
    // Gate without power-gating support writes nothing.
    CHECK(vcn_gate_tiles(b.regs, b.time, VcnModel::Vcn10, false) == EngineStatus::Ok);
    CHECK_EQ(b.mmio.write_count(), 2);
  }
  {
    PgfsmBench b(0x0000, 0x0001, 0x0002);   // VCN 4.0 instance 1 without power gating waits for 0x2200800
    b.mmio.define(b.status).on_read([](uint64_t) { return uint64_t{0x2200800}; });
    CHECK(vcn_ungate_tiles(b.regs, b.time, VcnModel::Vcn40, false, 1) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.config, 0x15155555}, {b.power, 0}}));
    CHECK_EQ(b.mmio.read_count(b.status), 1);
  }
  {
    // VCN 3.0: a PGFSM that never reports: PowerTimeout after exactly 100 000 reads 1 us apart, UVD_POWER_STATUS untouched.
    PgfsmBench b(0x0000, 0x0001, 0x0004);
    b.mmio.define(b.status).on_read([](uint64_t) { return uint64_t{0}; });
    CHECK(vcn_ungate_tiles(b.regs, b.time, VcnModel::Vcn30, true, 0) == EngineStatus::PowerTimeout);
    CHECK_EQ(b.mmio.read_count(b.status), 100000);
    CHECK_EQ(b.time.total_delay_us(), 99999);
    CHECK(b.mmio.writes_to(b.power).empty());
  }
  {
    // Versions without tile-power registers are refused untouched.
    PgfsmBench b(0x0000, 0x0001, 0x0004);
    CHECK(vcn_ungate_tiles(b.regs, b.time, VcnModel::Vcn25, true, 0) == EngineStatus::BadConfig);
    CHECK(vcn_gate_tiles(b.regs, b.time, VcnModel::Vcn501, true) == EngineStatus::BadConfig);
    CHECK(vcn_gate_tiles(b.regs, b.time, VcnModel::None, true) == EngineStatus::BadConfig);
    CHECK_EQ(b.mmio.write_count(), 0);
  }
  {
    // A dead device: all-ones is never an answer.
    PgfsmBench b(0x0000, 0x0001, 0x0002);
    b.mmio.set_dead(true);
    CHECK(vcn_gate_tiles(b.regs, b.time, VcnModel::Vcn40, true) == EngineStatus::PowerTimeout);
  }
  {
    // No base for segment 1: a register fault, nothing written.
    RegisterModel mmio{"mmio", 0x40000};
    drivertest::FakeDriverTime time;
    const uint32_t one[1] = {0};
    AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(one, 1)};
    CHECK(vcn_ungate_tiles(regs, time, VcnModel::Vcn20, true, 0) == EngineStatus::RegisterFault);
    CHECK_EQ(mmio.write_count(), 0);
  }
}

void test_soc15_wait() {
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  const reg::Reg r{0x10, 1, false};
  // The value changes on each of the first 50 reads, then settles on a wrong value: the budget restarts at the last change.
  uint32_t reads = 0;
  mmio.define(S1(0x10)).on_read([&reads](uint64_t) { ++reads; return uint64_t{reads <= 50 ? reads : 0x1000u}; });
  CHECK(!wait_soc15(regs, time, r, 0x10000000, 0x10000000));
  CHECK_EQ(reads, 50 + 100000);
  // A value that never settles stops at the cap.
  RegisterModel churn{"churn", 0x40000};
  AmdVideoRegisters churn_regs{churn, ArrayView<const uint32_t>(kBases, 2)};
  uint32_t n = 0;
  churn.define(S1(0x10)).on_read([&n](uint64_t) { return uint64_t{++n & 0xFFF0u}; });
  CHECK(!wait_soc15(churn_regs, time, r, 0xF, 0x1));
  CHECK_EQ(n, kSoc15WaitCap);
  // Success on the first read, under the mask.
  mmio.poke(S1(0x11), 0x12345672);
  CHECK(wait_soc15(regs, time, reg::Reg{0x11, 1, false}, 0x7, 2));
}

// ---- IPX DLDO (Sequences 4.1)

struct DldoBench {
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  uint64_t config, status;
  // Each island's status bit follows the last config written for it (2 = off sets the bit).
  DldoBench(uint32_t config_dword, uint32_t status_dword) : config(S1(config_dword)), status(S1(status_dword)) {
    mmio.define(config).on_write([this](uint64_t v) {
      uint64_t s = mmio.peek(status);
      for (uint32_t island = 0; island < 6; ++island) {
        const uint64_t field = (v >> (2 + 2 * island)) & 3;
        if (field == 2) s |= uint64_t{1} << (1 + island);
        if (field == 1) s &= ~(uint64_t{1} << (1 + island));
      }
      mmio.poke(status, s);
    });
  }
};

void test_dldo() {
  {
    DldoBench b(0x0064, 0x0065);   // VCN 4.0.5
    const uint64_t power = S1(0x0002);
    b.mmio.poke(power, 0x1);
    CHECK(vcn_ungate_tiles(b.regs, b.time, VcnModel::Vcn405, true, 0) == EngineStatus::Ok);
    // ONO2 on, then ONO3, ONO4, ONO5 off, each value alone; then state 2 with PG_EN.
    CHECK(b.mmio.wrote_exactly({{b.config, 1u << 6}, {b.config, 2u << 8}, {b.config, 2u << 10}, {b.config, 2u << 12}, {power, 0x102}}));
    CHECK(vcn_gate_tiles(b.regs, b.time, VcnModel::Vcn405, true) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{power, 0x101}, {b.config, 2u << 12}, {b.config, 2u << 10}, {b.config, 2u << 8}, {b.config, 2u << 6}}, 5));
    CHECK_EQ(b.mmio.peek(b.status), 0x78);   // ONO2-5 off
  }
  {
    DldoBench b(0x0000, 0x0001);   // VCN 5.0.0 / 5.3 without power gating
    const uint64_t power = S1(0x0002);
    b.mmio.poke(b.status, 0x78);
    b.mmio.poke(power, 0x102);
    CHECK(vcn_ungate_tiles(b.regs, b.time, VcnModel::Vcn50, false, 0) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.config, 1u << 6}, {b.config, 1u << 8}, {b.config, 1u << 10}, {b.config, 1u << 12}, {power, 0}}));
    CHECK_EQ(b.mmio.peek(b.status), 0);
  }
  {
    // An island that never turns on: the sequence stops at it.
    DldoBench b(0x0000, 0x0001);
    b.mmio.define(b.status).on_read([](uint64_t) { return uint64_t{1u << 3}; });   // ONO2 stays off
    CHECK(vcn_ungate_tiles(b.regs, b.time, VcnModel::Vcn50, true, 0) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.wrote_exactly({{b.config, 1u << 6}}));
  }
  {
    // JPEG ONO1: 4.0.5 and 5.0.0 through the shared config, 5.3 through UVD_IPX_DLDO_CONFIG_ONO1 (0x00E6).
    DldoBench b(0x0064, 0x0065);
    CHECK(jpeg_dldo_power(b.regs, b.time, JpegModel::Jpeg405, true) == EngineStatus::Ok);
    CHECK(jpeg_dldo_power(b.regs, b.time, JpegModel::Jpeg405, false) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.config, 1u << 4}, {b.config, 2u << 4}}));
    CHECK_EQ(b.mmio.peek(b.status), 1u << 2);
    DldoBench c(0x00E6, 0x0001);
    CHECK(jpeg_dldo_power(c.regs, c.time, JpegModel::Jpeg53, false) == EngineStatus::Ok);
    CHECK(c.mmio.wrote_exactly({{c.config, 2u << 4}}));
    DldoBench d(0x0000, 0x0001);
    CHECK(jpeg_dldo_power(d.regs, d.time, JpegModel::Jpeg50, true) == EngineStatus::Ok);
    CHECK(d.mmio.wrote_exactly({{d.config, 1u << 4}}));
    CHECK(jpeg_dldo_power(d.regs, d.time, JpegModel::Jpeg40, true) == EngineStatus::BadConfig);
    CHECK(jpeg_dldo_power(d.regs, d.time, JpegModel::Jpeg501, true) == EngineStatus::BadConfig);
    d.mmio.define(d.status).on_read([](uint64_t) { return uint64_t{1u << 2}; });
    CHECK(jpeg_dldo_power(d.regs, d.time, JpegModel::Jpeg50, true) == EngineStatus::PowerTimeout);
  }
}

// ---- VCN 1.0 / 2.0 start and stop

// Register dwords (segment 1).
struct Offsets {
  uint32_t pgfsm, pgfsm_status, power, status, cgc_ctrl, cgc_gate, suvd_gate, suvd_ctrl, vcpu_cntl, mastint, lmi_ctrl, lmi_ctrl2, lmi_status,
      mpc_cntl, muxa0, muxb0, mux, soft_reset, swap, rb_cntl, rb_rptr, rb_wptr, rb_bar_lo, rb_bar_hi, cache_lo, cache_hi, offset0, cache1_lo,
      cache1_hi, cache2_lo, cache2_hi;
  uint32_t enc_rptr[2], enc_wptr[2], enc_lo[2], enc_hi[2], enc_size[2];
};
constexpr Offsets k20{0x0000, 0x0001, 0x0004, 0x026F, 0x01EC, 0x01EA, 0x05A4, 0x05A6, 0x0258, 0x0200, 0x0226, 0x01FD, 0x0227,
                      0x0237, 0x0239, 0x023B, 0x023D, 0x0260, 0x022D, 0x0269, 0x0264, 0x0265, 0x0629, 0x0628, 0x061F, 0x061E,
                      0x0242, 0x05AC, 0x05AD, 0x05B0, 0x05B1,
                      {0x05E9, 0x05E4}, {0x05EA, 0x05E5}, {0x05E6, 0x05E1}, {0x05E7, 0x05E2}, {0x05E8, 0x05E3}};
constexpr Offsets k10{0x00C0, 0x00C1, 0x00C4, 0x05AF, 0x052C, 0x052A, 0x03E4, 0x03E6, 0x0598, 0x0540, 0x0566, 0x053D, 0x0567,
                      0x0577, 0x0579, 0x057B, 0x057D, 0x05A0, 0x056D, 0x05A9, 0x05A4, 0x05A5, 0x0469, 0x0468, 0x045F, 0x045E,
                      0x0582, 0x03EC, 0x03ED, 0x03F0, 0x03F1,
                      {0x0429, 0x0424}, {0x042A, 0x0425}, {0x0426, 0x0421}, {0x0427, 0x0422}, {0x0428, 0x0423}};

alignas(8) uint32_t g_shared[1024];
ByteView shared_view() { return ByteView(reinterpret_cast<uint8_t*>(g_shared), sizeof(g_shared)); }

struct VcnBench {
  const Offsets& o;
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoVcn vcn{regs, time};
  FwShared shared;
  uint32_t releases = 0, boots_after = 0;
  bool never_boots = false, vcpu_in_reset = true;
  // fw_shared queue modes seen when the ring registers were written.
  uint8_t decode_mode_at_wptr = 0xFF, general_mode_at_size = 0xFF, lowlatency_mode_at_size = 0xFF;

  explicit VcnBench(const Offsets& offsets) : o(offsets) {
    for (uint32_t& w : g_shared) w = 0;
    if (!FwShared::bind(shared_view(), FwSharedKind::Vcn1To3, &shared)) printf("bind failed\n");
    // The PGFSM status follows the config (on = 0, off = 2).
    mmio.define(S1(o.pgfsm)).on_write([this](uint64_t v) {
      uint64_t s = 0;
      for (uint32_t shift = 0; shift < 32; shift += 2) {
        if (((v >> shift) & 3) == 2) s |= uint64_t{2} << shift;
      }
      mmio.poke(S1(o.pgfsm_status), s);
    });
    mmio.define(S1(o.soft_reset)).on_write([this](uint64_t v) {
      const bool reset = (v & 8) != 0;
      if (vcpu_in_reset && !reset) ++releases;
      vcpu_in_reset = reset;
    });
    mmio.define(S1(o.status)).on_read([this](uint64_t v) {
      const bool running = !never_boots && !vcpu_in_reset && (mmio.peek(S1(o.vcpu_cntl)) & 0x200) != 0 && releases > boots_after;
      return running ? (v | 2) : (v & ~uint64_t{2});
    });
    mmio.define(S1(o.rb_wptr)).on_write([this](uint64_t) {
      uint8_t m = 0;
      decode_mode_at_wptr = shared.queue_mode(SharedQueue::Decode, &m) ? m : 0xEE;
    });
    mmio.define(S1(o.enc_size[0])).on_write([this](uint64_t) {
      uint8_t m = 0;
      general_mode_at_size = shared.queue_mode(SharedQueue::EncodeGeneral, &m) ? m : 0xEE;
    });
    mmio.define(S1(o.enc_size[1])).on_write([this](uint64_t) {
      uint8_t m = 0;
      lowlatency_mode_at_size = shared.queue_mode(SharedQueue::EncodeLowLatency, &m) ? m : 0xEE;
    });
    // As a previous stop left the engine.
    mmio.poke(S1(o.soft_reset), 0x200C);
    mmio.poke(S1(o.lmi_ctrl2), 0x100);
    mmio.poke(S1(o.mastint), 0x7);
    mmio.poke(S1(o.cgc_gate), 0xFFFFF);
    mmio.poke(S1(o.cgc_ctrl), 0xFFFFF800);
    mmio.poke(S1(o.suvd_ctrl), 0x7FF);
  }
};

constexpr uint64_t kBuffer = 0x8000100000ull, kRing = 0x8000400000ull, kEnc0 = 0x8000500000ull, kEnc1 = 0x8000501000ull;

AmdVideoVcnConfig vcn_config(VcnModel model, const FwShared* shared) {
  AmdVideoVcnConfig c;
  c.model = model;
  c.vcpu_buffer = kBuffer;
  if (!vcn_layout(model, 0x40000, false, 0, &c.layout)) printf("layout refused\n");
  c.shared = shared;
  c.gb_addr_config = 0x00000242;
  c.ring = kRing;
  c.ring_bytes = 4096;
  c.encode[0] = {kEnc0, 4096, 0};
  c.encode[1] = {kEnc1, 4096, 0x10};
  return c;
}

void test_vcn20_start_exact() {
  VcnBench b(k20);
  const AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn20, &b.shared);
  CHECK(b.vcn.check(c) == EngineStatus::Ok);
  CHECK(b.vcn.start(c) == EngineStatus::Ok);
  const VcnLayout& l = c.layout;
  CHECK_EQ(l.firmware.size_register, 0x41000);
  const uint64_t stack = kBuffer + 0x41000, context = stack + 0x20000, shared = context + 0x80000;
  const std::vector<W> expected = {
      {S1(0x0000), 0xAAAA5}, {S1(0x0004), 0x102},                                   // 1: tiles up, state 2 | PG_EN
      {S1(0x026F), 4},                                                              // 2: UVD_BUSY
      {S1(0x01EC), 0xFFFFF904},                                                     // 3: timing (no MGCG), gate delay 1, off delay 4
      {S1(0x01EA), 0},                                                              //    every sub-block gate cleared
      {S1(0x01EC), 0x80000104},                                                     //    every mode bit cleared (MMSCH_MODE kept)
      {S1(0x05A4), 0x1FEFFFF},                                                      //    SUVD gates on
      {S1(0x05A6), 0x400},                                                          //    SUVD modes off (EFC_MODE kept)
      {S1(0x0258), 0x200},                                                          // 4: CLK_EN
      {S1(0x0200), 0x5},                                                            // 5: VCPU_EN cleared
      {S1(0x0226), 0x203100},                                                       // 6
      {S1(0x0237), 0x10}, {S1(0x0239), 0x04030201}, {S1(0x023B), 0x04030201}, {S1(0x023D), 0x88},   // 7
      {S1(0x061F), static_cast<uint32_t>(kBuffer)}, {S1(0x061E), 0x80}, {S1(0x0242), 32}, {S1(0x0243), 0x41000},   // 8: window 0
      {S1(0x05AC), static_cast<uint32_t>(stack)}, {S1(0x05AD), 0x80}, {S1(0x0244), 0}, {S1(0x0245), 0x20000},         //    stack
      {S1(0x05B0), static_cast<uint32_t>(context)}, {S1(0x05B1), 0x80}, {S1(0x0246), 0}, {S1(0x0247), 0x80000},       //    context
      {S1(0x0623), static_cast<uint32_t>(shared)}, {S1(0x0622), 0x80}, {S1(0x0254), 0}, {S1(0x0255), 0x1000},         //    NC0
      {S1(0x004A), 0x242},                                                          //    UVD_GFX10_ADDR_CONFIG
      {S1(0x0260), 0x2004},                                                         // 10: VCPU out of reset
      {S1(0x01FD), 0},                                                              // 11
      {S1(0x0260), 0},                                                              // 12
      {S1(0x022D), 0},                                                              // 13
      {S1(0x0200), 0x7},                                                            // 15
      {S1(0x026F), 2},                                                              // 16 (bit 1 is the firmware's)
      {S1(0x0263), 0},                                                              // 17
      {S1(0x0269), 0x1101010C},                                                     // 19
      {S1(0x0629), static_cast<uint32_t>(kRing)}, {S1(0x0628), 0x80}, {S1(0x0264), 0}, {S1(0x0265), 0},
      {S1(0x05E9), 0}, {S1(0x05EA), 0}, {S1(0x05E6), static_cast<uint32_t>(kEnc0)}, {S1(0x05E7), 0x80}, {S1(0x05E8), 1024},   // 20
      {S1(0x05E4), 0x10}, {S1(0x05E5), 0x10}, {S1(0x05E1), static_cast<uint32_t>(kEnc1)}, {S1(0x05E2), 0x80}, {S1(0x05E3), 1024},
  };
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK(b.mmio.violations().empty());
  // Each ring was programmed inside its fw_shared ring-reset handshake, and every flag is clear afterwards.
  CHECK_EQ(b.decode_mode_at_wptr, fwshared::kQueueRingReset);
  CHECK_EQ(b.general_mode_at_size, fwshared::kQueueRingReset);
  CHECK_EQ(b.lowlatency_mode_at_size, fwshared::kQueueRingReset);
  for (SharedQueue q : {SharedQueue::Decode, SharedQueue::EncodeGeneral, SharedQueue::EncodeLowLatency}) {
    uint8_t m = 0xFF;
    CHECK(b.shared.queue_mode(q, &m));
    CHECK_EQ(m, 0);
  }
  // NO_FETCH stays set on VCN 2.0; no boot wait (the model boots at once).
  CHECK((b.mmio.peek(S1(0x0269)) & 0x10000) != 0);
  CHECK_EQ(b.time.total_delay_us(), 0);
}

void test_vcn10_start_exact() {
  VcnBench b(k10);
  AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn10, nullptr);
  c.mgcg = true;
  c.psp_load = true;
  c.psp_tmr = 0x00F0000000ull;
  CHECK(vcn_layout(VcnModel::Vcn10, 0x40000, true, 0, &c.layout));
  CHECK(b.vcn.check(c) == EngineStatus::Ok);
  b.mmio.poke(S1(0x05AB), 0x4);   // UVD_RBC_XX_IB_REG_CHECK (1.0 offset) keeps its other bits
  CHECK(b.vcn.start(c) == EngineStatus::Ok);
  const uint64_t stack = kBuffer, context = kBuffer + 0x20000;   // PSP load: no firmware part in the buffer
  const std::vector<W> expected = {
      {S1(0x00C0), 0x2AAAA5}, {S1(0x00C4), 0x102},
      {S1(0x05AF), 4},
      {S1(0x0565), 0x105}, {S1(0x0526), 0},                                         // JPEG timing (MGCG: dynamic), JPEG gates off
      {S1(0x052C), 0xFFFFF905}, {S1(0x052A), 0}, {S1(0x052C), 0x80000105}, {S1(0x03E4), 0x1FEFFFF}, {S1(0x03E6), 0x400},
      {S1(0x0598), 0x200},
      {S1(0x0540), 0x5},
      {S1(0x0566), 0x203100},
      {S1(0x0577), 0x10}, {S1(0x0579), 0x04030201}, {S1(0x057B), 0x04030201}, {S1(0x057D), 0x88},
      {S1(0x045F), 0xF0000000u}, {S1(0x045E), 0}, {S1(0x0582), 0}, {S1(0x0583), 0x41000},   // window 0 at the PSP TMR, offset 0
      {S1(0x03EC), static_cast<uint32_t>(stack)}, {S1(0x03ED), 0x80}, {S1(0x0584), 0}, {S1(0x0585), 0x20000},
      {S1(0x03F0), static_cast<uint32_t>(context)}, {S1(0x03F1), 0x80}, {S1(0x0586), 0}, {S1(0x0587), 0x80000},
      {S1(0x03D3), 0x242}, {S1(0x03D4), 0x242}, {S1(0x03D5), 0x242}, {S1(0x03D2), 0x242}, {S1(0x0192), 0x242}, {S1(0x0184), 0x242},
      {S1(0x01C5), 0x242}, {S1(0x0186), 0x242}, {S1(0x0193), 0x242}, {S1(0x0185), 0x242}, {S1(0x021F), 0x242}, {S1(0x0238), 0x242},
      {S1(0x05AC), 0x10}, {S1(0x05AB), 0x7},                                        // 9
      {S1(0x05A0), 0x2004}, {S1(0x053D), 0}, {S1(0x05A0), 0}, {S1(0x056D), 0},      // 10-13
      {S1(0x0540), 0x7}, {S1(0x0541), 0x10},                                        // 15: VCPU_EN, UVD_SYS_INT_EN.UVD_JRBC_EN
      {S1(0x05AF), 2},                                                              // 16
      {S1(0x05A9), 0x1101010C}, {S1(0x05A6), 0}, {S1(0x05AA), 0x20},                // 19: RB_CNTL, WPTR_CNTL, RPTR_ADDR = high >> 2
      {S1(0x0469), static_cast<uint32_t>(kRing)}, {S1(0x0468), 0x80}, {S1(0x05A4), 0}, {S1(0x00D6), 0}, {S1(0x05A5), 0},
      {S1(0x05A9), 0x1100010C},                                                     //     NO_FETCH cleared
      {S1(0x0429), 0}, {S1(0x042A), 0}, {S1(0x0426), static_cast<uint32_t>(kEnc0)}, {S1(0x0427), 0x80}, {S1(0x0428), 1024},
      {S1(0x0424), 0x10}, {S1(0x0425), 0x10}, {S1(0x0421), static_cast<uint32_t>(kEnc1)}, {S1(0x0422), 0x80}, {S1(0x0423), 1024},
  };
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  // No fw_shared on VCN 1.0: the structure is untouched.
  for (uint32_t w : g_shared) CHECK_EQ(w, 0);
}

void test_boot_retry_and_timeout() {
  {
    VcnBench b(k20);
    b.boots_after = 2;   // boots after the second reset pulse
    const AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn20, &b.shared);
    CHECK(b.vcn.start(c) == EngineStatus::Ok);
    // Two attempts of 100 polls (99 waits of 10 ms each) and two pulses of 10 + 10 ms.
    CHECK_EQ(b.time.total_delay_us(), 2 * (99 * 10000 + 20000));
  }
  {
    VcnBench b(k20);
    b.never_boots = true;
    const AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn20, &b.shared);
    CHECK(b.vcn.start(c) == EngineStatus::BootTimeout);
    CHECK_EQ(b.time.total_delay_us(), 10 * (99 * 10000 + 20000));
    // Left in reset with its clock off, not busy, the tiles gated again, no ring programmed.
    CHECK_EQ(b.mmio.peek(S1(0x0260)) & 0x200C, 0x200C);
    CHECK_EQ(b.mmio.peek(S1(0x0258)) & 0x200, 0);
    CHECK_EQ(b.mmio.peek(S1(0x026F)), 0);
    CHECK_EQ(b.mmio.peek(S1(0x0000)), 0xAAAAA);
    CHECK_EQ(b.mmio.peek(S1(0x0004)) & 3, 1);
    CHECK(b.mmio.writes_to(S1(0x0269)).empty());
    CHECK(b.mmio.writes_to(S1(0x0200)).size() == 1);   // VCPU_EN never enabled
  }
  {
    // A PGFSM that never powers up: nothing else is written.
    VcnBench b(k20);
    b.mmio.define(S1(0x0001)).on_read([](uint64_t) { return uint64_t{0}; });
    const AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn20, &b.shared);
    CHECK(b.vcn.start(c) == EngineStatus::PowerTimeout);
    CHECK_EQ(b.mmio.write_count(), 1);
  }
}

void test_stop() {
  {
    VcnBench b(k20);
    b.vcpu_in_reset = false;                 // a running engine
    b.releases = 1;
    b.mmio.poke(S1(0x026F), 2);              // idle
    b.mmio.poke(S1(0x0227), 0x24F);          // every clean bit
    b.mmio.poke(S1(0x0258), 0x200);
    b.mmio.poke(S1(0x0260), 0);
    b.mmio.poke(S1(0x01FD), 0);
    b.mmio.poke(S1(0x01EC), 0x104);
    b.mmio.poke(S1(0x05A6), 0);
    b.mmio.poke(S1(0x0004), 0x102);
    AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn20, &b.shared);
    c.mgcg = true;
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    const std::vector<W> expected = {
        {S1(0x01FD), 0x100},                                     // 3: stall the UMC
        {S1(0x0258), 0},                                         // 4
        {S1(0x0260), 0x2000}, {S1(0x0260), 0x2004}, {S1(0x0260), 0x200C},   // 5: LMI_UMC, LMI, VCPU
        {S1(0x026F), 0},                                         // 6
        {S1(0x01EC), 0x105}, {S1(0x01EC), 0x7FFFF905}, {S1(0x05A6), 0x3FF},   // 7: clock gating on (MGCG)
        {S1(0x0004), 0x101}, {S1(0x0000), 0xAAAAA},              //    tiles off
    };
    CHECK(b.mmio.wrote_exactly(expected));
    if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  }
  {
    // VCN 2.0: an engine that never goes idle refuses the stop and is left running.
    VcnBench b(k20);
    b.mmio.poke(S1(0x026F), 1);
    const AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn20, &b.shared);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK_EQ(b.mmio.write_count(), 0);
    CHECK_EQ(b.time.total_delay_us(), 99999);
    // ... or whose UMC never drains, after the stall.
    VcnBench d(k20);
    d.vcpu_in_reset = false;
    d.releases = 1;
    d.mmio.poke(S1(0x0258), 0x200);
    d.mmio.poke(S1(0x026F), 2);
    d.mmio.poke(S1(0x0227), 0x00F);   // LMI clean, UMC not
    CHECK(d.vcn.stop(c) == EngineStatus::Busy);
    CHECK(d.mmio.wrote_exactly({{S1(0x01FD), 0x100}}));
  }
  {
    // VCN 1.0 goes on through every timeout (as its driver does).
    VcnBench b(k10);
    b.mmio.poke(S1(0x05AF), 1);
    const AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn10, nullptr);
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    CHECK_EQ(b.mmio.peek(S1(0x05A0)) & 0x200C, 0x200C);
    CHECK_EQ(b.mmio.peek(S1(0x05AF)), 0);
    CHECK_EQ(b.mmio.peek(S1(0x0526)) & 0x300000, 0x300000);   // JPEG gates on
    CHECK_EQ(b.mmio.peek(S1(0x00C0)), 0x2AAAAA);
  }
  {
    VcnBench b(k20);
    b.mmio.set_dead(true);
    const AmdVideoVcnConfig c = vcn_config(VcnModel::Vcn20, &b.shared);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    AmdVideoVcnConfig other = c;
    other.model = VcnModel::Vcn30;
    CHECK(b.vcn.stop(other) == EngineStatus::Unsupported);
  }
}

void test_refused_configs() {
  VcnBench b(k20);
  const AmdVideoVcnConfig good = vcn_config(VcnModel::Vcn20, &b.shared);
  CHECK(b.vcn.check(good) == EngineStatus::Ok);
  AmdVideoVcnConfig c = good;
  c.model = VcnModel::Vcn25;
  CHECK(b.vcn.check(c) == EngineStatus::Unsupported);
  c = good;
  c.shared = nullptr;   // VCN 2.0 needs fw_shared
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.ring_bytes = 3000;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.ring = kRing + 0x40;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.encode[1].bytes = 100;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.encode[0].wptr = 1024;   // outside a 4 KiB ring
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.vcpu_buffer = kBuffer + 8;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.vcpu_buffer = UINT64_MAX - 0x1000 + 1;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.psp_load = true;   // the layout still holds the firmware
  c.psp_tmr = 0x100000;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.layout.shared.offset += 8;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  FwShared vcn4;
  CHECK(FwShared::bind(shared_view(), FwSharedKind::Vcn4, &vcn4));
  c = good;
  c.shared = &vcn4;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  // A refused start writes nothing; so does a refused mc_resume.
  c = good;
  c.ring_bytes = 0;
  CHECK(b.vcn.start(c) == EngineStatus::BadConfig);
  CHECK(b.vcn.mc_resume(c) == EngineStatus::BadConfig);
  CHECK_EQ(b.mmio.write_count(), 0);
  CHECK(b.vcn.set_clock_gating(VcnModel::Vcn40, false, true) == EngineStatus::Unsupported);
  // A register space that ends before the engine's registers: RegisterFault, never Ok.
  RegisterModel small{"small", (uint64_t{kBase1} + 0x100) * 4};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{small, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoVcn vcn{regs, time};
  CHECK(vcn.set_clock_gating(VcnModel::Vcn20, false, false) == EngineStatus::RegisterFault);
  CHECK(vcn.mc_resume(good) == EngineStatus::RegisterFault);
}

}  // namespace

int main() {
  test_pgfsm_tables();
  test_pgfsm_sequences();
  test_soc15_wait();
  test_dldo();
  test_vcn20_start_exact();
  test_vcn10_start_exact();
  test_boot_retry_and_timeout();
  test_stop();
  test_refused_configs();
  if (g_failed != 0) {
    printf("AmdVideoVcnTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoVcnTest: all passed\n");
  return 0;
}
