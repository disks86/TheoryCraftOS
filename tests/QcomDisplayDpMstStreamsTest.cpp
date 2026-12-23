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

// DisplayPort MST streams (DisplayMdpDpu.md 12.7.6, QcomDisplayDpMstStreams) against a packed payload-table sink and a topology
// double: the PBN and slot arithmetic, entering MST (MSTM_CAP, MSTM_CTRL, the table cleared, the source in MST mode) and its failures,
// adding streams in the order table -> source slots and rate governor -> ACT -> ALLOCATE_PAYLOAD, removal that moves the later
// payloads down on both sides, and every failure path of add_stream undone on the sink, the source and the topology.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeQcomDisplayDpMstSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace r = dp_reg::dp_controller;
namespace d = dp_mst_dpcd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Rig {
  FakeDriverTime time;
  RegisterModel link{"link", 0x1000}, mst2{"mst2", 0x200}, mst3{"mst3", 0x200};
  FakeQcomDisplayDpMstSink sink;
  FakeQcomDisplayDpMstTopology topology;
  bool act_stuck = false;
  DpMst source{link, &mst2, &mst3, time};
  DpMstStreams streams{source, sink, time, &topology};

  Rig() {
    link.poke(r::kRegDpMainlinkCtrl, 0x02000001);
    link.define(DpMst::kMstAct).on_write([this](uint64_t v) { if (v & 1) sink.act(); }).on_read([this](uint64_t) -> uint64_t {
      return act_stuck ? 1 : 0;
    });
  }
  uint64_t slots_lo(uint8_t stream) {
    switch (stream) {
      case 0: return link.peek(r::kRegDpDp0Timeslot132);
      case 1: return link.peek(r::kRegDpDp1Timeslot132);
      case 2: return mst2.peek(r::kRegDpMstlinkTimeslot132);
      default: return mst3.peek(r::kRegDpMstlinkTimeslot132);
    }
  }
  // Everything back to "no stream": sink table empty, source slot words zero.
  bool clean() {
    return sink.used() == 0 && slots_lo(0) == 0 && slots_lo(1) == 0 && slots_lo(2) == 0 && slots_lo(3) == 0 &&
           link.peek(r::kRegDpDp0Timeslot3363) == 0 && link.peek(r::kRegDpDp1Timeslot3363) == 0;
  }
};

DpMstStreamRequest mode(uint32_t port, uint32_t pixel_khz, uint32_t bpp) {
  DpMstStreamRequest q;
  q.port = port, q.pixel_khz = pixel_khz, q.bpp = bpp;
  return q;
}

}  // namespace

