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

// Host test of the Cloud AI 100 MHI host controller (QcomAicMhi) and the first-stage image load (QcomAicBhi) against the device model of
// tests/FakeQcomAicMhi.hpp (docs/Hardware/Qualcomm/CloudAi100.md 5-8, 10.1): exact register sequences of power-up, READY/M0, BHI and BHIe; the
// structures in host memory; event processing, channel commands and transfers in both directions; every timeout, link-down reads, device errors and
// allocation failure at every index. Single-threaded (tests/KernelStubs.cpp with src/Kernel/Sync.cpp): every wait runs the event pass itself.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeQcomAicMhi.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBhi.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"

using namespace hardware::qcom_aic;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeQcomAicMhi;
using Write = drivertest::RegisterModel::Write;
using Model = FakeQcomAicMhi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Listener final : IMhiListener {
  std::vector<int> ees;
  std::vector<int> states;
  struct Transfer {
    uint32_t channel;
    uint64_t cookie;
    uint32_t bytes;
    CompletionCode code;
  };
  std::vector<Transfer> transfers;
  void on_execution_environment(reg::ExecEnv ee) override { ees.push_back(static_cast<int>(ee)); }
  void on_mhi_state(uint8_t state) override { states.push_back(state); }
  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override { transfers.push_back({channel, cookie, bytes, code}); }
};

struct Bench {
  DmaArena arena;
  FakeDriverTime time;
  Model model;
  Listener listener;
  QcomAicMhi mhi;
  explicit Bench(Family family = Family::Aic100) : mhi(model.regs, time, arena, family_config(family)) { mhi.set_listener(&listener); }
  // map, initialize, power-up in PBL and M0, as after a successful SBL load.
  bool up() {
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    return mhi.map() == MhiStatus::Ok && mhi.initialize() == MhiStatus::Ok && mhi.power_up(&ee) == MhiStatus::Ok && mhi.enter_m0() == MhiStatus::Ok;
  }
  void expect_clean(int line) {
    if (!model.violations.empty() || !model.regs.violations().empty()) {
      printf("FAILED line %d: model violations:\n", line);
      for (const std::string& v : model.violations) printf("  %s\n", v.c_str());
      for (const std::string& v : model.regs.violations()) printf("  %s\n", v.c_str());
      ++g_failed;
    }
  }
};

std::vector<uint8_t> pattern(uint64_t bytes, uint8_t seed) {
  std::vector<uint8_t> v(bytes);
  for (uint64_t i = 0; i < bytes; ++i) v[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 9));
  return v;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------

void test_map() {
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.bhi_offset() == Model::kBhiOff && b.mhi.bhie_offset() == 0);
    CHECK(b.model.regs.read_count(0x2c) == 0);   // AIC100 loads over BHI: BHIEOFF is not needed
  }
  {
    Bench b(Family::Aic200);
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.bhie_offset() == Model::kBhieOff);
  }
  {
    Bench b;
    b.model.regs.poke(0x28, 4096 - 0xc4);   // the BHI block would leave the space
    CHECK(b.mhi.map() == MhiStatus::BadOffset);
    b.model.regs.poke(0x28, 0x302);
    CHECK(b.mhi.map() == MhiStatus::BadOffset);
  }
  {
    Bench b(Family::Aic200);
    b.model.regs.poke(0x2c, 0xfa0);
    CHECK(b.mhi.map() == MhiStatus::BadOffset);
  }
  {
    Bench b;
    b.model.regs.set_dead(true);
    CHECK(b.mhi.map() == MhiStatus::LinkDown);
  }
}

