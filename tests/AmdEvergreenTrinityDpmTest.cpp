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

// The integrated chips' SMUs and Trinity DPM of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.4 and 15.7.5 against register
// models: the Sumo service-request handshake (every wait, each one timing out), the alternative VDDNB notification (firmware and family
// rules), the Trinity mailbox (results 1, 0xFF, 0xFE, no answer), the argument in SMU_SCRATCH0, the SMU mutex; the Trinity rules
// written here again from the document (u/p, watermarks, sleep dividers, NB P-states, DC CAC, TTT, the intervals, the DENTIST divider
// ids, the VID mapping, the UVD dividers), the adjust rules (minimum and valid clocks, thermal, UVD and NB P-state rules), setup_asic,
// the enable order as an event log, the late enable (graphics CG and PG, MGCG and light sleep, dynamic MGPG, the override list, the
// thermal range), the state change with the UVD DPM states, forcing, disable, BAPM by board, and the failure paths (not set up, DPM
// already on, PM_TP 0, no divider, mutex never granted, bad levels, DPM that does not start, a level 0 that is never reached, refused
// messages, UVD clocks that do not take); and threads.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kSumo = 0x9640, kPalm = 0x9802, kAruba = 0x9900;
constexpr uint32_t kGfxIntReq = 0x120, kGfxIntStatus = 0x124;
constexpr uint32_t kSmcIntReq = 0x220, kSmcMessage0 = 0x22C, kSmcResp0 = 0x230;
constexpr uint32_t kScratch0 = 0xE0003040;
constexpr uint32_t kCgFtv = 0x690, kGeneralPwrmgt = 0x670, kSclkPwrmgtCntl = 0x678, kProfileIndex = 0x684, kCgCgVoltageCntl = 0x770;
constexpr uint32_t kDpmCntl = 0x1F100, kTtCntl = 0x1F108, kTtt = 0x1F10C, kPmICntl1 = 0x1F464, kPmTp = 0x1F468;
constexpr uint32_t kNbPstate = 0x1F5F8, kDcCac = 0x1F908, kCacAvrg = 0x1F920;
constexpr uint32_t kMiscFuses = 0xE0001004, kEfuse1Misc = 0xE000101C, kScratchA = 0xE0003024;
constexpr uint32_t kGfxPgCntl = 0x1F38C, kSPgCntl = 0x1F118, kUvdDpmStates = 0x1F1A0, kUvdDpmCntl = 0x1F1A4;
constexpr uint32_t kCgGcoor = 0x68C, kCgGit = 0x6D8, kCgPgCtrl = 0x6E0, kCgSsp = 0x6E8, kCgMiscReg = 0x708, kThermalIntCtrl = 0x738;
constexpr uint32_t kCgtsSmCtrl = 0x9150, kGbAddrConfig = 0x98F8;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// The Trinity SMU: the SMC index/data window (a store with a log), the mailbox (each message answered with `response`, recorded
// with the scratch value at the time), the mutex (granted unless `grant` is false).
struct TnBoard {
  explicit TnBoard(uint16_t device = kAruba) : gpu(chip(device)) {
    gpu.mmio.define(0x200).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex);
      index = static_cast<uint32_t>(v);
    });
    gpu.mmio.define(0x204)
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(mutex);
          smc[index] = static_cast<uint32_t>(v);
          log.push_back("smc " + hex(index) + "=" + hex(static_cast<uint32_t>(v)));
        })
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(mutex);
          return smc[index];
        });
    gpu.mmio.define(kSmcMessage0).on_write([this](uint64_t v) {
      uint32_t resp;
      {
        std::lock_guard<std::mutex> g(mutex);
        messages.push_back({static_cast<uint32_t>(v), smc[kScratch0]});
        log.push_back("msg " + hex(static_cast<uint32_t>(v)));
        auto it = responses.find(static_cast<uint32_t>(v));
        resp = it == responses.end() ? response : it->second;
      }
      gpu.mmio.poke(kSmcResp0, resp);
    });
    gpu.mmio.define(kSmcIntReq).on_write([this](uint64_t v) {
      {
        std::lock_guard<std::mutex> g(mutex);
        log.push_back("mutex " + hex(static_cast<uint32_t>(v)));
      }
      gpu.mmio.poke(kSmcIntReq, grant ? v : 0);
    });
    for (const uint32_t reg : {kCgFtv, kGeneralPwrmgt, kCgCgVoltageCntl, kSclkPwrmgtCntl, kCgGcoor, kCgGit, kCgPgCtrl, kCgSsp, kCgMiscReg,
                               kThermalIntCtrl, kCgtsSmCtrl, 0x802Cu, 0x55E8u}) {
      gpu.mmio.define(reg).on_write([this, reg](uint64_t v) {
        std::lock_guard<std::mutex> g(mutex);
        log.push_back("mmio " + hex(reg) + "=" + hex(static_cast<uint32_t>(v)));
      });
    }
  }
  static std::string hex(uint32_t v) {
    char buf[16];
    snprintf(buf, sizeof buf, "%x", v);
    return buf;
  }
  uint32_t get(uint32_t reg) {
    std::lock_guard<std::mutex> g(mutex);
    return smc[reg];
  }
  void set(uint32_t reg, uint32_t value) {
    std::lock_guard<std::mutex> g(mutex);
    smc[reg] = value;
  }
  size_t find(const std::string& entry, size_t from = 0) {
    std::lock_guard<std::mutex> g(mutex);
    for (size_t i = from; i < log.size(); ++i)
      if (log[i] == entry) return i;
    return ~size_t{0};
  }
  // The entries in this order (others may lie between).
  bool in_order(const std::vector<std::string>& wanted) {
    size_t at = 0;
    for (const std::string& w : wanted) {
      at = find(w, at);
      if (at == ~size_t{0}) {
        printf("  missing in order: %s\n", w.c_str());
        return false;
      }
      ++at;
    }
    return true;
  }
  struct Message {
    uint32_t id, scratch;
  };

  FakeAmdEvergreenGpu gpu;
  std::mutex mutex;
  uint32_t index = 0;
  std::map<uint32_t, uint32_t> smc;
  std::map<uint32_t, uint32_t> responses;
  std::vector<Message> messages;
  std::vector<std::string> log;
  uint32_t response = 1;
  bool grant = true;
};

// The engine PLL: post divider = 160000 / clock (at least 1), failing for one clock.
class FakePll final : public IAmdEvergreenEnginePll {
 public:
  bool engine_post_divider(uint32_t clock, uint32_t* divider) override {
    calls.push_back(clock);
    if (clock == fail_clock) return false;
    *divider = clock >= 160000 ? 1 : 160000 / clock;
    return true;
  }
  uint32_t fail_clock = ~0u;
  std::vector<uint32_t> calls;
};
uint32_t pll_div(uint32_t clock) { return clock >= 160000 ? 1 : 160000 / clock; }

// ---- 15.7.5 Sumo service requests

// GFX_INT_REQ / GFX_INT_STATUS: a request latches (unless `latch` is off) and is acknowledged and done (unless `ack` / `done` are off).
struct SumoSmu {
  explicit SumoSmu(FakeAmdEvergreenGpu& gpu) : gpu(gpu) {
    gpu.mmio.poke(kGfxIntStatus, idle ? 0x2 : 0);
    gpu.mmio.define(kGfxIntReq).on_write([this](uint64_t v) {
      requests.push_back(static_cast<uint32_t>(v));
      if (!latch) this->gpu.mmio.poke(kGfxIntReq, 0);
      if (v & 1) this->gpu.mmio.poke(kGfxIntStatus, (ack ? 0x1u : 0u) | (done ? 0x2u : 0u));
    });
  }
  FakeAmdEvergreenGpu& gpu;
  bool idle = true, latch = true, ack = true, done = true;
  std::vector<uint32_t> requests;
};

void sumo_service() {
  {
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    SumoSmu smu(gpu);
    CHECK(sumo_service_request(gpu.hw, smu::kServicePgInit) == SumoServiceResult::Ok);
    // SERV_INDEX in bits 8:1 with INT_REQ, then INT_REQ cleared.
    CHECK(smu.requests == (std::vector<uint32_t>{(1u << 1) | 1u, 1u << 1}));
    CHECK(gpu.time.total_delay_us() == 0);
    CHECK(sumo_service_request(gpu.hw, 0x100) == SumoServiceResult::BadService);
    CHECK(smu.requests.size() == 2);
  }
  struct Case {
    bool idle, latch, ack, done;
    SumoServiceResult result;
  };
  for (const Case c : {Case{false, true, true, true, SumoServiceResult::NotIdle}, Case{true, false, true, true, SumoServiceResult::NotLatched},
                       Case{true, true, false, true, SumoServiceResult::NotAcknowledged},
                       Case{true, true, true, false, SumoServiceResult::NotDone}}) {
    FakeAmdEvergreenGpu gpu(chip(kPalm));
    SumoSmu smu(gpu);
    gpu.mmio.poke(kGfxIntStatus, c.idle ? 0x2 : 0);
    smu.latch = c.latch, smu.ack = c.ack, smu.done = c.done;
    CHECK(sumo_service_request(gpu.hw, smu::kServiceBoostTimer) == c.result);
    // The handshake goes on to the end: the request and the clear are both written.
    CHECK(smu.requests.size() == 2 && smu.requests[0] == ((20u << 1) | 1u) && (smu.requests[1] & 1) == 0);
    CHECK(gpu.time.total_delay_us() >= 100000);
  }
  CHECK(std::string(sumo_service_result_name(SumoServiceResult::NotDone)) == "no INT_DONE");
}

