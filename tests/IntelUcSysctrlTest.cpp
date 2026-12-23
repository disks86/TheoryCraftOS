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

// The system controller mailbox and the HECI status bits (GuCHuC/IntelUcSysctrl; docs/Hardware/Intel/GuCHuC.GscServices.md 4, 5): the
// window routing, the frame exchange against the mailbox model (order, phase, multi-frame requests and replies, every timeout and reply
// check), the RAS commands with their exact lengths and status fields, the payload parsers with truncation and bit flips, the event
// loop, the recovery policy, and the firmware-status bits of 5.
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcServices.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSysctrl.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_uc;
using namespace hardware::driver;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

UcPlatform platform(UcPlatformId id, bool discrete, bool vf = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = 3511;
  p.media_ip = 3500;
  p.discrete = discrete;
  p.virtual_function = vf;
  return p;
}
const UcPlatform kCri = platform(UcPlatformId::CrescentIsland, true);

void put_class(Bytes& b, uint8_t severity, uint8_t component, uint8_t tile = 0, uint32_t instance = 0, uint32_t cause = 0) {
  b.push_back(severity);
  b.push_back(component);
  b.push_back(tile);
  svc_put32(b, instance);
  svc_put32(b, cause);
  b.push_back(0);
}

struct Record {
  uint32_t value = 1;
  uint8_t severity = 2, component = 2;
  uint32_t details[16] = {};
};
Bytes soc_errors(const std::vector<Record>& records, bool more) {
  Bytes b;
  b.push_back(static_cast<uint8_t>(records.size()));
  b.push_back(more ? 1 : 0);
  for (size_t i = 0; i < 3; ++i) {
    const Record r = i < records.size() ? records[i] : Record{0, 0, 0, {}};
    svc_put32(b, r.value);
    put_class(b, r.severity, r.component);
    svc_put64(b, 0x1000 + i);
    for (uint32_t d : r.details) svc_put32(b, d);
  }
  return b;
}

struct Rig {
  FakeDriverTime time;
  RegisterModel bar{"bar0", 0x400000};
  FakeSysctrl model{bar};
  UcSysctrl sc{bar, time, kCri};
};

void test_access() {
  {
    FakeDriverTime time;
    RegisterModel bar("bar0", 0x400000);
    UcSysctrl other(bar, time, platform(UcPlatformId::Battlemage, true));
    CHECK(other.map() == UcSysctrlStatus::NotSupported && bar.write_count() == 0);
    UcSysctrl vf(bar, time, platform(UcPlatformId::CrescentIsland, true, true));
    CHECK(vf.map() == UcSysctrlStatus::NotSupported);
    uint32_t flags = 0;
    CHECK(vf.application_status(0x0C, &flags) == UcSysctrlStatus::NotSupported);
    CHECK(uc_has_sysctrl(kCri) && !uc_has_sysctrl(platform(UcPlatformId::CrescentIsland, true, true)));
  }
  Rig r;
  uint32_t flags = 0;
  CHECK(r.sc.application_status(0x0C, &flags) == UcSysctrlStatus::NotMapped);
  r.bar.poke(0x280008, 0xFF00FF0F);
  CHECK(r.sc.map() == UcSysctrlStatus::Ok && r.bar.peek(0x280008) == 0xFF03FF0F);
  r.sc.unmap();
  CHECK(r.bar.peek(0x280008) == 0xFF00FF0F);
  CHECK(r.sc.application_status(0x0C, &flags) == UcSysctrlStatus::NotMapped);
  for (int s = 0; s <= static_cast<int>(UcSysctrlStatus::CommandStatus); ++s) CHECK(uc_sysctrl_status_name(static_cast<UcSysctrlStatus>(s))[0] != '?');
}

