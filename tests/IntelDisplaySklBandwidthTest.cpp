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

// Memory information, latency, bandwidth and SAGV (document 12.9.2, 12.9.4) against a register model with a pcode mailbox that answers
// the memory commands: the DIMM decoders of versions 9 and 11 (16 Gb rule, ranks, symmetric population, undecodable registers), the
// Broxton DUNIT registers, the pcode and MTL global information (type tables, Wa_16030862157, ECC), the QGV point decoders (pcode,
// MTL registers, DG1 MCHBAR), the latency table with every adjustment, the SAGV block time per version, the bandwidth tables computed
// by hand for version 11 and 12 (DDR4, LPDDR4), DG2, Battlemage with and without ECC, the version 30 synthetic point, memory types the
// tables lack, the plane-count group selection of 11 and 12+, the required data rate with the IOMMU, the QGV/PSF choice with and
// without SAGV, the restriction words, and the SAGV control protocols with their failures (Skylake "not controlled", a mailbox
// error, pcode rejecting or never confirming a restriction, the union-before / new-after order).
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBandwidth.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using Pc = IntelDisplaySklPcode;
using Mem = IntelDisplaySklMemory;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, Stepping{}, &info);
  CHECK(ok);
  return info;
}

// The display's register space with a pcode mailbox whose answer comes from `handler` (mbox without READY, data0, data1 in/out;
// returns the mailbox error code).
struct Machine {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  std::function<uint32_t(uint32_t, uint32_t&, uint32_t&)> handler;
  uint32_t transactions = 0;
  Machine() {
    r.define(Pc::kMailbox).on_write([this](uint64_t v) {
      const uint32_t mbox = uint32_t(v);
      if (!(mbox & Pc::kReady)) return;
      ++transactions;
      uint32_t d0 = uint32_t(r.peek(Pc::kData0)), d1 = uint32_t(r.peek(Pc::kData1));
      const uint32_t error = handler ? handler(mbox & ~Pc::kReady, d0, d1) : 1u;
      r.poke(Pc::kData0, d0);
      r.poke(Pc::kData1, d1);
      r.poke(Pc::kMailbox, error & 0xFFu);
    });
  }
};

constexpr uint32_t mad(uint32_t l_size, uint32_t l_width, uint32_t l_ranks, uint32_t s_size, uint32_t s_width, uint32_t s_ranks) {
  return l_size | (l_width << 8) | (l_ranks << 10) | (s_size << 16) | (s_width << 24) | (s_ranks << 26);
}
constexpr uint32_t mad11(uint32_t l_size, uint32_t l_width, uint32_t l_ranks, uint32_t s_size, uint32_t s_width, uint32_t s_ranks) {
  return l_size | (l_width << 7) | (l_ranks << 9) | (s_size << 16) | (s_width << 24) | (s_ranks << 26);
}

void test_dimm_decoders() {
  // Version 9: 16 Gb DIMM of x8 single rank: 8 devices of 2 Gb.
  ChannelInfo ch = decode_mad_dimm(9, mad(2, 0, 0, 0, 0, 0));
  CHECK(ch.l.size_gbit == 16 && ch.l.width == 8 && ch.l.ranks == 1 && ch.l.devices() == 8 && !ch.l.is_16gb());
  CHECK(!ch.s.present() && ch.populated() && ch.ranks == 1 && !ch.is_16gb);
  // 128 Gb on 8 x8 devices: 16 Gb devices.
  ch = decode_mad_dimm(9, mad(16, 0, 0, 0, 0, 0));
  CHECK(ch.l.is_16gb() && ch.is_16gb);
  // A dual-rank DIMM makes the channel dual rank; two single-rank DIMMs too.
  CHECK(decode_mad_dimm(9, mad(4, 1, 1, 0, 0, 0)).ranks == 2);
  ch = decode_mad_dimm(9, mad(4, 1, 0, 4, 1, 0));
  CHECK(ch.ranks == 2 && ch.s.size_gbit == 32 && ch.s.width == 16);
  // The S DIMM's 16 Gb devices count for the channel.
  CHECK(decode_mad_dimm(9, mad(2, 0, 0, 32, 1, 0)).is_16gb);
  // Width code 3 is undefined: no devices, never "16 Gb".
  ch = decode_mad_dimm(9, mad(16, 3, 0, 0, 0, 0));
  CHECK(ch.l.width == 0 && ch.l.devices() == 0 && !ch.l.is_16gb());
  // Nothing populated.
  CHECK(!decode_mad_dimm(9, 0).populated() && decode_mad_dimm(9, 0).ranks == 0);
  // Version 11: 4 Gb units, 2-bit ranks, other positions.
  ch = decode_mad_dimm(11, mad11(4, 1, 1, 8, 2, 3));
  CHECK(ch.l.size_gbit == 16 && ch.l.width == 16 && ch.l.ranks == 2 && ch.s.size_gbit == 32 && ch.s.width == 32 && ch.s.ranks == 4);
  CHECK(ch.ranks == 2);
  CHECK(decode_mad_dimm(11, mad11(0x7F, 0, 0, 0, 0, 0)).l.size_gbit == 508);
  // Version 9 fields do not leak into version 11's.
  CHECK(decode_mad_dimm(9, 1u << 6).l.size_gbit == 0);

  CHECK(decode_mad_inter_channel(0) == DramType::Ddr4 && decode_mad_inter_channel(1) == DramType::Ddr3 &&
        decode_mad_inter_channel(2) == DramType::Lpddr3 && decode_mad_inter_channel(3) == DramType::Lpddr4);
  CHECK(decode_pcode_dram_type(11, 0) == DramType::Ddr4 && decode_pcode_dram_type(11, 3) == DramType::Lpddr4);
  CHECK(decode_pcode_dram_type(11, 4) == DramType::Unknown);
  CHECK(decode_pcode_dram_type(12, 1) == DramType::Ddr5 && decode_pcode_dram_type(12, 2) == DramType::Lpddr5 &&
        decode_pcode_dram_type(12, 5) == DramType::Lpddr3 && decode_pcode_dram_type(13, 6) == DramType::Unknown);
  CHECK(decode_mtl_dram_type(8) == DramType::Gddr && decode_mtl_dram_type(9) == DramType::GddrEcc && decode_mtl_dram_type(3) == DramType::Lpddr4);
  CHECK(decode_mtl_dram_type(7) == DramType::Unknown);

  // Broxton DUNIT.
  CHECK(!decode_bxt_dunit(0xFFFFFFFFu).present);
  const DunitInfo u = decode_bxt_dunit(3u | (1u << 4) | (2u << 6) | (2u << 22));
  CHECK(u.present && u.ranks == 2 && u.width == 16 && u.device_gbit == 8 && u.type == DramType::Lpddr4);
  CHECK(decode_bxt_dunit(4u << 22).type == DramType::Ddr4 && decode_bxt_dunit(2u).ranks == 0 && decode_bxt_dunit(5u << 6).device_gbit == 0);
  CHECK(decode_bxt_dunit(3u << 22).type == DramType::Unknown);
}

