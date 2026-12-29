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

// IntelXe2Ras (docs/Hardware/Intel/Xe2Xe3.md 14.5.5, 14.5.6): the node and error tables, the id translation both ways, the backend
// choice per platform, the device name, the netlink request parser (every truncated prefix and every bit flip) and the attribute
// encoders (exact bytes, every short buffer), the Driver backend over IntelXe2HwError's counters, the Controller backend against the
// system-controller mailbox model (translated requests, every status, wrong reply lengths, a silent controller), execute(), the
// threshold-crossed events, gpu_health, the recovery policy with its survivability and cold-reset effects, the upstream-port AER set-up,
// the PCIe error handlers, page offlining, and several threads using one device at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcServices.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ras.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_xe2;
using hardware::intel_uc::UcPlatform;
using hardware::intel_uc::UcPlatformId;
using hardware::intel_uc::UcRasComponent;
using hardware::intel_uc::UcRasHealth;
using hardware::intel_uc::UcRasSeverity;
using hardware::intel_uc::UcSysctrl;
using hardware::intel_uc::UcSysctrlEvent;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

UcPlatform cri_platform() {
  UcPlatform p;
  p.platform = UcPlatformId::CrescentIsland;
  p.graphics_ip = 3511;
  p.media_ip = 3500;
  p.discrete = true;
  return p;
}

void put_class(Bytes& b, uint8_t severity, uint8_t component) {
  b.push_back(severity);
  b.push_back(component);
  b.push_back(0);
  svc_put32(b, 0);
  svc_put32(b, 0);
  b.push_back(0);
}

// The controller behind the mailbox model: counters and thresholds per (severity, component), a health word, pending events, SoC
// error rounds, and overrides for the status field and the reply length.
struct Controller {
  std::map<uint32_t, uint32_t> counters, thresholds;
  uint8_t health = 0;
  uint32_t status = 0;          // the status field of the replies that carry one
  int length_delta = 0;         // added to every reply's length
  std::vector<Bytes> events;    // "get pending event" replies, in order
  std::vector<Bytes> soc_rounds;
  std::atomic<uint32_t> calls{0};

  static uint32_t key(uint8_t s, uint8_t c) { return uint32_t{s} << 8 | c; }

  Bytes answer(uint8_t group, uint8_t command, const Bytes& data) {
    calls.fetch_add(1);
    Bytes out;
    if (group != 0x01) return out;
    const uint8_t s = data.size() > 0 ? data[0] : 0, c = data.size() > 1 ? data[1] : 0;
    switch (command) {
      case 0x03:
        put_class(out, s, c);
        svc_put32(out, counters[key(s, c)]);
        svc_put64(out, 77);
        svc_put32(out, thresholds[key(s, c)]);
        out.resize(256, 0);
        break;
      case 0x04:
        if (status == 0) counters[key(s, c)] = 0;
        put_class(out, s, c);
        svc_put32(out, 0);
        svc_put64(out, 99);
        svc_put32(out, status);
        out.resize(40, 0);
        break;
      case 0x05:
        put_class(out, s, c);
        svc_put32(out, thresholds[key(s, c)]);
        out.resize(32, 0);
        break;
      case 0x06: {
        const uint32_t t = data[12] | data[13] << 8 | data[14] << 16 | uint32_t{data[15]} << 24;
        if (status == 0) thresholds[key(s, c)] = t;
        put_class(out, s, c);
        svc_put32(out, 0);
        svc_put32(out, t);
        svc_put32(out, status);
        out.resize(32, 0);
        break;
      }
      case 0x07:
        if (!events.empty()) {
          out = events.front();
          events.erase(events.begin());
        } else {
          out.assign(256, 0);
        }
        break;
      case 0x0B: out = {health, 0, 0, 0}; break;
      case 0x0C:
        if (status == 0) health = data[0];
        svc_put32(out, status);
        out.push_back(health);
        out.resize(16, 0);
        break;
      case 0x01:
        if (!soc_rounds.empty()) {
          out = soc_rounds.front();
          soc_rounds.erase(soc_rounds.begin());
        } else {
          out.assign(266, 0);
        }
        break;
      default: break;
    }
    if (length_delta < 0 && !out.empty()) out.resize(out.size() - static_cast<size_t>(-length_delta));
    if (length_delta > 0) out.resize(out.size() + static_cast<size_t>(length_delta), 0);
    return out;
  }
};

// A "threshold crossed" event naming the classes.
Bytes threshold_event(const std::vector<std::pair<uint8_t, uint8_t>>& classes, uint32_t still_pending = 0) {
  Bytes b;
  svc_put32(b, still_pending);
  svc_put32(b, 1);
  svc_put64(b, 5);
  svc_put32(b, 0);
  svc_put32(b, static_cast<uint32_t>(classes.size()));
  for (const auto& [s, c] : classes) put_class(b, s, c);
  b.resize(256, 0);
  return b;
}

struct Record {
  uint8_t severity = 2, component = 2;
  uint32_t details[16] = {};
};
Bytes soc_errors(const std::vector<Record>& records, bool more) {
  Bytes b;
  b.push_back(static_cast<uint8_t>(records.size()));
  b.push_back(more ? 1 : 0);
  for (size_t i = 0; i < 3; ++i) {
    const Record r = i < records.size() ? records[i] : Record{0, 0, {}};
    svc_put32(b, 1);
    put_class(b, r.severity, r.component);
    svc_put64(b, 0x1000 + i);
    for (uint32_t d : r.details) svc_put32(b, d);
  }
  return b;
}

struct ControllerRig {
  FakeDriverTime time;
  RegisterModel bar{"bar0", 0x400000};
  FakeSysctrl model{bar};
  Controller ctl;
  UcSysctrl sc{bar, time, cri_platform()};
  IntelXe2Ras ras{Xe2RasBackend::Controller, nullptr, &sc, Xe2PciAddress{0x0001, 0x3A, 0x00, 0}};
  ControllerRig() {
    model.handler = [this](uint8_t g, uint8_t c, const Bytes& d) { return ctl.answer(g, c, d); };
    CHECK(sc.map() == hardware::intel_uc::UcSysctrlStatus::Ok);
  }
};

struct Events final : IXe2RasEventSink {
  std::vector<Xe2RasEvent> got;
  std::string device;
  void error_event(StringView device_name, const Xe2RasEvent& event) override {
    device.assign(device_name.data(), device_name.size());
    got.push_back(event);
  }
};

struct Wedge final : IXe2WedgeSink {
  std::vector<WedgeRecovery> calls;
  void declare_wedged(WedgeRecovery recovery) override { calls.push_back(recovery); }
};

struct NoSink final : IXe2HwErrorSink {
  void csc_firmware_error(uint32_t) override {}
};

