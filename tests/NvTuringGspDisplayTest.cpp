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

// NvTuringGspDisplay, the display through GSP-RM (status file H3), on TU104 with 535.113.01 and GA104 / AD104 with 570.144: the RM calls
// of DisplayEvo's INvEvoRmDisplay encoded on a real NvGspRmClient over the GspRm unit's RPC rig (tests/FakeNvGspRmRig.hpp, read only),
// byte by byte against GspRm.md 12 and the structure tables; RM's statuses turned into DisplayEvo's; then the whole start against that rig
// with DisplayEvo's register model (tests/FakeNvEvoDisplay.hpp, read only) as BAR0: the RPC order of 12.2, the instance memory written
// through the display memory (ctxdmas at 0x2000 and 0x2020 over the sync buffer and the scanout area, RAMHT entries for the core and
// window 2h of every head), the push buffers told to RM as coherent system memory, the core init methods, a DVI monitor lit through
// RM's SOR assignment, the vector on the interrupt path; a failure at every step with everything given back (RM objects, events,
// VRAM, DMA blocks, the vector); stop and start with the channels' PUTs given back to RM; abandon without RPCs; hot plug through RM's
// events; RM refusing a free (the memory kept until it lets go).
#include <string.h>
#include <map>
#include <set>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvGspRmRig.hpp"
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspHost.hpp"

using namespace hardware::nv_turing;
namespace ev = hardware::nv_evo;
namespace gsp = hardware::nv_gsp;
using ES = ev::NvEvoStatus;
using Step = NvTuringGspDisplayStep;
using drivertest::Bytes;
using drivertest::rd32;
using drivertest::rd64;
using drivertest::wr32;

