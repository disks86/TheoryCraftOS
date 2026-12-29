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

// The SoC services of Xe2Xe3.md 14.7 against the register model: the remapper fields per platform and their read-modify-write (also from
// two threads at once), the PMT headers, GUID decode and location table (every bit flip of a GUID), PMT reads (index, window, alignment,
// bounds, runtime suspend, the counters), the device UID with its consistency rule, the MERT error codes with the deferred wedge, and the
// shared LMTT invalidation (start, join, finish by the interrupt, time-out, many threads against an interrupt thread).
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Soc.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kRemap = 0x280008;

struct RealTime final : hardware::driver::ITimeSource {
  uint64_t now_us() const override {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

struct Wedge final : IXe2WedgeSink {
  std::atomic<uint32_t> count{0};
  WedgeRecovery last = WedgeRecovery::VendorSpecific;
  void declare_wedged(WedgeRecovery recovery) override {
    last = recovery;
    ++count;
  }
};

uint32_t guid_of(uint8_t record, uint8_t capability, uint16_t device = kPmtBattlemageDevice) {
  return (uint32_t{record} << 30) | (uint32_t{capability} << 28) | (uint32_t{device} << 12) | 0x321;
}

void test_remapper() {
  {
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2SocRemapper remap(mmio, Xe2Platform::Battlemage);
    CHECK(remap.has_telemetry() && !remap.has_sysctrl());
    dev.regs.poke(kRemap, 0x00AB1234);
    CHECK(remap.set_telemetry_index(5));
    CHECK(dev.regs.peek(kRemap) == 0x05AB1234);
    CHECK(remap.set_telemetry_index(0));
    CHECK(dev.regs.peek(kRemap) == 0x00AB1234);
    dev.regs.clear_log();
    CHECK(!remap.set_sysctrl_index(3));
    CHECK(dev.regs.accesses().empty());
  }
  {
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2SocRemapper remap(mmio, Xe2Platform::CrescentIsland);
    CHECK(remap.has_telemetry() && remap.has_sysctrl());
    dev.regs.poke(kRemap, 0x7700FFFF);
    CHECK(remap.set_sysctrl_index(kRemapSysctrlIndex));
    CHECK(dev.regs.peek(kRemap) == 0x7703FFFF);
    const auto log = dev.regs.accesses();
    CHECK(log.size() == 2 && !log[0].write && log[0].offset == kRemap && log[1].write && log[1].offset == kRemap);
    CHECK(remap.set_sysctrl_index(0));
    CHECK(dev.regs.peek(kRemap) == 0x7700FFFF);
  }
  for (const Xe2Platform p : {Xe2Platform::LunarLake, Xe2Platform::PantherLake, Xe2Platform::WildcatLake, Xe2Platform::NovaLakeS,
                              Xe2Platform::NovaLakeP}) {
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2SocRemapper remap(mmio, p);
    CHECK(!remap.set_telemetry_index(1) && !remap.set_sysctrl_index(3));
    CHECK(dev.regs.accesses().empty());
  }
}

// Two threads change the two fields at once; the lock keeps every update of the other field.
void test_remapper_threads() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2SocRemapper remap(mmio, Xe2Platform::CrescentIsland);
  dev.regs.poke(kRemap, 0x0000BEEF);
  std::thread a([&] {
    for (uint32_t i = 0; i < 3000; ++i) CHECK(remap.set_telemetry_index(static_cast<uint8_t>(i)));
    CHECK(remap.set_telemetry_index(0x11));
  });
  std::thread b([&] {
    for (uint32_t i = 0; i < 3000; ++i) CHECK(remap.set_sysctrl_index(static_cast<uint8_t>(i * 7)));
    CHECK(remap.set_sysctrl_index(0x22));
  });
  a.join();
  b.join();
  CHECK(dev.regs.peek(kRemap) == 0x1122BEEF);
}

void test_pmt_tables() {
  const auto headers = pmt_capability_headers();
  CHECK(headers.size() == 2);
  CHECK(headers[0].vsec_id == 2 && headers[0].revision == 1 && headers[0].length == 0x10 && headers[0].entries == 2 &&
        headers[0].entry_dwords == 4 && headers[0].bar == 0 && headers[0].discovery_offset == 0x35B000);
  CHECK(headers[1].vsec_id == 4 && headers[1].revision == 1 && headers[1].length == 0x10 && headers[1].entries == 2 &&
        headers[1].entry_dwords == 6 && headers[1].bar == 0 && headers[1].discovery_offset == 0x35B060);

  const PmtGuid g = decode_pmt_guid(0xDE2F8A57u);
  CHECK(g.iteration == 7 && g.segment == 5 && g.soc_sku == 0xA && g.device == 0xE2F8 && g.capability == 1 && g.record == 3);

  struct Row {
    uint8_t record, capability, index;
    uint32_t offset;
  };
  const Row rows[] = {
      {0, 1, 0, 0x200}, {0, 2, 0, 0x14A0}, {1, 2, 1, 0x18D8}, {1, 1, 1, 0}, {2, 1, 1, 0x1000}, {2, 2, 1, 0},
      {0, 0, 2, 0},     {1, 0, 4, 0},      {2, 0, 4, 0},      {3, 0, 4, 0},
  };
  for (const Row& r : rows) {
    PmtLocation loc;
    CHECK(pmt_location(guid_of(r.record, r.capability), &loc) == PmtStatus::Ok);
    CHECK(loc.remap_index == r.index && loc.offset == r.offset);
  }
  PmtLocation loc;
  CHECK(pmt_location(guid_of(3, 1), &loc) == PmtStatus::BadGuid);
  CHECK(pmt_location(guid_of(3, 2), &loc) == PmtStatus::BadGuid);
  for (uint8_t record = 0; record < 4; ++record) CHECK(pmt_location(guid_of(record, 3), &loc) == PmtStatus::BadGuid);
  CHECK(pmt_location(guid_of(0, 1, 0xE2F9), &loc) == PmtStatus::BadGuid);
  CHECK(pmt_location(0, &loc) == PmtStatus::BadGuid);
  CHECK(pmt_location(0xFFFFFFFFu, &loc) == PmtStatus::BadGuid);

  // Every bit flip of a valid GUID: a flip in the device field is refused; any other is either refused or a row of the table.
  const uint32_t base = guid_of(0, 1);
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint32_t flipped = base ^ (1u << bit);
    PmtLocation l{0xEE, 0xEEEE};
    const PmtStatus s = pmt_location(flipped, &l);
    if (bit >= 12 && bit < 28) {
      CHECK(s == PmtStatus::BadGuid);
    } else if (bit < 12) {
      CHECK(s == PmtStatus::Ok && l.remap_index == 0 && l.offset == 0x200);   // iteration, segment and SKU do not choose the record
    } else {
      CHECK(s == PmtStatus::Ok || s == PmtStatus::BadGuid);
      if (s == PmtStatus::Ok) CHECK(l.remap_index <= 4);
    }
  }

