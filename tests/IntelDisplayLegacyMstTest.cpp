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

// DisplayPort MST on Haswell/Broadwell (DisplayLegacy.md 12.24, DisplaySkylakeAndLater.md 12.5.5): the sideband codec (CRC4/CRC8
// against hand-worked values and against the branch model's independent CRCs, header encoding with RAD nibbles, the request bodies,
// reply assembly over several transactions, every truncation and every single-bit flip of a reply rejected), PBN and time slots, and
// the port with its streams through the Haswell mode set against a hub model (tests/FakeIntelDisplayLegacyMstBranch.hpp): probe and
// LINK_ADDRESS, two streams on pipes A and B (DP_TP_CTL MST mode before training, the sink payload table, TRANS_CLK_SEL, TU = slots,
// mode 3 with VC payload allocation, ACT sent then ACT handled, ALLOCATE_PAYLOAD, TRANSCONF last), removal with the later stream moving
// down, the last stream taking the port down; and the failures: an SST sink, a refused platform and port, ACT that needs the forced
// ACT, ACT that never comes, a sink that never handles ACT or never updates its table, a NAK, a wrong reply, no reply, too many
// streams or slots, an eDP transcoder.
//
// Register model assumptions: DDI_BUF_CTL IS_IDLE follows the enable; DP_TP_STATUS reports IDLE_DONE, ACT sent (write 1 to clear) is
// set when a TRANS_DDI_FUNC_CTL write changes DP_VC_PAYLOAD_ALLOC (unless `act_broken`) or DP_TP_CTL force-ACT is set (unless
// `force_broken`); TRANSCONF state follows the enable.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyMstBranch.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHswModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyMst.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

uint64_t transconf(uint8_t t) { return t == kTranscoderEdp ? 0x7F008u : 0x70008u + 0x1000u * t; }
uint64_t ddi_func(uint8_t t) { return 0x60400u + 0x1000u * t; }
uint64_t buf_ctl(uint8_t port) { return 0x64000u + 0x100u * port; }
uint64_t tp_ctl(uint8_t port) { return 0x64040u + 0x100u * port; }
uint64_t tp_status(uint8_t port) { return 0x64044u + 0x100u * port; }
uint64_t port_clk(uint8_t port) { return 0x46100u + 4u * port; }
uint64_t trans_clk(uint8_t t) { return 0x46140u + 4u * t; }

struct Model {
  Rig& rig;
  FakeMstBranch& branch;
  bool act_broken = false;
  bool force_broken = false;
  uint32_t status[5] = {};

  Model(Rig& r, FakeMstBranch& b) : rig(r), branch(b) {
    for (uint8_t t : {uint8_t{0}, uint8_t{1}, uint8_t{2}, uint8_t{kTranscoderEdp}}) {
      const uint64_t conf = transconf(t);
      rig.mmio.define(conf).on_write([this, conf](uint64_t v) {
        rig.mmio.poke(conf, (v & reg::kTransconfEnable) ? (v | reg::kTransconfStateEnable) : (v & ~uint64_t{reg::kTransconfStateEnable}));
      });
    }
    for (uint8_t pipe = 0; pipe < 3; ++pipe) {
      rig.mmio.define(0x70040u + 0x1000u * pipe).on_read([this, pipe](uint64_t v) -> uint64_t {
        return (rig.mmio.peek(transconf(pipe)) & reg::kTransconfEnable) ? v + 1 : v;
      });
    }
    for (uint8_t port = 0; port < kDdiPorts; ++port) {
      const uint64_t buf = buf_ctl(port);
      rig.mmio.define(buf).reset_value(reg::kDdiBufIsIdle).on_write([this, buf](uint64_t v) {
        rig.mmio.poke(buf, (v & reg::kDdiBufCtlEnable) ? (v & ~uint64_t{reg::kDdiBufIsIdle}) : (v | reg::kDdiBufIsIdle));
      });
      status[port] = reg::kDpTpStatusIdleDone;
      rig.mmio.define(tp_status(port)).on_read([this, port](uint64_t) -> uint64_t { return status[port]; }).on_write([this, port](uint64_t v) {
        status[port] &= ~(static_cast<uint32_t>(v) & reg::kDpTpStatusActSent);
      });
      rig.mmio.define(tp_ctl(port)).on_write([this, port](uint64_t v) {
        if ((v & reg::kDpTpCtlForceAct) && !force_broken) send_act(port);
      });
    }
    for (uint8_t t = 0; t < 3; ++t) {
      rig.mmio.define(ddi_func(t)).on_write([this, t](uint64_t v) {
        const bool alloc = (v & reg::kTransDdiDpVcPayloadAlloc) != 0;
        if (alloc != alloc_[t] && !act_broken) send_act(static_cast<uint8_t>(reg::kTransDdiPortMask.take(static_cast<uint32_t>(v))));
        alloc_[t] = alloc;
      });
    }
  }
  void send_act(uint8_t port) {
    if (port < 5) status[port] |= reg::kDpTpStatusActSent;
    branch.act();
  }
  bool alloc_[3] = {};
};

