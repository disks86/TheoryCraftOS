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

// Host test of the firmware services on their MHI channels (docs/Hardware/Qualcomm/CloudAi100.md 13.2-13.4): the boot log (QcomAicBootLog), the
// boot and periodic timesync (QcomAicBootTimesync, QcomAicPeriodicTimesync) and the RAS reports (QcomAicRas), through the real MHI host controller
// against the MHI device model; every rule of each message, the order of repost and reply, failed transfers, channel resets, allocation failure,
// the bounded log, and every truncated prefix and bit flip of the RAS and timesync messages. Single-threaded.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeQcomAicBench.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBootLog.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicRas.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicTimesync.hpp"

using namespace hardware::qcom_aic;
using drivertest::QcomAicBench;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> bytes_of(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }
std::string text_of(QcomAicBootLog& log, drivertest::DmaArena& arena) {
  ByteBuffer out(arena);
  if (!log.copy_text(out)) return "<copy failed>";
  return std::string(reinterpret_cast<const char*>(out.view().data()), out.size());
}
uint64_t le64(const std::vector<uint8_t>& v, size_t at) {
  uint64_t x = 0;
  for (int i = 7; i >= 0; --i) x = (x << 8) | v[at + i];
  return x;
}
void put(std::vector<uint8_t>& v, size_t at, uint64_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) v[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

// Completes the oldest posted receive buffer of `channel` with completion code `code` (a transfer error).
void fail_receive(QcomAicBench& b, uint32_t channel, uint8_t code) {
  auto& c = b.model.channels[channel];
  if (c.posted.empty()) return;
  const auto p = c.posted.front();
  c.posted.pop_front();
  b.model.emit(p.element, code, 0x22, static_cast<uint8_t>(channel), 0);
}

struct Clock final : IQcomAicWallClock {
  bool known = true;
  uint64_t now = 1'700'000'000'123'456ull;
  bool utc_us(uint64_t* out) override {
    if (!known) return false;
    *out = now;
    return true;
  }
};

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Boot log (13.4)

void test_boot_log() {
  QcomAicBench b;
  QcomAicBootLog log(b.mhi, b.arena);
  b.router.bind(12, &log);
  CHECK(b.up({12}));
  CHECK(log.open() == MhiStatus::Ok && log.open() == MhiStatus::BadArgument);
  CHECK(b.model.channels[13].posted.size() == 16 && log.posted() == 16);
  for (const auto& p : b.model.channels[13].posted) CHECK(p.bytes == 512);
  CHECK(b.model.send(13, bytes_of(std::string("SBL: start\0", 11))));   // one trailing NUL stripped (AIC100)
  CHECK(b.model.send(13, bytes_of("PCIe link up")));                     // none (AIC200)
  CHECK(b.model.send(13, bytes_of(std::string("two\0\0", 5))));          // only one is stripped
  b.pump();
  std::string expected = std::string("SBL: start\n") + "PCIe link up\n" + std::string("two\0\n", 5);
  CHECK(text_of(log, b.arena) == expected);
  // A message longer than the buffer: OVERFLOW, kept as the first 512 bytes.
  const std::string long_line(600, 'L');
  CHECK(b.model.send(13, bytes_of(long_line)));
  b.pump();
  expected += std::string(512, 'L') + "\n";
  CHECK(text_of(log, b.arena) == expected);
  CHECK(log.messages() == 4 && log.posted() == 16 && b.model.channels[13].posted.size() == 16);
  // A buffer that completed with an error is not stored, and goes back.
  fail_receive(b, 13, 0x11);
  b.pump();
  CHECK(log.failed_buffers() == 1 && log.messages() == 4 && log.posted() == 16 && b.model.channels[13].posted.size() == 16);
  CHECK(text_of(log, b.arena) == expected);
  CHECK(b.clean(__LINE__));
  // A reset drops the buffers; the text stays, and a second open appends to it.
  CHECK(b.mhi.reset_channel(12) == MhiStatus::Ok && b.mhi.reset_channel(13) == MhiStatus::Ok);
  CHECK(log.posted() == 0);
  log.close();
  CHECK(!log.is_open() && text_of(log, b.arena) == expected);
  CHECK(b.mhi.start_pair(12) == MhiStatus::Ok && log.open() == MhiStatus::Ok);
  CHECK(b.model.send(13, bytes_of("again")));
  b.pump();
  CHECK(text_of(log, b.arena) == expected + "again\n");
}

void test_boot_log_bound() {
  QcomAicBench b;
  QcomAicBootLog log(b.mhi, b.arena);
  b.router.bind(12, &log);
  CHECK(b.up({12}) && log.open() == MhiStatus::Ok);
  const uint32_t total = 300;
  for (uint32_t i = 0; i < total; ++i) {
    std::string line = "line " + std::to_string(i) + " ";
    line.resize(400, '.');
    CHECK(b.model.send(13, bytes_of(line)));
    b.pump();
  }
  const std::string text = text_of(log, b.arena);
  CHECK(text.size() <= kBootLogBytes && text.size() > kBootLogBytes / 4);
  CHECK(text.rfind("line 299 ", 0) != 0 && text.find("line 299 ") != std::string::npos);
  CHECK(text.compare(0, 5, "line ") == 0);   // starts at a message boundary
  uint32_t kept = 0;
  for (char c : text) kept += c == '\n';
  CHECK(kept + log.dropped_messages() == total && log.messages() == total);
  // Memory running out while compacting: the older messages go, nothing crashes, logging goes on.
  b.arena.fail_after(0);
  for (uint32_t i = 0; i < 200; ++i) {
    CHECK(b.model.send(13, bytes_of(std::string(400, 'x'))));
    b.pump();
  }
  b.arena.clear_failures();
  CHECK(b.model.send(13, bytes_of("after")));
  b.pump();
  const std::string after = text_of(log, b.arena);
  CHECK(after.size() <= kBootLogBytes && after.size() >= 6 && after.compare(after.size() - 6, 6, "after\n") == 0);
}

void test_boot_log_failures() {
  {
    QcomAicBench b;
    QcomAicBootLog log(b.mhi, b.arena);
    CHECK(b.up({12}));
    const uint64_t device = b.arena.live_device_allocations();
    b.arena.fail_after(0);
    CHECK(log.open() == MhiStatus::NoMemory && !log.is_open());
    b.arena.clear_failures();
    CHECK(b.arena.live_device_allocations() == device);
    CHECK(log.open() == MhiStatus::Ok);
  }
  {
    QcomAicBench b;
    QcomAicBootLog log(b.mhi, b.arena);
    CHECK(b.up({}));   // channel not started
    CHECK(log.open() == MhiStatus::BadChannel);
    log.close();
  }
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Timesync (13.3)

struct TimesyncRig {
  QcomAicBench bench;
  Clock clock;
  QcomAicBootTimesync boot;
  QcomAicPeriodicTimesync periodic;
  std::vector<std::vector<uint8_t>> sent[128];
  std::vector<size_t> posted_at_reply;   // channel 21's posted receive buffers when each reply arrived
  explicit TimesyncRig(bool with_clock = true)
      : boot(bench.mhi, bench.arena, with_clock ? &clock : nullptr), periodic(bench.mhi, bench.arena, with_clock ? &clock : nullptr) {
    bench.router.bind(20, &boot);
    bench.router.bind(22, &periodic);
    bench.model.on_message = [this](uint32_t channel, const std::vector<uint8_t>& m) {
      sent[channel].push_back(m);
      if (channel == 20) posted_at_reply.push_back(bench.model.channels[21].posted.size());
    };
  }
  bool up() { return bench.up({20, 22}) && boot.open() == MhiStatus::Ok && periodic.open() == MhiStatus::Ok; }
};

std::vector<uint8_t> ts_header(uint8_t type) { return {0xaa, 0x55, 0x12, 0x34, 0x56, type, 0x78, 0x9a}; }

void test_boot_timesync() {
  TimesyncRig r;
  CHECK(r.up());
  CHECK(r.bench.model.channels[21].posted.size() == 1 && r.bench.model.channels[21].posted.front().bytes == 8);
  CHECK(r.bench.model.send(21, ts_header(0)));
  r.bench.pump();
  CHECK(r.sent[20].size() == 1 && r.boot.answered() == 1);
  if (r.sent[20].size() == 1) {
    const std::vector<uint8_t>& m = r.sent[20][0];
    std::vector<uint8_t> header = ts_header(1);   // the received header, msg_type SYNC_REQ
    CHECK(m.size() == 24 && std::vector<uint8_t>(m.begin(), m.begin() + 8) == header);
    CHECK(le64(m, 8) == 1'700'000'000ull && le64(m, 16) == 123'456ull);
  }
  CHECK(r.posted_at_reply.size() == 1 && r.posted_at_reply[0] == 1);   // the buffer went back before the reply
  // ACK_TO_HOST: nothing to do. Unknown type, short message, failed transfer: ignored, buffer back.
  CHECK(r.bench.model.send(21, ts_header(2)));
  r.bench.pump();
  CHECK(r.bench.model.send(21, ts_header(7)));
  r.bench.pump();
  CHECK(r.bench.model.send(21, {0xaa, 0x55, 0, 0}));
  r.bench.pump();
  fail_receive(r.bench, 21, 0x11);
  r.bench.pump();
  CHECK(r.boot.acks() == 1 && r.boot.ignored() == 3 && r.sent[20].size() == 1 && r.bench.model.channels[21].posted.size() == 1);
  // The clock not known: not answered.
  r.clock.known = false;
  CHECK(r.bench.model.send(21, ts_header(0)));
  r.bench.pump();
  CHECK(r.boot.unanswered() == 1 && r.sent[20].size() == 1);
  // Every bit flip of a CMD_TO_HOST: answered when the type is still CMD_TO_HOST, never a crash.
  r.clock.known = true;
  uint32_t expected_answers = 1;
  for (int bit = 0; bit < 64; ++bit) {
    std::vector<uint8_t> h = ts_header(0);
    h[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    expected_answers += h[5] == 0;
    CHECK(r.bench.model.send(21, h));
    r.bench.pump();
  }
  CHECK(r.boot.answered() == expected_answers && r.sent[20].size() == expected_answers);
  CHECK(r.bench.clean(__LINE__));
}

void test_boot_timesync_without_clock() {
  TimesyncRig r(false);
  CHECK(r.up());
  CHECK(r.bench.model.send(21, ts_header(0)));
  r.bench.pump();
  CHECK(r.boot.unanswered() == 1 && r.sent[20].empty() && r.bench.model.channels[21].posted.size() == 1);
  CHECK(r.periodic.tick(0) == QcomAicPeriodicTimesync::Tick::NoClock && r.sent[22].empty());
}

void test_periodic_timesync() {
  TimesyncRig r;
  CHECK(r.periodic.tick(0) == QcomAicPeriodicTimesync::Tick::NotOpen);
  CHECK(r.up());
  r.bench.model.qtimer = 192'000'000ull * 3;   // 30 s of QTimer at 19.2 MHz
  CHECK(r.periodic.tick(5'000) == QcomAicPeriodicTimesync::Tick::Sent);
  CHECK(r.sent[22].size() == 1);
  const uint64_t offset = r.clock.now - 30'000'000ull;
  if (r.sent[22].size() == 1) {
    const std::vector<uint8_t>& m = r.sent[22][0];
    CHECK(m.size() == 24 && m[0] == 0xaa && m[1] == 0x55 && m[5] == 1 && m[2] == 0 && m[3] == 0 && m[4] == 0 && m[6] == 0 && m[7] == 0);
    CHECK(le64(m, 8) == offset / 1'000'000 && le64(m, 16) == offset % 1'000'000);
  }
  CHECK(r.periodic.last_offset_us() == offset);
  CHECK(r.periodic.tick(500'000) == QcomAicPeriodicTimesync::Tick::NotDue);
  // The completion has not been processed yet: the next period is skipped.
  CHECK(r.periodic.tick(1'005'000) == QcomAicPeriodicTimesync::Tick::Skipped && r.periodic.skipped() == 1);
  r.bench.pump();
  CHECK(r.periodic.tick(1'500'000) == QcomAicPeriodicTimesync::Tick::NotDue);
  CHECK(r.periodic.tick(2'005'000) == QcomAicPeriodicTimesync::Tick::Sent && r.periodic.sent() == 2 && r.sent[22].size() == 2);
  r.bench.pump();
  // The card's registers read all-ones: no message.
  r.bench.model.regs.set_dead(true);
  CHECK(r.periodic.tick(3'005'000) == QcomAicPeriodicTimesync::Tick::LinkDown);
  r.bench.model.regs.set_dead(false);
  r.clock.known = false;
  CHECK(r.periodic.tick(4'005'000) == QcomAicPeriodicTimesync::Tick::NoClock);
  r.clock.known = true;
  CHECK(r.periodic.tick(5'005'000) == QcomAicPeriodicTimesync::Tick::Sent && r.sent[22].size() == 3);
  // A reset of the channel returns the message buffer; nothing is sent once closed.
  CHECK(r.bench.mhi.reset_channel(22) == MhiStatus::Ok);
  r.periodic.close();
  CHECK(r.periodic.tick(9'000'000) == QcomAicPeriodicTimesync::Tick::NotOpen);
  CHECK(r.bench.clean(__LINE__));
}

void test_timesync_open_failures() {
  TimesyncRig r;
  CHECK(r.bench.up({20, 22}));
  const uint64_t device = r.bench.arena.live_device_allocations();
  r.bench.arena.fail_after(0);
  CHECK(r.boot.open() == MhiStatus::NoMemory && r.periodic.open() == MhiStatus::NoMemory);
  r.bench.arena.clear_failures();
  CHECK(r.bench.arena.live_device_allocations() == device);
  CHECK(r.boot.open() == MhiStatus::Ok && r.periodic.open() == MhiStatus::Ok);
  CHECK(r.boot.open() == MhiStatus::BadArgument && r.periodic.open() == MhiStatus::BadArgument);
  TimesyncRig s;
  CHECK(s.bench.up({}));
  CHECK(s.boot.open() == MhiStatus::BadChannel);
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// RAS (13.2)

std::vector<uint8_t> ras_message(uint32_t source, uint32_t error_type, uint16_t version = 2) {
  std::vector<uint8_t> m(104, 0);
  put(m, 0, 0x55aa, 2);
  put(m, 2, version, 2);
  put(m, 4, 0x01020304, 4);
  m[8] = 0;
  m[9] = 7;
  put(m, 10, 92, 2);
  put(m, 12, static_cast<uint32_t>(-5), 4);
  put(m, 16, source, 4);
  put(m, 20, error_type, 4);
  put(m, 24, 10, 4);
  put(m, 28, 3, 4);
  put(m, 32, 1, 4);
  put(m, 36, 77, 4);
  for (int i = 0; i < 64; ++i) m[40 + i] = static_cast<uint8_t>(i + 1);
  return m;
}

// The rules of 13.2 written out independently of the decoder.
bool ras_valid(const std::vector<uint8_t>& m) {
  if (m.size() != 104) return false;
  const uint32_t version = m[2] | (m[3] << 8), length = m[10] | (m[11] << 8), error = m[20] | (m[21] << 8) | (m[22] << 16) | (uint32_t{m[23]} << 24);
  return m[0] == 0xaa && m[1] == 0x55 && version >= 1 && version <= 2 && m[8] == 0 && length == 92 && error <= 2;
}

void test_ras_decode() {
  RasReport report;
  CHECK(decode_ras_report(ConstByteView(ras_message(6, 0).data(), 104), &report));
  {
    std::vector<uint8_t> m = ras_message(6, 0);
    put(m, 40, 2, 4);
    put(m, 44, static_cast<uint32_t>(-12), 4);
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report));
    CHECK(report.version == 2 && report.sequence == 0x01020304 && report.id == 7 && report.result == -5 && report.source == 6);
    CHECK(report.error_type == RasErrorType::Correctable && report.threshold == 10 && report.ce_count == 3 && report.ue_count == 1 && report.interrupt == 77);
    RasTemperatureSyndrome t;
    CHECK(ras_temperature(report, &t) && t.threshold_type == 2 && t.temperature == -12);
    RasDdrSyndrome wrong;
    CHECK(!ras_ddr(report, &wrong));
  }
  {
    const std::vector<uint8_t> m = ras_message(0, 1);
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report));
    RasSocMemorySyndrome s;
    CHECK(ras_soc_memory(report, &s) && s.addresses[0] == 0x0807060504030201ull && s.addresses[7] == 0x403f3e3d3c3b3a39ull);
  }
  {
    const std::vector<uint8_t> m = ras_message(5, 2);
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report));
    RasNspMemorySyndrome s;
    CHECK(ras_nsp_memory(report, &s) && s.addresses[0] == 0x04030201u && s.addresses[7] == 0x201f1e1du && s.nsp_id == 33);
  }
  {
    const std::vector<uint8_t> m = ras_message(2, 0);
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report));
    RasDdrSyndrome s;
    CHECK(ras_ddr(report, &s) && s.count == 0x04030201u && s.irq_status == 0x08070605u && s.data_31_0[0] == 0x0c0b0a09u && s.data_127_96[1] == 0x2827'2625u);
    CHECK(s.addr_lsb == 0x2c2b2a29u && s.addr_msb == 0x2e2d && s.parity_bits == 0x302f && s.instance == 0x3231 && s.err_type == 0x3433);
  }
  {
    const std::vector<uint8_t> m = ras_message(3, 0);
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report));
    RasSystemBus1Syndrome s;
    CHECK(ras_system_bus1(report, &s) && s.slave == 0x04030201u && s.err_type == 0x08070605u && s.addr[0] == 0x0a09 && s.addr[7] == 0x1817 && s.instance == 0x19);
  }
  {
    const std::vector<uint8_t> m = ras_message(4, 0);
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report));
    RasSystemBus2Syndrome s;
    CHECK(ras_system_bus2(report, &s) && s.lsb3 == 0x04030201u && s.ext_id == 0x14131211u && s.path == 0x1615 && s.redirect == 0x1c1b);
    CHECK(s.valid == 0x1d && s.instance == 0x24);
  }
  {
    std::vector<uint8_t> m = ras_message(1, 0, 2);
    m[40 + 53] = 0x01;   // flag: power break
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report));
    RasPcieSyndrome s;
    CHECK(ras_pcie(report, &s) && s.bad_tlp == 0x04030201u && s.addr == 0x34333231u && s.index == 0x35 && s.flag == 1 && s.power_break);
    m[2] = 1;   // version 1: the flag is not valid
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report) && ras_pcie(report, &s) && !s.power_break);
  }
  CHECK(std::string(ras_source_name(6)) == "temperature sensors" && std::string(ras_source_name(9)) == "unknown");
  // Every truncated prefix is refused; every bit flip is accepted exactly when the rules still hold.
  const std::vector<uint8_t> valid = ras_message(2, 0);
  for (size_t n = 0; n < valid.size(); ++n) CHECK(!decode_ras_report(ConstByteView(valid.data(), n), &report));
  std::vector<uint8_t> longer = valid;
  longer.push_back(0);
  CHECK(!decode_ras_report(ConstByteView(longer.data(), longer.size()), &report));
  for (size_t bit = 0; bit < valid.size() * 8; ++bit) {
    std::vector<uint8_t> m = valid;
    m[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(decode_ras_report(ConstByteView(m.data(), m.size()), &report) == ras_valid(m));
  }
}

