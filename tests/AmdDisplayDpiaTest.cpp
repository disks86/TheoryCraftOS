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

// USB4 DP tunnelling (DisplayCore.Sequences.md 7, DmubInterface.md; AmdDisplayDpia): the DPIA DMUB commands byte by byte and their
// answers (with truncation and bit flips of the parsed slots), the tunnelling DPCD and bandwidth allocation against a fake sink (enable,
// granularity divisors, request rounding and its cap, the IRQ with write-back, notifications), the per-router validation, the training
// of 7.3 (the SET_CONFIG and DPCD sequence of non-transparent hop-by-hop training, the waits, transparent training, link loss, a NAK
// abort with its clean-up, a CR failure ending the hop) against a fake sink and firmware, and the DMUB transport (immediate and
// outbox1 replies, other notifications handed on, timeouts) against the DMCUB register model.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdDisplayDmub.hpp"
#include "FakeAmdDisplayDpSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpia.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;
using amd_display_test::FakeDpSink;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using Res = AmdDisplayDpTrainingResult;
using SC = DmubSetConfigStatus;

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint32_t header(uint8_t type, uint8_t sub, uint8_t payload) { return uint32_t(type) | uint32_t(sub) << 8 | uint32_t(payload) << 24; }
void set_finished(uint8_t* slot) { slot[2] |= 1; }   // dmub_cmd_header.ret_status

// --- commands ----------------------------------------------------------------------------------------------------------------------

void test_commands() {
  uint8_t c[64];
  memset(c, 0xCC, 64);
  CHECK(dmub_build_query_hpd_state(ByteView(c, 64), 2, DmubAuxChannel::Dpia));
  CHECK(le32(c) == header(82, 0, 12) && c[4] == 2 && c[5] == 0 && le32(c + 8) == 1 && le32(c + 12) == 0 && c[63] == 0);
  CHECK(!dmub_build_query_hpd_state(ByteView(c, 63), 2, DmubAuxChannel::Dpia));
  bool connected = false;
  DmubAuxResult result = DmubAuxResult::Unknown;
  CHECK(!dmub_parse_query_hpd_state(ConstByteView(c, 64), &connected, &result));   // not finished
  set_finished(c);
  c[5] = 1;
  CHECK(dmub_parse_query_hpd_state(ConstByteView(c, 64), &connected, &result) && connected && result == DmubAuxResult::Success);
  c[12] = 4;
  CHECK(dmub_parse_query_hpd_state(ConstByteView(c, 64), &connected, &result) && result == DmubAuxResult::HpdDisconnect);
  c[12] = 8;   // unknown code
  CHECK(!dmub_parse_query_hpd_state(ConstByteView(c, 64), &connected, &result));
  c[12] = 0;
  c[0] = 81;
  CHECK(!dmub_parse_query_hpd_state(ConstByteView(c, 64), &connected, &result));
  CHECK(!dmub_parse_query_hpd_state(ConstByteView(c, 32), &connected, &result));

  // DIG control: HBR2 x 4, MST, FEC ready -> symbol clock 0x14 x 27000 / 10 = 54000 (540 MHz)
  AmdDpiaDigControl d;
  d.dig = 3;
  d.mst = true;
  d.lanes = 4;
  d.rate_code = 0x14;
  d.front_ends = 0x05;
  d.dpia = 1;
  d.fec_ready = true;
  memset(c, 0xCC, 64);
  CHECK(dmub_build_dpia_dig_control(ByteView(c, 64), d));
  CHECK(le32(c) == header(77, 0, 16) && c[4] == 3 && c[5] == 1 && c[6] == 5 && c[7] == 4 && le32(c + 8) == 54000);
  CHECK(c[12] == 6 && c[13] == 5 && c[14] == 1 && c[15] == 1 && le32(c + 16) == 0 && c[20] == 0);
  d.action = AmdDpiaDigAction::Disable;
  d.mst = false;
  d.rate_code = 0x06;
  d.lanes = 1;
  d.fec_ready = false;
  CHECK(dmub_build_dpia_dig_control(ByteView(c, 64), d) && c[5] == 0 && c[6] == 0 && c[7] == 1 && le32(c + 8) == 16200 && c[15] == 0);
  d.rate_code = 0x1E;
  CHECK(dmub_build_dpia_dig_control(ByteView(c, 64), d) && le32(c + 8) == 81000);
  d.rate_code = 0x0A;
  CHECK(dmub_build_dpia_dig_control(ByteView(c, 64), d) && le32(c + 8) == 27000);
  memset(c, 0xCC, 64);
  d.rate_code = 0x01;   // a 128b/132b code
  CHECK(!dmub_build_dpia_dig_control(ByteView(c, 64), d));
  d.rate_code = 0x14;
  d.lanes = 3;
  CHECK(!dmub_build_dpia_dig_control(ByteView(c, 64), d));
  d.lanes = 2;
  CHECK(!dmub_build_dpia_dig_control(ByteView(c, 16), d));
  CHECK(c[0] == 0xCC);

  // MST slots and their answers
  CHECK(dmub_build_dpia_mst_alloc_slots(ByteView(c, 64), 1, 47));
  CHECK(le32(c) == header(77, 2, 4) && c[4] == 47 && c[5] == 1 && c[6] == 0 && c[7] == 0);
  CHECK(!dmub_build_dpia_mst_alloc_slots(ByteView(c, 64), 1, 64));
  uint8_t in_use = 0xFF;
  CHECK(dmub_parse_dpia_mst_alloc_slots(ConstByteView(c, 64), &in_use) == S::Failed);   // not finished
  set_finished(c);
  CHECK(dmub_parse_dpia_mst_alloc_slots(ConstByteView(c, 64), &in_use) == S::Ok);
  c[6] = 2;
  CHECK(dmub_parse_dpia_mst_alloc_slots(ConstByteView(c, 64), &in_use) == S::NotSupported);
  c[6] = 3;
  c[7] = 12;
  CHECK(dmub_parse_dpia_mst_alloc_slots(ConstByteView(c, 64), &in_use) == S::Failed && in_use == 12);
  c[1] = 1;
  CHECK(dmub_parse_dpia_mst_alloc_slots(ConstByteView(c, 64), &in_use) == S::BadArgument);

  // SET_CONFIG in both forms
  CHECK(dmub_build_dpia_set_config_access(ByteView(c, 64), 2, 0x19, 0x2A));
  CHECK(le32(c) == header(77, 1, 4) && c[4] == 0x19 && c[5] == 0x2A && c[6] == 2 && c[7] == 0 && c[8] == 0);
  bool complete = true;
  SC status = SC::UnknownError;
  CHECK(dmub_parse_dpia_set_config(ConstByteView(c, 64), &complete, &status) && !complete);
  set_finished(c);
  c[7] = 1;
  CHECK(dmub_parse_dpia_set_config(ConstByteView(c, 64), &complete, &status) && complete && status == SC::Ack);
  c[7] = 4;
  CHECK(!dmub_parse_dpia_set_config(ConstByteView(c, 64), &complete, &status));
  CHECK(dmub_build_dpia_set_config_request(ByteView(c, 64), 3, 0x18, 0x12345607));
  CHECK(le32(c) == header(77, 4, 8) && c[4] == 3 && c[5] == 0 && c[6] == 0x18 && c[7] == 0 && le32(c + 8) == 0x12345607 && c[12] == 0);
  set_finished(c);
  c[5] = 2;
  CHECK(dmub_parse_dpia_set_config(ConstByteView(c, 64), &complete, &status) && complete && status == SC::RxTimeout);
  c[1] = 3;
  CHECK(!dmub_parse_dpia_set_config(ConstByteView(c, 64), &complete, &status));
  CHECK(!dmub_parse_dpia_set_config(ConstByteView(c, 8), &complete, &status));

  CHECK(dmub_build_dpia_tps_notification(ByteView(c, 64), 1, 7) && le32(c) == header(77, 3, 4) && c[4] == 1 && c[5] == 7 && c[6] == 0);
  CHECK(dmub_build_dpia_hpd_int_enable(ByteView(c, 64), true) && le32(c) == header(86, 0, 4) && le32(c + 4) == 1);
  CHECK(dmub_build_dpia_hpd_int_enable(ByteView(c, 64), false) && le32(c + 4) == 0);
  CHECK(!dmub_build_dpia_tps_notification(ByteView(c, 7), 1, 7) && !dmub_build_dpia_hpd_int_enable(ByteView(c, 7), true));
}

