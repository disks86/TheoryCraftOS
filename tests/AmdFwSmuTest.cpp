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

// Host test of the SMU mailboxes (AmdFwSmu) against docs/Hardware/AMD/FirmwarePspSmu.md sections 5.2, 6.1 and 6.5 to 6.8: a register model
// of the MP1 mailbox answers each message (the "firmware"), and the test checks the exact register sequence, the response decoding, the
// hung / VF / RAS states, the table transfers and the older mailboxes. Several threads send at once to check the lock.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMp1Seg0 = 0x16000, kMp1Seg1 = 0x40000, kMp1Seg2 = 0x60000;

// The MP1 firmware: answers a message with `response` and puts `result` in the first argument register (each argument + 1 for the others).
struct SmuFirmware {
  FakeAmdFwGpu& gpu;
  ResolvedMailbox mb;
  uint32_t response = 1;
  uint32_t result = 0;
  bool answer = true;
  std::vector<uint32_t> messages;
  std::vector<std::vector<uint32_t>> arguments;

  SmuFirmware(FakeAmdFwGpu& g, const ResolvedMailbox& m) : gpu(g), mb(m) {
    gpu.mmio.define(mb.message).on_write([this](uint64_t value) {
      messages.push_back(static_cast<uint32_t>(value));
      std::vector<uint32_t> args;
      for (uint8_t i = 0; i < mb.argument_count; ++i) args.push_back(static_cast<uint32_t>(gpu.mmio.peek(mb.arguments[i])));
      arguments.push_back(args);
      if (!answer) return;
      gpu.mmio.poke(mb.arguments[0], result);
      for (uint8_t i = 1; i < mb.argument_count; ++i) gpu.mmio.poke(mb.arguments[i], args[i] + 1);
      gpu.mmio.poke(mb.response, response);
    });
  }
};

// The MP1 segment bases an IP discovery table would give.
struct Gpu : FakeAmdFwGpu {
  Gpu() {
    set_segment(Ip::Mp1, 0, kMp1Seg0);
    set_segment(Ip::Mp1, 1, kMp1Seg1);
    set_segment(Ip::Mp1, 2, kMp1Seg2);
  }
};

ResolvedMailbox mailbox_for(FakeAmdFwGpu& gpu, Chip chip, IpVersion mp1, bool apu = false) {
  SmuTraits traits;
  ResolvedMailbox mb;
  CHECK(smu_traits(chip, mp1, apu, &traits));
  CHECK(resolve_mailbox(gpu, traits.mailbox, &mb));
  return mb;
}

const swsmu::BackendMap& backend(swsmu::Backend b) { return swsmu::kBackends[static_cast<uint32_t>(b)]; }

void test_decode() {
  CHECK(decode_swsmu_response(0) == SmuStatus::Timeout);
  CHECK(decode_swsmu_response(1) == SmuStatus::Ok);
  CHECK(decode_swsmu_response(0xFF) == SmuStatus::Failed);
  CHECK(decode_swsmu_response(0xFE) == SmuStatus::NotSupported);
  CHECK(decode_swsmu_response(0xFD) == SmuStatus::InvalidArgument);
  CHECK(decode_swsmu_response(0xFC) == SmuStatus::Busy);
  CHECK(decode_swsmu_response(0xFB) == SmuStatus::Hung);
  CHECK(decode_swsmu_response(0xFFFFFFFF) == SmuStatus::Hung);
  CHECK(decode_swsmu_response(2) == SmuStatus::Hung);
  CHECK(LegacyMailbox::decode(LegacyKind::Smu7, 0xFFFF) == SmuStatus::DeviceGone);
  CHECK(LegacyMailbox::decode(LegacyKind::Powerplay, 0xFFFF) == SmuStatus::Failed);
  CHECK(LegacyMailbox::decode(LegacyKind::Smu8, 0xFE) == SmuStatus::NotSupported);
  CHECK(LegacyMailbox::decode(LegacyKind::Powerplay, 2) == SmuStatus::Failed);
  CHECK(smu_status_name(SmuStatus::Dropped)[0] != '?');
}