void test_point_decoders() {
  const QgvPoint p = decode_pcode_qgv_point(128u | (20u << 16) | (21u << 24), 8u | (40u << 8));
  CHECK(p.dclk_mhz == 2133 && p.t_rp == 20 && p.t_rcd == 21 && p.t_rdpre == 8 && p.t_ras == 40 && p.t_rc == 60);
  CHECK(qgv_dclk_mhz(96) == 1600 && qgv_dclk_mhz(1) == 17 && qgv_dclk_mhz(0) == 0);
  const QgvPoint m = decode_mtl_qgv_point(reg::kMtlDclkMask.place(144) | reg::kMtlTrpMask.place(30) | reg::kMtlTrcdMask.place(31),
                                          reg::kMtlTrdpreMask.place(12) | reg::kMtlTrasMask.place(300));
  CHECK(m.dclk_mhz == 2400 && m.t_rp == 30 && m.t_rcd == 31 && m.t_rdpre == 12 && m.t_ras == 300 && m.t_rc == 330);
  // DG1: ratio 16 at the 100 MHz reference (x6), gear 2 (x2): 192 -> 3200 MHz.
  const QgvPoint g = decode_dg1_qgv_point((16u << 2) | (1u << 10), 1u << 16, 22u | (11u << 11), (23u << 9) | (50u << 1));
  CHECK(g.dclk_mhz == 3200 && g.t_rp == 22 && g.t_rdpre == 11 && g.t_rcd == 23 && g.t_ras == 50 && g.t_rc == 72);
  // 133 MHz reference (x8), gear 1.
  CHECK(decode_dg1_qgv_point(12u << 2, 0, 0, 0).dclk_mhz == 1600);
  CHECK(psf_bandwidth_mbs(32) == 34133 && psf_bandwidth_mbs(0) == 0);
}

