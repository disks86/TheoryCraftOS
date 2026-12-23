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

// Host test of the VCN 4.0 / 4.0.5 / 5.0 / 5.3 bring-up (AmdVideoVcn4) against docs/Hardware/AMD/VideoCodecs.md sections 7.6 to 7.8, 9.2,
// 15.1 to 15.4 and VideoCodecs.Sequences.md section 4: the exact register writes of the VCN 4.0 start and stop worked out by hand from the
// register tables, the SRAM records of the VCN 4.0 DPG start (with RAS) and the 5.0 one (no clock gating, MPC or RAS), the unified ring
// inside the fw_shared ring-reset handshake, the doorbell order, BLK_RST boot retries and the boot timeout with nothing left running, the
// DPG pause and the three DPG stops, refused stops, PSP refusals (SRAM image, 5.3 security level), a dead device and refused configurations.
#include <stdio.h>
#include <vector>
#include "FakeAmdVideoPsp.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn4.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Segment 1 (VCN) at dword 0x7E00 (byte 0x1F800, the start of the always-on DPG window); segment 0 at 0.
constexpr uint32_t kBase1 = 0x7E00;
const uint32_t kBases[2] = {0, kBase1};
constexpr uint64_t S1(uint32_t dword) { return (uint64_t{kBase1} + dword) * 4; }
// DPG internal offsets by hand: always-on window from byte 0x1F800 (IP 0x30000, dword 0xC000), video window from 0x1FB00 on VCN 4.0 / 4.0.5
// (segment dword 0xC0) and 0x1FC00 on VCN 5.0 (dword 0x100), IP 0.
constexpr uint32_t i40(uint32_t d) { return d >= 0xC0 ? d - 0xC0 : 0xC000 + d; }
constexpr uint32_t i50(uint32_t d) { return d >= 0x100 ? d - 0x100 : 0xC000 + d; }

// Register dwords of one generation (segment 1).
struct Offsets {
  uint32_t pg_config, pg_status, power, status, cgc_ctrl, cgc_gate, suvd_gate, suvd_ctrl, vcpu_cntl, mastint, lmi_ctrl, lmi_ctrl2, lmi_status,
      soft_reset, rb_arb, rb1_db, rb_enable, rb_lo, rb_hi, rb_size, rb_rptr, rb_wptr, dpg_pause;
};
constexpr Offsets k40{0x0000, 0x0001, 0x0002, 0x0143, 0x00C2, 0x00C1, 0x00C4, 0x00C6, 0x0196, 0x00E1, 0x02B0, 0x02AE, 0x02B1,
                      0x0147, 0x0106, 0x0072, 0x0085, 0x00EA, 0x00EB, 0x00EC, 0x00AC, 0x00AD, 0x0014};
constexpr Offsets k405{0x0064, 0x0065, 0x0002, 0x0143, 0x00C2, 0x00C1, 0x00C4, 0x00C6, 0x0196, 0x00E1, 0x02B0, 0x02AE, 0x02B1,
                       0x0147, 0x0106, 0x0072, 0x0085, 0x00EA, 0x00EB, 0x00EC, 0x00AC, 0x00AD, 0x0014};
constexpr Offsets k50{0x0000, 0x0001, 0x0002, 0x0183, 0, 0, 0, 0, 0x01D6, 0x0121, 0x0330, 0x032E, 0x0331,
                      0x0187, 0x0146, 0x0072, 0x0085, 0x012A, 0x012B, 0x012C, 0x00AC, 0x00AD, 0x0014};

alignas(8) uint32_t g_shared[1024];
ByteView shared_view() { return ByteView(reinterpret_cast<uint8_t*>(g_shared), sizeof(g_shared)); }

constexpr uint32_t kBlkRst = 1u << 28, kClkEn = 1u << 9, kVcpuDis = 1u << 3;

struct Bench {
  const Offsets& o;
  bool pgfsm;   // VCN 4.0 (PGFSM) or the DLDO islands
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoVcn4 vcn{regs, time};
  FwShared shared;
  uint32_t releases = 0, boots_after = 0;
  bool never_boots = false, vcpu_reset = true;
  uint8_t mode_at_wptr = 0xFF, mode_at_enable = 0xFF;
  bool doorbell_before_base = false;