  CHECK(pmt_counter_offset(PmtCounter::Energy) == 0x30 && pmt_counter_offset(PmtCounter::FirmwareVersion) == 0xA0);
  CHECK(pmt_counter_offset(PmtCounter::G7Residency) == 0x4B0 && pmt_counter_offset(PmtCounter::ModSResidency) == 0x4D0);
  CHECK(pmt_counter_offset(PmtCounter::G2Residency) == 0x530 && pmt_counter_offset(PmtCounter::G6Residency) == 0x538);
  CHECK(pmt_counter_offset(PmtCounter::G8Residency) == 0x540 && pmt_counter_offset(PmtCounter::G10Residency) == 0x548);
  CHECK(pmt_counter_offset(PmtCounter::PcieL0Residency) == 0x570 && pmt_counter_offset(PmtCounter::PcieL1Residency) == 0x578);
  CHECK(pmt_counter_offset(PmtCounter::PcieL12Residency) == 0x580);
  CHECK(pmt_energy_package(0x1111222233334444ull) == 0x33334444u && pmt_energy_card(0x1111222233334444ull) == 0x11112222u);
}

void test_pmt_read() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2SocRemapper remap(mmio, Xe2Platform::Battlemage);
  IntelXe2Pmt pmt(mmio, remap, Xe2Platform::Battlemage);
  CHECK(pmt.supported());
  dev.regs.poke(kRemap, 0x00001234);
  // The OOBMSM 1 telemetry record at 0x1000: bytes 0x00..0x0F.
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t b = 4 * i;
    dev.regs.poke(kPmtWindowBase + 0x1000 + b, b | (b + 1) << 8 | (b + 2) << 16 | (b + 3) << 24);
  }
  uint8_t out[7] = {};
  CHECK(pmt.read(guid_of(2, 1), 3, ArrayView<uint8_t>(out)) == PmtStatus::Ok);
  for (uint32_t i = 0; i < 7; ++i) CHECK(out[i] == 3 + i);
  CHECK(dev.regs.peek(kRemap) == 0x01001234);
  // Only dword reads inside the window, in address order.
  uint64_t last = 0;
  for (const auto& a : dev.regs.accesses()) {
    if (a.offset == kRemap) continue;
    CHECK(!a.write && a.bytes == 4 && (a.offset & 3) == 0 && a.offset >= kPmtWindowBase + 0x1000 && a.offset > last);
    last = a.offset;
  }
  // An empty read only sets the index.
  CHECK(pmt.read(guid_of(0, 0), 0, ArrayView<uint8_t>()) == PmtStatus::Ok);
  CHECK(dev.regs.peek(kRemap) == 0x02001234);

  // Bounds: the end of the window, one byte past it, and offsets that would wrap.
  uint8_t one[1];
  CHECK(pmt.read(guid_of(1, 1), kPmtWindowBytes - 1, ArrayView<uint8_t>(one)) == PmtStatus::Ok);
  dev.regs.clear_log();
  CHECK(pmt.read(guid_of(1, 1), kPmtWindowBytes, ArrayView<uint8_t>(one)) == PmtStatus::OutOfRange);
  CHECK(pmt.read(guid_of(2, 1), kPmtWindowBytes - 0x1000, ArrayView<uint8_t>(one)) == PmtStatus::OutOfRange);
  CHECK(pmt.read(guid_of(2, 1), 0xFFFFFFFFu, ArrayView<uint8_t>(one)) == PmtStatus::OutOfRange);
  CHECK(pmt.read(guid_of(3, 1), 0, ArrayView<uint8_t>(one)) == PmtStatus::BadGuid);
  CHECK(dev.regs.accesses().empty());

  // Runtime suspended: no access at all.
  pmt.set_runtime_suspended(true);
  CHECK(pmt.read(guid_of(0, 1), 0, ArrayView<uint8_t>(one)) == PmtStatus::Suspended);
  uint64_t value = 0;
  CHECK(pmt.read_counter(PmtCounter::Energy, &value) == PmtStatus::Suspended);
  CHECK(dev.regs.write_count() == 0);
  pmt.set_runtime_suspended(false);

  // The power unit's energy counter: GUID from 0x35B004, record at 0x200, counter at 0x30.
  dev.regs.poke(kPmtPowerUnitGuid, guid_of(0, 1));
  dev.regs.poke(kPmtWindowBase + 0x230, 0xCAFE0001);
  dev.regs.poke(kPmtWindowBase + 0x234, 0x00BEEF02);
  CHECK(pmt.read_counter(PmtCounter::Energy, &value) == PmtStatus::Ok);
  CHECK(value == 0x00BEEF02CAFE0001ull && pmt_energy_package(value) == 0xCAFE0001u && pmt_energy_card(value) == 0x00BEEF02u);
  CHECK((dev.regs.peek(kRemap) >> 24) == 0);
  dev.regs.poke(kPmtWindowBase + 0x200 + 0x580, 77);
  dev.regs.poke(kPmtWindowBase + 0x200 + 0x584, 0);
  CHECK(pmt.read_counter(PmtCounter::PcieL12Residency, &value) == PmtStatus::Ok && value == 77);
  CHECK(pmt.read_counter(PmtCounter::Count, &value) == PmtStatus::OutOfRange);
  // A power-unit GUID that is not Battlemage's.
  dev.regs.poke(kPmtPowerUnitGuid, guid_of(0, 1, 0x1234));
  CHECK(pmt.read_counter(PmtCounter::Energy, &value) == PmtStatus::BadGuid);

  // Other platforms: unsupported, nothing touched (Crescent Island has the field but no Linux PMT region, 19.3).
  for (const Xe2Platform p : {Xe2Platform::LunarLake, Xe2Platform::CrescentIsland, Xe2Platform::PantherLake}) {
    FakeIntelXe2Device other;
    IntelXe2Mmio m(other.regs, false);
    IntelXe2SocRemapper r(m, p);
    IntelXe2Pmt t(m, r, p);
    CHECK(!t.supported());
    CHECK(t.read(guid_of(0, 1), 0, ArrayView<uint8_t>(one)) == PmtStatus::Unsupported);
    CHECK(t.read_counter(PmtCounter::Energy, &value) == PmtStatus::Unsupported);
    CHECK(other.regs.accesses().empty());
  }
  CHECK(pmt_status_name(PmtStatus::Suspended)[0] != '?');
}