void test_initialize() {
  Bench b;
  CHECK(b.mhi.map() == MhiStatus::Ok);
  CHECK(b.mhi.power_up(nullptr) == MhiStatus::NotReady);
  CHECK(b.mhi.initialize() == MhiStatus::Ok && b.mhi.initialized());
  CHECK(b.mhi.initialize() == MhiStatus::Ok);   // twice: nothing new
  const uint64_t cc = b.mhi.channel_context_bus();
  for (uint32_t channel = 0; channel < 128; ++channel) {
    const uint32_t chtype = b.model.context_word(cc, channel, 4);
    if (channel < 26) {
      CHECK((b.model.context_word(cc, channel, 0) & 0xff) == 0 && chtype == ((channel & 1) ? 2u : 1u) && b.model.context_word(cc, channel, 8) == 0);
      CHECK(b.model.context_qword(cc, channel, 12) == 0 && b.model.context_qword(cc, channel, 20) == 0);
    } else {
      CHECK(chtype == 0);
    }
  }
  const uint64_t ec = b.mhi.event_context_bus();
  CHECK(b.model.context_word(ec, 0, 0) == 0 && b.model.context_word(ec, 0, 4) == 1 && b.model.context_word(ec, 0, 8) == 0);
  const uint64_t ering = b.model.context_qword(ec, 0, 12);
  CHECK(b.model.context_qword(ec, 0, 20) == 32 * 16 && (ering & 511) == 0 && b.model.context_qword(ec, 0, 28) == ering && b.model.context_qword(ec, 0, 36) == ering);
  const uint64_t xc = b.mhi.command_context_bus();
  const uint64_t cring = b.model.context_qword(xc, 0, 12);
  CHECK(b.model.context_qword(xc, 0, 20) == 128 * 16 && (cring & 2047) == 0 && b.model.context_qword(xc, 0, 28) == cring);
  b.mhi.release();
  CHECK(!b.mhi.initialized() && b.arena.live_device_allocations() == 0);
  // The AIC200 VF: only its own channels get a context.
  {
    Bench vf(Family::Aic200Vf);
    CHECK(vf.mhi.map() == MhiStatus::Ok && vf.mhi.initialize() == MhiStatus::Ok);
    CHECK(vf.model.context_word(vf.mhi.channel_context_bus(), 2, 4) == 0 && vf.model.context_word(vf.mhi.channel_context_bus(), 10, 4) == 1);
  }
  // Allocation failure at every index.
  for (uint32_t n = 0;; ++n) {
    Bench f;
    CHECK(f.mhi.map() == MhiStatus::Ok);
    f.arena.fail_after(n);
    const MhiStatus status = f.mhi.initialize();
    if (status == MhiStatus::Ok) {
      CHECK(n >= 5);
      break;
    }
    CHECK(status == MhiStatus::NoMemory && f.arena.live_device_allocations() == 0 && !f.mhi.initialized());
    if (n > 16) break;
  }
}

void test_power_up() {
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok);
    b.model.regs.poke(Model::kBhiOff + 0x20, 7);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.power_up(&ee) == MhiStatus::Ok && ee == reg::ExecEnv::Pbl && b.mhi.exec_env() == reg::ExecEnv::Pbl);
    CHECK(b.model.regs.writes_to(Model::kBhiOff + 0x20) == std::vector<uint64_t>{0});
    CHECK(b.model.regs.writes_to(Model::kMhiCtrl).empty());   // not in SYS_ERR: no reset
  }
  const uint8_t allowed[] = {0, 5, 6, 2};   // PBL, PTHRU, EDL, AMSS (7.3 step 2)
  for (uint8_t value : allowed) {
    Bench b;
    b.model.set_exec_env(value);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::Ok && static_cast<uint8_t>(ee) == value);
  }
  const uint8_t refused[] = {1, 3, 4, 7};
  for (uint8_t value : refused) {
    Bench b;
    b.model.set_exec_env(value);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok);
    CHECK(b.mhi.power_up(&ee) == MhiStatus::WrongEnvironment && static_cast<uint8_t>(ee) == value);
  }
  {
    Bench b;
    b.model.set_exec_env(9);   // not an environment at all
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::WrongEnvironment);
  }
  {
    // 7.3 step 3: SYS_ERR. RESET set, polled every 25 ms until clear, INTVEC written again.
    Bench b;
    b.model.set_state(0xff, false, true);
    b.model.reset_reads = 3;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.power_up(&ee) == MhiStatus::Ok);
    CHECK(b.model.regs.wrote_in_order({{Model::kBhiOff + 0x20, 0}, {Model::kMhiCtrl, 2}, {Model::kBhiOff + 0x20, 0}}));
    CHECK(b.model.regs.peek(Model::kBhiOff + 0x20) == 0 && b.time.total_delay_us() == 3 * 25'000);
    b.expect_clean(__LINE__);
  }
  {
    Bench b;
    b.model.set_state(0xff, false, true);
    b.model.reset_reads = 1'000'000;   // never clears
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.power_up(&ee) == MhiStatus::Timeout && b.time.total_delay_us() >= 2'000'000);
    CHECK(b.model.regs.writes_to(Model::kBhiOff + 0x20).size() == 1);
  }
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok);
    b.model.regs.set_dead(true);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.power_up(&ee) == MhiStatus::LinkDown);
  }
}