void test_read_dram() {
  // Skylake: symmetric DDR4, two channels.
  {
    Machine m;
    m.r.poke(Mem::kMadInterChannel, 0);
    m.r.poke(Mem::kMadDimmCh0, mad(4, 1, 0, 4, 1, 0));
    m.r.poke(Mem::kMadDimmCh1, mad(4, 1, 0, 4, 1, 0));
    const DisplayInfo skl = info_for(0x1916, 9);
    Pc pcode(m.r, m.time);
    Mem mem(m.r, pcode, skl);
    DramInfo d;
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok);
    CHECK(d.valid && d.type == DramType::Ddr4 && d.channels == 2 && d.symmetric && !d.has_16gb_dimms && m.transactions == 0);
    // S differs from L in channel 0: not symmetric.
    m.r.poke(Mem::kMadDimmCh0, mad(4, 1, 0, 2, 1, 0));
    m.r.poke(Mem::kMadDimmCh1, mad(4, 1, 0, 2, 1, 0));
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok && !d.symmetric);
    // One channel only, LPDDR3, 16 Gb devices.
    m.r.poke(Mem::kMadInterChannel, 2);
    m.r.poke(Mem::kMadDimmCh0, mad(16, 0, 0, 0, 0, 0));
    m.r.poke(Mem::kMadDimmCh1, 0);
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok && d.channels == 1 && !d.symmetric && d.has_16gb_dimms && d.type == DramType::Lpddr3);
    // Nothing decodes: 16 Gb DIMMs are assumed, the information is not valid.
    m.r.poke(Mem::kMadDimmCh0, 0);
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok && !d.valid && d.has_16gb_dimms && d.channels == 0);
    // A DIMM with an undefined width cannot be decoded either.
    m.r.poke(Mem::kMadDimmCh0, mad(4, 3, 0, 0, 0, 0));
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok && d.has_16gb_dimms);
    m.r.set_dead(true);
    CHECK(mem.read_dram(&d) == MemoryStatus::DeviceNotAnswering);
  }
  // Broxton: two of the four DUNITs present.
  {
    Machine m;
    const DisplayInfo bxt = info_for(0x5A84, 9);
    for (uint32_t n = 8; n <= 11; ++n) m.r.poke(Mem::bxt_dunit(n), 0xFFFFFFFFu);
    m.r.poke(Mem::bxt_dunit(8), 1u | (2u << 22));
    m.r.poke(Mem::bxt_dunit(10), 1u | (2u << 22));
    Pc pcode(m.r, m.time);
    Mem mem(m.r, pcode, bxt);
    DramInfo d;
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok && d.valid && d.channels == 2 && d.type == DramType::Lpddr4);
    m.r.poke(Mem::bxt_dunit(10), 1u | (4u << 22));   // mixed types
    CHECK(mem.read_dram(&d) == MemoryStatus::Undecodable);
    for (uint32_t n = 8; n <= 11; ++n) m.r.poke(Mem::bxt_dunit(n), 0xFFFFFFFFu);
    CHECK(mem.read_dram(&d) == MemoryStatus::Undecodable);
  }
  // Ice Lake: the type from pcode (version 11 numbering), the 16 Gb rule from the DIMM registers.
  {
    Machine m;
    const DisplayInfo icl = info_for(0x8A52, 11);
    m.r.poke(Mem::kMadDimmCh0, mad11(32, 0, 0, 0, 0, 0));   // 128 Gb on 8 x8 devices
    m.r.poke(Mem::kMadDimmCh1, mad11(32, 0, 0, 0, 0, 0));
    uint32_t seen = 0;
    m.handler = [&](uint32_t mbox, uint32_t& d0, uint32_t&) {
      seen = mbox;
      d0 = 3u | (2u << 4) | (3u << 8);
      return 0u;
    };
    Pc pcode(m.r, m.time);
    Mem mem(m.r, pcode, icl);
    DramInfo d;
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok);
    CHECK(seen == (pcode::kMemSubsystemInfo | pcode::kMemSsReadGlobalInfo));
    CHECK(d.valid && d.type == DramType::Lpddr4 && d.channels == 2 && d.qgv_points == 3 && d.has_16gb_dimms && d.symmetric);
  }
  // Tiger Lake: pcode only; an unknown type, a pcode error.
  {
    Machine m;
    const DisplayInfo tgl = info_for(0x9A49, 12);
    uint32_t type = 2, error = 0;
    m.handler = [&](uint32_t, uint32_t& d0, uint32_t&) {
      d0 = type | (4u << 4) | (3u << 8) | (2u << 12);
      return error;
    };
    Pc pcode(m.r, m.time);
    Mem mem(m.r, pcode, tgl);
    DramInfo d;
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok && d.type == DramType::Lpddr5 && d.channels == 4 && d.qgv_points == 3 && d.psf_points == 2);
    CHECK(m.r.read_count(Mem::kMadDimmCh0) == 0);
    type = 7;
    CHECK(mem.read_dram(&d) == MemoryStatus::Undecodable);
    type = 0, error = 4;
    CHECK(mem.read_dram(&d) == MemoryStatus::PcodeFailed && mem.pcode_status() == PcodeStatus::IllegalSubcommand);
  }
  // DG2 reads nothing.
  {
    Machine m;
    Pc pcode(m.r, m.time);
    Mem mem(m.r, pcode, info_for(0x56A0, 13));
    DramInfo d;
    d.valid = true;
    CHECK(mem.read_dram(&d) == MemoryStatus::Ok && !d.valid && m.r.accesses().empty());
  }
  // Meteor Lake and Nova Lake registers.
  {
    Machine m;
    Pc pcode(m.r, m.time);
    m.r.poke(reg::kMtlMemSsInfoGlobal, 1u | (4u << 4) | (2u << 8) | (1u << 12));
    Mem mtl(m.r, pcode, info_for(0x7D41, 14));
    DramInfo d;
    CHECK(mtl.read_dram(&d) == MemoryStatus::Ok && d.type == DramType::Ddr5 && d.channels == 4 && d.qgv_points == 2 && !d.ecc_impacts_bandwidth);
    m.r.poke(reg::kMtlMemSsInfoGlobal, 3u | (15u << 4) | (4u << 8) | (1u << 12));
    Mem nvl(m.r, pcode, info_for(0xD750, 35));
    CHECK(nvl.read_dram(&d) == MemoryStatus::Ok && d.channels == 16 && d.ecc_impacts_bandwidth);
    CHECK(mtl.read_dram(&d) == MemoryStatus::Ok && d.channels == 15);
    m.r.poke(reg::kMtlMemSsInfoGlobal, 0xCu);
    CHECK(mtl.read_dram(&d) == MemoryStatus::Undecodable);
    m.r.set_dead(true);
    CHECK(mtl.read_dram(&d) == MemoryStatus::DeviceNotAnswering);
  }
}

