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

// Host test of the amdgpu core's SR-IOV support (AmdgpuCore.md 6.7, 7.1 step 2) against register models: capability detection, the
// access-path table, the RLCG exchange (GRBM redirection, the handshake, every error status, the time-out after 50000 polls of 10 us),
// the VFi exchange (kept GRBM values, statuses, 100-poll time-out), and the mailbox with a model host (acknowledge, replies, FAIL and
// unrecoverable answers, the five attempts, the eleven reset-access requests, init data, FLR), and several threads sharing one RLCG.
#include <stdio.h>
#include <map>
#include <thread>
#include <vector>
#include "FakeAmdCoreDevice.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCoreDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarWords = 0x20000;
constexpr uint32_t kGcBases[] = {0x2000, 0xA000};   // GC segment 0 and 1 bases (word units)

void test_detection() {
  CHECK(detect_virtualization(0, false) == 0);
  CHECK(detect_virtualization(0, true) == sriov_cap::kPassthrough);
  CHECK(detect_virtualization(kIovFuncIovEnabled, false) == sriov_cap::kIovEnabled);
  const uint32_t vf = detect_virtualization(kIovFuncIovEnabled | kIovFuncIsVf, true);
  CHECK(vf == (sriov_cap::kIovEnabled | sriov_cap::kIsVf | sriov_cap::kRuntime));
  CHECK(sriov_is_vf(vf) && sriov_runtime(vf) && !sriov_passthrough(vf));
  CHECK(detect_virtualization(0xFFFFFFFFu, false) == 0);
  CHECK(detect_virtualization(0xFFFFFFFFu, true) == sriov_cap::kPassthrough);
}

void test_routes() {
  using namespace reg_access_feature;
  const uint32_t vf_runtime = sriov_cap::kIsVf | sriov_cap::kRuntime;
  const uint32_t vf_full = sriov_cap::kIsVf;
  const VfAccess gc_read{RegisterClass::kGc, false, false};
  const VfAccess gc_write{RegisterClass::kGc, true, false};
  const VfAccess gc_marked{RegisterClass::kGc, true, true};
  const VfAccess mm_marked{RegisterClass::kMmhub, true, true};
  const VfAccess mm_write{RegisterClass::kMmhub, true, false};
  const VfAccess other{RegisterClass::kOther, true, true};
  // Bare metal / passthrough: direct.
  CHECK(vf_route(0, kGcThroughRlc, RlcInterface::kRlcg, gc_read).path == VfPath::kDirect);
  CHECK(vf_route(sriov_cap::kPassthrough, kGcThroughRlc, RlcInterface::kRlcg, gc_read).path == VfPath::kDirect);
  // Runtime: KIQ.
  CHECK(vf_route(vf_runtime, 0, RlcInterface::kRlcg, gc_read).path == VfPath::kKiq);
  CHECK(vf_route(vf_runtime, 0, RlcInterface::kNone, other).path == VfPath::kKiq);
  // Exclusive, no RLCG: direct.
  CHECK(vf_route(vf_full, kGcThroughRlc | kMmhubThroughRlc, RlcInterface::kNone, gc_write).path == VfPath::kDirect);
  // Exclusive with RLCG, GC bit: every GC access.
  VfRoute r = vf_route(vf_full, kGcThroughRlc, RlcInterface::kRlcg, gc_read);
  CHECK(r.path == VfPath::kRlc && r.command == RlcCommand::kGcRead);
  r = vf_route(vf_full, kGcThroughRlc, RlcInterface::kRlcg, gc_write);
  CHECK(r.path == VfPath::kRlc && r.command == RlcCommand::kGcWrite);
  // Without the GC bit: only marked GC writes, as legacy writes.
  CHECK(vf_route(vf_full, 0, RlcInterface::kRlcg, gc_write).path == VfPath::kDirect);
  CHECK(vf_route(vf_full, 0, RlcInterface::kRlcg, gc_read).path == VfPath::kDirect);
  r = vf_route(vf_full, 0, RlcInterface::kRlcg, gc_marked);
  CHECK(r.path == VfPath::kRlc && r.command == RlcCommand::kLegacyGcWrite);
  // MMHUB: marked writes with bit 1.
  r = vf_route(vf_full, kMmhubThroughRlc, RlcInterface::kRlcg, mm_marked);
  CHECK(r.path == VfPath::kRlc && r.command == RlcCommand::kMmhubWrite);
  CHECK(vf_route(vf_full, 0, RlcInterface::kRlcg, mm_marked).path == VfPath::kDirect);
  CHECK(vf_route(vf_full, kMmhubThroughRlc, RlcInterface::kRlcg, mm_write).path == VfPath::kDirect);
  CHECK(vf_route(vf_full, ~0u, RlcInterface::kRlcg, other).path == VfPath::kDirect);
  // VFi: GC read/write only.
  r = vf_route(vf_full, kGcThroughRlc, RlcInterface::kVfi, gc_write);
  CHECK(r.path == VfPath::kRlc && r.command == RlcCommand::kGcWrite);
  CHECK(vf_route(vf_full, kMmhubThroughRlc, RlcInterface::kVfi, mm_marked).path == VfPath::kDirect);
  CHECK(vf_route(vf_full, 0, RlcInterface::kVfi, gc_marked).path == VfPath::kDirect);
  // Interface per GC version.
  CHECK(rlc_interface(IpVersion{8, 0, 0}, true) == RlcInterface::kNone);
  CHECK(rlc_interface(IpVersion{9, 4, 1}, true) == RlcInterface::kRlcg);
  CHECK(rlc_interface(IpVersion{12, 0, 1}, true) == RlcInterface::kRlcg);
  CHECK(rlc_interface(IpVersion{11, 0, 0}, false) == RlcInterface::kNone);
  CHECK(rlc_interface(IpVersion{12, 1, 0}, false) == RlcInterface::kVfi);
}