void test_notifications() {
  uint8_t s[64] = {};
  s[0] = 3;
  s[4] = 2;
  s[5] = 1;
  DmubDpiaNotification n;
  CHECK(dmub_parse_dpia_notification(ConstByteView(s, 64), &n) && n.kind == DmubDpiaNotification::Kind::SetConfigReply && n.instance == 2 &&
        n.set_config == SC::Ack);
  s[5] = 3;
  CHECK(dmub_parse_dpia_notification(ConstByteView(s, 64), &n) && n.set_config == SC::UnknownError);
  s[5] = 4;
  CHECK(!dmub_parse_dpia_notification(ConstByteView(s, 64), &n));
  memset(s, 0, 64);
  s[0] = 5;
  s[4] = 1;
  s[12] = 0x1F;   // every flag
  s[14] = 2;
  s[15] = 3;
  s[16] = 1;
  s[17] = 40;
  s[18] = 30;
  CHECK(dmub_parse_dpia_notification(ConstByteView(s, 64), &n) && n.kind == DmubDpiaNotification::Kind::BandwidthAllocation && n.instance == 1);
  const DmubDpiaBwNotification& b = n.bandwidth;
  CHECK(b.cm_bw_alloc_support && b.request_failed && b.request_succeeded && b.estimate_changed && b.capability_changed);
  CHECK(b.cm_id == 2 && b.group_id == 3 && b.granularity == 1 && b.estimated == 40 && b.allocated == 30);
  s[12] = 0x04;
  CHECK(dmub_parse_dpia_notification(ConstByteView(s, 64), &n) && !n.bandwidth.request_failed && n.bandwidth.request_succeeded &&
        !n.bandwidth.capability_changed);
  s[8] = 1;   // an unknown DPIA notification type
  CHECK(!dmub_parse_dpia_notification(ConstByteView(s, 64), &n));
  s[8] = 0;
  CHECK(!dmub_parse_dpia_notification(ConstByteView(s, 63), &n));
  s[0] = 1;   // an AUX reply is not a DPIA notification
  CHECK(!dmub_parse_dpia_notification(ConstByteView(s, 64), &n));
  // bit flips anywhere in a valid notification never crash and only accept what decodes
  uint8_t base[64] = {};
  base[0] = 5;
  base[12] = 0x0A;
  for (uint32_t bit = 0; bit < 64 * 8; ++bit) {
    uint8_t f[64];
    memcpy(f, base, 64);
    f[bit / 8] ^= uint8_t(1u << (bit % 8));
    DmubDpiaNotification out;
    const bool ok = dmub_parse_dpia_notification(ConstByteView(f, 64), &out);
    const bool expected = (f[0] == 5 && le32(f + 8) == 0) || (f[0] == 3 && f[5] <= 3);
    CHECK(ok == expected);
  }
}

// --- 7.1 / 7.2 ---------------------------------------------------------------------------------------------------------------------

void dpia_sink(FakeDpSink& sink) {
  sink.set(0xE000D, 0xC1);   // tunnelling, bandwidth allocation, panel-replay optimisation
  sink.set(0xE000E, 0xC5);   // DPIA 5 (upper bits ignored)
  sink.set(0xE000F, 0xF3);   // CM 3
  for (uint32_t i = 0; i < 5; ++i) sink.set(0xE001B + i, uint8_t(0x10 + i));
  sink.set(0xE0020, 0x80);
  sink.set(0xE0021, 0xFA);   // group 2
  sink.set(0xE0022, 0);      // 0.25 Gb/s
  sink.set(0xE0023, 80);     // 20 Gb/s
  sink.set(0xE0028, 0x1E);
  sink.set(0xE0029, 0xE4);   // 4 lanes
}

