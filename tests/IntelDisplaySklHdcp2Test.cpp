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

// HDCP 2.2 / 2.3 (document 12.14.3) against the firmware and receiver models of FakeIntelDisplaySklHdcp2.hpp and a cipher register
// model (HDCP2_CTL -> HDCP2_STATUS encrypting, the MST stream selects -> HDCP2_STREAM_STATUS): the port ids, RxInfo, availability, the
// full sequence over DP and HDMI with every relayed byte checked by the firmware model, the stored-km path, the locality retries, the
// 200 ms SKE wait, line rekeying, repeaters (receiver ID list, seq_num_V rules, the fixed 155-byte id field, Ack, stream management with
// seq_num_M), MST streams with the type check per version, each refusal and time-out with Close session and three attempts, the link
// check with the topology re-run and the reauthentication, the disable, and the ME and GSC transports (header, pending resends).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklHdcp2.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdcp2.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeHdcp2DpRx;
using drivertest::FakeHdcp2Firmware;
using drivertest::FakeHdcp2HdmiRx;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0, Stepping stepping = step('B', 0)) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.stepping = stepping;
  info.pipe_mask = 0xF;
  info.transcoder_mask = version >= 14 ? 0x0F : 0x1F;
  info.port_mask = 0x1FF;
  info.has_hdcp = true;
  return info;
}

using V = std::vector<uint8_t>;
using W = std::vector<uint32_t>;

// The cipher of one unit and the stream selects.
struct Bench {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  uint32_t base;
  DisplayInfo info;
  FakeHdcp2Firmware fw;
  IntelDisplaySklHdcp2 hdcp;
  bool encrypt_stuck = false, decrypt_stuck = false, stream_stuck = false;
  uint64_t encrypt_request_us = 0;

  Bench(const DisplayInfo& i, uint32_t unit_base) : base(unit_base), info(i), fw(r, unit_base, i.version), hdcp(r, time, info, &fw) {
    r.define(base + hdcpreg::kCtl2).on_write([this](uint64_t v) {
      if (v & hdcpreg::kCtl2LinkEncryptionRequest) {
        encrypt_request_us = time.now_us();
        if (!encrypt_stuck) r.poke_bits(base + hdcpreg::kStatus2, hdcpreg::kStatus2LinkEncrypting);
      } else if (!decrypt_stuck) {
        r.poke_bits(base + hdcpreg::kStatus2, 0, hdcpreg::kStatus2LinkEncrypting);
      }
    });
    for (uint8_t t = 0; t < 4; ++t) {
      r.define(0x60400u + 0x1000u * t).on_write([this, t](uint64_t v) {
        if (stream_stuck) return;
        const uint32_t ss = info.version >= 12 ? 0x66400u + 0x100u * t + 0xC0 : (t == 0 ? 0x668C0u : 0x665C0u + 0x100u * (t - 1));
        r.poke_bits(ss, (v & hdcpreg::kDdiFuncHdcpSelect) ? hdcpreg::kStreamStatus2Encrypted : 0,
                    (v & hdcpreg::kDdiFuncHdcpSelect) ? 0 : hdcpreg::kStreamStatus2Encrypted);
      });
    }
  }
};

Hdcp2Link link_of(uint8_t port, uint8_t transcoder, bool hdmi = false, uint8_t type = 0) {
  Hdcp2Link l;
  l.port = port, l.transcoder = transcoder, l.hdmi = hdmi, l.content_type = type;
  return l;
}

V bytes(const std::vector<uint8_t>& v, size_t from, size_t n) { return V(v.begin() + from, v.begin() + from + n); }

// ------------------------------------------------------------------ tables
void test_tables() {
  const DisplayInfo kbl = info_of(Platform::KabyLake, 9), tgl = info_of(Platform::TigerLake, 12);
  Hdcp2PortId id;
  CHECK(hdcp2_port_id(kbl, kPortA, 0, &id) && id.type == 1 && id.physical_port == 7 && id.transcoder == 0);
  CHECK(hdcp2_port_id(kbl, kPortB, 0, &id) && id.physical_port == 1);
  CHECK(hdcp2_port_id(kbl, kPortF, 0, &id) && id.physical_port == 5);
  CHECK(!hdcp2_port_id(kbl, kPortG, 0, &id));
  CHECK(hdcp2_port_id(tgl, kPortB, kTranscoderC, &id) && id.physical_port == 0 && id.transcoder == 0x12);
  CHECK(!hdcp2_port_id(tgl, kPortB, kTranscoderEdp, &id));
  const uint8_t ri[2] = {0x0A, 0x3F};   // depth 5, 3 devices, both exceeded, both downstream flags
  const Hdcp2RxInfo i = hdcp2_rx_info(ri);
  CHECK(i.depth == 5 && i.device_count == 3 && i.max_devices_exceeded && i.max_cascade_exceeded && i.hdcp20_repeater_downstream &&
        i.hdcp1_device_downstream);
  const uint8_t ri2[2] = {0x01, 0xF0};
  const Hdcp2RxInfo j = hdcp2_rx_info(ri2);
  CHECK(j.depth == 0 && j.device_count == 31 && !j.max_devices_exceeded && !j.hdcp1_device_downstream);

  // Availability: firmware missing or not ready, Skylake, eDP.
  Bench b(tgl, 0x66400);
  FakeHdcp2DpRx rx;
  IntelDisplaySklHdcp2DpSink sink(rx, b.time);
  b.fw.is_ready = false;
  CHECK(b.hdcp.enable(link_of(kPortB, kTranscoderA), sink) == HdcpStatus::NotAvailable && b.fw.commands.empty());
  b.fw.is_ready = true;
  IntelDisplaySklHdcp2 none(b.r, b.time, tgl, nullptr);
  CHECK(none.enable(link_of(kPortB, kTranscoderA), sink) == HdcpStatus::NotAvailable);
  IntelDisplaySklHdcp2 skl(b.r, b.time, info_of(Platform::Skylake, 9), &b.fw);
  CHECK(skl.enable(link_of(kPortB, 0), sink) == HdcpStatus::NotAvailable);
  Hdcp2Link edp = link_of(kPortA, kTranscoderA);
  edp.edp = true;
  CHECK(b.hdcp.enable(edp, sink) == HdcpStatus::NotAvailable);
  CHECK(b.hdcp.enable(link_of(kPortB, kTranscoderEdp), sink) == HdcpStatus::NoSuchUnit);
  CHECK(b.hdcp.enable(link_of(kPortB, kTranscoderA, true), sink) == HdcpStatus::BadMessage);   // an HDMI link with a DP sink
  CHECK(b.hdcp.enable(link_of(kPortB, kTranscoderA, false, 2), sink) == HdcpStatus::BadMessage);
  // The receiver: not HDCP 2.2 capable (no firmware command), or the DPCD read fails.
  rx.dpcd.dpcd[hdcp2dp::kRxCaps] = 1;
  CHECK(b.hdcp.enable(link_of(kPortB, kTranscoderA), sink) == HdcpStatus::NotCapable && b.fw.commands.empty());
  rx.dpcd.dpcd[hdcp2dp::kRxCaps] = 2;
  rx.dpcd.dpcd[hdcp2dp::kRxCaps + 2] = 0;
  CHECK(b.hdcp.enable(link_of(kPortB, kTranscoderA), sink) == HdcpStatus::NotCapable);
  rx.fail_reads = true;
  CHECK(b.hdcp.enable(link_of(kPortB, kTranscoderA), sink) == HdcpStatus::AuxFailed);
}