void test_tables() {
  CHECK(std::string(ras_node_name(0)) == "correctable-errors" && std::string(ras_node_name(1)) == "uncorrectable-errors");
  CHECK(ras_node_name(2) == nullptr && ras_error_name(0) == nullptr && ras_error_name(6) == nullptr);
  const char* names[] = {"core-compute", "soc-internal", "device-memory", "pcie", "fabric"};
  for (uint32_t i = 0; i < 5; ++i) CHECK(std::string(ras_error_name(i + 1)) == names[i]);
  CHECK(std::string(kDrmRasFamily) == "drm-ras" && std::string(kDrmRasGroup) == "error-report");
  CHECK(static_cast<int>(DrmRasCommand::ListNodes) == 1 && static_cast<int>(DrmRasCommand::SetErrorThreshold) == 6);
  // errno numbers.
  CHECK(ras_errno(Xe2RasError::Ok) == 0 && ras_errno(Xe2RasError::NotPermitted) == 1 && ras_errno(Xe2RasError::NoEntry) == 2 &&
        ras_errno(Xe2RasError::InvalidArgument) == 22 && ras_errno(Xe2RasError::NotSupported) == 95 &&
        ras_errno(Xe2RasError::TimedOut) == 110 && ras_errno(Xe2RasError::IoError) == 5 && ras_errno(Xe2RasError::NoSpace) == 28 &&
        ras_errno(Xe2RasError::Protocol) == 71);
  for (int e = 0; e <= static_cast<int>(Xe2RasError::Protocol); ++e) CHECK(ras_error_text(static_cast<Xe2RasError>(e))[0] != '?');
  // Controller statuses.
  CHECK(ras_controller_status_error(0) == Xe2RasError::Ok && ras_controller_status_error(1) == Xe2RasError::InvalidArgument &&
        ras_controller_status_error(2) == Xe2RasError::NotSupported && ras_controller_status_error(3) == Xe2RasError::TimedOut &&
        ras_controller_status_error(4) == Xe2RasError::IoError && ras_controller_status_error(5) == Xe2RasError::NoSpace &&
        ras_controller_status_error(6) == Xe2RasError::Protocol && ras_controller_status_error(0xFFFFFFFF) == Xe2RasError::Protocol);
  using S = hardware::intel_uc::UcSysctrlStatus;
  CHECK(ras_sysctrl_error(S::BadLength, 0) == Xe2RasError::IoError && ras_sysctrl_error(S::ResponseTimeout, 0) == Xe2RasError::TimedOut &&
        ras_sysctrl_error(S::BusyTimeout, 0) == Xe2RasError::TimedOut && ras_sysctrl_error(S::CommandStatus, 5) == Xe2RasError::NoSpace &&
        ras_sysctrl_error(S::CommandStatus, 0) == Xe2RasError::Protocol && ras_sysctrl_error(S::BadPayload, 0) == Xe2RasError::Protocol &&
        ras_sysctrl_error(S::NotSupported, 0) == Xe2RasError::NotSupported && ras_sysctrl_error(S::Ok, 3) == Xe2RasError::Ok);
  // Translation (14.5.5 table) both ways.
  UcRasSeverity s;
  CHECK(ras_controller_severity(0, &s) && s == UcRasSeverity::Correctable && ras_controller_severity(1, &s) && s == UcRasSeverity::Uncorrectable);
  CHECK(!ras_controller_severity(2, &s));
  const uint8_t controller[] = {2, 6, 1, 4, 5};
  for (uint32_t id = 1; id <= 5; ++id) {
    UcRasComponent c;
    CHECK(ras_controller_component(id, &c) && static_cast<uint8_t>(c) == controller[id - 1]);
    uint32_t back = 0;
    CHECK(ras_error_from_controller(c, &back) && back == id);
  }
  UcRasComponent c;
  CHECK(!ras_controller_component(0, &c) && !ras_controller_component(6, &c));
  uint32_t id = 0;
  CHECK(!ras_error_from_controller(UcRasComponent::Reserved, &id) && !ras_error_from_controller(UcRasComponent::NotSupported, &id));
  CHECK(!ras_error_from_controller(static_cast<UcRasComponent>(7), &id));
  CHECK(ras_node_from_controller(UcRasSeverity::Correctable, &id) && id == 0 && ras_node_from_controller(UcRasSeverity::Uncorrectable, &id) &&
        id == 1 && !ras_node_from_controller(UcRasSeverity::Informational, &id));
  CHECK(ras_local_error_log_level(Xe2Platform::CrescentIsland) == Xe2LogLevel::Debug &&
        ras_local_error_log_level(Xe2Platform::Battlemage) == Xe2LogLevel::Error &&
        ras_local_error_log_level(Xe2Platform::PantherLake) == Xe2LogLevel::Error);
}

Xe2Identity identity(Xe2Platform platform) {
  Xe2Identity id;
  id.platform = platform;
  id.graphics = &graphics_ips()[0];
  id.media = &media_ips()[0];
  return id;
}

void test_backend_choice() {
  CHECK(ras_backend(identity(Xe2Platform::CrescentIsland), HwErrorMode::RoutingFault, false) == Xe2RasBackend::Controller);
  CHECK(ras_backend(identity(Xe2Platform::CrescentIsland), HwErrorMode::RoutingFault, true) == Xe2RasBackend::None);
  CHECK(ras_backend(identity(Xe2Platform::Battlemage), HwErrorMode::ClearOnly, false) == Xe2RasBackend::None);
  CHECK(ras_backend(identity(Xe2Platform::Battlemage), HwErrorMode::Trees, false) == Xe2RasBackend::Driver);
  CHECK(ras_backend(identity(Xe2Platform::Battlemage), HwErrorMode::Trees, true) == Xe2RasBackend::None);
  for (const Xe2Platform p : {Xe2Platform::LunarLake, Xe2Platform::PantherLake, Xe2Platform::WildcatLake, Xe2Platform::NovaLakeS,
                              Xe2Platform::NovaLakeP})
    CHECK(ras_backend(identity(p), HwErrorMode::Ignore, false) == Xe2RasBackend::None);
  CHECK(ras_backend(Xe2Identity{}, HwErrorMode::Trees, false) == Xe2RasBackend::None);
  // A backend without its object is None.
  IntelXe2Ras a(Xe2RasBackend::Driver, nullptr, nullptr, {});
  IntelXe2Ras b(Xe2RasBackend::Controller, nullptr, nullptr, {});
  CHECK(a.backend() == Xe2RasBackend::None && b.backend() == Xe2RasBackend::None && a.node_count() == 0);
  Xe2RasNode n;
  CHECK(a.node(true, 0, &n) == Xe2RasError::NotSupported);
  Xe2RasCounter counter;
  CHECK(a.get_counter(true, 0, 1, &counter) == Xe2RasError::NotSupported);
  CHECK(a.get_counter(false, 0, 1, &counter) == Xe2RasError::NotPermitted);
  char text[16];
  uint32_t length = 0;
  UcRasHealth h;
  CHECK(a.health_read(ArrayView<char>(text), &length) == Xe2RasError::NotSupported && a.health_write(StringView("ok"), &h) == Xe2RasError::NotSupported);
  Events sink;
  uint32_t sent = 7;
  CHECK(a.controller_interrupt(0, 0, sink, &sent) == Xe2RasError::NotSupported && sent == 0);
}