void test_rlcg_registers() {
  RlcgRegisters r;
  CHECK(rlcg_registers(IpVersion{9, 0, 1}, ArrayView<const uint32_t>(kGcBases, 2), &r));
  CHECK(r.scratch0 == 0xA000 + 0x2040 && r.scratch1 == 0xA000 + 0x2041 && r.scratch2 == 0xA000 + 0x2042 && r.scratch3 == 0xA000 + 0x2043);
  CHECK(r.grbm_gfx_index == 0xA000 + 0x2200);
  CHECK(r.grbm_gfx_cntl == 0x2000 + 0x0022);
  CHECK(r.spare_int == 0xA000 + 0x4CCC);
  CHECK(rlcg_registers(IpVersion{10, 1, 10}, ArrayView<const uint32_t>(kGcBases, 2), &r));
  CHECK(r.grbm_gfx_cntl == 0x2000 + 0x0DC2 && r.spare_int == 0xA000 + 0x4CCC);
  CHECK(rlcg_registers(IpVersion{10, 3, 0}, ArrayView<const uint32_t>(kGcBases, 2), &r));
  CHECK(r.grbm_gfx_cntl == 0x2000 + 0x0DC2 && r.spare_int == 0xA000 + 0x4CA5);
  CHECK(rlcg_registers(IpVersion{10, 3, 2}, ArrayView<const uint32_t>(kGcBases, 2), &r));
  CHECK(r.spare_int == 0xA000 + 0x4CCC);
  CHECK(rlcg_registers(IpVersion{11, 0, 0}, ArrayView<const uint32_t>(kGcBases, 2), &r));
  CHECK(r.grbm_gfx_cntl == 0xA000 + 0x0900 && r.spare_int == 0xA000 + 0x098D);
  CHECK(rlcg_registers(IpVersion{12, 0, 0}, ArrayView<const uint32_t>(kGcBases, 2), &r));
  CHECK(r.grbm_gfx_cntl == 0xA000 + 0x0900 && r.spare_int == 0xA000 + 0x098D);
  CHECK(!rlcg_registers(IpVersion{12, 1, 0}, ArrayView<const uint32_t>(kGcBases, 2), &r));
  CHECK(!rlcg_registers(IpVersion{8, 1, 0}, ArrayView<const uint32_t>(kGcBases, 2), &r));
  CHECK(!rlcg_registers(IpVersion{9, 0, 1}, ArrayView<const uint32_t>(kGcBases, 1), &r));   // no segment 1
  const uint32_t huge[] = {0x2000, 0xFFFFF000u};
  CHECK(!rlcg_registers(IpVersion{9, 0, 1}, ArrayView<const uint32_t>(huge, 2), &r));      // wraps
}