  Bench(const Offsets& offsets, bool pgfsm_tiles, FwSharedKind kind) : o(offsets), pgfsm(pgfsm_tiles) {
    for (uint32_t& w : g_shared) w = 0;
    if (!FwShared::bind(shared_view(), kind, &shared)) printf("bind failed\n");
    if (pgfsm) {
      // The PGFSM status follows the config (a field written 2 reads 2, anything else 0).
      mmio.define(S1(o.pg_config)).on_write([this](uint64_t v) {
        uint64_t s = 0;
        for (uint32_t shift = 0; shift < 32; shift += 2) {
          if (((v >> shift) & 3) == 2) s |= uint64_t{2} << shift;
        }
        mmio.poke(S1(o.pg_status), s);
      });
    } else {
      // Each DLDO island's status bit follows the last config written for it (2 = off sets the bit).
      mmio.define(S1(o.pg_config)).on_write([this](uint64_t v) {
        uint64_t s = mmio.peek(S1(o.pg_status));
        for (uint32_t island = 0; island < 6; ++island) {
          const uint64_t field = (v >> (2 + 2 * island)) & 3;
          if (field == 2) s |= uint64_t{1} << (1 + island);
          if (field == 1) s &= ~(uint64_t{1} << (1 + island));
        }
        mmio.poke(S1(o.pg_status), s);
      });
    }
    // The VCPU runs once BLK_RST has been released `boots_after + 1` times with its clock on and register access allowed.
    mmio.define(S1(o.vcpu_cntl)).on_write([this](uint64_t v) {
      const bool reset = (v & kBlkRst) != 0;
      if (vcpu_reset && !reset) ++releases;
      vcpu_reset = reset;
    });
    mmio.define(S1(o.status)).on_read([this](uint64_t v) {
      const bool running = !never_boots && !vcpu_reset && (mmio.peek(S1(o.vcpu_cntl)) & kClkEn) != 0 &&
                           (mmio.peek(S1(o.rb_arb)) & kVcpuDis) == 0 && releases > boots_after;
      return running ? (v | 2) : (v & ~uint64_t{2});
    });
    mmio.define(S1(o.rb_wptr)).on_write([this](uint64_t) {
      uint8_t m = 0;
      mode_at_wptr = shared.queue_mode(SharedQueue::Unified, &m) ? m : 0xEE;
    });
    mmio.define(S1(o.rb_lo)).on_write([this](uint64_t) { doorbell_before_base = !mmio.writes_to(S1(o.rb1_db)).empty(); });
    // As a previous stop left the engine.
    mmio.poke(S1(o.vcpu_cntl), kBlkRst);
    mmio.poke(S1(o.rb_arb), kVcpuDis);
    mmio.poke(S1(o.soft_reset), 0x2004);
    mmio.poke(S1(o.lmi_ctrl2), 0x100);
    mmio.poke(S1(o.mastint), 0x7);
    mmio.poke(S1(o.power), 0x1);
    mmio.poke(S1(o.lmi_status), 0x24F);   // memory interface and UMC clean
    if (o.cgc_ctrl != 0) {
      mmio.poke(S1(o.cgc_ctrl), 0xFFFFF801);
      mmio.poke(S1(o.cgc_gate), 0x17FFFF);
      mmio.poke(S1(o.suvd_ctrl), 0x7FF);
    }
  }
};

constexpr uint64_t kBuffer = 0x8000100000ull, kRing = 0x8000400000ull, kSram = 0x8000600000ull, kTmr = 0x8000800000ull;
constexpr uint32_t kDoorbell = 0x10;

AmdVideoVcn4Config config(IpVersion version, const FwShared* shared) {
  AmdVideoVcn4Config c;
  c.version = version;
  c.vcpu_buffer = kBuffer;
  if (!vcn_layout(vcn_model(version), 0x40000, false, 0, &c.layout)) printf("layout refused\n");
  c.shared = shared;
  c.gb_addr_config = 0x00000242;
  c.ring = kRing;
  c.ring_bytes = 4096;
  c.doorbell = kDoorbell;
  return c;
}