void test_exchange() {
  Rig r;
  CHECK(r.sc.map() == UcSysctrlStatus::Ok);
  r.model.handler = [](uint8_t group, uint8_t command, const Bytes& data) {
    Bytes out;
    if (group == 0xFF && command == 0x05) svc_put32(out, data[0] == 0x0C ? 0x7 : 0x1);
    if (group == 0x10) out.assign(300, 0);
    for (size_t i = 0; i < out.size() && group == 0x10; ++i) out[i] = static_cast<uint8_t>(i * 3 + data.size());
    return out;
  };
  uint32_t flags = 0;
  CHECK(r.sc.application_status(0x0C, &flags) == UcSysctrlStatus::Ok && flags == 0x7);
  CHECK(r.model.requests.size() == 1 && r.model.requests[0].group == 0xFF && r.model.requests[0].command == 5 && r.model.requests[0].data[0] == 0x0C);
  // One frame: DATA0..3, then MB_CTRL = busy | index 0 | last 0 | command 5 | the opposite phase.
  CHECK(r.bar.wrote_in_order({{0x35B014, 0x5FF}, {0x35B018, 0xC}, {0x35B01C, 0}, {0x35B020, 0}, {0x35B010, 0x81000005}}));
  CHECK(r.sc.application_status(0x0D, &flags) == UcSysctrlStatus::Ok && flags == 0x1);
  // Phase toggled for the second message.
  CHECK(r.bar.wrote_in_order({{0x35B010, 0x81000005}, {0x35B010, 0x80000005}}));
  // A 7-frame request and a 19-frame reply.
  Bytes data(100);
  for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i);
  Bytes reply(300);
  uint32_t got = 0;
  const size_t before = r.bar.writes_to(0x35B010).size();
  CHECK(r.sc.exchange(0x10, 0x22, ConstByteView(data.data(), data.size()), ByteView(reply.data(), reply.size()), &got) == UcSysctrlStatus::Ok);
  CHECK(got == 300 && reply[0] == 108 && reply[299] == static_cast<uint8_t>(299 * 3 + 108));
  CHECK(r.model.requests.back().data.size() == 108 && std::memcmp(r.model.requests.back().data.data(), data.data(), 100) == 0);
  const std::vector<uint64_t> ctrl = r.bar.writes_to(0x35B010);
  // 7 frame writes with indexes 0..6 and last index 6, then 19 "response ready" clears.
  for (uint32_t f = 0; f < 7; ++f) CHECK(((ctrl[before + f] >> 16) & 0x3F) == f && ((ctrl[before + f] >> 8) & 0x3F) == 6 && (ctrl[before + f] >> 31) == 1);
  uint32_t clears = 0;
  for (size_t i = before + 7; i < ctrl.size(); ++i) clears += (ctrl[i] & (1u << 29)) == 0 && (ctrl[i] >> 31) == 0;
  CHECK(clears == 19);
  // A short reply buffer takes the front; extra frames are drained.
  Bytes front(10);
  CHECK(r.sc.exchange(0x10, 0x22, ConstByteView(), ByteView(front.data(), front.size()), &got) == UcSysctrlStatus::Ok && got == 10 && front[1] == 15);
  // The largest request (64 frames), and one byte more.
  Bytes most(1020, 1), over(1021, 1);
  CHECK(r.sc.exchange(0x10, 0x22, ConstByteView(most.data(), most.size()), ByteView(reply.data(), reply.size()), &got) == UcSysctrlStatus::Ok);
  CHECK(r.sc.exchange(0x10, 0x22, ConstByteView(over.data(), over.size()), ByteView(reply.data(), reply.size()), &got) == UcSysctrlStatus::TooLarge);
  CHECK(r.sc.exchange(0x10, 0x80, ConstByteView(), ByteView(reply.data(), reply.size()), &got) == UcSysctrlStatus::TooLarge);
  CHECK(r.model.violations.empty());
}