void test_m0() {
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.power_up(&ee) == MhiStatus::Ok);
    b.model.regs.poke(Model::kMhiCfg, 0x07038080u);   // NHWER 7, NER 3: both replaced, the channel counts kept
    const uint64_t from = b.model.regs.write_count();
    CHECK(b.mhi.enter_m0() == MhiStatus::Ok && b.mhi.mhi_state() == 2);
    b.expect_clean(__LINE__);
    const uint64_t cc = b.mhi.channel_context_bus(), ec = b.mhi.event_context_bus(), xc = b.mhi.command_context_bus();
    const uint64_t ering = b.model.context_qword(ec, 0, 12);
    const uint64_t last = ering + 31 * 16;
    const uint32_t cfg1 = 0x07018080u, cfg2 = 0x00018080u;
    const std::vector<Write> expected = {
        {0x5c, cc >> 32},           {0x58, cc & 0xffffffffu},   {0x64, ec >> 32},         {0x60, ec & 0xffffffffu},   {0x6c, xc >> 32},
        {0x68, xc & 0xffffffffu},   {0x84, 0},                  {0x80, 0},                {0x9c, 0},                  {0x98, 0},
        {0x8c, 0xffffffffu},        {0x88, 0xfffffffeu},        {0xa4, 0xffffffffu},      {0xa0, 0xfffffffeu},        {0x10, cfg1},
        {0x10, cfg2},               {Model::kErdbOff + 4, last >> 32}, {Model::kErdbOff, last & 0xffffffffu}, {0x38, 0x200},
    };
    CHECK(b.model.regs.wrote_in_order(expected));
    // Exactly those up to the M0 request.
    std::vector<Write> all = b.model.regs.writes();
    std::vector<Write> head(all.begin() + static_cast<long>(from), all.begin() + static_cast<long>(from + expected.size()));
    bool same = head.size() == expected.size();
    for (uint64_t i = 0; same && i < head.size(); ++i) same = head[i].offset == expected[i].offset && head[i].value == expected[i].value;
    CHECK(same);
    CHECK(b.model.context_qword(ec, 0, 36) >= ering);   // the event context's wp moved with the events given back
    // The M0 doorbell round: the wake doorbell asserted, then released.
    CHECK(b.model.wake_writes == (std::vector<uint64_t>{1, 0}));
    CHECK(b.listener.states == std::vector<int>{2});
    CHECK(b.mhi.chdb_offset() == Model::kChdbOff && b.mhi.erdb_offset() == Model::kErdbOff);
    CHECK(b.model.regs.writes_to(Model::kChdbOff + 8 * 127 + 4) == (std::vector<uint64_t>{0, 0}));   // the wake doorbell is a 64-bit doorbell too
  }
  {
    Bench b;
    b.model.regs.poke(0x18, 4096 - 8 * 127);   // CHDBOFF: the wake doorbell would not fit
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::Ok);
    CHECK(b.mhi.enter_m0() == MhiStatus::BadOffset);
    CHECK(b.model.regs.writes_to(0x58).empty());   // nothing programmed
  }
  {
    Bench b;
    b.model.regs.poke(0x20, 4088);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::Ok);
    CHECK(b.mhi.enter_m0() == MhiStatus::BadOffset);
  }
  {
    Bench b;
    b.model.set_state(0, false);   // never READY
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::Ok);
    CHECK(b.mhi.enter_m0() == MhiStatus::Timeout && b.time.total_delay_us() >= 2'000'000);
    CHECK(b.model.regs.writes_to(0x58).empty());
  }
  {
    Bench b;
    b.model.send_m0 = false;   // the device never reports M0
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::Ok);
    CHECK(b.mhi.enter_m0() == MhiStatus::Timeout && b.time.total_delay_us() >= 2'000'000);
    CHECK(b.mhi.start_channel(2) == MhiStatus::Timeout);   // the command is never answered either (no M0: the model refuses it)
  }
  {
    Bench b;
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::Ok);
    b.model.regs.set_dead(true);
    CHECK(b.mhi.enter_m0() == MhiStatus::LinkDown);
  }
  {
    // Mission mode (a warm restart in AMSS): the M0 round also rings the event-ring doorbell.
    Bench b;
    b.model.set_exec_env(2);
    CHECK(b.up());
    CHECK(b.model.regs.writes_to(Model::kErdbOff).size() >= 2);
    b.expect_clean(__LINE__);
  }
}