std::vector<W> windows(const Offsets& o, const VcnLayout& l, bool v50) {
  // 9.2 without DPG: firmware window (0), stack (1), context (2), NC0 (fw_shared); then GFX10_ADDR_CONFIG.
  const uint64_t stack = kBuffer + l.stack.offset, context = kBuffer + l.context.offset, shared = kBuffer + l.shared.offset;
  const uint32_t bar = v50 ? 0x02CF : 0x0244, bar1 = v50 ? 0x02FB : 0x0270, bar2 = v50 ? 0x02FF : 0x0274, nc = v50 ? 0x02CB : 0x0240;
  const uint32_t win = v50 ? 0x01C0 : 0x0180, ncwin = v50 ? 0x01D2 : 0x0192;
  (void)o;
  return {{S1(bar), static_cast<uint32_t>(kBuffer)}, {S1(bar + 1), 0x80}, {S1(win), l.firmware.offset_register}, {S1(win + 1), l.firmware.size_register},
          {S1(bar1), static_cast<uint32_t>(stack)}, {S1(bar1 + 1), 0x80}, {S1(win + 2), 0}, {S1(win + 3), l.stack.size_register},
          {S1(bar2), static_cast<uint32_t>(context)}, {S1(bar2 + 1), 0x80}, {S1(win + 4), 0}, {S1(win + 5), l.context.size_register},
          {S1(nc), static_cast<uint32_t>(shared)}, {S1(nc + 1), 0x80}, {S1(ncwin), 0}, {S1(ncwin + 1), l.shared.size_register},
          {S1(0x0042), 0x242}};
}

void append(std::vector<W>& to, const std::vector<W>& from) { to.insert(to.end(), from.begin(), from.end()); }

// ---- VCN 4.0 without DPG

void test_vcn40_start_exact() {
  Bench b(k40, true, FwSharedKind::Vcn4);
  const AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::Ok);
  CHECK(b.vcn.start(c, nullptr) == EngineStatus::Ok);
  CHECK_EQ(c.layout.firmware.size_register, 0x41000);   // page_align(0x40000 + 8)
  std::vector<W> expected = {
      {S1(0x0000), 0x2A2A9AA5}, {S1(0x0002), 0x102},   // tiles up (PGFSM 4.0 instance 0), state 2 | PG_EN
      {S1(0x0143), 4},                                 // UVD_BUSY
      {S1(0x00C2), 0xFFFFF904},                        // dynamic mode off, gate delay 1, off delay 4
      {S1(0x00C1), 0},                                 // every gate and MMSCH cleared
      {S1(0x00C2), 0x40000104},                        // every mode and MMSCH_MODE cleared
      {S1(0x00C4), 0x1FEFFFF},                         // SUVD gates on
      {S1(0x00C6), 0x400},                             // SUVD modes off
      {S1(0x0196), kBlkRst | kClkEn},                  // clock on
      {S1(0x00E1), 0x5},                               // VCPU_EN cleared
      {S1(0x02AE), 0},                                 // STALL_ARB_UMC cleared
      {S1(0x0147), 0},                                 // LMI and LMI_UMC out of reset
      {S1(0x02B0), 0x203100},                          // WCT_EN, MASK_MC_URGENT, DATA_COH, VCPU_DATA_COH
      {S1(0x01D4), 0x10}, {S1(0x01D6), 0x04030201}, {S1(0x01D8), 0x04030201}, {S1(0x01DA), 0x88},   // MPC
  };
  append(expected, windows(k40, c.layout, false));
  append(expected, {
      {S1(0x0106), 0},                                 // VCPU register access unblocked
      {S1(0x0196), kClkEn},                            // BLK_RST released: the VCPU boots
      {S1(0x00E1), 0x7},                               // VCPU_EN
      {S1(0x0143), 2},                                 // UVD_BUSY cleared (bit 1 is the firmware's)
      {S1(0x0072), (kDoorbell << 2) | (1u << 30)},     // doorbell first without DPG
      {S1(0x00EA), static_cast<uint32_t>(kRing)}, {S1(0x00EB), 0x80}, {S1(0x00EC), 1024},
      {S1(0x0085), 0},                                 // RB1 disabled
      {S1(0x00AC), 0}, {S1(0x00AD), 0}, {S1(0x00AD), 0},
      {S1(0x0085), 4},                                 // RB1 enabled
  });
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK(b.mmio.violations().empty());
  CHECK(b.doorbell_before_base);
  CHECK_EQ(b.mode_at_wptr, fwshared::kQueueRingReset);
  uint8_t m = 0xFF;
  CHECK(b.shared.queue_mode(SharedQueue::Unified, &m) && m == 0);
  CHECK(!b.vcn.dpg_active());
  CHECK_EQ(b.vcn.ring_wptr(), 0);
  CHECK_EQ(b.time.total_delay_us(), 0);   // booted on the first poll

  // Stop: hold-off, idle, drained, UMC stalled and drained, VCPU blocked and in reset, clock off, soft resets, status 0, clock gating on,
  // tiles gated.
  const uint64_t from = b.mmio.write_count();
  CHECK(b.vcn.stop(c) == EngineStatus::Ok);
  const std::vector<W> stop = {
      {S1(0x02AE), 0x100},
      {S1(0x0106), kVcpuDis},
      {S1(0x0196), kBlkRst | kClkEn}, {S1(0x0196), kBlkRst},
      {S1(0x0147), 0x2000}, {S1(0x0147), 0x2004},
      {S1(0x0143), 0},
      {S1(0x00C2), 0x40000104}, {S1(0x00C2), 0xFFFFF904}, {S1(0x00C6), 0x7FF},
      {S1(0x0002), 0x101}, {S1(0x0000), 0x2A2AAAAA},
  };
  CHECK(b.mmio.wrote_exactly(stop, from));
  if (!b.mmio.wrote_exactly(stop, from)) b.mmio.dump_writes();
  CHECK(b.shared.queue_mode(SharedQueue::Unified, &m) && m == fwshared::kQueueDpgHoldOff);
}