void sumo_alt_vddnb() {
  {
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    SumoSmu smu(gpu);
    gpu.rcu.set(0x30C, smu::kAltVddnbMinFirmware);
    CHECK(sumo_notify_alt_vddnb(gpu.hw, true, true) == SumoAltVddnbResult::Sent);
    CHECK(gpu.rcu.get(0x430) == 3);
    CHECK(smu.requests.size() == 2 && smu.requests[0] == ((27u << 1) | 1u));
    CHECK(sumo_notify_alt_vddnb(gpu.hw, false, true) == SumoAltVddnbResult::Sent && gpu.rcu.get(0x430) == 2);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    SumoSmu smu(gpu);
    gpu.rcu.set(0x30C, smu::kAltVddnbMinFirmware - 1);
    CHECK(sumo_notify_alt_vddnb(gpu.hw, true, false) == SumoAltVddnbResult::OldFirmware);
    CHECK(smu.requests.empty() && gpu.rcu.writes(0x430) == 0);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kPalm));
    SumoSmu smu(gpu);
    gpu.rcu.set(0x30C, 0x00020000);
    CHECK(sumo_notify_alt_vddnb(gpu.hw, true, false) == SumoAltVddnbResult::NotSumo);
    CHECK(smu.requests.empty());
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    SumoSmu smu(gpu);
    smu.ack = false;
    gpu.rcu.set(0x30C, 0x00010D00);
    CHECK(sumo_notify_alt_vddnb(gpu.hw, true, false) == SumoAltVddnbResult::ServiceFailed);
  }
}

// ---- 15.7.5 Trinity mailbox and mutex

void tn_mailbox() {
  TnBoard board;
  uint32_t resp = 7;
  CHECK(tn_smu_message(board.gpu.hw, smu::kMsgEnableBapm, &resp) == TnSmuResult::Ok && resp == 1);
  CHECK(board.messages.size() == 1 && board.messages[0].id == 0x120);
  board.response = 2;   // any other non-zero value is done
  CHECK(tn_smu_message(board.gpu.hw, smu::kMsgNoForcedLevel, &resp) == TnSmuResult::Ok && resp == 2);
  board.response = 0xFF;
  CHECK(tn_smu_message(board.gpu.hw, smu::kMsgDisableBapm) == TnSmuResult::Failed);
  board.response = 0xFE;
  CHECK(tn_smu_message(board.gpu.hw, 0x999) == TnSmuResult::UnknownMessage);
  board.response = 0;
  const uint64_t before = board.gpu.time.total_delay_us();
  CHECK(tn_smu_message(board.gpu.hw, smu::kMsgDpmConfig, &resp) == TnSmuResult::TimedOut && resp == 0);
  CHECK(board.gpu.time.total_delay_us() - before >= 100000);
  // The argument goes to SMU_SCRATCH0 before the message.
  board.response = 1;
  CHECK(tn_smu_message_with_argument(board.gpu.hw, smu::kMsgDpmForceState, 5) == TnSmuResult::Ok);
  CHECK(board.messages.back().id == 0x104 && board.messages.back().scratch == 5);
  CHECK(board.in_order({"smc e0003040=5", "msg 104"}));
  CHECK(std::string(tn_smu_result_name(TnSmuResult::TimedOut)) == "no response");
}

void tn_mutex() {
  {
    TnBoard board;
    {
      TnSmuMutexGuard guard(board.gpu.hw);
      CHECK(guard.held());
    }
    CHECK(board.gpu.mmio.writes_to(kSmcIntReq) == (std::vector<uint64_t>{1, 0}));
  }
  {
    TnBoard board;
    board.grant = false;
    {
      TnSmuMutexGuard guard(board.gpu.hw);
      CHECK(!guard.held());
    }
    // Released even when the grant never came.
    CHECK(board.gpu.mmio.writes_to(kSmcIntReq) == (std::vector<uint64_t>{1, 0}));
    CHECK(board.gpu.time.total_delay_us() >= 100000);
  }
  {
    // Only the low 16 bits count.
    TnBoard board;
    board.gpu.mmio.define(kSmcIntReq).on_write([&board](uint64_t) { board.gpu.mmio.poke(kSmcIntReq, 0xABCD0001); });
    CHECK(tn_smu_acquire_mutex(board.gpu.hw));
  }
}

// ---- 15.7.4 rules, written again from the document

void tn_rules() {
  // u/p: ic = 400 x 10000 / 100 = 40000; 40000 >> 16 = 0 -> bc 0, u 0, p 40000.
  CHECK(calculate_u_and_p(400, 10000, 16).u == 0 && calculate_u_and_p(400, 10000, 16).p == 40000);
  // ic = 100000 x 2700 / 100 = 2700000; >> 14 = 164 (8 bits) -> u 4, p = 2700000 / 256.
  {
    const UAndP up = calculate_u_and_p(100000, 2700, 14);
    CHECK(up.u == 4 && up.p == 2700000 / 256);
  }
  // A product above 32 bits is kept (the radeon driver's u32 product would wrap).
  {
    const UAndP up = calculate_u_and_p(4000000, 4000, 0);
    const uint64_t ic = uint64_t{4000000} * 4000 / 100;   // 160000000: 28 bits
    CHECK(up.u == 14 && up.p == ic / (uint64_t{1} << 28));
  }
  // Watermarks.
  CHECK(tn_display_watermark(0, 1, 50000) == 0);
  CHECK(tn_display_watermark(0, 2, 50000) == 0 && tn_display_watermark(1, 2, 100) == 1);
  CHECK(tn_display_watermark(0, 3, 50000) == 0 && tn_display_watermark(1, 3, 29999) == 0 && tn_display_watermark(2, 3, 30000) == 1);
  CHECK(tn_vce_watermark(19999) == 1 && tn_vce_watermark(20000) == 0);
  // Sleep dividers: the largest id <= 5 keeping sclk >> id >= 800 (or the self-refresh minimum).
  CHECK(tn_sleep_divider_id(30000, 0, true) == 5);     // 30000 / 32 = 937
  CHECK(tn_sleep_divider_id(20000, 0, true) == 4);     // / 32 = 625, / 16 = 1250
  CHECK(tn_sleep_divider_id(1000, 0, true) == 0);      // / 2 = 500
  CHECK(tn_sleep_divider_id(799, 0, true) == 0);
  CHECK(tn_sleep_divider_id(30000, 2000, true) == 3);  // / 16 = 1875, / 8 = 3750
  CHECK(tn_sleep_divider_id(30000, 0, false) == 0);
  // NB P-states.
  {
    const TnNbPstates d = tn_nb_pstates(false, true);
    CHECK(d.dpm0_pg_lo == 1 && d.dpm0_pg_hi == 0 && d.dpmx_lo == 2 && d.dpmx_hi == 1 && !d.top_level_gnb_slow_off);
    CHECK(d.register_value() == (1u | (0u << 2) | (2u << 4) | (1u << 6)));
    const TnNbPstates h = tn_nb_pstates(true, true);
    CHECK(h.register_value() == (2u | (1u << 2) | (2u << 4) | (2u << 6)) && h.top_level_gnb_slow_off);
    const TnNbPstates l = tn_nb_pstates(true, false);
    CHECK(l.register_value() == (3u | (1u << 2) | (3u << 4) | (2u << 6)) && l.top_level_gnb_slow_off);
  }
  // DC CAC: 14213 x 600^2 x 2 >> (32 - 12).
  CHECK(tn_dc_cac(60000, 2, 12) == static_cast<uint32_t>((uint64_t{14213} * 600 * 600 * 2) >> 20));
  CHECK(tn_dc_cac(60000, 0, 12) == 0);
  CHECK(tn_dc_cac(60000, 1, 0) == static_cast<uint32_t>((uint64_t{14213} * 600 * 600) >> 32));
  CHECK(tn_dc_cac(60000, 1, 200) == 0xFFFFFFFFu);      // window clamped to 32: 5.1e9 saturates
  CHECK(tn_dc_cac(0xFFFFFF, 0xFFFFFFFF, 32) == 0xFFFFFFFFu);
  // TTT.
  CHECK(tn_ttt_value(100, 5) == (((149u * 8) << 16) | (144u * 8)));
  CHECK(tn_ttt_value(0, 100) == ((49u * 8) << 16));
  // Interval: p of (400, 10000, 16) is 40000; ceil(40000 / 3) = 13334 does not fit the 8-bit field, ceil(40000 / 300) = 134 does.
  uint32_t interval = 0;
  CHECK(!tn_sclk_dpm_interval(10000, 3, &interval));
  CHECK(tn_sclk_dpm_interval(10000, 300, &interval) && interval == 134);
  CHECK(!tn_sclk_dpm_interval(10000, 0, &interval));
  CHECK(tn_sclk_dpm_interval(10000, 157, &interval) && interval == 255);   // ceil(40000 / 157)
  CHECK(!tn_sclk_dpm_interval(10000, 156, &interval));                     // 257: past the field
  // UVD interval: the whole register. 3000 x 10000 / 100 = 300000; >> 16 = 4 (3 bits) -> u 2, p 300000 / 16 = 18750.
  CHECK(tn_uvd_dpm_interval(3000, 10000, 200, &interval) && interval == (18750 + 199) / 200);
  CHECK(tn_uvd_dpm_interval(3000, 10000, 1, &interval) && interval == 18750);
  CHECK(tn_uvd_dpm_interval(0, 10000, 200, &interval) && interval == 0);
  CHECK(!tn_uvd_dpm_interval(3000, 10000, 0, &interval));
}