void test_exchange_failures() {
  for (int f = 0; f < 7; ++f) {
    Rig r;
    CHECK(r.sc.map() == UcSysctrlStatus::Ok);
    r.model.handler = [](uint8_t, uint8_t, const Bytes&) { return Bytes(40, 1); };
    UcSysctrlStatus want = UcSysctrlStatus::Ok;
    switch (f) {
      case 0: r.bar.poke(0x35B010, 1u << 31), r.model.take_frames = false, want = UcSysctrlStatus::BusyTimeout; break;   // busy from before
      case 1: r.model.take_frames = false, want = UcSysctrlStatus::BusyTimeout; break;
      case 2: r.model.respond = false, want = UcSysctrlStatus::ResponseTimeout; break;
      case 3: r.model.skip_frame = true, want = UcSysctrlStatus::BadFrame; break;
      case 4: r.model.flip_response_bit = true, want = UcSysctrlStatus::BadResponse; break;
      case 5: r.model.wrong_group = true, want = UcSysctrlStatus::BadResponse; break;
      case 6: r.model.result = 3, want = UcSysctrlStatus::Result; break;
    }
    Bytes reply(64);
    uint32_t got = 0;
    CHECK(r.sc.exchange(0x01, 0x22, ConstByteView(), ByteView(reply.data(), reply.size()), &got) == want);
    if (f <= 2) CHECK(r.time.total_delay_us() >= 500'000);
    if (f == 6) CHECK(r.sc.last_result() == 3);
  }
  // Unmapped window: the controller never takes the frame.
  Rig r;
  CHECK(r.sc.map() == UcSysctrlStatus::Ok);
  r.bar.poke(0x280008, 0);
  uint32_t flags;
  CHECK(r.sc.application_status(0x0C, &flags) == UcSysctrlStatus::BusyTimeout);
}

void test_ras_commands() {
  Rig r;
  CHECK(r.sc.map() == UcSysctrlStatus::Ok);
  uint32_t status_field = 0;
  int32_t trim = 0;
  uint8_t bad_severity = 0;
  r.model.handler = [&](uint8_t group, uint8_t command, const Bytes& q) {
    Bytes out;
    if (group != 0x01) return out;
    const uint8_t sev = bad_severity ? bad_severity : 2;
    switch (command) {
      case 0x03:   // get counter
        put_class(out, sev, q[1], 1, 2, 3);
        svc_put32(out, 77);
        svc_put64(out, 0xABCDEF);
        svc_put32(out, 100);
        out.resize(256, 0);
        break;
      case 0x04:
        put_class(out, sev, q[1]);
        svc_put32(out, 0);
        svc_put64(out, 0x55);
        svc_put32(out, status_field);
        out.resize(40, 0);
        break;
      case 0x05:
        put_class(out, sev, q[1]);
        svc_put32(out, 42);
        out.resize(32, 0);
        break;
      case 0x06:
        put_class(out, sev, q[1]);
        svc_put32(out, 0);
        svc_put32(out, svc_get32(q.data() + 12));
        svc_put32(out, status_field);
        out.resize(32, 0);
        break;
      case 0x0B: out = {1, 0, 0, 0}; break;
      case 0x0C:
        svc_put32(out, status_field);
        out.push_back(q[0]);
        out.resize(16, 0);
        break;
    }
    if (trim) out.resize(out.size() - static_cast<size_t>(trim));
    return out;
  };
  UcRasCounter counter;
  CHECK(r.sc.get_counter(UcRasSeverity::Uncorrectable, UcRasComponent::DeviceMemory, &counter) == UcSysctrlStatus::Ok);
  CHECK(counter.value == 77 && counter.timestamp == 0xABCDEF && counter.threshold == 100 && counter.error_class.tile == 1 &&
        counter.error_class.instance == 2 && counter.error_class.cause == 3 && counter.error_class.component == UcRasComponent::DeviceMemory);
  // The request: severity and component only, then a reserved dword (16 bytes).
  {
    const Bytes& q = r.model.requests.back().data;
    CHECK(q[0] == 2 && q[1] == 1 && q[2] == 0 && svc_get32(q.data() + 3) == 0 && svc_get32(q.data() + 7) == 0 && q[11] == 0 && svc_get32(q.data() + 12) == 0);
  }
  uint64_t when = 0;
  CHECK(r.sc.clear_counter(UcRasSeverity::Correctable, UcRasComponent::Pcie, &when) == UcSysctrlStatus::Ok && when == 0x55);
  uint32_t threshold = 0, applied = 0;
  CHECK(r.sc.get_threshold(UcRasSeverity::Correctable, UcRasComponent::Pcie, &threshold) == UcSysctrlStatus::Ok && threshold == 42);
  CHECK(r.sc.set_threshold(UcRasSeverity::Correctable, UcRasComponent::Pcie, 9, &applied) == UcSysctrlStatus::Ok && applied == 9);
  CHECK(r.model.requests.back().data.size() >= 20 && svc_get32(r.model.requests.back().data.data() + 16) == 0);
  UcRasHealth health = UcRasHealth::Ok, resulting = UcRasHealth::Ok;
  CHECK(r.sc.get_health(&health) == UcSysctrlStatus::Ok && health == UcRasHealth::Warning);
  CHECK(r.sc.set_health(UcRasHealth::Critical, &resulting) == UcSysctrlStatus::Ok && resulting == UcRasHealth::Critical);
  // Status fields.
  status_field = 4;
  CHECK(r.sc.clear_counter(UcRasSeverity::Correctable, UcRasComponent::Pcie, &when) == UcSysctrlStatus::CommandStatus && r.sc.last_ras_status() == 4);
  CHECK(r.sc.set_threshold(UcRasSeverity::Correctable, UcRasComponent::Pcie, 9, &applied) == UcSysctrlStatus::CommandStatus);
  CHECK(r.sc.set_health(UcRasHealth::Ok, &resulting) == UcSysctrlStatus::CommandStatus);
  status_field = 0;
  // Out-of-range fields.
  bad_severity = 4;
  CHECK(r.sc.get_counter(UcRasSeverity::Correctable, UcRasComponent::Pcie, &counter) == UcSysctrlStatus::BadPayload);
  CHECK(r.sc.get_threshold(UcRasSeverity::Correctable, UcRasComponent::Pcie, &threshold) == UcSysctrlStatus::BadPayload);
  bad_severity = 0;
  CHECK(r.sc.get_counter(UcRasSeverity::Correctable, UcRasComponent::NotSupported, &counter) == UcSysctrlStatus::BadPayload);
  // A reply shorter than the command's: every command checks its length.
  trim = 4;
  CHECK(r.sc.get_counter(UcRasSeverity::Correctable, UcRasComponent::Pcie, &counter) == UcSysctrlStatus::BadLength);   // (16 frames hold 252 bytes)
  trim = 20;
  CHECK(r.sc.get_counter(UcRasSeverity::Correctable, UcRasComponent::Pcie, &counter) == UcSysctrlStatus::BadLength);
  CHECK(r.sc.clear_counter(UcRasSeverity::Correctable, UcRasComponent::Pcie, &when) == UcSysctrlStatus::BadLength);
  CHECK(r.sc.get_threshold(UcRasSeverity::Correctable, UcRasComponent::Pcie, &threshold) == UcSysctrlStatus::BadLength);
  CHECK(r.sc.set_threshold(UcRasSeverity::Correctable, UcRasComponent::Pcie, 1, &applied) == UcSysctrlStatus::BadLength);
  trim = 0;
  r.model.handler = [](uint8_t, uint8_t command, const Bytes&) { return command == 0x0B ? Bytes{3, 0, 0, 0} : Bytes(16, 0); };
  CHECK(r.sc.get_health(&health) == UcSysctrlStatus::BadPayload);
  r.model.handler = [](uint8_t, uint8_t, const Bytes&) {
    Bytes out(16, 0);
    out[4] = 3;
    return out;
  };
  CHECK(r.sc.set_health(UcRasHealth::Ok, &resulting) == UcSysctrlStatus::BadPayload);
  CHECK(r.model.violations.empty());
}

void test_parsers() {
  Record a;
  a.component = 6;
  a.details[0] = 1;
  a.details[2] = 9;
  const Bytes good = soc_errors({a, Record{}}, true);
  CHECK(good.size() == 266);
  UcRasSocErrors errors;
  CHECK(uc_ras_parse_soc_errors(ConstByteView(good.data(), good.size()), &errors) && errors.count == 2 && errors.more_pending &&
        errors.records[0].error_class.component == UcRasComponent::SocInternal && errors.records[0].details[2] == 9 &&
        errors.records[1].timestamp == 0x1001);
  for (size_t n = 0; n < good.size(); ++n) CHECK(!uc_ras_parse_soc_errors(ConstByteView(good.data(), n), &errors));
  Bytes longer = good;
  longer.push_back(0);
  CHECK(!uc_ras_parse_soc_errors(ConstByteView(longer.data(), longer.size()), &errors));
  Bytes four = good;
  four[0] = 4;
  CHECK(!uc_ras_parse_soc_errors(ConstByteView(four.data(), four.size()), &errors));
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    Bytes f = good;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const bool ok = uc_ras_parse_soc_errors(ConstByteView(f.data(), f.size()), &errors);
    const size_t byte = bit / 8;
    // The count and the classes of the two returned records are checked; a flip there that leaves them valid is accepted.
    if (byte == 0) CHECK(!ok || f[0] <= 3);
    if (ok && byte >= 6 && byte < 8) CHECK(errors.records[0].error_class.severity != UcRasSeverity::NotSupported);
  }
  // Events.
  Bytes event;
  svc_put32(event, 3);
  svc_put32(event, 1);
  svc_put64(event, 0x77);
  svc_put32(event, 1);
  svc_put32(event, 2);
  put_class(event, 1, 1);
  put_class(event, 2, 6);
  event.resize(256, 0);
  UcSysctrlEvent e;
  CHECK(uc_sysctrl_parse_event(ConstByteView(event.data(), event.size()), &e) && e.still_pending == 3 && e.type == 1 && e.timestamp == 0x77 &&
        e.extended && e.counters == 2 && e.classes[1].component == UcRasComponent::SocInternal);
  for (size_t n = 0; n < event.size(); ++n) CHECK(!uc_sysctrl_parse_event(ConstByteView(event.data(), n), &e));
  for (uint32_t bad : {0u, 17u}) {
    Bytes b = event;
    b[20] = static_cast<uint8_t>(bad);
    CHECK(!uc_sysctrl_parse_event(ConstByteView(b.data(), b.size()), &e));
  }
  Bytes bad_class = event;
  bad_class[24] = 0;   // first class severity
  CHECK(!uc_sysctrl_parse_event(ConstByteView(bad_class.data(), bad_class.size()), &e));
  Bytes other = event;
  other[4] = 2;   // another event type: no counters read
  CHECK(uc_sysctrl_parse_event(ConstByteView(other.data(), other.size()), &e) && e.counters == 0);
  for (size_t bit = 0; bit < event.size() * 8; ++bit) {
    Bytes f = event;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    (void)uc_sysctrl_parse_event(ConstByteView(f.data(), f.size()), &e);
  }
}