void test_device_name() {
  IntelXe2Ras r(Xe2RasBackend::None, nullptr, nullptr, Xe2PciAddress{0xABCD, 0x3A, 0x1F, 7});
  CHECK(std::string(r.device_name().data(), r.device_name().size()) == "abcd:3a:1f.7");
  IntelXe2Ras z(Xe2RasBackend::None, nullptr, nullptr, Xe2PciAddress{});
  CHECK(std::string(z.device_name().data(), z.device_name().size()) == "0000:00:00.0");
}

Bytes attr_u32(uint16_t type, uint32_t v) {
  Bytes b;
  b.push_back(8);
  b.push_back(0);
  b.push_back(static_cast<uint8_t>(type));
  b.push_back(static_cast<uint8_t>(type >> 8));
  svc_put32(b, v);
  return b;
}
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}

void test_parser() {
  DrmRasRequest r;
  CHECK(drm_ras_parse_request(ConstByteView(), &r) && !r.has_node_id && !r.has_error_id && !r.has_threshold);
  const Bytes valid = cat({attr_u32(1, 1), attr_u32(2, 4), attr_u32(5, 1000)});
  CHECK(drm_ras_parse_request(ConstByteView(valid.data(), valid.size()), &r));
  CHECK(r.has_node_id && r.node_id == 1 && r.has_error_id && r.error_id == 4 && r.has_threshold && r.threshold == 1000);
  // The flag bits of the type are ignored; a repeated attribute: the last wins.
  const Bytes flagged = cat({attr_u32(0x8001, 0), attr_u32(0x4002, 3), attr_u32(2, 2)});
  CHECK(drm_ras_parse_request(ConstByteView(flagged.data(), flagged.size()), &r) && r.node_id == 0 && r.error_id == 2);
  // Unknown types, wrong payload sizes, short headers, leftovers.
  for (const uint16_t t : {0, 3, 4, 6, 0x3FFF}) {
    const Bytes b = attr_u32(t, 1);
    CHECK(!drm_ras_parse_request(ConstByteView(b.data(), b.size()), &r));
  }
  {
    Bytes b = {6, 0, 1, 0, 1, 0, 0, 0};   // a 2-byte node id
    CHECK(!drm_ras_parse_request(ConstByteView(b.data(), b.size()), &r));
    b = {3, 0, 1, 0};
    CHECK(!drm_ras_parse_request(ConstByteView(b.data(), b.size()), &r));
    b = {12, 0, 1, 0, 1, 0, 0, 0};   // runs past the end
    CHECK(!drm_ras_parse_request(ConstByteView(b.data(), b.size()), &r));
    b = cat({attr_u32(1, 1), Bytes{0, 0}});
    CHECK(!drm_ras_parse_request(ConstByteView(b.data(), b.size()), &r));
  }
  // Every truncated prefix: only the record boundaries parse.
  for (size_t n = 0; n < valid.size(); ++n) {
    DrmRasRequest t;
    const bool ok = drm_ras_parse_request(ConstByteView(valid.data(), n), &t);
    CHECK(ok == (n % 8 == 0));
    if (ok) CHECK(t.has_node_id == (n >= 8) && t.has_error_id == (n >= 16));
  }
  // Every single-bit flip: never out of bounds; a flip in a length or a type is rejected unless the type stays known.
  for (size_t bit = 0; bit < valid.size() * 8; ++bit) {
    Bytes b = valid;
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    DrmRasRequest t;
    const bool ok = drm_ras_parse_request(ConstByteView(b.data(), b.size()), &t);
    const size_t in_record = (bit / 8) % 8;
    if (in_record < 2) CHECK(!ok);   // the length is no longer 8
    if (in_record >= 4) CHECK(ok);   // the value changed only
    if (in_record == 2 || in_record == 3) {
      const uint16_t type = static_cast<uint16_t>((b[(bit / 8) / 8 * 8 + 2] | b[(bit / 8) / 8 * 8 + 3] << 8) & 0x3FFF);
      CHECK(ok == (type == 1 || type == 2 || type == 5));
    }
  }
}

void test_encoders() {
  uint8_t buffer[128];
  ByteWriter w{ByteView(buffer)};
  Xe2RasNode node;
  node.node_id = 1;
  node.node_name = ras_node_name(1);
  CHECK(drm_ras_put_node(w, StringView("0000:03:00.0"), node));
  // node-id (8), device-name "0000:03:00.0\0" (4 + 13 -> 20), node-name "uncorrectable-errors\0" (4 + 21 -> 28), node-type (8).
  CHECK(w.position() == 8 + 20 + 28 + 8);
  CHECK(buffer[0] == 8 && buffer[2] == 1 && buffer[4] == 1);
  CHECK(buffer[8] == 17 && buffer[10] == 2 && std::memcmp(buffer + 12, "0000:03:00.0", 13) == 0 && buffer[25] == 0 && buffer[27] == 0);
  CHECK(buffer[28] == 25 && buffer[30] == 3 && std::memcmp(buffer + 32, "uncorrectable-errors", 21) == 0);
  CHECK(buffer[56] == 8 && buffer[58] == 4 && buffer[60] == 1);
  // Every short buffer fails and leaves the writer failed.
  for (size_t n = 0; n < 64; ++n) {
    uint8_t small[64];
    ByteWriter s{ByteView(small, n)};
    CHECK(!drm_ras_put_node(s, StringView("0000:03:00.0"), node) && !s.ok());
  }
  Xe2RasCounter c;
  c.node_id = 0;
  c.error_id = 3;
  c.error_name = ras_error_name(3);
  c.value = 0x01020304;
  ByteWriter w2{ByteView(buffer)};
  CHECK(drm_ras_put_counter(w2, c) && w2.position() == 8 + 8 + 20 + 8);
  CHECK(buffer[12] == 3 && buffer[16] == 18 && buffer[18] == 3 && std::memcmp(buffer + 20, "device-memory", 14) == 0);
  CHECK(buffer[38] == 4 && buffer[40] == 4 && buffer[43] == 1);
  ByteWriter w3{ByteView(buffer)};
  CHECK(drm_ras_put_threshold(w3, c, 9) && w3.position() == 44 && buffer[38] == 5 && buffer[40] == 9);
  Xe2RasEvent e;
  e.node_id = 0;
  e.error_id = 1;
  e.node_name = ras_node_name(0);
  e.error_name = ras_error_name(1);
  e.value = 5;
  ByteWriter w4{ByteView(buffer)};
  CHECK(drm_ras_put_event(w4, StringView("0000:03:00.0"), e));
  // device-name 20, node-id 8, node-name "correctable-errors\0" (4 + 19 -> 24), error-id 8, error-name "core-compute\0" (4 + 13 -> 20), value 8.
  CHECK(w4.position() == 20 + 8 + 24 + 8 + 20 + 8 && buffer[2] == 1 && buffer[22] == 2 && buffer[30] == 3 && buffer[54] == 4 &&
        buffer[62] == 5 && buffer[82] == 6 && buffer[84] == 5);
  // Missing names are refused.
  Xe2RasCounter nameless;
  ByteWriter w5{ByteView(buffer)};
  CHECK(!drm_ras_put_counter(w5, nameless) && !drm_ras_put_threshold(w5, nameless, 0));
  Xe2RasEvent anonymous;
  CHECK(!drm_ras_put_event(w5, StringView("x"), anonymous) && !drm_ras_put_node(w5, StringView("x"), Xe2RasNode{}));
}