// ------------------------------------------------------------------ DP, receiver, no stored km
void test_dp_receiver() {
  Bench b(info_of(Platform::TigerLake, 12), 0x66400);
  FakeHdcp2DpRx rx;
  IntelDisplaySklHdcp2DpSink sink(rx, b.time);
  uint64_t ske_us = 0;
  rx.rx.on_receive = [&](uint8_t id) {
    if (id == hdcp2msg::kSkeSendEks) ske_us = b.time.now_us();
  };
  const Hdcp2Link link = link_of(kPortB, kTranscoderA, false, 1);
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok && b.hdcp.enabled(link));
  CHECK(b.fw.commands == (W{hdcp2fw::kInitiateSession, hdcp2fw::kVerifyReceiverCert, hdcp2fw::kAkeSendHPrime, hdcp2fw::kSendPairingInfo,
                            hdcp2fw::kInitLocalityCheck, hdcp2fw::kValidateLocality, hdcp2fw::kGetSessionKey, hdcp2fw::kEnableAuth}));
  CHECK(b.fw.bad_requests == 0 && b.fw.protocol == hdcp2fw::kProtocolDp && b.fw.enabled_type == 1);
  for (const auto& p : b.fw.ports) CHECK(p.type == 1 && p.physical == 0 && p.transcoder == 0x10);
  CHECK(b.fw.rx_caps_seen == hdcp2msg::kRxCapsCapable);
  // The messages at their DPCD offsets: AKE_Init (rtx, TxCaps), Ekpub(km), rn, Edkey(ks) + riv, the stream type.
  const auto& got = rx.rx.received;
  CHECK(got.size() == 4 && got[0].size() == 12 && got[0][1] == 0x10 && got[0][8] == 0x17 && got[0][9] == 0x02);
  CHECK(got[1].size() == 129 && got[1][0] == hdcp2msg::kAkeNoStoredKm && got[1][1] == 0xE0 && got[1][128] == 0x5F);
  CHECK(got[2] == (V{hdcp2msg::kLcInit, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77}));
  CHECK(got[3].size() == 25 && got[3][1] == 0xA0 && got[3][24] == 0xB7);
  CHECK(rx.dpcd.writes_to(hdcp2dp::kStreamType) == V{1});
  // The encryption: at least 200 ms after SKE; DP has no signalling bit.
  CHECK(b.encrypt_request_us >= ske_us + 200'000);
  CHECK((b.r.peek(0x664B0) & (1u << 31)) && (b.r.peek(0x664B4) & (1u << 20)));
  CHECK(b.r.writes_to(0x60400).empty());
  CHECK(b.fw.sessions_opened == 1 && b.fw.sessions_closed == 0);
  // Enabling again is a no-op.
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok && b.fw.sessions_opened == 1);

  // Link check: fine; the receiver asks for reauthentication: torn down (Close session) and authenticated again.
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::Ok && b.fw.sessions_opened == 1);
  rx.dpcd.dpcd[hdcp2dp::kRxStatus] = hdcp2dp::kRxStatusReauthRequest;
  rx.rx.on_receive = [&](uint8_t id) {
    if (id == hdcp2msg::kAkeInit) rx.dpcd.dpcd[hdcp2dp::kRxStatus] = 0;
  };
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::Ok && b.fw.sessions_closed == 1 && b.fw.sessions_opened == 2);
  rx.dpcd.dpcd[hdcp2dp::kRxStatus] = hdcp2dp::kRxStatusLinkFailure;
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::Ok && b.fw.sessions_opened == 3);
  // The encryption stopped.
  b.r.poke_bits(0x664B4, 0, 1u << 20);
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::Ok && b.fw.sessions_opened == 4 && (b.r.peek(0x664B4) & (1u << 20)));
  // An AUX failure in the check counts as a failed link; the reauthentication then fails too and the link stays off.
  rx.fail_reads = true;
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::AuxFailed && !b.hdcp.enabled(link));
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::NotEnabled);
  rx.fail_reads = false;

  // Disable: the encryption request cleared, encrypting gone, Close session.
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok);
  const uint32_t closed = b.fw.sessions_closed;
  CHECK(b.hdcp.disable(link) == HdcpStatus::Ok && !b.hdcp.enabled(link) && b.fw.sessions_closed == closed + 1);
  CHECK(!(b.r.peek(0x664B0) & (1u << 31)) && !(b.r.peek(0x664B4) & (1u << 20)));
  CHECK(b.hdcp.disable(link) == HdcpStatus::NotEnabled);
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok);
  b.decrypt_stuck = true;
  CHECK(b.hdcp.disable(link) == HdcpStatus::DisableTimeout && !b.hdcp.enabled(link));
}

