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

// Interrupts, events and the end of the boot (GspRm.md 7.5, 14.1, 14.2): the GSP vector routine's exact register accesses on both RISC-V
// layouts; POST_EVENT, RC_TRIGGERED (535 and 570 layouts) and OS_ERROR_LOG decoded, with every truncation and bit flip; the event router
// over a real NvGspRpc and the RM model (tests/FakeNvGspRm.hpp): the sequencer run from its event, INIT_DONE, the routed events, the
// ignored, unhandled and unknown ones; the INIT_DONE wait (arrives late, never, sequencer failure); the post-init of both versions (static
// information, the 570.144 GPC/TPC/memory-system queries, the interrupt table and the GSP vector, IRQSCLR) and a failure at every step.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvGspQueue.hpp"
#include "FakeNvGspRm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPostInit.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeNvGspQueue;
using drivertest::FakeNvGspRm;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;
using P = NvGspPostInitStatus;
constexpr uint32_t G = 0x110000;
constexpr uint32_t G2 = 0x111000;
constexpr uint32_t SEC = 0x840000;

void p8(Bytes& b, size_t at, uint8_t v) { if (b.size() < at + 1) b.resize(at + 1); b[at] = v; }
void p16(Bytes& b, size_t at, uint16_t v) { if (b.size() < at + 2) b.resize(at + 2); memcpy(b.data() + at, &v, 2); }
void p32(Bytes& b, size_t at, uint32_t v) { if (b.size() < at + 4) b.resize(at + 4); memcpy(b.data() + at, &v, 4); }
void p64(Bytes& b, size_t at, uint64_t v) { if (b.size() < at + 8) b.resize(at + 8); memcpy(b.data() + at, &v, 8); }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

// --- 14.1

void test_interrupt() {
  {  // GA102: the GA102 mask registers, SWGEN0 cleared, re-triggered.
    RegisterModel bar0("bar0", 16u << 20);
    FakeDriverTime time;
    NvGspFalcon gsp(bar0, time, G, true);
    bar0.poke(G + 0x008, 0x40 | 0x10);
    bar0.poke(G2 + 0x528, 0xff);
    bar0.poke(G2 + 0x52c, 0x40);   // HALT is not routed to the host
    const NvGspIrqResult r = nv_gsp_service_interrupt(gsp, true);
    CHECK(r.ours && r.drain && r.fault_bits == 0);
    CHECK(bar0.wrote_exactly({{G + 0x004, 0x40}, {G + 0x3e8, 1}}));
    CHECK(bar0.read_count(G2 + 0x2b4) == 0);
  }
  {  // Turing: the Turing registers, a fault masked and cleared, no re-trigger.
    RegisterModel bar0("bar0", 16u << 20);
    FakeDriverTime time;
    NvGspFalcon gsp(bar0, time, G, false);
    bar0.poke(G + 0x008, 0x40 | 0x10 | 0x1);
    bar0.poke(G2 + 0x2b4, 0x51);
    bar0.poke(G2 + 0x2b8, 0x50);
    const NvGspIrqResult r = nv_gsp_service_interrupt(gsp, false);
    CHECK(r.ours && r.drain && r.fault_bits == 0x10);
    CHECK(bar0.wrote_exactly({{G + 0x004, 0x40}, {G + 0x014, 0x10}, {G + 0x004, 0x10}}));
    // Not ours: no write at all.
    bar0.clear_log();
    bar0.poke(G2 + 0x2b8, 0);
    CHECK(!nv_gsp_service_interrupt(gsp, false).ours);
    CHECK(bar0.writes().empty());
    // A dead device.
    bar0.set_dead(true);
    CHECK(!nv_gsp_service_interrupt(gsp, true).ours);
  }
  {  // A fault alone on GA100 (Turing registers, re-trigger).
    RegisterModel bar0("bar0", 16u << 20);
    FakeDriverTime time;
    NvGspFalcon gsp(bar0, time, G, false);
    bar0.poke(G + 0x008, 0x2);
    bar0.poke(G2 + 0x2b4, 0x2);
    bar0.poke(G2 + 0x2b8, 0x2);
    const NvGspIrqResult r = nv_gsp_service_interrupt(gsp, true);
    CHECK(r.ours && !r.drain && r.fault_bits == 2);
    CHECK(bar0.wrote_exactly({{G + 0x014, 2}, {G + 0x004, 2}, {G + 0x3e8, 1}}));
  }
}