void test_bandwidth() {
  FakeDpSink sink;
  dpia_sink(sink);
  AmdDpiaTunnelCaps caps;
  CHECK(amd_dpia_read_tunnel_caps(sink, &caps) == S::Ok);
  CHECK(caps.tunneling && caps.panel_replay_optimization && caps.bw_allocation && caps.dpia_number == 5 && caps.cm_id == 3);
  CHECK(caps.cm_bw_allocation && caps.group_id == 2 && caps.topology_id[0] == 0x10 && caps.topology_id[4] == 0x14);
  CHECK(amd_dpia_granularity_divisor(0) == 4 && amd_dpia_granularity_divisor(1) == 2 && amd_dpia_granularity_divisor(2) == 1);
  CHECK(amd_dpia_granularity_divisor(3) == 0 && amd_dpia_granularity_divisor(0xFE) == 1);

  AmdDisplayDpiaBandwidth bw(sink);
  CHECK(bw.request(1000) == S::NotSupported && bw.handle_irq() == S::NotSupported);
  AmdDpiaTunnelCaps no_cm = caps;
  no_cm.cm_bw_allocation = false;
  sink.clear_log();
  CHECK(bw.enable(no_cm) == S::NotSupported && sink.writes().empty());
  CHECK(bw.enable(caps) == S::Ok && bw.enabled());
  CHECK(sink.writes_to(0xE0030).size() == 1 && sink.writes_to(0xE0030)[0][0] == 0xC0);
  CHECK(bw.divisor() == 4 && bw.estimated_units() == 80 && bw.estimated_kbps() == 20'000'000);
  CHECK(bw.max_link_rate_code() == 0x1E && bw.max_lanes() == 4);

  // ceil(5.4 Gb/s x 4 / 10^6) = 22 units (5.5 Gb/s); exactly 5.5 Gb/s also 22; one kb/s more 23
  uint32_t units = 0;
  CHECK(bw.request(5'400'000, &units) == S::Ok && units == 22 && sink.get(0xE0031) == 22);
  CHECK(bw.request(5'500'000, &units) == S::Ok && units == 22);
  CHECK(bw.request(5'500'001, &units) == S::Ok && units == 23 && bw.requested_units() == 23);
  // above the estimate: the estimate
  CHECK(bw.request(25'000'000, &units) == S::Ok && units == 80 && sink.get(0xE0031) == 80);
  CHECK(bw.request(~uint64_t{0}, &units) == S::Ok && units == 80);
  CHECK(bw.request(0, &units) == S::Ok && units == 0);

  // the IRQ: request failed -> the estimate; estimate changed -> re-read; status written back
  sink.set(0xE0031, 0);
  sink.set(0xE0025, 0x05);   // failed + estimate changed
  sink.set(0xE0023, 60);
  sink.clear_log();
  uint8_t st = 0;
  CHECK(bw.handle_irq(&st) == S::Ok && st == 0x05);
  CHECK(sink.writes_to(0xE0031).size() == 1 && sink.writes_to(0xE0031)[0][0] == 80);   // the estimate before the re-read
  CHECK(bw.estimated_units() == 60 && sink.writes_to(0xE0025).size() == 1 && sink.writes_to(0xE0025)[0][0] == 0x05);
  // capability changed -> the new granularity (1 Gb/s), success -> the allocation
  sink.set(0xE0025, 0x0A);
  sink.set(0xE0022, 2);
  sink.set(0xE0024, 12);
  CHECK(bw.handle_irq(&st) == S::Ok && bw.divisor() == 1 && bw.allocated_units() == 12 && bw.allocated_kbps() == 12'000'000);
  CHECK(bw.estimated_kbps() == 60'000'000);
  // reserved granularity: refused, the divisor kept
  sink.set(0xE0025, 0x08);
  sink.set(0xE0022, 3);
  CHECK(bw.handle_irq(&st) == S::Failed && bw.divisor() == 1);
  sink.set(0xE0022, 1);
  sink.set_failing(true);
  CHECK(bw.handle_irq(&st) == S::Failed && bw.request(1, &units) == S::Failed);
  sink.set_failing(false);

  // notifications carry the values
  DmubDpiaBwNotification n;
  n.capability_changed = true;
  n.granularity = 1;
  n.estimate_changed = true;
  n.estimated = 30;
  n.request_failed = true;
  sink.clear_log();
  CHECK(bw.handle_notification(n) == S::Ok && bw.divisor() == 2 && bw.estimated_units() == 30 && bw.estimated_kbps() == 15'000'000);
  CHECK(sink.writes_to(0xE0031).size() == 1 && sink.writes_to(0xE0031)[0][0] == 30);
  DmubDpiaBwNotification ok;
  ok.request_succeeded = true;
  ok.allocated = 25;
  CHECK(bw.handle_notification(ok) == S::Ok && bw.allocated_units() == 25);
  DmubDpiaBwNotification reserved;
  reserved.capability_changed = true;
  reserved.granularity = 3;
  CHECK(bw.handle_notification(reserved) == S::Failed && bw.divisor() == 2);

  // a reserved granularity at enable leaves allocation off; a failed read too
  FakeDpSink bad;
  dpia_sink(bad);
  bad.set(0xE0022, 3);
  AmdDisplayDpiaBandwidth off(bad);
  CHECK(off.enable(caps) == S::Failed && !off.enabled() && off.handle_notification(ok) == S::NotSupported);
  bad.set_failing(true);
  CHECK(off.enable(caps) == S::Failed && amd_dpia_read_tunnel_caps(bad, &caps) == S::Failed);
}