void tn_tables() {
  // DENTIST divider ids: ceil(vco x 100 / divider).
  CHECK(tn_did_to_freq(360000, 8) == (36000000 + 199) / 200);           // 8 x 25 = 200
  CHECK(tn_did_to_freq(360000, 0x3F) == (36000000 + 1574) / 1575);      // 63 x 25
  CHECK(tn_did_to_freq(360000, 0x40) == 36000000 / 1600);               // (64 - 64) x 50 + 1600
  CHECK(tn_did_to_freq(360000, 0x5F) == (36000000 + 3149) / 3150);      // 31 x 50 + 1600
  CHECK(tn_did_to_freq(360000, 0x60) == 36000000 / 3200);
  CHECK(tn_did_to_freq(360000, 0x7E) == (36000000 + 6199) / 6200);      // 30 x 100 + 3200
  CHECK(tn_did_to_freq(360000, 0x7F) == (36000000 + 12799) / 12800);
  CHECK(tn_did_to_freq(360000, 7) == 10000 && tn_did_to_freq(360000, 0) == 10000 && tn_did_to_freq(360000, 0x80) == 10000);
  CHECK(tn_did_to_freq(0xFFFFFFFF, 8) == static_cast<uint32_t>((uint64_t{0xFFFFFFFF} * 100 + 199) / 200));   // no 32-bit wrap
  // The VID mapping.
  using hardware::amd_atom::AtomAvailableSclk;
  {
    const AtomAvailableSclk e[5] = {{20000, 0, 0x50}, {30000, 1, 0x48}, {40000, 2, 0x40}, {50000, 3, 0x38}, {0, 0, 0x11}};
    const TnVidMapping m = tn_vid_mapping(ArrayView<const AtomAvailableSclk>(e, 5));
    CHECK(m.count == 4 && m.vid_7bit[0] == 0x50 && m.vid_7bit[3] == 0x38 && m.vid_2bit[2] == 2);
    uint8_t vid = 0;
    CHECK(tn_vid_7bit(m, 1, &vid) && vid == 0x48);
    CHECK(tn_vid_7bit(m, 3, &vid) && vid == 0x38);
  }
  {
    // Indices 1 and 3 only: compacted to two entries; an index not present maps to the last entry. Index 5 is skipped, a clock of 0
    // too.
    const AtomAvailableSclk e[5] = {{20000, 3, 0x30}, {30000, 1, 0x44}, {40000, 5, 0x22}, {0, 0, 0x66}, {0, 2, 0x11}};
    const TnVidMapping m = tn_vid_mapping(ArrayView<const AtomAvailableSclk>(e, 5));
    CHECK(m.count == 2 && m.vid_2bit[0] == 1 && m.vid_7bit[0] == 0x44 && m.vid_2bit[1] == 3 && m.vid_7bit[1] == 0x30);
    uint8_t vid = 0;
    CHECK(tn_vid_7bit(m, 3, &vid) && vid == 0x30);
    CHECK(tn_vid_7bit(m, 1, &vid) && vid == 0x44);
    CHECK(tn_vid_7bit(m, 0, &vid) && vid == 0x30);   // the last entry
  }
  {
    const TnVidMapping empty = tn_vid_mapping(ArrayView<const AtomAvailableSclk>());
    uint8_t vid = 0x12;
    CHECK(empty.count == 0 && !tn_vid_7bit(empty, 0, &vid) && vid == 0x12);
    const AtomAvailableSclk big[1] = {{20000, 0, 0x80}};
    CHECK(!tn_vid_7bit(tn_vid_mapping(ArrayView<const AtomAvailableSclk>(big, 1)), 0, &vid));
  }
  CHECK(tn_vid_to_mv(0x40, false) == (155000 - (0x40 * 1250 + 50)) / 100);
  CHECK(tn_vid_to_mv(0x40, true) == (155000 - (0x40 * 625 + 50)) / 100);
  CHECK(tn_vid_to_mv(0x7F, false) == 0);   // 158800 is past 155000
  // The UVD table and the dividers of a state.
  const uint8_t vdid[4] = {0x60, 0x50, 0x40, 0x20}, ddid[4] = {0x61, 0x51, 0x41, 0x21};
  TnUvdClock table[4];
  tn_uvd_clock_table(vdid, ddid, 360000, table);
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(table[i].vclk_did == vdid[i] && table[i].dclk_did == ddid[i]);
    CHECK(table[i].vclk_10khz == tn_did_to_freq(360000, vdid[i]) && table[i].dclk_10khz == tn_did_to_freq(360000, ddid[i]));
  }
  for (uint32_t i = 0; i < 4; ++i) {
    const TnUvdDividers d = tn_uvd_dividers(table, table[i].vclk_10khz, table[i].dclk_10khz);
    const uint32_t low = i >= 2 ? 1 : 0;
    CHECK(d.vclk_low == vdid[i] && d.dclk_low == ddid[i] && d.vclk_high == vdid[low] && d.dclk_high == ddid[low]);
    CHECK(d.register_value() == (uint32_t{vdid[i]} | (uint32_t{vdid[low]} << 8) | (uint32_t{ddid[i]} << 16) | (uint32_t{ddid[low]} << 24)));
  }
  {
    // No entry matches: entry 3, high bytes from entry 1. A matching VCLK alone is not a match.
    const TnUvdDividers d = tn_uvd_dividers(table, table[0].vclk_10khz, 1);
    CHECK(d.vclk_low == vdid[3] && d.vclk_high == vdid[1]);
  }
  CHECK(tn_is_uvd_state(0x0400, 0) && tn_is_uvd_state(0x2000, 0) && tn_is_uvd_state(0x4000, 0) && tn_is_uvd_state(0x8000, 0));
  CHECK(tn_is_uvd_state(0, 0x0004) && !tn_is_uvd_state(0x0005, 0x0003));
}

// ---- adjust rules

TnAdjustInput adjust_input() {
  TnAdjustInput in;
  using hardware::amd_atom::AtomAvailableSclk;
  const AtomAvailableSclk e[4] = {{20000, 0, 0x50}, {30000, 1, 0x48}, {40000, 2, 0x40}, {60000, 3, 0x38}};
  in.vids = tn_vid_mapping(ArrayView<const AtomAvailableSclk>(e, 4));
  in.min_sclk_10khz = 15000;
  const uint32_t valid[4] = {20000, 30000, 40000, 60000};
  for (uint32_t i = 0; i < 4; ++i) in.valid_sclk_10khz[i] = valid[i];
  in.valid_sclk_count = 4;
  const uint8_t vdid[4] = {0x60, 0x50, 0x40, 0x20}, ddid[4] = {0x61, 0x51, 0x41, 0x21};
  tn_uvd_clock_table(vdid, ddid, 360000, in.uvd_table);
  return in;
}

TnLevel boot_level() {
  TnLevel boot;
  boot.sclk_10khz = 30000;
  boot.vid = 0x48;
  return boot;
}

TnRequest request(std::initializer_list<uint32_t> clocks, uint16_t classification = 3) {
  TnRequest r;
  for (const uint32_t c : clocks) {
    if (r.count < tn_dpm::kStateLevels) {   // a longer list only raises the count (the refusal case)
      r.levels[r.count].sclk_10khz = c;
      r.levels[r.count].vddc_index = static_cast<uint8_t>(r.count & 3);
    }
    ++r.count;
  }
  r.classification = classification;
  return r;
}