void test_driver_backend() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  NoSink sink;
  IntelXe2HwError errors(mmio, HwErrorMode::Trees, sink);
  IntelXe2Ras ras(Xe2RasBackend::Driver, &errors, nullptr, Xe2PciAddress{0, 3, 0, 0});
  CHECK(ras.backend() == Xe2RasBackend::Driver && ras.node_count() == 2);
  // Three non-fatal GT errors: uncorrectable core compute 3. One correctable GT vector with two bits: correctable core compute 2.
  for (int i = 0; i < 3; ++i) {
    dev.regs.poke(dev_err_stat(HwSeverity::NonFatal), kDevErrGt);
    errors.handle(1u << 1);
  }
  dev.regs.poke(dev_err_stat(HwSeverity::Correctable), kDevErrGt);
  dev.regs.poke(gt_vector(HwSeverity::Correctable, 2), 0x3);
  errors.handle(1u << 0);
  Xe2RasNode n;
  CHECK(ras.node(true, 0, &n) == Xe2RasError::Ok && n.node_id == 0 && std::string(n.node_name) == "correctable-errors" && n.node_type == 1);
  CHECK(ras.node(true, 1, &n) == Xe2RasError::Ok && std::string(n.node_name) == "uncorrectable-errors");
  CHECK(ras.node(true, 2, &n) == Xe2RasError::NoEntry && ras.node(false, 0, &n) == Xe2RasError::NotPermitted);
  Xe2RasCounter c;
  CHECK(ras.get_counter(true, 1, 1, &c) == Xe2RasError::Ok && c.value == 3 && c.node_id == 1 && c.error_id == 1 &&
        std::string(c.error_name) == "core-compute");
  CHECK(ras.get_counter(true, 0, 1, &c) == Xe2RasError::Ok && c.value == 2);
  CHECK(ras.get_counter(true, 0, 4, &c) == Xe2RasError::Ok && c.value == 0);
  CHECK(ras.get_counter(true, 2, 1, &c) == Xe2RasError::NoEntry && ras.get_counter(true, 0, 0, &c) == Xe2RasError::InvalidArgument &&
        ras.get_counter(true, 0, 6, &c) == Xe2RasError::InvalidArgument && ras.get_counter(false, 0, 1, &c) == Xe2RasError::NotPermitted);
  Xe2RasCounter all[5];
  uint32_t count = 0;
  CHECK(ras.dump_counters(true, 1, ArrayView<Xe2RasCounter>(all), &count) == Xe2RasError::Ok && count == 5);
  CHECK(all[0].value == 3 && all[1].value == 0 && all[4].error_id == 5);
  CHECK(ras.dump_counters(true, 1, ArrayView<Xe2RasCounter>(all, 4), &count) == Xe2RasError::NoSpace && count == 0);
  CHECK(ras.dump_counters(true, 3, ArrayView<Xe2RasCounter>(all), &count) == Xe2RasError::NoEntry);
  // Clearing sets the driver's counter to 0; the uncounted ids clear trivially.
  CHECK(ras.clear_counter(true, 1, 1) == Xe2RasError::Ok && errors.counter(RasNode::Uncorrectable, RasComponent::CoreCompute) == 0);
  CHECK(errors.counter(RasNode::Correctable, RasComponent::CoreCompute) == 2);
  CHECK(ras.clear_counter(true, 0, 5) == Xe2RasError::Ok && ras.clear_counter(false, 0, 1) == Xe2RasError::NotPermitted);
  // No thresholds in the driver.
  uint32_t t = 0;
  CHECK(ras.get_threshold(true, 0, 1, &t) == Xe2RasError::NotSupported && ras.set_threshold(true, 0, 1, 5, &t) == Xe2RasError::NotSupported);
  // No events, no health.
  Events events;
  UcSysctrlEvent ev;
  ev.type = 1;
  ev.counters = 1;
  CHECK(ras.threshold_crossed(ev, events) == 0 && events.got.empty());
}