// A model RLC: on the spare interrupt it carries out SCRATCH_REG1's command on a register file of its own and reports a status.
struct FakeRlc {
  FakeRlc(FakeAmdCoreDevice& dev, const RlcgRegisters& r) : dev(dev), r(r) {
    dev.bar.define(uint64_t{r.spare_int} * 4).on_write([this](uint64_t) { run(); });
  }
  void run() {
    ++interrupts;
    const uint32_t cmd_word = static_cast<uint32_t>(dev.bar.peek(uint64_t{r.scratch1} * 4));
    if (hang) return;
    const uint32_t offset = cmd_word & 0xFFFFF;
    const uint32_t command = cmd_word >> 28;
    commands.push_back(command);
    if (error) {
      dev.bar.poke(uint64_t{r.scratch1} * 4, error);
      return;
    }
    if (command == 1) dev.bar.poke(uint64_t{r.scratch0} * 4, regs[offset]);
    else regs[offset] = static_cast<uint32_t>(dev.bar.peek(uint64_t{r.scratch0} * 4));
    dev.bar.poke(uint64_t{r.scratch1} * 4, 0);
  }
  FakeAmdCoreDevice& dev;
  RlcgRegisters r;
  std::map<uint32_t, uint32_t> regs;
  std::vector<uint32_t> commands;
  uint32_t error = 0;
  bool hang = false;
  int interrupts = 0;
};