void tn_adjust() {
  const TnAdjustInput in = adjust_input();
  {
    // A three-level performance state: level 0 below the minimum takes the first valid clock at or above it.
    TnState s;
    CHECK(tn_adjust_state(in, request({10000, 25000, 50000}), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.count == 3 && s.levels[0].sclk_10khz == 20000 && s.levels[1].sclk_10khz == 25000 && s.levels[2].sclk_10khz == 50000);
    CHECK(s.levels[0].vid == 0x50 && s.levels[1].vid == 0x48 && s.levels[2].vid == 0x40);
    for (uint32_t i = 0; i < 3; ++i) {
      const TnLevel& l = s.levels[i];
      const uint8_t ds = tn_sleep_divider_id(l.sclk_10khz, 15000, true);
      CHECK(l.ds_divider == ds && l.ss_divider == ds && l.gnb_slow && !l.force_nbps1);
      CHECK(l.vce_wm == 0);   // level 0's clock (20000) decides every level
    }
    CHECK(s.levels[0].display_wm == 0 && s.levels[1].display_wm == 0 && s.levels[2].display_wm == 1);
    CHECK(s.nb.register_value() == TnNbPstates().register_value() && s.uvd == TnUvdDividers{});
  }
  {
    // Without a minimum, level 0 at 15000 gives every level VCE_WM 1.
    TnAdjustInput low = in;
    low.min_sclk_10khz = 0;
    TnState s;
    CHECK(tn_adjust_state(low, request({15000, 40000}), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.levels[0].vce_wm == 1 && s.levels[1].vce_wm == 1 && s.levels[1].display_wm == 1);
    low.deep_sleep = false;
    CHECK(tn_adjust_state(low, request({15000, 40000}), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.levels[0].ds_divider == 0 && s.levels[1].ss_divider == 0);
  }
  {
    // No valid clock at or above the minimum.
    TnAdjustInput none = in;
    none.min_sclk_10khz = 70000;
    TnState s;
    CHECK(tn_adjust_state(none, request({30000}), nullptr, boot_level(), &s) == TnAdjustStatus::BadLevels);
    none.valid_sclk_count = 0;
    none.min_sclk_10khz = 15000;
    CHECK(tn_adjust_state(none, request({10000}), nullptr, boot_level(), &s) == TnAdjustStatus::BadLevels);
    CHECK(tn_adjust_state(in, request({}), nullptr, boot_level(), &s) == TnAdjustStatus::BadLevels);
    CHECK(tn_adjust_state(in, request({20000, 20000, 20000, 20000, 20000, 20000}), nullptr, boot_level(), &s) == TnAdjustStatus::BadLevels);
    TnAdjustInput novid = in;
    novid.vids = TnVidMapping();
    CHECK(tn_adjust_state(novid, request({30000}), nullptr, boot_level(), &s) == TnAdjustStatus::BadLevels);
    TnRequest huge = request({0x1000000});
    CHECK(tn_adjust_state(in, huge, nullptr, boot_level(), &s) == TnAdjustStatus::BadLevels);
  }
  {
    // A thermal state: level 0 at the running level 0's VID, capped at its clock.
    TnState running;
    running.count = 2;
    running.levels[0].sclk_10khz = 25000;
    running.levels[0].vid = 0x33;
    TnState s;
    CHECK(tn_adjust_state(in, request({40000}, 0x0010), &running, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.count == 1 && s.levels[0].sclk_10khz == 25000 && s.levels[0].vid == 0x33 && s.levels[0].gnb_slow);
    CHECK(s.levels[0].ds_divider == tn_sleep_divider_id(25000, 15000, true) && s.levels[0].display_wm == 0 && s.levels[0].vce_wm == 0);
    // Without a running state: the boot level; a slower thermal clock is kept.
    CHECK(tn_adjust_state(in, request({10000}, 0x0010), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.levels[0].sclk_10khz == 10000 && s.levels[0].vid == 0x48 && s.levels[0].vce_wm == 1);
  }
  {
    // A UVD state picks its dividers; without UVD DPM it does not.
    TnRequest r = request({30000, 40000}, 0x0400);
    r.vclk_10khz = in.uvd_table[2].vclk_10khz;
    r.dclk_10khz = in.uvd_table[2].dclk_10khz;
    TnState s;
    CHECK(tn_adjust_state(in, r, nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.uvd == tn_uvd_dividers(in.uvd_table, r.vclk_10khz, r.dclk_10khz) && s.vclk_10khz == r.vclk_10khz);
    TnAdjustInput off = in;
    off.uvd_dpm = false;
    CHECK(tn_adjust_state(off, r, nullptr, boot_level(), &s) == TnAdjustStatus::Ok && s.uvd == TnUvdDividers{});
  }
  {
    // NB P-states on an NB DPM board.
    TnAdjustInput nb = in;
    nb.nb_dpm_enable = true;
    nb.uma_channels = 2;
    TnState s;
    CHECK(tn_adjust_state(nb, request({30000, 40000}), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.nb.register_value() == tn_nb_pstates(false, false).register_value() && s.levels[1].gnb_slow);
    CHECK(tn_adjust_state(nb, request({30000, 40000}, 0x4000), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);   // HD: high
    CHECK(s.nb.register_value() == tn_nb_pstates(true, true).register_value() && !s.levels[1].gnb_slow && s.levels[0].gnb_slow);
    CHECK(tn_adjust_state(nb, request({30000, 40000}, 0x8000), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);   // SD, 2 channels
    CHECK(s.nb.register_value() == tn_nb_pstates(true, false).register_value());
    nb.uma_channels = 1;
    CHECK(tn_adjust_state(nb, request({30000, 40000}, 0x8000), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);   // SD, 1 channel
    CHECK(s.nb.register_value() == tn_nb_pstates(true, true).register_value());
    CHECK(tn_adjust_state(nb, request({30000, 40000}, 1), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);        // battery
    CHECK(s.nb.register_value() == tn_nb_pstates(true, false).register_value());
    nb.active_displays = 3;
    CHECK(tn_adjust_state(nb, request({30000, 40000}, 1), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.nb.register_value() == tn_nb_pstates(true, true).register_value());
    // Without NB DPM the HD state keeps the defaults and GNB slow.
    CHECK(tn_adjust_state(in, request({30000, 40000}, 0x4000), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.nb.register_value() == TnNbPstates().register_value() && s.levels[1].gnb_slow);
  }
  {
    // VCE encoding: the floors after the minimum clock (level 0's 10000 -> 20000 -> 35000), the voltage index floor 2 on levels 0 and
    // 1 (indices 0 and 1), level 2 keeps its own index 2; the VCE clocks; VCE_WM from level 0's raised clock.
    TnAdjustInput vce = in;
    vce.vce_active = true;
    vce.vce_sclk_10khz = 35000;
    vce.vce_vddc_index = 2;
    vce.evclk_10khz = 53300, vce.ecclk_10khz = 40000;
    TnState s;
    CHECK(tn_adjust_state(vce, request({10000, 25000, 50000}), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.levels[0].sclk_10khz == 35000 && s.levels[1].sclk_10khz == 35000 && s.levels[2].sclk_10khz == 50000);
    CHECK(s.levels[0].vid == 0x40 && s.levels[1].vid == 0x40 && s.levels[2].vid == 0x40);
    CHECK(s.evclk_10khz == 53300 && s.ecclk_10khz == 40000 && s.levels[0].vce_wm == 0);
    CHECK(s.levels[0].ds_divider == tn_sleep_divider_id(35000, in.min_sclk_10khz, true));
    // A voltage index floor above the levels' own maps through the VID table (index 3: 0x38).
    vce.vce_vddc_index = 3;
    CHECK(tn_adjust_state(vce, request({10000, 25000, 50000}), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.levels[0].vid == 0x38 && s.levels[2].vid == 0x38);
    // Off: no floors, no VCE clocks even when values are left in the input.
    vce.vce_active = false;
    CHECK(tn_adjust_state(vce, request({10000, 25000, 50000}), nullptr, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.levels[0].sclk_10khz == 20000 && s.levels[0].vid == 0x50 && s.evclk_10khz == 0 && s.ecclk_10khz == 0);
    // A thermal state keeps its patch (no floors) but carries the VCE clocks.
    vce.vce_active = true;
    TnState running;
    running.count = 1;
    running.levels[0].sclk_10khz = 30000;
    running.levels[0].vid = 0x48;
    CHECK(tn_adjust_state(vce, request({40000}, 0x0010), &running, boot_level(), &s) == TnAdjustStatus::Ok);
    CHECK(s.levels[0].sclk_10khz == 30000 && s.levels[0].vid == 0x48 && s.evclk_10khz == 53300);
    // A floor VID that does not map: refused.
    TnAdjustInput empty = vce;
    empty.vids = TnVidMapping();
    CHECK(tn_adjust_state(empty, request({30000}), nullptr, boot_level(), &s) == TnAdjustStatus::BadLevels);
  }
}

// ---- Trinity DPM sequences

// The UVD clock setter: records the calls, fails when told to.
class FakeUvdClocks final : public hardware::amd_radeon::IAmdRadeonUvdClocks {
 public:
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    calls.push_back({vclk, dclk});
    return !fail;
  }
  struct Call {
    uint32_t vclk, dclk;
  };
  std::vector<Call> calls;
  bool fail = false;
};

TnDpmConfig config() {
  TnDpmConfig c;
  c.xclk_10khz = 10000;
  c.htc_celsius = 100;
  c.htc_hysteresis = 5;
  c.boot = boot_level();
  c.boot.sclk_10khz = 30000;
  c.boot.vid = 0x40;
  return c;
}

struct Engine {
  explicit Engine(TnDpmConfig c = config()) {
    board.set(kPmTp, 200);
    board.gpu.mmio.poke(kSclkPwrmgtCntl, 1u << 21);
    cfg = c;
  }
  TnBoard board;
  FakePll pll;
  FakeUvdClocks uvd;
  AmdEvergreenTrinityDpm dpm{board.gpu.hw, pll, uvd};
  TnDpmConfig cfg;
  bool start() {
    const bool ok = dpm.setup(cfg) == TnDpmStatus::Ok && dpm.enable() == TnDpmStatus::Ok;
    board.messages.clear();
    board.log.clear();
    return ok;
  }
};

void tn_setup() {
  Engine e;
  e.board.set(kMiscFuses, 0x1Fu << 2);
  CHECK(e.dpm.enable() == TnDpmStatus::NotSetUp);
  CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok);
  // SSTP: u/p(8, 10000, 16): ic 800, u 0, p 800.
  CHECK(e.board.gpu.mmio.peek(kCgSsp) == 800);
  CHECK(e.dpm.min_sclk_did() == 0x1F);
  CHECK(e.board.in_order({"mutex 1", "mmio 6e8=320", "mutex 0"}));
  TnDpmConfig bad = e.cfg;
  bad.boot.sclk_10khz = 0;
  CHECK(e.dpm.setup(bad) == TnDpmStatus::BadLevels);
  e.board.grant = false;
  CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::MutexTimeout);
}

void tn_enable_order() {
  TnBoard board;
  FakePll pll;
  FakeUvdClocks uvd;
  board.set(kPmTp, 200);
  board.set(kDpmCntl, 0x00050000);   // a stale boot state value
  board.gpu.mmio.poke(kSclkPwrmgtCntl, (1u << 21) | (1u << 4) | (1u << 5));
  board.gpu.mmio.poke(kCgCgVoltageCntl, 1u << 9);
  AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll, uvd);
  CHECK(dpm.setup(config()) == TnDpmStatus::Ok);
  CHECK(dpm.enable() == TnDpmStatus::Ok);
  CHECK(dpm.enabled() && dpm.level_count() == 1);
  // Level 0: divider of 30000 and of 15000, the VID, LVRT 0, valid.
  const uint32_t cntl0 = board.get(0x1F000);
  CHECK((cntl0 & 0xFF) == 1 && ((cntl0 >> 8) & 0xFF) == pll_div(30000) && ((cntl0 >> 16) & 0xFF) == 0x40 && (cntl0 >> 24) == 0);
  CHECK(((board.get(0x1F014) >> 16) & 0xFF) == pll_div(15000));
  // The boot level: no sleep dividers, DISPLAY_WM and VCE_WM 0.
  CHECK(board.get(0x1F004) == 0);
  CHECK(board.get(0x1F00C) == 1);    // GNB slow allowed, no forced NB P-state 1
  CHECK(board.get(0x1F010) == 30);   // AT
  for (uint32_t i = 1; i < 8; ++i) CHECK((board.get(0x1F000 + 0x20 * i) & 0xFF) == 0);
  CHECK(board.get(kTtt) == tn_ttt_value(100, 5));
  CHECK((board.get(kTtCntl) & 0xFF) == 1);
  CHECK(board.get(kPmICntl1) == 200);   // ceil(40000 / 200)
  CHECK(board.get(kDpmCntl) == (1u | (1u << 24)));
  CHECK((board.gpu.mmio.peek(kGeneralPwrmgt) & 1) == 1);
  CHECK((board.gpu.mmio.peek(kCgCgVoltageCntl) & (1u << 9)) == 0);
  CHECK((board.gpu.mmio.peek(kSclkPwrmgtCntl) & 0x30) == 0 && (board.gpu.mmio.peek(kSclkPwrmgtCntl) & (1u << 21)));
  // The order.
  CHECK(board.in_order({"mutex 1", "smc 1f000=" + TnBoard::hex(board.get(0x1F000)), "smc 1f0e0=0", "mmio 690=c00033",
                        "mmio 678=200000", "smc 1f10c=" + TnBoard::hex(tn_ttt_value(100, 5)), "smc 1f108=1",
                        "smc 1f464=" + TnBoard::hex(board.get(kPmICntl1)), "smc 1f100=1000001", "mmio 670=1", "mmio 770=0",
                        "msg 102", "msg 121", "mutex 0"}));
  CHECK(board.messages.size() == 2 && board.messages[0].id == 0x102 && board.messages[0].scratch == 1);
  CHECK(dpm.current().count == 1 && dpm.current().levels[0].sclk_10khz == 30000);
  // A second enable is refused.
  CHECK(dpm.enable() == TnDpmStatus::AlreadyEnabled);
  // Without auto-throttle TTT is not touched.
  {
    Engine e;
    e.cfg.auto_thermal_throttle = false;
    CHECK(e.start());
    CHECK(e.board.find("smc 1f10c=" + TnBoard::hex(tn_ttt_value(100, 5))) == ~size_t{0} && e.board.get(kTtCntl) == 0);
  }
}

void tn_enable_failures() {
  {
    Engine e;
    e.board.set(kDpmCntl, 1);
    CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok);
    CHECK(e.dpm.enable() == TnDpmStatus::AlreadyEnabled);
    CHECK(!e.dpm.enabled() && e.board.messages.empty());
    CHECK(e.board.gpu.mmio.writes_to(kSmcIntReq) == (std::vector<uint64_t>{1, 0, 1, 0}));   // set-up and enable, each released
  }
  {
    Engine e;
    CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok);
    e.board.grant = false;
    CHECK(e.dpm.enable() == TnDpmStatus::MutexTimeout);
    CHECK(e.board.find("mmio 690=c00033") == ~size_t{0});
  }
  {
    Engine e;
    e.pll.fail_clock = 15000;   // the sclk / 2 divider
    CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok);
    CHECK(e.dpm.enable() == TnDpmStatus::NoDivider);
    CHECK(e.board.get(0x1F000) == 0 && !e.dpm.enabled());
  }
  {
    Engine e;
    e.board.set(kPmTp, 0);
    CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok);
    CHECK(e.dpm.enable() == TnDpmStatus::NoInterval);
    CHECK(e.board.get(kDpmCntl) == 0 && !e.dpm.enabled());
    // Refused before anything is written: no level, no VC, no thermal throttle left on without DPM.
    CHECK(e.board.get(0x1F000) == 0 && e.board.get(kTtCntl) == 0 && e.board.find("mmio 690=c00033") == ~size_t{0});
  }
  {
    Engine e;
    TnDpmConfig c = e.cfg;
    c.boot.vid = 0x80;
    CHECK(e.dpm.setup(c) == TnDpmStatus::BadLevels);
    c.boot.vid = 0;
    c.boot.sclk_10khz = 0x1000000;
    CHECK(e.dpm.setup(c) == TnDpmStatus::BadLevels);
    c.boot.sclk_10khz = 30000;
    c.boot.ds_divider = 6;
    CHECK(e.dpm.setup(c) == TnDpmStatus::BadLevels);
  }
  {
    // DYNAMIC_PM_EN never comes: started, but reported.
    Engine e;
    e.board.gpu.mmio.poke(kSclkPwrmgtCntl, 0);
    CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok);
    CHECK(e.dpm.enable() == TnDpmStatus::NotEntered);
    CHECK(e.dpm.enabled() && e.board.messages.size() == 2 && e.board.messages[1].id == 0x121);
  }
  {
    // The level index never reaches 0.
    Engine e;
    e.board.gpu.mmio.poke(kProfileIndex, 0x20);
    CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok);
    CHECK(e.dpm.enable() == TnDpmStatus::NotEntered);
  }
  {
    Engine e;
    e.board.responses[0x102] = 0xFF;
    CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok);
    CHECK(e.dpm.enable() == TnDpmStatus::SmuFailed);
    CHECK(e.board.messages.size() == 2);   // BAPM off is still sent
  }
  CHECK(std::string(tn_dpm_status_name(TnDpmStatus::NoInterval)) == "no sclk DPM interval");
  CHECK(std::string(tn_dpm_status_name(TnDpmStatus::NotSupported)) == "not supported by the hardware");
}

void tn_late_enable_defaults() {
  Engine e;
  CHECK(e.dpm.late_enable() == TnDpmStatus::NotEnabled);
  CHECK(e.start());
  e.board.set(kEfuse1Misc, 1u << 16);   // a render backend fused off
  e.board.set(kScratchA, 0x10);
  e.board.gpu.mmio.poke(kCgGit, 0xABCD0000);
  CHECK(e.dpm.late_enable() == TnDpmStatus::Ok);
  // GIT (GICST from u/p(19, 10000, 16) = 1900) and GRSD (PHC 64 at bit 0, u/p(1, 10000, 14) = 100 / u 0).
  const UAndP pg = calculate_u_and_p(500, 10000, 16);
  CHECK((e.board.gpu.mmio.peek(kCgGit) & 0xFFFF) == 1900);
  CHECK(e.board.gpu.mmio.peek(kCgGcoor) == (64u | (100u << 9)));
  // Graphics power gating: PDS_DIV of 25000, SSSD 1; CG_PG_CTRL SP/SU and CG_GIPOT from u/p(500, xclk, 16).
  CHECK(e.board.get(kGfxPgCntl) == (pll_div(25000) | (1u << 8)));
  CHECK(e.board.gpu.mmio.peek(kCgPgCtrl) == (pg.p | (pg.u << 16)));
  CHECK((e.board.gpu.mmio.peek(kCgGit) >> 16) == pg.p);
  CHECK(e.board.get(kScratchA) == 0x11);
  // Graphics CG and PG on; medium-grain CG and dynamic MGPG left off.
  const uint32_t sclk = static_cast<uint32_t>(e.board.gpu.mmio.peek(kSclkPwrmgtCntl));
  CHECK((sclk & (1u << 7)) != 0 && (sclk & (1u << 2)) != 0);
  CHECK(e.board.gpu.mmio.writes_to(kCgtsSmCtrl).empty() && e.board.gpu.cg.writes(0) == 0);
  CHECK(e.board.find("msg 108") == ~size_t{0});
  // The thermal range: 90 .. 120 degrees, + 49.
  CHECK((e.board.gpu.mmio.peek(kThermalIntCtrl) & 0xFFFF) == ((169u) | (139u << 8)));
  // The order: GIT before the PG set-up, graphics CG before graphics PG, all under the mutex.
  CHECK(e.board.in_order({"mutex 1", "mmio 68c=" + TnBoard::hex(64u | (100u << 9)),
                          "smc 1f38c=" + TnBoard::hex(pll_div(25000) | (1u << 8)), "mmio 6e0=" + TnBoard::hex(pg.p | (pg.u << 16)),
                          "mmio 678=" + TnBoard::hex((1u << 21) | (1u << 7)), "smc e0003024=11",
                          "mmio 678=" + TnBoard::hex((1u << 21) | (1u << 7) | (1u << 2)), "mutex 0",
                          "mmio 738=" + TnBoard::hex(169u | (139u << 8))}));
  // No fused-off backend: SMU_SCRATCH_A untouched.
  {
    Engine f;
    CHECK(f.start());
    f.board.set(kScratchA, 0x10);
    CHECK(f.dpm.late_enable() == TnDpmStatus::Ok && f.board.get(kScratchA) == 0x10);
  }
  // The power-gating divider does not exist: power gating stays off, the rest is on.
  {
    Engine f;
    f.pll.fail_clock = 25000;
    CHECK(f.start());
    CHECK(f.dpm.late_enable() == TnDpmStatus::NoDivider);
    const uint32_t v = static_cast<uint32_t>(f.board.gpu.mmio.peek(kSclkPwrmgtCntl));
    CHECK((v & (1u << 7)) != 0 && (v & (1u << 2)) == 0 && f.board.get(kGfxPgCntl) == 0);
    CHECK((f.board.gpu.mmio.peek(kThermalIntCtrl) & 0xFF) == 169);
  }
  {
    Engine f;
    CHECK(f.start());
    f.board.grant = false;
    CHECK(f.dpm.late_enable() == TnDpmStatus::MutexTimeout);
    CHECK(f.board.gpu.mmio.writes_to(kCgGcoor).empty());
  }
}

void tn_late_enable_options() {
  TnDpmConfig c = config();
  c.mg_clock_gating = true;
  c.gfx_dynamic_mgpg = true;
  c.override_mgpg = true;
  c.hw_rev = 0;
  Engine e(c);
  CHECK(e.start());
  e.board.gpu.cg.set(0, 0x00000C00);
  e.board.gpu.cg.set(1, 0x00040001);
  CHECK(e.dpm.late_enable() == TnDpmStatus::Ok);
  // MGCG defaults: every entry of trinity_mgcg_shls_default (full masks: the values).
  for (const auto& entry : hardware::amd_evergreen::power_tables::kTrinityMgcgShlsDefault) {
    if (entry.offset == 0x200 || entry.offset == 0x204) continue;   // none expected; the SMC pair is modelled separately
    bool written = false;
    for (const uint64_t v : e.board.gpu.mmio.writes_to(entry.offset)) written = written || v == entry.value;
    CHECK(written);
  }
  // System light sleep on (its last entries), MGCG: the locals' mask bits take the enable values, CGTS_SM_CTRL last.
  CHECK(e.board.gpu.mmio.peek(0x55E8) == 1 && e.board.gpu.mmio.peek(0x2F50) == 0x903);
  CHECK(e.board.gpu.cg.get(0) == ((0x00380000u & 0xFFFF33FFu) | (0x00000C00u & ~0xFFFF33FFu)));
  CHECK(e.board.gpu.cg.get(1) == ((0x0E000000u & 0xFFFB0FFEu) | (0x00040001u & ~0xFFFB0FFEu)));
  CHECK(e.board.gpu.mmio.peek(kCgtsSmCtrl) == 0x96944200u);
  // Dynamic MGPG: DS_PG_CNTL and DS_PG_EN, then PG_SIMD_Config.
  CHECK(((e.board.get(kPmICntl1) >> 16) & 0xFF) == 1 && ((e.board.get(kSPgCntl) >> 16) & 0xFF) == 1);
  CHECK(e.board.in_order({"smc 1f464=" + TnBoard::hex(e.board.get(kPmICntl1)), "msg 108"}));
  // The override list on revision 0: its writes went through the SMC pair (the last pair leaves 0xE030032C at 0).
  CHECK(e.board.find("smc e030032c=fff") != ~size_t{0} && e.board.get(0xE030032C) == 0 && e.board.get(0x1F19C) == 0x3FFFFFFF);
  // Order: the MGCG defaults before the PG set-up, light sleep and MGCG after it, CGTS before graphics CG.
  CHECK(e.board.in_order({"mmio 802c=c0000000", "smc 1f38c=" + TnBoard::hex(pll_div(25000) | (1u << 8)), "mmio 55e8=1",
                          "mmio 9150=96944200", "mmio 678=" + TnBoard::hex((1u << 21) | (1u << 7)), "msg 108"}));
  // Disable: everything off in reverse, light sleep's disable values.
  CHECK(e.dpm.disable() == TnDpmStatus::Ok);
  CHECK(e.board.gpu.mmio.peek(kCgtsSmCtrl) == 0x00600000u);
  CHECK(e.board.gpu.cg.get(0) == (0xFFFF33FFu | (0x00000C00u & ~0xFFFF33FFu)));
  CHECK(e.board.gpu.cg.get(1) == (0xFFFB0FFEu | (0x00040001u & ~0xFFFB0FFEu)));
  CHECK(e.board.gpu.mmio.peek(0x55E8) == 0 && e.board.gpu.mmio.peek(0x2F50) == 0x404);
  CHECK(((e.board.get(kPmICntl1) >> 16) & 0xFF) == 0 && ((e.board.get(kSPgCntl) >> 16) & 0xFF) == 0);
  CHECK(e.board.in_order({"msg 121", "mmio 678=" + TnBoard::hex((1u << 21) | (1u << 7)), "msg 108", "mmio 9150=600000", "mmio 55e8=0",
                          "mmio 690=0", "msg 102"}));
  // Revision 1: no override list.
  {
    Engine f(c);
    f.board.gpu.mmio.poke(0x5564, 1u << 28);
    TnDpmConfig c1 = c;
    c1.hw_rev = 1;
    f.cfg = c1;
    CHECK(f.start());
    CHECK(f.dpm.late_enable() == TnDpmStatus::Ok);
    CHECK(f.board.find("smc e030032c=fff") == ~size_t{0});
  }
  // PG_SIMD_Config refused: reported, the rest still on.
  {
    Engine f(c);
    f.board.responses[0x108] = 0xFF;
    CHECK(f.start());
    CHECK(f.dpm.late_enable() == TnDpmStatus::SmuFailed);
    CHECK((f.board.gpu.mmio.peek(kSclkPwrmgtCntl) & (1u << 2)) != 0);
  }
}

void tn_disable() {
  {
    Engine e;
    CHECK(e.start());
    CHECK(e.dpm.late_enable() == TnDpmStatus::Ok);
    e.board.messages.clear();
    CHECK(e.dpm.set_power_source(true) == TnDpmStatus::Ok && e.board.messages.empty());   // not the BAPM board
    CHECK(e.dpm.disable() == TnDpmStatus::Ok);
    CHECK(!e.dpm.enabled());
    const uint32_t sclk = static_cast<uint32_t>(e.board.gpu.mmio.peek(kSclkPwrmgtCntl));
    CHECK((sclk & ((1u << 2) | (1u << 7) | (1u << 8))) == 0 && (sclk & 0x30) == 0x30);   // gating off, AM reset
    CHECK((e.board.gpu.mmio.peek(kCgCgVoltageCntl) & (1u << 9)) != 0 && e.board.gpu.mmio.peek(kCgFtv) == 0);
    CHECK((e.board.get(kDpmCntl) & 0xFF) == 0 && (e.board.get(kDpmCntl) >> 24) == 0);
    CHECK(e.board.messages.size() == 2 && e.board.messages[0].id == 0x121 && e.board.messages[1].id == 0x102 &&
          e.board.messages[1].scratch == 0);
    // The order: BAPM off, PG off, graphics CG off (with the force-on toggle), VC cleared, DPM stopped, AM reset.
    CHECK(e.board.in_order({"msg 121", "mmio 678=" + TnBoard::hex((1u << 21) | (1u << 7)), "mmio 678=200000",
                            "mmio 678=" + TnBoard::hex((1u << 21) | (1u << 8)), "mmio 678=200000", "mmio 690=0",
                            "mmio 770=" + TnBoard::hex(1u << 9), "smc 1f100=0", "msg 102", "mmio 678=200030"}));
    // The boot level is current again; the hardware levels were not reprogrammed.
    CHECK(e.dpm.current().count == 1 && e.dpm.current().levels[0].sclk_10khz == 30000);
    CHECK(e.dpm.disable() == TnDpmStatus::NotEnabled);
    TnState s;
    s.count = 1;
    s.levels[0].sclk_10khz = 20000;
    CHECK(e.dpm.set_state(s, true) == TnDpmStatus::NotEnabled);
    CHECK(e.dpm.set_power_source(false) == TnDpmStatus::NotEnabled);
    CHECK(e.dpm.force_level(TnForcedLevel::Low) == TnDpmStatus::NotEnabled);
    // Enabled again after a disable.
    CHECK(e.dpm.setup(e.cfg) == TnDpmStatus::Ok && e.dpm.enable() == TnDpmStatus::Ok);
  }
  {
    // Disabled before the late enable: no gating writes.
    Engine e;
    CHECK(e.start());
    CHECK(e.dpm.disable() == TnDpmStatus::Ok);
    CHECK(e.board.gpu.mmio.writes_to(kGbAddrConfig).empty());
  }
  {
    Engine e;
    CHECK(e.start());
    e.board.gpu.mmio.poke(kProfileIndex, 0x10);
    CHECK(e.dpm.disable() == TnDpmStatus::NotEntered);
    CHECK(!e.dpm.enabled() && (e.board.get(kDpmCntl) & 0xFF) == 0);
  }
  {
    Engine e;
    CHECK(e.start());
    e.board.responses[0x102] = 0xFE;
    CHECK(e.dpm.disable() == TnDpmStatus::SmuFailed && !e.dpm.enabled());
  }
  {
    Engine e(([] {
      TnDpmConfig c = config();
      c.bapm = true;
      return c;
    })());
    CHECK(e.start());
    CHECK(e.dpm.set_power_source(true) == TnDpmStatus::Ok);
    CHECK(e.dpm.set_power_source(false) == TnDpmStatus::Ok);
    CHECK(e.board.messages.size() == 2 && e.board.messages[0].id == 0x120 && e.board.messages[1].id == 0x121);
    e.board.grant = false;
    CHECK(e.dpm.set_power_source(true) == TnDpmStatus::MutexTimeout);
  }
}

TnState make_state(std::initializer_list<uint32_t> clocks) {
  TnState s;
  for (const uint32_t c : clocks) {
    TnLevel& l = s.levels[s.count];
    l.sclk_10khz = c;
    l.vid = static_cast<uint8_t>(0x50 - s.count);
    l.ds_divider = l.ss_divider = tn_sleep_divider_id(c, 0, true);
    l.display_wm = tn_display_watermark(s.count, static_cast<uint32_t>(clocks.size()), c);
    l.vce_wm = tn_vce_watermark(*clocks.begin());
    ++s.count;
  }
  return s;
}

void tn_set_state() {
  Engine e;
  CHECK(e.start());
  TnState s = make_state({10000, 25000, 35000, 60000});
  s.levels[1].force_nbps1 = true;
  s.levels[2].gnb_slow = false;
  CHECK(e.dpm.set_state(s, true) == TnDpmStatus::Ok);
  CHECK(e.dpm.level_count() == 4);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t base = 0x1F000 + 0x20 * i;
    const uint32_t c0 = e.board.get(base);
    const TnLevel& l = s.levels[i];
    CHECK((c0 & 0xFF) == 1 && ((c0 >> 8) & 0xFF) == pll_div(l.sclk_10khz) && ((c0 >> 16) & 0xFF) == 0x50u - i);
    CHECK(((e.board.get(base + 0x14) >> 16) & 0xFF) == pll_div(l.sclk_10khz / 2));
    CHECK(e.board.get(base + 4) == (l.ds_divider | (l.ss_divider << 8) | (uint32_t{l.display_wm} << 16) | (uint32_t{l.vce_wm} << 24)));
    CHECK(e.board.get(base + 0xC) == ((i == 2 ? 0u : 1u) | (i == 1 ? 1u << 8 : 0u)));
    CHECK(e.board.get(base + 0x10) == 30);
  }
  CHECK(e.board.get(kNbPstate) == 0);   // not an NB DPM board: NB_PSTATE_CONFIG untouched
  // Forced to level 0, waited for, levels, forced again, released; no BAPM message on this board; with UVD DPM the UVD step runs after
  // a rising state even without UVD clocks (only UVD_DPM_Config: no table, no clocks, no interval).
  CHECK(e.board.messages.size() == 4 && e.board.messages[0].id == 0x104 && e.board.messages[0].scratch == 0 &&
        e.board.messages[1].id == 0x104 && e.board.messages[2].id == 0x41 && e.board.messages[3].id == 0x124);
  CHECK(e.board.find("smc 1f1a0=0") == ~size_t{0} && e.board.find("smc 1f1a4=0") == ~size_t{0});
  CHECK(e.board.in_order({"mutex 1", "msg 104", "smc 1f000=" + TnBoard::hex(e.board.get(0x1F000)), "msg 104", "msg 41", "mutex 0"}));
  CHECK(e.uvd.calls.empty() && e.dpm.current().count == 4);
  // Two levels: the old levels 2 and 3 become invalid.
  CHECK(e.dpm.set_state(make_state({10000, 25000}), true) == TnDpmStatus::Ok);
  CHECK((e.board.get(0x1F040) & 0xFF) == 0 && (e.board.get(0x1F060) & 0xFF) == 0 && (e.board.get(0x1F020) & 0xFF) == 1);
  // The running level's clock.
  e.board.gpu.mmio.poke(kProfileIndex, 1u << 4);
  CHECK(e.dpm.current_sclk() == 25000);
  e.board.gpu.mmio.poke(kProfileIndex, 3u << 4);
  CHECK(e.dpm.current_sclk() == 0);
  e.board.gpu.mmio.poke(kProfileIndex, 0);
  // Failures change nothing.
  const uint32_t before = e.board.get(0x1F000);
  e.board.messages.clear();
  TnState empty;
  CHECK(e.dpm.set_state(empty, true) == TnDpmStatus::BadLevels);
  TnState six = make_state({10000, 20000, 30000, 40000, 50000});
  six.count = 6;
  CHECK(e.dpm.set_state(six, true) == TnDpmStatus::BadLevels);
  TnState badvid = make_state({20000});
  badvid.levels[0].vid = 0x80;
  CHECK(e.dpm.set_state(badvid, true) == TnDpmStatus::BadLevels);
  TnState badwm = make_state({20000});
  badwm.levels[0].display_wm = 2;
  CHECK(e.dpm.set_state(badwm, true) == TnDpmStatus::BadLevels);
  e.pll.fail_clock = 60000;
  CHECK(e.dpm.set_state(make_state({10000, 60000}), true) == TnDpmStatus::NoDivider);
  CHECK(e.board.get(0x1F000) == before && e.dpm.level_count() == 2 && e.board.messages.empty());
  e.pll.fail_clock = ~0u;
  e.board.responses[0x41] = 0xFE;
  CHECK(e.dpm.set_state(make_state({20000}), true) == TnDpmStatus::SmuFailed);
  CHECK(e.dpm.level_count() == 1);
  e.board.responses.clear();
  e.board.gpu.mmio.poke(kProfileIndex, 0x10);
  CHECK(e.dpm.set_state(make_state({20000, 30000}), true) == TnDpmStatus::NotEntered);
  CHECK(e.dpm.level_count() == 2);
  e.board.gpu.mmio.poke(kProfileIndex, 0);
  e.board.grant = false;
  CHECK(e.dpm.set_state(make_state({20000}), true) == TnDpmStatus::MutexTimeout && e.dpm.level_count() == 2);
}

void tn_set_state_nb_bapm() {
  TnDpmConfig c = config();
  c.nb_dpm_enable = true;
  c.bapm = true;
  Engine e(c);
  CHECK(e.start());
  TnState s = make_state({20000, 40000});
  s.nb = tn_nb_pstates(true, false);
  CHECK(e.dpm.set_state(s, false) == TnDpmStatus::Ok);
  CHECK(e.board.get(kNbPstate) == tn_nb_pstates(true, false).register_value());
  // BAPM for the power source first, NB_PSTATE_CONFIG after level 0 is reached and before the levels.
  CHECK(e.board.messages.size() == 5 && e.board.messages[0].id == 0x121);
  CHECK(e.board.in_order({"msg 121", "msg 104", "smc 1f5f8=" + TnBoard::hex(e.board.get(kNbPstate)),
                          "smc 1f000=" + TnBoard::hex(e.board.get(0x1F000)), "msg 41"}));
  e.board.messages.clear();
  CHECK(e.dpm.set_state(s, true) == TnDpmStatus::Ok && e.board.messages[0].id == 0x120);
}

void tn_uvd() {
  TnDpmConfig c = config();
  Engine e(c);
  CHECK(e.start());
  CHECK(e.dpm.late_enable() == TnDpmStatus::Ok);
  const TnAdjustInput in = adjust_input();
  // UVD starts with a faster state: the clocks after the levels, power gating off around them.
  TnState video = make_state({30000, 40000});
  video.vclk_10khz = in.uvd_table[1].vclk_10khz;
  video.dclk_10khz = in.uvd_table[1].dclk_10khz;
  video.uvd = tn_uvd_dividers(in.uvd_table, video.vclk_10khz, video.dclk_10khz);
  e.board.gpu.mmio.poke(kCgMiscReg, 0x7);
  e.board.messages.clear();
  CHECK(e.dpm.set_state(video, true) == TnDpmStatus::Ok);
  CHECK(e.board.get(kUvdDpmStates) == video.uvd.register_value());
  CHECK((e.board.gpu.mmio.peek(kCgMiscReg) & 0x7) == 0x5);
  CHECK(e.uvd.calls.size() == 1 && e.uvd.calls[0].vclk == video.vclk_10khz && e.uvd.calls[0].dclk == video.dclk_10khz);
  uint32_t interval = 0;
  CHECK(tn_uvd_dpm_interval(3000, 10000, 200, &interval) && e.board.get(kUvdDpmCntl) == interval);
  CHECK(e.board.messages.back().id == 0x124);
  const uint32_t pg_off = (1u << 21) | (1u << 7), pg_on = pg_off | (1u << 2);
  CHECK(e.board.in_order({"msg 41", "mmio 678=" + TnBoard::hex(pg_off), "smc 1f1a0=" + TnBoard::hex(video.uvd.register_value()),
                          "mmio 708=5", "smc 1f1a4=" + TnBoard::hex(interval), "msg 124", "mmio 678=" + TnBoard::hex(pg_on)}));
  // Another UVD state at the same speed: the table again and UVD_DPM_Config, no new clocks or interval.
  TnState video2 = video;
  video2.vclk_10khz = in.uvd_table[3].vclk_10khz;
  video2.dclk_10khz = in.uvd_table[3].dclk_10khz;
  video2.uvd = tn_uvd_dividers(in.uvd_table, video2.vclk_10khz, video2.dclk_10khz);
  const size_t cntl_writes = e.board.gpu.mmio.writes_to(0x204).size();
  (void)cntl_writes;
  CHECK(e.dpm.set_state(video2, true) == TnDpmStatus::Ok);
  CHECK(e.board.get(kUvdDpmStates) == video2.uvd.register_value() && e.uvd.calls.size() == 1);
  // UVD stops with a slower state: interval 0 before the levels are forced.
  e.board.messages.clear();
  e.board.log.clear();
  CHECK(e.dpm.set_state(make_state({20000}), true) == TnDpmStatus::Ok);
  CHECK(e.board.get(kUvdDpmCntl) == 0);
  CHECK(e.board.in_order({"mutex 1", "smc 1f1a4=0", "msg 124", "msg 104", "msg 41"}));
  CHECK(e.uvd.calls.size() == 1);
  // A UVD clock that cannot be set: reported, the state still changed.
  e.uvd.fail = true;
  CHECK(e.dpm.set_state(video, true) == TnDpmStatus::UvdClocksFailed);
  CHECK(e.dpm.current().vclk_10khz == video.vclk_10khz && e.dpm.level_count() == 2);
  // PM_TP of 0: the interval cannot be computed.
  e.uvd.fail = false;
  CHECK(e.dpm.set_state(make_state({20000}), true) == TnDpmStatus::Ok);
  e.board.set(kPmTp, 0);
  CHECK(e.dpm.set_state(video, true) == TnDpmStatus::NoInterval);
  e.board.set(kPmTp, 200);
  // UVD_DPM_Config refused.
  e.board.responses[0x124] = 0xFF;
  CHECK(e.dpm.set_state(make_state({20000}), true) == TnDpmStatus::SmuFailed);
  e.board.responses.clear();
  // Without UVD DPM: only the clocks, when they change.
  {
    TnDpmConfig c2 = config();
    c2.uvd_dpm = false;
    Engine f(c2);
    CHECK(f.start());
    CHECK(f.dpm.set_state(video, true) == TnDpmStatus::Ok);
    CHECK(f.uvd.calls.size() == 1 && f.board.get(kUvdDpmStates) == 0 && f.board.find("msg 124") == ~size_t{0});
    CHECK(f.dpm.set_state(video, true) == TnDpmStatus::Ok && f.uvd.calls.size() == 1);
    CHECK(f.dpm.set_state(make_state({20000}), true) == TnDpmStatus::Ok && f.uvd.calls.size() == 1);   // to zero: nothing
  }
}

void tn_force_and_thermal() {
  Engine e;
  CHECK(e.start());
  CHECK(e.dpm.force_level(TnForcedLevel::Low) == TnDpmStatus::Ok && e.board.messages.empty());   // one level
  CHECK(e.dpm.set_state(make_state({20000, 30000, 40000}), true) == TnDpmStatus::Ok);
  e.board.messages.clear();
  CHECK(e.dpm.force_level(TnForcedLevel::Low) == TnDpmStatus::Ok);
  CHECK(e.board.messages.size() == 1 && e.board.messages[0].id == 0x112 && e.board.messages[0].scratch == 2);
  CHECK(e.dpm.force_level(TnForcedLevel::Auto) == TnDpmStatus::Ok);
  CHECK(e.board.messages.size() == 2 && e.board.messages[1].id == 0x112 && e.board.messages[1].scratch == 0);
  CHECK(e.dpm.force_level(TnForcedLevel::High) == TnDpmStatus::NotSupported && e.board.messages.size() == 2);
  e.board.responses[0x112] = 0xFF;
  CHECK(e.dpm.force_level(TnForcedLevel::Low) == TnDpmStatus::SmuFailed);
  // The thermal range, clamped to 0 .. 255 degrees.
  e.board.gpu.mmio.poke(kThermalIntCtrl, 0x03000000);
  CHECK(e.dpm.set_thermal_range(-5000, 300000) == TnDpmStatus::Ok);
  CHECK(e.board.gpu.mmio.peek(kThermalIntCtrl) == (0x03000000u | ((255u + 49u) & 0xFF) | (49u << 8)));
  CHECK(e.dpm.set_thermal_range(60000, 100000) == TnDpmStatus::Ok);
  CHECK(e.board.gpu.mmio.peek(kThermalIntCtrl) == (0x03000000u | 149u | (109u << 8)));
  CHECK(e.dpm.set_thermal_range(100000, 60000) == TnDpmStatus::BadThermalRange);
  CHECK(e.board.gpu.mmio.peek(kThermalIntCtrl) == (0x03000000u | 149u | (109u << 8)));
}

void tn_dc_cac_register() {
  Engine e;
  CHECK(e.start());
  e.board.set(kCacAvrg, 0xFF00 | 12);
  e.dpm.update_dc_cac(60000, 2);
  CHECK(e.board.get(kDcCac) == tn_dc_cac(60000, 2, 12));
}

void tn_concurrent() {
  // Callers on several threads: each sequence holds the SMU mutex alone (the model sees 1, 0 pairs, never 1, 1).
  Engine e(([] {
    TnDpmConfig c = config();
    c.bapm = true;
    return c;
  })());
  CHECK(e.start());
  CHECK(e.dpm.late_enable() == TnDpmStatus::Ok);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&e, t] {
      for (int i = 0; i < 20; ++i) {
        TnState s = make_state({static_cast<uint32_t>(20000 + 1000 * t), 40000});
        CHECK(e.dpm.set_state(s, (i & 1) != 0) == TnDpmStatus::Ok);
        CHECK(e.dpm.set_power_source((i & 1) == 0) == TnDpmStatus::Ok);
        CHECK(e.dpm.force_level((i & 2) ? TnForcedLevel::Low : TnForcedLevel::Auto) == TnDpmStatus::Ok);
        e.dpm.update_dc_cac(60000, 1);
        (void)e.dpm.current_sclk();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  const std::vector<uint64_t> writes = e.board.gpu.mmio.writes_to(kSmcIntReq);
  bool alternating = writes.size() % 2 == 0;
  for (size_t i = 0; i < writes.size(); ++i) alternating = alternating && writes[i] == (i % 2 == 0 ? 1u : 0u);
  CHECK(alternating);
  CHECK(e.dpm.level_count() == 2);
  CHECK(e.dpm.disable() == TnDpmStatus::Ok);
}

}  // namespace

int main() {
  sumo_service();
  sumo_alt_vddnb();
  tn_mailbox();
  tn_mutex();
  tn_rules();
  tn_tables();
  tn_adjust();
  tn_setup();
  tn_enable_order();
  tn_enable_failures();
  tn_late_enable_defaults();
  tn_late_enable_options();
  tn_disable();
  tn_set_state();
  tn_set_state_nb_bapm();
  tn_uvd();
  tn_force_and_thermal();
  tn_dc_cac_register();
  tn_concurrent();
  if (g_failed) {
    printf("AmdEvergreenTrinityDpmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenTrinityDpmTest: all passed\n");
  return 0;
}