void test_resolve() {
  Gpu gpu;
  ResolvedMailbox mb = mailbox_for(gpu, Chip::Other, ip(11, 0, 0));
  CHECK_EQ(mb.message, 4 * (kMp1Seg0 + 0x282));
  CHECK_EQ(mb.arguments[0], 4 * (kMp1Seg0 + 0x292));
  CHECK_EQ(mb.response, 4 * (kMp1Seg0 + 0x29A));
  CHECK_EQ(mb.argument_count, 1);
  mb = mailbox_for(gpu, Chip::Other, ip(15, 0, 8));
  CHECK_EQ(mb.message, 4 * (kMp1Seg2 + 0x68));
  CHECK_EQ(mb.arguments[3], 4 * (kMp1Seg2 + 0x6D));
  CHECK_EQ(mb.argument_count, 4);
  mb = mailbox_for(gpu, Chip::Tonga, {});
  CHECK(mb.message == 0x94 * 4 && mb.response == 0x95 * 4 && mb.arguments[0] == 0xA4 * 4);
  // No segment 1 on this device: a 14.0.2 layout does not resolve.
  FakeAmdFwGpu bare;
  bare.set_segment(Ip::Mp1, 0, kMp1Seg0);
  SmuTraits traits;
  CHECK(smu_traits(Chip::Other, ip(14, 0, 2), false, &traits));
  CHECK(!resolve_mailbox(bare, traits.mailbox, &mb));
  // A segment base that would put the register past the BAR.
  FakeAmdFwGpu small(0x10000);
  small.set_segment(Ip::Mp1, 0, kMp1Seg0);
  CHECK(smu_traits(Chip::Other, ip(11, 0, 0), false, &traits));
  CHECK(!resolve_mailbox(small, traits.mailbox, &mb));
}

void test_swsmu_sequence() {
  Gpu gpu;
  FakeDriverTime time;
  const ResolvedMailbox mb = mailbox_for(gpu, Chip::Other, ip(11, 0, 0));
  SmuFirmware fw(gpu, mb);
  gpu.mmio.poke(mb.response, 0);   // a freshly loaded SMU has not answered anything: the first message must not pre-poll
  SwsmuMailbox smu(gpu.mmio, time, mb, backend(swsmu::Backend::Navi10));
  fw.result = 0x002A3E00;
  uint32_t version = 0;
  CHECK(smu.send(swsmu::Message::GetSmuVersion, 0, &version) == SmuStatus::Ok);
  CHECK_EQ(version, 0x002A3E00);
  CHECK(gpu.mmio.wrote_exactly({{mb.response, 0}, {mb.arguments[0], 0}, {mb.message, 0x2}}));
  // Accesses: no read of the response register before the first write.
  const auto accesses = gpu.mmio.accesses();
  CHECK(!accesses.empty() && accesses[0].write && accesses[0].offset == mb.response);
  // The second message pre-polls: its first access is a read of the response register.
  gpu.mmio.clear_log();
  CHECK(smu.send(swsmu::Message::RunBtc, 0x55) == SmuStatus::Ok);
  const auto second = gpu.mmio.accesses();
  CHECK(!second.empty() && !second[0].write && second[0].offset == mb.response);
  CHECK(gpu.mmio.wrote_exactly({{mb.response, 0}, {mb.arguments[0], 0x55}, {mb.message, 0x3A}}));
  // An absent message never reaches the registers.
  gpu.mmio.clear_log();
  CHECK(smu.send(swsmu::Message::RequestGfxclk, 1) == SmuStatus::NotSupported);
  CHECK(gpu.mmio.writes().empty());
  // Too many arguments for a one-argument mailbox.
  const uint32_t two[2] = {1, 2};
  CHECK(smu.send(swsmu::Message::RunBtc, ArrayView<const uint32_t>(two, 2), {}) == SmuStatus::InvalidArgument);
  CHECK(gpu.mmio.writes().empty() && gpu.mmio.violations().empty());
}