void test_controller_counters() {
  ControllerRig r;
  r.ctl.counters[Controller::key(1, 2)] = 11;   // correctable core compute
  r.ctl.counters[Controller::key(2, 6)] = 22;   // uncorrectable SoC internal
  r.ctl.counters[Controller::key(2, 5)] = 33;   // uncorrectable fabric
  Xe2RasCounter c;
  CHECK(r.ras.get_counter(true, 0, 1, &c) == Xe2RasError::Ok && c.value == 11);
  CHECK(r.model.requests.back().group == 0x01 && r.model.requests.back().command == 0x03 && r.model.requests.back().data.size() >= 16);
  CHECK(r.model.requests.back().data[0] == 1 && r.model.requests.back().data[1] == 2);
  CHECK(r.ras.get_counter(true, 1, 2, &c) == Xe2RasError::Ok && c.value == 22 && r.model.requests.back().data[1] == 6);
  CHECK(r.ras.get_counter(true, 1, 5, &c) == Xe2RasError::Ok && c.value == 33);
  CHECK(r.ras.get_counter(true, 1, 3, &c) == Xe2RasError::Ok && r.model.requests.back().data[1] == 1);
  CHECK(r.ras.get_counter(true, 1, 4, &c) == Xe2RasError::Ok && r.model.requests.back().data[1] == 4);
  Xe2RasCounter all[5];
  uint32_t count = 0;
  CHECK(r.ras.dump_counters(true, 1, ArrayView<Xe2RasCounter>(all), &count) == Xe2RasError::Ok && count == 5 && all[1].value == 22 &&
        all[4].value == 33);
  // Clear: command 4 with the status field.
  CHECK(r.ras.clear_counter(true, 1, 2) == Xe2RasError::Ok && r.ctl.counters[Controller::key(2, 6)] == 0);
  CHECK(r.model.requests.back().command == 0x04 && r.model.requests.back().data[0] == 2 && r.model.requests.back().data[1] == 6);
  const Xe2RasError expected[] = {Xe2RasError::Ok, Xe2RasError::InvalidArgument, Xe2RasError::NotSupported, Xe2RasError::TimedOut,
                                  Xe2RasError::IoError, Xe2RasError::NoSpace, Xe2RasError::Protocol, Xe2RasError::Protocol};
  for (uint32_t s = 1; s < 8; ++s) {
    r.ctl.status = s;
    CHECK(r.ras.clear_counter(true, 1, 5) == expected[s]);
    uint32_t applied = 0;
    CHECK(r.ras.set_threshold(true, 0, 1, 50, &applied) == expected[s]);
    UcRasHealth h;
    CHECK(r.ras.health_write(StringView("warning"), &h) == expected[s]);
  }
  r.ctl.status = 0;
  CHECK(r.ctl.counters[Controller::key(2, 5)] == 33);   // not cleared by a failed command
  // Thresholds: correctable node only.
  uint32_t t = 0, applied = 0;
  CHECK(r.ras.set_threshold(true, 0, 2, 40, &applied) == Xe2RasError::Ok && applied == 40 && r.ctl.thresholds[Controller::key(1, 6)] == 40);
  CHECK(r.model.requests.back().command == 0x06 && r.model.requests.back().data.size() >= 20 &&
        r.model.requests.back().data[12] == 40);
  CHECK(r.ras.get_threshold(true, 0, 2, &t) == Xe2RasError::Ok && t == 40 && r.model.requests.back().command == 0x05);
  const size_t before = r.model.requests.size();
  CHECK(r.ras.get_threshold(true, 1, 2, &t) == Xe2RasError::NotSupported && r.ras.set_threshold(true, 1, 2, 1, &applied) == Xe2RasError::NotSupported);
  CHECK(r.ras.get_threshold(true, 0, 0, &t) == Xe2RasError::InvalidArgument && r.ras.get_threshold(false, 0, 1, &t) == Xe2RasError::NotPermitted);
  CHECK(r.ras.get_counter(true, 2, 1, &c) == Xe2RasError::NoEntry);
  CHECK(r.model.requests.size() == before);   // none of these reached the controller
  // Short replies (a frame less): I/O errors. A longer reply is cut to the command's length by the mailbox layer, and the 4-byte health
  // reply always fills its one frame.
  for (const int delta : {-16, -32}) {
    r.ctl.length_delta = delta;
    CHECK(r.ras.get_counter(true, 0, 1, &c) == Xe2RasError::IoError);
    CHECK(r.ras.clear_counter(true, 0, 1) == Xe2RasError::IoError);
    CHECK(r.ras.get_threshold(true, 0, 1, &t) == Xe2RasError::IoError);
    CHECK(r.ras.set_threshold(true, 0, 1, 3, &applied) == Xe2RasError::IoError);
  }
  r.ctl.length_delta = 0;
  // A silent controller: timed out.
  r.model.respond = false;
  CHECK(r.ras.get_counter(true, 0, 1, &c) == Xe2RasError::TimedOut);
  r.model.respond = true;
  // A malformed reply (class out of range): protocol error.
  r.model.handler = [](uint8_t, uint8_t, const Bytes&) {
    Bytes b;
    put_class(b, 9, 2);
    b.resize(256, 0);
    return b;
  };
  CHECK(r.ras.get_counter(true, 0, 1, &c) == Xe2RasError::Protocol);
  // Unmapped: I/O error.
  r.sc.unmap();
  CHECK(r.ras.get_counter(true, 0, 1, &c) == Xe2RasError::IoError);
  CHECK(r.model.violations.empty());
}

void test_execute() {
  ControllerRig r;
  r.ctl.counters[Controller::key(2, 2)] = 7;
  uint8_t out[128];
  {
    const Bytes req = cat({attr_u32(1, 1), attr_u32(2, 1)});
    ByteWriter w{ByteView(out)};
    CHECK(r.ras.execute(DrmRasCommand::GetErrorCounter, true, ConstByteView(req.data(), req.size()), w) == Xe2RasError::Ok);
    CHECK(w.position() == 8 + 8 + 20 + 8 && out[4] == 1 && out[12] == 1 && out[18] == 3 && out[38] == 4 && out[40] == 7);
    ByteWriter small{ByteView(out, 20)};
    CHECK(r.ras.execute(DrmRasCommand::GetErrorCounter, true, ConstByteView(req.data(), req.size()), small) == Xe2RasError::NoSpace);
    ByteWriter w2{ByteView(out)};
    CHECK(r.ras.execute(DrmRasCommand::GetErrorCounter, false, ConstByteView(req.data(), req.size()), w2) == Xe2RasError::NotPermitted);
    CHECK(r.ras.execute(DrmRasCommand::ClearErrorCounter, true, ConstByteView(req.data(), req.size()), w2) == Xe2RasError::Ok &&
          w2.position() == 0 && r.ctl.counters[Controller::key(2, 2)] == 0);
  }
  {
    const Bytes only_node = attr_u32(1, 0);
    ByteWriter w{ByteView(out)};
    CHECK(r.ras.execute(DrmRasCommand::GetErrorCounter, true, ConstByteView(only_node.data(), only_node.size()), w) == Xe2RasError::InvalidArgument);
    CHECK(r.ras.execute(DrmRasCommand::ClearErrorCounter, true, ConstByteView(only_node.data(), only_node.size()), w) == Xe2RasError::InvalidArgument);
    const Bytes bad = {1, 0, 0, 0};
    CHECK(r.ras.execute(DrmRasCommand::GetErrorCounter, true, ConstByteView(bad.data(), bad.size()), w) == Xe2RasError::InvalidArgument);
    CHECK(r.ras.execute(DrmRasCommand::ListNodes, true, ConstByteView(), w) == Xe2RasError::NotSupported);
    CHECK(r.ras.execute(DrmRasCommand::ErrorEvent, true, ConstByteView(), w) == Xe2RasError::NotSupported);
  }
  {
    const Bytes set = cat({attr_u32(1, 0), attr_u32(2, 3), attr_u32(5, 12)});
    ByteWriter w{ByteView(out)};
    CHECK(r.ras.execute(DrmRasCommand::SetErrorThreshold, true, ConstByteView(set.data(), set.size()), w) == Xe2RasError::Ok);
    CHECK(r.ctl.thresholds[Controller::key(1, 1)] == 12 && out[38] == 5 && out[40] == 12);
    const Bytes no_threshold = cat({attr_u32(1, 0), attr_u32(2, 3)});
    ByteWriter w2{ByteView(out)};
    CHECK(r.ras.execute(DrmRasCommand::SetErrorThreshold, true, ConstByteView(no_threshold.data(), no_threshold.size()), w2) ==
          Xe2RasError::InvalidArgument);
    CHECK(r.ras.execute(DrmRasCommand::GetErrorThreshold, true, ConstByteView(no_threshold.data(), no_threshold.size()), w2) == Xe2RasError::Ok);
    CHECK(out[40] == 12);
    const Bytes uncorrectable = cat({attr_u32(1, 1), attr_u32(2, 3)});
    ByteWriter w3{ByteView(out)};
    CHECK(r.ras.execute(DrmRasCommand::GetErrorThreshold, true, ConstByteView(uncorrectable.data(), uncorrectable.size()), w3) ==
          Xe2RasError::NotSupported);
  }
}

