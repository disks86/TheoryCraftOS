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

// The PCODE transaction and the DG1 start-up wait of docs/Hardware/Intel/Gen12XeLP.md section 6.4, against a mailbox model on the GT
// register model. The model (written from 6.4): a write with bit 31 runs the command at once, puts its status in bits 7:0 and clears bit
// 31; command 0x7e answers DATA0 = 1 once the firmware is "initialised" (after `ready_after` commands), else 0. `busy` keeps bit 31 set.
#include <stdio.h>
#include <atomic>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPcode.hpp"

using namespace hardware::intel_xelp;
using drivertest::FakeIntelXeLpGt;
using hardware::intel_mem::IntelMemPcode;
using hardware::intel_mem::PcodeStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

struct MailboxModel {
  explicit MailboxModel(FakeIntelXeLpGt& gt) : gt(gt) {
    gt.regs.define(IntelMemPcode::kData0);
    gt.regs.define(IntelMemPcode::kData1);
    gt.regs.define(IntelMemPcode::kMailbox).on_write([this](uint64_t v) {
      if ((v & (1u << 31)) == 0 || busy.load()) return;
      ++commands;
      if ((v & 0xFF) == 0x7e) {
        ++status_commands;
        last_request = static_cast<uint32_t>(this->gt.regs.peek(IntelMemPcode::kData0));
        this->gt.regs.poke(IntelMemPcode::kData0, status_commands > ready_after ? 1u : 0u);
      }
      this->gt.regs.poke(IntelMemPcode::kMailbox, error.load());
    });
  }
  void set_busy(bool b) {
    busy = b;
    gt.regs.poke(IntelMemPcode::kMailbox, b ? 0x80000000u : 0u);
  }
  FakeIntelXeLpGt& gt;
  std::atomic<bool> busy{false};
  std::atomic<uint32_t> error{0};
  uint32_t ready_after = 0;
  uint32_t commands = 0, status_commands = 0;
  uint32_t last_request = 0xdead;
};

struct Rig {
  Rig() : gt(Platform::Dg1), mailbox(gt), pcode(gt.regs, gt.rig.time, gt.rig.device), xelp(gt.regs, gt.rig.time, pcode) {}
  FakeIntelXeLpGt gt;
  MailboxModel mailbox;
  IntelMemPcode pcode;
  XeLpPcode xelp;
};

}  // namespace

static void test_request() {
  // The reply after three tries: DATA0 = request each time, 10 us between tries.
  {
    Rig r;
    r.mailbox.ready_after = 3;
    uint32_t last = 0;
    CHECK(r.xelp.request(IntelMemPcode::command(0x7e), 0x55, 1, 1, 1000, &last) == PcodeStatus::Ok);
    CHECK(last == 1 && r.mailbox.status_commands == 4 && r.mailbox.last_request == 0x55);
    CHECK(r.gt.rig.time.total_delay_us() == 3 * XeLpPcode::kRequestPollUs);
    // The command word goes with bit 31 and DATA1 = 0.
    const std::vector<uint64_t> words = r.gt.regs.writes_to(IntelMemPcode::kMailbox);
    CHECK(!words.empty() && words.back() == (0x80000000u | 0x7e));
    CHECK(r.gt.regs.writes_to(IntelMemPcode::kData1).back() == 0);
  }
  // Never acknowledged: Timeout after the limit, polling every 10 us.
  {
    Rig r;
    r.mailbox.ready_after = 1u << 30;
    CHECK(r.xelp.request(IntelMemPcode::command(0x7e), 0, 1, 1, 1000) == PcodeStatus::Timeout);
    CHECK(r.gt.rig.time.total_delay_us() >= 1000 && r.mailbox.status_commands >= 100 && r.mailbox.status_commands <= 102);
  }
  // A firmware error ends the transaction at once.
  {
    Rig r;
    r.mailbox.ready_after = 1u << 30;
    r.mailbox.error = 0x11;   // rejected
    CHECK(r.xelp.request(IntelMemPcode::command(0x7e), 0, 1, 1, 1000) == PcodeStatus::Rejected);
    CHECK(r.mailbox.status_commands == 1);
  }
  // The mailbox busy before the command: nothing written, Busy.
  {
    Rig r;
    r.mailbox.set_busy(true);
    CHECK(r.xelp.request(IntelMemPcode::command(0x7e), 0, 1, 1, 1000) == PcodeStatus::Busy);
    CHECK(r.mailbox.commands == 0);
  }
}

static void test_dg1_init() {
  // Ready at once.
  {
    Rig r;
    CHECK(r.xelp.wait_dg1_init() == XeLpPcode::InitResult::Ready);
    CHECK(!r.xelp.report().first_pass_failed && r.mailbox.status_commands == 1 && r.mailbox.last_request == 0);
  }
  // The firmware finishes after a few status queries.
  {
    Rig r;
    r.mailbox.ready_after = 5;
    CHECK(r.xelp.wait_dg1_init() == XeLpPcode::InitResult::Ready && r.mailbox.status_commands == 6);
  }
  // The mailbox stays busy for 12 s: the 10 s pass fails, the 180 s pass succeeds once it frees.
  {
    Rig r;
    r.mailbox.set_busy(true);
    r.gt.rig.time.at(12'000'000, [&] { r.mailbox.set_busy(false); });
    CHECK(r.xelp.wait_dg1_init() == XeLpPcode::InitResult::ReadyAfterRetry);
    CHECK(r.xelp.report().first_pass_failed && r.gt.rig.time.now_us() >= 12'000'000);
  }
  // The status command fails in the first pass (a firmware error), then works: both steps run again.
  {
    Rig r;
    r.mailbox.error = 2;
    uint32_t seen = 0;
    r.gt.regs.define(IntelMemPcode::kData1).on_write([&](uint64_t) {
      if (++seen == 2) r.mailbox.error = 0;   // the second command (the retry pass) succeeds
    });
    CHECK(r.xelp.wait_dg1_init() == XeLpPcode::InitResult::ReadyAfterRetry);
    CHECK(r.xelp.report().first_pass_failed && r.mailbox.status_commands == 2);
  }
  // Busy for good: 10 s, then 180 s, then the probe is deferred.
  {
    Rig r;
    r.mailbox.set_busy(true);
    CHECK(r.xelp.wait_dg1_init() == XeLpPcode::InitResult::Defer);
    CHECK(r.xelp.report().mailbox_free_failed && r.xelp.report().status == PcodeStatus::Busy);
    CHECK(r.gt.rig.time.now_us() >= XeLpPcode::kInitTimeoutUs + XeLpPcode::kRetryTimeoutUs);
    CHECK(r.mailbox.commands == 0);
  }
  // A dead device: no waiting at all.
  {
    Rig r;
    r.gt.regs.set_dead(true);
    CHECK(r.xelp.wait_dg1_init() == XeLpPcode::InitResult::Dead && r.gt.rig.time.total_delay_us() == 0);
  }
}

int main() {
  test_request();
  test_dg1_init();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpPcodeTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXeLpPcodeTest: all passed\n");
  return 0;
}