// ------------------------------------------------------------------ stored km, locality retries
void test_stored_and_locality() {
  Bench b(info_of(Platform::AlderLakeP, 13), 0x66500);
  FakeHdcp2DpRx rx;
  IntelDisplaySklHdcp2DpSink sink(rx, b.time);
  b.fw.km_stored = true;
  rx.rx.bad_l_primes = 2;   // two wrong L', the third right
  const Hdcp2Link link = link_of(kPortB, kTranscoderB);
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok);
  CHECK(b.fw.count(hdcp2fw::kSendPairingInfo) == 0 && b.fw.count(hdcp2fw::kInitLocalityCheck) == 3 &&
        b.fw.count(hdcp2fw::kValidateLocality) == 3 && b.fw.sessions_opened == 1);
  CHECK(rx.rx.received[1].size() == 33 && rx.rx.received[1][0] == hdcp2msg::kAkeStoredKm && rx.rx.received[1][1] == 0xC0 &&
        rx.rx.received[1][32] == 0xDF);
  CHECK(rx.dpcd.dpcd[hdcp2dp::kEkhKmWrite] == 0xC0 && rx.dpcd.dpcd[hdcp2dp::kM + 15] == 0xDF);
  for (const auto& p : b.fw.ports) CHECK(p.transcoder == 0x11);
  CHECK(b.hdcp.disable(link) == HdcpStatus::Ok);

  // Three wrong L' every time: each attempt fails its locality check, Close session in between, three attempts.
  Bench c(info_of(Platform::TigerLake, 12), 0x66400);
  FakeHdcp2DpRx rx2;
  IntelDisplaySklHdcp2DpSink sink2(rx2, c.time);
  rx2.rx.bad_l_primes = 3;
  CHECK(c.hdcp.enable(link_of(kPortB, kTranscoderA), sink2) == HdcpStatus::FirmwareFailed);
  CHECK(c.fw.sessions_opened == 3 && c.fw.sessions_closed == 3 && c.fw.count(hdcp2fw::kInitLocalityCheck) == 9);
  CHECK(c.fw.count(hdcp2fw::kGetSessionKey) == 0 && !c.hdcp.enabled(link_of(kPortB, kTranscoderA)));
}

// ------------------------------------------------------------------ refusals and time-outs
void test_failures() {
  struct Case {
    const char* name;
    void (*setup)(Bench&, FakeHdcp2DpRx&);
    HdcpStatus want;
    uint32_t opened;
  };
  const Case cases[] = {
      // DP has no availability bit for the certificate: the stale DPCD bytes are read and the firmware refuses them.
      {"no cert", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.no_cert = true; }, HdcpStatus::FirmwareFailed, 3},
      {"no H'", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.no_h_prime = true; }, HdcpStatus::Timeout, 3},
      {"wrong H'", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.bad_h_prime = true; }, HdcpStatus::FirmwareFailed, 3},
      {"no pairing", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.no_pairing = true; }, HdcpStatus::Timeout, 3},
      {"revoked", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.receiver_id0 = 0x77; }, HdcpStatus::Revoked, 3},
      {"RxCaps version", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.caps_version = 1; }, HdcpStatus::NotCapable, 3},
      {"transport", [](Bench& b, FakeHdcp2DpRx&) { b.fw.transport_fails = true; }, HdcpStatus::FirmwareFailed, 0},
      {"reply id", [](Bench& b, FakeHdcp2DpRx&) { b.fw.wrong_reply_id = true; }, HdcpStatus::BadMessage, 3},
      {"short reply", [](Bench& b, FakeHdcp2DpRx&) { b.fw.short_reply = hdcp2fw::kGetSessionKey; }, HdcpStatus::BadMessage, 3},
      {"cert verify", [](Bench& b, FakeHdcp2DpRx&) { b.fw.fail_command = hdcp2fw::kVerifyReceiverCert, b.fw.fail_count = 9; },
       HdcpStatus::FirmwareFailed, 3},
      {"enable auth", [](Bench& b, FakeHdcp2DpRx&) { b.fw.fail_command = hdcp2fw::kEnableAuth, b.fw.fail_count = 9; },
       HdcpStatus::FirmwareFailed, 3},
      {"not authenticated", [](Bench& b, FakeHdcp2DpRx&) { b.fw.never_authenticates = true; }, HdcpStatus::NotAuthenticated, 3},
      {"encryption", [](Bench& b, FakeHdcp2DpRx&) { b.encrypt_stuck = true; }, HdcpStatus::EncryptTimeout, 3},
      {"AUX write", [](Bench&, FakeHdcp2DpRx& rx) { rx.fail_writes = true; }, HdcpStatus::AuxFailed, 3},
      {"dead", [](Bench& b, FakeHdcp2DpRx&) { b.r.set_dead(true); }, HdcpStatus::DeviceNotAnswering, 3},
  };
  for (const Case& c : cases) {
    Bench b(info_of(Platform::TigerLake, 12), 0x66400);
    FakeHdcp2DpRx rx;
    IntelDisplaySklHdcp2DpSink sink(rx, b.time);
    c.setup(b, rx);
    const HdcpKsv revoked[1] = {{0x77, 0x01, 0x02, 0x03, 0x04}};
    Hdcp2Link link = link_of(kPortB, kTranscoderA);
    link.revoked = ArrayView<const HdcpKsv>(revoked);
    const HdcpStatus s = b.hdcp.enable(link, sink);
    if (s != c.want || b.fw.sessions_opened != c.opened || b.fw.sessions_closed != b.fw.sessions_opened || b.hdcp.enabled(link)) {
      printf("case %s: status %s, opened %u closed %u\n", c.name, hdcp_status_name(s), b.fw.sessions_opened, b.fw.sessions_closed);
      CHECK(false);
    }
    // After a failure nothing stays on.
    if (!b.encrypt_stuck) CHECK(!(b.r.peek(0x664B0) & (1u << 31)));
  }
  // A firmware hiccup in one attempt only: the second attempt succeeds.
  Bench b(info_of(Platform::TigerLake, 12), 0x66400);
  FakeHdcp2DpRx rx;
  IntelDisplaySklHdcp2DpSink sink(rx, b.time);
  b.fw.fail_command = hdcp2fw::kGetSessionKey, b.fw.fail_count = 1;
  CHECK(b.hdcp.enable(link_of(kPortB, kTranscoderA), sink) == HdcpStatus::Ok && b.fw.sessions_opened == 2 && b.fw.sessions_closed == 1);
}