// --- 14.2 payloads

void test_parsers() {
  // POST_EVENT with 6 bytes of event data.
  Bytes post(0x1d + 6, 0);
  p32(post, 0x0, 0xc1d00001);
  p32(post, 0x4, 0xcafe0010);
  p32(post, 0x8, 0x04000003);
  p32(post, 0xc, 0x1234);
  p16(post, 0x10, 0x55);
  p32(post, 0x14, 0x9);
  p32(post, 0x18, 6);
  p8(post, 0x1c, 1);
  for (int i = 0; i < 6; ++i) post[0x1d + i] = uint8_t(0xa0 + i);
  NvGspPostEvent e;
  CHECK(nv_gsp_parse_post_event(view(post), &e));
  CHECK(e.client == 0xc1d00001 && e.event == 0xcafe0010 && e.notify_index == 0x04000003 && e.data == 0x1234 && e.info16 == 0x55 && e.status == 9 && e.notify_list);
  CHECK(e.event_data.size() == 6 && e.event_data[5] == 0xa5);
  for (size_t n = 0; n < post.size(); ++n) CHECK(!nv_gsp_parse_post_event(ConstByteView(post.data(), n), &e));
  Bytes lying = post;
  p32(lying, 0x18, 7);
  CHECK(!nv_gsp_parse_post_event(view(lying), &e));
  p32(lying, 0x18, 0xffffffff);
  CHECK(!nv_gsp_parse_post_event(view(lying), &e));

  // RC_TRIGGERED, 535.
  Bytes rc535(0x14, 0);
  p32(rc535, 0x0, 0x13);
  p32(rc535, 0x4, 7);
  p32(rc535, 0x8, 31);
  p32(rc535, 0xc, 1);
  p16(rc535, 0x10, 0x22);
  NvGspRcTriggered rc;
  CHECK(nv_gsp_parse_rc_triggered(NvGspVersion::R535, view(rc535), &rc));
  CHECK(rc.engine_type == 0x13 && rc.chid == 7 && rc.except_type == 31 && rc.scope == 1 && rc.partition == 0x22 && rc.journal.empty());
  CHECK(!nv_gsp_parse_rc_triggered(NvGspVersion::R535, ConstByteView(rc535.data(), 0x13), &rc));
  // RC_TRIGGERED, 570, with a journal.
  Bytes rc570(0x30 + 5, 0);
  p32(rc570, 0x0, 0x1);
  p32(rc570, 0x4, 9);
  p32(rc570, 0x8, 2);
  p32(rc570, 0xc, 3);
  p32(rc570, 0x10, 45);
  p32(rc570, 0x14, 1);
  p16(rc570, 0x18, 4);
  p32(rc570, 0x1c, 0x89abc000);
  p32(rc570, 0x20, 0x12);
  p32(rc570, 0x24, 6);
  p8(rc570, 0x28, 1);
  p32(rc570, 0x2c, 5);
  CHECK(nv_gsp_parse_rc_triggered(NvGspVersion::R570, view(rc570), &rc));
  CHECK(rc.engine_type == 1 && rc.chid == 9 && rc.gfid == 2 && rc.except_level == 3 && rc.except_type == 45 && rc.scope == 1 && rc.partition == 4);
  CHECK(rc.mmu_fault_address == 0x1289abc000ull && rc.mmu_fault_type == 6 && rc.callback_needed && rc.journal.size() == 5);
  for (size_t n = 0; n < rc570.size(); ++n) CHECK(!nv_gsp_parse_rc_triggered(NvGspVersion::R570, ConstByteView(rc570.data(), n), &rc));

  // OS_ERROR_LOG: a terminated string, then one that fills its field.
  Bytes log(0x110, 0);
  p32(log, 0, 79);
  p32(log, 4, 2);
  p32(log, 8, 11);
  const char* text = "GPU has fallen off the bus";
  memcpy(log.data() + 0xc, text, strlen(text));
  p32(log, 0x10c, 13);
  NvGspOsErrorLog os;
  CHECK(nv_gsp_parse_os_error_log(NvGspVersion::R570, view(log), &os));
  CHECK(os.xid == 79 && os.runlist == 2 && os.chid == 11 && os.previous_xid == 13 && strcmp(os.text, text) == 0);
  CHECK(nv_gsp_parse_os_error_log(NvGspVersion::R535, ConstByteView(log.data(), 0x10c), &os) && os.previous_xid == 0);
  CHECK(!nv_gsp_parse_os_error_log(NvGspVersion::R570, ConstByteView(log.data(), 0x10c), &os));
  memset(log.data() + 0xc, 'x', 256);
  CHECK(nv_gsp_parse_os_error_log(NvGspVersion::R535, view(log), &os) && strlen(os.text) == 256);

  // Bit flips never read outside the payloads.
  for (const Bytes* b : {&post, &rc535, &rc570, &log}) {
    Bytes flipped = *b;
    for (size_t bit = 0; bit < flipped.size() * 8; ++bit) {
      flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
      (void)nv_gsp_parse_post_event(view(flipped), &e);
      (void)nv_gsp_parse_rc_triggered(NvGspVersion::R570, view(flipped), &rc);
      (void)nv_gsp_parse_rc_triggered(NvGspVersion::R535, view(flipped), &rc);
      (void)nv_gsp_parse_os_error_log(NvGspVersion::R570, view(flipped), &os);
      flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    }
  }
}