void test_qtimer_and_reset() {
  {
    Bench b;
    uint64_t ticks = 0;
    CHECK(b.mhi.read_qtimer(&ticks) == MhiStatus::Ok && ticks == b.model.qtimer);
    b.model.qtimer_high_moves = 1;
    const uint64_t before = b.model.qtimer;
    CHECK(b.mhi.read_qtimer(&ticks) == MhiStatus::Ok && ticks == ((before + (uint64_t{1} << 32)) & ~uint64_t{0xffffffff}) + (before & 0xffffffff));
    b.model.qtimer_high_moves = 10;
    CHECK(b.mhi.read_qtimer(&ticks) == MhiStatus::DeviceError);
    b.model.regs.set_dead(true);
    CHECK(b.mhi.read_qtimer(&ticks) == MhiStatus::LinkDown);
    CHECK(QcomAicMhi::soc_hw_version() == 0x60110200);
    b.expect_clean(__LINE__);   // SOC_HW_VERSION never read
  }
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok);
    uint32_t serial = 0;
    CHECK(b.mhi.read_serial_number(&serial) == MhiStatus::Ok && serial == 0x5e71a1u);
    b.mhi.soc_reset();
    CHECK(b.model.soc_resets == 1 && b.model.regs.writes_to(0xb0) == std::vector<uint64_t>{1} && b.model.regs.read_count(0xb0) == 1);
  }
  {
    // 7.9: the card left in SBL. Reset, then EXECENV every second until PBL (all-ones while it resets).
    Bench b;
    b.model.set_exec_env(1);
    reg::ExecEnv ee = reg::ExecEnv::Fp;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::WrongEnvironment && ee == reg::ExecEnv::Sbl);
    b.model.reset_dead_reads = 3;
    CHECK(b.mhi.recover_from_sbl() == MhiStatus::Ok && b.model.soc_resets == 1);
    CHECK(b.time.total_delay_us() == 4 * 1'000'000 && b.mhi.exec_env() == reg::ExecEnv::Pbl);
    CHECK(b.mhi.power_up(&ee) == MhiStatus::Ok && ee == reg::ExecEnv::Pbl && b.mhi.enter_m0() == MhiStatus::Ok);
    b.expect_clean(__LINE__);
  }
  {
    Bench b;
    b.model.set_exec_env(1);
    b.model.ee_after_reset = 1;   // stays in SBL
    CHECK(b.mhi.map() == MhiStatus::Ok);
    CHECK(b.mhi.recover_from_sbl() == MhiStatus::Timeout && b.time.total_delay_us() >= 25'000'000 && b.time.total_delay_us() <= 26'000'000);
  }
}