void test_events_and_policy() {
  {
    Rig r;
    CHECK(r.sc.map() == UcSysctrlStatus::Ok);
    uint32_t pending = 3;
    r.model.handler = [&](uint8_t group, uint8_t command, const Bytes& q) {
      Bytes out;
      if (group != 0x01 || command != 0x07) return out;
      if (svc_get32(q.data()) != 5 || svc_get32(q.data() + 4) != 2 || svc_get32(q.data() + 8) != 0 || svc_get32(q.data() + 12) != 0) return out;
      svc_put32(out, pending);
      svc_put32(out, 2);
      pending = pending ? pending - 1 : 0;
      out.resize(256, 0);
      return out;
    };
    UcSysctrlEvent events[8];
    uint32_t handled = 0;
    CHECK(r.sc.drain_events(5, 2, ArrayView<UcSysctrlEvent>(events), &handled) == UcSysctrlStatus::Ok && handled == 4);
    CHECK(events[0].still_pending == 3 && events[3].still_pending == 0);
    pending = 1000;
    CHECK(r.sc.drain_events(5, 2, ArrayView<UcSysctrlEvent>(events), &handled) == UcSysctrlStatus::Ok && handled == 16);
    r.model.handler = [](uint8_t, uint8_t, const Bytes&) { return Bytes(10, 0); };
    CHECK(r.sc.drain_events(5, 2, ArrayView<UcSysctrlEvent>(events), &handled) == UcSysctrlStatus::BadLength && handled == 0);
  }
  // The action of one record.
  auto action = [](uint8_t component, uint32_t d0, uint32_t d2) {
    UcRasRecord record;
    record.error_class.component = static_cast<UcRasComponent>(component);
    record.details[0] = d0;
    record.details[2] = d2;
    return uc_ras_record_action(record);
  };
  CHECK(action(2, 2u << 25, 0) == UcRasAction::Reset && action(2, 1u << 25, 0) == UcRasAction::None && action(2, 3u << 25, 0) == UcRasAction::None);
  CHECK(action(6, 1, 5) == UcRasAction::Survivability && action(6, 1, 0) == UcRasAction::Reset && action(6, 2, 2) == UcRasAction::Wedge &&
        action(6, 2, 1) == UcRasAction::Reset && action(6, 0, 0) == UcRasAction::Reset);
  CHECK(action(1, 1u << 2, 0) == UcRasAction::None && action(1, 1u << 5, 0) == UcRasAction::None && action(1, 1u << 1, 0) == UcRasAction::Reset &&
        action(1, (1u << 1) | (1u << 2), 0) == UcRasAction::Reset && action(1, 0, 0) == UcRasAction::Reset);
  CHECK(action(4, 0, 0) == UcRasAction::Reset && action(5, 0, 0) == UcRasAction::Reset);
  // The policy over rounds of "get SoC error".
  struct Case {
    std::vector<std::vector<Record>> rounds;
    bool always_more;
    UcRasAction want;
  };
  Record poison;
  poison.component = 1;
  poison.details[0] = 1u << 2;
  Record compute_local;
  compute_local.details[0] = 1u << 25;
  Record csc;
  csc.component = 6;
  csc.details[0] = 1;
  csc.details[2] = 7;
  Record ieh;
  ieh.component = 6;
  ieh.details[0] = 2;
  ieh.details[2] = 2;
  Record dbe;
  dbe.component = 1;
  dbe.details[0] = 1u << 1;
  const Case cases[] = {
      {{{}}, false, UcRasAction::None},
      {{{poison, compute_local}}, false, UcRasAction::None},
      {{{poison}, {dbe}}, false, UcRasAction::Reset},
      {{{ieh}, {poison}}, false, UcRasAction::Wedge},
      {{{dbe, csc, ieh}}, false, UcRasAction::Survivability},
      {{{poison}}, true, UcRasAction::Reset},
  };
  for (const Case& c : cases) {
    Rig r;
    CHECK(r.sc.map() == UcSysctrlStatus::Ok);
    size_t round = 0;
    r.model.handler = [&](uint8_t, uint8_t command, const Bytes&) {
      if (command != 0x01) return Bytes();
      const size_t i = round < c.rounds.size() ? round : c.rounds.size() - 1;
      ++round;
      const bool more = c.always_more || round < c.rounds.size();
      return soc_errors(c.rounds[i], more);
    };
    CHECK(r.sc.process_errors() == c.want);
    CHECK(round == (c.always_more ? 16 : c.rounds.size()));
  }
  // A failed or malformed reply asks for a reset, but never weakens a stronger action found before.
  {
    Rig r;
    CHECK(r.sc.map() == UcSysctrlStatus::Ok);
    r.model.respond = false;
    CHECK(r.sc.process_errors() == UcRasAction::Reset);
  }
  {
    Rig r;
    CHECK(r.sc.map() == UcSysctrlStatus::Ok);
    size_t round = 0;
    r.model.handler = [&](uint8_t, uint8_t, const Bytes&) {
      ++round;
      return round == 1 ? soc_errors({csc}, true) : Bytes(12, 0);
    };
    CHECK(r.sc.process_errors() == UcRasAction::Survivability);
  }
}

