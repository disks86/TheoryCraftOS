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

// The mode set under GSP-RM (DisplayEvo.md 3.3, 14.4; GspRm.md 12.4) against an RM double that records every control and answers AUX
// transfers from FakeNvEvoDpSink: the AUX channel through DP_AUXCH_CTRL (16-byte pieces, DEFER tried 3 times, NACK and short transfers),
// SOR assignment with the other heads' SORs excluded, DP training through DP_CTRL from the farthest LTTPR down to the sink, each training
// tried 3 times and the next configuration taken when one fails, the SST stream, HDMI and audio controls, release, the refusals, and the
// display device on AD102 lighting the DP monitor through the engine.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvEvoDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRmOutput.hpp"

using namespace hardware::nv_evo;
using nvevotest::FakeNvEvoDpSink;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

// A 1080p60 monitor (EDID 1.3, one detailed timing).
std::vector<uint8_t> edid_1080p() {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x10, e[9] = 0xac;
  e[18] = 1, e[19] = 3, e[20] = 0x80;
  for (int i = 0x26; i < 0x36; ++i) e[i] = 0x01;
  const uint8_t dtd[18] = {0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0, 0, 0, 0, 0, 0x1e};
  for (int i = 0; i < 18; ++i) e[0x36 + i] = dtd[i];
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

// RM: display 0x1 is DP on SOR 0 (connector 0), display 0x4 TMDS on SOR 1 (connector 1).
struct FakeRm final : INvEvoRmDisplay {
  std::vector<std::string> calls;
  FakeNvEvoDpSink sink;
  uint32_t defers = 0;            // AUX: DEFER this many times before answering
  uint32_t aux_reply = rm_aux::kReplyAck;
  uint32_t aux_short = 0;         // AUX: move this many bytes fewer
  std::vector<NvEvoRmDpCtrl> dp;  // every DP_CTRL as sent
  uint32_t fail_bw = 0;           // DP_CTRL: err for this rate
  uint32_t fail_target = ~0u;     // DP_CTRL: err for this target
  NvEvoStatus dp_status = NvEvoStatus::Ok;
  uint32_t assign_sor = ~0u;      // DFP_ASSIGN_SOR: the answer (~0: the lowest not excluded)
  NvEvoStatus assign_status = NvEvoStatus::Ok;
  std::vector<NvEvoRmDpStream> streams;
  bool increased = true;
  std::vector<uint8_t> eld;
  std::vector<uint8_t> edid_dp = edid_1080p();

  NvEvoStatus write_instance_memory(uint64_t, uint64_t) override { return NvEvoStatus::Ok; }
  NvEvoStatus alloc_object(uint32_t, uint32_t) override { return NvEvoStatus::Ok; }
  NvEvoStatus free_object(uint32_t) override { return NvEvoStatus::Ok; }
  NvEvoStatus static_info(uint32_t& mask) override {
    mask = 0xffff;
    return NvEvoStatus::Ok;
  }
  NvEvoStatus load_backlight() override { return NvEvoStatus::Unsupported; }
  NvEvoStatus set_manual_displayport() override { return NvEvoStatus::Ok; }
  NvEvoStatus heads(uint32_t& count, uint32_t& mask) override {
    count = 4, mask = 0xf;
    return NvEvoStatus::Ok;
  }
  NvEvoStatus supported_displays(uint32_t& mask) override {
    mask = 0x105;
    return NvEvoStatus::Ok;
  }
  NvEvoStatus or_info(uint32_t display, NvEvoRmOrInfo& out) override {
    out = NvEvoRmOrInfo{};
    if (display == 0x1) out = NvEvoRmOrInfo{rm_or_type::kSor, 0, sor_protocol::kDpA, 0};
    if (display == 0x4) out = NvEvoRmOrInfo{rm_or_type::kSor, 1, sor_protocol::kTmdsA, 0};
    if (display == 0x100) out = NvEvoRmOrInfo{rm_or_type::kDac, 0, 0, 0};
    return NvEvoStatus::Ok;
  }
  NvEvoStatus connector(uint32_t display, NvEvoRmConnector& out) override {
    out = NvEvoRmConnector{0x40, display == 0x1 ? 0u : display == 0x4 ? 1u : 2u};
    return NvEvoStatus::Ok;
  }
  NvEvoStatus enable_events() override { return NvEvoStatus::Ok; }
  NvEvoStatus register_push_buffer(const NvEvoRmPushBuffer&) override { return NvEvoStatus::Ok; }
  NvEvoStatus alloc_channel(const NvEvoRmChannelAlloc&) override { return NvEvoStatus::Ok; }
  NvEvoStatus connect_state(uint32_t mask, uint32_t& connected) override {
    connected = mask & 0x1;
    return NvEvoStatus::Ok;
  }
  uint32_t edid(uint32_t display, ByteView out) override {
    if (display != 0x1) return 0;
    const size_t n = edid_dp.size() < out.size() ? edid_dp.size() : out.size();
    out.first(n).copy_from(ConstByteView(edid_dp.data(), n));
    return static_cast<uint32_t>(n);
  }

  NvEvoStatus dfp_assign_sor(uint32_t display, uint32_t exclude, bool audio, uint32_t& sor) override {
    char b[64];
    snprintf(b, sizeof(b), "assign %x exclude %x audio %d", display, exclude, audio ? 1 : 0);
    calls.push_back(b);
    sor = assign_sor;
    if (sor == ~0u) {
      for (sor = 0; sor < 4 && (exclude >> sor & 1u); ++sor) {
      }
    }
    return assign_status;
  }
  NvEvoStatus dp_aux(uint32_t, uint32_t cmd, uint32_t address, ByteView data, uint32_t& size, uint32_t& reply) override {
    if (size == 0 || size > rm_aux::kMaxBytes || size != data.size() || !(cmd & rm_aux::kNative)) return NvEvoStatus::BadArgument;
    if (defers != 0) {
      --defers;
      reply = rm_aux::kReplyDefer;
      calls.push_back("aux defer");
      return NvEvoStatus::Ok;
    }
    reply = aux_reply;
    if (reply != rm_aux::kReplyAck) return NvEvoStatus::Ok;
    const bool read = (cmd & 3u) == rm_aux::kRead;
    const bool ok = read ? sink.dpcd_read(address, data) : sink.dpcd_write(address, data);
    if (!ok) return NvEvoStatus::BusError;
    size -= aux_short < size ? aux_short : size;
    return NvEvoStatus::Ok;
  }
  NvEvoStatus dp_ctrl(uint32_t display, NvEvoRmDpCtrl& io) override {
    (void)display;
    dp.push_back(io);
    const uint32_t bw = io.data >> 8 & 0xffu, target = io.data >> 19 & 0xfu;
    io.err = (bw == fail_bw && (io.data & 0x1fu) != 0) || target == fail_target ? 1u : 0u;
    return dp_status;
  }
  NvEvoStatus dp_caps(uint32_t sor, bool& inc) override {
    char b[32];
    snprintf(b, sizeof(b), "dp caps sor%u", sor);
    calls.push_back(b);
    inc = increased;
    return NvEvoStatus::Ok;
  }
  NvEvoStatus dp_config_stream(const NvEvoRmDpStream& s) override {
    streams.push_back(s);
    calls.push_back("stream");
    return NvEvoStatus::Ok;
  }
  NvEvoStatus hdmi_enable(uint32_t display, bool enable) override {
    char b[32];
    snprintf(b, sizeof(b), "hdmi %x %d", display, enable ? 1 : 0);
    calls.push_back(b);
    return NvEvoStatus::Ok;
  }
  NvEvoStatus eld_audio_caps(uint32_t display, ConstByteView e, bool present) override {
    char b[48];
    snprintf(b, sizeof(b), "eld %x %zu pd%d", display, static_cast<size_t>(e.size()), present ? 1 : 0);
    calls.push_back(b);
    eld.assign(e.data(), e.data() + e.size());
    return NvEvoStatus::Ok;
  }
  NvEvoStatus audio_enable(uint32_t display, bool enable) override {
    char b[32];
    snprintf(b, sizeof(b), "audio %x %d", display, enable ? 1 : 0);
    calls.push_back(b);
    return NvEvoStatus::Ok;
  }
  bool called(const std::string& c) const {
    for (const std::string& x : calls) {
      if (x == c) return true;
    }
    return false;
  }
};

void aux() {
  FakeRm rm;
  for (uint32_t i = 0; i < 20; ++i) rm.sink.at(i) = static_cast<uint8_t>(0x40 + i);
  NvEvoRmAux a(rm, 0x1);
  uint8_t buf[20] = {};
  CHECK(a.dpcd_read(0, ByteView(buf, sizeof(buf))) && buf[0] == 0x40 && buf[16] == 0x50 && buf[19] == 0x53);
  CHECK(rm.sink.log().size() == 2 && rm.sink.log()[0].bytes.size() == 16 && rm.sink.log()[1].bytes.size() == 4);
  // Two DEFERs, then the answer; three are too many.
  rm.defers = 2;
  CHECK(a.dpcd_read(0, ByteView(buf, 1)) && buf[0] == 0x40);
  rm.defers = 3;
  CHECK(!a.dpcd_read(0, ByteView(buf, 1)));
  rm.defers = 0;
  rm.aux_reply = rm_aux::kReplyNack;
  CHECK(!a.dpcd_read(0, ByteView(buf, 1)));
  rm.aux_reply = rm_aux::kReplyAck;
  rm.aux_short = 1;
  CHECK(!a.dpcd_read(0, ByteView(buf, 4)));
  rm.aux_short = 0;
  const uint8_t w[18] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
  CHECK(a.dpcd_write(0x100, ConstByteView(w, sizeof(w))) && rm.sink.at(0x100) == 1 && rm.sink.at(0x111) == 18);
  CHECK(rm.sink.writes_to(0x100).size() == 1 && rm.sink.writes_to(0x110).size() == 1);
  CHECK(a.dpcd_read(0, ByteView(buf, 0)));   // nothing to move
}

struct Rig {
  explicit Rig(uint32_t chipset = 0x192) : c(chip(chipset)), fake(c), displays(rm, c, NvEvoRmVersion::R570) {
    ok = displays.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::Ok;
    rm.sink.caps(0x14, dp_bw::kHbr2, 0x84);
    parts.bar0 = &fake.bar, parts.time = &fake.time;
  }
  NvEvoOutputConfig config(uint32_t head, uint32_t index, const NvEvoMode& m) {
    NvEvoOutputConfig cfg;
    cfg.head = head, cfg.dcb_index = index, cfg.mode = m;
    CHECK(displays.output(index, cfg.output));
    return cfg;
  }
  NvEvoChip c;
  drivertest::FakeNvEvoDisplay fake;
  FakeRm rm;
  NvEvoRmDisplay displays;
  NvEvoRmOutputParts parts;
  bool ok = false;
};

NvEvoMode m1080() {
  NvEvoMode m;
  m.clock_khz = 148500, m.hdisplay = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.htotal = 2200;
  m.vdisplay = 1080, m.vsync_start = 1084, m.vsync_end = 1089, m.vtotal = 1125;
  return m;
}

void dp_engine() {
  Rig rig;
  CHECK(rig.ok && rig.displays.display_count() == 3);
  NvEvoRmOutputEngine engine(rig.rm, rig.displays, rig.c, rig.parts);
  CHECK(engine.head_mask() == 0xf);
  // Two LTTPRs: each configuration is trained on repeater 2, then 1, then the sink.
  rig.rm.sink.lttprs(2);
  NvEvoOutputConfig cfg = rig.config(1, 0, m1080());
  cfg.sors_in_use = 0x1;   // head 0 has SOR 0
  NvEvoOutputRoute r;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::Ok);
  CHECK(rig.rm.calls.front() == "assign 1 exclude 1 audio 0" && r.valid && r.type == NvEvoOrType::Sor && r.index == 1);
  CHECK(r.protocol == sor_protocol::kDpA && r.link == 1 && r.dp.lanes == 4 && r.dp.bw == dp_bw::kHbr2 && r.dp.enhanced_framing);
  CHECK(r.depth == 5 && r.bpc == 8);
  CHECK(rig.rm.dp.size() == 3);
  const uint32_t base = rm_dp_cmd::kSetLaneCount | rm_dp_cmd::kSetLinkBw | rm_dp_cmd::kEnhancedFraming;
  CHECK(rig.rm.dp[0].cmd == (base | rm_dp_cmd::kTrainPhyRepeater) && rig.rm.dp[0].data == nv_evo_rm_dp_data(4, 0x14, true, 2));
  CHECK(rig.rm.dp[1].data == nv_evo_rm_dp_data(4, 0x14, true, 1) && rig.rm.dp[2].cmd == base && rig.rm.dp[2].data == nv_evo_rm_dp_data(4, 0x14, true, 0));
  CHECK(nv_evo_rm_dp_data(4, 0x14, true, 2) == (4u | 0x14u << 8 | 1u << 18 | 2u << 19));
  CHECK(rig.rm.sink.writes_to(0xf0003).back() == std::vector<uint8_t>{0xaa});   // the repeaters non-transparent
  // The stream: SST on head 1, SOR 1, sublink A, TU 64, the watermark and symbols of 12.7.7 with RM's increased limits.
  NvEvoDpSstInput in;
  in.pixel_hz = 148500000, in.bw = 0x14, in.lanes = 4, in.depth_bits = 24, in.enhanced_framing = true, in.h_active = 1920, in.h_total = 2200;
  in.increased = true;
  NvEvoDpSst sst;
  CHECK(nv_evo_dp_sst(in, sst) == NvEvoStatus::Ok);
  CHECK(rig.rm.called("dp caps sor1") && rig.rm.streams.size() == 1);
  const NvEvoRmDpStream& s = rig.rm.streams[0];
  CHECK(s.head == 1 && s.sor == 1 && s.link == 0 && s.tu_size == 64 && s.enhanced_framing && s.watermark == sst.watermark);
  CHECK(s.h_blank_symbols == sst.h_symbols && s.v_blank_symbols == sst.v_symbols);
  // No audio asked: finish does nothing. Release: the link down (lane count 0).
  CHECK(engine.finish(cfg, r) == NvEvoStatus::Ok && !r.audio);
  CHECK(engine.release(cfg, r) == NvEvoStatus::Ok && !r.valid && (rig.rm.dp.back().data & 0x1fu) == 0);

  // HBR2 never trains (repeater 2 refuses it three times): the next configuration with the same bandwidth and more lanes, HBR x4.
  rig.rm.dp.clear();
  rig.rm.fail_bw = 0x14;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::Ok && r.dp.bw == dp_bw::kHbr && r.dp.lanes == 4);
  CHECK(rig.rm.dp.size() == 6 && (rig.rm.dp[2].data >> 8 & 0xffu) == 0x14 && (rig.rm.dp[3].data >> 8 & 0xffu) == 0x0a);
  CHECK(engine.release(cfg, r) == NvEvoStatus::Ok);
  // Nothing trains on the sink: TrainingFailed, every configuration tried, nothing left.
  rig.rm.fail_bw = 0;
  rig.rm.fail_target = 0;
  rig.rm.dp.clear();
  rig.rm.streams.clear();
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::TrainingFailed && !r.valid && rig.rm.streams.empty());
  CHECK(rig.rm.dp.size() > 9);
  rig.rm.fail_target = ~0u;
  // An RM failure is passed up at once.
  rig.rm.dp_status = NvEvoStatus::DeviceLost;
  rig.rm.dp.clear();
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::DeviceLost && rig.rm.dp.size() == 1);
  rig.rm.dp_status = NvEvoStatus::Ok;
  // The sink does not answer: the capabilities cannot be read.
  rig.rm.aux_reply = rm_aux::kReplyNack;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::BusError && !r.valid);
  rig.rm.aux_reply = rm_aux::kReplyAck;
}