DisplayMode hd() {
  DisplayMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920;
  m.hsync_start = 2008;
  m.hsync_end = 2052;
  m.htotal = 2200;
  m.vdisplay = 1080;
  m.vsync_start = 1084;
  m.vsync_end = 1089;
  m.vtotal = 1125;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

DpLinkConfig hbr2x4() {
  DpLinkConfig c;
  c.lanes = 4;
  c.rate_khz = 540000;
  return c;
}

HswPipeRequest request(uint8_t pipe) {
  HswPipeRequest r;
  r.pipe = pipe;
  r.transcoder = pipe;
  r.mode = hd();
  r.cdclk_khz = 450000;
  return r;
}

IlkLatencies latencies() { return decode_ilk_latencies(Platform::Haswell, 0, 5u | 4u << 4 | 8u << 12 | 16u << 20).value_or(IlkLatencies{}); }

EncoderContext context(uint8_t pipe) {
  EncoderContext c;
  c.pipe = c.transcoder = pipe;
  c.mode = hd();
  c.bpc = 8;
  c.port_clock_khz = 540000;
  return c;
}

size_t log_index(const FakeMstBranch& b, const std::string& line) {
  for (size_t i = 0; i < b.log.size(); ++i)
    if (b.log[i] == line) return i;
  return ~size_t{0};
}

size_t first_write_with(const RegisterModel& mmio, uint64_t offset, uint32_t bits) {
  const auto all = mmio.writes();
  for (size_t i = 0; i < all.size(); ++i)
    if (all[i].offset == offset && (all[i].value & bits) == bits) return i;
  return ~size_t{0};
}

DdiDpSettings port_b() {
  DdiDpSettings s;
  s.port = kPortB;
  return s;
}

}  // namespace

static void test_codec() {
  // Hand-worked CRCs: x^4 mod (x^4 + x + 1) = x + 1; x^8 mod (x^8 + x^7 + x^6 + x^4 + x^2 + 1) = 0xD5.
  const uint8_t one_nibble[1] = {0x10};
  CHECK(sideband_header_crc4(ConstByteView(one_nibble, 1), 1) == 0x3);
  const uint8_t one_byte[1] = {0x01};
  CHECK(sideband_body_crc8(ConstByteView(one_byte, 1)) == 0xD5);
  // Against the model's independent (direct-form) CRCs on a few patterns.
  for (uint32_t seed = 1; seed < 40; ++seed) {
    std::vector<uint8_t> bytes;
    for (uint32_t i = 0; i < seed % 9 + 1; ++i) bytes.push_back(static_cast<uint8_t>(seed * 37 + i * 101));
    CHECK(sideband_body_crc8(ConstByteView(bytes.data(), bytes.size())) == FakeMstBranch::crc8(bytes));
    std::vector<uint8_t> nibbles;
    for (uint8_t b : bytes) nibbles.push_back(b >> 4), nibbles.push_back(b & 0xF);
    nibbles.pop_back();
    CHECK(sideband_header_crc4(ConstByteView(bytes.data(), bytes.size()), static_cast<uint32_t>(nibbles.size())) == FakeMstBranch::crc4(nibbles));
  }

  // A LINK_ADDRESS request to the first branch: exactly what the model builds.
  uint8_t out[48] = {};
  uint8_t body[8] = {};
  CHECK(link_address_request_body(ByteView(body, 1)).value_or(0) == 1 && body[0] == 0x01);
  const Optional<uint32_t> n = build_sideband_request(SidebandHeader{}, ConstByteView(body, 1), ByteView(out, 48));
  const std::vector<uint8_t> expected = FakeMstBranch::transaction({0x01}, true, true, 0);
  CHECK(n.has_value() && n.value() == expected.size());
  for (size_t i = 0; i < expected.size(); ++i) CHECK(out[i] == expected[i]);
  // ALLOCATE_PAYLOAD: port 7:4, VC id, PBN big-endian.
  CHECK(allocate_payload_request_body(8, 3, 0x1234, ByteView(body, 8)).value_or(0) == 5);
  CHECK(body[0] == 0x11 && body[1] == 0x80 && body[2] == 3 && body[3] == 0x12 && body[4] == 0x34);
  CHECK(!allocate_payload_request_body(16, 3, 1, ByteView(body, 8)) && !allocate_payload_request_body(1, 0, 1, ByteView(body, 8)) &&
        !allocate_payload_request_body(1, 64, 1, ByteView(body, 8)) && !allocate_payload_request_body(1, 1, 1, ByteView(body, 4)));
  // Too long for one transaction, empty bodies.
  uint8_t big[60] = {};
  CHECK(!build_sideband_request(SidebandHeader{}, ConstByteView(big, 45), ByteView(out, 48)));
  CHECK(!build_sideband_request(SidebandHeader{}, ConstByteView(), ByteView(out, 48)));

  // A header three hops down: RAD nibbles 2, 5 packed into one byte; round trip.
  SidebandHeader h;
  h.lct = 3;
  h.lcr = 2;
  h.rad[0] = 2;
  h.rad[1] = 5;
  h.body_bytes = 7;
  h.sequence = 1;
  h.end = false;
  uint8_t hb[8] = {};
  ByteWriter w(ByteView(hb, 8));
  CHECK(encode_sideband_header(h, w) && w.position() == 4);
  CHECK(hb[0] == 0x32 && hb[1] == 0x25 && hb[2] == 7 && (hb[3] & 0xF0) == 0x90);
  SidebandHeader back;
  uint32_t hn = 0;
  CHECK(decode_sideband_header(ConstByteView(hb, 4), &back, &hn) && hn == 4 && back.lct == 3 && back.lcr == 2 && back.rad[0] == 2 &&
        back.rad[1] == 5 && back.body_bytes == 7 && back.sequence == 1 && back.start && !back.end);
  CHECK(!decode_sideband_header(ConstByteView(hb, 3), &back, &hn));
  SidebandHeader bad = h;
  bad.lct = 0;
  CHECK(!encode_sideband_header(bad, w));
  bad = h;
  bad.rad[1] = 16;
  CHECK(!encode_sideband_header(bad, w));
  bad = h;
  bad.body_bytes = 64;
  CHECK(!encode_sideband_header(bad, w));
}