void test_channels_and_transfers() {
  Bench b;
  CHECK(b.up());
  // 7.6: a pair, uplink first; each START waits for its completion.
  CHECK(b.mhi.start_pair(2) == MhiStatus::Ok && b.mhi.channel_started(2) && b.mhi.channel_started(3));
  CHECK(b.model.commands == (std::vector<uint32_t>{(2u << 24) | (18u << 16), (3u << 24) | (18u << 16)}));
  CHECK(b.model.channel_state(2) == 2 && b.model.channel_state(3) == 2);
  const uint64_t cc = b.mhi.channel_context_bus();
  CHECK(b.model.context_qword(cc, 2, 20) == 32 * 16 && b.model.context_word(cc, 2, 0) == (2u | (2u << 8)));   // RUNNING written by the device, burst mode disabled kept
  CHECK(b.mhi.start_pair(2) == MhiStatus::Ok && b.model.commands.size() == 2);   // already started
  CHECK(b.mhi.start_pair(3) == MhiStatus::BadChannel && b.mhi.start_channel(26) == MhiStatus::BadChannel && b.mhi.start_channel(127) == MhiStatus::BadChannel);
  CHECK(b.mhi.start_pair(10) == MhiStatus::Ok && b.mhi.free_elements(10) == 127);
  // A three-buffer message: CHAIN, CHAIN, IEOT; the device gets one message; three completions, in order.
  std::vector<std::vector<uint8_t>> seen;
  b.model.on_message = [&](uint32_t channel, const std::vector<uint8_t>& message) {
    if (channel == 2) seen.push_back(message);
  };
  hardware::driver::DmaBuffer data;
  CHECK(data.allocate(b.arena, 3 * 4096));
  const std::vector<uint8_t> bytes = pattern(3 * 4096, 3);
  data.view().copy_from(ConstByteView(bytes.data(), bytes.size()));
  const QcomAicMhi::Buffer message[] = {{data.bus(), 4096, 11}, {data.bus() + 4096, 4096, 12}, {data.bus() + 8192, 100, 13}};
  CHECK(b.mhi.queue(2, ArrayView<const QcomAicMhi::Buffer>(message)) == MhiStatus::Ok);
  CHECK(seen.size() == 1 && seen[0] == std::vector<uint8_t>(bytes.begin(), bytes.begin() + 8192 + 100));
  CHECK(b.mhi.free_elements(2) == 28);
  CHECK(b.mhi.process_events() == MhiStatus::Ok);
  CHECK(b.listener.transfers.size() == 3 && b.listener.transfers[0].cookie == 11 && b.listener.transfers[1].cookie == 12 && b.listener.transfers[2].cookie == 13);
  CHECK(b.listener.transfers[0].bytes == 4096 && b.listener.transfers[2].bytes == 100 && b.listener.transfers[2].code == CompletionCode::Eot);
  CHECK(b.mhi.free_elements(2) == 31);
  // Refusals: nothing queued.
  const QcomAicMhi::Buffer zero[] = {{data.bus(), 0, 1}};
  const QcomAicMhi::Buffer large[] = {{data.bus(), 0x10000, 1}};
  CHECK(b.mhi.queue(2, ArrayView<const QcomAicMhi::Buffer>(zero)) == MhiStatus::BadArgument);
  CHECK(b.mhi.queue(2, ArrayView<const QcomAicMhi::Buffer>(large)) == MhiStatus::BadArgument);
  CHECK(b.mhi.queue(3, ArrayView<const QcomAicMhi::Buffer>(message)) == MhiStatus::BadChannel);
  CHECK(b.mhi.queue(12, ArrayView<const QcomAicMhi::Buffer>(message)) == MhiStatus::BadChannel);   // not started
  CHECK(b.mhi.queue(2, ArrayView<const QcomAicMhi::Buffer>()) == MhiStatus::BadArgument);
  std::vector<QcomAicMhi::Buffer> many(32, QcomAicMhi::Buffer{data.bus(), 16, 99});
  CHECK(b.mhi.queue(2, ArrayView<const QcomAicMhi::Buffer>(many.data(), many.size())) == MhiStatus::RingFull);
  CHECK(b.mhi.free_elements(2) == 31 && seen.size() == 1);
  // Receive buffers: IEOT; the device writes into them; the byte counts and OVERFLOW.
  hardware::driver::DmaBuffer rx;
  CHECK(rx.allocate(b.arena, 2 * 512));
  CHECK(b.mhi.post_receive(3, {rx.bus(), 512, 21}) == MhiStatus::Ok && b.mhi.post_receive(3, {rx.bus() + 512, 512, 22}) == MhiStatus::Ok);
  CHECK(b.mhi.post_receive(2, {rx.bus(), 512, 21}) == MhiStatus::BadChannel);
  b.listener.transfers.clear();
  CHECK(b.model.send(3, pattern(40, 9)) && b.model.send(3, pattern(600, 1)));
  CHECK(b.mhi.process_events() == MhiStatus::Ok);
  CHECK(b.listener.transfers.size() == 2 && b.listener.transfers[0].cookie == 21 && b.listener.transfers[0].bytes == 40 &&
        b.listener.transfers[0].code == CompletionCode::Eot && b.listener.transfers[1].cookie == 22 && b.listener.transfers[1].bytes == 512 &&
        b.listener.transfers[1].code == CompletionCode::Overflow);
  CHECK(ConstByteView(rx.view().data(), 40).equals(ConstByteView(pattern(40, 9).data(), 40)));
  // A ring full of receive buffers.
  for (uint32_t i = 0; i < 31; ++i) CHECK(b.mhi.post_receive(3, {rx.bus(), 512, 100 + i}) == MhiStatus::Ok);
  CHECK(b.mhi.post_receive(3, {rx.bus(), 512, 200}) == MhiStatus::RingFull);
  // Reset of a channel with buffers pending: each completes with no code, the context is DISABLED, the ring freed.
  b.listener.transfers.clear();
  CHECK(b.mhi.reset_channel(3) == MhiStatus::Ok && !b.mhi.channel_started(3));
  CHECK(b.listener.transfers.size() == 31 && b.listener.transfers[0].cookie == 100 && b.listener.transfers[30].code == CompletionCode::Invalid);
  CHECK((b.model.context_word(cc, 3, 0) & 0xff) == 0 && b.model.context_qword(cc, 3, 12) == 0);
  CHECK(b.model.commands.back() == ((3u << 24) | (16u << 16)));
  CHECK(b.mhi.stop_channel(2) == MhiStatus::Ok && b.model.channel_state(2) == 4 && b.model.commands.back() == ((2u << 24) | (17u << 16)));
  CHECK(b.mhi.stop_channel(3) == MhiStatus::BadChannel);
  b.expect_clean(__LINE__);
  CHECK(b.mhi.device_errors() == 0);
}

