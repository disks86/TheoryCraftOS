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
// written here again from the document (u/p, watermarks, sleep dividers, NB P-states, DC CAC, TTT, interval), the enable order as an
// event log, the state change, disable, BAPM by board, and the failure paths (DPM already on, PM_TP 0, no divider, mutex never granted,
// bad levels, DPM that does not start).
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdEvergreenGpu.hpp"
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
    for (const uint32_t reg : {kCgFtv, kGeneralPwrmgt, kCgCgVoltageCntl, kSclkPwrmgtCntl}) {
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
}

// ---- Trinity DPM sequences

TnDpmConfig config() {
  TnDpmConfig c;
  c.xclk_10khz = 10000;
  c.htc_celsius = 100;
  c.htc_hysteresis = 5;
  return c;
}

void tn_enable_order() {
  TnBoard board;
  FakePll pll;
  board.set(kPmTp, 200);
  board.set(kDpmCntl, 0x00050000);   // a stale boot state value
  board.gpu.mmio.poke(kSclkPwrmgtCntl, (1u << 21) | (1u << 4) | (1u << 5));
  board.gpu.mmio.poke(kCgCgVoltageCntl, 1u << 9);
  AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);
  TnLevel boot;
  boot.sclk_10khz = 30000;
  boot.vid = 0x40;
  CHECK(dpm.enable(config(), boot) == TnDpmStatus::Ok);
  CHECK(dpm.enabled() && dpm.level_count() == 1);
  // Level 0: divider of 30000 and of 15000, the VID, LVRT 0, valid.
  const uint32_t cntl0 = board.get(0x1F000);
  CHECK((cntl0 & 0xFF) == 1 && ((cntl0 >> 8) & 0xFF) == pll_div(30000) && ((cntl0 >> 16) & 0xFF) == 0x40 && (cntl0 >> 24) == 0);
  CHECK(((board.get(0x1F014) >> 16) & 0xFF) == pll_div(15000));
  // One level: DISPLAY_WM 0, VCE_WM 0 (30000 >= 20000), deep sleep 5 for both dividers.
  CHECK(board.get(0x1F004) == (5u | (5u << 8)));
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
  // A second enable is refused.
  CHECK(dpm.enable(config(), boot) == TnDpmStatus::AlreadyEnabled);
  // Without auto-throttle TTT is not touched.
  {
    TnBoard b2;
    FakePll p2;
    b2.set(kPmTp, 200);
    b2.gpu.mmio.poke(kSclkPwrmgtCntl, 1u << 21);
    AmdEvergreenTrinityDpm d2(b2.gpu.hw, p2);
    TnDpmConfig c = config();
    c.auto_thermal_throttle = false;
    CHECK(d2.enable(c, boot) == TnDpmStatus::Ok);
    CHECK(b2.find("smc 1f10c=" + TnBoard::hex(tn_ttt_value(100, 5))) == ~size_t{0} && b2.get(kTtCntl) == 0);
  }
}

void tn_enable_failures() {
  TnLevel boot;
  boot.sclk_10khz = 30000;
  {
    TnBoard board;
    FakePll pll;
    board.set(kDpmCntl, 1);
    AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);
    CHECK(dpm.enable(config(), boot) == TnDpmStatus::AlreadyEnabled);
    CHECK(!dpm.enabled() && board.messages.empty());
    CHECK(board.gpu.mmio.writes_to(kSmcIntReq) == (std::vector<uint64_t>{1, 0}));
  }
  {
    TnBoard board;
    FakePll pll;
    board.grant = false;
    AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);
    CHECK(dpm.enable(config(), boot) == TnDpmStatus::MutexTimeout);
    CHECK(board.find("mmio 690=c00033") == ~size_t{0});
  }
  {
    TnBoard board;
    FakePll pll;
    pll.fail_clock = 15000;   // the sclk / 2 divider
    AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);
    CHECK(dpm.enable(config(), boot) == TnDpmStatus::NoDivider);
    CHECK(board.get(0x1F000) == 0 && !dpm.enabled());
  }
  {
    TnBoard board;
    FakePll pll;
    AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);   // PM_TP 0
    CHECK(dpm.enable(config(), boot) == TnDpmStatus::NoInterval);
    CHECK(board.get(kDpmCntl) == 0 && !dpm.enabled());
  }
  {
    TnBoard board;
    FakePll pll;
    board.set(kPmTp, 200);
    AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);
    TnLevel bad;
    CHECK(dpm.enable(config(), bad) == TnDpmStatus::BadLevels);
    bad.sclk_10khz = 30000;
    bad.vid = 0x80;
    CHECK(dpm.enable(config(), bad) == TnDpmStatus::BadLevels);
    bad.vid = 0;
    bad.sclk_10khz = 0x1000000;
    CHECK(dpm.enable(config(), bad) == TnDpmStatus::BadLevels);
  }
  {
    // DYNAMIC_PM_EN never comes: started, but reported.
    TnBoard board;
    FakePll pll;
    board.set(kPmTp, 200);
    AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);
    CHECK(dpm.enable(config(), boot) == TnDpmStatus::NotEntered);
    CHECK(dpm.enabled() && board.messages.size() == 2 && board.messages[1].id == 0x121);
  }
  {
    // The level index never reaches 0.
    TnBoard board;
    FakePll pll;
    board.set(kPmTp, 200);
    board.gpu.mmio.poke(kSclkPwrmgtCntl, 1u << 21);
    board.gpu.mmio.poke(kProfileIndex, 0x20);
    AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);
    CHECK(dpm.enable(config(), boot) == TnDpmStatus::NotEntered);
  }
  {
    TnBoard board;
    FakePll pll;
    board.set(kPmTp, 200);
    board.gpu.mmio.poke(kSclkPwrmgtCntl, 1u << 21);
    board.responses[0x102] = 0xFF;
    AmdEvergreenTrinityDpm dpm(board.gpu.hw, pll);
    CHECK(dpm.enable(config(), boot) == TnDpmStatus::SmuFailed);
    CHECK(board.messages.size() == 2);   // BAPM off is still sent
  }
  CHECK(std::string(tn_dpm_status_name(TnDpmStatus::NoInterval)) == "no sclk DPM interval");
}