// ------------------------------------------------------------------ repeaters over DP
void test_dp_repeater() {
  Bench b(info_of(Platform::TigerLake, 12), 0x66400);
  FakeHdcp2DpRx rx;
  IntelDisplaySklHdcp2DpSink sink(rx, b.time);
  rx.rx.repeater = true;
  rx.rx.devices = {{0x11, 0x12, 0x13, 0x14, 0x15}, {0x21, 0x22, 0x23, 0x24, 0x25}};
  rx.rx.depth = 2;
  const Hdcp2Link link = link_of(kPortB, kTranscoderA);
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok);
  CHECK(b.fw.commands == (W{hdcp2fw::kInitiateSession, hdcp2fw::kVerifyReceiverCert, hdcp2fw::kAkeSendHPrime, hdcp2fw::kSendPairingInfo,
                            hdcp2fw::kInitLocalityCheck, hdcp2fw::kValidateLocality, hdcp2fw::kGetSessionKey, hdcp2fw::kVerifyRepeater,
                            hdcp2fw::kRepeaterAuthStreamRequest, hdcp2fw::kEnableAuth}));
  // Verify repeater: RxInfo (depth 2, 2 devices), seq_num_V 0, V', the ids, then zeros to 155 bytes.
  const V& vr = b.fw.repeater_request;
  CHECK(vr.size() == 176 && vr[0] == 0x04 && vr[1] == 0x20 && vr[2] == 0 && vr[4] == 0 && vr[5] == 0x56 && vr[20] == (0x56 ^ 15));
  CHECK(bytes(vr, 21, 10) == (V{0x11, 0x12, 0x13, 0x14, 0x15, 0x21, 0x22, 0x23, 0x24, 0x25}) && vr[31] == 0 && vr[175] == 0);
  // Ack with V; Stream_Manage with seq_num_M 0, k 1, {0, type 0}; the firmware gets seq_num_M, M', k and the entries.
  const auto& got = rx.rx.received;
  CHECK(got[4].size() == 17 && got[4][0] == hdcp2msg::kRepeaterAuthSendAck && got[4][1] == 0x5A && got[4][16] == 0x69);
  CHECK(got[5] == (V{hdcp2msg::kRepeaterAuthStreamManage, 0, 0, 0, 0, 1, 0, 0}));
  CHECK(rx.dpcd.dpcd[hdcp2dp::kK + 1] == 1);
  const V& sr = b.fw.stream_requests.at(0);
  CHECK(sr.size() == 39 && sr[0] == 0 && sr[2] == 0 && sr[3] == 0 && sr[34] == 31 && sr[35] == 0 && sr[36] == 1 && sr[37] == 0 &&
        sr[38] == 0);
  CHECK(b.hdcp.seq_num_m(link) == 1);

  // A topology change (READY with the next seq_num_V): only the repeater step again, seq_num_M counting on.
  rx.rx.seq_num_v = 1;
  rx.rx.devices.push_back({0x31, 0x32, 0x33, 0x34, 0x35});
  rx.rx.topology_change();
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::Ok && b.fw.sessions_opened == 1 && b.fw.count(hdcp2fw::kVerifyRepeater) == 2);
  CHECK(b.hdcp.seq_num_m(link) == 2 && b.fw.stream_requests.at(1)[2] == 1);
  // seq_num_V going backwards: wrapped, so a full reauthentication (the new AKE restarts seq_num_V at 0).
  rx.rx.seq_num_v = 0;
  rx.rx.topology_change();
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::Ok && b.fw.sessions_opened == 2 && b.hdcp.seq_num_m(link) == 1);
  CHECK(b.hdcp.disable(link) == HdcpStatus::Ok);

  struct Case {
    const char* name;
    void (*setup)(Bench&, FakeHdcp2DpRx&);
    HdcpStatus want;
    uint8_t type;
  };
  const Case cases[] = {
      {"first seq_num_V not 0", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.seq_num_v = 5; }, HdcpStatus::SeqNumWrapped, 0},
      {"devices exceeded", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.rx_info_flags = 1u << 3; }, HdcpStatus::TopologyExceeded, 0},
      {"cascade exceeded", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.rx_info_flags = 1u << 2; }, HdcpStatus::TopologyExceeded, 0},
      {"revoked device", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.devices[1][0] = 0x77; }, HdcpStatus::Revoked, 0},
      {"type 1 refused", [](Bench& b, FakeHdcp2DpRx&) { b.fw.type1_supported = false; }, HdcpStatus::StreamTypeRefused, 1},
      {"no stream ready", [](Bench&, FakeHdcp2DpRx& rx) { rx.rx.no_stream_ready = true; }, HdcpStatus::FirmwareFailed, 0},
      {"stream request", [](Bench& b, FakeHdcp2DpRx&) { b.fw.fail_command = hdcp2fw::kRepeaterAuthStreamRequest, b.fw.fail_count = 9; },
       HdcpStatus::FirmwareFailed, 0},
      {"V'", [](Bench& b, FakeHdcp2DpRx&) { b.fw.fail_command = hdcp2fw::kVerifyRepeater, b.fw.fail_count = 9; },
       HdcpStatus::FirmwareFailed, 0},
  };
  for (const Case& c : cases) {
    Bench e(info_of(Platform::TigerLake, 12), 0x66400);
    FakeHdcp2DpRx r2;
    IntelDisplaySklHdcp2DpSink s2(r2, e.time);
    r2.rx.repeater = true;
    r2.rx.devices = {{0x11, 0x12, 0x13, 0x14, 0x15}, {0x21, 0x22, 0x23, 0x24, 0x25}};
    c.setup(e, r2);
    const HdcpKsv revoked[1] = {{0x77, 0x22, 0x23, 0x24, 0x25}};
    Hdcp2Link l = link_of(kPortB, kTranscoderA, false, c.type);
    l.revoked = ArrayView<const HdcpKsv>(revoked);
    const HdcpStatus s = e.hdcp.enable(l, s2);
    // A missing Stream_Ready leaves M' as the stale bytes in the DPCD: the firmware refuses them.
    if (s != c.want || e.fw.sessions_opened != 3 || e.fw.sessions_closed != 3 || e.fw.count(hdcp2fw::kEnableAuth) != 0) {
      printf("repeater case %s: %s\n", c.name, hdcp_status_name(s));
      CHECK(false);
    }
  }
  // An empty receiver-ID-list wait times out after 3 s.
  Bench f(info_of(Platform::TigerLake, 12), 0x66400);
  FakeHdcp2DpRx r3;
  IntelDisplaySklHdcp2DpSink s3(r3, f.time);
  r3.rx.repeater = true;
  r3.rx.no_list = true;   // the list never comes
  const uint64_t t0 = f.time.now_us();
  CHECK(f.hdcp.enable(link_of(kPortB, kTranscoderA), s3) == HdcpStatus::Timeout);
  CHECK(f.time.now_us() - t0 >= 9'000'000 && f.fw.sessions_closed == 3);
}