void test_read_points() {
  // Tiger Lake: three points over pcode, each with its index in the mailbox.
  {
    Machine m;
    uint32_t last = 0;
    bool zero_clock = false;
    m.handler = [&](uint32_t mbox, uint32_t& d0, uint32_t& d1) {
      last = mbox;
      const uint32_t point = (mbox >> 16) & 0xFFu;
      if ((mbox & 0xFFFFu) == (pcode::kMemSubsystemInfo | (1u << 8))) {
        d0 = (zero_clock ? 0u : 96u + 16u * point) | (20u << 16) | (20u << 24);
        d1 = 8u | (40u << 8);
      } else if ((mbox & 0xFFFFu) == (pcode::kMemSubsystemInfo | pcode::kMemSsReadPsfGvInfo)) {
        d0 = 32u | (40u << 8) | (48u << 16);
      }
      return 0u;
    };
    Pc pcode(m.r, m.time);
    Mem mem(m.r, pcode, info_for(0x9A49, 12));
    QgvPoint points[kMaxQgvPoints];
    CHECK(mem.read_qgv_points(3, points) == MemoryStatus::Ok);
    CHECK(points[0].dclk_mhz == 1600 && points[1].dclk_mhz == 1867 && points[2].dclk_mhz == 2133 && points[2].t_rc == 60);
    CHECK(last == (pcode::kMemSubsystemInfo | pcode::mem_ss_read_qgv_point(2)));
    CHECK(mem.read_qgv_points(9, points) == MemoryStatus::OutOfRange);
    uint8_t psf[kMaxPsfPoints] = {};
    CHECK(mem.read_psf_points(3, psf) == MemoryStatus::Ok && psf[0] == 32 && psf[1] == 40 && psf[2] == 48);
    CHECK(mem.read_psf_points(4, psf) == MemoryStatus::OutOfRange);
    const uint32_t before = m.transactions;
    CHECK(mem.read_psf_points(0, psf) == MemoryStatus::Ok && m.transactions == before);
    zero_clock = true;
    CHECK(mem.read_qgv_points(1, points) == MemoryStatus::Undecodable);
  }
  // Meteor Lake: the LOW/HIGH register pairs; up to 15 points.
  {
    Machine m;
    Pc pcode(m.r, m.time);
    Mem mem(m.r, pcode, info_for(0x7D41, 14));
    for (uint32_t i = 0; i < 10; ++i) {
      m.r.poke(reg::MtlMemSsInfoQgvPointLow(i), reg::kMtlDclkMask.place(100 + i) | reg::kMtlTrpMask.place(i));
      m.r.poke(reg::MtlMemSsInfoQgvPointHigh(i), reg::kMtlTrasMask.place(2 * i));
    }
    QgvPoint points[kMaxQgvPoints];
    CHECK(mem.read_qgv_points(10, points) == MemoryStatus::Ok && points[9].dclk_mhz == qgv_dclk_mhz(109) && points[9].t_rc == 27);
    uint8_t psf[kMaxPsfPoints];
    CHECK(mem.read_psf_points(1, psf) == MemoryStatus::NotSupported);
  }
  // DG1: one point from MCHBAR; DG2 and Skylake have none.
  {
    Machine m;
    Pc pcode(m.r, m.time);
    m.r.poke(Mem::kDg1SaPerfStatus, (16u << 2) | (1u << 10));
    m.r.poke(Mem::kDg1McBiosData, 1u << 16);
    Mem dg1(m.r, pcode, info_for(0x4905, 12));
    QgvPoint points[kMaxQgvPoints];
    CHECK(dg1.read_qgv_points(1, points) == MemoryStatus::Ok && points[0].dclk_mhz == 3200 && m.transactions == 0);
    m.r.poke(Mem::kDg1SaPerfStatus, 0);
    CHECK(dg1.read_qgv_points(1, points) == MemoryStatus::Undecodable);
    Mem dg2(m.r, pcode, info_for(0x56A0, 13)), skl(m.r, pcode, info_for(0x1916, 9));
    CHECK(dg2.read_qgv_points(1, points) == MemoryStatus::NotSupported && skl.read_qgv_points(1, points) == MemoryStatus::NotSupported);
  }
}

void test_latency() {
  // Version 9 pcode: two reads, data 0 then 1, one byte per level.
  {
    Machine m;
    uint32_t calls = 0;
    m.handler = [&](uint32_t mbox, uint32_t& d0, uint32_t&) {
      CHECK(mbox == pcode::kReadMemLatency);
      d0 = d0 == 0 ? (0u | (5u << 8) | (6u << 16) | (7u << 24)) : (10u | (20u << 8) | (30u << 16) | (40u << 24));
      ++calls;
      return 0u;
    };
    const DisplayInfo skl = info_for(0x1916, 9);
    Pc pcode(m.r, m.time);
    Mem mem(m.r, pcode, skl);
    WmLatency t;
    CHECK(mem.read_latency(&t) == MemoryStatus::Ok && calls == 2 && t.levels == 8);
    CHECK(t.us[0] == 0 && t.us[1] == 5 && t.us[3] == 7 && t.us[4] == 10 && t.us[7] == 40);
    DramInfo dram;
    finish_latency(skl, dram, &t);
    // Level 0 read 0: the read latency (2 µs) goes on level 0 and every non-zero level.
    CHECK(t.us[0] == 2 && t.us[1] == 7 && t.us[7] == 42);
    // With 16 Gb DIMMs one more microsecond.
    WmLatency u;
    CHECK(mem.read_latency(&u) == MemoryStatus::Ok);
    dram.has_16gb_dimms = true;
    finish_latency(skl, dram, &u);
    CHECK(u.us[0] == 3 && u.us[1] == 8 && u.us[7] == 43);
    // Not on Broxton.
    WmLatency b = WmLatency{{0, 5, 6, 7, 10, 20, 30, 40}, 8};
    finish_latency(info_for(0x5A84, 9), dram, &b);
    CHECK(b.us[0] == 2 && b.us[1] == 7);
    m.handler = [](uint32_t, uint32_t&, uint32_t&) { return 1u; };
    CHECK(mem.read_latency(&u) == MemoryStatus::PcodeFailed && mem.pcode_status() == PcodeStatus::IllegalCommand);
  }
  // A zero level zeroes the levels above; the table is made monotonic; level 0 non-zero gets no read latency.
  {
    const DisplayInfo tgl = info_for(0x9A49, 12);
    WmLatency t = WmLatency{{4, 9, 7, 0, 30, 40, 50, 60}, 8};
    finish_latency(tgl, DramInfo{}, &t);
    CHECK(t.us[0] == 4 && t.us[1] == 9 && t.us[2] == 9 && t.us[3] == 0 && t.us[4] == 0 && t.us[7] == 0);
    CHECK(t.max_from(1) == 9 && t.max_from(3) == 0);
    WmLatency z = WmLatency{{0, 9, 12, 14, 0, 0, 0, 0}, 8};
    finish_latency(tgl, DramInfo{}, &z);
    CHECK(z.us[0] == 3 && z.us[1] == 12 && z.us[3] == 17 && z.us[4] == 0);
    // Version 11 with 16 Gb DIMMs.
    WmLatency i = WmLatency{{0, 9, 0, 0, 0, 0, 0, 0}, 8};
    DramInfo d16;
    d16.has_16gb_dimms = true;
    finish_latency(info_for(0x8A52, 11), d16, &i);
    CHECK(i.us[0] == 3 && i.us[1] == 12 && i.us[2] == 0);
    // Not on version 12.
    WmLatency j = WmLatency{{0, 9, 0, 0, 0, 0, 0, 0}, 8};
    finish_latency(tgl, d16, &j);
    CHECK(j.us[0] == 3 && j.us[1] == 12);
  }
  // DG2 doubles; version 35 forces level 0 to 0 (and then gets the 6 µs read latency); 14+ have six levels.
  {
    WmLatency d = WmLatency{{2, 4, 6, 8, 10, 12, 14, 16}, 8};
    finish_latency(info_for(0x56A0, 13), DramInfo{}, &d);
    CHECK(d.us[0] == 4 && d.us[7] == 32 && d.levels == 8);
    WmLatency n = WmLatency{{2, 4, 6, 8, 10, 12, 77, 77}, 8};
    finish_latency(info_for(0xD750, 35), DramInfo{}, &n);
    CHECK(n.levels == 6 && n.us[0] == 6 && n.us[1] == 10 && n.us[5] == 18 && n.us[6] == 0 && n.us[7] == 0);
  }
  // Meteor Lake registers: even level low, odd level high.
  {
    Machine m;
    Pc pcode(m.r, m.time);
    m.r.poke(reg::kMtlLatencyLp0Lp1, 3u | (11u << 16));
    m.r.poke(reg::kMtlLatencyLp2Lp3, 22u | (33u << 16));
    m.r.poke(reg::kMtlLatencyLp4Lp5, 0x1FFFu | (55u << 16));
    Mem mem(m.r, pcode, info_for(0x7D41, 14));
    WmLatency t;
    CHECK(mem.read_latency(&t) == MemoryStatus::Ok && t.levels == 6 && t.us[0] == 3 && t.us[1] == 11 && t.us[3] == 33 && t.us[4] == 0x1FFF &&
          t.us[5] == 55 && m.transactions == 0);
    m.r.set_dead(true);
    CHECK(mem.read_latency(&t) == MemoryStatus::DeviceNotAnswering);
  }
}