void test_vcn40_mgcg_and_instance() {
  // With MGCG the software clock gating is left alone; instance 1 without power gating waits for its own PGFSM value.
  Bench b(k40, true, FwSharedKind::Vcn4);
  b.mmio.define(S1(0x0001)).on_read([](uint64_t) { return uint64_t{0x2200800}; });
  AmdVideoVcn4Config c = config({4, 0, 2}, &b.shared);
  c.mgcg = true;
  c.power_gating = false;
  c.instance = 1;
  CHECK(b.vcn.start(c, nullptr) == EngineStatus::Ok);
  CHECK(b.mmio.writes_to(S1(0x00C2)).empty());
  CHECK(b.mmio.writes_to(S1(0x00C1)).empty());
  CHECK(b.mmio.writes_to(S1(0x00C4)).empty());
  CHECK_EQ(b.mmio.writes_to(S1(0x0000)).at(0), 0x15155555);
  CHECK_EQ(b.mmio.writes_to(S1(0x01D6)).size(), 1);   // MPC still set up
  const uint64_t from = b.mmio.write_count();
  CHECK(b.vcn.stop(c) == EngineStatus::Ok);
  CHECK_EQ(b.mmio.write_count() - from, 7);   // no clock gating and no tile gating without PG
}

void test_boot_retries_and_timeout() {
  {
    // Boots after the third BLK_RST release: two failed attempts of 100 polls 10 ms apart, each followed by a 10 ms + 10 ms pulse.
    Bench b(k40, true, FwSharedKind::Vcn4);
    b.boots_after = 2;
    const AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
    CHECK(b.vcn.start(c, nullptr) == EngineStatus::Ok);
    CHECK_EQ(b.releases, 3);
    CHECK_EQ(b.time.total_delay_us(), 2 * (99 * 10000 + 20000));
    CHECK_EQ(b.mmio.read_count(S1(0x0143)), 1 + 201 + 1 + 1);   // busy set, 201 boot polls, busy clear, final read-back
  }
  {
    // Never boots: 10 attempts, then the VCPU is blocked and held in reset with its clock off, status 0 and tiles gated; no ring.
    Bench b(k405, false, FwSharedKind::Vcn4);
    b.never_boots = true;
    const AmdVideoVcn4Config c = config({4, 0, 5}, &b.shared);
    CHECK(b.vcn.start(c, nullptr) == EngineStatus::BootTimeout);
    CHECK_EQ(b.releases, 11);
    CHECK_EQ(b.mmio.read_count(S1(0x0143)), 1 + 1000);
    CHECK((b.mmio.peek(S1(0x0196)) & (kBlkRst | kClkEn)) == kBlkRst);
    CHECK((b.mmio.peek(S1(0x0106)) & kVcpuDis) != 0);
    CHECK_EQ(b.mmio.peek(S1(0x0143)), 0);
    CHECK_EQ(b.mmio.peek(S1(0x0065)), 0x78);   // DLDO ONO2-5 off again
    CHECK(b.mmio.writes_to(S1(0x00EA)).empty());
    CHECK(b.mmio.writes_to(S1(0x0072)).empty());
  }
}

// ---- VCN 4.0.5 and 5.0 without DPG