void test_swsmu_responses() {
  Gpu gpu;
  FakeDriverTime time;
  const ResolvedMailbox mb = mailbox_for(gpu, Chip::Other, ip(11, 0, 0));
  SmuFirmware fw(gpu, mb);
  SwsmuMailbox smu(gpu.mmio, time, mb, backend(swsmu::Backend::Navi10));
  const struct {
    uint32_t response;
    SmuStatus status;
  } cases[] = {{0xFF, SmuStatus::Failed}, {0xFE, SmuStatus::NotSupported}, {0xFD, SmuStatus::InvalidArgument}, {0xFC, SmuStatus::Busy}};
  for (const auto& c : cases) {
    fw.response = c.response;
    uint32_t out = 0x1234;
    CHECK(smu.send(swsmu::Message::GetSmuVersion, 0, &out) == c.status);
    CHECK(out == 0x1234);   // outputs are read only on success
    CHECK(!smu.hung());
  }
  // An undefined response marks the firmware hung; nothing is sent until a reload.
  fw.response = 0xFB;
  CHECK(smu.send(swsmu::Message::GetSmuVersion) == SmuStatus::Hung && smu.hung());
  const size_t sent = fw.messages.size();
  gpu.mmio.clear_log();
  fw.response = 1;
  CHECK(smu.send(swsmu::Message::GetSmuVersion) == SmuStatus::Hung);
  CHECK(fw.messages.size() == sent && gpu.mmio.writes().empty());
  smu.firmware_reloaded();
  CHECK(!smu.hung() && smu.send(swsmu::Message::GetSmuVersion) == SmuStatus::Ok);
  // A pre-poll that sees an undefined value (a bus error) aborts and marks the firmware hung.
  gpu.mmio.poke(mb.response, 0xFFFFFFFF);
  gpu.mmio.clear_log();
  CHECK(smu.send(swsmu::Message::GetSmuVersion) == SmuStatus::Hung && smu.hung() && gpu.mmio.writes().empty());
}

void test_swsmu_timeouts() {
  Gpu gpu;
  FakeDriverTime time;
  const ResolvedMailbox mb = mailbox_for(gpu, Chip::Other, ip(11, 0, 0));
  SmuFirmware fw(gpu, mb);
  SwsmuMailbox smu(gpu.mmio, time, mb, backend(swsmu::Backend::Navi10), 5000);
  fw.answer = false;
  CHECK(smu.send(swsmu::Message::GetSmuVersion) == SmuStatus::Timeout);
  CHECK(time.total_delay_us() >= 5000 && time.total_delay_us() < 5100);
  // The next message pre-polls and gives up without writing anything (the response register is still 0).
  gpu.mmio.clear_log();
  CHECK(smu.send(swsmu::Message::GetSmuVersion) == SmuStatus::Timeout && gpu.mmio.writes().empty());
  // The firmware answers late, within the budget: the pre-poll then succeeds.
  fw.answer = true;
  time.at(3000, [&] { gpu.mmio.poke(mb.response, 1); });
  CHECK(smu.send(swsmu::Message::GetSmuVersion) == SmuStatus::Ok);
  // An asynchronous message writes and returns without waiting.
  fw.answer = false;
  SwsmuMailbox::Options async;
  async.async = true;
  const uint64_t before = time.total_delay_us();
  CHECK(smu.send(swsmu::Message::GetSmuVersion, ArrayView<const uint32_t>(), async) == SmuStatus::Ok);
  CHECK(time.total_delay_us() == before && fw.messages.back() == 0x2);

  // The default budget is 2 000 000 polls of 1 us (2 s).
  Gpu gpu2;
  FakeDriverTime time2;
  const ResolvedMailbox mb2 = mailbox_for(gpu2, Chip::Other, ip(11, 0, 0));
  SmuFirmware fw2(gpu2, mb2);
  fw2.answer = false;
  SwsmuMailbox smu2(gpu2.mmio, time2, mb2, backend(swsmu::Backend::Navi10));
  CHECK(smu2.send(swsmu::Message::GetSmuVersion) == SmuStatus::Timeout);
  CHECK(time2.total_delay_us() >= 2'000'000 && time2.total_delay_us() < 2'000'100);
}