// --- the router over a real RPC engine

struct Handler final : INvGspEventHandler {
  std::vector<std::string> seen;
  void on_post_event(const NvGspPostEvent& e) override { seen.push_back("post " + std::to_string(e.event)); }
  void on_rc_triggered(const NvGspRcTriggered& rc) override { seen.push_back("rc " + std::to_string(rc.chid)); }
  void on_mmu_fault_queued() override { seen.push_back("mmu"); }
  void on_os_error(const NvGspOsErrorLog& log) override { seen.push_back(std::string("xid ") + std::to_string(log.xid) + " " + log.text); }
};

struct Rig {
  DmaArena arena;
  FakeDriverTime time;
  RegisterModel bar0{"bar0", 16u << 20};
  NvGspVersion version;
  NvGspQueue queue{arena};
  FakeNvGspQueue gsp_queue{nullptr, 0};
  FakeNvGspRm* gsp = nullptr;
  FakeNvGspRm gsp_storage{gsp_queue};
  NvGspRpc rpc;
  NvGspFalcon gsp_falcon{bar0, time, G, true};
  NvGspFalcon sec2_falcon{bar0, time, SEC, true};
  NvGspEventRouter router;
  Handler handler;
  bool responding = false;

  explicit Rig(NvGspVersion v = NvGspVersion::R535) : version(v), rpc(arena, queue, v, bar0, time), router(v, bar0, time) {
    rpc.set_event_sink(&router);
    router.set_handler(&handler);
    NvGspSequencerContext context;
    context.gsp = &gsp_falcon;
    context.sec2 = &sec2_falcon;
    router.set_sequencer_context(context);
  }
  bool up() {
    if (!queue.allocate(nv_gsp_rpc_number(version, Rpc::ContinuationRecord))) return false;
    gsp_queue = FakeNvGspQueue(queue.shared().data(), queue.geometry().shared_address);
    gsp_queue.init_status_queue();
    gsp = &gsp_storage;
    return true;
  }
  void respond() {
    responding = true;
    arm();
  }
  void arm() {
    time.at(50, [this] {
      if (!responding) return;
      gsp->service();
      arm();
    });
  }
  uint32_t ev(Event e) const { return nv_gsp_event_number(version, e); }
};

Bytes sequencer_program(std::initializer_list<uint32_t> words) {
  Bytes p(0x28, 0);
  p32(p, 0, 64);
  p32(p, 4, static_cast<uint32_t>(words.size()));
  for (uint32_t w : words) {
    const size_t at = p.size();
    p32(p, at, w);
  }
  return p;
}