void test_events() {
  ControllerRig r;
  r.ctl.counters[Controller::key(1, 2)] = 100;
  r.ctl.counters[Controller::key(2, 6)] = 200;
  Events sink;
  // Correctable core compute, then uncorrectable core compute (same component: skipped), SoC internal, informational device memory,
  // reserved component, PCIe.
  UcSysctrlEvent ev;
  ev.type = 1;
  ev.counters = 6;
  ev.classes[0].severity = UcRasSeverity::Correctable;
  ev.classes[0].component = UcRasComponent::CoreCompute;
  ev.classes[1].severity = UcRasSeverity::Uncorrectable;
  ev.classes[1].component = UcRasComponent::CoreCompute;
  ev.classes[2].severity = UcRasSeverity::Uncorrectable;
  ev.classes[2].component = UcRasComponent::SocInternal;
  ev.classes[3].severity = UcRasSeverity::Informational;
  ev.classes[3].component = UcRasComponent::DeviceMemory;
  ev.classes[4].severity = UcRasSeverity::Correctable;
  ev.classes[4].component = UcRasComponent::Reserved;
  ev.classes[5].severity = UcRasSeverity::NotSupported;
  ev.classes[5].component = UcRasComponent::Pcie;
  CHECK(r.ras.threshold_crossed(ev, sink) == 2);
  CHECK(sink.got.size() == 2 && sink.device == "0001:3a:00.0");
  CHECK(sink.got[0].node_id == 0 && sink.got[0].error_id == 1 && sink.got[0].value == 100 && std::string(sink.got[0].node_name) == "correctable-errors");
  CHECK(sink.got[1].node_id == 1 && sink.got[1].error_id == 2 && sink.got[1].value == 200 && std::string(sink.got[1].error_name) == "soc-internal");
  CHECK(r.ras.dropped_event_classes() == 3);
  // Another event type sends nothing; a counter that cannot be read is skipped.
  ev.type = 2;
  CHECK(r.ras.threshold_crossed(ev, sink) == 0);
  ev.type = 1;
  ev.counters = 1;
  r.ctl.length_delta = -16;
  CHECK(r.ras.threshold_crossed(ev, sink) == 0 && r.ras.failed_event_reads() == 1);
  r.ctl.length_delta = 0;
  // The interrupt: two events (the first says one more is pending), then the loop stops.
  sink.got.clear();
  r.ctl.events = {threshold_event({{1, 2}}, 1), threshold_event({{2, 6}, {2, 5}}, 0), threshold_event({{1, 4}}, 0)};
  uint32_t sent = 0;
  CHECK(r.ras.controller_interrupt(3, 0, sink, &sent) == Xe2RasError::Ok && sent == 3 && sink.got.size() == 3);
  CHECK(sink.got[2].error_id == 5 && r.ctl.events.size() == 1);
  // A malformed event: the error, after the events read before it.
  sink.got.clear();
  Bytes bad = threshold_event({{1, 2}}, 1);
  bad[20] = 0;   // zero counters
  r.ctl.events = {threshold_event({{1, 2}}, 1), bad};
  CHECK(r.ras.controller_interrupt(3, 0, sink, &sent) == Xe2RasError::Protocol && sent == 1);
}

void test_health() {
  ControllerRig r;
  char text[kGpuHealthTextBytes];
  uint32_t length = 0;
  for (uint8_t h = 0; h < 3; ++h) {
    r.ctl.health = h;
    CHECK(r.ras.health_read(ArrayView<char>(text), &length) == Xe2RasError::Ok);
    const char* words[] = {"ok\n", "warning\n", "critical\n"};
    CHECK(std::string(text, length) == words[h] && text[length] == 0);
  }
  CHECK(r.ras.health_read(ArrayView<char>(text, 9), &length) == Xe2RasError::NoSpace);
  r.ctl.health = 3;
  CHECK(r.ras.health_read(ArrayView<char>(text), &length) == Xe2RasError::Protocol);
  UcRasHealth res;
  CHECK(r.ras.health_write(StringView("critical\n"), &res) == Xe2RasError::Ok && res == UcRasHealth::Critical && r.ctl.health == 2);
  CHECK(r.model.requests.back().command == 0x0C && r.model.requests.back().data[0] == 2);
  CHECK(r.ras.health_write(StringView("ok"), &res) == Xe2RasError::Ok && res == UcRasHealth::Ok);
  const size_t before = r.model.requests.size();
  for (const char* bad : {"", "\n", "OK", "ok\n\n", "warn", "critical ", " ok", "okay"}) CHECK(r.ras.health_write(StringView(bad), &res) == Xe2RasError::InvalidArgument);
  CHECK(r.model.requests.size() == before);
  UcRasHealth h;
  CHECK(gpu_health_parse(StringView("warning"), &h) && h == UcRasHealth::Warning && std::string(gpu_health_word(UcRasHealth::Warning)) == "warning");
}

struct SurvRig {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio{dev.regs, false};
  IntelXe2Pcode pcode{mmio, time};
  Wedge wedge;
  IntelXe2Survivability surv{mmio, pcode, wedge, Xe2Platform::CrescentIsland, false};
};

void test_recovery_policy() {
  struct Case {
    std::vector<Bytes> rounds;
    Xe2RasRecovery expected;
    int wedges;
    WedgeRecovery recovery;
    bool survivability;
  };
  Record global_compute;
  global_compute.component = 2;
  global_compute.details[0] = 2u << 25;
  Record local_compute;
  local_compute.component = 2;
  local_compute.details[0] = 1u << 25;
  Record csc;
  csc.component = 6;
  csc.details[0] = 1;
  csc.details[2] = 0x55;
  Record pmu;
  pmu.component = 6;
  pmu.details[0] = 2;
  pmu.details[2] = 2;
  Record poison;
  poison.component = 1;
  poison.details[0] = 4;
  Record double_bit;
  double_bit.component = 1;
  double_bit.details[0] = 2;
  const std::vector<Case> cases = {
      {{soc_errors({}, false)}, Xe2RasRecovery::Recovered, 0, WedgeRecovery::None, false},
      {{soc_errors({local_compute, poison}, false)}, Xe2RasRecovery::Recovered, 0, WedgeRecovery::None, false},
      {{soc_errors({poison}, true), soc_errors({double_bit}, false)}, Xe2RasRecovery::Reset, 0, WedgeRecovery::None, false},
      {{soc_errors({global_compute}, false)}, Xe2RasRecovery::Reset, 0, WedgeRecovery::None, false},
      {{soc_errors({pmu, global_compute}, false)}, Xe2RasRecovery::Disconnect, 1, WedgeRecovery::ColdReset, false},
      {{soc_errors({pmu}, false), soc_errors({csc}, false)}, Xe2RasRecovery::Disconnect, 1, WedgeRecovery::ColdReset, false},
      {{soc_errors({pmu, csc}, false)}, Xe2RasRecovery::Disconnect, 1, WedgeRecovery::VendorSpecific, true},
      {{Bytes(10, 0)}, Xe2RasRecovery::Reset, 0, WedgeRecovery::None, false},
  };
  for (const Case& k : cases) {
    ControllerRig r;
    SurvRig s;
    r.ctl.soc_rounds = k.rounds;
    Wedge wedge;
    const Xe2RasRecovery got = ras_recover(r.sc, s.surv, wedge);
    CHECK(got == k.expected);
    const int wedges = static_cast<int>(wedge.calls.size() + s.wedge.calls.size());
    CHECK(wedges == k.wedges);
    if (k.wedges == 1) CHECK((wedge.calls.empty() ? s.wedge.calls[0] : wedge.calls[0]) == k.recovery);
    CHECK(s.surv.active() == k.survivability);
    if (k.survivability) CHECK(s.surv.cause() == SurvivabilityCause::RasCscFirmwareError && s.surv.state() == SurvivabilityState::Runtime);
  }
  // More than 16 rounds: reset.
  ControllerRig r;
  SurvRig s;
  for (int i = 0; i < 20; ++i) r.ctl.soc_rounds.push_back(soc_errors({poison}, true));
  Wedge wedge;
  CHECK(ras_recover(r.sc, s.surv, wedge) == Xe2RasRecovery::Reset && r.ctl.soc_rounds.size() == 4);
  CHECK(std::string(ras_recovery_name(Xe2RasRecovery::Disconnect)) == "disconnect");
}