// ------------------------------------------------------------------ HDMI
void test_hdmi() {
  // Meteor Lake 14.00 D0: line rekeying off through CHICKEN_TRANS bit 0; signalling bit 9.
  Bench b(info_of(Platform::MeteorLake, 14, 0, step('D', 0)), 0x66400);
  FakeHdcp2HdmiRx rx;
  IntelDisplaySklHdcp2HdmiSink sink(rx, b.time);
  uint64_t ske_us = 0, signalling_us = 0;
  rx.rx.on_receive = [&](uint8_t id) {
    if (id == hdcp2msg::kSkeSendEks) ske_us = b.time.now_us();
  };
  b.r.define(0x60400).on_write([&](uint64_t v) {
    if (v & hdcpreg::kDdiFuncHdcpSignalling) signalling_us = b.time.now_us();
  });
  const Hdcp2Link link = link_of(kPortB, kTranscoderA, true, 1);
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok);
  CHECK(b.fw.protocol == hdcp2fw::kProtocolHdmi && b.fw.enabled_type == 1 && b.fw.bad_requests == 0);
  CHECK(b.r.peek(0x604E0) & 1u);
  CHECK((b.r.peek(0x60400) & (1u << 9)) && signalling_us >= ske_us + 200'000 && b.encrypt_request_us >= signalling_us);
  CHECK(rx.rx.received.size() == 4 && rx.rx.received[0].size() == 12);
  // Reauthentication request in RxStatus bit 11.
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::Ok && b.fw.sessions_opened == 1);
  rx.reauth = true;
  rx.rx.on_receive = [&](uint8_t id) {
    if (id == hdcp2msg::kAkeInit) rx.reauth = false;
  };
  CHECK(b.hdcp.check_link(link, sink) == HdcpStatus::Ok && b.fw.sessions_opened == 2);
  // Disable: signalling off.
  CHECK(b.hdcp.disable(link) == HdcpStatus::Ok && !(b.r.peek(0x60400) & (1u << 9)));

  // A truncated certificate: the size in RxStatus does not match.
  Bench c(info_of(Platform::TigerLake, 12), 0x66400);
  FakeHdcp2HdmiRx r2;
  IntelDisplaySklHdcp2HdmiSink s2(r2, c.time);
  r2.rx.short_cert = true;
  CHECK(c.hdcp.enable(link_of(kPortB, kTranscoderA, true), s2) == HdcpStatus::BadMessage && c.fw.sessions_closed == 3);
  // No HDCP 2.2 in HDCP2Version.
  r2.version = 0;
  CHECK(c.hdcp.enable(link_of(kPortB, kTranscoderA, true), s2) == HdcpStatus::NotCapable);
  r2.version = hdcp2hdmi::kVersionHdcp22;
  r2.rx.short_cert = false;
  // A receiver that never answers AKE_Init: 100 ms per attempt.
  r2.rx.no_cert = true;
  CHECK(c.hdcp.enable(link_of(kPortB, kTranscoderA, true), s2) == HdcpStatus::Timeout);
  r2.rx.no_cert = false;
  r2.fail = true;
  CHECK(c.hdcp.enable(link_of(kPortB, kTranscoderA, true), s2) == HdcpStatus::AuxFailed);

  // An HDMI repeater: k is always 1 with stream id 0.
  Bench d(info_of(Platform::TigerLake, 12), 0x66400);
  FakeHdcp2HdmiRx r3;
  IntelDisplaySklHdcp2HdmiSink s3(r3, d.time);
  r3.rx.repeater = true;
  r3.rx.devices = {{0x41, 0x42, 0x43, 0x44, 0x45}};
  CHECK(d.hdcp.enable(link_of(kPortB, kTranscoderA, true), s3) == HdcpStatus::Ok);
  CHECK(r3.rx.received[5] == (V{hdcp2msg::kRepeaterAuthStreamManage, 0, 0, 0, 0, 1, 0, 0}) && d.hdcp.seq_num_m(link_of(kPortB, kTranscoderA, true)) == 1);
  // A topology change reported through RxStatus READY.
  r3.rx.seq_num_v = 1;
  r3.rx.topology_change();
  CHECK(d.hdcp.check_link(link_of(kPortB, kTranscoderA, true), s3) == HdcpStatus::Ok && d.fw.count(hdcp2fw::kVerifyRepeater) == 2 &&
        d.fw.sessions_opened == 1);
}