void test_vcn405_and_50_start() {
  {
    Bench b(k405, false, FwSharedKind::Vcn4);
    const AmdVideoVcn4Config c = config({4, 0, 6}, &b.shared);
    CHECK(b.vcn.start(c, nullptr) == EngineStatus::Ok);
    // DLDO: ONO2 on, ONO3-5 left to the firmware (off); then the same clock-gating and MPC writes as 4.0.
    const std::vector<uint64_t> dldo = b.mmio.writes_to(S1(0x0064));
    CHECK(dldo == std::vector<uint64_t>({1u << 6, 2u << 8, 2u << 10, 2u << 12}));   // with power gating only ONO2 on
    CHECK_EQ(b.mmio.writes_to(S1(0x00C2)).size(), 2);
    CHECK_EQ(b.mmio.writes_to(S1(0x01DA)).size(), 1);
    CHECK_EQ(b.mmio.peek(S1(0x0085)), 4);
  }
  {
    Bench b(k50, false, FwSharedKind::Vcn5);
    const AmdVideoVcn4Config c = config({5, 0, 0}, &b.shared);
    CHECK(b.vcn.start(c, nullptr) == EngineStatus::Ok);
    std::vector<W> expected = {
        {S1(0x0000), 1u << 6}, {S1(0x0000), 2u << 8}, {S1(0x0000), 2u << 10}, {S1(0x0000), 2u << 12}, {S1(0x0002), 0x102},
        {S1(0x0183), 4},
        {S1(0x01D6), kBlkRst | kClkEn},
        {S1(0x0121), 0x5},
        {S1(0x032E), 0},
        {S1(0x0187), 0},
        {S1(0x0330), 0x203100},
    };
    append(expected, windows(k50, c.layout, true));
    append(expected, {
        {S1(0x0146), 0}, {S1(0x01D6), kClkEn}, {S1(0x0121), 0x7}, {S1(0x0183), 2},
        {S1(0x0072), (kDoorbell << 2) | (1u << 30)},
        {S1(0x012A), static_cast<uint32_t>(kRing)}, {S1(0x012B), 0x80}, {S1(0x012C), 1024},
        {S1(0x0085), 0}, {S1(0x00AC), 0}, {S1(0x00AD), 0}, {S1(0x00AD), 0}, {S1(0x0085), 4},
    });
    CHECK(b.mmio.wrote_exactly(expected));
    if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
    CHECK_EQ(b.mode_at_wptr, fwshared::kQueueRingReset);
    const uint64_t from = b.mmio.write_count();
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    // No clock gating on 5.0: straight from the status write to the DLDO islands.
    const std::vector<W> stop = {
        {S1(0x032E), 0x100}, {S1(0x0146), kVcpuDis}, {S1(0x01D6), kBlkRst | kClkEn}, {S1(0x01D6), kBlkRst},
        {S1(0x0187), 0x2000}, {S1(0x0187), 0x2004}, {S1(0x0183), 0},
        {S1(0x0002), 0x101}, {S1(0x0000), 2u << 12}, {S1(0x0000), 2u << 10}, {S1(0x0000), 2u << 8}, {S1(0x0000), 2u << 6},
    };
    CHECK(b.mmio.wrote_exactly(stop, from));
    if (!b.mmio.wrote_exactly(stop, from)) b.mmio.dump_writes();
  }
}

void test_vcn53_security_level() {
  // 5.3 with PSP-loaded firmware: SET_MMHUB_ECO_SEC_LEVEL first; refused, nothing is written.
  Bench b(k50, false, FwSharedKind::Vcn5);
  drivertest::FakeAmdVideoPsp psp;
  AmdVideoVcn4Config c = config({5, 3, 0}, &b.shared);
  if (!vcn_layout(VcnModel::Vcn50, 0x40000, true, 0, &c.layout)) printf("layout refused\n");
  c.psp_load = true;
  c.psp_tmr = kTmr;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);   // needs the PSP
  psp.accept_mmhub = false;
  CHECK(b.vcn.start(c, &psp) == EngineStatus::LoadFailed);
  CHECK_EQ(b.mmio.write_count(), 0);
  psp.accept_mmhub = true;
  CHECK(b.vcn.start(c, &psp) == EngineStatus::Ok);
  CHECK_EQ(psp.mmhub_calls, 2);
  // PSP load: window 0 at the TMR, offset 0.
  CHECK_EQ(b.mmio.writes_to(S1(0x02CF)).at(0), static_cast<uint32_t>(kTmr));
  CHECK_EQ(b.mmio.writes_to(S1(0x01C0)).at(0), 0);
  // 5.0.0 with PSP load does not ask.
  Bench d(k50, false, FwSharedKind::Vcn5);
  c.version = {5, 0, 0};
  c.shared = &d.shared;
  CHECK(d.vcn.start(c, nullptr) == EngineStatus::Ok);
}