void test_swsmu_vf_and_ras() {
  Gpu gpu;
  FakeDriverTime time;
  const ResolvedMailbox mb = mailbox_for(gpu, Chip::Other, ip(13, 0, 6), true);
  SmuFirmware fw(gpu, mb);
  const swsmu::BackendMap& map = backend(swsmu::Backend::Smu13_0_6);
  SwsmuMailbox smu(gpu.mmio, time, mb, map);
  // Find messages with and without the flags in this chip's map.
  int vf = -1, not_vf = -1, ras = -1, not_ras = -1;
  for (uint32_t i = 0; i < swsmu::kMessageCount; ++i) {
    const swsmu::MessageSlot s = map.messages[i];
    if (s.number == swsmu::kAbsent || s.number == swsmu::kUnknown) continue;
    if ((s.flags & swsmu::kFlagVf) && vf < 0) vf = static_cast<int>(i);
    if (!(s.flags & swsmu::kFlagVf) && not_vf < 0) not_vf = static_cast<int>(i);
    if ((s.flags & swsmu::kFlagRasPriority) && !(s.flags & swsmu::kFlagNoPrecheck) && ras < 0) ras = static_cast<int>(i);
    if (!(s.flags & swsmu::kFlagRasPriority) && not_ras < 0) not_ras = static_cast<int>(i);
  }
  CHECK(vf >= 0 && not_vf >= 0 && ras >= 0 && not_ras >= 0);
  if (vf < 0 || not_vf < 0 || ras < 0 || not_ras < 0) return;
  smu.set_virtual_function(true);
  gpu.mmio.clear_log();
  CHECK(smu.send(static_cast<swsmu::Message>(not_vf)) == SmuStatus::Dropped && gpu.mmio.writes().empty());
  CHECK(smu.send(static_cast<swsmu::Message>(vf)) == SmuStatus::Ok);
  CHECK_EQ(fw.messages.back(), map.messages[vf].number);
  smu.set_virtual_function(false);
  // After a fatal RAS error: non-priority messages are dropped; a priority message skips the pre-poll when the response reads 0.
  smu.set_ras_fatal(true);
  gpu.mmio.clear_log();
  CHECK(smu.send(static_cast<swsmu::Message>(not_ras)) == SmuStatus::Dropped && gpu.mmio.writes().empty());
  gpu.mmio.poke(mb.response, 0);
  SwsmuMailbox fast(gpu.mmio, time, mb, map, 100);
  CHECK(fast.send(static_cast<swsmu::Message>(vf)) == SmuStatus::Ok);   // the first message: no pre-poll anyway
  gpu.mmio.poke(mb.response, 0);
  fast.set_ras_fatal(true);
  const uint64_t before = time.total_delay_us();
  CHECK(fast.send(static_cast<swsmu::Message>(ras)) == SmuStatus::Ok);
  CHECK(time.total_delay_us() == before);   // no wait for the stale 0
  CHECK_EQ(fw.messages.back(), map.messages[ras].number);
}