void test_rlcg_exchange() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  RlcgRegisters regs;
  CHECK(rlcg_registers(IpVersion{11, 0, 0}, ArrayView<const uint32_t>(kGcBases, 2), &regs));
  FakeRlc rlc(dev, regs);
  AmdCoreRlcg rlcg(mmio, regs);
  // A write: SCRATCH_REG0 = value, SCRATCH_REG1 = offset | command << 28, spare = 1, in that order.
  dev.bar.clear_log();
  CHECK(rlcg.write(0x1234, 0xDEADBEEF, RlcCommand::kGcWrite) == RlcgStatus::kOk);
  CHECK(rlc.regs[0x1234] == 0xDEADBEEF);
  CHECK(dev.bar.wrote_in_order({{uint64_t{regs.scratch0} * 4, 0xDEADBEEF}, {uint64_t{regs.scratch1} * 4, 0x1234},
                                {uint64_t{regs.spare_int} * 4, 1}}));
  CHECK(rlcg.write(0x2345, 5, RlcCommand::kMmhubWrite) == RlcgStatus::kOk);
  CHECK(rlc.commands.back() == 2);
  dev.bar.clear_log();
  CHECK(rlcg.write(0x2346, 6, RlcCommand::kLegacyGcWrite) == RlcgStatus::kOk);
  CHECK(dev.bar.writes_to(uint64_t{regs.scratch1} * 4) == std::vector<uint64_t>({0x80002346u}));
  // A read: the result comes back through SCRATCH_REG0.
  uint32_t v = 0;
  rlc.regs[0x777] = 0x12345678;
  CHECK(rlcg.read(0x777, &v) == RlcgStatus::kOk && v == 0x12345678);
  CHECK(rlc.commands.back() == 1);
  // A "read" command passed to write() is refused without touching the device.
  dev.bar.clear_log();
  CHECK(rlcg.write(0x777, 1, RlcCommand::kGcRead) == RlcgStatus::kBadRequest);
  CHECK(rlcg.read(0x100000, &v) == RlcgStatus::kBadRequest);
  CHECK(dev.bar.write_count() == 0);
  // GRBM_GFX_CNTL / GRBM_GFX_INDEX: redirected to SCRATCH_REG2/3, no handshake; legacy also writes the register.
  const int before = rlc.interrupts;
  CHECK(rlcg.write(regs.grbm_gfx_cntl, 0x31, RlcCommand::kGcWrite) == RlcgStatus::kOk);
  CHECK(dev.bar.peek(uint64_t{regs.scratch2} * 4) == 0x31 && dev.bar.peek(uint64_t{regs.grbm_gfx_cntl} * 4) == 0);
  CHECK(rlcg.write(regs.grbm_gfx_index, 0xE0000000u, RlcCommand::kLegacyGcWrite) == RlcgStatus::kOk);
  CHECK(dev.bar.peek(uint64_t{regs.scratch3} * 4) == 0xE0000000u && dev.bar.peek(uint64_t{regs.grbm_gfx_index} * 4) == 0xE0000000u);
  CHECK(rlc.interrupts == before);
  // Error statuses.
  rlc.error = 0x04000000u;
  CHECK(rlcg.write(0x10, 1, RlcCommand::kGcWrite) == RlcgStatus::kGateDisabled);
  rlc.error = 0x02000000u;
  CHECK(rlcg.write(0x10, 1, RlcCommand::kGcWrite) == RlcgStatus::kWrongOperation);
  rlc.error = 0x01000000u;
  CHECK(rlcg.read(0x10, &v) == RlcgStatus::kOutOfRange);
  rlc.error = 0x08000000u;
  CHECK(rlcg.read(0x10, &v) == RlcgStatus::kFailed);
  rlc.error = 0;
  // Time-out: the RLC never clears the offset; exactly 50000 polls 10 us apart (0.5 s).
  rlc.hang = true;
  const uint64_t t0 = time.total_delay_us();
  const uint64_t reads0 = dev.bar.read_count(uint64_t{regs.scratch1} * 4);
  CHECK(rlcg.write(0x10, 1, RlcCommand::kGcWrite) == RlcgStatus::kTimeout);
  CHECK(time.total_delay_us() - t0 == 500'000);
  CHECK(dev.bar.read_count(uint64_t{regs.scratch1} * 4) - reads0 == 50'000);
  // Dead device: reads all-ones (offset bits never 0) -> time-out, never a fake success.
  rlc.hang = false;
  dev.bar.set_dead(true);
  CHECK(rlcg.read(0x10, &v) == RlcgStatus::kTimeout);
  dev.bar.set_dead(false);
}

void test_rlcg_threads() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  RlcgRegisters regs;
  CHECK(rlcg_registers(IpVersion{10, 3, 0}, ArrayView<const uint32_t>(kGcBases, 2), &regs));
  FakeRlc rlc(dev, regs);
  AmdCoreRlcg rlcg(mmio, regs);
  std::vector<std::thread> threads;
  int bad[4] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        const uint32_t reg = 0x100 * (t + 1) + i;
        if (rlcg.write(reg, reg * 3, RlcCommand::kGcWrite) != RlcgStatus::kOk) ++bad[t];
        uint32_t v = 0;
        if (rlcg.read(reg, &v) != RlcgStatus::kOk || v != reg * 3) ++bad[t];
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(bad[0] == 0 && bad[1] == 0 && bad[2] == 0 && bad[3] == 0);
}