// ---- DPG

void test_vcn40_dpg_sram() {
  Bench b(k40, true, FwSharedKind::Vcn4);
  drivertest::FakeAmdVideoPsp psp;
  static uint32_t sram[2 * kVcn4DpgRecords];
  for (uint32_t& w : sram) w = 0xDEADBEEF;
  AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
  c.ras = true;
  c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn4DpgRecords);
  c.dpg_sram_address = kSram;
  c.instance = 1;
  CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::Ok);
  CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::Ok);
  const VcnLayout& l = c.layout;
  const uint64_t context = kBuffer + l.context.offset, shared = kBuffer + l.shared.offset;
  const std::vector<uint32_t> records = {
      i40(0x00C2), 0x104, i40(0x00C1), 0, i40(0x00C4), 1, i40(0x00C6), 0,            // clock gating
      i40(0x0196), 0x1FF00200, i40(0x00E1), 0, i40(0x02B0), 0x00307308,               // VCPU (BLK_RST), MASTINT, LMI_CTRL
      i40(0x01D4), 0x10, i40(0x01D6), 0x04030201, i40(0x01D8), 0x04030201, i40(0x01DA), 0x88,
      i40(0x0244), static_cast<uint32_t>(kBuffer), i40(0x0245), 0x80, i40(0x0180), l.firmware.offset_register, i40(0x0181), 0,
      i40(0x0270), 0, i40(0x0271), 0, i40(0x0182), 0, i40(0x0183), l.stack.size_register,
      i40(0x0274), static_cast<uint32_t>(context), i40(0x0275), 0x80, i40(0x0184), 0, i40(0x0185), l.context.size_register,
      i40(0x0240), static_cast<uint32_t>(shared), i40(0x0241), 0x80, i40(0x0192), 0, i40(0x0193), l.shared.size_register,
      0xC042, 0x242,
      i40(0x0196), 0x0FF00200, i40(0x02AE), 0x3E0000,                                // BLK_RST released, LMI_CTRL2
      i40(0x02DF), 0x1111, i40(0x00E2), 0x04000000,                                   // RAS
      i40(0x00E1), 2,                                                                 // VCPU_EN
  };
  CHECK_EQ(psp.calls, 1);
  CHECK_EQ(psp.instance, 1);
  CHECK_EQ(psp.address, kSram);
  CHECK_EQ(psp.bytes, records.size() * 4);
  CHECK_EQ(b.vcn.dpg_sram_bytes(), records.size() * 4);
  for (size_t i = 0; i < records.size(); ++i) {
    if (sram[i] != records[i]) printf("record dword %zu: 0x%x, expected 0x%x\n", i, sram[i], records[i]);
    CHECK_EQ(sram[i], records[i]);
  }
  // Direct writes: power state 1 then PG_MODE | PG_EN, then the ring with the doorbell last.
  const std::vector<W> direct = {
      {S1(0x0002), 0x1}, {S1(0x0002), 0x105},
      {S1(0x00EA), static_cast<uint32_t>(kRing)}, {S1(0x00EB), 0x80}, {S1(0x00EC), 1024},
      {S1(0x0085), 0}, {S1(0x00AC), 0}, {S1(0x00AD), 0}, {S1(0x00AD), 0}, {S1(0x0085), 4},
      {S1(0x0072), (kDoorbell << 2) | (1u << 30)},
  };
  CHECK(b.mmio.wrote_exactly(direct));
  if (!b.mmio.wrote_exactly(direct)) b.mmio.dump_writes();
  CHECK(!b.doorbell_before_base);
  CHECK(b.vcn.dpg_active());
  CHECK_EQ(b.mode_at_wptr, fwshared::kQueueRingReset);
}