// A 4 KiB configuration space with an extended capability list.
struct Config {
  RegisterModel space{"config", 0x1000};
  std::vector<std::pair<uint32_t, uint32_t>> writes() {
    std::vector<std::pair<uint32_t, uint32_t>> w;
    for (const auto& a : space.accesses())
      if (a.write) w.emplace_back(static_cast<uint32_t>(a.offset), static_cast<uint32_t>(a.value));
    return w;
  }
};

void test_aer() {
  {
    Config c;
    c.space.poke(0x100, 0x1400000Bu);   // vendor-specific, next 0x140
    c.space.poke(0x140, 0x00020001u);   // AER version 2, end
    c.space.poke(0x144, (1u << 22) | (1u << 4));
    c.space.poke(0x148, (1u << 22) | 0x1);
    c.space.poke(0x14C, (1u << 22) | (1u << 5));
    CHECK(pcie_find_ext_capability(c.space, 0x0001) == 0x140 && pcie_find_ext_capability(c.space, 0x000B) == 0x100);
    CHECK(pcie_find_ext_capability(c.space, 0x0010) == 0);
    c.space.clear_log();
    CHECK(ras_configure_upstream_aer(c.space) == Xe2AerSetup::Configured);
    const auto w = c.writes();
    CHECK(w.size() == 3 && w[0] == std::make_pair(0x144u, 1u << 22) && w[1] == std::make_pair(0x14Cu, 1u << 5) &&
          w[2] == std::make_pair(0x148u, 0x1u));
  }
  {
    // Nothing pending: no status write, the severity and mask still set.
    Config c;
    c.space.poke(0x100, 0x00010001u);
    c.space.poke(0x10C, 1u << 22);
    CHECK(ras_configure_upstream_aer(c.space) == Xe2AerSetup::Configured);
    const auto w = c.writes();
    CHECK(w.size() == 2 && w[0].first == 0x10C && w[0].second == 0 && w[1].first == 0x108);
  }
  {
    // No capabilities, a dead port, a loop, bad pointers.
    Config none;
    CHECK(ras_configure_upstream_aer(none.space) == Xe2AerSetup::NoAer && none.writes().empty());
    Config dead;
    dead.space.set_dead(true);
    CHECK(ras_configure_upstream_aer(dead.space) == Xe2AerSetup::NoAer);
    Config loop;
    loop.space.poke(0x100, 0x1000000Bu);   // points at itself
    CHECK(pcie_find_ext_capability(loop.space, 1) == 0 && loop.space.read_count(0x100) == (0x1000 - 0x100) / 4);
    Config low;
    low.space.poke(0x100, 0x0FC0000Bu);   // next below 0x100
    CHECK(pcie_find_ext_capability(low.space, 1) == 0);
    Config high;
    high.space.poke(0x100, 0xFFF0000Bu);   // next 0xFFF: unaligned
    CHECK(pcie_find_ext_capability(high.space, 1) == 0);
  }
}

struct Host final : IXe2PciRecoveryHost {
  std::vector<std::string> calls;
  bool enable_ok = true, reprobe_ok = true;
  void mark_wedged() override { calls.push_back("mark"); }
  void wedge_all_gts() override { calls.push_back("gts"); }
  void disable_pci_device() override { calls.push_back("disable"); }
  void restore_pci_state() override { calls.push_back("restore"); }
  bool enable_pci_device() override {
    calls.push_back("enable");
    return enable_ok;
  }
  bool reprobe() override {
    calls.push_back("reprobe");
    return reprobe_ok;
  }
  void clear_wedged() override { calls.push_back("clear"); }
};

void test_pci_handlers() {
  using V = std::vector<std::string>;
  {
    Host host;
    Wedge wedge;
    IntelXe2PciRecovery rec(host, wedge, nullptr, nullptr);
    CHECK(rec.error_detected(Xe2PciChannel::PermanentFailure, {}) == Xe2PciErsResult::Disconnect && host.calls.empty());
    CHECK(rec.error_detected(Xe2PciChannel::Normal, Xe2PciRecoveryState{true, false, false}) == Xe2PciErsResult::Disconnect);
    CHECK(rec.error_detected(Xe2PciChannel::Frozen, Xe2PciRecoveryState{false, true, false}) == Xe2PciErsResult::Disconnect);
    CHECK(rec.error_detected(Xe2PciChannel::Normal, {}) == Xe2PciErsResult::CanRecover && host.calls.empty());
    CHECK(rec.error_detected(Xe2PciChannel::Frozen, {}) == Xe2PciErsResult::NeedReset && host.calls == V({"mark", "gts", "disable"}));
    host.calls.clear();
    CHECK(rec.mmio_enabled({}) == Xe2PciErsResult::Recovered && host.calls.empty());
    CHECK(rec.mmio_enabled(Xe2PciRecoveryState{false, false, true}) == Xe2PciErsResult::Disconnect && wedge.calls.size() == 1 &&
          wedge.calls[0] == WedgeRecovery::None);
    CHECK(rec.slot_reset() == Xe2PciErsResult::Recovered && host.calls == V({"restore", "enable", "reprobe", "mark"}) && rec.wedged_until_resume());
    host.calls.clear();
    rec.resume();
    CHECK(!rec.wedged_until_resume() && host.calls == V({"clear"}));
    host.calls.clear();
    host.enable_ok = false;
    CHECK(rec.slot_reset() == Xe2PciErsResult::Disconnect && host.calls == V({"restore", "enable"}) && !rec.wedged_until_resume());
    host.calls.clear();
    host.enable_ok = true;
    host.reprobe_ok = false;
    CHECK(rec.slot_reset() == Xe2PciErsResult::Disconnect && host.calls == V({"restore", "enable", "reprobe"}));
  }
  {
    // With the system controller: the policy decides.
    Record global_compute;
    global_compute.component = 2;
    global_compute.details[0] = 2u << 25;
    Record pmu;
    pmu.component = 6;
    pmu.details[0] = 2;
    pmu.details[2] = 2;
    ControllerRig r;
    SurvRig s;
    Host host;
    Wedge wedge;
    IntelXe2PciRecovery rec(host, wedge, &r.sc, &s.surv);
    r.ctl.soc_rounds = {soc_errors({global_compute}, false)};
    CHECK(rec.mmio_enabled({}) == Xe2PciErsResult::NeedReset && host.calls == V({"mark", "gts", "disable"}));
    host.calls.clear();
    r.ctl.soc_rounds = {soc_errors({pmu}, false)};
    CHECK(rec.mmio_enabled({}) == Xe2PciErsResult::Disconnect && wedge.calls == std::vector<WedgeRecovery>{WedgeRecovery::ColdReset});
    r.ctl.soc_rounds = {soc_errors({}, false)};
    CHECK(rec.mmio_enabled({}) == Xe2PciErsResult::Recovered && r.ctl.soc_rounds.empty());
    // The wedge mode wins after the policy ran.
    r.ctl.soc_rounds = {soc_errors({global_compute}, false)};
    host.calls.clear();
    CHECK(rec.mmio_enabled(Xe2PciRecoveryState{false, false, true}) == Xe2PciErsResult::Disconnect && r.ctl.soc_rounds.empty() &&
          host.calls.empty() && wedge.calls.back() == WedgeRecovery::None);
  }
  for (int i = 0; i <= static_cast<int>(Xe2PciErsResult::Recovered); ++i) CHECK(pci_ers_result_name(static_cast<Xe2PciErsResult>(i))[0] != '?');
}