// A model VFi: on a write to VFI_CMD it acts on VFI_ADDR/VFI_DATA and sets VFI_STAT.
void test_vfi() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  VfiRegisters regs;
  CHECK(!vfi_registers(ArrayView<const uint32_t>(kGcBases, 1), 0x5000, 0x5001, &regs));
  CHECK(vfi_registers(ArrayView<const uint32_t>(kGcBases, 2), 0x5000, 0x5001, &regs));
  CHECK(regs.cmd == 0xA000 + 0x099A && regs.stat == 0xA000 + 0x099B && regs.grbm_gfx_index == 0xA000 + 0x099C &&
        regs.grbm_gfx_cntl == 0xA000 + 0x099D && regs.addr == 0xA000 + 0x099E && regs.data == 0xA000 + 0x099F);
  std::map<uint32_t, uint32_t> gc;
  uint32_t status_to_give = 1;
  bool silent = false;
  std::vector<std::pair<uint32_t, uint32_t>> seen_grbm;
  dev.bar.define(uint64_t{regs.cmd} * 4).on_write([&](uint64_t cmd) {
    if (silent) return;
    const uint32_t addr = static_cast<uint32_t>(dev.bar.peek(uint64_t{regs.addr} * 4));
    seen_grbm.emplace_back(static_cast<uint32_t>(dev.bar.peek(uint64_t{regs.grbm_gfx_cntl} * 4)),
                           static_cast<uint32_t>(dev.bar.peek(uint64_t{regs.grbm_gfx_index} * 4)));
    if (status_to_give == 1) {
      if (cmd == 1) dev.bar.poke(uint64_t{regs.data} * 4, gc[addr]);
      else gc[addr] = static_cast<uint32_t>(dev.bar.peek(uint64_t{regs.data} * 4));
    }
    dev.bar.poke(uint64_t{regs.stat} * 4, status_to_give);
  });
  AmdCoreVfi vfi(mmio, regs);
  // GRBM values are kept, not sent, and come back on reads.
  dev.bar.clear_log();
  CHECK(vfi.write(0x5000, 0x21) == VfiStatus::kOk);
  CHECK(vfi.write(0x5001, 0x40000000u) == VfiStatus::kOk);
  CHECK(dev.bar.write_count() == 0);
  uint32_t v = 0;
  CHECK(vfi.read(0x5000, &v) == VfiStatus::kOk && v == 0x21);
  CHECK(vfi.read(0x5001, &v) == VfiStatus::kOk && v == 0x40000000u);
  // A write: ADDR, DATA, GRBM_CNTL, GRBM_INDEX, STAT = 0, CMD = 0, in that order, with the kept values.
  dev.bar.clear_log();
  CHECK(vfi.write(0x1234, 0xCAFE) == VfiStatus::kOk);
  CHECK(dev.bar.wrote_exactly({{uint64_t{regs.addr} * 4, 0x1234}, {uint64_t{regs.data} * 4, 0xCAFE},
                               {uint64_t{regs.grbm_gfx_cntl} * 4, 0x21}, {uint64_t{regs.grbm_gfx_index} * 4, 0x40000000u},
                               {uint64_t{regs.stat} * 4, 0}, {uint64_t{regs.cmd} * 4, 0}}));
  CHECK(gc[0x1234] == 0xCAFE);
  CHECK(seen_grbm.back() == std::make_pair(0x21u, 0x40000000u));
  // A read: DATA written as 0, CMD 1, the result from DATA.
  gc[0x99] = 0x55;
  dev.bar.clear_log();
  CHECK(vfi.read(0x99, &v) == VfiStatus::kOk && v == 0x55);
  CHECK(dev.bar.writes_to(uint64_t{regs.data} * 4) == std::vector<uint64_t>({0}));
  CHECK(dev.bar.writes_to(uint64_t{regs.cmd} * 4) == std::vector<uint64_t>({1}));
  // Statuses.
  status_to_give = 2;
  CHECK(vfi.write(1, 1) == VfiStatus::kInvalidCommand);
  status_to_give = 3;
  CHECK(vfi.read(1, &v) == VfiStatus::kInvalidAddress);
  status_to_give = 0xFF;
  CHECK(vfi.write(1, 1) == VfiStatus::kError);
  status_to_give = 7;
  CHECK(vfi.write(1, 1) == VfiStatus::kError);
  // Time-out: 100 polls, 10 us apart.
  silent = true;
  const uint64_t t0 = time.total_delay_us();
  CHECK(vfi.write(1, 1) == VfiStatus::kTimeout);
  CHECK(time.total_delay_us() - t0 == 1000);
}