void test_device_uid() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.regs.poke(kDeviceUidLow, 0x89ABCDEF);
  dev.regs.poke(kDeviceUidHigh, 0x01234567);
  uint64_t uid = 0;
  CHECK(read_device_uid(mmio, Xe2Platform::CrescentIsland, false, &uid) == DeviceUidStatus::Ok);
  CHECK(uid == 0x0123456789ABCDEFull);
  const auto log = dev.regs.accesses();
  CHECK(log.size() == 3 && log[0].offset == kDeviceUidHigh && log[1].offset == kDeviceUidLow && log[2].offset == kDeviceUidHigh);
  char text[kDeviceUidTextBytes];
  CHECK(format_device_uid(uid, ArrayView<char>(text)));
  CHECK(text[0] == '0' && text[1] == 'x' && text[2] == '0' && text[3] == '1' && text[17] == 'f' && text[18] == '\0');
  char shorter[kDeviceUidTextBytes - 1] = {'z'};
  CHECK(!format_device_uid(uid, ArrayView<char>(shorter)) && shorter[0] == 'z');

  // A high dword that settles on the second try.
  dev.regs.clear_log();
  dev.regs.define(kDeviceUidHigh).script({1, 2, 2});
  CHECK(read_device_uid(mmio, Xe2Platform::CrescentIsland, false, &uid) == DeviceUidStatus::Ok);
  CHECK(uid == (0x0000000289ABCDEFull));
  // One that never settles: 5 tries, the last pair.
  dev.regs.clear_log();
  std::atomic<uint32_t> high_reads{0};   // (the model copies the hook for every read: the count lives outside it)
  dev.regs.define(kDeviceUidHigh).on_read([&high_reads](uint64_t) { return uint64_t{++high_reads}; });
  CHECK(read_device_uid(mmio, Xe2Platform::CrescentIsland, false, &uid) == DeviceUidStatus::Inconsistent);
  CHECK(dev.regs.read_count(kDeviceUidLow) == 5);
  // Not Crescent Island, or a VF: nothing read.
  dev.regs.clear_log();
  CHECK(read_device_uid(mmio, Xe2Platform::CrescentIsland, true, &uid) == DeviceUidStatus::Unsupported);
  CHECK(read_device_uid(mmio, Xe2Platform::Battlemage, false, &uid) == DeviceUidStatus::Unsupported);
  CHECK(dev.regs.accesses().empty());
}