struct Reserver final : IXe2VramReserver {
  std::vector<uint64_t> pages;
  bool ok = true;
  bool reserve_page(uint64_t address) override {
    pages.push_back(address);
    return ok;
  }
};

void test_page_offline() {
  Xe2LocalMemory local;
  local.tile_offset = 0x40000000;
  local.tile_size = 0x400000000;     // 16 GiB
  local.usable_size = 0x3F8000000;   // up to the stolen areas
  Reserver res;
  CHECK(ras_offline_page(local, Xe2Platform::CrescentIsland, false, 0x40001234, res) == Xe2PageOffline::Reserved && res.pages.back() == 0x40001000);
  CHECK(ras_offline_page(local, Xe2Platform::CrescentIsland, true, 0x40001234, res) == Xe2PageOffline::Disabled && res.pages.size() == 1);
  // The switch is read on Crescent Island only.
  CHECK(ras_offline_page(local, Xe2Platform::Battlemage, true, 0x40002000, res) == Xe2PageOffline::Reserved);
  CHECK(ras_offline_page(local, Xe2Platform::CrescentIsland, false, 0x3FFFFFFF, res) == Xe2PageOffline::OutsideVram);
  CHECK(ras_offline_page(local, Xe2Platform::CrescentIsland, false, 0x440000000, res) == Xe2PageOffline::OutsideVram);
  CHECK(ras_offline_page(local, Xe2Platform::CrescentIsland, false, 0x438000000, res) == Xe2PageOffline::NeedsBusReset);
  CHECK(ras_offline_page(local, Xe2Platform::CrescentIsland, false, 0x437FFFFFF, res) == Xe2PageOffline::Reserved && res.pages.back() == 0x437FFF000);
  CHECK(ras_offline_page(local, Xe2Platform::CrescentIsland, false, 0x43FFFFFFF, res) == Xe2PageOffline::NeedsBusReset);
  res.ok = false;
  CHECK(ras_offline_page(local, Xe2Platform::CrescentIsland, false, 0x50000000, res) == Xe2PageOffline::ReserveFailed);
  // A region that wraps the address space is refused.
  Xe2LocalMemory wrap;
  wrap.tile_offset = ~uint64_t{0} - 0xFFF;
  wrap.tile_size = 0x10000;
  wrap.usable_size = 0x8000;
  CHECK(ras_offline_page(wrap, Xe2Platform::CrescentIsland, false, ~uint64_t{0}, res) == Xe2PageOffline::OutsideVram);
  for (int i = 0; i <= static_cast<int>(Xe2PageOffline::ReserveFailed); ++i) CHECK(page_offline_name(static_cast<Xe2PageOffline>(i))[0] != '?');
}

void test_threads() {
  ControllerRig r;
  for (uint8_t c = 1; c <= 6; ++c) r.ctl.counters[Controller::key(1, c)] = c;
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 6; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 40; ++i) {
        Xe2RasCounter c;
        const uint32_t id = 1 + static_cast<uint32_t>((t + i) % 5);
        if (r.ras.get_counter(true, 0, id, &c) != Xe2RasError::Ok) failures.fetch_add(1);
        uint32_t applied = 0;
        if (t % 2 == 0 && r.ras.set_threshold(true, 0, id, static_cast<uint32_t>(i), &applied) != Xe2RasError::Ok) failures.fetch_add(1);
        char text[kGpuHealthTextBytes];
        uint32_t length = 0;
        if (t == 1 && r.ras.health_read(ArrayView<char>(text), &length) != Xe2RasError::Ok) failures.fetch_add(1);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(failures.load() == 0 && r.model.violations.empty());

  // The Driver backend: counting from one thread while others read and clear.
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  NoSink sink;
  IntelXe2HwError errors(mmio, HwErrorMode::Trees, sink);
  IntelXe2Ras ras(Xe2RasBackend::Driver, &errors, nullptr, {});
  std::atomic<bool> stop{false};
  std::thread counter([&] {
    for (int i = 0; i < 300; ++i) {
      dev.regs.poke(dev_err_stat(HwSeverity::NonFatal), kDevErrGt);
      errors.handle(1u << 1);
    }
    stop.store(true);
  });
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t) {
    readers.emplace_back([&, t] {
      while (!stop.load()) {
        Xe2RasCounter c;
        if (ras.get_counter(true, 1, 1, &c) != Xe2RasError::Ok || c.value > 300) failures.fetch_add(1);
        if (t == 0 && ras.clear_counter(true, 1, 1) != Xe2RasError::Ok) failures.fetch_add(1);
      }
    });
  }
  counter.join();
  for (auto& th : readers) th.join();
  CHECK(failures.load() == 0);
}

}  // namespace

int main() {
  test_tables();
  test_backend_choice();
  test_device_name();
  test_parser();
  test_encoders();
  test_driver_backend();
  test_controller_counters();
  test_execute();
  test_events();
  test_health();
  test_recovery_policy();
  test_aer();
  test_pci_handlers();
  test_page_offline();
  test_threads();
  if (g_failed) {
    printf("IntelXe2RasTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2RasTest: all passed\n");
  return 0;
}