// A model host behind the mailbox: answers each valid message with an acknowledge and, after `reply_after_us`, an event.
struct FakeHost {
  FakeHost(FakeAmdCoreDevice& dev, drivertest::FakeDriverTime& time) : dev(dev), time(time) {
    dev.bar.define(mailbox_reg::kTransmitControlByte).width(1).on_write([this](uint64_t v) { on_control(static_cast<uint8_t>(v)); });
    dev.bar.define(mailbox_reg::kReceiveControlByte).width(1).on_write([this](uint64_t v) {
      if (v == mailbox_reg::kReceiveAcknowledge) ++receive_acks;
    });
  }
  void on_control(uint8_t value) {
    if ((value & mailbox_reg::kTransmitValid) == 0) {
      if (sticky_ack) dev.bar.poke(mailbox_reg::kTransmitControlByte, mailbox_reg::kTransmitAcknowledged);
      return;
    }
    const uint32_t request = static_cast<uint32_t>(dev.bar.peek(uint64_t{mailbox_reg::kTransmitDw0} * 4));
    requests.push_back(request);
    dev.bar.poke(uint64_t{mailbox_reg::kReceiveDw0} * 4, uint32_t(MailboxEvent::kClrMsgBuf));   // a new message clears the last answer
    params.push_back({static_cast<uint32_t>(dev.bar.peek(uint64_t{mailbox_reg::kTransmitDw0 + 1} * 4)),
                      static_cast<uint32_t>(dev.bar.peek(uint64_t{mailbox_reg::kTransmitDw0 + 2} * 4)),
                      static_cast<uint32_t>(dev.bar.peek(uint64_t{mailbox_reg::kTransmitDw0 + 3} * 4))});
    if (acknowledge) dev.bar.poke(mailbox_reg::kTransmitControlByte, mailbox_reg::kTransmitValid | mailbox_reg::kTransmitAcknowledged);
    const size_t n = requests.size();
    if (n <= silent_first) return;
    uint32_t event = answer;
    if (answer_for.count(request)) event = answer_for[request];
    if (event == kNoAnswer) return;
    time.at(reply_after_us, [this, event] {
      dev.bar.poke(uint64_t{mailbox_reg::kReceiveDw0} * 4, event);
      for (uint32_t k = 0; k < 3; ++k) dev.bar.poke(uint64_t{mailbox_reg::kReceiveDw0 + 1 + k} * 4, reply_data[k]);
    });
  }
  static constexpr uint32_t kNoAnswer = 0xFFFF;
  FakeAmdCoreDevice& dev;
  drivertest::FakeDriverTime& time;
  std::vector<uint32_t> requests;
  std::vector<std::vector<uint32_t>> params;
  std::map<uint32_t, uint32_t> answer_for;
  uint32_t answer = uint32_t(MailboxEvent::kReadyToAccessGpu);
  uint32_t reply_data[3] = {};
  uint64_t reply_after_us = 30'000;
  size_t silent_first = 0;   // the first n messages get no reply
  bool acknowledge = true;
  bool sticky_ack = false;
  int receive_acks = 0;
};

void test_mailbox_basic() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  FakeHost host(dev, time);
  AmdCoreVfMailbox mb(mmio);
  CHECK(mailbox_reg::kTransmitControlByte == 0x3978 && mailbox_reg::kReceiveControlByte == 0x3979);
  uint32_t caps = sriov_cap::kIsVf | sriov_cap::kRuntime;
  CHECK(mb.request_init_access(&caps) == MailboxStatus::kOk);
  CHECK(caps == sriov_cap::kIsVf);
  CHECK(host.requests == std::vector<uint32_t>({1}));
  CHECK(host.receive_acks == 1);
  // The transmit control byte: 0 (clear), then 1 (valid), then 0 after the acknowledge, as 8-bit stores.
  std::vector<uint64_t> controls;
  for (const auto& w : dev.bar.writes()) {
    if (w.offset == mailbox_reg::kTransmitControlByte) controls.push_back(w.value);
  }
  CHECK(controls == std::vector<uint64_t>({0, 1, 0}));
  // Release: no reply expected; caps back to runtime.
  host.answer = FakeHost::kNoAnswer;
  CHECK(mb.release_init_access(&caps) == MailboxStatus::kOk);
  CHECK(caps == (sriov_cap::kIsVf | sriov_cap::kRuntime));
  CHECK(host.requests.back() == 2 && host.receive_acks == 1);
  // A request with parameters.
  host.answer = uint32_t(MailboxEvent::kRasErrorCountReady);
  MailboxReply reply;
  CHECK(mb.request(MailboxRequest::kReqRasErrorCount, 7, 8, 9, &reply) == MailboxStatus::kOk);
  CHECK(host.params.back() == std::vector<uint32_t>({7, 8, 9}));
  CHECK(reply.dw[0] == uint32_t(MailboxEvent::kRasErrorCountReady) && reply.attempts == 1 && !reply.acknowledge_missing);
  CHECK(mb.request(static_cast<MailboxRequest>(100), 0, 0, 0, &reply) == MailboxStatus::kBadRequest);
  // Expected events of the table.
  CHECK(!mailbox_expected_event(MailboxRequest::kRasPoison, 0));
  CHECK(mailbox_expected_event(MailboxRequest::kRasPoison, 1).value() == MailboxEvent::kRasPoisonReady);
  CHECK(!mailbox_expected_event(MailboxRequest::kReqRasBadPages, 0));
  CHECK(mailbox_expected_event(MailboxRequest::kReqPtlUpdate, 0).value() == MailboxEvent::kPtlUpdateReady);
  CHECK(mailbox_expected_event(MailboxRequest::kReqGpuFiniAccess, 0).value() == MailboxEvent::kReadyToAccessGpu);
  // Interrupt control and received events.
  mb.set_interrupts(true, false);
  CHECK(dev.bar.peek(uint64_t{mailbox_reg::kIntCntl} * 4) == 1);
  mb.set_interrupts(true, true);
  CHECK(dev.bar.peek(uint64_t{mailbox_reg::kIntCntl} * 4) == 3);
  dev.bar.poke(uint64_t{mailbox_reg::kReceiveDw0} * 4, uint32_t(MailboxEvent::kFlrNotification));
  CHECK(mb.received_event() == 2);
  const int acks = host.receive_acks;
  mb.acknowledge_received();
  CHECK(host.receive_acks == acks + 1);
}