// ------------------------------------------------------------------ MST and the stream registers
void test_mst() {
  for (const uint8_t version : {12, 30}) {
    const DisplayInfo info = info_of(version == 30 ? Platform::PantherLake : Platform::TigerLake, version);
    for (const uint8_t type : {0, 1}) {
      Bench b(info, 0x66400);
      FakeHdcp2DpRx rx;
      IntelDisplaySklHdcp2DpSink sink(rx, b.time);
      rx.rx.repeater = true;
      rx.rx.devices = {{0x11, 0x12, 0x13, 0x14, 0x15}};
      const Hdcp2Stream streams[2] = {{kTranscoderA, 0, 1}, {kTranscoderB, 1, 2}};
      Hdcp2Link link = link_of(kPortB, kTranscoderA, false, type);
      link.mst = true;
      link.streams = ArrayView<const Hdcp2Stream>(streams);
      CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok);
      // k = 2 with the VC payload ids and the type.
      CHECK(rx.rx.received[5] == (V{hdcp2msg::kRepeaterAuthStreamManage, 0, 0, 0, 0, 2, 1, type, 2, type}));
      CHECK(b.fw.stream_requests.at(0).size() == 41 && b.fw.stream_requests[0][36] == 2);
      CHECK((b.r.peek(0x60400) & (1u << 5)) && (b.r.peek(0x61400) & (1u << 5)));
      CHECK((b.r.peek(0x664C0) & (1u << 31)) && (b.r.peek(0x665C0) & (1u << 31)));
      // A stream's type that does not match the request (the firmware wrote the other type).
      CHECK(b.hdcp.disable(link) == HdcpStatus::Ok && !(b.r.peek(0x60400) & (1u << 5)) && !(b.r.peek(0x61400) & (1u << 5)));
      Bench c(info, 0x66400);
      FakeHdcp2DpRx r2;
      IntelDisplaySklHdcp2DpSink s2(r2, c.time);
      r2.rx.repeater = true;
      r2.rx.devices = {{0x11, 0x12, 0x13, 0x14, 0x15}};
      if (version >= 30) {
        c.r.define(0x664C0).on_read([type](uint64_t v) { return type ? v & ~uint64_t(hdcpreg::kStreamStatus2Type) : v | hdcpreg::kStreamStatus2Type; });
      } else {
        c.r.define(0x66F00).on_read([type](uint64_t) { return type ? 0 : 1ull << 31; });
      }
      CHECK(c.hdcp.enable(link, s2) == HdcpStatus::StreamTypeRefused && !(c.r.peek(0x60400) & (1u << 5)));
    }
  }
  // A stream whose bit never comes.
  Bench b(info_of(Platform::TigerLake, 12), 0x66400);
  FakeHdcp2DpRx rx;
  IntelDisplaySklHdcp2DpSink sink(rx, b.time);
  rx.rx.repeater = true;
  rx.rx.devices = {{0x11, 0x12, 0x13, 0x14, 0x15}};
  const Hdcp2Stream one[1] = {{kTranscoderC, 2, 3}};
  Hdcp2Link link = link_of(kPortB, kTranscoderA);
  link.mst = true;
  link.streams = ArrayView<const Hdcp2Stream>(one);
  b.stream_stuck = true;
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::StreamTimeout && b.fw.sessions_closed == 3 && !(b.r.peek(0x62400) & (1u << 5)));
  b.stream_stuck = false;
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok);
  // A second stream added to the running link: Stream_Manage with both, then its select.
  const Hdcp2Stream two[2] = {{kTranscoderC, 2, 3}, {kTranscoderD, 3, 4}};
  link.streams = ArrayView<const Hdcp2Stream>(two);
  const uint64_t requests = b.fw.stream_requests.size();
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::Ok && b.fw.stream_requests.size() == requests + 1 && b.fw.sessions_opened == 4);
  CHECK((b.r.peek(0x63400) & (1u << 5)) && b.fw.stream_requests.back()[36] == 2);
  // Bad stream lists.
  const Hdcp2Stream bad[1] = {{kTranscoderEdp, 0, 1}};
  link.streams = ArrayView<const Hdcp2Stream>(bad);
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::NoSuchUnit);
  link.streams = ArrayView<const Hdcp2Stream>();
  CHECK(b.hdcp.enable(link, sink) == HdcpStatus::NoSuchUnit);

  // Before version 12: the DDI's unit, the physical port id, the stream status per pipe and HDCP2_AUTH_STREAM per port.
  Bench k(info_of(Platform::KabyLake, 9), 0x66600);   // DDI C
  FakeHdcp2DpRx r2;
  IntelDisplaySklHdcp2DpSink s2(r2, k.time);
  r2.rx.repeater = true;
  r2.rx.devices = {{0x11, 0x12, 0x13, 0x14, 0x15}};
  k.r.define(0x66F08).on_read([](uint64_t) { return 0; });   // type 0 for port C
  const Hdcp2Stream kbl[1] = {{kTranscoderB, 1, 1}};
  Hdcp2Link kl = link_of(kPortC, kTranscoderA);
  kl.mst = true;
  kl.streams = ArrayView<const Hdcp2Stream>(kbl);
  CHECK(k.hdcp.enable(kl, s2) == HdcpStatus::Ok);
  for (const auto& p : k.fw.ports) CHECK(p.physical == 2 && p.transcoder == 0);
  CHECK((k.r.peek(0x666B4) & (1u << 20)) && (k.r.peek(0x665C0) & (1u << 31)));
}