namespace {

// The commands of GspRm.md 12 (GspRm.Constants.md), spelled out here so that the test does not read them from the code under test.
constexpr uint32_t kWriteInstMem = 0x20800a49, kStaticInfo = 0x20800a01, kBrightc = 0x20800ac6, kManualDp = 0x731365, kNumHeads = 0x730102,
                   kHeadMask = 0x730287, kSupported535 = 0x730120, kSupported570 = 0x730107, kOrInfo = 0x73028b, kConnector = 0x730250,
                   kPushbuffer = 0x20800a58, kAssignSor = 0x731152, kConnect535 = 0x730122, kConnect570 = 0x730108, kEdid = 0x730245,
                   kDpCtrl = 0x731343, kAux = 0x731341, kDpCaps = 0x731369;
constexpr uint32_t kCommonHandle = 0x00730000;
constexpr gsp::NvGspInternal kInternal{0xc1e00002, 0x5d1d0002};
constexpr uint32_t kVector = 152;   // any vector of the tree: the display's own comes from RM's table
constexpr uint32_t kTmds = 0x100;   // display ID of the board's DVI output (SOR 0, TMDS A)
constexpr uint32_t kDp = 0x1;       // display ID of a DP output used by the call tests

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

std::vector<uint8_t> edid_1080p() {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x10, e[9] = 0xac;
  e[18] = 1, e[19] = 3, e[20] = 0x80;   // EDID 1.3, digital
  e[0x23] = 0x20;
  for (int i = 0x26; i < 0x36; ++i) e[i] = 0x01;
  // 1920x1080 at 60 Hz, 148.5 MHz.
  const uint8_t dtd[18] = {0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0, 0, 0, 0, 0, 0x1e};
  for (int i = 0; i < 18; ++i) e[0x36 + i] = dtd[i];
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

// The display instance memory, faked: 64 KiB VRAM blocks at 0x2000_0000 + 64 KiB n, each write kept.
class FakeInstanceMemory final : public INvTuringGspDisplayMemory {
 public:
  bool allocate_instance(uint64_t* address) override {
    ++allocations;
    if (fail_allocate) return false;
    *address = 0x20000000ull + uint64_t{next_++} * 0x10000;
    if (misaligned) *address += 0x1000;
    live.insert(*address);
    return true;
  }
  void free_instance(uint64_t address) override {
    if (live.erase(address) == 0) ++bad_frees;
  }
  bool write_instance(uint64_t address, ConstByteView bytes) override {
    ++writes;
    if (fail_write) return false;
    if (live.count(address) == 0) ++bad_writes;
    written.assign(bytes.data(), bytes.data() + bytes.size());
    written_at = address;
    return true;
  }
  uint32_t word(uint64_t offset) const { return rd32(written, offset); }

  std::set<uint64_t> live;
  std::vector<uint8_t> written;
  uint64_t written_at = 0;
  uint32_t allocations = 0, writes = 0, bad_frees = 0, bad_writes = 0;
  bool fail_allocate = false, fail_write = false, misaligned = false;

 private:
  uint32_t next_ = 0;
};

uint32_t supported_cmd(gsp::NvGspVersion v) { return v == gsp::NvGspVersion::R535 ? kSupported535 : kSupported570; }
uint32_t connect_cmd(gsp::NvGspVersion v) { return v == gsp::NvGspVersion::R535 ? kConnect535 : kConnect570; }

struct Rig {
  explicit Rig(uint16_t chipset, gsp::NvGspVersion v = gsp::NvGspVersion::R535)
      : tu(chip(chipset)), evo(ev::nv_evo_identify_chipset(chipset).has_value() ? *ev::nv_evo_identify_chipset(chipset) : ev::NvEvoChip{}),
        rig(v), client(rig.rpc), fake(evo), irq(fake.bar), version(v) {
    CHECK(rig.up());
    CHECK(client.create(1, StringView("display")).ok());
    rig.rm.clear_logs();
    (void)irq.start(nullptr, nullptr, "nv-turing-gsp-display-test");
    serve();
  }

  // A board with one DVI output (display 0x100: SOR 0, TMDS A, connector 0), four heads, windows 0 to 7.
  void serve() {
    drivertest::RmObjectModel& rm = rig.rm;
    rm.controls[kStaticInfo] = [](Bytes& p) {
      wr32(p, 0x04, 0xff);   // windowPresentMask
      wr32(p, 0x0c, 4);      // numHeads
    };
    rm.controls[kNumHeads] = [](Bytes& p) { wr32(p, 0x08, 4); };
    rm.controls[kHeadMask] = [](Bytes& p) { wr32(p, 0x04, 0xf); };
    rm.controls[supported_cmd(version)] = [](Bytes& p) { wr32(p, 0x04, kTmds); };
    rm.controls[kOrInfo] = [](Bytes& p) {
      wr32(p, 0x08, 0);   // index
      wr32(p, 0x0c, 2);   // SOR
      wr32(p, 0x10, 1);   // SINGLE_TMDS_A
      wr32(p, 0x1c, 0);   // on chip
    };
    rm.controls[kConnector] = [](Bytes& p) {
      wr32(p, 0x10, 1);      // count
      wr32(p, 0x14, 0);      // entry 0: index
      wr32(p, 0x18, 0x61);   // type
      wr32(p, 0x1c, 0);      // location
    };
    rm.controls[connect_cmd(version)] = [this](Bytes& p) { wr32(p, 0x08, rd32(p, 0x08) & connected); };
    rm.controls[kEdid] = [this](Bytes& p) {
      namespace E = gsp::r535::NV0073_CTRL_SPECIFIC_GET_EDID_V2_PARAMS;
      ++edid_reads;
      const bool present = (rd32(p, E::kDisplayId) & connected) != 0;   // no monitor, no EDID
      wr32(p, E::kBufferSize, present ? static_cast<uint32_t>(monitor.size()) : 0u);
      if (present && !monitor.empty()) memcpy(p.data() + E::kEdidBuffer, monitor.data(), monitor.size());
    };
    rm.controls[kAssignSor] = [](Bytes& p) {
      namespace A = gsp::r535::NV0073_CTRL_DFP_ASSIGN_SOR_PARAMS;
      wr32(p, A::kSorAssignListWithTag + 0, rd32(p, A::kDisplayId));   // SOR 0 takes the display
      wr32(p, A::kSorAssignListWithTag + 4, 1);
    };
    // The push buffers are told to RM before their channel exists: the engine model gets their CPU view then.
    rm.controls[kPushbuffer] = [this](Bytes&) { attach(); };
    fake.on_method = [this](uint32_t user, uint32_t method, uint32_t data) {
      if (user != 0x680000u) return;
      if (method == 0x20c) notify = (data >> 12 & 1u) != 0;
      if (method == 0x200) {
        ++updates;
        if (notify) fake.time.at(300, [this] { sync_word(0, 2u << 30); });
      }
    };
  }
  void attach() {
    const ByteView block = display.block().view();
    if (block.size() != kNvTuringGspDisplayBlockBytes) return;
    const auto ring = [&](uint64_t offset) {
      return ArrayView<const uint32_t>(reinterpret_cast<const uint32_t*>(block.data() + offset), ev::kNvEvoPushBytes / 4);
    };
    fake.attach_ring(0x680000u, ring(kNvTuringGspDisplayCorePushOffset));
    for (uint32_t w = 0; w < kNvTuringGspDisplayWindows; ++w) {
      fake.attach_ring(0x690000u + w * 0x1000u, ring(kNvTuringGspDisplayWindowPushOffset + w * ev::kNvEvoPushBytes));
    }
  }
  void sync_word(uint32_t index, uint32_t value) {
    const ByteView block = display.block().view();
    if (block.size() >= (index + 1) * 4) memcpy(block.data() + index * 4, &value, 4);
  }

  NvTuringGspDisplayConfig config() {
    NvTuringGspDisplayConfig c;
    c.allocator = &arena;
    c.bar0 = &fake.bar;
    c.time = &fake.time;
    c.chip = &tu;
    c.client = &client;
    c.internal = kInternal;
    c.memory = &memory;
    c.irq = &irq;
    c.vectors.stall = kVector;
    c.vectors_valid = true;
    return c;
  }

  // Every RM object allocated since the logs were cleared that has not been freed (the client's own excluded).
  std::vector<uint32_t> live_objects() const {
    std::vector<uint32_t> live;
    for (const drivertest::RmAlloc& a : rig.rm.allocs) {
      bool freed = rig.rm.alloc_status.count(a.class_id) != 0;   // refused: RM made nothing
      for (const drivertest::RmFree& f : rig.rm.frees) freed |= f.object == a.object;
      if (!freed) live.push_back(a.object);
    }
    return live;
  }
  bool clean() {
    return live_objects().empty() && memory.live.empty() && memory.bad_frees == 0 && arena.live_device_allocations() == 0 &&
           !irq.registered(kVector) && display.display() == nullptr && !display.running();
  }
  uint32_t object_class(uint32_t object) const {
    const drivertest::RmAlloc* a = rig.rm.find_alloc(object);
    return a != nullptr ? a->class_id : 0;
  }

  NvTuringChip tu;
  ev::NvEvoChip evo;
  drivertest::DmaArena arena{48ull << 20};
  drivertest::RmRig rig;
  gsp::NvGspRmClient client;
  drivertest::FakeNvEvoDisplay fake;
  NvTuringIrq irq;
  FakeInstanceMemory memory;
  gsp::NvGspVersion version;
  NvTuringGspDisplay display;
  std::vector<uint8_t> monitor = edid_1080p();
  uint32_t connected = kTmds;
  uint32_t edid_reads = 0, updates = 0;
  bool notify = false;
};

// --- statuses

void statuses() {
  using RS = gsp::NvGspRpcStatus;
  const auto map = [](RS s, uint32_t rm = 0) {
    gsp::NvGspRmResult r;
    r.status = s;
    r.rm_status = rm;
    return nv_turing_rm_display_status(r);
  };
  CHECK(map(RS::Ok) == ES::Ok);
  CHECK(map(RS::Timeout) == ES::Timeout);
  CHECK(map(RS::NotInVersion) == ES::Unsupported);
  CHECK(map(RS::RmInvalid, 0x56) == ES::Unsupported);   // NV_ERR_NOT_SUPPORTED
  CHECK(map(RS::RmInvalid, 0x1f) == ES::BusError);
  CHECK(map(RS::OutOfMemory) == ES::NoSpace);
  CHECK(map(RS::RmNoMemory) == ES::NoSpace);
  CHECK(map(RS::InvalidArgument) == ES::BadArgument);
  CHECK(map(RS::BadReply) == ES::BusError);
  CHECK(strcmp(nv_turing_gsp_display_step_name(Step::Instance), "instance memory") == 0);
}

// --- the calls, byte by byte

void calls(gsp::NvGspVersion v) {
  Rig r(0x174, v);
  NvTuringRmDisplayCalls calls(r.client, kInternal, r.fake.time, 0xc670);
  drivertest::RmObjectModel& rm = r.rig.rm;
  CHECK(calls.version() == (v == gsp::NvGspVersion::R535 ? ev::NvEvoRmVersion::R535 : ev::NvEvoRmVersion::R570));

  // 12.2 step 1 on RM's internal client and subdevice.
  CHECK(calls.write_instance_memory(0x7ff00000ull, 0x10000) == ES::Ok);
  const drivertest::RmControl* c = rm.last_control(kWriteInstMem);
  CHECK(c != nullptr && c->client == kInternal.client && c->object == kInternal.subdevice && c->params.size() == 0x18);
  if (c != nullptr) CHECK(rd64(c->params, 0) == 0x7ff00000ull && rd64(c->params, 8) == 0x10000 && rd32(c->params, 0x10) == 2 && rd32(c->params, 0x14) == 2);

  // Objects under the device; channels under the root object.
  CHECK(calls.alloc_object(kCommonHandle, 0x73) == ES::Ok);
  CHECK(rm.allocs.back().parent == r.client.device() && rm.allocs.back().object == kCommonHandle && rm.allocs.back().class_id == 0x73);
  CHECK(calls.alloc_object(0, 0x73) == ES::BadArgument);
  CHECK(calls.free_object(kCommonHandle) == ES::Ok && rm.frees.back().object == kCommonHandle);

  uint32_t mask = 0, count = 0;
  CHECK(calls.static_info(mask) == ES::Ok && mask == 0xff);
  c = rm.last_control(kStaticInfo);
  CHECK(c != nullptr && c->object == kInternal.subdevice && c->params.size() == (v == gsp::NvGspVersion::R535 ? 0x1cu : 0x24u));

  // No platform table: RM is not asked.
  const size_t before = rm.calls.size();
  CHECK(calls.load_backlight() == ES::Unsupported && rm.calls.size() == before);
  const uint8_t table[5] = {1, 2, 3, 4, 5};
  calls.set_backlight_table(ConstByteView(table, sizeof(table)));
  CHECK(calls.load_backlight() == ES::Ok);
  c = rm.last_control(kBrightc);
  CHECK(c != nullptr && c->params.size() == 0x1008 && (c->params[4] | c->params[5] << 8) == 5 && c->params[6] == 1 && c->params[10] == 5);
  rm.control_status[kBrightc] = 0x56;
  CHECK(calls.load_backlight() == ES::Unsupported);
  std::vector<uint8_t> big(4097, 0);
  calls.set_backlight_table(ConstByteView(big.data(), big.size()));
  CHECK(calls.load_backlight() == ES::BadArgument);

  CHECK(calls.set_manual_displayport() == ES::Ok);
  c = rm.last_control(kManualDp);
  CHECK(c != nullptr && c->client == r.client.client() && c->object == kCommonHandle && c->params.size() == 4);
  CHECK(calls.heads(count, mask) == ES::Ok && count == 4 && mask == 0xf);
  CHECK(calls.supported_displays(mask) == ES::Ok && mask == kTmds && rm.last_control(supported_cmd(v)) != nullptr);
  CHECK(rm.last_control(v == gsp::NvGspVersion::R535 ? kSupported570 : kSupported535) == nullptr);

  ev::NvEvoRmOrInfo oi;
  CHECK(calls.or_info(kTmds, oi) == ES::Ok && oi.type == 2 && oi.index == 0 && oi.protocol == 1 && oi.location == 0);
  CHECK(rd32(rm.last_control(kOrInfo)->params, 4) == kTmds);
  CHECK(calls.or_info(0x3, oi) == ES::BadArgument);   // not one display
  ev::NvEvoRmConnector con;
  CHECK(calls.connector(kTmds, con) == ES::Ok && con.type == 0x61 && con.location == 0);
  rm.controls[kConnector] = [](Bytes& p) { wr32(p, 0x10, 0); };
  CHECK(calls.connector(kTmds, con) == ES::Ok && con.type == 0 && con.location == 8);   // no entry: the display's own bit
  rm.controls[kConnector] = [](Bytes& p) { wr32(p, 0x10, 5); };
  CHECK(calls.connector(kTmds, con) == ES::BusError);                                     // more entries than the structure holds

  // Events: HOTPLUG (1) and DP_IRQ (7), each once.
  calls.set_event_cookies(11, 22);
  CHECK(calls.enable_events() == ES::Ok && calls.hotplug_event() != 0 && calls.dp_irq_event() != 0);
  CHECK(calls.enable_events() == ES::BadArgument);
  CHECK(calls.free_events() == ES::Ok && calls.hotplug_event() == 0 && calls.dp_irq_event() == 0);

  // The push buffer: coherent system memory.
  ev::NvEvoRmPushBuffer pb;
  pb.address_space = ev::rm_address_space::kSysmem;
  pb.cache_snoop = true;
  pb.physical = 0x12345000;
  pb.limit = 0xfff;
  pb.hclass = 0xc67d;
  pb.channel_instance = 0;
  pb.valid = true;
  CHECK(calls.register_push_buffer(pb) == ES::Ok);
  c = rm.last_control(kPushbuffer);
  CHECK(c != nullptr && c->object == kInternal.subdevice);
  if (c != nullptr && v == gsp::NvGspVersion::R535) {
    namespace P = gsp::r535::NV2080_CTRL_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER_PARAMS;
    CHECK(rd64(c->params, P::kPhysicalAddr) == 0x12345000 && rd64(c->params, P::kLimit) == 0xfff && rd32(c->params, P::kHclass) == 0xc67d &&
          rd32(c->params, P::kCacheSnoop) == 1 && c->params[P::kValid] == 1);
  }
  pb.hclass = 0xc671;
  CHECK(calls.register_push_buffer(pb) == ES::BadArgument);

  ev::NvEvoRmChannelAlloc ca;
  ca.handle = 0xc67e0002;
  ca.hclass = 0xc67e;
  ca.channel_instance = 2;
  ca.offset = 0x40;
  CHECK(calls.alloc_channel(ca) == ES::Ok);
  CHECK(rm.allocs.back().parent == 0xc6700000u && rm.allocs.back().object == 0xc67e0002u && rm.allocs.back().class_id == 0xc67e);
  CHECK(rd32(rm.allocs.back().params, 0) == 2 && rd32(rm.allocs.back().params, 0x0c) == 0x40);

  uint32_t connected = 0;
  CHECK(calls.connect_state(kTmds | kDp, connected) == ES::Ok && connected == kTmds);
  CHECK(rd32(rm.last_control(connect_cmd(v))->params, 8) == (kTmds | kDp));

  uint8_t edid[256] = {};
  CHECK(calls.edid(kTmds, ByteView(edid, sizeof(edid))) == 128 && edid[1] == 0xff && edid[127] == r.monitor[127]);
  uint8_t small[16] = {};
  CHECK(calls.edid(kTmds, ByteView(small, sizeof(small))) == 128 && small[8] == 0x10);   // the size RM gave, the bytes that fit
  rm.control_status[kEdid] = 0x1f;
  CHECK(calls.edid(kTmds, ByteView(edid, sizeof(edid))) == 0);
  rm.control_status.erase(kEdid);

  uint32_t sor = 9;
  CHECK(calls.dfp_assign_sor(kTmds, 0x2, false, sor) == ES::Ok && sor == 0);
  CHECK(rm.last_control(kAssignSor)->params[8] == 0x2);

  // DP_CTRL: one call, the results read back.
  rm.controls[kDpCtrl] = [](Bytes& p) {
    wr32(p, 0x0c, rd32(p, 0x0c) | 0x80);
    wr32(p, 0x10, 3);
    wr32(p, 0x14, 7);
  };
  ev::NvEvoRmDpCtrl io;
  io.cmd = 0x3;
  io.data = 0x0a04;
  CHECK(calls.dp_ctrl(kDp, io) == ES::Ok && io.data == 0x0a84 && io.err == 3 && io.retry_time_ms == 7);
  c = rm.last_control(kDpCtrl);
  CHECK(c != nullptr && rd32(c->params, 4) == kDp && rd32(c->params, 8) == 0x3 && c->params.size() == 0x1c);
  CHECK(calls.dp_ctrl(0, io) == ES::BadArgument);

  // AUX: bounded by the view and by 16 bytes; RM's size after the transfer is what moved.
  rm.controls[kAux] = [](Bytes& p) {
    wr32(p, 0x24, 2);   // size: two bytes moved
    wr32(p, 0x28, 0);   // replyType ACK
    p[0x14] = 0xaa, p[0x15] = 0xbb;
  };
  uint8_t aux[16] = {};
  uint32_t size = 4, reply = 9;
  CHECK(calls.dp_aux(kDp, ev::rm_aux::kRead | ev::rm_aux::kNative, 0x100, ByteView(aux, sizeof(aux)), size, reply) == ES::Ok);
  CHECK(size == 2 && reply == 0 && aux[0] == 0xaa && aux[1] == 0xbb);
  c = rm.last_control(kAux);
  CHECK(c != nullptr && rd32(c->params, 4) == kDp && rd32(c->params, 0x10) == 0x100 && rd32(c->params, 0x24) == 3);   // length field: bytes - 1
  rm.controls[kAux] = [](Bytes& p) { wr32(p, 0x24, 9); };   // more than was asked for: never believed
  size = 4;
  CHECK(calls.dp_aux(kDp, ev::rm_aux::kRead | ev::rm_aux::kNative, 0x100, ByteView(aux, sizeof(aux)), size, reply) == ES::Ok && size == 4);
  size = 17;
  CHECK(calls.dp_aux(kDp, 0, 0, ByteView(aux, sizeof(aux)), size, reply) == ES::BadArgument && size == 0);
  size = 8;
  CHECK(calls.dp_aux(kDp, 0, 0, ByteView(aux, 4), size, reply) == ES::BadArgument);

  bool watermark = true;
  rm.controls[kDpCaps] = [](Bytes&) {};
  CHECK(calls.dp_caps(0, watermark) == ES::Ok && !watermark);
  CHECK(calls.hdmi_enable(kTmds, true) == ES::Ok);
  uint8_t eld[97] = {};
  CHECK(calls.eld_audio_caps(kTmds, ConstByteView(eld, sizeof(eld)), true) == ES::BadArgument);
  CHECK(calls.eld_audio_caps(kTmds, ConstByteView(eld, 20), true) == ES::Ok);
  CHECK(calls.audio_enable(kTmds, false) == ES::Ok);

  // RM statuses: refused, not supported, no reply.
  rm.control_status[kOrInfo] = 0x1f;
  CHECK(calls.or_info(kTmds, oi) == ES::BusError && calls.last_error().rm_status == 0x1f);
  rm.control_status[kOrInfo] = 0x56;
  CHECK(calls.or_info(kTmds, oi) == ES::Unsupported);
  rm.control_status.erase(kOrInfo);
  rm.no_reply.insert(drivertest::FakeNvGspRm::kControl);
  CHECK(calls.heads(count, mask) == ES::Timeout && count == 0 && mask == 0);
}

// --- the whole start

uint32_t user_of(const ev::NvEvoChip& chip, ev::NvEvoChannelKind kind, uint32_t index) {
  ev::NvEvoChannelId id;
  if (ev::nv_evo_channel(chip, kind, index, id) != ES::Ok) return 0;
  return ev::nv_evo_user_area(chip, id).offset;
}

bool ramht_has(const std::vector<uint8_t>& instance, uint32_t handle, uint32_t client, uint32_t channel, uint32_t object) {
  uint32_t context = 0;
  if (ev::nv_evo_rm_ramht_context(client, object, channel, context) != ES::Ok) return false;
  for (uint32_t slot = 0; slot < ev::kNvEvoRmRamhtEntries; ++slot) {
    if (rd32(instance, slot * 8) == handle && rd32(instance, slot * 8 + 4) == context) return true;
  }
  return false;
}

void start_and_stop(uint16_t chipset, gsp::NvGspVersion v) {
  Rig r(chipset, v);
  CHECK(r.evo.has_ctxdma && r.evo.gsp != ev::NvEvoGsp::Never);
  CHECK(user_of(r.evo, ev::NvEvoChannelKind::Core, 0) == 0x680000u && user_of(r.evo, ev::NvEvoChannelKind::Window, 2) == 0x692000u);
  const ES started = r.display.start(r.config());
  CHECK(started == ES::Ok);
  if (started != ES::Ok) {
    printf("  start of 0x%x: %s at %s\n", chipset, ev::nv_evo_status_name(started), nv_turing_gsp_display_step_name(r.display.step()));
    return;
  }
  CHECK(r.display.running() && r.display.lit() && r.display.display() != nullptr);
  CHECK(r.display.display()->width() == 1920 && r.display.display()->height() == 1080);
  const drivertest::RmObjectModel& rm = r.rig.rm;

  // 12.2: the instance memory told to RM first, then the common object, the information, the events and the root object.
  CHECK(!rm.order.empty() && rm.order[0] == "control 0x20800a49");
  const drivertest::RmControl* inst = rm.last_control(kWriteInstMem);
  CHECK(inst != nullptr && rd64(inst->params, 0) == r.display.instance_address() && rd64(inst->params, 8) == 0x10000);
  CHECK(r.object_class(kCommonHandle) == 0x73);
  const uint32_t root = r.tu.display_classes.display;
  CHECK(r.object_class(root << 16) == root);
  CHECK(r.rig.rm.find_alloc(root << 16) != nullptr && r.rig.rm.find_alloc(root << 16)->parent == r.client.device());
  CHECK(r.display.calls() != nullptr && r.display.calls()->hotplug_event() != 0 && r.display.calls()->dp_irq_event() != 0);

  // 12.3 step 4: the instance memory written once, before the first channel, with the two ctxdmas and their RAMHT entries.
  CHECK(r.memory.writes == 1 && r.memory.written_at == r.display.instance_address() && r.memory.written.size() == 0x10000 && r.memory.bad_writes == 0);
  ev::NvEvoCtxDma sync;
  sync.memory = ev::NvEvoMemory::SysCoherent;
  sync.start = r.display.block().bus();
  sync.limit = sync.start + ev::sync::kBytes - 1;
  uint32_t expect[8] = {};
  CHECK(ev::nv_evo_encode_ctxdma(r.evo, sync, ArrayView<uint32_t>(expect, 8)) == ES::Ok);
  for (uint32_t i = 0; i < 8; ++i) CHECK(r.memory.word(0x2000 + i * 4) == expect[i]);
  ev::NvEvoCtxDma fb;
  fb.memory = ev::NvEvoMemory::SysCoherent;
  fb.start = r.display.scanout().bus();
  fb.limit = fb.start + r.display.scanout().size() - 1;
  uint32_t expect_fb[8] = {};
  CHECK(ev::nv_evo_encode_ctxdma(r.evo, fb, ArrayView<uint32_t>(expect_fb, 8)) == ES::Ok);
  for (uint32_t i = 0; i < 8; ++i) CHECK(r.memory.word(0x2020 + i * 4) == expect_fb[i]);
  CHECK(r.display.scanout().size() == kNvTuringGspScanoutBytes && (r.display.scanout().bus() & (kNvTuringGspScanoutAlign - 1)) == 0);
  const uint32_t client = r.client.client();
  CHECK(ramht_has(r.memory.written, 0xf0000000u, client, 0, 0x2000) && ramht_has(r.memory.written, 0xfb000000u, client, 0, 0x2020));
  for (uint32_t w : {0u, 2u, 4u, 6u}) {
    CHECK(ramht_has(r.memory.written, 0xf0000000u, client, 1 + w, 0x2000) && ramht_has(r.memory.written, 0xfb000000u, client, 1 + w, 0x2020));
  }
  CHECK(!ramht_has(r.memory.written, 0xf0000000u, client, 2, 0x2000));   // window 1 is not used
  size_t write_at = 0, first_push = 0;
  for (size_t i = 0; i < rm.order.size(); ++i) {
    if (rm.order[i] == "control 0x20800a58" && first_push == 0) first_push = i;
  }
  (void)write_at;
  CHECK(first_push != 0);

  // 12.3 steps 1 and 2: the core and windows 0, 2, 4, 6 in coherent system memory, each channel under the root object.
  CHECK(r.display.window_channels() == 0x55);
  uint32_t pushes = 0;
  for (const drivertest::RmControl& c : rm.calls) {
    if (c.cmd != kPushbuffer) continue;
    ++pushes;
    if (v == gsp::NvGspVersion::R535) {
      namespace P = gsp::r535::NV2080_CTRL_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER_PARAMS;
      CHECK(rd32(c.params, P::kAddressSpace) == 1 && rd32(c.params, P::kCacheSnoop) == 1);
      if (rd64(c.params, P::kLimit) != 0xfff) printf("  limit 0x%llx\n", (unsigned long long)rd64(c.params, P::kLimit));
      const uint64_t at = rd64(c.params, P::kPhysicalAddr) - r.display.block().bus();
      CHECK(at == kNvTuringGspDisplayCorePushOffset || (at >= kNvTuringGspDisplayWindowPushOffset && at < kNvTuringGspDisplayBlockBytes));
    }
  }
  CHECK(pushes == 5);
  const uint32_t core_class = r.tu.display_classes.core, window_class = r.tu.display_classes.window;
  const drivertest::RmAlloc* core = r.rig.rm.find_alloc(core_class << 16);
  CHECK(core != nullptr && core->parent == root << 16 && core->class_id == core_class);
  for (uint32_t w : {0u, 2u, 4u, 6u}) {
    const drivertest::RmAlloc* a = r.rig.rm.find_alloc(window_class << 16 | w);
    CHECK(a != nullptr && a->parent == root << 16 && rd32(a->params, 0) == w);
  }

  // 7.5 step 4 and the picture: the core's notifier is SYNCBUF, the output lit through RM's SOR assignment.
  bool found = false;
  CHECK(r.fake.method_value(0x680000u, 0x208, &found) == 0xf0000000u && found);
  CHECK(r.fake.decode_errors.empty());
  CHECK(rm.last_control(kAssignSor) != nullptr && r.edid_reads >= 1 && r.updates >= 1);
  CHECK(!r.fake.methods(0x690000u).empty());   // window 0 shows the picture
  CHECK(r.irq.registered(kVector) && r.display.vector() == kVector);
  // A walk of the tree (14.1: leaf 4 at 0xb81010, its top-level bit 2) reaches the display's routine; it stays enabled.
  r.fake.bar.define(0xb81010).write_one_to_clear();
  r.fake.bar.poke(0xb81010, 1u << (kVector % 32));
  r.fake.bar.poke(0xb81600, 1u << 2);
  r.irq.poll();
  r.fake.bar.poke(0xb81600, 0);
  CHECK(r.display.interrupts() >= 1 && r.irq.registered(kVector));

  // stop(): every object given back, the PUTs kept; then a new start continues there.
  const uint32_t core_put = r.fake.bar.peek(0x680000u);
  CHECK(core_put != 0);
  r.rig.rm.clear_logs();
  r.display.stop();
  CHECK(!r.display.running() && r.display.saved_core_put() == core_put && r.display.saved_window_put(0) == r.fake.bar.peek(0x690000u));
  CHECK(r.memory.live.empty() && r.arena.live_device_allocations() == 0 && !r.irq.registered(kVector));
  std::set<uint32_t> freed;
  for (const drivertest::RmFree& f : r.rig.rm.frees) freed.insert(f.object);
  CHECK(freed.count(core_class << 16) && freed.count(window_class << 16 | 6) && freed.count(root << 16) && freed.count(kCommonHandle));
  CHECK(freed.size() == 9);   // four windows, the core, the root and common objects, two events
  // Windows before the core, the core before the root object, the root before the common object.
  const auto pos = [&](uint32_t object) {
    for (size_t i = 0; i < r.rig.rm.order.size(); ++i) {
      if (r.rig.rm.order[i] == drivertest::RmObjectModel::hex("free", object)) return i;
    }
    return size_t{999};
  };
  CHECK(pos(window_class << 16) < pos(core_class << 16) && pos(core_class << 16) < pos(root << 16) && pos(root << 16) < pos(kCommonHandle));

  r.rig.rm.clear_logs();
  r.fake.restart_at(0x680000u, core_put);
  for (uint32_t w : {0u, 2u, 4u, 6u}) r.fake.restart_at(0x690000u + w * 0x1000u, r.display.saved_window_put(w));
  CHECK(r.display.start(r.config()) == ES::Ok && r.display.lit());
  const drivertest::RmAlloc* again = r.rig.rm.find_alloc(core_class << 16);
  CHECK(again != nullptr && rd32(again->params, 0x0c) == core_put);
  CHECK(r.fake.decode_errors.empty());
  r.display.stop();
  CHECK(r.clean() || r.memory.live.empty());
}

// --- failures

void failures() {
  // Identification: GA100 has no display; Hopper has no host on this path; a configuration without its services; a lost GPU.
  {
    Rig r(0x170);
    CHECK(r.display.start(r.config()) == ES::Unsupported && r.display.step() == Step::Identify && r.rig.rm.order.empty());
  }
  {
    Rig r(0x180);
    CHECK(r.display.start(r.config()) == ES::Unsupported && r.display.step() == Step::Identify && r.rig.rm.order.empty());
  }
  {
    Rig r(0x164);
    NvTuringGspDisplayConfig c = r.config();
    c.memory = nullptr;
    CHECK(r.display.start(c) == ES::BadArgument);
    c = r.config();
    gsp::NvGspRmClient none(r.rig.rpc);
    c.client = &none;
    CHECK(r.display.start(c) == ES::BadArgument && r.rig.rm.order.empty());
  }
  // Memory: no VRAM, a misaligned block, no DMA memory, not even 8 MiB of scanout.
  {
    Rig r(0x164);
    r.memory.fail_allocate = true;
    CHECK(r.display.start(r.config()) == ES::NoSpace && r.display.step() == Step::Memory && r.clean() && r.rig.rm.order.empty());
  }
  {
    Rig r(0x164);
    r.memory.misaligned = true;
    CHECK(r.display.start(r.config()) == ES::BadArgument && r.display.step() == Step::Memory && r.clean());
  }
  {
    Rig r(0x164);
    r.arena.fail_after(0, true);
    CHECK(r.display.start(r.config()) == ES::NoSpace && r.display.step() == Step::Memory && r.clean());
  }
  {
    Rig r(0x164);
    r.arena.fail_after(1, true);
    CHECK(r.display.start(r.config()) == ES::NoSpace && r.display.step() == Step::Memory && r.clean());
    r.arena.clear_failures();
  }
  // The RM bring-up refused at each object (and at a control): nothing is left allocated.
  for (uint32_t refused : {0x73u, 0xc570u}) {
    Rig r(0x164);
    r.rig.rm.alloc_status[refused] = 0x1f;
    CHECK(r.display.start(r.config()) == ES::BusError && r.display.step() == Step::BringUp);
    CHECK(r.clean());
  }
  {
    Rig r(0x164);
    r.rig.rm.control_status[kHeadMask] = 0x1f;
    CHECK(r.display.start(r.config()) == ES::BusError && r.display.step() == Step::BringUp && r.clean());
  }
  {
    // No head with its window 2h: nothing to show the picture on.
    Rig r(0x164);
    r.rig.rm.controls[kStaticInfo] = [](Bytes& p) { wr32(p, 0x04, 0xaa); };
    CHECK(r.display.start(r.config()) == ES::Unsupported && r.display.step() == Step::BringUp && r.clean());
  }
  // The instance memory not taken by the GPU.
  {
    Rig r(0x164);
    r.memory.fail_write = true;
    CHECK(r.display.start(r.config()) == ES::DeviceLost && r.display.step() == Step::Instance && r.clean());
  }
  // The core and window channels refused.
  {
    Rig r(0x164);
    r.rig.rm.alloc_status[0xc57d] = 0x1f;
    CHECK(r.display.start(r.config()) == ES::BusError && r.display.step() == Step::CoreChannel && r.clean());
  }
  {
    Rig r(0x164);
    r.rig.rm.alloc_status[0xc57e] = 0x1f;
    CHECK(r.display.start(r.config()) == ES::BusError && r.display.step() == Step::Windows && r.clean());
  }
  {
    Rig r(0x164);
    r.rig.rm.control_status[kPushbuffer] = 0x56;
    CHECK(r.display.start(r.config()) == ES::Unsupported && r.display.step() == Step::CoreChannel && r.clean());
  }
  // The interrupt: no DISP vector in RM's table, or the vector taken.
  {
    Rig r(0x164);
    NvTuringGspDisplayConfig c = r.config();
    c.vectors_valid = false;
    CHECK(r.display.start(c) == ES::Unsupported && r.display.step() == Step::Interrupt && r.clean());
  }
  {
    Rig r(0x164);
    CHECK(r.irq.add(kVector, [](void*, uint32_t) { return true; }, nullptr, nullptr));
    CHECK(r.display.start(r.config()) == ES::BadArgument && r.display.step() == Step::Interrupt);
    CHECK(r.live_objects().empty() && r.memory.live.empty() && r.arena.live_device_allocations() == 0);
    r.irq.remove(kVector);
  }
  // A second start while running.
  {
    Rig r(0x164);
    CHECK(r.display.start(r.config()) == ES::Ok);
    CHECK(r.display.start(r.config()) == ES::BadArgument && r.display.running());
    r.display.stop();
    CHECK(r.clean());
  }
}

// --- RM gone, RM refusing, hot plug

void abandon_and_refusals() {
  {
    Rig r(0x194, gsp::NvGspVersion::R570);
    CHECK(r.display.start(r.config()) == ES::Ok);
    r.rig.rm.clear_logs();
    r.display.abandon();
    CHECK(r.rig.rm.order.empty() && r.memory.live.empty() && r.arena.live_device_allocations() == 0 && !r.irq.registered(kVector));
    CHECK(r.display.saved_core_put() == 0 && r.display.calls() == nullptr);
  }
  {
    // RM refuses to free the root object: the memory it reads stays, a new start retries the free first.
    Rig r(0x164);
    CHECK(r.display.start(r.config()) == ES::Ok);
    r.rig.rm.free_status[0xc5700000u] = 0x1f;
    r.display.stop();
    CHECK(r.display.refused_frees() >= 1 && r.memory.live.size() == 1 && r.arena.live_device_allocations() == 2);
    CHECK(r.display.start(r.config()) == ES::BadArgument && r.display.step() == Step::BringUp && r.memory.live.size() == 1);
    r.rig.rm.free_status.clear();
    CHECK(r.display.start(r.config()) == ES::Ok && r.display.lit());
    r.display.stop();
    CHECK(r.memory.live.empty() && r.arena.live_device_allocations() == 0);
  }
}

void hotplug() {
  Rig r(0x174, gsp::NvGspVersion::R570);
  r.connected = 0;
  const ES started = r.display.start(r.config());
  CHECK(started == ES::Ok && r.display.running() && !r.display.lit());
  if (started != ES::Ok) printf("  hotplug start: %s at %s\n", ev::nv_evo_status_name(started), nv_turing_gsp_display_step_name(r.display.step()));
  // Not the display's.
  gsp::NvGspRoutedEvent other;
  other.cookie = 5;
  other.notifier = 1;
  CHECK(!r.display.on_rm_event(other));
  // A monitor plugged in: the event is recorded at once, the refresh runs from service().
  r.connected = kTmds;
  uint8_t data[8] = {};
  memcpy(data, &kTmds, 4);
  gsp::NvGspRoutedEvent plug;
  plug.cookie = kNvTuringGspHotplugCookie;
  plug.notifier = 1;
  plug.data = ConstByteView(data, sizeof(data));
  CHECK(r.display.on_rm_event(plug));
  CHECK(r.display.hotplug_events() == 1 && r.display.plugged_mask() == kTmds && r.display.unplugged_mask() == 0 && r.display.refreshes() == 0);
  r.display.service();
  CHECK(r.display.refreshes() == 1 && r.display.lit() && r.display.display()->width() == 1920);
  // A DP IRQ: looked at again.
  gsp::NvGspRoutedEvent irq;
  irq.cookie = kNvTuringGspDpIrqCookie;
  irq.notifier = 7;
  CHECK(r.display.on_rm_event(irq) && r.display.dp_irq_events() == 1);
  r.display.service();
  CHECK(r.display.refreshes() == 2 && r.display.lit());
  r.display.stop();
  // After the stop an event is still the display's, but nothing runs.
  CHECK(r.display.on_rm_event(plug));
  r.display.service();
  CHECK(r.display.refreshes() == 2);
}

void host_memory() {
  drivertest::DmaArena arena;
  NvTuringGspHost host(arena);
  NvTuringGspHostDisplayMemory memory(host);
  uint64_t address = 0;
  CHECK(!memory.allocate_instance(&address));   // no host running: no VRAM
  const uint8_t bytes[4] = {};
  CHECK(!memory.write_instance(0x100000, ConstByteView(bytes, 4)));
}

}  // namespace

int main() {
  statuses();
  calls(gsp::NvGspVersion::R535);
  calls(gsp::NvGspVersion::R570);
  start_and_stop(0x164, gsp::NvGspVersion::R535);
  start_and_stop(0x174, gsp::NvGspVersion::R570);
  start_and_stop(0x194, gsp::NvGspVersion::R570);
  failures();
  abandon_and_refusals();
  hotplug();
  host_memory();
  return nvturingtest::report("NvTuringGspDisplayTest");
}