void tmds_and_refusals() {
  Rig rig;
  NvEvoRmOutputEngine engine(rig.rm, rig.displays, rig.c, rig.parts);
  // HDMI with audio: SOR assigned with the audio flag, HDMI on, the AVI infoframe in the SOR's registers; then the ELD and audio.
  NvEvoOutputConfig cfg = rig.config(0, 1, m1080());
  cfg.hdmi_sink = true, cfg.audio = true;
  const uint8_t eld[8] = {0x10, 0, 1, 0, 0, 0, 0, 0};
  cfg.eld = ConstByteView(eld, sizeof(eld));
  NvEvoOutputRoute r;
  const size_t writes = rig.fake.bar.writes().size();
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::Ok);
  CHECK(r.index == 0 && r.protocol == sor_protocol::kTmdsA && r.hdmi && rig.fake.bar.writes().size() > writes);
  CHECK(rig.rm.calls == std::vector<std::string>({"assign 4 exclude 0 audio 1", "hdmi 4 1"}));
  CHECK(engine.finish(cfg, r) == NvEvoStatus::Ok && r.audio && rig.rm.eld.size() == 8);
  CHECK(rig.rm.called("eld 4 8 pd1") && rig.rm.calls.back() == "audio 4 1");
  rig.rm.calls.clear();
  CHECK(engine.release(cfg, r) == NvEvoStatus::Ok && !r.valid);
  CHECK(rig.rm.calls == std::vector<std::string>({"audio 4 0", "eld 4 0 pd0", "hdmi 4 0"}));
  CHECK(engine.finish(cfg, r) == NvEvoStatus::BadArgument && engine.release(cfg, r) == NvEvoStatus::BadArgument);
  // A DVI monitor: no HDMI, no audio.
  rig.rm.calls.clear();
  cfg.hdmi_sink = false, cfg.audio = false;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::Ok && !r.hdmi && engine.finish(cfg, r) == NvEvoStatus::Ok && !r.audio);
  CHECK(engine.release(cfg, r) == NvEvoStatus::Ok && rig.rm.calls.size() == 1);
  // RM gives a SOR another head drives, or one past the four: BadArgument. An RM failure passes up.
  cfg.sors_in_use = 0x2;
  rig.rm.assign_sor = 1;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::BadArgument && !r.valid);
  rig.rm.assign_sor = 7;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::BadArgument);
  rig.rm.assign_sor = ~0u;
  rig.rm.assign_status = NvEvoStatus::Timeout;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::Timeout);
  rig.rm.assign_status = NvEvoStatus::Ok;
  // A DAC display, an unknown display, a head RM does not have.
  NvEvoOutputConfig dac;
  dac.dcb_index = 2, dac.mode = m1080();
  CHECK(rig.displays.output(2, dac.output));
  CHECK(engine.prepare(dac, r) == NvEvoStatus::Unsupported);
  NvEvoOutputConfig unknown = cfg;
  unknown.dcb_index = 9;
  CHECK(engine.prepare(unknown, r) == NvEvoStatus::BadArgument);
  NvEvoOutputConfig head8 = cfg;
  head8.head = 8;
  CHECK(engine.prepare(head8, r) == NvEvoStatus::BadArgument);
}