void test_validation() {
  CHECK(amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>()));
  // one DPIA: need 8 Gb/s rounded to 0.25 Gb/s against a 10 Gb/s estimate
  AmdDpiaValidation one;
  one.cm_id = 1;
  one.required_kbps = 8'000'001;   // -> 8.25 Gb/s
  one.divisor = 4;
  one.estimated_kbps = 8'250'000;
  CHECK(amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(&one, 1)));
  one.estimated_kbps = 8'249'999;
  CHECK(!amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(&one, 1)));
  // 8b/10b MST adds ceil(link / 64): HBR2 x 4 = 17.28 Gb/s -> 270 Mb/s; 8 + 0.27 -> 8.5 at 0.25 granularity
  one.required_kbps = 8'000'000;
  one.mst_8b10b = true;
  one.link_kbps = 17'280'000;
  one.estimated_kbps = 8'500'000;
  CHECK(amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(&one, 1)));
  one.divisor = 1;   // 1 Gb/s steps: 9 Gb/s
  CHECK(!amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(&one, 1)));
  one.divisor = 0;
  CHECK(!amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(&one, 1)));

  // two DPIAs on router 2 with allocations: allowed = allocated (5 + 3) + the largest remaining (10 - 5 = 5, 6 - 3 = 3) = 13 Gb/s
  AmdDpiaValidation two[3];
  two[0] = {2, 7'000'000, false, 0, 1, 10'000'000, 5'000'000};
  two[1] = {2, 6'000'000, false, 0, 1, 6'000'000, 3'000'000};
  two[2] = {5, 1'000'000, false, 0, 4, 2'000'000, 0};   // another router, well inside
  CHECK(amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(two, 3)));
  two[1].required_kbps = 6'000'001;   // 7 + 7 = 14 > 13
  CHECK(!amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(two, 3)));
  // nothing allocated: the largest estimate (10) bounds the router
  two[0].allocated_kbps = two[1].allocated_kbps = 0;
  two[1].required_kbps = 3'000'000;
  CHECK(amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(two, 3)));
  two[1].required_kbps = 3'000'001;   // 7 + 4 = 11 > 10
  CHECK(!amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(two, 3)));
  // the other router failing fails the set
  two[1].required_kbps = 3'000'000;
  two[2].required_kbps = 2'000'001;
  CHECK(!amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(two, 3)));
  // more routers than the table holds
  AmdDpiaValidation many[kAmdDpiaMaxRouters + 1];
  for (uint32_t i = 0; i <= kAmdDpiaMaxRouters; ++i) many[i] = {uint8_t(i), 0, false, 0, 4, 1'000'000, 0};
  CHECK(amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(many, kAmdDpiaMaxRouters)));
  CHECK(!amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation>(many, kAmdDpiaMaxRouters + 1)));
}

// --- 7.3 training ------------------------------------------------------------------------------------------------------------------

struct RecordingTime final : driver::ITimeSource {
  uint64_t now = 0;
  std::vector<uint64_t> delays;
  uint64_t now_us() const override { return now; }
  void delay_us(uint64_t us) override {
    delays.push_back(us);
    now += us;
  }
};

// The firmware: logs every message as "type:data" (SET_CONFIG) or "tps:n" and answers ACK unless told otherwise.
struct FakeFirmware final : IAmdDisplayDpiaFirmware {
  std::vector<uint32_t> log;       // (type << 8 | data), tps as 0x10000 | n
  uint32_t nak_at = ~0u;           // the message number that is not acknowledged
  bool lost_at_nak = false;        // ... or never reaches the firmware
  uint8_t instance_seen = 0xFF;
  bool set_config(uint8_t instance, uint8_t type, uint8_t data, DmubSetConfigStatus* status) override {
    instance_seen = instance;
    const uint32_t n = uint32_t(log.size());
    log.push_back(uint32_t(type) << 8 | data);
    if (n == nak_at) {
      *status = SC::RxTimeout;
      return !lost_at_nak;
    }
    *status = SC::Ack;
    return true;
  }
  bool tps_notification(uint8_t, uint8_t tps) override {
    log.push_back(0x10000u | tps);
    return true;
  }
  uint32_t count(uint32_t entry) const {
    uint32_t c = 0;
    for (uint32_t e : log) c += e == entry;
    return c;
  }
};

constexpr uint32_t pattern_address(uint32_t hop) { return hop == 0 ? 0x102 : 0xF0010 + (hop - 1) * 0x50; }
constexpr uint32_t status_address(uint32_t hop) { return hop == 0 ? 0x202 : 0xF0030 + (hop - 1) * 0x50; }

// A link whose hops reach clock recovery at swing `cr_swing` and equalise after `eq_reads` status reads.
struct LinkModel {
  FakeDpSink sink;
  uint32_t lanes = 4;
  uint32_t hops = 2;            // hop numbers 0 .. hops - 1 hold registers (the DPIA's own hop has none in use)
  uint8_t cr_swing = 2;
  uint32_t eq_reads = 2;
  bool cr_stuck = false;        // the hop keeps asking for swing 0 without CR
  bool lose_link = false;       // the sink reports the link down after training
  uint32_t eq_count[9] = {};

  explicit LinkModel(uint32_t lane_count) : lanes(lane_count) {
    sink.set(0x000, 0x14);   // DPCD 1.4
    sink.set(0x002, 0xC4);   // enhanced framing, TPS3, 4 lanes
    sink.set(0x003, 0x81);   // TPS4, downspread
    sink.set(0x00E, 0x02);   // 8 ms
    sink.set(0xF0020, 0x01); // repeater 1: 4 ms EQ interval
    sink.before_read = [this](uint32_t address, size_t) { update(address); };
  }
  void update(uint32_t address) {
    for (uint32_t hop = 0; hop < 9; ++hop) {
      if (address != status_address(hop)) continue;
      const uint8_t pattern = uint8_t(sink.get(pattern_address(hop)) & 0x0F);
      const uint8_t drive = sink.get(pattern_address(hop) + 1);
      const bool cr = !cr_stuck && (drive & 0x3) >= cr_swing;
      uint8_t lane = cr ? 0x1 : 0x0;
      bool aligned = false;
      if (pattern != 1 && pattern != 0 && cr) {
        if (++eq_count[hop] >= eq_reads) {
          lane = 0x7;
          aligned = true;
        }
      }
      if (pattern == 0 && hop == 0) {   // the 5 ms check
        lane = lose_link ? 0x1 : 0x7;
        aligned = !lose_link;
      }
      const uint8_t pair = uint8_t(lane | lane << 4);
      const uint8_t request = uint8_t(cr_stuck ? 0 : cr_swing) | uint8_t(1 << 2);   // swing, pre-emphasis 1
      const uint8_t adjust = uint8_t(request | request << 4);
      const uint32_t base = status_address(hop);
      sink.set(base, pair);
      sink.set(base + 1, lanes > 2 ? pair : 0);
      sink.set(base + 2, aligned ? 1 : 0);
      if (hop == 0) {
        sink.set(base + 4, adjust);
        sink.set(base + 5, adjust);
      } else {
        sink.set(base + 3, adjust);
        sink.set(base + 4, adjust);
      }
    }
  }
};