// ------------------------------------------------------------------ transports
struct FakeMei final : IMeiHdcpClient {
  FakeHdcp2Firmware& fw;
  std::vector<uint8_t> reply;
  bool up = true, send_fails = false;
  explicit FakeMei(FakeHdcp2Firmware& f) : fw(f) {}
  bool connected() const override { return up; }
  bool send(ConstByteView m) override {
    if (send_fails) return false;
    reply = fw.process(std::vector<uint8_t>(m.begin(), m.end()));
    return true;
  }
  bool receive(ByteView out, uint64_t* size) override {
    if (reply.size() > out.size()) return false;
    for (size_t i = 0; i < reply.size(); ++i) out[i] = reply[i];
    *size = reply.size();
    return true;
  }
};

struct FakeGsc final : IGscHeciSubmit {
  FakeHdcp2Firmware& fw;
  FakeDriverTime& time;
  uint32_t pending_left = 0, submits = 0, status = 0;
  bool bad_marker = false, short_size = false, fail = false, ready = true;
  std::vector<uint64_t> handles_seen, sessions_seen, submit_times;
  FakeGsc(FakeHdcp2Firmware& f, FakeDriverTime& t) : fw(f), time(t) {}
  bool proxy_ready() const override { return ready; }
  bool submit(ConstByteView in, ByteView out) override {
    ++submits;
    submit_times.push_back(time.now_us());
    if (fail) return false;
    using namespace gschdr;
    // The request's header.
    uint64_t session = 0, handle = 0;
    for (int i = 7; i >= 0; --i) session = session << 8 | in[kHostSession + i], handle = handle << 8 | in[kGscHandle + i];
    sessions_seen.push_back(session), handles_seen.push_back(handle);
    const uint32_t size = drivertest::hdcp2_le32(&in[kMessageSize]);
    if (drivertest::hdcp2_le32(&in[kMarker]) != kValidityMarker || in[kClient] != 18 || in[kVersion] != 1 || in[kVersion + 1] != 0 ||
        size != in.size() || drivertest::hdcp2_le32(&in[kFlags]) != 0 || (session >> 56) != 18) {
      ++fw.bad_requests;
    }
    for (uint64_t i = 0; i < kSize; ++i) CHECK(out[i] == 0);   // poisoned
    std::vector<uint8_t> h(kSize, 0);
    drivertest::hdcp2_put_le32(&h[kMarker], bad_marker ? 0x12345678u : kValidityMarker);
    h[kClient] = 18;
    if (pending_left > 0) {
      --pending_left;
      drivertest::hdcp2_put_le32(&h[kFlags], kFlagPending);
      for (int i = 0; i < 8; ++i) h[kGscHandle + i] = uint8_t(0xD0 + i);
      drivertest::hdcp2_put_le32(&h[kMessageSize], kSize);
    } else {
      const std::vector<uint8_t> reply = fw.process(std::vector<uint8_t>(in.begin() + kSize, in.end()));
      h.insert(h.end(), reply.begin(), reply.end());
      drivertest::hdcp2_put_le32(&h[kMessageSize], short_size ? 10 : uint32_t(h.size()));
      drivertest::hdcp2_put_le32(&h[kStatus], status);
    }
    if (h.size() > out.size()) return false;
    for (size_t i = 0; i < h.size(); ++i) out[i] = h[i];
    return true;
  }
};

struct SeqRandom final : IHdcpRandom {
  uint32_t n = 0x01020304;
  uint32_t random32() override { return n += 0x11111111; }
};

void test_transports() {
  // ME (before 14): the same sequence through send/receive.
  {
    RegisterModel r("display", 0x200000);
    FakeDriverTime time;
    const DisplayInfo info = info_of(Platform::CoffeeLake, 9);
    FakeHdcp2Firmware model(r, 0x66500, 9);
    FakeMei mei(model);
    IntelDisplaySklHdcp2MeFirmware me(mei);
    IntelDisplaySklHdcp2 hdcp(r, time, info, &me);
    r.define(0x665B0).on_write([&](uint64_t v) { r.poke_bits(0x665B4, (v >> 31) ? 1u << 20 : 0, (v >> 31) ? 0 : 1u << 20); });
    FakeHdcp2DpRx rx;
    IntelDisplaySklHdcp2DpSink sink(rx, time);
    CHECK(hdcp.enable(link_of(kPortB, 0), sink) == HdcpStatus::Ok && model.bad_requests == 0);
    for (const auto& p : model.ports) CHECK(p.physical == 1 && p.transcoder == 0);
    mei.up = false;
    CHECK(!me.ready());
    mei.up = true;
    mei.send_fails = true;
    uint8_t reply[64];
    uint64_t size = 0;
    const uint8_t req[4] = {};
    CHECK(!me.exchange(ConstByteView(req), ByteView(reply), &size));
  }
  // GSC (14+): the memory header, pending resends with the handle 50 ms apart.
  {
    RegisterModel r("display", 0x200000);
    FakeDriverTime time;
    const DisplayInfo info = info_of(Platform::LunarLake, 20);
    FakeHdcp2Firmware model(r, 0x66400, 20);
    FakeGsc gsc(model, time);
    SeqRandom rnd;
    IntelDisplaySklHdcp2GscFirmware fw(gsc, time, rnd);
    IntelDisplaySklHdcp2 hdcp(r, time, info, &fw);
    r.define(0x664B0).on_write([&](uint64_t v) { r.poke_bits(0x664B4, (v >> 31) ? 1u << 20 : 0, (v >> 31) ? 0 : 1u << 20); });
    FakeHdcp2DpRx rx;
    IntelDisplaySklHdcp2DpSink sink(rx, time);
    gsc.pending_left = 2;
    CHECK(hdcp.enable(link_of(kPortB, kTranscoderA), sink) == HdcpStatus::Ok && model.bad_requests == 0);
    // The first command went three times: handle 0, then the firmware's handle twice, 50 ms apart, one session id.
    CHECK(gsc.handles_seen.size() >= 3 && gsc.handles_seen[0] == 0 && gsc.handles_seen[1] == 0xD7D6D5D4D3D2D1D0ull &&
          gsc.handles_seen[2] == 0xD7D6D5D4D3D2D1D0ull);
    CHECK(gsc.sessions_seen[0] == gsc.sessions_seen[2] && gsc.sessions_seen[3] != gsc.sessions_seen[0]);
    CHECK(gsc.submit_times[1] - gsc.submit_times[0] >= 50'000 && gsc.submit_times[2] - gsc.submit_times[1] >= 50'000);
    CHECK(fw.ready());
    gsc.ready = false;
    CHECK(!fw.ready() && hdcp.check_link(link_of(kPortB, kTranscoderA), sink) == HdcpStatus::Ok);

    uint8_t reply[256];
    uint64_t size = 0;
    const uint8_t req[20] = {};
    // Pending for good: the first submit and 20 resends, then failure.
    gsc.pending_left = 100;
    const uint32_t before = gsc.submits;
    CHECK(!fw.exchange(ConstByteView(req), ByteView(reply), &size) && gsc.submits == before + 21);
    gsc.pending_left = 0;
    gsc.bad_marker = true;
    CHECK(!fw.exchange(ConstByteView(req), ByteView(reply), &size));
    gsc.bad_marker = false;
    gsc.status = 5;
    CHECK(!fw.exchange(ConstByteView(req), ByteView(reply), &size));
    gsc.status = 0;
    gsc.short_size = true;
    CHECK(!fw.exchange(ConstByteView(req), ByteView(reply), &size));
    gsc.short_size = false;
    gsc.fail = true;
    CHECK(!fw.exchange(ConstByteView(req), ByteView(reply), &size));
    gsc.fail = false;
    uint8_t tiny[4];
    CHECK(!fw.exchange(ConstByteView(req), ByteView(tiny), &size));   // the reply does not fit
    uint8_t huge[700] = {};
    CHECK(!fw.exchange(ConstByteView(huge), ByteView(reply), &size));
    CHECK(fw.exchange(ConstByteView(req), ByteView(reply), &size) && size == 20);
  }
}