void test_mailbox_failures() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  FakeHost host(dev, time);
  AmdCoreVfMailbox mb(mmio);
  uint32_t caps = sriov_cap::kIsVf | sriov_cap::kRuntime;
  // FAIL ends the wait at once, no retry.
  host.answer = uint32_t(MailboxEvent::kFail);
  CHECK(mb.request_init_access(&caps) == MailboxStatus::kFailed);
  CHECK(host.requests.size() == 1 && caps == (sriov_cap::kIsVf | sriov_cap::kRuntime));
  // UNRECOV_ERR_NOTIFICATION.
  host.answer = uint32_t(MailboxEvent::kUnrecovErrNotification);
  CHECK(mb.request_fini_access(&caps) == MailboxStatus::kUnrecoverable);
  // No answer: five exchanges, each waiting 15 s.
  host.requests.clear();
  host.answer = FakeHost::kNoAnswer;
  dev.bar.poke(uint64_t{mailbox_reg::kReceiveDw0} * 4, 0);
  MailboxReply reply;
  const uint64_t t0 = time.now_us();
  CHECK(mb.request(MailboxRequest::kReqGpuInitAccess, 0, 0, 0, &reply) == MailboxStatus::kTimeout);
  CHECK(host.requests.size() == 5 && reply.attempts == 5);
  CHECK(time.now_us() - t0 >= 5 * 15'000'000ull);
  // REQ_GPU_INIT_DATA never answered: not supported.
  InitDataLocation loc;
  CHECK(mb.request_init_data(&loc) == MailboxStatus::kNotSupported);
  // A timed-out first exchange is repeated, and the second answers.
  host.requests.clear();
  host.answer = uint32_t(MailboxEvent::kReadyToAccessGpu);
  host.silent_first = 1;
  CHECK(mb.request(MailboxRequest::kReqGpuInitAccess, 0, 0, 0, &reply) == MailboxStatus::kOk);
  CHECK(reply.attempts == 2 && host.requests.size() == 2);
  host.silent_first = 0;
  // A missing acknowledge is noted, not fatal.
  host.acknowledge = false;
  dev.bar.poke(uint64_t{mailbox_reg::kReceiveDw0} * 4, 0);
  CHECK(mb.request(MailboxRequest::kReqGpuInitAccess, 0, 0, 0, &reply) == MailboxStatus::kOk);
  CHECK(reply.acknowledge_missing);
  host.acknowledge = true;
  // The host never clears its acknowledge: each attempt gives up after the bounded wait.
  host.requests.clear();
  dev.bar.poke(mailbox_reg::kTransmitControlByte, mailbox_reg::kTransmitAcknowledged);
  host.sticky_ack = true;
  CHECK(mb.request(MailboxRequest::kReqGpuInitAccess, 0, 0, 0, &reply) == MailboxStatus::kTimeout);
  CHECK(host.requests.empty());
  host.sticky_ack = false;
  dev.bar.poke(mailbox_reg::kTransmitControlByte, 0);
  // Dead device.
  dev.bar.set_dead(true);
  CHECK(mb.request(MailboxRequest::kReqGpuInitAccess, 0, 0, 0, &reply) == MailboxStatus::kTimeout);
  dev.bar.set_dead(false);
}