void test_sagv_block_time() {
  Machine m;
  Pc pcode(m.r, m.time);
  uint16_t us = 0;
  CHECK(Mem(m.r, pcode, info_for(0x1916, 9)).read_sagv_block_time(&us) == MemoryStatus::Ok && us == 30);
  CHECK(Mem(m.r, pcode, info_for(0x3184, 10)).read_sagv_block_time(&us) == MemoryStatus::Ok && us == 0);   // Gemini Lake
  CHECK(Mem(m.r, pcode, info_for(0x5A84, 9)).read_sagv_block_time(&us) == MemoryStatus::Ok && us == 0);    // Broxton
  CHECK(Mem(m.r, pcode, info_for(0x8A52, 11)).read_sagv_block_time(&us) == MemoryStatus::Ok && us == 10);
  m.handler = [](uint32_t mbox, uint32_t& d0, uint32_t&) {
    d0 = mbox == pcode::kReadSagvBlockTimeUs ? 21u : 0u;
    return 0u;
  };
  CHECK(Mem(m.r, pcode, info_for(0x9A49, 12)).read_sagv_block_time(&us) == MemoryStatus::Ok && us == 21);
  m.r.poke(reg::kMtlLatencySagv, 0xE000u | 13u);
  CHECK(Mem(m.r, pcode, info_for(0x7D41, 14)).read_sagv_block_time(&us) == MemoryStatus::Ok && us == 13);
  m.handler = [](uint32_t, uint32_t&, uint32_t&) { return 2u; };
  CHECK(Mem(m.r, pcode, info_for(0x46A6, 13)).read_sagv_block_time(&us) == MemoryStatus::PcodeFailed);
}

DramInfo dram(DramType type, uint8_t channels) {
  DramInfo d;
  d.type = type;
  d.channels = channels;
  d.valid = true;
  return d;
}