void test_router() {
  Rig rig;
  CHECK(rig.up());
  Bytes post(0x1d, 0);
  p32(post, 0x4, 0x77);
  Bytes rc(0x14, 0);
  p32(rc, 0x4, 5);
  Bytes log(0x10c, 0);
  p32(log, 0, 13);
  memcpy(log.data() + 0xc, "fault", 5);
  CHECK(rig.gsp->event(rig.ev(Event::GspRunCpuSequencer), sequencer_program({0, 0x1234, 0xabcd, 0, 0x1238, 0x77})));
  CHECK(rig.gsp->event(rig.ev(Event::PostEvent), post));
  CHECK(rig.gsp->event(rig.ev(Event::RcTriggered), rc));
  CHECK(rig.gsp->event(rig.ev(Event::MmuFaultQueued), {}));
  CHECK(rig.gsp->event(rig.ev(Event::OsErrorLog), log));
  CHECK(rig.gsp->event(rig.ev(Event::UcodeLibosPrint), {1, 2, 3, 4}));
  CHECK(rig.gsp->event(rig.ev(Event::PerfBridgelessInfoUpdate), {}));
  CHECK(rig.gsp->event(rig.ev(Event::GspSendUserSharedData), {}));
  CHECK(rig.gsp->event(rig.ev(Event::RgLineIntr), {}));
  CHECK(rig.gsp->event(0x1fff, {9}));
  CHECK(rig.gsp->event(rig.ev(Event::PostEvent), Bytes(0x10, 0)));   // malformed
  CHECK(!rig.router.init_done());
  CHECK(rig.gsp->event(rig.ev(Event::GspInitDone), {}));
  CHECK(rig.rpc.drain() == NvGspRpcStatus::Ok);
  CHECK(rig.router.init_done());
  CHECK(rig.router.sequencer_runs() == 1 && !rig.router.sequencer_failed());
  CHECK(rig.router.last_sequencer().commands == 2);
  CHECK(rig.bar0.writes_to(0x1234) == std::vector<uint64_t>({0xabcd}));
  CHECK(rig.bar0.writes_to(0x1238) == std::vector<uint64_t>({0x77}));
  CHECK(rig.handler.seen == std::vector<std::string>({"post 119", "rc 5", "mmu", "xid 13 fault"}));
  CHECK(rig.router.libos_prints() == 1 && rig.router.ignored() == 2 && rig.router.unhandled() == 1);
  CHECK(rig.router.unknown() == 1 && rig.router.last_unknown() == 0x1fff && rig.router.malformed() == 1);
  rig.router.clear_init_done();
  CHECK(!rig.router.init_done());
  // A failing sequencer (REG_POLL times out).
  CHECK(rig.gsp->event(rig.ev(Event::GspRunCpuSequencer), sequencer_program({2, 0x2000, 1, 1, 100, 0xee})));
  CHECK(rig.rpc.drain() == NvGspRpcStatus::Ok);
  CHECK(rig.router.sequencer_failed() && rig.router.last_sequencer().status == NvGspSequencerStatus::PollTimeout);
  // Without a handler the events are dropped quietly.
  rig.router.set_handler(nullptr);
  CHECK(rig.gsp->event(rig.ev(Event::RcTriggered), rc));
  CHECK(rig.rpc.drain() == NvGspRpcStatus::Ok);
  CHECK(rig.handler.seen.size() == 4);
}

void test_wait_init_done() {
  {  // The sequencer first, INIT_DONE 3 ms later.
    Rig rig;
    CHECK(rig.up());
    CHECK(rig.gsp->event(rig.ev(Event::GspRunCpuSequencer), sequencer_program({3, 10})));
    rig.time.at(3000, [&] { (void)rig.gsp->event(rig.ev(Event::GspInitDone), {}); });
    const NvGspPostInitResult r = nv_gsp_wait_init_done(rig.rpc, rig.router, rig.time);
    CHECK(r.ok() && rig.router.sequencer_runs() == 1);
    CHECK(rig.time.total_delay_us() < 4000 + 10);
  }
  {  // Never.
    Rig rig;
    CHECK(rig.up());
    const NvGspPostInitResult r = nv_gsp_wait_init_done(rig.rpc, rig.router, rig.time);
    CHECK(r.status == P::Timeout && r.failed == NvGspPostInitStep::InitDone);
    CHECK(rig.time.total_delay_us() >= kInitDoneTimeoutUs);
  }
  {  // The sequencer fails: no point waiting.
    Rig rig;
    CHECK(rig.up());
    CHECK(rig.gsp->event(rig.ev(Event::GspRunCpuSequencer), sequencer_program({99})));
    const NvGspPostInitResult r = nv_gsp_wait_init_done(rig.rpc, rig.router, rig.time);
    CHECK(r.status == P::SequencerFailed && r.sequencer == NvGspSequencerStatus::Malformed);
    CHECK(rig.time.total_delay_us() < 1000);
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(P::SequencerFailed); ++s) CHECK(strcmp(nv_gsp_post_init_status_name(static_cast<P>(s)), "unknown") != 0);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(NvGspPostInitStep::IntrTable); ++s) {
    CHECK(strcmp(nv_gsp_post_init_step_name(static_cast<NvGspPostInitStep>(s)), "unknown") != 0);
  }
}