void test_mert_errors() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  FakeDriverTime time;
  Wedge wedge;
  IntelXe2Mert mert(mmio, time, wedge, Xe2Platform::CrescentIsland);
  CHECK(mert.supported());

  // Nothing pending: one read, no write.
  mert.handle_interrupt();
  CHECK(dev.regs.write_count() == 0 && dev.regs.read_count(kMertErrorPort) == 1);
  // An LMTT fault of VF 37: cleared, counted, no wedge.
  dev.regs.poke(kMertErrorPort, (37u << 9) | 5u);
  mert.handle_interrupt();
  CHECK(dev.regs.peek(kMertErrorPort) == 0 && mert.lmtt_faults() == 1 && mert.last_fault_vf() == 37 && mert.fatal_errors() == 0);
  CHECK(!mert.process_pending() && wedge.count == 0);
  // Code 0 with a VF number: cleared, nothing else.
  dev.regs.poke(kMertErrorPort, 3u << 9);
  mert.handle_interrupt();
  CHECK(dev.regs.peek(kMertErrorPort) == 0 && mert.fatal_errors() == 0 && mert.lmtt_faults() == 1);
  // An unmapped GGTT access: the wedge waits for the thread, then happens once with "rebind and bus reset".
  dev.regs.poke(kMertErrorPort, (2u << 9) | 1u);
  mert.handle_interrupt();
  CHECK(mert.fatal_errors() == 1 && mert.last_fatal_code() == 1 && wedge.count == 0 && !mert.wedged());
  CHECK(mert.process_pending() && wedge.count == 1 && wedge.last == WedgeRecovery::RebindOrBusReset && mert.wedged());
  CHECK(!mert.process_pending() && wedge.count == 1);
  // An unnamed code: wedge too (already wedged: not declared again).
  dev.regs.poke(kMertErrorPort, 9u);
  mert.handle_interrupt();
  CHECK(mert.fatal_errors() == 2 && mert.last_fatal_code() == 9);
  CHECK(!mert.process_pending() && wedge.count == 1);
  // Every code of the 6-bit field.
  for (uint32_t code = 1; code < 64; ++code) {
    FakeIntelXe2Device d;
    IntelXe2Mmio m(d.regs, false);
    Wedge w;
    IntelXe2Mert x(m, time, w, Xe2Platform::CrescentIsland);
    d.regs.poke(kMertErrorPort, code | (0xFFu << 9));
    x.handle_interrupt();
    CHECK(d.regs.peek(kMertErrorPort) == 0);
    CHECK(x.process_pending() == (code != 5));
    CHECK(x.lmtt_faults() == (code == 5 ? 1u : 0u));
    if (code == 5) CHECK(x.last_fault_vf() == 0xFF);
  }
  // A dead device: counted, no write, no wedge.
  dev.regs.clear_log();
  dev.regs.set_dead(true);
  mert.handle_interrupt();
  CHECK(mert.dead_reads() == 1 && dev.regs.write_count() == 0);
  dev.regs.set_dead(false);

  // Other platforms: nothing.
  FakeIntelXe2Device other;
  IntelXe2Mmio m(other.regs, false);
  IntelXe2Mert none(m, time, wedge, Xe2Platform::Battlemage);
  CHECK(!none.supported());
  none.handle_interrupt();
  CHECK(none.invalidate_lmtt() == MertStatus::Unsupported);
  CHECK(other.regs.accesses().empty());
  CHECK(mert_status_name(MertStatus::TimedOut)[0] != '?');
}