static std::vector<uint8_t> link_address_body(uint8_t ports) {
  std::vector<uint8_t> r = {0x01};
  for (int i = 0; i < 16; ++i) r.push_back(static_cast<uint8_t>(i));
  r.push_back(ports);
  for (uint8_t p = 0; p < ports; ++p) {
    const bool input = p == 0;
    r.push_back(static_cast<uint8_t>((input ? 0x80 : 0) | (input ? 1 : 3) << 4 | p));
    r.push_back(0xC0);
    if (!input) {
      r.push_back(0x12);
      for (int i = 0; i < 16; ++i) r.push_back(static_cast<uint8_t>(p));
      r.push_back(0x21);
    }
  }
  return r;
}

static void test_replies() {
  // A reply in three transactions (a 7-port LINK_ADDRESS is 17 + 2 + 6 * 20 = 139 bytes).
  const std::vector<uint8_t> body = link_address_body(7);
  std::vector<std::vector<uint8_t>> parts;
  for (size_t at = 0; at < body.size(); at += 44) {
    const size_t n = body.size() - at < 44 ? body.size() - at : 44;
    parts.push_back(FakeMstBranch::transaction(std::vector<uint8_t>(body.begin() + static_cast<long>(at), body.begin() + static_cast<long>(at + n)),
                                               at == 0, at + n == body.size(), 1));
  }
  CHECK(parts.size() == 4);
  SidebandReplyAssembler a;
  for (size_t i = 0; i < parts.size(); ++i) {
    const auto step = a.add(ConstByteView(parts[i].data(), parts[i].size()));
    CHECK(step == (i + 1 == parts.size() ? SidebandReplyAssembler::Step::Done : SidebandReplyAssembler::Step::More));
  }
  CHECK(a.body().size() == body.size() && a.header().sequence == 1);
  SidebandReply reply;
  CHECK(parse_sideband_reply(a.body(), &reply) && !reply.nak && reply.request == 0x01);
  MstLinkAddress topology;
  CHECK(parse_link_address_reply(reply.data, &topology) && topology.port_count == 7 && topology.guid[15] == 15);
  CHECK(topology.ports[0].input && topology.ports[0].peer == MstPeer::Source && !topology.ports[3].input && topology.ports[3].number == 3 &&
        topology.ports[3].peer == MstPeer::SstSink && topology.ports[3].plugged && topology.ports[3].dpcd_revision == 0x12 &&
        topology.ports[3].peer_guid[0] == 3 && topology.ports[3].sdp_streams == 2 && topology.ports[3].sdp_stream_sinks == 1);
  // Every truncated reply body is refused by the parser.
  for (size_t len = 0; len < reply.data.size(); ++len) {
    const bool parsed = parse_link_address_reply(reply.data.first(len), &topology);
    if (parsed) printf("  truncated link address parsed at %zu of %zu\n", len, static_cast<size_t>(reply.data.size()));
    CHECK(!parsed);
  }
  // Out of order: a continuation first, a second SOMT, another sequence number.
  CHECK(a.add(ConstByteView(parts[1].data(), parts[1].size())) == SidebandReplyAssembler::Step::Bad);
  CHECK(a.add(ConstByteView(parts[0].data(), parts[0].size())) == SidebandReplyAssembler::Step::More);
  CHECK(a.add(ConstByteView(parts[0].data(), parts[0].size())) == SidebandReplyAssembler::Step::Bad);
  std::vector<uint8_t> other = FakeMstBranch::transaction({0x05}, false, true, 0);
  CHECK(a.add(ConstByteView(parts[0].data(), parts[0].size())) == SidebandReplyAssembler::Step::More);
  CHECK(a.add(ConstByteView(other.data(), other.size())) == SidebandReplyAssembler::Step::Bad);

  // Every truncation and every single-bit flip of one transaction is refused, and nothing reads outside it.
  const std::vector<uint8_t>& t = parts[1];
  for (size_t len = 0; len < t.size(); ++len) {
    SidebandReplyAssembler b;
    (void)b.add(ConstByteView(parts[0].data(), parts[0].size()));
    CHECK(b.add(ConstByteView(t.data(), len)) == SidebandReplyAssembler::Step::Bad);
  }
  for (size_t bit = 0; bit < t.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = t;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    SidebandReplyAssembler b;
    (void)b.add(ConstByteView(parts[0].data(), parts[0].size()));
    CHECK(b.add(ConstByteView(flipped.data(), flipped.size())) == SidebandReplyAssembler::Step::Bad);
  }
  // A NAK and its short form; ALLOCATE_PAYLOAD acknowledgements.
  std::vector<uint8_t> nak = {0x91};
  for (int i = 0; i < 16; ++i) nak.push_back(0);
  nak.push_back(4);
  nak.push_back(9);
  CHECK(parse_sideband_reply(ConstByteView(nak.data(), nak.size()), &reply) && reply.nak && reply.request == 0x11 && reply.nak_reason == 4 &&
        reply.nak_data == 9);
  CHECK(!parse_sideband_reply(ConstByteView(nak.data(), nak.size() - 1), &reply) && !parse_sideband_reply(ConstByteView(), &reply));
  const uint8_t ack[4] = {0x20, 0x02, 0x02, 0x14};
  MstAllocatePayloadReply alloc;
  CHECK(parse_allocate_payload_reply(ConstByteView(ack, 4), &alloc) && alloc.port == 2 && alloc.vcpi == 2 && alloc.allocated_pbn == 0x214);
  CHECK(!parse_allocate_payload_reply(ConstByteView(ack, 3), &alloc));
}