void test_vcn50_dpg_lma_and_psp() {
  {
    // VCN 5.0 through the LMA window: no clock gating, MPC or RAS; LMA_DATA then LMA_CTL (READ_WRITE_ADDR 31:14) per write.
    Bench b(k50, false, FwSharedKind::Vcn5);
    AmdVideoVcn4Config c = config({5, 0, 0}, &b.shared);
    c.ras = true;   // ignored on 5.0
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
    const std::vector<uint64_t> ctl = b.mmio.writes_to(S1(0x0011));
    const std::vector<uint64_t> data = b.mmio.writes_to(S1(0x0012));
    CHECK_EQ(ctl.size(), 3 + 16 + 1 + 3);   // VCPU, MASTINT, LMI_CTRL; windows; GFX10; VCPU, LMI_CTRL2, MASTINT
    CHECK_EQ(data.size(), ctl.size());
    CHECK_EQ(ctl.at(0), (uint64_t{i50(0x01D6)} << 14) | 1);
    CHECK_EQ(data.at(0), 0x1FF00200);
    CHECK_EQ(ctl.at(2), (uint64_t{i50(0x0330)} << 14) | 1);
    CHECK_EQ(ctl.back(), (uint64_t{i50(0x0121)} << 14) | 1);
    CHECK_EQ(data.back(), 2);
    CHECK_EQ(b.vcn.dpg_sram_bytes(), 0);
    CHECK(b.vcn.dpg_active());
  }
  {
    // The PSP refuses the image: dynamic mode cleared again, no ring.
    Bench b(k40, true, FwSharedKind::Vcn4);
    drivertest::FakeAmdVideoPsp psp;
    psp.accept = false;
    static uint32_t sram[2 * kVcn4DpgRecords];
    AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
    c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn4DpgRecords);
    c.dpg_sram_address = kSram;
    CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::LoadFailed);
    CHECK_EQ(b.mmio.peek(S1(0x0002)) & 4, 0);
    CHECK(b.mmio.writes_to(S1(0x00EA)).empty());
    CHECK(!b.vcn.dpg_active());
    // A buffer one record short, a misaligned address, no PSP, instance 2: refused untouched.
    const uint64_t writes = b.mmio.write_count();
    c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn4DpgRecords - 2);
    CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::BadConfig);
    c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn4DpgRecords);
    c.dpg_sram_address = kSram + 2;
    CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::BadConfig);
    c.dpg_sram_address = kSram;
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::BadConfig);
    c.instance = 2;
    CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::BadConfig);
    CHECK_EQ(b.mmio.write_count(), writes);
  }
}

// DPG pause and stop: UVD_POWER_STATUS follows the pause request (state 2 while paused, 1 otherwise), DPG_PAUSE acknowledges at once.
void model_pause(Bench& b, uint32_t state_mask) {
  b.mmio.define(S1(0x0014)).on_write([&b, state_mask](uint64_t v) {
    const bool req = (v & 4) != 0;
    b.mmio.poke(S1(0x0014), req ? (v | 8) : (v & ~uint64_t{8}));
    const uint64_t p = b.mmio.peek(S1(0x0002));
    b.mmio.poke(S1(0x0002), (p & ~uint64_t{state_mask}) | (req ? 2u & state_mask : 1u));
  });
}

void test_pause_and_dpg_stop() {
  {
    // VCN 4.0: pause waits for state 1, requests, waits for the ack and state 2. Stop unpauses, waits for state 1, the ring drained,
    // state 1 again, and clears PG_MODE.
    Bench b(k40, true, FwSharedKind::Vcn4);
    model_pause(b, 3);
    const AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::BadConfig);   // not in DPG
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
    CHECK(b.vcn.dpg_paused());
    CHECK_EQ(b.mmio.peek(S1(0x0002)) & 3, 2);
    const uint64_t writes = b.mmio.write_count();
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);   // already paused: nothing written
    CHECK_EQ(b.mmio.write_count(), writes);
    b.mmio.poke(S1(0x00AD), 0x40);
    b.mmio.poke(S1(0x00AC), 0x40);
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{S1(0x0014), 0}, {S1(0x0002), b.mmio.peek(S1(0x0002))}}, writes));
    CHECK_EQ(b.mmio.peek(S1(0x0002)) & 4, 0);
    CHECK(!b.vcn.dpg_active());
    CHECK(!b.vcn.dpg_paused());
    uint8_t m = 0;
    CHECK(b.shared.queue_mode(SharedQueue::Unified, &m) && m == fwshared::kQueueDpgHoldOff);
  }
  {
    // VCN 4.0.5: the stop does not unpause (the pause request stays); a ring that never drains refuses with Busy and DPG stays on.
    Bench b(k405, false, FwSharedKind::Vcn4);
    model_pause(b, 3);
    const AmdVideoVcn4Config c = config({4, 0, 5}, &b.shared);
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
    b.mmio.poke(S1(0x00AD), 0x40);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.vcn.dpg_active());
    CHECK((b.mmio.peek(S1(0x0002)) & 4) != 0);   // PG_MODE still set
  }
  {
    // VCN 5.0: a 1-bit power state; the pause does not wait for the power-up; the stop unpauses and skips the second power wait.
    Bench b(k50, false, FwSharedKind::Vcn5);
    model_pause(b, 1);
    const AmdVideoVcn4Config c = config({5, 0, 0}, &b.shared);
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
    b.mmio.poke_bits(S1(0x0002), 1, 1);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
    CHECK_EQ(b.mmio.read_count(S1(0x0002)), 1 + 1 + 1);   // DPG start's state update and PG bits, then the pause's power wait
    b.mmio.poke(S1(0x00AD), 0x20);
    b.mmio.poke(S1(0x00AC), 0x20);
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    CHECK(!b.vcn.dpg_paused());
  }
  {
    // A firmware that never acknowledges: PowerTimeout, the request withdrawn, not paused.
    Bench b(k40, true, FwSharedKind::Vcn4);
    const AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::PowerTimeout);
    CHECK(!b.vcn.dpg_paused());
    CHECK_EQ(b.mmio.peek(S1(0x0014)) & 4, 0);
    CHECK_EQ(b.mmio.writes_to(S1(0x0014)).size(), 2);
  }
}