struct Enabled {
  TnBoard board;
  FakePll pll;
  AmdEvergreenTrinityDpm dpm{board.gpu.hw, pll};
  explicit Enabled(uint16_t vendor = 0) {
    board.set(kPmTp, 200);
    board.gpu.mmio.poke(kSclkPwrmgtCntl, 1u << 21);
    TnDpmConfig c = config();
    c.subsystem_vendor = vendor;
    TnLevel boot;
    boot.sclk_10khz = 30000;
    CHECK(dpm.enable(c, boot) == TnDpmStatus::Ok);
    board.messages.clear();
  }
};

void tn_set_state() {
  Enabled e;
  TnLevel levels[4];
  const uint32_t clocks[4] = {10000, 25000, 35000, 60000};
  for (uint32_t i = 0; i < 4; ++i) {
    levels[i].sclk_10khz = clocks[i];
    levels[i].vid = static_cast<uint8_t>(0x50 - i);
  }
  levels[1].force_nbps1 = true;
  levels[2].gnb_slow = false;
  CHECK(e.dpm.set_state(levels, 4, false, false) == TnDpmStatus::Ok);
  CHECK(e.dpm.level_count() == 4);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t base = 0x1F000 + 0x20 * i;
    const uint32_t c0 = e.board.get(base);
    CHECK((c0 & 0xFF) == 1 && ((c0 >> 8) & 0xFF) == pll_div(clocks[i]) && ((c0 >> 16) & 0xFF) == 0x50u - i);
    CHECK(((e.board.get(base + 0x14) >> 16) & 0xFF) == pll_div(clocks[i] / 2));
    const uint32_t ds = tn_sleep_divider_id(clocks[i], 0, true);
    const uint32_t wm = (i == 0 || clocks[i] < 30000) ? 0u : 1u;
    const uint32_t vce = clocks[i] < 20000 ? 1u : 0u;
    CHECK(e.board.get(base + 4) == (ds | (ds << 8) | (wm << 16) | (vce << 24)));
    CHECK(e.board.get(base + 0xC) == ((i == 2 ? 0u : 1u) | (i == 1 ? 1u << 8 : 0u)));
    CHECK(e.board.get(base + 0x10) == 30);
  }
  CHECK(e.board.get(kNbPstate) == tn_nb_pstates(false, false).register_value());
  // Forced to level 0 first, released after.
  CHECK(e.board.messages.size() == 2 && e.board.messages[0].id == 0x104 && e.board.messages[0].scratch == 0 &&
        e.board.messages[1].id == 0x41);
  CHECK(e.board.in_order({"mutex 1", "msg 104", "smc 1f000=" + TnBoard::hex(e.board.get(0x1F000)), "msg 41", "mutex 0"}));
  // A video state of two levels: the top level loses GNB slow, the old levels 2 and 3 become invalid.
  CHECK(e.dpm.set_state(levels, 2, true, false) == TnDpmStatus::Ok);
  CHECK((e.board.get(0x1F040) & 0xFF) == 0 && (e.board.get(0x1F060) & 0xFF) == 0);
  CHECK((e.board.get(0x1F00C) & 0xFF) == 1 && (e.board.get(0x1F02C) & 0xFF) == 0);
  CHECK(((e.board.get(0x1F024) >> 16) & 0xFF) == 1);   // two levels: level 1 DISPLAY_WM 1
  CHECK(e.board.get(kNbPstate) == tn_nb_pstates(true, false).register_value());
  // Failures change nothing.
  const uint32_t before = e.board.get(0x1F000);
  CHECK(e.dpm.set_state(levels, 0, false, false) == TnDpmStatus::BadLevels);
  CHECK(e.dpm.set_state(levels, 9, false, false) == TnDpmStatus::BadLevels);
  CHECK(e.dpm.set_state(nullptr, 1, false, false) == TnDpmStatus::BadLevels);
  e.pll.fail_clock = 60000;
  CHECK(e.dpm.set_state(levels, 4, false, false) == TnDpmStatus::NoDivider);
  CHECK(e.board.get(0x1F000) == before && e.dpm.level_count() == 2);
  e.pll.fail_clock = ~0u;
  e.board.responses[0x41] = 0xFE;
  CHECK(e.dpm.set_state(levels, 1, false, false) == TnDpmStatus::SmuFailed);
  CHECK(e.dpm.level_count() == 1);
}