void test_mailbox_reset_and_data() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  FakeHost host(dev, time);
  AmdCoreVfMailbox mb(mmio);
  uint32_t caps = sriov_cap::kIsVf | sriov_cap::kRuntime;
  // Reset access: FAIL ten times, then READY: eleven requests.
  host.answer = uint32_t(MailboxEvent::kFail);
  int count = 0;
  host.answer_for.clear();
  dev.bar.define(uint64_t{mailbox_reg::kTransmitDw0} * 4).on_write([&](uint64_t) {
    if (++count == 11) host.answer = uint32_t(MailboxEvent::kReadyToAccessGpu);
  });
  CHECK(mb.request_reset_access(&caps) == MailboxStatus::kOk);
  CHECK(host.requests.size() == 11 && caps == sriov_cap::kIsVf);
  // Always FAIL: gives up after eleven.
  host.requests.clear();
  count = -100;
  host.answer = uint32_t(MailboxEvent::kFail);
  caps |= sriov_cap::kRuntime;
  CHECK(mb.request_reset_access(&caps) == MailboxStatus::kFailed);
  CHECK(host.requests.size() == 11 && (caps & sriov_cap::kRuntime));
  // Init data, version 2: offset and size from DW2/DW3; DW2 of the request is the format.
  host.requests.clear();
  host.answer = uint32_t(MailboxEvent::kReqGpuInitDataReady);
  host.reply_data[0] = 2;
  host.reply_data[1] = 0x7F00000;
  host.reply_data[2] = 64;
  InitDataLocation loc;
  CHECK(mb.request_init_data(&loc) == MailboxStatus::kOk);
  CHECK(host.params.back()[1] == 2);
  CHECK(loc.version == 2 && loc.vram_offset == 0x7F00000 && loc.bytes == 64 * 1024);
  // Any other version: version 1, no location.
  host.reply_data[0] = 1;
  CHECK(mb.request_init_data(&loc) == MailboxStatus::kOk);
  CHECK(loc.version == 1 && loc.vram_offset == 0 && loc.bytes == 0);
  // A size that does not fit.
  host.reply_data[0] = 2;
  host.reply_data[2] = 0xFFFFFFFFu;
  CHECK(mb.request_init_data(&loc) == MailboxStatus::kFailed);
  // FLR: READY_TO_RESET without a reply wait, then FLR_NOTIFICATION_CMPL polled.
  host.requests.clear();
  host.answer = uint32_t(MailboxEvent::kFlrNotificationCmpl);
  host.reply_after_us = 2'000'000;
  const int acks = host.receive_acks;
  CHECK(mb.handle_flr() == MailboxStatus::kOk);
  CHECK(host.requests == std::vector<uint32_t>({201}));
  CHECK(host.receive_acks == acks + 1);
  // FLR completion never comes: 10 s.
  host.answer = FakeHost::kNoAnswer;
  dev.bar.poke(uint64_t{mailbox_reg::kReceiveDw0} * 4, 0);
  const uint64_t t0 = time.now_us();
  CHECK(mb.handle_flr() == MailboxStatus::kTimeout);
  CHECK(time.now_us() - t0 >= 10'000'000);
}

}  // namespace

int main() {
  test_detection();
  test_routes();
  test_rlcg_registers();
  test_rlcg_exchange();
  test_rlcg_threads();
  test_vfi();
  test_mailbox_basic();
  test_mailbox_failures();
  test_mailbox_reset_and_data();
  if (g_failed) {
    printf("AmdCoreSriovTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreSriovTest: all passed\n");
  return 0;
}