// The display device on AD102 under GSP-RM: the DP monitor is lit through RM on head 0 and shown through window 0.
void device_on_rm() {
  Rig rig;
  struct Channel {
    Channel(const NvEvoChip& c, drivertest::FakeNvEvoDisplay& fake, NvEvoChannelKind kind, uint32_t index) : ring(1024, 0) {
      NvEvoChannelId id;
      CHECK(nv_evo_channel(c, kind, index, id) == NvEvoStatus::Ok);
      user = nv_evo_user_area(c, id);
      push.emplace_back(c, fake.bar, fake.time, user, ArrayView<uint32_t>(ring.data(), ring.size()), NvEvoMemory::Vram);
      fake.attach_ring(user.offset, ArrayView<const uint32_t>(ring.data(), ring.size()));
    }
    std::vector<uint32_t> ring;
    NvEvoUserArea user;
    std::vector<NvEvoPushBuffer> push;
  };
  Channel core(rig.c, rig.fake, NvEvoChannelKind::Core, 0);
  std::vector<Channel> windows;
  windows.reserve(2);
  for (uint32_t w = 0; w < 2; ++w) windows.emplace_back(rig.c, rig.fake, NvEvoChannelKind::Window, w);
  NvEvoPushBuffer* wp[2] = {&windows[0].push[0], &windows[1].push[0]};
  std::vector<uint32_t> sync(0x400, 0);
  bool notify = false;
  uint32_t updates = 0;
  rig.fake.on_method = [&](uint32_t user, uint32_t method, uint32_t data) {
    if (user != core.user.offset) return;
    if (method == 0x20c) notify = (data >> 12 & 1u) != 0;
    if (method == 0x200) {
      ++updates;
      if (notify) rig.fake.time.at(300, [&sync] { sync[0] = 2u << 30; });
    }
  };
  std::vector<uint8_t> vram(16u << 20, 0);
  NvEvoScanoutMemory memory;
  memory.cpu = ByteView(vram.data(), vram.size());
  memory.image = NvEvoSurfaceRef{0, 0x100000, surface_target::kVram};
  NvEvoBootState boot;
  NvEvoRmOutputEngine engine(rig.rm, rig.displays, rig.c, rig.parts);
  NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.displays, rig.displays, core.push[0], ArrayView<NvEvoPushBuffer* const>(wp, 2),
                         ArrayView<uint32_t>(sync.data(), sync.size()), memory, boot, "NVIDIA AD102", &engine);
  CHECK(dev.initialize());
  CHECK(dev.last_error() == NvEvoDisplayError::None && dev.head_connector(0) == 0 && dev.width() == 1920 && updates == 1);
  NvEvoOutputRoute r;
  CHECK(dev.head_route(0, r) && r.index == 0 && r.dp.lanes == 4 && rig.rm.called("assign 1 exclude 0 audio 0") && rig.rm.streams.size() == 1);
  NvEvoMethodList ref;
  NvEvoOrControl oc;
  oc.type = NvEvoOrType::Sor, oc.index = 0, oc.head_mask = 1, oc.protocol = sor_protocol::kDpA, oc.pixel_depth = 5;
  CHECK(nv_evo_or_control(rig.c, oc, ref) == NvEvoStatus::Ok);
  CHECK(rig.fake.method_value(core.user.offset, ref.offsets()[0]) == ref.data()[0]);
  CHECK(!rig.fake.methods(windows[0].user.offset).empty());
  // The same monitor at 1280x720 (no such timing): scaled on 1080p, no second training.
  const size_t trainings = rig.rm.dp.size();
  CHECK(dev.set_display_mode(0, 1280, 720) && rig.rm.dp.size() == trainings && updates == 2);
}

}  // namespace

int main() {
  aux();
  dp_engine();
  tmds_and_refusals();
  device_on_rm();
  if (g_failed) {
    printf("NvEvoRmOutputTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoRmOutputTest: all passed\n");
  return 0;
}