void test_bandwidth_tables() {
  const DisplayInfo tgl = info_for(0x9A49, 12), icl = info_for(0x8A52, 11);
  // Tiger Lake DDR4, two channels, one point of 1600 MHz (tRP/tRCD 22, tRDPRE 12, tRAS 52): worked through 12.9.4 by hand.
  const QgvPoint ddr4[1] = {QgvPoint{1600, 22, 22, 12, 52, 74}};
  BwTable t;
  CHECK(build_bw_table(tgl, dram(DramType::Ddr4, 2), ddr4, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.limited && t.points == 1 && t.real_points == 1 && t.peak[0] == 25600);
  CHECK(t.num_planes[0] == kBwNoPlaneLimit && t.num_planes[1] == 1 && t.num_planes[2] == 0 && t.num_planes[5] == 0);
  CHECK(t.derated[0][0] == 6582 && t.derated[1][0] == 8378 && t.derated[2][0] == 9700 && t.derated[3][0] == 10531 &&
        t.derated[4][0] == 11003 && t.derated[5][0] == 11255);
  CHECK(bw_available(tgl, t, 2, 0) == 6582 && bw_available(tgl, t, 1, 0) == 8378 && bw_available(tgl, t, 0, 0) == 11255);
  CHECK(bw_available(tgl, t, 1, 1) == 0);
  // LPDDR4 with 4 channels reported: x2, capped at 8, de-interleave kept; the derated bandwidth meets the 60 % cap.
  const QgvPoint lp[1] = {QgvPoint{2133, 20, 20, 8, 40, 60}};
  CHECK(build_bw_table(tgl, dram(DramType::Lpddr4, 4), lp, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.num_planes[1] == 3 && t.num_planes[2] == 0 && t.derated[0][0] == 20476 && t.derated[1][0] == 20476 && t.peak[0] == 34128);
  CHECK(bw_available(tgl, t, 3, 0) == 20476 && bw_available(tgl, t, 4, 0) == 20476);
  // Ice Lake DDR4: the version 11 caps and group rule.
  CHECK(build_bw_table(icl, dram(DramType::Ddr4, 2), ddr4, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.num_planes[0] == 4 && t.num_planes[1] == 2 && t.num_planes[2] == 1 && t.num_planes[3] == 1 && t.num_planes[5] == 1);
  CHECK(t.derated[0][0] == 4981 && t.derated[1][0] == 8776 && t.derated[2][0] == 12711 && t.derated[3][0] == 15360 && t.derated[5][0] == 15360);
  CHECK(bw_available(icl, t, 3, 0) == 8776 && bw_available(icl, t, 1, 0) == 12711 && bw_available(icl, t, 5, 0) == 4981);
  CHECK(bw_available(icl, t, 0, 0) == 12711);
  // PSF points.
  const uint8_t psf[2] = {32, 48};
  CHECK(build_bw_table(info_for(0x4680, 12), dram(DramType::Ddr4, 2), ddr4, psf, &t) == BandwidthStatus::Ok);
  CHECK(t.psf_points == 2 && t.psf_bw[0] == 34133 && t.psf_bw[1] == 51200);
  // DG2: one fixed point; G11 lower.
  CHECK(build_bw_table(info_for(0x56A0, 13), DramInfo{}, ArrayView<const QgvPoint>(), ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.points == 1 && bw_available(info_for(0x56A0, 13), t, 7, 0) == 50000);
  CHECK(build_bw_table(info_for(0x56A5, 13), DramInfo{}, ArrayView<const QgvPoint>(), ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(bw_available(info_for(0x56A5, 13), t, 1, 0) == 38000);
  // Battlemage: per point, 30 % derating (45 % with ECC), capped at 60 % of the peak.
  const DisplayInfo bmg = info_for(0xE20B, 14, 1);
  const QgvPoint gddr[2] = {QgvPoint{2000, 0, 0, 0, 0, 0}, QgvPoint{1000, 0, 0, 0, 0, 0}};
  CHECK(build_bw_table(bmg, dram(DramType::Gddr, 8), gddr, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.peak[0] == 64000 && t.peak[1] == 32000 && t.derated[0][0] == 38400 && t.derated[5][1] == 22400 && bw_available(bmg, t, 9, 1) == 22400);
  CHECK(build_bw_table(bmg, dram(DramType::GddrEcc, 8), gddr, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.derated[0][0] == 35200 && t.derated[0][1] == 17600);
  // Version 30: a synthetic point with 2-7 real points, none with 1.
  const DisplayInfo ptl = info_for(0xB080, 30);
  const QgvPoint three[3] = {QgvPoint{1600, 22, 22, 12, 52, 74}, QgvPoint{2133, 22, 22, 12, 52, 74}, QgvPoint{3200, 22, 22, 12, 52, 74}};
  CHECK(build_bw_table(ptl, dram(DramType::Lpddr5, 8), three, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.points == 4 && t.real_points == 3 && t.peak[3] == kBwPeakThresholdMbs && t.derated[0][3] == kBwPeakThresholdMbs &&
        t.derated[5][3] == kBwPeakThresholdMbs);
  CHECK(build_bw_table(ptl, dram(DramType::Lpddr5, 8), ArrayView<const QgvPoint>(three, 1), ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.points == 1);
  // Meteor Lake uses the 14+ memory table (LPDDR5 t_bl 16, 8 channels, width 16, de-interleave 4): peak per point.
  CHECK(build_bw_table(info_for(0x7D41, 14), dram(DramType::Lpddr5, 8), three, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Ok);
  CHECK(t.points == 3 && t.peak[2] == 8u * 2u * 3200u);
  // Not in the tables: no limits.
  CHECK(build_bw_table(tgl, dram(DramType::Ddr3, 2), ddr4, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Unlimited && !t.limited);
  CHECK(build_bw_table(tgl, DramInfo{}, ddr4, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Unlimited);
  CHECK(build_bw_table(tgl, dram(DramType::Ddr4, 2), ArrayView<const QgvPoint>(), ArrayView<const uint8_t>(), &t) == BandwidthStatus::Unlimited);
  const QgvPoint zero[1] = {QgvPoint{}};
  CHECK(build_bw_table(tgl, dram(DramType::Ddr4, 2), zero, ArrayView<const uint8_t>(), &t) == BandwidthStatus::Unlimited);
  CHECK(build_bw_table(info_for(0x1916, 9), dram(DramType::Ddr4, 2), ddr4, ArrayView<const uint8_t>(), &t) == BandwidthStatus::NotSupported);

  BwSocParams soc;
  CHECK(bw_soc_params(info_for(0x46A6, 13), DramType::Ddr5, &soc) && soc.deprogbwlimit_gbs == 38 && soc.derating == 20 && soc.deburst == 16);
  CHECK(bw_soc_params(info_for(0xFD80, 30, 2), DramType::Lpddr5, &soc) && soc.deprogbwlimit_gbs == 22 && soc.deburst == 32);
  CHECK(bw_soc_params(info_for(0x4C8A, 12), DramType::Ddr4, &soc) && soc.deprogbwlimit_gbs == 20 && soc.deburst == 8 && soc.displayrtids == 128);
  CHECK(!bw_soc_params(info_for(0x1916, 9), DramType::Ddr4, &soc));
  BwMemParams mem;
  CHECK(bw_mem_params(info_for(0x4C8A, 12), DramType::Lpddr4, &mem) && mem.t_bl == 8 && mem.max_channels == 4 && mem.channel_width == 32);
  CHECK(bw_mem_params(info_for(0xD750, 35), DramType::Lpddr5, &mem) && mem.max_channels == 16);
  CHECK(bw_mem_params(tgl, DramType::Ddr5, &mem) && mem.t_bl == 16 && mem.deinterleave == 1);
  CHECK(!bw_mem_params(info_for(0x7D41, 14), DramType::Ddr3, &mem));
}

void test_required_and_choice() {
  const DisplayInfo tgl = info_for(0x9A49, 12), adlp = info_for(0x46A6, 13), mtl = info_for(0x7D41, 14);
  const PlaneDataRate planes[2] = {{594000, 4}, {594000, 4}};
  CHECK(bw_required_mbs(tgl, planes, false) == 4752 && bw_required_mbs(tgl, planes, true) == 4752);
  CHECK(bw_required_mbs(adlp, planes, true) == 4990);
  const PlaneDataRate odd[1] = {{1001, 1}};
  CHECK(bw_required_mbs(tgl, odd, false) == 2);

  BwTable t;
  t.limited = true;
  t.points = t.real_points = 2;
  for (uint32_t g = 0; g < kBwGroups; ++g) t.num_planes[g] = kBwNoPlaneLimit, t.derated[g][0] = 5000, t.derated[g][1] = 9000;
  t.peak[0] = 12000, t.peak[1] = 20000;
  t.psf_points = 1;
  t.psf_bw[0] = 6000;
  QgvChoice c;
  CHECK(choose_points(tgl, t, 4000, 2, true, &c) == BandwidthStatus::Ok && c.qgv_allowed == 3 && c.psf_allowed == 1);
  CHECK(qgv_restriction(t, c) == 0);
  CHECK(choose_points(tgl, t, 8000, 2, true, &c) == BandwidthStatus::NoPoint);   // no PSF point fits
  t.psf_points = 0;
  CHECK(choose_points(tgl, t, 8000, 2, true, &c) == BandwidthStatus::Ok && c.qgv_allowed == 2 && qgv_restriction(t, c) == 1);
  CHECK(choose_points(tgl, t, 4000, 2, false, &c) == BandwidthStatus::Ok && c.qgv_allowed == 2);   // SAGV off: one point
  CHECK(choose_points(tgl, t, 10000, 2, true, &c) == BandwidthStatus::NoPoint);
  t.psf_points = 2;
  t.psf_bw[0] = 7000, t.psf_bw[1] = 7000;
  CHECK(choose_points(tgl, t, 6500, 1, true, &c) == BandwidthStatus::Ok && c.psf_allowed == 3 && qgv_restriction(t, c) == 1);
  CHECK(qgv_restriction_sagv_off(tgl, t) == 1u);   // QGV 0 masked, both equal PSF points kept
  t.psf_bw[1] = 8000;
  CHECK(qgv_restriction_sagv_off(tgl, t) == (1u | (1u << 8)));
  // No information: everything allowed.
  BwTable none;
  none.points = 3, none.psf_points = 1;
  CHECK(choose_points(tgl, none, 99999, 1, false, &c) == BandwidthStatus::Ok && c.qgv_allowed == 7 && c.psf_allowed == 1 &&
        qgv_restriction(none, c) == 0);
  // Version 14+: the lowest fitting bandwidth's peak / 100; SAGV off or no information blocks SAGV.
  t.psf_points = 0;
  CHECK(choose_points(mtl, t, 4000, 2, true, &c) == BandwidthStatus::Ok && c.pm_demand_bw == 120);
  CHECK(choose_points(mtl, t, 6000, 2, true, &c) == BandwidthStatus::Ok && c.pm_demand_bw == 200);
  CHECK(choose_points(mtl, t, 6000, 2, false, &c) == BandwidthStatus::Ok && c.pm_demand_bw == 0xFFFF);
  CHECK(choose_points(mtl, t, 10000, 2, true, &c) == BandwidthStatus::NoPoint);
  CHECK(choose_points(mtl, none, 1, 1, true, &c) == BandwidthStatus::Ok && c.pm_demand_bw == 0xFFFF);
  CHECK(choose_points(info_for(0x1916, 9), t, 1, 1, true, &c) == BandwidthStatus::NotSupported);
}

void test_sagv_control_9() {
  // Kaby Lake: enable writes 3; disable repeats 0 until bit 0 comes back.
  {
    Machine m;
    uint32_t disable_tries = 0, enables = 0;
    m.handler = [&](uint32_t mbox, uint32_t& d0, uint32_t&) {
      if (mbox != pcode::kSagvControl) return 1u;
      if (d0 == pcode::kSagvEnable) ++enables, d0 = 0;
      else if (d0 == pcode::kSagvDisable) d0 = ++disable_tries >= 3 ? pcode::kSagvIsDisabled : 0u;
      return 0u;
    };
    IntelDisplaySklPcode pcode(m.r, m.time);
    IntelDisplaySklSagv sagv(pcode, m.time, info_for(0x5916, 9));
    CHECK(sagv.pre_commit(true) == BandwidthStatus::Ok && m.transactions == 0);
    CHECK(sagv.post_commit(true) == BandwidthStatus::Ok && enables == 1 && sagv.state() == IntelDisplaySklSagv::State::Enabled);
    CHECK(sagv.enable() == BandwidthStatus::Ok && enables == 1);   // already on
    CHECK(sagv.pre_commit(false) == BandwidthStatus::Ok && disable_tries == 3 && sagv.state() == IntelDisplaySklSagv::State::Disabled);
    CHECK(sagv.post_commit(false) == BandwidthStatus::Ok && enables == 1);
    // A mailbox error on Kaby Lake is a failure.
    m.handler = [](uint32_t, uint32_t&, uint32_t&) { return 1u; };
    CHECK(sagv.enable() == BandwidthStatus::PcodeFailed && sagv.pcode_status() == PcodeStatus::IllegalCommand);
    // A disable that is never acknowledged.
    m.handler = [](uint32_t, uint32_t& d0, uint32_t&) { d0 = 0; return 0u; };
    IntelDisplaySklSagv fresh(pcode, m.time, info_for(0x5916, 9));
    CHECK(fresh.disable() == BandwidthStatus::PcodeFailed && fresh.pcode_status() == PcodeStatus::NotAcknowledged &&
          fresh.state() == IntelDisplaySklSagv::State::Unknown);
  }
  // Skylake firmware that does not control SAGV: stop trying.
  {
    Machine m;
    m.handler = [](uint32_t, uint32_t&, uint32_t&) { return 1u; };
    IntelDisplaySklPcode pcode(m.r, m.time);
    IntelDisplaySklSagv sagv(pcode, m.time, info_for(0x1916, 9));
    CHECK(sagv.disable() == BandwidthStatus::Ok && sagv.state() == IntelDisplaySklSagv::State::NotControlled);
    const uint32_t before = m.transactions;
    CHECK(sagv.enable() == BandwidthStatus::Ok && sagv.disable() == BandwidthStatus::Ok && m.transactions == before);
  }
  // No SAGV on Broxton; the 9/10 protocol does not exist on 11+.
  {
    Machine m;
    IntelDisplaySklPcode pcode(m.r, m.time);
    IntelDisplaySklSagv bxt(pcode, m.time, info_for(0x5A84, 9)), tgl(pcode, m.time, info_for(0x9A49, 12));
    CHECK(bxt.enable() == BandwidthStatus::NotSupported && tgl.disable() == BandwidthStatus::NotSupported && m.transactions == 0);
    CHECK(bxt.restrict_points(1) == BandwidthStatus::NotSupported);
  }
}

void test_qgv_restriction() {
  Machine m;
  uint32_t polls_left = 0, verdict = 0;
  std::vector<uint32_t> sent;
  m.handler = [&](uint32_t mbox, uint32_t& d0, uint32_t&) {
    if (mbox != pcode::kSagvDeMemSsConfig) return 1u;
    sent.push_back(d0);
    if (polls_left) --polls_left, d0 = reg::kIclPcodeRepQgvPoll | reg::kAdlsPcodeRepPsfPoll;
    else d0 = verdict;
    return 0u;
  };
  IntelDisplaySklPcode pcode(m.r, m.time);
  IntelDisplaySklSagv sagv(pcode, m.time, info_for(0x4680, 12));
  polls_left = 2;
  CHECK(sagv.restrict_points(0x105) == BandwidthStatus::Ok && sent.size() == 3 && sent[2] == 0x105 && sagv.restriction() == 0x105);
  // Union before the update, new restriction alone after it.
  sent.clear();
  CHECK(sagv.pre_update(0x002) == BandwidthStatus::Ok && sent.size() == 1 && sent[0] == 0x107);
  CHECK(sagv.post_update(0x002) == BandwidthStatus::Ok && sent.size() == 2 && sent[1] == 0x002 && sagv.restriction() == 0x002);
  CHECK(sagv.pre_update(0x002) == BandwidthStatus::Ok && sagv.post_update(0x002) == BandwidthStatus::Ok && sent.size() == 2);
  // Rejected (QGV field 2 or PSF field 2).
  verdict = reg::kIclPcodeRepQgvRejected;
  CHECK(sagv.restrict_points(0x1) == BandwidthStatus::Rejected && sagv.restriction() == 0x002);
  verdict = reg::kAdlsPcodeRepPsfRejected;
  CHECK(sagv.restrict_points(0x1) == BandwidthStatus::Rejected);
  // "Poll again" for longer than 1 ms.
  verdict = 0;
  polls_left = 1000000;
  const uint64_t t0 = m.time.now_us();
  CHECK(sagv.restrict_points(0x1) == BandwidthStatus::TimedOut && m.time.now_us() - t0 >= IntelDisplaySklSagv::kRestrictTimeoutUs);
  polls_left = 0;
  // A mailbox error.
  m.handler = [](uint32_t, uint32_t&, uint32_t&) { return 3u; };
  CHECK(sagv.restrict_points(0x1) == BandwidthStatus::PcodeFailed && sagv.pcode_status() == PcodeStatus::IllegalData);
  IntelDisplaySklSagv mtl(pcode, m.time, info_for(0x7D41, 14));
  CHECK(mtl.restrict_points(0) == BandwidthStatus::NotSupported);
}

}  // namespace

int main() {
  test_dimm_decoders();
  test_point_decoders();
  test_read_dram();
  test_read_points();
  test_latency();
  test_sagv_block_time();
  test_bandwidth_tables();
  test_required_and_choice();
  test_sagv_control_9();
  test_qgv_restriction();
  CHECK(bandwidth_status_name(BandwidthStatus::Rejected)[0] != '?' && memory_status_name(MemoryStatus::OutOfRange)[0] != '?');
  if (g_failed) {
    printf("IntelDisplaySklBandwidthTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklBandwidthTest: all passed\n");
  return 0;
}