static void test_arithmetic() {
  // 297 MHz at 24 bpp: 297000 * 24 * 64 * 1006 / 432e6 = 1062.34 -> 1063; 154 MHz at 30 bpp -> 688.3 -> 689.
  CHECK(dp_mst_pbn(297'000, 24 * 16) == 1063);
  CHECK(dp_mst_pbn(154'000, 30 * 16) == 689);
  CHECK(dp_mst_pbn(148'500, 24 * 16) == 532);
  CHECK(dp_mst_pbn(148'500, 8 * 16 + 8) == 189);   // 8.5 bpp (DSC): 148500 * 136 * 64 * 1006 / 6.912e9 = 188.1
  CHECK(dp_mst_pbn(0, 24 * 16) == 0 && dp_mst_pbn(148'500, 0) == 0);
  CHECK(dp_mst_pbn(0xffffffffu, 0xffffffffu) == 0xffffffffu);   // saturates instead of wrapping
  // PBN per slot: HBR x4 = 20, HBR2 x4 = 40, HBR3 x4 = 60, RBR x1 = 3.
  CHECK(dp_mst_slots_for_pbn(532, 270'000, 4) == 27);   // 26.6
  CHECK(dp_mst_slots_for_pbn(540, 270'000, 4) == 27);   // exact
  CHECK(dp_mst_slots_for_pbn(1063, 540'000, 4) == 27);  // 26.575
  CHECK(dp_mst_slots_for_pbn(1063, 810'000, 4) == 18);  // 17.7
  CHECK(dp_mst_slots_for_pbn(10, 162'000, 1) == 4);     // 3.33
  CHECK(dp_mst_slots_for_pbn(0, 270'000, 4) == 0 && dp_mst_slots_for_pbn(1, 0, 4) == 0 && dp_mst_slots_for_pbn(1, 270'000, 0) == 0);
}

static void test_begin_end() {
  {
    Rig rig;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::None && rig.streams.active());
    CHECK(rig.sink.mstm_ctrl == (d::kMstEn | d::kUpReqEn | d::kUpstreamIsSrc));
    CHECK(rig.link.peek(r::kRegDpMainlinkCtrl) == (0x02000001u | DpMst::kMainlinkMstBits) && rig.source.enabled());
    // The clear request went out as one transaction after the status was cleared.
    bool saw_clear = false;
    for (size_t i = 1; i < rig.sink.log.size(); ++i)
      saw_clear |= rig.sink.log[i] == "w 1c0 00 00 3f" && rig.sink.log[i - 1] == "w 2c0 01";
    CHECK(saw_clear && rig.sink.protocol_errors == 0);
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::StreamBusy);
    CHECK(rig.streams.end() == DpMstStreamError::None && !rig.streams.active() && rig.sink.mstm_ctrl == 0);
    CHECK(rig.link.peek(r::kRegDpMainlinkCtrl) == 0x02000001u && !rig.source.enabled());
    CHECK(rig.streams.end() == DpMstStreamError::None);   // twice is harmless
  }
  {
    Rig rig;
    CHECK(rig.streams.begin(270'000, 3) == DpMstStreamError::BadArgument && rig.streams.begin(0, 4) == DpMstStreamError::BadArgument);
    rig.sink.mstm_cap = 0;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::NotMstCapable && rig.sink.mstm_ctrl == 0 && !rig.source.enabled());
  }
  {
    Rig rig;
    rig.sink.fail_address = d::kMstmCap;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::AuxFailed && !rig.streams.active());
  }
  {
    // A table that never reports the clear: MSTM_CTRL is turned back off and the source stays in SST.
    Rig rig;
    rig.sink.never_updated = true;
    const uint64_t t0 = rig.time.now_us();
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::TableTimeout);
    CHECK(rig.time.now_us() - t0 == uint64_t{DpMstStreams::kPolls} * DpMstStreams::kPollUs);
    CHECK(rig.sink.mstm_ctrl == 0 && !rig.source.enabled() && !rig.streams.active());
    CHECK(rig.link.peek(r::kRegDpMainlinkCtrl) == 0x02000001u);
  }
  {
    Rig rig;
    rig.sink.fail_address = d::kPayloadAllocateSet;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::AuxFailed && rig.sink.mstm_ctrl == 0 && !rig.source.enabled());
  }
}

static void test_add_remove() {
  Rig rig;
  CHECK(rig.streams.add_stream(0, mode(1, 148'500, 24)) == DpMstStreamError::NotActive);
  CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::None);
  rig.sink.log.clear();
  // Stream 0: 1080p60 at 24 bpp on HBR x4: PBN 532, 27 slots from 1, VC 1.
  CHECK(rig.streams.add_stream(0, mode(7, 148'500, 24)) == DpMstStreamError::None);
  uint32_t start = 0, count = 0;
  rig.sink.payload(1, &start, &count);
  CHECK(start == 1 && count == 27 && rig.sink.protocol_errors == 0);
  CHECK(rig.slots_lo(0) == (1u << 27) - 1 && rig.link.peek(r::kRegDpDp0Timeslot3363) == 0);
  CHECK(rig.streams.stream(0).active && rig.streams.stream(0).vcpi == 1 && rig.streams.stream(0).pbn == 532);
  CHECK(rig.streams.stream(0).slots.start == 1 && rig.streams.stream(0).slots.count == 27 && rig.streams.next_free_slot() == 28);
  // The rate governor of step 3 for this stream, from the PBN before overheads (QcomDisplayDpMstTest checks the arithmetic itself).
  DpRateGovernorInput rg_in;
  rg_in.pixel_khz = 148'500, rg_in.bpp = 24, rg_in.link_rate_khz = 270'000, rg_in.lanes = 4, rg_in.pbn = 532;
  DpRateGovernor rg;
  CHECK(compute_dp_rate_governor(rg_in, &rg) && rg.x_int >= 105 && rg.x_int <= 106 && rig.link.peek(r::kRegDpDp0Rg) == rg.value());
  // The order: status cleared, the entry, the poll; ACT on the source (seen by the sink), the ACT-handled poll; then the topology.
  CHECK(rig.sink.log.size() >= 4 && rig.sink.log[0] == "w 2c0 01" && rig.sink.log[1] == "w 1c0 01 01 1b" && rig.sink.log[2] == "r 2c0");
  CHECK(rig.sink.acts == 1 && rig.link.writes_to(DpMst::kMstAct) == (std::vector<uint64_t>{1}));
  CHECK(rig.topology.allocations.size() == 1 && rig.topology.allocations[0].port == 7 && rig.topology.allocations[0].vcpi == 1 &&
        rig.topology.allocations[0].pbn == 532);
  CHECK(rig.streams.add_stream(0, mode(7, 148'500, 24)) == DpMstStreamError::StreamBusy);

  // Stream 2 (its own MST block): 2 slots past stream 0; a 25.175 MHz 640x480 at 24 bpp: PBN 91 -> 5 slots at 28..32.
  CHECK(rig.streams.add_stream(2, mode(8, 25'175, 24)) == DpMstStreamError::None);
  CHECK(rig.streams.stream(2).vcpi == 2 && rig.streams.stream(2).pbn == dp_mst_pbn(25'175, 24 * 16));
  const uint32_t c2 = dp_mst_slots_for_pbn(dp_mst_pbn(25'175, 24 * 16), 270'000, 4);
  rig.sink.payload(2, &start, &count);
  CHECK(start == 28 && count == c2 && rig.streams.stream(2).slots.start == 28);
  // Stream 1 after both, crossing the 32/33 split.
  CHECK(rig.streams.add_stream(1, mode(9, 148'500, 24)) == DpMstStreamError::None);
  const uint32_t s1 = 28 + c2;
  rig.sink.payload(3, &start, &count);
  CHECK(start == s1 && count == 27 && rig.streams.stream(1).vcpi == 3);
  // Full: 27 + c2 + 27 slots used, another 27 do not fit.
  CHECK(rig.streams.add_stream(3, mode(10, 148'500, 24)) == DpMstStreamError::NoSlots);
  CHECK(rig.sink.used() == 54 + c2 && rig.slots_lo(3) == 0);

  // Removing stream 0 moves streams 2 and 1 down by 27 on the sink and in the source registers; ALLOCATE_PAYLOAD 0 goes out last.
  rig.topology.allocations.clear();
  CHECK(rig.streams.remove_stream(0) == DpMstStreamError::None);
  CHECK(!rig.streams.stream(0).active && rig.slots_lo(0) == 0 && rig.sink.protocol_errors == 0);
  rig.sink.payload(2, &start, &count);
  CHECK(start == 1 && count == c2 && rig.streams.stream(2).slots.start == 1);
  CHECK(rig.mst2.peek(r::kRegDpMstlinkTimeslot132) == (1u << c2) - 1);
  rig.sink.payload(3, &start, &count);
  CHECK(start == 1 + c2 && rig.streams.stream(1).slots.start == 1 + c2);
  CHECK(rig.slots_lo(1) == ((1ull << 27) - 1) << c2 && rig.link.peek(r::kRegDpDp1Timeslot3363) == 0);
  CHECK(rig.topology.allocations.size() == 1 && rig.topology.allocations[0].vcpi == 1 && rig.topology.allocations[0].pbn == 0);
  CHECK(rig.streams.remove_stream(0) == DpMstStreamError::NoStream && rig.streams.remove_stream(4) == DpMstStreamError::BadArgument);
  // VC 1 is free again and is taken first.
  CHECK(rig.streams.add_stream(0, mode(11, 25'175, 24)) == DpMstStreamError::None && rig.streams.stream(0).vcpi == 1);
  // end() removes everything, last payload first, so no removal moves another.
  const int errors = rig.sink.protocol_errors;
  CHECK(rig.streams.end() == DpMstStreamError::None && rig.clean() && rig.sink.protocol_errors == errors && rig.sink.mstm_ctrl == 0);
}

static void test_overheads_and_bandwidth() {
  Rig rig;
  CHECK(rig.streams.begin(540'000, 4) == DpMstStreamError::None);
  // DSC at 8 bpp with a 1.0625 overhead and FEC 1.03125 (exact binary fractions): PBN 178 -> ceil(178 * 1.0625 * 1.03125) = 196.
  DpMstStreamRequest q = mode(3, 148'500, 8);
  q.dsc_overhead = fixed::fp_frac(17, 16), q.fec_overhead = fixed::fp_frac(33, 32);
  CHECK(dp_mst_pbn(148'500, 8 * 16) == 178);
  CHECK(rig.streams.add_stream(0, q) == DpMstStreamError::None && rig.streams.stream(0).pbn == 196);
  CHECK(rig.streams.stream(0).slots.count == dp_mst_slots_for_pbn(196, 540'000, 4) && rig.topology.allocations.back().pbn == 196);
  // A factor below 1, a missing mode, too little bandwidth on the path, ENUM_PATH_RESOURCES failing.
  DpMstStreamRequest bad = mode(3, 148'500, 24);
  bad.fec_overhead = fixed::fp_frac(1, 2);
  CHECK(rig.streams.add_stream(1, bad) == DpMstStreamError::BadArgument);
  CHECK(rig.streams.add_stream(1, mode(3, 0, 24)) == DpMstStreamError::BadArgument);
  CHECK(rig.streams.add_stream(1, mode(3, 148'500, 0)) == DpMstStreamError::BadArgument);
  CHECK(rig.streams.add_stream(4, mode(3, 148'500, 24)) == DpMstStreamError::BadArgument);
  rig.topology.available = 531;
  CHECK(rig.streams.add_stream(1, mode(3, 148'500, 24)) == DpMstStreamError::NoBandwidth);
  rig.topology.available = 532;
  rig.topology.fail_enum = true;
  CHECK(rig.streams.add_stream(1, mode(3, 148'500, 24)) == DpMstStreamError::TopologyFailed);
  rig.topology.fail_enum = false;
  CHECK(rig.streams.add_stream(1, mode(3, 148'500, 24)) == DpMstStreamError::None);
  CHECK(rig.streams.end() == DpMstStreamError::None && rig.clean());
}

// Each failure of add_stream leaves the sink table, the source slot words and the topology as before the call.
static void test_add_failures() {
  {
    Rig rig;
    DpMstStreams no_topology(rig.source, rig.sink, rig.time, nullptr);
    CHECK(no_topology.begin(270'000, 4) == DpMstStreamError::None);
    CHECK(no_topology.add_stream(0, mode(1, 148'500, 24)) == DpMstStreamError::NoTopology && rig.clean());
    CHECK(no_topology.end() == DpMstStreamError::None);
  }
  {
    // The table never says "updated": the entry is withdrawn.
    Rig rig;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::None);
    rig.sink.never_updated = true;
    CHECK(rig.streams.add_stream(0, mode(1, 148'500, 24)) == DpMstStreamError::TableTimeout);
    CHECK(rig.clean() && !rig.streams.stream(0).active && rig.topology.allocations.empty() && rig.sink.acts == 0);
  }
  {
    Rig rig;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::None);
    rig.sink.fail_address = d::kPayloadAllocateSet;
    CHECK(rig.streams.add_stream(0, mode(1, 148'500, 24)) == DpMstStreamError::AuxFailed && rig.clean());
  }
  {
    // Stream 3 without its register block: the sink entry is withdrawn, nothing else written.
    Rig rig;
    DpMst source(rig.link, &rig.mst2, nullptr, rig.time);
    DpMstStreams streams(source, rig.sink, rig.time, &rig.topology);
    CHECK(streams.begin(270'000, 4) == DpMstStreamError::None);
    CHECK(streams.add_stream(3, mode(1, 148'500, 24)) == DpMstStreamError::NoStream);
    CHECK(rig.clean() && rig.topology.allocations.empty() && rig.sink.acts == 0);
  }
  {
    // The source's ACT never completes: table withdrawn, source slots restored.
    Rig rig;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::None);
    CHECK(rig.streams.add_stream(0, mode(1, 25'175, 24)) == DpMstStreamError::None);
    rig.act_stuck = true;
    CHECK(rig.streams.add_stream(1, mode(2, 148'500, 24)) == DpMstStreamError::ActTimeout);
    CHECK(rig.slots_lo(1) == 0 && rig.sink.used() == rig.streams.stream(0).slots.count && !rig.streams.stream(1).active);
    CHECK(rig.topology.allocations.size() == 1);
    rig.act_stuck = false;
  }
  {
    // The sink never reports the ACT handled.
    Rig rig;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::None);
    rig.sink.never_act = true;
    CHECK(rig.streams.add_stream(0, mode(1, 148'500, 24)) == DpMstStreamError::ActTimeout && rig.clean() && rig.topology.allocations.empty());
  }
  {
    // ALLOCATE_PAYLOAD refused down the path: everything undone, and a release sent for the branches that took it.
    Rig rig;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::None);
    rig.topology.fail_allocate = true;
    CHECK(rig.streams.add_stream(0, mode(4, 148'500, 24)) == DpMstStreamError::TopologyFailed && rig.clean());
    CHECK(rig.topology.allocations.size() == 2 && rig.topology.allocations[1].pbn == 0 && rig.topology.allocations[1].port == 4);
    CHECK(rig.sink.protocol_errors == 0 && !rig.streams.stream(0).active);
    rig.topology.fail_allocate = false;
    CHECK(rig.streams.add_stream(0, mode(4, 148'500, 24)) == DpMstStreamError::None && rig.streams.stream(0).slots.start == 1);
  }
  {
    // Removal goes on past a failed step and forgets the stream; the first failure is reported.
    Rig rig;
    CHECK(rig.streams.begin(270'000, 4) == DpMstStreamError::None);
    CHECK(rig.streams.add_stream(0, mode(4, 148'500, 24)) == DpMstStreamError::None);
    rig.sink.fail_address = d::kPayloadAllocateSet;
    rig.topology.allocations.clear();
    CHECK(rig.streams.remove_stream(0) == DpMstStreamError::AuxFailed && !rig.streams.stream(0).active && rig.slots_lo(0) == 0);
    CHECK(rig.topology.allocations.size() == 1 && rig.topology.allocations[0].pbn == 0);
  }
}

int main() {
  test_arithmetic();
  test_begin_end();
  test_add_remove();
  test_overheads_and_bandwidth();
  test_add_failures();
  if (g_failed) { printf("QcomDisplayDpMstStreamsTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayDpMstStreamsTest: all passed\n");
  return 0;
}