void test_mert_invalidation() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  FakeDriverTime time;
  Wedge wedge;
  IntelXe2Mert mert(mmio, time, wedge, Xe2Platform::CrescentIsland);

  // Finished by the interrupt 500 us later.
  time.at(500, [&] {
    CHECK(dev.regs.peek(kMertInvalidate) == 1);
    dev.regs.poke(kMertInvalidate, 0);
    mert.handle_interrupt();
  });
  const uint64_t start = time.now_us();
  CHECK(mert.invalidate_lmtt() == MertStatus::Ok);
  CHECK(time.now_us() - start >= 500 && time.now_us() - start < 2000);
  CHECK(mert.invalidations_started() == 1 && mert.invalidations_finished() == 1 && !mert.invalidation_outstanding());
  uint32_t writes = 0;
  for (const auto& w : dev.regs.writes()) writes += w.offset == kMertInvalidate;
  CHECK(writes == 1);

  // An interrupt while the valid bit is still set does not finish it; the hardware never finishes: time-out after 250 ms.
  time.at(100, [&] { mert.handle_interrupt(); });
  const uint64_t t0 = time.now_us();
  CHECK(mert.invalidate_lmtt() == MertStatus::TimedOut);
  CHECK(time.now_us() - t0 >= kMertInvalidateTimeoutUs && time.now_us() - t0 <= kMertInvalidateTimeoutUs + kMertPollMaxUs);
  CHECK(mert.invalidation_outstanding() && mert.invalidations_finished() == 1);
  // A second caller joins the outstanding one: no second start.
  dev.regs.clear_log();
  CHECK(mert.invalidate_lmtt(1000) == MertStatus::TimedOut);
  CHECK(dev.regs.write_count() == 0 && mert.invalidations_started() == 2);
  // It finishes; the joined caller would be done; the next caller starts a new one.
  dev.regs.poke(kMertInvalidate, 0);
  mert.handle_interrupt();
  CHECK(!mert.invalidation_outstanding() && mert.invalidations_finished() == 2);
  time.at(20, [&] {
    dev.regs.poke(kMertInvalidate, 0);
    mert.handle_interrupt();
  });
  CHECK(mert.invalidate_lmtt() == MertStatus::Ok && mert.invalidations_started() == 3);
  // A zero time-out: one check, then the time-out.
  dev.regs.clear_log();
  CHECK(mert.invalidate_lmtt(0) == MertStatus::TimedOut && mert.invalidations_started() == 4);
}