void test_swsmu_three_arguments() {
  Gpu gpu;
  FakeDriverTime time;
  const ResolvedMailbox mb = mailbox_for(gpu, Chip::Other, ip(15, 0, 0), true);
  CHECK(mb.argument_count == 3 && mb.message == 4 * (kMp1Seg1 + 0x5E) && mb.response == 4 * (kMp1Seg1 + 0x5F));
  SmuFirmware fw(gpu, mb);
  fw.result = 0xAA;
  SwsmuMailbox smu(gpu.mmio, time, mb, backend(swsmu::Backend::Smu15_0_0));
  const uint32_t args[2] = {0x10, 0x20};
  uint32_t out[3] = {};
  SwsmuMailbox::Options options;
  options.outputs = out;
  options.output_count = 3;
  CHECK(smu.send(swsmu::Message::GetSmuVersion, ArrayView<const uint32_t>(args, 2), options) == SmuStatus::Ok);
  CHECK(fw.arguments.back().size() == 3 && fw.arguments.back()[0] == 0x10 && fw.arguments.back()[1] == 0x20 && fw.arguments.back()[2] == 0);
  CHECK(out[0] == 0xAA && out[1] == 0x21 && out[2] == 0x1);
  options.output_count = 4;
  CHECK(smu.send(swsmu::Message::GetSmuVersion, ArrayView<const uint32_t>(args, 2), options) == SmuStatus::InvalidArgument);
}

void test_tables() {
  Gpu gpu;
  FakeDriverTime time;
  const ResolvedMailbox mb = mailbox_for(gpu, Chip::Other, ip(11, 0, 0));
  SmuFirmware fw(gpu, mb);
  const swsmu::BackendMap& map = backend(swsmu::Backend::Navi10);
  SwsmuMailbox smu(gpu.mmio, time, mb, map);
  GpuBuffer table;
  CHECK(gpu.allocate(0x4000, 0x1000, Placement::Vram, &table));
  CHECK(smu.set_driver_table(table.gpu_address) == SmuStatus::Ok);
  const size_t n = fw.messages.size();
  CHECK(n >= 2);
  CHECK_EQ(fw.messages[n - 2], map.messages[static_cast<uint32_t>(swsmu::Message::SetDriverDramAddrHigh)].number);
  CHECK_EQ(fw.arguments[n - 2][0], table.gpu_address >> 32);
  CHECK_EQ(fw.messages[n - 1], map.messages[static_cast<uint32_t>(swsmu::Message::SetDriverDramAddrLow)].number);
  CHECK_EQ(fw.arguments[n - 1][0], static_cast<uint32_t>(table.gpu_address));
  CHECK(smu.set_tool_table(0x123456789000ull) == SmuStatus::Ok);
  CHECK_EQ(fw.messages.back(), map.messages[static_cast<uint32_t>(swsmu::Message::SetToolsDramAddrLow)].number);
  // Driver to SMU: copy, HDP flush, TransferTableDram2Smu with (sub << 16) | table.
  uint8_t source[64];
  for (uint32_t i = 0; i < sizeof(source); ++i) source[i] = static_cast<uint8_t>(i * 3);
  const uint32_t workload = map.workloads[static_cast<uint32_t>(swsmu::Workload::Custom)];
  CHECK(smu.table_to_smu(gpu, table.cpu, swsmu::Table::ActivityMonitorCoeff, static_cast<uint16_t>(workload), ConstByteView(source, sizeof(source))) ==
        SmuStatus::Ok);
  CHECK(gpu.hdp_flushes == 1 && table.cpu[63] == static_cast<uint8_t>(63 * 3));
  CHECK_EQ(fw.messages.back(), map.messages[static_cast<uint32_t>(swsmu::Message::TransferTableDram2Smu)].number);
  CHECK_EQ(fw.arguments.back()[0], (workload << 16) | map.tables[static_cast<uint32_t>(swsmu::Table::ActivityMonitorCoeff)].number);
  // SMU to driver: message, HDP invalidate, copy out.
  table.cpu[0] = 0x77;
  uint8_t destination[16] = {};
  CHECK(smu.table_from_smu(gpu, table.cpu, swsmu::Table::SmuMetrics, 0, ByteView(destination, sizeof(destination))) == SmuStatus::Ok);
  CHECK(gpu.hdp_invalidates == 1 && destination[0] == 0x77);
  CHECK_EQ(fw.arguments.back()[0], map.tables[static_cast<uint32_t>(swsmu::Table::SmuMetrics)].number);
  // A table larger than the buffer, an absent table, a failed transfer.
  uint8_t big[0x5000] = {};
  CHECK(smu.table_to_smu(gpu, table.cpu, swsmu::Table::SmuMetrics, 0, ConstByteView(big, sizeof(big))) == SmuStatus::InvalidArgument);
  CHECK(smu.table_from_smu(gpu, table.cpu, swsmu::Table::SmuMetrics, 0, ByteView(big, sizeof(big))) == SmuStatus::InvalidArgument);
  int absent = -1;
  for (uint32_t i = 0; i < swsmu::kTableCount; ++i) {
    if (map.tables[i].number == swsmu::kAbsent && absent < 0) absent = static_cast<int>(i);
  }
  CHECK(absent >= 0);
  if (absent >= 0) CHECK(smu.table_from_smu(gpu, table.cpu, static_cast<swsmu::Table>(absent), 0, ByteView(destination, 16)) == SmuStatus::NotSupported);
  fw.response = 0xFF;
  destination[0] = 0;
  CHECK(smu.table_from_smu(gpu, table.cpu, swsmu::Table::SmuMetrics, 0, ByteView(destination, sizeof(destination))) == SmuStatus::Failed);
  CHECK(destination[0] == 0 && gpu.hdp_invalidates == 1);
  gpu.release(table);
}