void test_event_ring() {
  Bench b;
  CHECK(b.up());
  CHECK(b.mhi.start_pair(12) == MhiStatus::Ok);
  hardware::driver::DmaBuffer rx;
  CHECK(rx.allocate(b.arena, 512));
  // 100 messages through a 32-element event ring: the device holds events back while the ring is full; each pass gives them back.
  uint32_t received = 0;
  for (uint32_t i = 0; i < 100; ++i) {
    CHECK(b.mhi.post_receive(13, {rx.bus(), 512, i}) == MhiStatus::Ok);
    CHECK(b.model.send(13, pattern(10 + i, static_cast<uint8_t>(i))));
    if (i % 40 == 39) {
      uint32_t processed = 0;
      CHECK(b.mhi.process_events(&processed) == MhiStatus::Ok && processed > 0);
    }
    if (b.mhi.free_elements(13) == 0) (void)b.mhi.process_events();
  }
  while (b.mhi.process_events() == MhiStatus::Ok && b.listener.transfers.size() < 100) {
    uint32_t processed = 0;
    (void)b.mhi.process_events(&processed);
    if (processed == 0) break;
  }
  for (const Listener::Transfer& t : b.listener.transfers) received += t.channel == 13;
  CHECK(received == 100 && b.listener.transfers[99].cookie == 99 && b.listener.transfers[99].bytes == 109);
  b.expect_clean(__LINE__);
  // Device errors: an event for an element that is not pending; an event ring pointer outside the ring.
  b.model.emit(rx.bus(), 2, 0x22, 13, 4);   // ptr is not an element of the ring
  CHECK(b.mhi.process_events() == MhiStatus::DeviceError && b.mhi.device_errors() == 1);
  b.model.emit(0, 2, 0x22, 5, 4);           // a channel that is not started
  CHECK(b.mhi.process_events() == MhiStatus::DeviceError && b.mhi.device_errors() == 2);
  b.model.emit(0, 9, 0x40, 0, 0);           // an environment that does not exist
  CHECK(b.mhi.process_events() == MhiStatus::DeviceError && b.mhi.device_errors() == 3);
  const uint64_t ec = b.mhi.event_context_bus();
  const uint64_t good = b.model.context_qword(ec, 0, 28);
  uint64_t bad = good + 8;
  memcpy(hardware::driver::dma_pointer(ec + 28), &bad, 8);
  CHECK(b.mhi.process_events() == MhiStatus::DeviceError && b.mhi.device_errors() == 4);
  memcpy(hardware::driver::dma_pointer(ec + 28), &good, 8);
  CHECK(b.mhi.process_events() == MhiStatus::Ok);
  // EE events reach the listener and exec_env().
  b.model.change_exec_env(2);
  CHECK(b.mhi.process_events() == MhiStatus::Ok && b.mhi.exec_env() == reg::ExecEnv::Amss && b.listener.ees.back() == 2);
  // DB_MODE: the channel doorbell rung again while elements are pending; nothing completes.
  CHECK(b.mhi.post_receive(13, {rx.bus(), 512, 500}) == MhiStatus::Ok);
  const uint64_t rings = b.model.regs.writes_to(Model::kChdbOff + 8 * 13).size();
  const uint64_t done = b.listener.transfers.size();
  b.model.emit(0, 0x6, 0x22, 13, 0);
  CHECK(b.mhi.process_events() == MhiStatus::Ok && b.model.regs.writes_to(Model::kChdbOff + 8 * 13).size() == rings + 1 && b.listener.transfers.size() == done);
}

void test_command_failures() {
  {
    Bench b;
    CHECK(b.up());
    b.model.command_code = 0x10;   // UNDEFINED
    CHECK(b.mhi.start_channel(2) == MhiStatus::CommandFailed && !b.mhi.channel_started(2));
    CHECK((b.model.context_word(b.mhi.channel_context_bus(), 2, 0) & 0xff) == 0 && b.model.context_qword(b.mhi.channel_context_bus(), 2, 12) == 0);
    b.model.command_code = 1;
    CHECK(b.mhi.start_pair(2) == MhiStatus::Ok);
    CHECK(b.arena.live_device_allocations() > 0);
  }
  {
    Bench b;
    CHECK(b.up());
    b.model.bad_command_pointer = true;
    CHECK(b.mhi.start_channel(2) == MhiStatus::Timeout && b.mhi.device_errors() >= 1 && !b.mhi.channel_started(2));
  }
  {
    // The downlink START fails: the uplink is reset again.
    Bench b;
    CHECK(b.up());
    CHECK(b.mhi.start_channel(2) == MhiStatus::Ok);
    b.model.command_code = 0x11;
    CHECK(b.mhi.start_channel(3) == MhiStatus::CommandFailed);
    b.model.command_code = 1;
    CHECK(b.mhi.reset_channel(2) == MhiStatus::Ok && !b.mhi.channel_started(2));
  }
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok);
    CHECK(b.mhi.start_channel(2) == MhiStatus::NotReady);   // the doorbells are not known before M0
  }
  {
    // Allocation failure at every index of a channel start.
    for (uint32_t n = 0; n < 8; ++n) {
      Bench b;
      CHECK(b.up());
      const uint64_t device = b.arena.live_device_allocations(), heap = b.arena.live_heap_allocations();
      b.arena.fail_after(n);
      const MhiStatus status = b.mhi.start_channel(10);
      if (status == MhiStatus::Ok) {
        CHECK(n >= 2);
        break;
      }
      CHECK(status == MhiStatus::NoMemory && b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap && b.model.commands.empty());
    }
  }
  {
    Bench b(Family::Aic200);
    CHECK(b.up());
    CHECK(b.mhi.start_pair(4) == MhiStatus::BadChannel && b.mhi.start_pair(20) == MhiStatus::BadChannel && b.mhi.start_pair(2) == MhiStatus::Ok);
  }
}