void test_training_non_transparent() {
  LinkModel link(4);
  FakeFirmware fw;
  RecordingTime time;
  AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
  AmdDpiaTrainingOptions o;
  o.instance = 1;
  o.mode = AmdDpiaLttprMode::NonTransparent;
  o.repeaters = 2;   // the DPIA (hop 2) and one LTTPR (hop 1)
  AmdDpiaTrainingOutcome out;
  CHECK(trainer.train({kAmdDisplayHbr2, 4}, o, &out) == S::Ok);
  CHECK(out.result == Res::Success && !out.link_lost && out.hops_trained == 3 && out.failed_hop == 0 && fw.instance_seen == 1);
  CHECK(out.eq_pattern == 7 && out.lane_set[0] == ((2 | 1 << 3)));

  // configuration: 0x108 = 1, the LTTPR mode 0x55 then 0xAA, 0x100/0x101 = HBR2 x 4 with enhanced framing, downspread, FEC ready
  CHECK(link.sink.writes_to(0x108).size() == 1 && link.sink.writes_to(0x108)[0][0] == 1);
  const auto mode = link.sink.writes_to(0xF0003);
  CHECK(mode.size() == 2 && mode[0][0] == 0x55 && mode[1][0] == 0xAA);
  const auto bw = link.sink.writes_to(0x100);
  CHECK(bw.size() >= 1 && bw[0].size() == 2 && bw[0][0] == 0x14 && bw[0][1] == 0x84);
  CHECK(link.sink.writes_to(0x107)[0][0] == 0x10 && link.sink.writes_to(0x120)[0][0] == 1);

  // the SET_CONFIG sequence: SET_LINK(1), UFP done; hop 1: TPS1 stage, the TPS1 notice, VSPE on every CR try, TPS4 stage and notice,
  // VSPE on every EQ try; hop 0: TPS1 and its notice, the sink's TPS4, then DPRX done (no VSPE: the DPIA does not drive the sink hop)
  std::vector<uint32_t> expected = {0x0101, 0x18FF, 0x1801, 0x10001, 0x1900, 0x1902 | 0x08, 0x1807, 0x10007, 0x190A, 0x190A,
                                    0x1801, 0x10001, 0x1807, 0x10007, 0x1800};
  CHECK(fw.log == expected);
  // the hop-1 pattern: TPS1 with scrambling off, TPS4 with scrambling on, then off; the sink the same
  const auto p1 = link.sink.writes_to(0xF0010);
  CHECK(p1.size() == 3 && p1[0][0] == 0x21 && p1[1][0] == 0x07 && p1[2][0] == 0x00);
  const auto p0 = link.sink.writes_to(0x102);
  CHECK(p0.size() == 3 && p0[0][0] == 0x21 && p0[1][0] == 0x07 && p0[2][0] == 0x00);
  // waits: hop 1 CR 100 us x 2, EQ its 4 ms interval x 2; sink CR 100 us x 2, EQ 8 ms then the 16 ms clock-sync wait; then 5 ms
  std::vector<uint64_t> waits = {100, 100, 4000, 4000, 100, 100, 8000, 16000, 5000};
  CHECK(time.delays == waits);
  // no abort clean-up
  CHECK(bw.size() == 1);
}

void test_training_failures() {
  // A NAK of the first SET_CONFIG (SET_LINK): abort, the DPIA hop's pattern, LINK_BW_SET and LANE_COUNT_SET cleared, SET_LINK 0
  {
    LinkModel link(2);
    FakeFirmware fw;
    fw.nak_at = 0;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.repeaters = 2;
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr, 2}, o, &out) == S::Ok && out.result == Res::Abort && out.failed_hop == 2);
    CHECK(out.last_set_config == SC::Ack);   // the clean-up's SET_LINK 0 was the last one
    CHECK(fw.log.size() == 2 && fw.log[0] == 0x0101 && fw.log[1] == 0x0100);
    CHECK(link.sink.writes_to(0xF0060).size() == 1 && link.sink.writes_to(0xF0060)[0][0] == 0);   // hop 2's pattern register
    const auto bw = link.sink.writes_to(0x100);
    CHECK(bw.size() == 2 && bw[1].size() == 1 && bw[1][0] == 0 && link.sink.writes_to(0x101).back()[0] == 0);
  }
  // The same with consolidated DMUB training: no SET_LINK 0; and a message that never reached the firmware
  {
    LinkModel link(2);
    FakeFirmware fw;
    fw.nak_at = 2;   // hop 1's TPS1 stage
    fw.lost_at_nak = true;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.repeaters = 2;
    o.consolidated_training = true;
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr, 2}, o, &out) == S::Ok && out.result == Res::Abort && out.failed_hop == 1);
    CHECK(fw.log.size() == 3 && out.hops_trained == 1);
    CHECK(link.sink.writes_to(0xF0010).size() == 1 && link.sink.writes_to(0xF0010)[0][0] == 0);
  }
  // CR never reached at the sink: five equal requests end CR, the hop is ended (pattern cleared, DPRX done), no abort clean-up
  {
    LinkModel link(4);
    link.cr_stuck = true;
    FakeFirmware fw;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.repeaters = 1;   // the DPIA only
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr3, 4}, o, &out) == S::Ok && out.result == Res::CrFailLane0 && out.failed_hop == 0);
    // the first request (pre-emphasis 1) differs from the start drive; five equal ones after it end CR
    CHECK(out.cr_tries == 6 && out.hops_trained == 1);
    CHECK(fw.log.back() == 0x1800 && fw.count(0x0100) == 0 && link.sink.writes_to(0x102).back()[0] == 0);
    CHECK(fw.count(0x1900) == 1 && fw.count(0x1908) == 5);   // the sink is the hop below the DPIA here: VSPE on each try
  }
  // Link lost at the 5 ms check: EqFailEq with link_lost
  {
    LinkModel link(1);
    link.lose_link = true;
    FakeFirmware fw;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.repeaters = 1;
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayRbr, 1}, o, &out) == S::Ok && out.result == Res::EqFailEq && out.link_lost && out.hops_trained == 2);
  }
  // EQ never done at the sink: six tries, EqFailEq without link loss
  {
    LinkModel link(2);
    link.eq_reads = 100;
    FakeFirmware fw;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.repeaters = 1;
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr2, 2}, o, &out) == S::Ok && out.result == Res::EqFailEq && !out.link_lost && out.eq_tries == 6);
    CHECK(fw.log.back() == 0x1800);
  }
  // The sink gone: Abort before anything is trained
  {
    LinkModel link(2);
    link.sink.set_failing(true);
    FakeFirmware fw;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.repeaters = 1;
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr2, 2}, o, &out) == S::Ok && out.result == Res::Abort && fw.log.empty());
  }
  // The sink gone after the link settings (FEC ready fails): Abort with the clean-up, SET_LINK 0 still sent
  {
    LinkModel link(2);
    link.sink.on_write = [&link](uint32_t address, const std::vector<uint8_t>&) {
      if (address == 0x107) link.sink.set_failing(true);
    };
    FakeFirmware fw;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.repeaters = 1;
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr2, 2}, o, &out) == S::Ok && out.result == Res::Abort);
    CHECK(fw.log.size() == 1 && fw.log[0] == 0x0100 && link.sink.writes_to(0x120).empty());
  }
  // refusals
  {
    LinkModel link(2);
    FakeFirmware fw;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.repeaters = 0;
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr2, 2}, o, &out) == S::BadArgument);   // non-transparent without the DPIA hop
    o.repeaters = 9;
    CHECK(trainer.train({kAmdDisplayHbr2, 2}, o, &out) == S::BadArgument);
    o.repeaters = 1;
    CHECK(trainer.train({kAmdDisplayUhbr10, 2}, o, &out) == S::BadArgument);
    CHECK(trainer.train({kAmdDisplayHbr2, 3}, o, &out) == S::BadArgument);
    CHECK(link.sink.writes().empty() && fw.log.empty());
  }
}