void test_ras_channel() {
  QcomAicBench b;
  QcomAicRas ras(b.mhi, b.arena);
  b.router.bind(14, &ras);
  CHECK(b.up({14}) && ras.open() == MhiStatus::Ok && ras.open() == MhiStatus::BadArgument);
  CHECK(b.model.channels[15].posted.size() == 1 && b.model.channels[15].posted.front().bytes == 104);
  CHECK(b.model.send(15, ras_message(6, 0)));
  b.pump();
  CHECK(b.model.send(15, ras_message(5, 2)));
  b.pump();
  QcomAicRas::Counters c = ras.counters();
  CHECK(c.ce == 1 && c.ue_nonfatal == 1 && c.ue == 0 && c.dropped == 0 && c.soc_resets == 0 && b.model.soc_resets == 0);
  RasReport report;
  CHECK(ras.recent(0, &report) && report.source == 5 && ras.recent(1, &report) && report.source == 6 && !ras.recent(2, &report));
  // Messages that break a rule are dropped; the buffer goes back each time.
  for (auto m : {ras_message(6, 3), ras_message(6, 0, 0), ras_message(6, 0, 3)}) {
    CHECK(b.model.send(15, m));
    b.pump();
  }
  {
    std::vector<uint8_t> m = ras_message(6, 0);
    m[8] = 1;   // a request, not a push
    CHECK(b.model.send(15, m));
    b.pump();
    m = ras_message(6, 0);
    m.resize(100);
    CHECK(b.model.send(15, m));
    b.pump();
    m = ras_message(6, 0);
    m.push_back(0);   // larger than the buffer: OVERFLOW
    CHECK(b.model.send(15, m));
    b.pump();
  }
  fail_receive(b, 15, 0x11);
  b.pump();
  c = ras.counters();
  CHECK(c.dropped == 7 && c.ce == 1 && b.model.channels[15].posted.size() == 1);
  // More than kRasKept reports: the newest are kept.
  for (uint32_t i = 0; i < 10; ++i) {
    std::vector<uint8_t> m = ras_message(6, 0);
    put(m, 4, 100 + i, 4);
    CHECK(b.model.send(15, m));
    b.pump();
  }
  CHECK(ras.recent(0, &report) && report.sequence == 109 && ras.recent(7, &report) && report.sequence == 102 && !ras.recent(8, &report));
  CHECK(ras.counters().ce == 11);
  CHECK(b.clean(__LINE__));
  // Uncorrectable: counted, and the card is reset (6.3).
  CHECK(b.model.send(15, ras_message(2, 1)));
  b.pump();
  c = ras.counters();
  CHECK(c.ue == 1 && c.soc_resets == 1 && b.model.soc_resets == 1);
  CHECK(b.model.regs.writes_to(0xb0).size() == 1 && b.model.regs.writes_to(0xb0)[0] == 1);
  ras.close();
}

void test_ras_failures() {
  QcomAicBench b;
  QcomAicRas ras(b.mhi, b.arena);
  CHECK(b.up({14}));
  const uint64_t device = b.arena.live_device_allocations();
  b.arena.fail_after(0);
  CHECK(ras.open() == MhiStatus::NoMemory);
  b.arena.clear_failures();
  CHECK(b.arena.live_device_allocations() == device);
  QcomAicBench c;
  QcomAicRas unstarted(c.mhi, c.arena);
  CHECK(c.up({}) && unstarted.open() == MhiStatus::BadChannel);
}

}  // namespace

int main() {
  test_boot_log();
  test_boot_log_bound();
  test_boot_log_failures();
  test_boot_timesync();
  test_boot_timesync_without_clock();
  test_periodic_timesync();
  test_timesync_open_failures();
  test_ras_decode();
  test_ras_channel();
  test_ras_failures();
  if (g_failed) {
    printf("QcomAicServicesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicServicesTest: all passed\n");
  return 0;
}