void test_threads() {
  Gpu gpu;
  FakeDriverTime time;
  const ResolvedMailbox mb = mailbox_for(gpu, Chip::Other, ip(11, 0, 0));
  // The firmware answers with the argument + 1: a thread that gets another thread's answer sees the wrong value.
  gpu.mmio.define(mb.message).on_write([&](uint64_t) {
    gpu.mmio.poke(mb.arguments[0], gpu.mmio.peek(mb.arguments[0]) + 1);
    gpu.mmio.poke(mb.response, 1);
  });
  SwsmuMailbox smu(gpu.mmio, time, mb, backend(swsmu::Backend::Navi10));
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        const uint32_t argument = t * 1000 + i;
        uint32_t out = 0;
        if (smu.send(swsmu::Message::GetSmuVersion, argument, &out) != SmuStatus::Ok || out != argument + 1) ++wrong;
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(wrong.load() == 0);
}

void test_legacy() {
  // SMU 7 (Tonga): argument, response = 0, message; result from the argument register.
  Gpu gpu;
  FakeDriverTime time;
  const ResolvedMailbox mb = mailbox_for(gpu, Chip::Tonga, {});
  SmuFirmware fw(gpu, mb);
  gpu.mmio.poke(mb.response, 1);
  LegacyMailbox smu7(gpu.mmio, time, mb, LegacyKind::Smu7);
  fw.result = 0x99;
  uint32_t result = 0;
  CHECK(smu7.send(0x150, 0x1234, true, &result) == SmuStatus::Ok && result == 0x99);
  CHECK(gpu.mmio.wrote_exactly({{mb.arguments[0], 0x1234}, {mb.response, 0}, {mb.message, 0x150}}));
  gpu.mmio.clear_log();
  CHECK(smu7.send(0x151) == SmuStatus::Ok);
  CHECK(gpu.mmio.wrote_exactly({{mb.response, 0}, {mb.message, 0x151}}));   // no argument: the register is left alone
  fw.response = 0xFFFF;
  CHECK(smu7.send(0x151) == SmuStatus::DeviceGone);
  fw.response = 0xFE;
  CHECK(smu7.send(0x151) == SmuStatus::NotSupported);
  fw.response = 0x7;
  CHECK(smu7.send(0x151) == SmuStatus::Failed);
  // The response register reads 0 before a message (the SMU is still busy): the pre-wait times out without writing.
  LegacyMailbox short_wait(gpu.mmio, time, mb, LegacyKind::Smu7, 100);
  gpu.mmio.poke(mb.response, 0);
  gpu.mmio.clear_log();
  CHECK(short_wait.send(0x151) == SmuStatus::Timeout && gpu.mmio.writes().empty());

  // Powerplay (Vega 10): response = 0, argument, message.
  Gpu gpu9;
  const ResolvedMailbox mb9 = mailbox_for(gpu9, Chip::Vega10, ip(9, 0, 0));
  SmuFirmware fw9(gpu9, mb9);
  gpu9.mmio.poke(mb9.response, 1);
  LegacyMailbox pp(gpu9.mmio, time, mb9, LegacyKind::Powerplay);
  fw9.result = 0x1E0F00;
  CHECK(pp.send(static_cast<uint16_t>(ppsmc::vega10_ppsmc::PPSMC_MSG_GetSmuVersion), 0, true, &result) == SmuStatus::Ok && result == 0x1E0F00);
  CHECK(gpu9.mmio.wrote_exactly({{mb9.response, 0}, {mb9.arguments[0], 0}, {mb9.message, 0x2}}));
  fw9.response = 0xFF;
  CHECK(pp.send(0x2) == SmuStatus::Failed);   // any response but 1 fails

  // SMU 8 (Stoney): MMIO 0x1C0 / 0x1D0 / 0x1E0.
  Gpu gpu8;
  const ResolvedMailbox mb8 = mailbox_for(gpu8, Chip::Stoney, {});
  SmuFirmware fw8(gpu8, mb8);
  gpu8.mmio.poke(mb8.response, 1);
  LegacyMailbox smu8(gpu8.mmio, time, mb8, LegacyKind::Smu8);
  CHECK(smu8.send(0x5, 0x42, true) == SmuStatus::Ok);
  CHECK(gpu8.mmio.wrote_exactly({{0x1E0 * 4, 0x42}, {0x1D0 * 4, 0}, {0x1C0 * 4, 0x5}}));
  // SI has no mailbox here.
  ResolvedMailbox none;
  LegacyMailbox si(gpu8.mmio, time, none, LegacyKind::Smu7);
  CHECK(si.send(1) == SmuStatus::NotSupported);
  CHECK(gpu.mmio.violations().empty() && gpu9.mmio.violations().empty() && gpu8.mmio.violations().empty());
}