void test_training_transparent() {
  for (AmdDpiaLttprMode mode : {AmdDpiaLttprMode::Transparent, AmdDpiaLttprMode::None}) {
    LinkModel link(4);
    FakeFirmware fw;
    RecordingTime time;
    AmdDisplayDpiaTrainer trainer(link.sink, fw, time);
    AmdDpiaTrainingOptions o;
    o.mode = mode;
    o.repeaters = mode == AmdDpiaLttprMode::None ? 0 : 1;
    o.fec_ready = false;
    o.downspread = false;
    AmdDpiaTrainingOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr2, 4}, o, &out) == S::Ok && out.result == Res::Success && out.hops_trained == 1);
    CHECK(fw.log.empty());   // no SET_CONFIG and no TPS notices
    const auto p0 = link.sink.writes_to(0x102);
    CHECK(p0.size() == 3 && p0[0][0] == 0x21 && p0[1][0] == 0x07 && p0[2][0] == 0x00);   // each pattern written once
    CHECK(link.sink.writes_to(0x120).empty() && link.sink.writes_to(0x107)[0][0] == 0);
    const auto m = link.sink.writes_to(0xF0003);
    CHECK(mode == AmdDpiaLttprMode::None ? m.empty() : (m.size() == 1 && m[0][0] == 0x55));
    // the sink's interval byte 0x02: CR and EQ both wait 8 ms, no clock-sync extension; then 5 ms
    std::vector<uint64_t> waits = {8000, 8000, 8000, 8000, 5000};
    CHECK(time.delays == waits);
  }
}

// --- DMUB transport ----------------------------------------------------------------------------------------------------------------

struct Rig : IAmdDisplayDmubOutboxSink {
  RegisterModel mmio{"dcn", 0x100000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  FakeAmdDisplayDmub fake;
  AmdDisplayDmub dmub;
  std::vector<uint8_t> file;
  AmdDisplayDmubImage image;
  AmdDisplayDmubLayout layout;
  std::vector<uint8_t> memory;
  std::vector<uint8_t> vbios = std::vector<uint8_t>(0x800, 0xAB);
  DmubStartParams params;
  uint8_t* mailbox = nullptr;
  bool started = false;
  uint32_t outbox_wptr = 0;
  std::vector<std::vector<uint8_t>> delivered;
  std::vector<std::vector<uint8_t>> commands;

  explicit Rig(AmdDisplayIdentity id)
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), fake(mmio, map),
        dmub(map, time, id.version) {
    file = fake_dmub_file({});
    if (amd_display_parse_dmub_image(ConstByteView(file.data(), file.size()), &image) != AmdDisplayDmubImageError::Ok) printf("rig: bad image\n");
    if (!amd_display_dmub_layout(image, uint32_t(vbios.size()), &layout)) printf("rig: bad layout\n");
    memory.assign(layout.total_bytes, 0);
    uint64_t cc = 0;
    if (map.offset(R::CcDcPipeDis, 0, &cc)) mmio.poke(cc, map.field(Fd::CcDcPipeDis_DcDmcubEnable).mask());
    fake.install();
    mailbox = memory.data() + layout.window[uint32_t(DmubWindow::Mailbox)].offset;
    fake.mailbox = mailbox;
    params.image = &image;
    params.layout = &layout;
    params.memory = ByteView(memory.data(), memory.size());
    params.gpu_address = 0x0000008000100000ull;
    params.vbios = ConstByteView(vbios.data(), vbios.size());
    started = dmub.start(params) == DmubStatus::Ok;
  }
  void deliver(ConstByteView slot) override {
    std::vector<uint8_t> copy(64);
    for (uint32_t i = 0; i < 64; ++i) copy[i] = slot[i];
    delivered.push_back(copy);
  }
  // The firmware writes a notification into outbox1.
  void notify(const uint8_t* slot) {
    uint8_t* outbox = mailbox + 8192;
    memcpy(outbox + outbox_wptr, slot, 64);
    outbox_wptr = (outbox_wptr + 64) & 8191;
    mmio.poke(fake.at(R::DmcubOutboxWptr, 1), outbox_wptr);
  }
};

AmdDisplayIdentity dcn35() { return amd_display_identify_by_ip(3, 5, 0, uint16_t(AmdGpuFamily::Gc1150), 1, 0x1900); }