// --- post-init

struct Static {
  uint32_t bytes, regions, fb_length, l2, name, bar1, bar2, client, device, subdevice;
};
Static static_layout(NvGspVersion v) {
  if (v == NvGspVersion::R535) {
    namespace L = r535::GspStaticConfigInfo;
    return {L::kBytes, L::kFbRegionInfoParams, L::kFbLength, L::kL2CacheSize, L::kGpuNameString, L::kBar1PdeBase, L::kBar2PdeBase, L::kHInternalClient,
            L::kHInternalDevice, L::kHInternalSubdevice};
  }
  namespace L = r570::GspStaticConfigInfo;
  return {L::kBytes, L::kFbRegionInfoParams, L::kFbLength, L::kL2CacheSize, L::kGpuNameString, L::kBar1PdeBase, L::kBar2PdeBase, L::kHInternalClient,
          L::kHInternalDevice, L::kHInternalSubdevice};
}

// RM's answers: static information, GPC/TPC, memory system, interrupt table; `fail_cmd` gets RM status 0x1f.
struct Rm {
  explicit Rm(NvGspVersion v) : version(v) {}
  NvGspVersion version;
  uint32_t fail_cmd = 0;
  uint32_t regions = 3;
  bool short_static = false;
  uint32_t table_len = 3;
  std::vector<uint32_t> controls;

  bool answer(const FakeNvGspRm::Command& c, Bytes& reply) {
    if (c.function == 65) {
      const Static s = static_layout(version);
      if (reply.size() != s.bytes) printf("FAILED: static info request of %zu bytes\n", reply.size()), ++g_failed;
      if (short_static) reply.resize(s.bytes - 1);
      p32(reply, s.regions, regions);
      // Region 0 usable (1 GiB), region 1 reserved, region 2 protected.
      for (uint32_t i = 0; i < 3; ++i) {
        const size_t r = s.regions + 8 + i * 0x30;
        p64(reply, r + 0, uint64_t{i} << 30);
        p64(reply, r + 8, (uint64_t{i + 1} << 30) - 1);
        p64(reply, r + 16, i == 1 ? 0x1000 : 0);
        p8(reply, r + 0x1e, i == 2);
        p8(reply, r + 0x1d, 1);
      }
      p64(reply, s.fb_length, 3ull << 30);
      p32(reply, s.l2, 4u << 20);
      memcpy(reply.data() + s.name, "NVIDIA Test GPU", 15);
      p64(reply, s.bar1, 0x1000);
      p64(reply, s.bar2, 0x2000);
      p32(reply, s.client, 0xc1e00001);
      p32(reply, s.device, 0xde000002);
      p32(reply, s.subdevice, 0x5d000003);
      if (version == NvGspVersion::R570) {
        namespace F = r570::FW_WPR_LAYOUT_OFFSET;
        p64(reply, r570::GspStaticConfigInfo::kFwWprLayoutOffset + F::kNonWprHeapOffset, 0x1fc000000ull);
        p64(reply, r570::GspStaticConfigInfo::kFwWprLayoutOffset + F::kFrtsOffset, 0x1fe400000ull);
      }
      if (version == NvGspVersion::R535) {
        p32(reply, r535::GspStaticConfigInfo::kGpcInfo, 0x3);
        p32(reply, r535::GspStaticConfigInfo::kTpcInfo + 4, 0xf);
        p32(reply, r535::GspStaticConfigInfo::kTpcInfo + 12, 0x7);
      }
      return true;
    }
    if (c.function != FakeNvGspRm::kControl) return true;
    const uint32_t cmd = FakeNvGspRm::get32(c.payload, 8);
    controls.push_back(cmd);
    if (FakeNvGspRm::get32(c.payload, 0) != 0xc1e00001 || FakeNvGspRm::get32(c.payload, 4) != 0x5d000003) printf("FAILED: control not on the internal subdevice\n"), ++g_failed;
    if (cmd == fail_cmd) FakeNvGspRm::put32(reply, 0x0c, 0x1f);
    const size_t at = 24;
    if (cmd == 0x20800137) p32(reply, at, 0x5);   // GPCs 0 and 2
    if (cmd == 0x20800138) p32(reply, at + 4, 0x10 + FakeNvGspRm::get32(c.payload, at));
    if (cmd == 0x20800a1c) {
      p8(reply, at + 2, 1);
      p64(reply, at + 8, 6u << 20);
      p32(reply, at + 0x20, 12);
    }
    if (cmd == 0x20800a5c) {
      p32(reply, at, table_len);
      const uint16_t gsp = version == NvGspVersion::R535 ? 0x31 : 0x32;
      const uint16_t engines[3] = {0x4, gsp, 0x7};
      for (uint32_t i = 0; i < 3; ++i) {
        p16(reply, at + 4 + i * 16, engines[i]);
        p32(reply, at + 4 + i * 16 + 8, 0x80 + i);
        p32(reply, at + 4 + i * 16 + 12, 0x100 + i);
      }
    }
    return true;
  }
};