// ---- Refusals

void test_stop_refusals() {
  {
    // Not idle: Busy after the full poll budget, nothing written but the hold-off.
    Bench b(k40, true, FwSharedKind::Vcn4);
    const AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
    b.mmio.define(S1(0x0143)).on_read([](uint64_t) { return uint64_t{6}; });
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK_EQ(b.mmio.write_count(), 0);
    CHECK_EQ(b.mmio.read_count(S1(0x0143)), 100000);
  }
  {
    // The UMC never drains: Busy after the stall was requested.
    Bench b(k40, true, FwSharedKind::Vcn4);
    const AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
    CHECK(b.vcn.start(c, nullptr) == EngineStatus::Ok);
    b.mmio.poke(S1(0x02B1), 0x4F);
    const uint64_t from = b.mmio.write_count();
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.mmio.wrote_exactly({{S1(0x02AE), 0x100}}, from));
  }
  {
    // A dead device: every read all-ones: the start's first tile wait times out.
    Bench b(k40, true, FwSharedKind::Vcn4);
    b.mmio.set_dead(true);
    const AmdVideoVcn4Config c = config({4, 0, 0}, &b.shared);
    CHECK(b.vcn.start(c, nullptr) == EngineStatus::PowerTimeout);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
  }
}

void test_config_refusals() {
  Bench b(k40, true, FwSharedKind::Vcn4);
  const AmdVideoVcn4Config good = config({4, 0, 0}, &b.shared);
  CHECK(b.vcn.check(good, nullptr) == EngineStatus::Ok);
  AmdVideoVcn4Config c = good;
  c.version = {4, 0, 3};
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::Unsupported);   // 4.0.3 is the multi-instance bring-up (S10)
  c.version = {3, 0, 0};
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::Unsupported);
  CHECK(b.vcn.stop(c) == EngineStatus::Unsupported);
  c = good;
  c.ring = kRing + 32;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  c = good;
  c.ring_bytes = 4096 + 32;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  c = good;
  c.ring_bytes = 0;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  c = good;
  c.doorbell = 1u << 26;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  c.doorbell = (1u << 26) - 1;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::Ok);
  c = good;
  c.shared = nullptr;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  CHECK(b.vcn.stop(c) == EngineStatus::BadConfig);
  c = good;
  c.version = {5, 0, 0};   // a VCN 4 fw_shared on VCN 5.0
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  c = good;
  c.vcpu_buffer = kBuffer + 0x800;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  c = good;
  c.psp_load = true;   // the layout was made for driver load
  c.psp_tmr = kTmr;
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  c = good;
  c.layout.buffer_bytes = c.layout.shared.offset;   // the shared window outside the buffer
  CHECK(b.vcn.check(c, nullptr) == EngineStatus::BadConfig);
  CHECK(b.vcn.start(c, nullptr) == EngineStatus::BadConfig);
  CHECK_EQ(b.mmio.write_count(), 0);
}

}  // namespace

int main() {
  test_vcn40_start_exact();
  test_vcn40_mgcg_and_instance();
  test_boot_retries_and_timeout();
  test_vcn405_and_50_start();
  test_vcn53_security_level();
  test_vcn40_dpg_sram();
  test_vcn50_dpg_lma_and_psp();
  test_pause_and_dpg_stop();
  test_stop_refusals();
  test_config_refusals();
  if (g_failed != 0) {
    printf("AmdVideoVcn4Test: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdVideoVcn4Test: all passed\n");
  return 0;
}