// ------------------------------------------------------------------ sink message checks
void test_sink_messages() {
  FakeDriverTime time;
  FakeHdcp2DpRx rx;
  IntelDisplaySklHdcp2DpSink dp(rx, time);
  // Messages the transmitter never writes, or with the wrong size.
  const uint8_t cert[2] = {hdcp2msg::kAkeSendCert, 0};
  CHECK(dp.write_message(ConstByteView(cert)) == HdcpStatus::BadMessage);
  const uint8_t short_init[5] = {hdcp2msg::kAkeInit, 1, 2, 3, 4};
  CHECK(dp.write_message(ConstByteView(short_init)) == HdcpStatus::BadMessage);
  const uint8_t manage_odd[7] = {hdcp2msg::kRepeaterAuthStreamManage, 0, 0, 0, 0, 1, 0};
  CHECK(dp.write_message(ConstByteView(manage_odd)) == HdcpStatus::BadMessage);
  const uint8_t manage_k0[6] = {hdcp2msg::kRepeaterAuthStreamManage, 0, 0, 0, 0, 0};
  CHECK(dp.write_message(ConstByteView(manage_k0)) == HdcpStatus::BadMessage);
  uint8_t out[600];
  uint64_t size = 0;
  CHECK(dp.read_message(hdcp2msg::kAkeInit, ByteView(out), 1000, &size) == HdcpStatus::BadMessage);
  CHECK(dp.read_message(hdcp2msg::kAkeSendCert, ByteView(out).first(100), 1000, &size) == HdcpStatus::BadMessage);
  // H' never available: polled to the time-out.
  const uint64_t t0 = time.now_us();
  CHECK(dp.read_message(hdcp2msg::kAkeSendHPrime, ByteView(out), 200'000, &size) == HdcpStatus::Timeout && time.now_us() - t0 >= 200'000);
  // A receiver ID list whose device count does not fit the buffer.
  rx.dpcd.dpcd[hdcp2dp::kRxInfo + 1] = 0x50;   // 5 devices
  rx.dpcd.dpcd[hdcp2dp::kRxStatus] = hdcp2dp::kRxStatusReady;
  CHECK(dp.read_message(hdcp2msg::kRepeaterAuthSendReceiverIdList, ByteView(out).first(40), 1000, &size) == HdcpStatus::BadMessage);
  rx.dpcd.dpcd[hdcp2dp::kRxStatus] = hdcp2dp::kRxStatusReady;
  CHECK(dp.read_message(hdcp2msg::kRepeaterAuthSendReceiverIdList, ByteView(out), 1000, &size) == HdcpStatus::Ok && size == 22 + 25);

  FakeHdcp2HdmiRx hrx;
  IntelDisplaySklHdcp2HdmiSink hdmi(hrx, time);
  uint8_t big[200] = {hdcp2msg::kAkeInit};
  CHECK(hdmi.write_message(ConstByteView(big)) == HdcpStatus::BadMessage);
  CHECK(hdmi.write_message(ConstByteView()) == HdcpStatus::BadMessage);
  // A message of another id, or larger than the buffer.
  hrx.rx.push(V{hdcp2msg::kLcSendLPrime, 1, 2, 3});
  CHECK(hdmi.read_message(hdcp2msg::kAkeSendHPrime, ByteView(out), 1000, &size) == HdcpStatus::BadMessage);
  hrx.rx.push(V(40, hdcp2msg::kLcSendLPrime));
  CHECK(hdmi.read_message(hdcp2msg::kLcSendLPrime, ByteView(out).first(33), 1000, &size) == HdcpStatus::BadMessage);
  hrx.rx.pending.clear();
  CHECK(hdmi.read_message(hdcp2msg::kLcSendLPrime, ByteView(out), 20'000, &size) == HdcpStatus::Timeout);
}

}  // namespace

int main() {
  test_tables();
  test_dp_receiver();
  test_stored_and_locality();
  test_failures();
  test_dp_repeater();
  test_hdmi();
  test_mst();
  test_transports();
  test_sink_messages();
  if (g_failed) {
    printf("IntelDisplaySklHdcp2Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklHdcp2Test: passed\n");
  return 0;
}