void test_post_init(NvGspVersion version) {
  Rig rig(version);
  CHECK(rig.up());
  rig.respond();
  Rm rm(version);
  rig.gsp->hook = [&rm](const FakeNvGspRm::Command& c, Bytes& reply, uint32_t&) { return rm.answer(c, reply); };
  CHECK(rig.gsp->event(rig.ev(Event::GspInitDone), {}));
  static NvGspPostInitInfo info;
  const NvGspPostInitResult r = nv_gsp_post_init(rig.rpc, rig.router, rig.gsp_falcon, rig.time, &info);
  CHECK(r.ok());
  const NvGspStaticInfo& s = info.static_info;
  CHECK(s.internal_client == 0xc1e00001 && s.internal_device == 0xde000002 && s.internal_subdevice == 0x5d000003);
  CHECK(s.bar1_pde_base == 0x1000 && s.bar2_pde_base == 0x2000 && s.fb_length == 3ull << 30 && s.l2_cache_size == 4u << 20);
  CHECK(strcmp(s.gpu_name, "NVIDIA Test GPU") == 0);
  CHECK(s.region_count == 3 && s.regions[0].usable() && !s.regions[1].usable() && !s.regions[2].usable() && s.regions[0].iso);
  CHECK_EQ(s.usable_vram(), 1ull << 30);
  if (version == NvGspVersion::R535) {
    CHECK(s.gpc_mask == 3 && s.tpc_mask[0] == 0xf && s.tpc_mask[1] == 0x7);
    CHECK(rm.controls == std::vector<uint32_t>({0x20800a5c}));
    CHECK(!info.memsys_valid);
    CHECK(!info.fw_wpr_layout_valid);   // 535.113.01 has no fwWprLayoutOffset
  } else {
    CHECK(info.fw_wpr_layout_valid && info.fw_non_wpr_heap_offset == 0x1fc000000ull && info.fw_frts_offset == 0x1fe400000ull);
    CHECK(s.gpc_mask == 5 && s.tpc_mask[0] == 0x10 && s.tpc_mask[1] == 0 && s.tpc_mask[2] == 0x12);
    CHECK(rm.controls == std::vector<uint32_t>({0x20800137, 0x20800138, 0x20800138, 0x20800a1c, 0x20800a5c}));
    CHECK(info.memsys_valid && info.memsys.raw_mode_comptag && info.memsys.l2_cache_size == 6u << 20 && info.memsys.ltc_count == 12);
  }
  CHECK(info.intr.count == 3 && info.intr.entries[2].engine == 7 && info.intr.entries[2].nonstall == 0x102);
  CHECK(info.gsp_vector_valid && info.gsp_vector == 0x81);
  CHECK(rig.bar0.writes_to(G + 0x004) == std::vector<uint64_t>({0x40}));
  rig.responding = false;
}