void test_heci_bits() {
  RegisterModel regs("bar0", 0x400000);
  UcPlatform dg2;
  dg2.platform = UcPlatformId::Dg2;
  dg2.discrete = true;
  bool writable = false;
  regs.poke(0x374000 + 0xC48, 0);
  CHECK(uc_heci_nvm_writable(regs, dg2, &writable) && writable);
  regs.poke(0x374000 + 0xC48, 1u << 3);
  CHECK(uc_heci_nvm_writable(regs, dg2, &writable) && !writable);
  UcPlatform dg1 = dg2;
  dg1.platform = UcPlatformId::Dg1;
  regs.poke(0x259000 + 0xC48, 0);
  CHECK(uc_heci_nvm_writable(regs, dg1, &writable) && writable);
  UcPlatform pvc = dg2;
  pvc.platform = UcPlatformId::Pvc;
  regs.poke(0x285000 + 0xC48, 0x8);
  CHECK(uc_heci_nvm_writable(regs, pvc, &writable) && !writable);
  UcPlatform mtl;
  mtl.platform = UcPlatformId::MeteorLake;
  writable = true;
  CHECK(!uc_heci_nvm_writable(regs, mtl, &writable) && writable);
  UcPlatform cri = dg2;
  cri.platform = UcPlatformId::CrescentIsland;
  CHECK(!uc_heci_nvm_writable(regs, cri, &writable));
  const uint32_t heci1 = 0x116000;
  regs.poke(heci1 + 0xC48, 1u << 7);
  regs.poke(heci1 + 0xC40, 1u << 31);
  regs.poke(heci1 + 0xC68, 3);
  CHECK(uc_heci_power_gating_blocked(regs, heci1) && uc_heci_d0i3_supported(regs, heci1) && uc_heci_boot_type(regs, heci1) == 3 && uc_heci_pxp_mode(regs, heci1));
  regs.poke(heci1 + 0xC48, 0);
  regs.poke(heci1 + 0xC40, 0x7FFFFFFF);
  regs.poke(heci1 + 0xC68, 0xFFFFFFFE);
  CHECK(!uc_heci_power_gating_blocked(regs, heci1) && !uc_heci_d0i3_supported(regs, heci1) && uc_heci_boot_type(regs, heci1) == 2 && !uc_heci_pxp_mode(regs, heci1));
}

void test_threads() {
  Rig r;
  CHECK(r.sc.map() == UcSysctrlStatus::Ok);
  r.model.handler = [](uint8_t, uint8_t, const Bytes& q) {
    Bytes out;
    svc_put32(out, q[0]);
    return out;
  };
  std::vector<std::thread> threads;
  int errors[4] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 25; ++i) {
        uint32_t flags = 0;
        const uint8_t app = static_cast<uint8_t>(t * 30 + i);
        if (r.sc.application_status(app, &flags) != UcSysctrlStatus::Ok || flags != app) ++errors[t];
      }
    });
  }
  for (std::thread& t : threads) t.join();
  for (int e : errors) CHECK(e == 0);
  CHECK(r.model.requests.size() == 100 && r.model.violations.empty());
}

}  // namespace

int main() {
  test_access();
  test_exchange();
  test_exchange_failures();
  test_ras_commands();
  test_parsers();
  test_events_and_policy();
  test_heci_bits();
  test_threads();
  if (g_failed) {
    printf("IntelUcSysctrlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcSysctrlTest: all passed\n");
  return 0;
}