// Many threads ask for invalidations while an "interrupt" thread finishes whatever the hardware started: every call ends Ok, and no
// invalidation is started while one is outstanding.
void test_mert_threads() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  RealTime time;
  Wedge wedge;
  IntelXe2Mert mert(mmio, time, wedge, Xe2Platform::CrescentIsland);
  std::atomic<uint32_t> overlapping{0};
  dev.regs.define(kMertInvalidate).on_write([&](uint64_t value) {
    if ((value & 1) && mert.invalidations_started() > mert.invalidations_finished() + 1) ++overlapping;
  });
  std::atomic<bool> stop{false};
  std::thread irq([&] {
    while (!stop.load()) {
      if (dev.regs.peek(kMertInvalidate) & 1) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
        dev.regs.poke(kMertInvalidate, 0);
      }
      mert.handle_interrupt();
      std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
  });
  std::vector<std::thread> callers;
  std::atomic<uint32_t> ok{0};
  for (uint32_t t = 0; t < 6; ++t) {
    callers.emplace_back([&] {
      for (uint32_t i = 0; i < 40; ++i) ok += mert.invalidate_lmtt(2'000'000) == MertStatus::Ok;
    });
  }
  for (auto& c : callers) c.join();
  stop = true;
  irq.join();
  CHECK(ok == 240);
  CHECK(overlapping == 0);
  CHECK(mert.invalidations_started() == mert.invalidations_finished() && mert.invalidations_started() >= 1 &&
        mert.invalidations_started() <= 240);
  CHECK(wedge.count == 0);
}

}  // namespace

int main() {
  test_remapper();
  test_remapper_threads();
  test_pmt_tables();
  test_pmt_read();
  test_device_uid();
  test_mert_errors();
  test_mert_invalidation();
  test_mert_threads();
  if (g_failed) {
    printf("IntelXe2SocTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2SocTest: all passed\n");
  return 0;
}