static void test_bandwidth() {
  // 1080p60 at 24 bpp: 148500 * 24 * 64 * 1.006 / (8 * 54 * 1000) = 531.2, rounded up.
  CHECK(mst_pbn(148500, 24) == 532);
  CHECK(mst_pbn(594000, 24) == 2125);    // 4K60
  CHECK(mst_pbn_per_slot(540000, 4) == 40 && mst_pbn_per_slot(270000, 4) == 20 && mst_pbn_per_slot(162000, 1) == 3);
  CHECK(mst_slots(532, 540000, 4).value_or(0) == 14 && mst_slots(532, 270000, 4).value_or(0) == 27);
  CHECK(!mst_slots(532, 162000, 1) && !mst_slots(0, 540000, 4) && !mst_slots(10, 0, 4));
  CHECK(mst_slots(2125, 540000, 4).value_or(0) == 54 && !mst_slots(2125, 270000, 4));   // 4K60 fits HBR2 x4 only
  CHECK(mst_slots(2480, 540000, 4).value_or(0) == 62 && !mst_slots(2521, 540000, 4));
}

static void test_two_streams() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  FakeMstBranch hub;
  Model model(rig, hub);
  const IlkLatencies lat = latencies();
  HswModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyHswModeSet ms(rig.io, config);
  IntelDisplayLegacyDdiMst mst(rig.io, hub, hub.link.caps(), hbr2x4(), port_b());

  MstLinkAddress topology;
  CHECK(mst.probe(&topology) == DisplayStatus::Ok);
  CHECK(hub.mstm_ctrl() == (mst::kMstEnable | mst::kUpstreamIsSource) && topology.port_count == 5 && topology.ports[1].number == 1 &&
        topology.ports[4].number == 8 && !topology.ports[3].plugged);
  CHECK(log_index(hub, "table 0 0 63") < log_index(hub, "link_address"));

  IntelDisplayLegacyDdiMstEncoder first(mst, 1), second(mst, 8);
  const Optional<HswPipePlan> plan_a = plan_hsw_pipe(rig.chip, request(0), first);
  const Optional<HswPipePlan> plan_b = plan_hsw_pipe(rig.chip, request(1), second);
  CHECK(plan_a.has_value() && plan_b.has_value());
  if (!plan_a || !plan_b) return;
  CHECK(plan_a->mn.tu == 14 && plan_a->dp && plan_a->port_clock_khz == 540000);

  CHECK(ms.enable_pipe(*plan_a, first) == DisplayStatus::Ok);
  // DP_TP_CTL in MST mode (with enhanced framing) from its first enabled write: the training.
  const size_t training = first_write_with(rig.mmio, tp_ctl(kPortB), reg::kDpTpCtlEnable);
  CHECK(training != ~size_t{0} && (rig.mmio.writes()[training].value & (reg::kDpTpCtlModeMst | reg::kDpTpCtlEnhancedFrameEnable)) ==
                                      (reg::kDpTpCtlModeMst | reg::kDpTpCtlEnhancedFrameEnable));
  CHECK(rig.mmio.peek(port_clk(kPortB)) == reg::kPortClkSelLcpll2700 && (rig.mmio.peek(buf_ctl(kPortB)) & reg::kDdiBufCtlEnable));
  CHECK(rig.mmio.peek(trans_clk(0)) == (uint64_t{kPortB} + 1) << 29);
  // TU = 14 slots in PIPE_DATA_M1 30:25.
  CHECK(((rig.mmio.peek(0x60030) >> 25) & 0x3F) == 13);
  const uint32_t func_a = static_cast<uint32_t>(rig.mmio.peek(ddi_func(0)));
  CHECK((func_a & reg::kTransDdiFuncEnable) && (func_a & reg::kTransDdiModeSelectMask.mask()) == reg::kTransDdiModeSelectDpMst &&
        (func_a & reg::kTransDdiDpVcPayloadAlloc) && reg::kTransDdiPortMask.take(func_a) == kPortB && reg::kTransDdiPortWidthMask.take(func_a) == 3);
  CHECK(rig.mmio.peek(transconf(0)) & reg::kTransconfEnable);
  // The sink side: table entry before the ACT, ACT before ALLOCATE_PAYLOAD; TRANSCONF only after the payload.
  CHECK(log_index(hub, "table 1 1 14") < log_index(hub, "act") && log_index(hub, "act") < log_index(hub, "alloc 1 1 532"));
  CHECK(hub.table().size() == 1 && hub.allocations().at(1) == 532);
  CHECK(first_write_with(rig.mmio, ddi_func(0), reg::kTransDdiDpVcPayloadAlloc) < first_write_with(rig.mmio, transconf(0), reg::kTransconfEnable));

  const size_t trainings = rig.mmio.writes_to(tp_ctl(kPortB)).size();
  CHECK(ms.enable_pipe(*plan_b, second) == DisplayStatus::Ok);
  CHECK(rig.mmio.writes_to(tp_ctl(kPortB)).size() == trainings);   // the port is already up: no second training
  CHECK(mst.streams() == 2 && mst.used_slots() == 28 && mst.start_slot(1).value_or(0) == 15);
  CHECK(log_index(hub, "table 2 15 14") != ~size_t{0} && hub.allocations().at(2) == 532 && hub.bad_entries().empty());
  CHECK(rig.mmio.peek(trans_clk(1)) == (uint64_t{kPortB} + 1) << 29 && (rig.mmio.peek(ddi_func(1)) & reg::kTransDdiDpVcPayloadAlloc));

  // Pipe A goes: its payload is removed (ALLOCATE_PAYLOAD 0, then the table entry with no slots) and pipe B's moves down.
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok);
  CHECK(log_index(hub, "alloc 1 1 0") < log_index(hub, "table 1 1 0"));
  CHECK(hub.table().size() == 1 && hub.table()[0].vcpi == 2 && hub.table()[0].start == 1 && hub.allocations().count(1) == 0);
  CHECK(mst.start_slot(1).value_or(0) == 1 && mst.streams() == 1 && mst.port_up());
  CHECK(!(rig.mmio.peek(transconf(0)) & reg::kTransconfEnable) && !(rig.mmio.peek(ddi_func(0)) & (reg::kTransDdiFuncEnable | reg::kTransDdiDpVcPayloadAlloc | reg::kTransDdiPortMask.mask())) &&
        rig.mmio.peek(trans_clk(0)) == 0);
  CHECK(rig.mmio.peek(buf_ctl(kPortB)) & reg::kDdiBufCtlEnable);
  // The last stream takes the port down as for SST (SET_POWER D3 included).
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok);
  CHECK(!mst.port_up() && hub.table().empty() && hub.allocations().empty());
  CHECK(!(rig.mmio.peek(buf_ctl(kPortB)) & reg::kDdiBufCtlEnable) && rig.mmio.peek(tp_ctl(kPortB)) == 0 &&
        rig.mmio.peek(port_clk(kPortB)) == reg::kPortClkSelNone);
  CHECK(!hub.link.power_states().empty() && hub.link.power_states().back() == Dpcd::kPowerD3);
  CHECK(mst.stop() == DisplayStatus::Ok && hub.mstm_ctrl() == 0);
  // The status fields read back as the registers hold them.
  model.status[kPortB] = 0x2u << 16 | 0x1u << 4 | 0x2u;
  CHECK(mst.status_streams() == 2 && mst.status_payload_mapping(0) == 2 && mst.status_payload_mapping(1) == 1 && mst.status_payload_mapping(3) == 0);
  model.status[kPortB] = 0x7u << 16;
  CHECK(mst.status_streams() == 3);   // Haswell: bit 18 is not part of the field
}