void test_power_down() {
  Bench b;
  CHECK(b.up());
  CHECK(b.mhi.start_pair(2) == MhiStatus::Ok);
  b.model.set_exec_env(1);
  const uint64_t intvec = b.model.regs.writes_to(Model::kBhiOff + 0x20).size();
  CHECK(b.mhi.power_down() == MhiStatus::Ok);
  CHECK(!b.mhi.channel_started(2) && b.mhi.mhi_state() == 0);
  CHECK(b.model.regs.writes_to(Model::kBhiOff + 0x20).size() == intvec + 1);
  CHECK(b.model.regs.writes_to(Model::kMhiCtrl).back() == 0x202);   // RESET set (the M0 request still in the field)
  // The rings are empty again and the structures kept: M0 once more.
  b.model.set_state(0, true);
  CHECK(b.mhi.enter_m0() == MhiStatus::Ok && b.mhi.start_pair(2) == MhiStatus::Ok);
  b.mhi.release();
  CHECK(b.arena.live_device_allocations() == 0);
  {
    Bench d;
    CHECK(d.up());
    d.model.reset_reads = 1'000'000;
    CHECK(d.mhi.power_down() == MhiStatus::Timeout);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------ BHI, BHIe

void test_bhi() {
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok);
    const std::vector<uint8_t> image = pattern(100'000, 5);
    QcomAicSessionIds ids(0x1234);
    BhiError error;
    const uint64_t from = b.model.regs.write_count();
    CHECK(bhi_load(b.model.regs, b.mhi.bhi_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), ids, &error) == BhiStatus::Ok);
    CHECK(b.model.images.size() == 1 && b.model.images[0] == image);
    const uint32_t base = Model::kBhiOff;
    const std::vector<Write> all = b.model.regs.writes();
    CHECK(all.size() - from == 5);
    CHECK(all[from].offset == base + 0x2c && all[from].value == 0 && all[from + 1].offset == base + 0x0c && all[from + 2].offset == base + 0x08 &&
          all[from + 3].offset == base + 0x10 && all[from + 3].value == 100'000 && all[from + 4].offset == base + 0x18);
    CHECK(b.model.sessions.size() == 1 && b.model.sessions[0] != 0 && (b.model.sessions[0] >> 30) == 0);
    CHECK(b.arena.live_device_allocations() == 0);   // the buffer lives only for the load
    b.expect_clean(__LINE__);
    // Session IDs: nonzero, 30 bits, not repeating at once.
    uint32_t previous = 0;
    for (int i = 0; i < 1000; ++i) {
      const uint32_t id = ids.next();
      CHECK(id != 0 && id <= 0x3fffffffu && id != previous);
      previous = id;
    }
  }
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok);
    b.model.bhi_result = 3;
    const std::vector<uint8_t> image = pattern(4096, 1);
    QcomAicSessionIds ids(7);
    BhiError error;
    CHECK(bhi_load(b.model.regs, b.mhi.bhi_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), ids, &error) == BhiStatus::Failed);
    CHECK(error.status == 3 && error.errcode == 0xe1 && error.errdbg1 == 0xd1 && error.errdbg2 == 0xd2 && error.errdbg3 == 0xd3);
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    Bench b;
    CHECK(b.mhi.map() == MhiStatus::Ok);
    b.model.bhi_result = 0;
    const std::vector<uint8_t> image = pattern(4096, 1);
    QcomAicSessionIds ids(7);
    BhiError error;
    CHECK(bhi_load(b.model.regs, b.mhi.bhi_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), ids, &error) == BhiStatus::Timeout);
    CHECK(b.time.total_delay_us() >= 2'000'000 && b.arena.live_device_allocations() == 0);
    CHECK(bhi_load(b.model.regs, b.mhi.bhi_offset(), b.time, b.arena, ConstByteView(), ids, &error) == BhiStatus::BadImage);
    b.arena.fail_after(0);
    CHECK(bhi_load(b.model.regs, b.mhi.bhi_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), ids, &error) == BhiStatus::NoMemory);
    b.arena.clear_failures();
    b.model.regs.set_dead(true);
    CHECK(bhi_load(b.model.regs, b.mhi.bhi_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), ids, &error) == BhiStatus::LinkDown);
  }
  CHECK(std::string(bhi_status_name(BhiStatus::Failed)) == "device refused the image");
}