void test_post_init_failures() {
  struct Case {
    NvGspVersion version;
    uint32_t fail_cmd;
    NvGspPostInitStep step;
  };
  const Case cases[] = {{NvGspVersion::R570, 0x20800137, NvGspPostInitStep::GpcInfo},
                        {NvGspVersion::R570, 0x20800138, NvGspPostInitStep::TpcInfo},
                        {NvGspVersion::R570, 0x20800a1c, NvGspPostInitStep::Memsys},
                        {NvGspVersion::R535, 0x20800a5c, NvGspPostInitStep::IntrTable},
                        {NvGspVersion::R570, 0x20800a5c, NvGspPostInitStep::IntrTable}};
  static NvGspPostInitInfo info;
  for (const Case& c : cases) {
    Rig rig(c.version);
    CHECK(rig.up());
    rig.respond();
    Rm rm(c.version);
    rm.fail_cmd = c.fail_cmd;
    rig.gsp->hook = [&rm](const FakeNvGspRm::Command& cmd, Bytes& reply, uint32_t&) { return rm.answer(cmd, reply); };
    CHECK(rig.gsp->event(rig.ev(Event::GspInitDone), {}));
    const NvGspPostInitResult r = nv_gsp_post_init(rig.rpc, rig.router, rig.gsp_falcon, rig.time, &info);
    CHECK(r.status == P::Rpc && r.failed == c.step && r.rm_status == 0x1f && r.rpc == NvGspRpcStatus::RmInvalid);
    CHECK(rig.bar0.writes_to(G + 0x004).empty());
    rig.responding = false;
  }
  // Replies that do not decode: a short static info, 17 regions, an interrupt table of 129 entries.
  for (int which = 0; which < 3; ++which) {
    Rig rig(NvGspVersion::R535);
    CHECK(rig.up());
    rig.respond();
    Rm rm(NvGspVersion::R535);
    rm.short_static = which == 0;
    if (which == 1) rm.regions = 17;
    if (which == 2) rm.table_len = 129;
    rig.gsp->hook = [&rm](const FakeNvGspRm::Command& cmd, Bytes& reply, uint32_t&) { return rm.answer(cmd, reply); };
    CHECK(rig.gsp->event(rig.ev(Event::GspInitDone), {}));
    const NvGspPostInitResult r = nv_gsp_post_init(rig.rpc, rig.router, rig.gsp_falcon, rig.time, &info);
    CHECK(r.status == P::BadReply);
    CHECK(r.failed == (which == 2 ? NvGspPostInitStep::IntrTable : NvGspPostInitStep::StaticInfo));
    rig.responding = false;
  }
  {  // GSP never answers the static-info RPC.
    Rig rig;
    CHECK(rig.up());
    CHECK(rig.gsp->event(rig.ev(Event::GspInitDone), {}));
    const NvGspPostInitResult r = nv_gsp_post_init(rig.rpc, rig.router, rig.gsp_falcon, rig.time, &info);
    CHECK(r.status == P::Rpc && r.rpc == NvGspRpcStatus::Timeout && r.failed == NvGspPostInitStep::StaticInfo);
  }
  {  // Regions: a limit below its base, and one ending at the top of the address space.
    Bytes reply(r535::GspStaticConfigInfo::kBytes, 0);
    const uint32_t base = r535::GspStaticConfigInfo::kFbRegionInfoParams;
    p32(reply, base, 1);
    p64(reply, base + 8, 0x2000);
    p64(reply, base + 16, 0x1000);
    NvGspStaticInfo s;
    CHECK(!nv_gsp_parse_static_info(NvGspVersion::R535, view(reply), &s));
    p64(reply, base + 16, ~0ull);
    CHECK(!nv_gsp_parse_static_info(NvGspVersion::R535, view(reply), &s));
    // Name without a terminator: cut at 64 characters.
    p64(reply, base + 16, 0x3000);
    memset(reply.data() + r535::GspStaticConfigInfo::kGpuNameString, 'N', 64);
    CHECK(nv_gsp_parse_static_info(NvGspVersion::R535, view(reply), &s) && strlen(s.gpu_name) == 64);
    // No GSP entry in a table.
    NvGspIntrTable t;
    t.count = 1;
    t.entries[0].engine = 0x31;
    uint32_t vector = 0;
    CHECK(nv_gsp_find_gsp_vector(NvGspVersion::R535, t, &vector) && !nv_gsp_find_gsp_vector(NvGspVersion::R570, t, &vector));
    Bytes memsys(0x27, 0);
    NvGspMemsysConfig m;
    CHECK(!nv_gsp_parse_memsys_config(view(memsys), &m));
  }
}

}  // namespace

int main() {
  test_interrupt();
  test_parsers();
  test_router();
  test_wait_init_done();
  test_post_init(NvGspVersion::R535);
  test_post_init(NvGspVersion::R570);
  test_post_init_failures();
  if (g_failed) {
    printf("NvGspPostInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspPostInitTest: all passed\n");
  return 0;
}