// The port alone, its streams driven by hand.
struct Bench {
  Rig rig{Platform::Broadwell, Pch::LynxPointLp, true, true};
  FakeMstBranch hub;
  Model model{rig, hub};
  IntelDisplayLegacyDdiMst mst{rig.io, hub, hub.link.caps(), hbr2x4(), port_b()};
  bool undone(uint8_t t) {
    return !(rig.mmio.peek(ddi_func(t)) & (reg::kTransDdiFuncEnable | reg::kTransDdiDpVcPayloadAlloc)) && rig.mmio.peek(trans_clk(t)) == 0 && !(rig.mmio.peek(transconf(t)) & reg::kTransconfEnable);
  }
  bool port_down() {
    return !mst.port_up() && !(rig.mmio.peek(buf_ctl(kPortB)) & reg::kDdiBufCtlEnable) && rig.mmio.peek(port_clk(kPortB)) == reg::kPortClkSelNone;
  }
};

static void test_failures() {
  {
    Bench b;
    b.hub.not_mst = true;
    CHECK(b.mst.probe(nullptr) == DisplayStatus::NotAvailable && b.hub.mstm_ctrl() == 0 && b.hub.requests() == 0);
  }
  {
    Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
    FakeMstBranch hub;
    IntelDisplayLegacyDdiMst mst(ivb.io, hub, hub.link.caps(), hbr2x4(), port_b());
    CHECK(mst.probe(nullptr) == DisplayStatus::WrongPlatform && mst.stream_pre_enable(context(0), 1, 532, 14) == DisplayStatus::WrongPlatform);
    Rig hsw(Platform::Haswell, Pch::LynxPointH);
    DdiDpSettings a;
    a.port = kPortA;
    IntelDisplayLegacyDdiMst on_a(hsw.io, hub, hub.link.caps(), hbr2x4(), a);
    CHECK(on_a.probe(nullptr) == DisplayStatus::InvalidArgument && on_a.stream_pre_enable(context(0), 1, 532, 14) == DisplayStatus::InvalidArgument);
    DdiDpSettings e;
    e.port = kPortE;
    IntelDisplayLegacyDdiMst on_e(hsw.io, hub, hub.link.caps(), hbr2x4(), e);
    CHECK(on_e.probe(nullptr) == DisplayStatus::InvalidArgument);
    CHECK(hsw.mmio.writes().empty());
  }
  {
    // Argument checks: eDP transcoder, a transcoder that is not the pipe's, slots that do not match the PBN, a port above 15.
    Bench b;
    EncoderContext edp = context(0);
    edp.transcoder = kTranscoderEdp;
    EncoderContext crossed = context(0);
    crossed.transcoder = 1;
    CHECK(b.mst.stream_pre_enable(edp, 1, 532, 14) == DisplayStatus::InvalidArgument);
    CHECK(b.mst.stream_pre_enable(crossed, 1, 532, 14) == DisplayStatus::InvalidArgument);
    CHECK(b.mst.stream_pre_enable(context(0), 1, 532, 13) == DisplayStatus::InvalidArgument);
    CHECK(b.mst.stream_pre_enable(context(0), 16, 532, 14) == DisplayStatus::InvalidArgument);
    CHECK(b.mst.stream_enable(context(0)) == DisplayStatus::WrongState);
    CHECK(b.rig.mmio.writes().empty());
    // The plan refuses MST on the eDP transcoder.
    IntelDisplayLegacyDdiMstEncoder enc(b.mst, 1);
    HswPipeRequest r = request(0);
    r.transcoder = kTranscoderEdp;
    PipePlanCheck why = PipePlanCheck::Ok;
    CHECK(!plan_hsw_pipe(b.rig.chip, r, enc, &why) && why == PipePlanCheck::BadLink);
  }
  {
    // Three streams, then a fourth refused; slots that would overflow refused.
    Bench b;
    b.hub.ports.push_back({4, false, 3, true});
    CHECK(b.mst.probe(nullptr) == DisplayStatus::Ok);
    for (uint8_t t = 0; t < 3; ++t) {
      CHECK(b.mst.stream_pre_enable(context(t), 1, 532, 14) == DisplayStatus::Ok && b.mst.stream_enable(context(t)) == DisplayStatus::Ok);
    }
    CHECK(b.mst.streams() == 3 && b.mst.used_slots() == 42);
    CHECK(b.mst.stream_pre_enable(context(0), 1, 532, 14) == DisplayStatus::WrongState);
    CHECK(b.mst.stream_disable(context(1)) == DisplayStatus::Ok && b.mst.start_slot(2).value_or(0) == 15);
    CHECK(b.mst.stream_pre_enable(context(1), 1, 1700, 43) == DisplayStatus::WrongState);   // 28 + 43 > 63
    CHECK(b.mst.stream_disable(context(0)) == DisplayStatus::Ok && b.mst.stream_disable(context(2)) == DisplayStatus::Ok && b.port_down());
    CHECK(b.mst.stream_disable(context(2)) == DisplayStatus::Ok);   // not streaming: nothing
    CHECK(b.hub.table().empty() && b.hub.bad_entries().empty());
  }
  {
    // ACT sent only after the forced ACT: the stream runs, DP_TP_CTL force-ACT is set and cleared again.
    Bench b;
    b.model.act_broken = true;
    CHECK(b.mst.stream_pre_enable(context(0), 2, 532, 14) == DisplayStatus::Ok && b.mst.stream_enable(context(0)) == DisplayStatus::Ok);
    CHECK(first_write_with(b.rig.mmio, tp_ctl(kPortB), reg::kDpTpCtlForceAct) != ~size_t{0} && !(b.rig.mmio.peek(tp_ctl(kPortB)) & reg::kDpTpCtlForceAct));
    CHECK(b.rig.mmio.peek(transconf(0)) & reg::kTransconfEnable);
  }
  {
    // No ACT at all: Timeout, the stream undone, the port down, the sink's table empty again.
    Bench b;
    b.model.act_broken = b.model.force_broken = true;
    CHECK(b.mst.stream_pre_enable(context(0), 2, 532, 14) == DisplayStatus::Ok);
    CHECK(b.mst.stream_enable(context(0)) == DisplayStatus::Timeout);
    CHECK(b.undone(0) && b.port_down() && b.hub.table().empty() && b.mst.streams() == 0 && log_index(b.hub, "alloc 2 1 532") == ~size_t{0});
  }
  {
    // ACT never handled in the sink.
    Bench b;
    b.hub.act_never_handled = true;
    CHECK(b.mst.stream_pre_enable(context(0), 2, 532, 14) == DisplayStatus::Ok && b.mst.stream_enable(context(0)) == DisplayStatus::Timeout);
    CHECK(b.undone(0) && b.port_down() && b.rig.time.total_delay_us() >= mst::kSinkTimeoutUs);
  }
  {
    // A NAK, a reply for another VC id, a corrupt reply, no reply: the stream undone, the port down.
    for (int variant = 0; variant < 4; ++variant) {
      Bench b;
      if (variant == 0) b.hub.nak_allocate = true;
      if (variant == 1) b.hub.wrong_reply_vcpi = true;
      CHECK(b.mst.stream_pre_enable(context(0), 2, 532, 14) == DisplayStatus::Ok);
      if (variant == 2) b.hub.corrupt_reply = true;
      if (variant == 3) b.hub.no_reply = true;
      static constexpr DisplayStatus kExpected[4] = {DisplayStatus::LinkFailed, DisplayStatus::LinkFailed, DisplayStatus::InvalidArgument,
                                                     DisplayStatus::Timeout};
      CHECK(b.mst.stream_enable(context(0)) == kExpected[variant]);
      CHECK(b.undone(0) && b.port_down() && b.hub.table().empty());
    }
  }
  {
    // The sink's payload table never updates: part 1 fails, the first stream's port goes down again.
    Bench b;
    b.hub.table_never_updates = true;
    CHECK(b.mst.stream_pre_enable(context(0), 2, 532, 14) == DisplayStatus::Timeout && b.port_down() && b.mst.streams() == 0);
    CHECK(b.mst.probe(nullptr) == DisplayStatus::Timeout && b.hub.mstm_ctrl() == 0);
  }
  {
    // A sink that does not train: LinkFailed, nothing left on.
    Bench b;
    b.hub.link.never_lock = true;
    CHECK(b.mst.stream_pre_enable(context(0), 2, 532, 14) == DisplayStatus::LinkFailed && b.port_down() && b.undone(0) && b.hub.table().empty());
  }
  {
    // AUX gone during probe.
    Bench b;
    b.hub.link.fail_writes.insert(0x600);
    CHECK(b.mst.probe(nullptr) == DisplayStatus::LinkFailed);
  }
}