void tn_disable_and_bapm() {
  {
    Enabled e;
    CHECK(e.dpm.set_power_source(true) == TnDpmStatus::Ok && e.board.messages.empty());   // not the BAPM board
    CHECK(e.dpm.disable() == TnDpmStatus::Ok);
    CHECK(!e.dpm.enabled());
    CHECK((e.board.gpu.mmio.peek(kCgCgVoltageCntl) & (1u << 9)) != 0);
    CHECK((e.board.get(kDpmCntl) & 0xFF) == 0 && (e.board.get(kDpmCntl) >> 24) == 0);
    CHECK(e.board.messages.size() == 2 && e.board.messages[0].id == 0x121 && e.board.messages[1].id == 0x102 &&
          e.board.messages[1].scratch == 0);
    CHECK(e.dpm.disable() == TnDpmStatus::NotEnabled);
    TnLevel l;
    l.sclk_10khz = 20000;
    CHECK(e.dpm.set_state(&l, 1, false, false) == TnDpmStatus::NotEnabled);
    CHECK(e.dpm.set_power_source(false) == TnDpmStatus::NotEnabled);
  }
  {
    Enabled e(0x1462);
    CHECK(e.dpm.set_power_source(true) == TnDpmStatus::Ok);
    CHECK(e.dpm.set_power_source(false) == TnDpmStatus::Ok);
    CHECK(e.board.messages.size() == 2 && e.board.messages[0].id == 0x120 && e.board.messages[1].id == 0x121);
    e.board.grant = false;
    CHECK(e.dpm.set_power_source(true) == TnDpmStatus::MutexTimeout);
  }
}

void tn_dc_cac_register() {
  Enabled e;
  e.board.set(kCacAvrg, 0xFF00 | 12);
  e.dpm.update_dc_cac(60000, 2);
  CHECK(e.board.get(kDcCac) == tn_dc_cac(60000, 2, 12));
}

void tn_concurrent() {
  // Callers on several threads: each sequence holds the SMU mutex alone (the model sees 1, 0 pairs, never 1, 1).
  Enabled e(0x1462);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&e, t] {
      TnLevel l[2];
      l[0].sclk_10khz = 20000 + 1000 * t;
      l[1].sclk_10khz = 40000;
      for (int i = 0; i < 20; ++i) {
        CHECK(e.dpm.set_state(l, 2, (i & 1) != 0, false) == TnDpmStatus::Ok);
        CHECK(e.dpm.set_power_source((i & 1) == 0) == TnDpmStatus::Ok);
        e.dpm.update_dc_cac(60000, 1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  const std::vector<uint64_t> writes = e.board.gpu.mmio.writes_to(kSmcIntReq);
  bool alternating = writes.size() % 2 == 0;
  for (size_t i = 0; i < writes.size(); ++i) alternating = alternating && writes[i] == (i % 2 == 0 ? 1u : 0u);
  CHECK(alternating);
  CHECK(e.dpm.level_count() == 2);
}

}  // namespace

int main() {
  sumo_service();
  sumo_alt_vddnb();
  tn_mailbox();
  tn_mutex();
  tn_rules();
  tn_enable_order();
  tn_enable_failures();
  tn_set_state();
  tn_disable_and_bapm();
  tn_dc_cac_register();
  tn_concurrent();
  if (g_failed) {
    printf("AmdEvergreenTrinityDpmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenTrinityDpmTest: all passed\n");
  return 0;
}