void test_debug_and_flags() {
  Gpu gpu;
  SmuTraits traits;
  CHECK(smu_traits(Chip::Other, ip(13, 0, 0), false, &traits) && traits.has_debug_mailbox);
  ResolvedMailbox debug;
  CHECK(resolve_mailbox(gpu, traits.debug, &debug));
  send_debug_message(gpu.mmio, debug, kDebugMessageMode1Reset, 0);
  CHECK(gpu.mmio.wrote_exactly({{4 * (kMp1Seg0 + 0x275), 0}, {4 * (kMp1Seg0 + 0x28B), 2}, {4 * (kMp1Seg0 + 0x276), 0}}));
  // Firmware flags through SMN at 0x03B00000 | offset.
  CHECK(!pmfw_running(gpu, traits));
  gpu.smn[0x03B00000u | 0x3010024u] = 1;
  CHECK(pmfw_running(gpu, traits));
  CHECK(smu_traits(Chip::Other, ip(13, 0, 7), false, &traits));
  CHECK(!pmfw_running(gpu, traits));
  gpu.smn[0x03B10028u] = 0x3;
  CHECK(pmfw_running(gpu, traits));
  CHECK(smu_traits(Chip::Other, ip(15, 0, 0), false, &traits));
  CHECK(!pmfw_running(gpu, traits));   // dGPU SMU 15: no flags register to read
}

}  // namespace

int main() {
  test_decode();
  test_resolve();
  test_swsmu_sequence();
  test_swsmu_responses();
  test_swsmu_timeouts();
  test_swsmu_vf_and_ras();
  test_swsmu_three_arguments();
  test_tables();
  test_threads();
  test_legacy();
  test_debug_and_flags();
  if (g_failed) {
    printf("AmdFwSmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmuTest: all passed\n");
  return 0;
}