// REMOTE_I2C_READ (DisplayPort 1.2 sideband): the request body, the reply's parse with truncation and bit flips, the port-level read
// through the hub model and the II2cBus adapter the EDID reader uses.
static void test_remote_i2c() {
  const uint8_t offset = 0x80, segment = 1;
  const MstI2cWrite writes[2] = {{0x30, ConstByteView(&segment, 1)}, {0x50, ConstByteView(&offset, 1)}};
  uint8_t body[64] = {};
  const Optional<uint32_t> length = remote_i2c_read_request_body(8, ArrayView<const MstI2cWrite>(writes, 2), 0x50, 128, ByteView(body, sizeof body));
  CHECK(length.has_value() && length.value() == 12);
  const uint8_t expect[12] = {0x22, 0x82, 0x30, 1, 1, 0x10, 0x50, 1, 0x80, 0x10, 0x50, 128};
  bool same = length.has_value();
  for (uint32_t i = 0; same && i < 12; ++i) same = body[i] == expect[i];
  CHECK(same);
  // Fields that do not fit.
  CHECK(!remote_i2c_read_request_body(16, ArrayView<const MstI2cWrite>(writes, 2), 0x50, 128, ByteView(body, sizeof body)).has_value());
  CHECK(!remote_i2c_read_request_body(1, ArrayView<const MstI2cWrite>(writes, 2), 0x80, 128, ByteView(body, sizeof body)).has_value());
  CHECK(!remote_i2c_read_request_body(1, ArrayView<const MstI2cWrite>(writes, 2), 0x50, 0, ByteView(body, sizeof body)).has_value());
  CHECK(!remote_i2c_read_request_body(1, ArrayView<const MstI2cWrite>(writes, 2), 0x50, 256, ByteView(body, sizeof body)).has_value());
  const MstI2cWrite four[4] = {writes[0], writes[1], writes[0], writes[1]};
  CHECK(!remote_i2c_read_request_body(1, ArrayView<const MstI2cWrite>(four, 4), 0x50, 128, ByteView(body, sizeof body)).has_value());
  const MstI2cWrite empty[1] = {{0x50, ConstByteView{}}};
  CHECK(!remote_i2c_read_request_body(1, ArrayView<const MstI2cWrite>(empty, 1), 0x50, 128, ByteView(body, sizeof body)).has_value());
  CHECK(!remote_i2c_read_request_body(1, ArrayView<const MstI2cWrite>(writes, 2), 0x50, 128, ByteView(body, 8)).has_value());   // short out

  // The reply: port, count, bytes; every truncation fails, and a count flipped above the data fails.
  const uint8_t reply[6] = {0x08, 4, 0xDE, 0xAD, 0xBE, 0xEF};
  MstRemoteI2cReply parsed;
  CHECK(parse_remote_i2c_read_reply(ConstByteView(reply, 6), &parsed) && parsed.port == 8 && parsed.bytes.size() == 4 && parsed.bytes[3] == 0xEF);
  for (uint32_t n = 0; n < 6; ++n) CHECK(!parse_remote_i2c_read_reply(ConstByteView(reply, n), &parsed));
  for (uint32_t bit = 0; bit < 48; ++bit) {
    uint8_t flipped[6];
    for (uint32_t i = 0; i < 6; ++i) flipped[i] = reply[i];
    flipped[bit / 8] = static_cast<uint8_t>(flipped[bit / 8] ^ (1u << (bit % 8)));
    MstRemoteI2cReply r;
    const bool ok = parse_remote_i2c_read_reply(ConstByteView(flipped, 6), &r);
    // A count above 4 runs past the data; any other flip parses into a view inside the buffer.
    CHECK(ok == (flipped[1] <= 4));
    if (ok) CHECK(r.bytes.size() == flipped[1] && r.port == (flipped[0] & 0x0F));
  }

  // Through the hub: the monitor of port 1 answers, port 3 (unplugged) and port 2 without a monitor are refused with a NAK.
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  FakeMstBranch hub;
  Model model(rig, hub);
  std::vector<uint8_t> edid(256, 0);
  for (uint32_t i = 0; i < 256; ++i) edid[i] = static_cast<uint8_t>(i ^ 0x5A);
  hub.edids[1] = edid;
  IntelDisplayLegacyDdiMst mst(rig.io, hub, hub.link.caps(), hbr2x4(), port_b());
  uint8_t out[128] = {};
  CHECK(mst.remote_i2c_read(1, ArrayView<const MstI2cWrite>(writes + 1, 1), 0x50, ByteView(out, sizeof out)) == DisplayStatus::WrongState);
  CHECK(mst.link_address(nullptr) == DisplayStatus::WrongState);
  CHECK(mst.probe(nullptr) == DisplayStatus::Ok && mst.probed());
  CHECK(mst.remote_i2c_read(1, ArrayView<const MstI2cWrite>(writes + 1, 1), 0x50, ByteView(out, sizeof out)) == DisplayStatus::Ok);
  CHECK(out[0] == (0x80 ^ 0x5A) && out[127] == (0xFF ^ 0x5A));
  CHECK(mst.remote_i2c_read(3, ArrayView<const MstI2cWrite>(writes + 1, 1), 0x50, ByteView(out, sizeof out)) == DisplayStatus::NotAvailable);
  CHECK(mst.remote_i2c_read(2, ArrayView<const MstI2cWrite>(writes + 1, 1), 0x50, ByteView(out, sizeof out)) == DisplayStatus::NotAvailable);
  hub.i2c_wrong_port = true;
  CHECK(mst.remote_i2c_read(1, ArrayView<const MstI2cWrite>(writes + 1, 1), 0x50, ByteView(out, sizeof out)) == DisplayStatus::InvalidArgument);
  hub.i2c_wrong_port = false;
  hub.i2c_short = true;
  CHECK(mst.remote_i2c_read(1, ArrayView<const MstI2cWrite>(writes + 1, 1), 0x50, ByteView(out, sizeof out)) == DisplayStatus::InvalidArgument);
  hub.i2c_short = false;
  // The EDID reader over the adapter: the whole EDID of port 1.
  IntelDisplayLegacyMstRemoteI2c bus(mst, 1);
  uint8_t base = 0;
  II2cBus::Message messages[2] = {{0x50, false, ByteView(&base, 1)}, {0x50, true, ByteView(out, sizeof out)}};
  CHECK(bus.transfer(ArrayView<II2cBus::Message>(messages, 2)) && out[0] == 0x5A && bus.last_status() == DisplayStatus::Ok);
  II2cBus::Message alone[1] = {{0x50, false, ByteView(&base, 1)}};   // no read at the end
  CHECK(!bus.transfer(ArrayView<II2cBus::Message>(alone, 1)) && bus.last_status() == DisplayStatus::InvalidArgument);
  // LINK_ADDRESS again: port 8 pulled out.
  for (FakeMstBranch::Port& p : hub.ports) {
    if (p.number == 8) p.plugged = false;
  }
  MstLinkAddress topology;
  CHECK(mst.link_address(&topology) == DisplayStatus::Ok && topology.port_count == 5 && !topology.ports[4].plugged);
  CHECK(mst.stop() == DisplayStatus::Ok && !mst.probed());
}

int main() {
  test_codec();
  test_remote_i2c();
  test_replies();
  test_bandwidth();
  test_two_streams();
  test_failures();
  if (g_failed) {
    printf("IntelDisplayLegacyMstTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyMstTest: all passed\n");
  return 0;
}