void test_bhie() {
  const uint32_t segment = 512 * 1024;
  CHECK(bhie_segment_count(0, segment) == 0 && bhie_segment_count(1, segment) == 1 && bhie_segment_count(segment, segment) == 1 &&
        bhie_segment_count(segment + 1, segment) == 2);
  {
    Bench b(Family::Aic200);
    CHECK(b.mhi.map() == MhiStatus::Ok);
    const std::vector<uint8_t> image = pattern(2 * segment + 12345, 8);
    QcomAicSessionIds ids(99);
    BhiError error;
    const uint64_t from = b.model.regs.write_count();
    CHECK(bhie_load(b.model.regs, b.mhi.bhie_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), segment, ids, &error) == BhiStatus::Ok);
    CHECK(b.model.images.size() == 1 && b.model.images[0] == image);
    const uint32_t base = Model::kBhieOff;
    const std::vector<Write> all = b.model.regs.writes();
    CHECK(all.size() - from == 4 && all[from].offset == base + 0x30 && all[from + 1].offset == base + 0x2c && all[from + 2].offset == base + 0x34 &&
          all[from + 2].value == 3 * 16 && all[from + 3].offset == base + 0x3c);
    CHECK(b.arena.live_device_allocations() == 0);
    b.expect_clean(__LINE__);
  }
  {
    Bench b(Family::Aic200);
    CHECK(b.mhi.map() == MhiStatus::Ok);
    const std::vector<uint8_t> image = pattern(segment + 1, 8);
    QcomAicSessionIds ids(99);
    BhiError error;
    b.model.bhie_result = 3;
    CHECK(bhie_load(b.model.regs, b.mhi.bhie_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), segment, ids, &error) == BhiStatus::Failed);
    CHECK(error.status == 3);
    b.model.bhie_result = 0;   // never finishes: the status left by the failed load (another sequence number) must not count
    CHECK(bhie_load(b.model.regs, b.mhi.bhie_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), segment, ids, &error) == BhiStatus::Timeout);
    CHECK(bhie_load(b.model.regs, b.mhi.bhie_offset(), b.time, b.arena, ConstByteView(), segment, ids, &error) == BhiStatus::BadImage);
    // Allocation failure at every index (the table, two segments; the segment list on the heap).
    b.model.bhie_result = 2;
    for (uint32_t n = 0; n < 10; ++n) {
      b.arena.fail_after(n);
      const BhiStatus status =
          bhie_load(b.model.regs, b.mhi.bhie_offset(), b.time, b.arena, ConstByteView(image.data(), image.size()), segment, ids, &error);
      b.arena.clear_failures();
      CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
      if (status == BhiStatus::Ok) {
        CHECK(n >= 4);
        break;
      }
      CHECK(status == BhiStatus::NoMemory);
    }
  }
}

// The first part of the boot (7.3-7.6 for an AIC100 in PBL): power-up, BHI, M0, the EE event to SBL, the SBL channels.
void test_boot_to_sbl() {
  Bench b;
  reg::ExecEnv ee = reg::ExecEnv::Fp;
  CHECK(b.mhi.map() == MhiStatus::Ok && b.mhi.initialize() == MhiStatus::Ok && b.mhi.power_up(&ee) == MhiStatus::Ok && ee == reg::ExecEnv::Pbl);
  const std::vector<uint8_t> sbl = pattern(1 << 20, 0x5b);
  QcomAicSessionIds ids(b.time.now_us());
  BhiError error;
  CHECK(bhi_load(b.model.regs, b.mhi.bhi_offset(), b.time, b.arena, ConstByteView(sbl.data(), sbl.size()), ids, &error) == BhiStatus::Ok);
  CHECK(b.mhi.enter_m0() == MhiStatus::Ok);
  (void)b.mhi.process_events();
  CHECK(b.mhi.exec_env() == reg::ExecEnv::Sbl && b.listener.ees == std::vector<int>{1});
  for (const reg::ChannelPair& pair : reg::kChannelPairs)
    if (pair.env == reg::ChannelEnv::Sbl && family_has_channel(b.mhi.config(), pair)) CHECK(b.mhi.start_pair(pair.uplink) == MhiStatus::Ok);
  CHECK(b.mhi.channel_started(2) && b.mhi.channel_started(13) && b.mhi.channel_started(21) && !b.mhi.channel_started(10));
  b.expect_clean(__LINE__);
  CHECK(std::string(mhi_status_name(MhiStatus::BadOffset)) == "MHI register offset out of range");
}

}  // namespace

int main() {
  test_map();
  test_initialize();
  test_power_up();
  test_m0();
  test_qtimer_and_reset();
  test_channels_and_transfers();
  test_event_ring();
  test_command_failures();
  test_power_down();
  test_bhi();
  test_bhie();
  test_boot_to_sbl();
  if (g_failed) {
    printf("QcomAicMhiTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("QcomAicMhiTest: all passed\n");
  return 0;
}