void test_transport() {
  Rig rig(dcn35());
  CHECK(rig.started);
  AmdDisplayDpiaDmub dpia(rig.dmub, rig.time, rig);

  // immediate ACK
  rig.fake.on_command = [&](uint8_t* slot) {
    rig.commands.emplace_back(slot, slot + 64);
    set_finished(slot);
    slot[7] = 1;
  };
  SC status = SC::Pending;
  CHECK(dpia.set_config(2, kDpiaSetConfigSetVspe, 0x0A, &status) && status == SC::Ack);
  CHECK(rig.commands.size() == 1 && le32(rig.commands[0].data()) == header(77, 1, 4) && rig.commands[0][4] == 0x19 && rig.commands[0][5] == 0x0A &&
        rig.commands[0][6] == 2);
  // immediate RX timeout: delivered, not an ACK
  rig.fake.on_command = [&](uint8_t* slot) {
    set_finished(slot);
    slot[7] = 2;
  };
  CHECK(dpia.set_config(2, kDpiaSetConfigSetLink, 1, &status) && status == SC::RxTimeout);

  // pending: the reply comes through outbox1 behind an HPD notification and another DPIA's reply, which go to the sink
  rig.fake.on_command = [&](uint8_t*) {
    uint8_t hpd[64] = {2, 0, 0, 0, 1, 0, 1};
    uint8_t other[64] = {3, 0, 0, 0, 5, 1};
    uint8_t mine[64] = {3, 0, 0, 0, 2, 3};
    rig.notify(hpd);
    rig.notify(other);
    rig.notify(mine);
  };
  CHECK(dpia.set_config(2, kDpiaSetConfigSetTraining, 0xFF, &status) && status == SC::UnknownError);
  CHECK(rig.delivered.size() == 2 && rig.delivered[0][0] == 2 && rig.delivered[1][0] == 3 && rig.delivered[1][4] == 5);

  // the request form, its reply arriving after a while
  rig.delivered.clear();
  AmdDisplayDpiaDmubOptions request_form;
  request_form.set_config_request = true;
  AmdDisplayDpiaDmub dpia2(rig.dmub, rig.time, rig, request_form);
  rig.fake.on_command = [&](uint8_t* slot) {
    rig.commands.emplace_back(slot, slot + 64);
    rig.time.at(1000, [&] {
      uint8_t mine[64] = {3, 0, 0, 0, 2, 1};
      rig.notify(mine);
    });
  };
  const uint64_t before = rig.time.now_us();
  CHECK(dpia2.set_config(2, kDpiaSetConfigSetTraining, 0x07, &status) && status == SC::Ack);
  CHECK(rig.time.now_us() - before >= 1000 && rig.delivered.empty());
  CHECK(le32(rig.commands.back().data()) == header(77, 4, 8) && rig.commands.back()[4] == 2 && rig.commands.back()[6] == 0x18 &&
        le32(rig.commands.back().data() + 8) == 7);
  // no reply at all: false after the timeout
  rig.fake.on_command = nullptr;
  const uint64_t start = rig.time.now_us();
  CHECK(!dpia.set_config(2, kDpiaSetConfigSetTraining, 0x07, &status));
  CHECK(rig.time.now_us() - start >= 100'000);

  // HPD query, DIG control, MST slots, TPS notice, HPD interrupt enable
  rig.fake.on_command = [&](uint8_t* slot) {
    rig.commands.emplace_back(slot, slot + 64);
    set_finished(slot);
    if (slot[0] == 82) slot[5] = 1;
    if (slot[0] == 77 && slot[1] == 2) {
      slot[6] = slot[4] > 40 ? 3 : 0;
      slot[7] = 40;
    }
  };
  bool connected = false;
  CHECK(dpia.query_hpd(3, &connected) == S::Ok && connected);
  CHECK(rig.commands.back()[0] == 82 && rig.commands.back()[4] == 3 && le32(rig.commands.back().data() + 8) == 1);
  uint8_t in_use = 0;
  CHECK(dpia.mst_alloc_slots(3, 20, &in_use) == S::Ok);
  CHECK(dpia.mst_alloc_slots(3, 50, &in_use) == S::Failed && in_use == 40);
  CHECK(dpia.mst_alloc_slots(3, 64, &in_use) == S::BadArgument);
  AmdDpiaDigControl d;
  d.rate_code = 0x1E;
  CHECK(dpia.dig_control(d) == S::Ok && rig.commands.back()[0] == 77 && rig.commands.back()[1] == 0 && le32(rig.commands.back().data() + 8) == 81000);
  d.rate_code = 2;
  CHECK(dpia.dig_control(d) == S::BadArgument);
  CHECK(dpia.tps_notification(3, 2) && rig.commands.back()[1] == 3 && rig.commands.back()[5] == 2);
  CHECK(dpia.hpd_int_enable(true) == S::Ok && rig.commands.back()[0] == 86);
  // an AUX error answer or a firmware that never finishes the query
  rig.fake.on_command = [&](uint8_t* slot) {
    set_finished(slot);
    slot[12] = 3;
  };
  CHECK(dpia.query_hpd(3, &connected) == S::Failed);
  rig.fake.on_command = nullptr;
  CHECK(dpia.query_hpd(3, &connected) == S::Failed && dpia.mst_alloc_slots(3, 1, &in_use) == S::Failed);
  // a firmware that stopped consuming: every command fails
  rig.fake.consume = false;
  CHECK(!dpia.set_config(2, kDpiaSetConfigSetLink, 1, &status) && !dpia.tps_notification(3, 1));
  CHECK(dpia.dig_control(AmdDpiaDigControl{AmdDpiaDigAction::Enable, 0, false, 4, 0x14, 1, 0, false}) == S::Failed);
  CHECK(dpia.hpd_int_enable(false) == S::Failed);
}

// The DMUB transport under the trainer: a whole non-transparent training through the ring.
void test_training_through_dmub() {
  Rig rig(dcn35());
  CHECK(rig.started);
  AmdDisplayDpiaDmub dpia(rig.dmub, rig.time, rig);
  uint32_t set_configs = 0, tps = 0;
  rig.fake.on_command = [&](uint8_t* slot) {
    if (slot[0] == 77 && slot[1] == 1) {
      ++set_configs;
      set_finished(slot);
      slot[7] = 1;
    }
    if (slot[0] == 77 && slot[1] == 3) ++tps;
  };
  LinkModel link(2);
  AmdDisplayDpiaTrainer trainer(link.sink, dpia, rig.time);
  AmdDpiaTrainingOptions o;
  o.instance = 4;
  o.repeaters = 1;
  AmdDpiaTrainingOutcome out;
  CHECK(trainer.train({kAmdDisplayHbr2, 2}, o, &out) == S::Ok && out.result == Res::Success);
  // SET_LINK, UFP done, TPS1 stage, VSPE x2 (CR), TPS4 stage, VSPE x2 (EQ), DPRX done; two TPS notices
  CHECK(set_configs == 9 && tps == 2);
}

// The DPIA's DPCD through DP_AUX_ACCESS and the outbox1 AUX reply.
void test_dpia_aux() {
  Rig rig(dcn35());
  CHECK(rig.started);
  std::vector<uint8_t> dpcd(0x100000, 0);
  for (uint32_t i = 0; i < 32; ++i) dpcd[i] = uint8_t(0xA0 + i);
  std::vector<uint8_t> replies;   // reply codes to give before the real one (0xFF: no reply at all)
  uint8_t result_code = 0;
  uint32_t short_reply = 0;       // non-zero: a read gets at most this many bytes
  uint32_t accesses = 0;
  std::vector<std::vector<uint8_t>> seen;
  rig.fake.on_command = [&](uint8_t* slot) {
    if (slot[0] != 70) return;
    ++accesses;
    seen.emplace_back(slot, slot + 64);
    uint8_t code = 0;
    if (!replies.empty()) {
      code = replies.front();
      replies.erase(replies.begin());
      if (code == 0xFF) return;
    }
    const uint8_t action = slot[17];
    const uint8_t length = slot[18];
    const uint32_t address = le32(slot + 20);
    uint8_t reply[64] = {};
    reply[0] = 1;
    reply[8] = slot[4];
    reply[9] = result_code;
    reply[0xC] = code;
    if (code == 0 && result_code == 0) {
      if (action == 0x90) {
        const uint32_t n = short_reply != 0 && short_reply < length ? short_reply : length;
        reply[0xD] = uint8_t(n);
        for (uint32_t i = 0; i < n; ++i) reply[0x10 + i] = dpcd[address + i];
      } else {
        for (uint32_t i = 0; i < length; ++i) dpcd[address + i] = slot[24 + i];
      }
    }
    // another DPIA's reply first: it goes to the sink
    uint8_t other[64] = {};
    other[0] = 1;
    other[8] = uint8_t(slot[4] + 1);
    rig.notify(other);
    rig.notify(reply);
  };
  AmdDisplayDpiaAux aux(rig.dmub, rig.time, rig, 2);
  uint8_t buf[20] = {};
  CHECK(aux.dpcd_read(0, ByteView(buf, 20)));
  CHECK(buf[0] == 0xA0 && buf[15] == 0xAF && buf[16] == 0xB0 && buf[19] == 0xB3 && accesses == 2);
  CHECK(seen[0][4] == 2 && le32(seen[0].data() + 12) == 1 && seen[0][17] == 0x90 && seen[0][18] == 16 && le32(seen[1].data() + 20) == 16 &&
        seen[1][18] == 4);
  CHECK(rig.delivered.size() == 2 && rig.delivered[0][8] == 3);
  const uint8_t w[3] = {1, 2, 3};
  CHECK(aux.dpcd_write(0xE0030, ConstByteView(w, 3)) && dpcd[0xE0030] == 1 && dpcd[0xE0032] == 3 && seen.back()[17] == 0x80);
  // a short reply: the read carries on from where it ended
  short_reply = 3;
  accesses = 0;
  CHECK(aux.dpcd_read(4, ByteView(buf, 8)) && buf[0] == 0xA4 && buf[7] == 0xAB && accesses == 3);
  short_reply = 0;
  // two defers, 4 ms apart, then the answer
  replies = {2, 2};
  uint64_t t = rig.time.now_us();
  CHECK(aux.dpcd_read(0, ByteView(buf, 1)) && buf[0] == 0xA0 && rig.time.now_us() - t >= 8000);
  // defers for ever: at least seven and 50 ms, then Timeout
  replies.assign(40, 2);
  accesses = 0;
  t = rig.time.now_us();
  CHECK(aux.native(false, 0, ByteView(buf, 1), ConstByteView()) == S::Timeout && accesses >= 7 && rig.time.now_us() - t >= 50'000);
  // NACK fails at once; an unknown reply code twice more, then fails
  replies = {1};
  accesses = 0;
  CHECK(aux.native(false, 0, ByteView(buf, 1), ConstByteView()) == S::Failed && accesses == 1);
  replies = {5, 5, 5};
  accesses = 0;
  CHECK(aux.native(false, 0, ByteView(buf, 1), ConstByteView()) == S::Failed && accesses == 3);
  // the firmware's results: a gone sink fails at once, its timeout is retried three times, an invalid reply twice
  replies.clear();
  result_code = 4;
  accesses = 0;
  CHECK(aux.native(false, 0, ByteView(buf, 1), ConstByteView()) == S::Failed && accesses == 1);
  result_code = 3;
  accesses = 0;
  CHECK(aux.native(false, 0, ByteView(buf, 1), ConstByteView()) == S::Timeout && accesses == 4);
  result_code = 2;
  accesses = 0;
  CHECK(aux.native(false, 0, ByteView(buf, 1), ConstByteView()) == S::Failed && accesses == 3);
  result_code = 0;
  // no reply at all: four tries of the reply timeout each
  replies.assign(4, 0xFF);
  accesses = 0;
  t = rig.time.now_us();
  CHECK(aux.native(false, 0, ByteView(buf, 1), ConstByteView()) == S::Timeout && accesses == 4 && rig.time.now_us() - t >= 400'000);
  replies.assign(1, 0xFF);   // one lost reply is retried
  CHECK(aux.dpcd_read(1, ByteView(buf, 1)) && buf[0] == 0xA1);
  // the address range
  CHECK(aux.native(false, 0xFFFFF, ByteView(buf, 2), ConstByteView()) == S::BadArgument);
  CHECK(aux.native(true, 0x100000, ByteView(), ConstByteView(w, 1)) == S::BadArgument);
  // a firmware that stopped
  rig.fake.consume = false;
  CHECK(!aux.dpcd_read(0, ByteView(buf, 1)));
}

}  // namespace

int main() {
  test_commands();
  test_notifications();
  test_bandwidth();
  test_validation();
  test_training_non_transparent();
  test_training_failures();
  test_training_transparent();
  test_transport();
  test_training_through_dmub();
  test_dpia_aux();
  if (g_failed != 0) {
    printf("AmdDisplayDpiaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDpiaTest: passed\n");
  return 0;
}
