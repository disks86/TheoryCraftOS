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

// Engines against the GT register model (MemoryAndSubmission.md 10.1, 10.2.1, 10.3): ring-buffer bring-up in each generation's form with
// its timeouts and a dead device, the Sandy Bridge video tail handshake, semaphore registers, the legacy context size; execlist bring-up in
// the i915 and xe forms, context descriptors, ELSP and the gen 11 submit queue, the context status buffer in its three formats with torn
// reads, lite restores, preemption and preempt-to-idle, the status decode, timeslicing, and submission against a hardware thread.
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"

using namespace hardware::intel_mem;
using drivertest::IntelMemRig;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// MI_MODE reports idle (bit 9) whenever STOP_RING was asked for; INSTPM's TLB-invalidate bit (5) clears at once.
void model_engine(IntelMemRig& rig, uint32_t base) {
  rig.gt.regs.define(base + 0x9c).on_read([](uint64_t v) -> uint64_t { return v | (1u << 9); });
  rig.gt.regs.define(base + 0xc0).on_read([](uint64_t v) -> uint64_t { return v & ~uint64_t{1u << 5}; });
}

void test_ring_start() {
  // Ivy Bridge render: every step of 10.1 in order.
  {
    IntelMemRig rig(Platform::IvyBridge);
    model_engine(rig, 0x2000);
    rig.gt.regs.poke(0x2034, 0x00400128);   // old HEAD with a wrap count
    IntelMemRingEngine e(rig.uncore);
    RingStart s;
    s.ring_size = 32 * 1024;
    s.ring_ggtt = 0x100000;
    s.head = 0x40;
    s.tail = 0x40;
    s.status_page = 0x7000;
    s.load_directory = true;
    s.directory_base = 0x12340000;
    CHECK(e.start(s) == MemStatus::Ok);
    CHECK(!e.last_idle_timeout());
    CHECK(rig.gt.regs.wrote_in_order({{0x209c, 0x01000100}, {0x2030, 0x128}, {0x203c, 0}, {0x2034, 0}, {0x2030, 0}, {0x4080, 0x7000},
                                      {0x2098, 0xFFFFFFFF}, {0x20c0, 0x02200220}, {0x2038, 0x100000}, {0x2220, 0xFFFFFFFF},
                                      {0x2228, 0x12340000}, {0x2034, 0x40}, {0x2030, 0x40}, {0x203c, 0x7001}, {0x209c, 0x01000000}}));
    CHECK(rig.gt.regs.violations().empty());
  }
  // Gen 4: the physical status page in HWS_PGA with address bits 35:32 in 7:4; a queued tail is written last.
  {
    IntelMemRig rig(Platform::I965G);
    model_engine(rig, 0x2000);
    IntelMemRingEngine e(rig.uncore);
    uint32_t reg = 0, value = 0;
    CHECK(e.status_page_register(EngineClass::Render, 0, &reg) && reg == 0x2080);
    CHECK(!e.status_page_register(EngineClass::Copy, 0, &reg));
    CHECK(e.physical_status_page_value(0x3'1234'5000ull, &value) && value == 0x12345030);
    CHECK(!e.physical_status_page_value(0x10'0000'0000ull, &value));
    CHECK(!e.physical_status_page_value(0x1800, &value));
    RingStart s;
    s.ring_size = 4096;
    s.ring_ggtt = 0x20000;
    s.tail = 0x80;
    s.status_page = 0x3'1234'5000ull;
    CHECK(e.start(s) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{0x2080, 0x12345030}, {0x2038, 0x20000}, {0x2034, 0}, {0x203c, 1}, {0x209c, 0x01000000}, {0x2030, 0x80}}));
    CHECK(rig.gt.regs.writes_to(0x20c0).empty());   // no TLB flush before gen 6
  }
  // Gen 6 video and gen 7 fixed registers; gen 3 physical page below 4 GiB only.
  {
    IntelMemRig snb(Platform::SandyBridge), hsw(Platform::Haswell), gen3(Platform::I915G), skl(Platform::Skylake);
    IntelMemRingEngine a(snb.uncore), b(hsw.uncore), c(gen3.uncore), d(skl.uncore);
    uint32_t reg = 0, value = 0;
    CHECK(a.status_page_register(EngineClass::Video, 0, &reg) && reg == 0x14080);
    CHECK(a.status_page_register(EngineClass::Render, 0, &reg) && reg == 0x2080);
    CHECK(b.status_page_register(EngineClass::Video, 0, &reg) && reg == 0x4180);
    CHECK(b.status_page_register(EngineClass::VideoEnhance, 0, &reg) && reg == 0x4380);
    CHECK(d.status_page_register(EngineClass::Copy, 0, &reg) && reg == 0x22080);
    CHECK(c.physical_status_page_value(0xFFFFF000, &value) && value == 0xFFFFF000);
    CHECK(!c.physical_status_page_value(0x1'0000'0000ull, &value));
  }
  // Failures.
  {
    IntelMemRig rig(Platform::IvyBridge);
    model_engine(rig, 0x2000);
    IntelMemRingEngine e(rig.uncore);
    RingStart s;
    s.ring_size = 4096;
    s.ring_ggtt = 0x20000;
    s.status_page = 0x7000;
    RingStart bad = s;
    bad.ring_size = 6144;
    CHECK(e.start(bad) == MemStatus::BadArgument);
    bad = s;
    bad.ring_ggtt = 0x20100;
    CHECK(e.start(bad) == MemStatus::BadArgument);
    bad = s;
    bad.head = 4;
    CHECK(e.start(bad) == MemStatus::BadArgument);
    bad = s;
    bad.status_page = 0x7100;
    CHECK(e.start(bad) == MemStatus::BadArgument);
    bad = s;
    bad.engine_class = EngineClass::Compute;
    CHECK(e.start(bad) == MemStatus::Unsupported);
    CHECK(rig.gt.regs.writes_to(0x2038).empty());   // nothing was started
    // HEAD will not go to 0: Timeout before the status page is written.
    rig.gt.regs.define(0x2034).on_read([](uint64_t) -> uint64_t { return 0x100; });
    CHECK(e.start(s) == MemStatus::Timeout);
    CHECK(rig.gt.regs.writes_to(0x4080).empty());
  }
  {
    IntelMemRig rig(Platform::IvyBridge);
    model_engine(rig, 0x2000);
    rig.gt.regs.define(0x20c0).on_read([](uint64_t v) -> uint64_t { return v | (1u << 5); });   // the TLB flush never ends
    IntelMemRingEngine e(rig.uncore);
    RingStart s;
    s.ring_size = 4096;
    s.ring_ggtt = 0x20000;
    s.status_page = 0x7000;
    const uint64_t t0 = rig.time.now_us();
    CHECK(e.start(s) == MemStatus::Timeout);
    CHECK(rig.time.now_us() - t0 >= IntelMemRingEngine::kInstpmTimeoutUs);
    CHECK(rig.gt.regs.writes_to(0x2038).empty());
  }
  {
    IntelMemRig rig(Platform::IvyBridge);
    model_engine(rig, 0x2000);
    rig.gt.regs.define(0x203c).on_read([](uint64_t v) -> uint64_t { return v & ~uint64_t{1}; });   // never valid
    IntelMemRingEngine e(rig.uncore);
    RingStart s;
    s.ring_size = 4096;
    s.ring_ggtt = 0x20000;
    s.status_page = 0x7000;
    CHECK(e.start(s) == MemStatus::Timeout);
    CHECK(rig.gt.regs.writes_to(0x209c).size() == 1);   // STOP_RING stays set
  }
  {
    // HEAD only takes its value on the third write.
    IntelMemRig rig(Platform::IvyBridge);
    model_engine(rig, 0x2000);
    std::atomic<int> head_writes{0};
    rig.gt.regs.define(0x2034).on_write([&](uint64_t v) {
      if (v != 0 && ++head_writes < 3) rig.gt.regs.poke(0x2034, 0);
    });
    IntelMemRingEngine e(rig.uncore);
    RingStart s;
    s.ring_size = 8192;
    s.ring_ggtt = 0x20000;
    s.head = s.tail = 0x800;
    s.status_page = 0x7000;
    CHECK(e.start(s) == MemStatus::Ok && head_writes == 3);
  }
  {
    // Not idle in time: not fatal (HEAD decides).
    IntelMemRig rig(Platform::IvyBridge);
    rig.gt.regs.define(0x20c0).on_read([](uint64_t v) -> uint64_t { return v & ~uint64_t{1u << 5}; });
    IntelMemRingEngine e(rig.uncore);
    RingStart s;
    s.ring_size = 4096;
    s.ring_ggtt = 0x20000;
    s.status_page = 0x7000;
    CHECK(e.start(s) == MemStatus::Ok && e.last_idle_timeout());
  }
  {
    IntelMemRig rig(Platform::IvyBridge);
    rig.gt.regs.set_dead(true);
    IntelMemRingEngine e(rig.uncore);
    RingStart s;
    s.ring_size = 4096;
    s.ring_ggtt = 0x20000;
    s.status_page = 0x7000;
    const MemStatus st = e.start(s);
    CHECK(st == MemStatus::Dead || st == MemStatus::NoWake);
    uint32_t size = 0;
    const MemStatus cs = e.legacy_context_size(&size);
    CHECK(cs == MemStatus::Dead || cs == MemStatus::NoWake);
  }
}

void test_tail_and_semaphores() {
  // Sandy Bridge video decode: the wake handshake around the tail write.
  {
    IntelMemRig rig(Platform::SandyBridge);
    rig.gt.regs.define(0x12198).width(8);
    std::atomic<int> polls{0};
    rig.gt.regs.define(0x12050).on_read([&](uint64_t v) -> uint64_t { return ++polls < 3 ? (v | 8) : (v & ~uint64_t{8}); });
    IntelMemRingEngine e(rig.uncore);
    CHECK(e.write_tail(EngineClass::Video, 0, 0x400) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{0x12050, 0x00010001}, {0x12198, 0}, {0x12030, 0x400}, {0x12050, 0x00010000}}));
    CHECK(rig.gt.regs.read_count(0x12030) >= 1);   // the posting read
    CHECK(rig.gt.regs.violations().empty());
    // The engine never wakes: the tail is still written, Timeout says so.
    rig.gt.regs.define(0x12050).on_read([](uint64_t v) -> uint64_t { return v | 8; });
    rig.gt.regs.clear_log();
    CHECK(e.write_tail(EngineClass::Video, 0, 0x408) == MemStatus::Timeout);
    CHECK(rig.gt.regs.wrote_in_order({{0x12030, 0x408}, {0x12050, 0x00010000}}));
    CHECK(e.write_tail(EngineClass::Video, 0, 0x404) == MemStatus::BadArgument);
  }
  {
    // Other engines: a plain write.
    IntelMemRig rig(Platform::IvyBridge);
    IntelMemRingEngine e(rig.uncore);
    rig.gt.regs.clear_log();
    CHECK(e.write_tail(EngineClass::Video, 0, 0x400) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x12030).size() == 1 && rig.gt.regs.writes_to(0x12050).empty());
    // RING_SYNC_0..2 cleared; the semaphore-wait bit of RING_CTL.
    rig.gt.regs.poke(0x22040, 5);
    rig.gt.regs.poke(0x22044, 6);
    rig.gt.regs.poke(0x22048, 7);
    CHECK(e.reset_semaphores(EngineClass::Copy, 0) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0x22040) == 0 && rig.gt.regs.peek(0x22044) == 0 && rig.gt.regs.peek(0x22048) == 0);
    bool waiting = false;
    rig.gt.regs.poke(0x2203c, (1u << 10) | 1);
    CHECK(e.waiting_on_semaphore(EngineClass::Copy, 0, &waiting) == MemStatus::Ok && waiting);
    rig.gt.regs.poke(0x2203c, 1);
    CHECK(e.waiting_on_semaphore(EngineClass::Copy, 0, &waiting) == MemStatus::Ok && !waiting);
  }
  {
    IntelMemRig rig(Platform::Skylake);
    IntelMemRingEngine e(rig.uncore);
    CHECK(e.reset_semaphores(EngineClass::Render, 0) == MemStatus::Unsupported);
    uint32_t size = 0;
    CHECK(e.legacy_context_size(&size) == MemStatus::Unsupported);
  }
  {
    // The legacy context size from the register.
    IntelMemRig ivb(Platform::IvyBridge), ilk(Platform::Ironlake), hsw(Platform::Haswell), gm45(Platform::I945G);
    ivb.gt.regs.poke(0x21a8, (100u << 9) | 30u);
    ilk.gt.regs.poke(0x21a0, 0x3F);
    uint32_t size = 0;
    CHECK(IntelMemRingEngine(ivb.uncore).legacy_context_size(&size) == MemStatus::Ok && size == 12288);
    CHECK(IntelMemRingEngine(ilk.uncore).legacy_context_size(&size) == MemStatus::Ok && size == 4096);
    CHECK(IntelMemRingEngine(hsw.uncore).legacy_context_size(&size) == MemStatus::Ok && size == 17 * 4096);
    CHECK(IntelMemRingEngine(gm45.uncore).legacy_context_size(&size) == MemStatus::Unsupported);
    ivb.gt.regs.poke(0x21a8, 0);
    CHECK(IntelMemRingEngine(ivb.uncore).legacy_context_size(&size) == MemStatus::Invalid);
  }
}

void test_descriptors() {
  uint64_t d = 0;
  DescriptorFields f;
  f.context = 0x12345000;
  f.software_id = 0x1ABCDE;
  CHECK(encode_descriptor(make_device(Platform::Broadwell), f, &d) == MemStatus::Ok);
  CHECK(d == ((uint64_t{0x1ABCDE} << 32) | 0x12345000 | (1u << 8) | (3u << 3) | 1));
  f.legacy_32bit = true;
  f.l3_llc_coherent = true;
  f.force_restore = true;
  CHECK(encode_descriptor(make_device(Platform::Broadwell), f, &d) == MemStatus::Ok);
  CHECK(d == ((uint64_t{0x1ABCDE} << 32) | 0x12345000 | (1u << 8) | (1u << 5) | (1u << 3) | 4 | 1));
  CHECK(encode_descriptor(make_device(Platform::Skylake), f, &d) == MemStatus::BadArgument);   // bit 5 is gen 8 only
  f.l3_llc_coherent = false;
  f.software_id = 1u << 21;
  CHECK(encode_descriptor(make_device(Platform::Skylake), f, &d) == MemStatus::BadArgument);
  // Gen 11 to 12.10: ID 47:37, instance 53:48, class 63:61; gen 12 priority 10:9.
  DescriptorFields g;
  g.context = 0x8000;
  g.software_id = 0x7FE;
  g.engine_class = EngineClass::Copy;
  g.engine_instance = 3;
  g.priority = 2;
  CHECK(encode_descriptor(make_device(Platform::TigerLake), g, &d) == MemStatus::Ok);
  CHECK(d == ((uint64_t{3} << 61) | (uint64_t{3} << 48) | (uint64_t{0x7FE} << 37) | (2u << 9) | (1u << 8) | (3u << 3) | 0x8000 | 1));
  CHECK(encode_descriptor(make_device(Platform::IceLake), g, &d) == MemStatus::Ok && ((d >> 9) & 3) == 0);   // no priority before gen 12
  g.software_id = 0x7FF;
  CHECK(encode_descriptor(make_device(Platform::TigerLake), g, &d) == MemStatus::BadArgument);   // the idle ID
  CHECK(encode_descriptor(make_device(Platform::IceLake), g, &d) == MemStatus::Ok);
  g.priority = 3;
  g.software_id = 1;
  CHECK(encode_descriptor(make_device(Platform::TigerLake), g, &d) == MemStatus::BadArgument);
  // 12.50 and later: ID 54:39, counter 63:58.
  DescriptorFields h;
  h.context = 0x9000;
  h.software_id = 0xFFFE;
  h.software_counter = 63;
  CHECK(encode_descriptor(make_device(Platform::Dg2), h, &d) == MemStatus::Ok);
  CHECK(d == ((uint64_t{63} << 58) | (uint64_t{0xFFFE} << 39) | (1u << 9) | (1u << 8) | (3u << 3) | 0x9000 | 1));
  h.software_id = 0xFFFF;
  CHECK(encode_descriptor(make_device(Platform::Dg2), h, &d) == MemStatus::BadArgument);
  h.software_id = 0;
  h.context = 0x9800;
  CHECK(encode_descriptor(make_device(Platform::Dg2), h, &d) == MemStatus::BadArgument);
  h.context = 0x1'0000'0000ull;
  CHECK(encode_descriptor(make_device(Platform::Dg2), h, &d) == MemStatus::BadArgument);
  CHECK(encode_descriptor(make_device(Platform::Haswell), f, &d) == MemStatus::Unsupported);
  CHECK(descriptor_context(0xFFFF'0000'1234'5F15ull) == 0x12345000);
}

void test_status_decode() {
  const ExeclistStatus a = decode_execlist_status(make_device(Platform::TigerLake), 1 | 4 | 8 | (1u << 7) | (5u << 8) | (0x1234u << 12) | (1u << 27) | (1u << 30), 0x77);
  CHECK(a.queue_invalid && !a.two_loads_pending && a.preempt_to_idle_pending && a.queue_valid && a.context_active && a.active_element == 5);
  CHECK(a.switch_reason == 0x1234 && a.arbitration_enabled && a.load_pending && a.context_id == 0x77);
  const ExeclistStatus b = decode_execlist_status(make_device(Platform::Skylake), 1 | 2 | 4 | 16 | (0x55u << 5) | (2u << 14) | (1u << 16) | (1u << 18), 9);
  CHECK(b.current_pointer == 1 && b.write_pointer == 1 && b.queue_full && b.element0_valid && !b.element1_valid && b.switch_reason == 0x55);
  CHECK(b.active_status == 2 && b.arbitration_enabled && b.element0_active && !b.element1_active && b.context_id == 9);
}

// ---------------------------------------------------------------- execlists

struct Engine {
  explicit Engine(Platform p, EngineClass c = EngineClass::Render, DriverFlavour flavour = DriverFlavour::I915, bool msix = false)
      : rig(p), page(1024, 0) {
    ExeclistConfig config;
    config.engine_class = c;
    config.flavour = flavour;
    config.status_page = ArrayView<uint32_t>(page.data(), page.size());
    config.status_page_ggtt = 0x5000;
    config.msix = msix;
    engine = new_engine(config);
  }
  IntelMemExeclistEngine* new_engine(const ExeclistConfig& c) {
    storage.emplace_back(new IntelMemExeclistEngine(rig.uncore, c));
    return storage.back().get();
  }
  // The hardware writes one CSB entry and moves the write pointer.
  void hw(uint32_t low, uint32_t high) {
    const uint32_t n = engine->csb_entries();
    hw_ptr = (hw_ptr + 1) % n;
    __atomic_store_n(&page[0x10 + 2 * hw_ptr], low, __ATOMIC_RELAXED);
    __atomic_store_n(&page[0x10 + 2 * hw_ptr + 1], high, __ATOMIC_RELAXED);
    __atomic_store_n(&page[engine->csb_write_pointer_dword()], hw_ptr, __ATOMIC_RELEASE);
  }
  uint32_t process() {
    count = 0;
    last = engine->process_csb(ArrayView<ExeclistEvent>(events, 16), &count);
    return count;
  }
  IntelMemRig rig;
  std::vector<uint32_t> page;
  std::vector<std::unique_ptr<IntelMemExeclistEngine>> storage;
  IntelMemExeclistEngine* engine = nullptr;
  uint32_t hw_ptr = 0;
  ExeclistEvent events[16];
  uint32_t count = 0;
  MemStatus last = MemStatus::Ok;
};

uint64_t desc(Platform p, uint64_t context, uint32_t id) {
  DescriptorFields f;
  f.context = context;
  f.software_id = id;
  uint64_t d = 0;
  (void)encode_descriptor(make_device(p), f, &d);
  return d;
}

bool event_is(const ExeclistEvent& e, ExeclistEventKind kind, uint32_t tag, bool completed = false) {
  return e.kind == kind && (kind == ExeclistEventKind::Idle || e.tag == tag) && e.completed == completed;
}

void test_execlist_gen8() {
  Engine e(Platform::Broadwell);
  uint32_t esr = 99;
  e.rig.gt.regs.poke(0x20b8, 0x10);
  CHECK(e.engine->start(&esr) == MemStatus::Ok && esr == 0x10);
  CHECK(e.rig.gt.regs.wrote_in_order({{0x2098, 0xFFFFFFFF}, {0x229c, 0x80008000}, {0x209c, 0x01000000}, {0x2080, 0x5000}, {0x20b4, 0xFFFFFFFF},
                                      {0x20b0, 0xFFFFFFFF}, {0x20b4, 0xFFFFFFFE}, {0x23a0, 0xFFFF0505}, {0x23a0, 0xFFFF0505}}));
  CHECK(e.page[0x1f] == 5 && e.page[0x10] == 0xFFFFFFFF && e.page[0x1b] == 0xFFFFFFFF);
  e.hw_ptr = 5;
  const uint64_t a = desc(Platform::Broadwell, 0x10000, 1), b = desc(Platform::Broadwell, 0x20000, 2), c = desc(Platform::Broadwell, 0x30000, 3);
  const ExeclistElement ab[2] = {{a, 1}, {b, 2}};
  e.rig.gt.regs.clear_log();
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(ab)) == MemStatus::Ok && e.engine->pending());
  CHECK(e.rig.gt.regs.wrote_exactly({{0x2230, static_cast<uint32_t>(b >> 32)}, {0x2230, static_cast<uint32_t>(b)},
                                     {0x2230, static_cast<uint32_t>(a >> 32)}, {0x2230, static_cast<uint32_t>(a)}}) ||
        e.rig.gt.regs.wrote_in_order({{0x2230, static_cast<uint32_t>(b >> 32)}, {0x2230, static_cast<uint32_t>(b)},
                                      {0x2230, static_cast<uint32_t>(a >> 32)}, {0x2230, static_cast<uint32_t>(a)}}));
  const ExeclistElement only_c[1] = {{c, 3}};
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(only_c)) == MemStatus::Busy);   // not yet acknowledged
  // Idle to active: promoted.
  e.hw(1, 0);
  CHECK(e.process() == 1 && event_is(e.events[0], ExeclistEventKind::Promoted, 1) && !e.engine->pending());
  ExeclistElement in[2];
  CHECK(e.engine->inflight(ArrayView<ExeclistElement>(in)) == 2 && in[0].tag == 1 && in[1].tag == 2);
  // Element switch with complete, then complete + active to idle.
  e.hw((1u << 2) | (1u << 4), 1);
  e.hw((1u << 3) | (1u << 4), 2);
  CHECK(e.process() == 3);
  CHECK(event_is(e.events[0], ExeclistEventKind::SwitchedOut, 1, true) && event_is(e.events[1], ExeclistEventKind::SwitchedOut, 2, true));
  CHECK(event_is(e.events[2], ExeclistEventKind::Idle, 0));
  CHECK(e.engine->inflight(ArrayView<ExeclistElement>(in)) == 0);
  // Consumed entries are all-ones again.
  CHECK(e.page[0x10] == 0xFFFFFFFF && e.page[0x13] == 0xFFFFFFFF);
  // Nothing new: no events.
  CHECK(e.process() == 0 && e.last == MemStatus::Ok);

  // Preemption: C replaces A, the busy-wait flag is up until the promotion.
  const ExeclistElement only_a[1] = {{a, 1}};
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(only_a)) == MemStatus::Ok);
  e.hw(1, 0);
  CHECK(e.process() == 1);
  CHECK(e.engine->preempt(ArrayView<const ExeclistElement>(only_c)) == MemStatus::Ok && e.engine->preempt_flag() && e.page[0x32] == 1);
  e.hw(2, 0);   // preempted
  CHECK(e.process() == 2 && event_is(e.events[0], ExeclistEventKind::SwitchedOut, 1, false) && event_is(e.events[1], ExeclistEventKind::Promoted, 3));
  CHECK(!e.engine->preempt_flag() && e.page[0x32] == 0);
  // A lite restore: C again while C runs (the same context in element 0): no SwitchedOut for it.
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(only_c)) == MemStatus::Ok);
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(only_c)) == MemStatus::Ok);   // and once more before the acknowledgement
  e.hw(2, 0);
  CHECK(e.process() == 1 && event_is(e.events[0], ExeclistEventKind::Promoted, 3));
  // A failed preemption leaves the flag down.
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(only_a)) == MemStatus::Ok);
  CHECK(e.engine->preempt(ArrayView<const ExeclistElement>(only_c)) == MemStatus::Busy && !e.engine->preempt_flag());
  e.hw(2, 0);
  CHECK(e.process() == 2);
  // A torn read: the pointer moved, the entry is still all-ones; after 10 us the MMIO copy (base + 0x370 + 8 i) is used.
  e.hw_ptr = (e.hw_ptr + 1) % 6;
  e.rig.gt.regs.poke(0x2370 + 8 * e.hw_ptr, (1u << 3) | (1u << 4));
  e.rig.gt.regs.poke(0x2374 + 8 * e.hw_ptr, 1);
  __atomic_store_n(&e.page[0x1f], e.hw_ptr, __ATOMIC_RELEASE);
  const uint64_t t0 = e.rig.time.now_us();
  CHECK(e.process() == 2 && event_is(e.events[0], ExeclistEventKind::SwitchedOut, 1, true) && e.engine->torn_reads() == 1);
  CHECK(e.rig.time.now_us() - t0 >= IntelMemExeclistEngine::kTornReadUs);
  // An entry nobody expected is counted, not acted on.
  e.hw(1u << 4, 0);
  CHECK(e.process() == 0 && e.engine->unexpected_waits() == 1);
  // A write pointer out of range.
  e.page[0x1f] = 6;
  CHECK(e.process() == 0 && e.last == MemStatus::Invalid);
  // Reset: back to the initial pointers.
  CHECK(e.engine->reset_csb() == MemStatus::Ok && e.page[0x1f] == 5);
  // Bad submissions.
  const ExeclistElement same[2] = {{a, 1}, {a | 4, 1}};
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(same)) == MemStatus::BadArgument);
  const ExeclistElement invalid[1] = {{a & ~uint64_t{1}, 1}};
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(invalid)) == MemStatus::BadArgument);
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>()) == MemStatus::BadArgument);
  CHECK(e.engine->preempt_to_idle() == MemStatus::Unsupported);   // gen 11 and later
  CHECK(e.rig.gt.regs.violations().empty());
}

void test_execlist_gen12() {
  Engine e(Platform::TigerLake, EngineClass::Copy);
  CHECK(e.engine->start() == MemStatus::Ok);
  CHECK(e.engine->csb_entries() == 12 && e.page[0x2f] == 11);
  CHECK(e.rig.gt.regs.wrote_in_order({{0x2229c, 0x00080008}, {0x223a0, 0xFFFF0B0B}}));
  e.hw_ptr = 11;
  const uint64_t a = desc(Platform::TigerLake, 0x10000, 1), b = desc(Platform::TigerLake, 0x20000, 2);
  const ExeclistElement ab[2] = {{a, 10}, {b, 20}};
  e.rig.gt.regs.clear_log();
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(ab)) == MemStatus::Ok);
  CHECK(e.rig.gt.regs.wrote_exactly({{0x22510, static_cast<uint32_t>(a)}, {0x22514, static_cast<uint32_t>(a >> 32)},
                                     {0x22518, static_cast<uint32_t>(b)}, {0x2251c, static_cast<uint32_t>(b >> 32)}, {0x22550, 1}}) ||
        e.rig.gt.regs.wrote_in_order({{0x22510, static_cast<uint32_t>(a)}, {0x22514, static_cast<uint32_t>(a >> 32)},
                                      {0x22518, static_cast<uint32_t>(b)}, {0x2251c, static_cast<uint32_t>(b >> 32)}, {0x22550, 1}}));
  const uint32_t away_none = 0x7FFu << 15;
  e.hw(1, away_none);                 // new queue, from idle
  e.hw(0, (1u << 15) | 0);            // A switched away, complete
  e.hw(0, (2u << 15) | 0);            // B switched away
  CHECK(e.process() == 4);
  CHECK(event_is(e.events[0], ExeclistEventKind::Promoted, 10) && event_is(e.events[1], ExeclistEventKind::SwitchedOut, 10, true));
  CHECK(event_is(e.events[2], ExeclistEventKind::SwitchedOut, 20, true) && event_is(e.events[3], ExeclistEventKind::Idle, 0));
  // A wait event (switch detail not 0) is counted and reported not completed.
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(ab)) == MemStatus::Ok);
  e.hw(1, away_none);
  e.hw(0, (1u << 15) | 3);
  CHECK(e.process() == 2 && event_is(e.events[1], ExeclistEventKind::SwitchedOut, 10, false) && e.engine->unexpected_waits() == 1);
  // Preempt to idle.
  e.rig.gt.regs.clear_log();
  CHECK(e.engine->preempt_to_idle() == MemStatus::Ok);
  CHECK(e.rig.gt.regs.writes_to(0x22550) == std::vector<uint64_t>{2});
  e.hw(1, (2u << 15));
  CHECK(e.process() == 2 && event_is(e.events[0], ExeclistEventKind::SwitchedOut, 20, true) && event_is(e.events[1], ExeclistEventKind::Idle, 0));
  // Torn read on gen 12: MMIO copy at base + 0x3c0.
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(ab)) == MemStatus::Ok);
  e.hw_ptr = (e.hw_ptr + 1) % 12;
  e.rig.gt.regs.poke(0x223c0 + 8 * e.hw_ptr, 1);
  e.rig.gt.regs.poke(0x223c4 + 8 * e.hw_ptr, away_none);
  e.page[0x2f] = e.hw_ptr;
  CHECK(e.process() == 1 && event_is(e.events[0], ExeclistEventKind::Promoted, 10) && e.engine->torn_reads() == 1);
  // Status.
  ExeclistStatus s;
  e.rig.gt.regs.poke(0x22234, 1u << 7);
  e.rig.gt.regs.poke(0x22238, 0x42);
  CHECK(e.engine->status(&s) == MemStatus::Ok && s.context_active && s.context_id == 0x42);
}

void test_execlist_dg2_and_xe() {
  // 12.50 format: new queue in the high dword's bit 1, away "none" = high bits 31:10 all ones, detail in the low dword.
  Engine e(Platform::Dg2, EngineClass::Render, DriverFlavour::Xe, true);
  CHECK(e.engine->start() == MemStatus::Ok);
  CHECK(e.rig.gt.regs.wrote_in_order({{0x2098, 0xFFFFFFFF}, {0x229c, 0x00080008}, {0x2080, 0x5000}, {0x14800, 0x00010001}, {0x229c, 0x20002000}, {0x23a0, 0xFFFF0B0B}}));
  CHECK(e.rig.gt.regs.writes_to(0x20b4).empty());   // the xe setup leaves EMR alone
  e.hw_ptr = 11;
  const uint64_t a = desc(Platform::Dg2, 0x10000, 1);
  const ExeclistElement one[1] = {{a, 7}};
  CHECK(e.engine->submit(ArrayView<const ExeclistElement>(one)) == MemStatus::Ok);
  e.hw(0, 0xFFFFFC00u | 2);
  e.hw(0, 1u << 10);
  CHECK(e.process() == 3 && event_is(e.events[0], ExeclistEventKind::Promoted, 7) && event_is(e.events[1], ExeclistEventKind::SwitchedOut, 7, true));
  // An engine the generation does not have.
  Engine m(Platform::Skylake, EngineClass::Compute);
  CHECK(m.engine->start() == MemStatus::Unsupported);
  CHECK(m.engine->process_csb(ArrayView<ExeclistEvent>(m.events, 16), &m.count) == MemStatus::Unsupported);
  // A status page that is too small or misaligned.
  Engine s(Platform::Skylake);
  ExeclistConfig c;
  c.status_page = ArrayView<uint32_t>(s.page.data(), 512);
  c.status_page_ggtt = 0x5000;
  CHECK(s.new_engine(c)->start() == MemStatus::BadArgument);
  c.status_page = ArrayView<uint32_t>(s.page.data(), 1024);
  c.status_page_ggtt = 0x5800;
  CHECK(s.new_engine(c)->start() == MemStatus::BadArgument);
  // A dead device.
  Engine d(Platform::Skylake);
  d.rig.gt.regs.set_dead(true);
  const MemStatus st = d.engine->start();
  CHECK(st == MemStatus::Dead || st == MemStatus::NoWake);
}

void test_timeslicer() {
  IntelMemTimeslicer t(1000);
  t.update(1, 0);
  CHECK(!t.armed() && !t.expired(5000));
  t.update(2, 100);
  CHECK(t.armed() && t.deadline() == 1100 && !t.expired(1099) && t.expired(1100));
  t.update(3, 500);
  CHECK(t.deadline() == 1100);   // already armed: the slice does not restart
  t.switched(1200);
  CHECK(t.deadline() == 2200);
  t.update(1, 1300);
  CHECK(!t.armed());
  ExeclistElement q[3] = {{1, 1}, {2, 2}, {3, 3}};
  IntelMemTimeslicer::rotate(ArrayView<ExeclistElement>(q));
  CHECK(q[0].tag == 2 && q[1].tag == 3 && q[2].tag == 1);
}

// Submissions from two threads against a hardware thread that acknowledges each submission and completes it, with a third thread
// processing the buffer: every submission is promoted and switched out exactly once.
void test_execlist_threads() {
  Engine e(Platform::Skylake);
  CHECK(e.engine->start() == MemStatus::Ok);
  e.hw_ptr = 5;
  constexpr int kPerThread = 300;
  std::atomic<int> promoted{0}, switched{0}, submitted{0};
  std::atomic<bool> stop{false};
  std::thread hardware([&] {
    while (!stop.load()) {
      ExeclistElement in[2];
      if (e.engine->pending()) {
        // Acknowledge and complete in one go (both entries, then the pointer).
        const uint32_t n = 6;
        const uint32_t p1 = (e.hw_ptr + 1) % n, p2 = (e.hw_ptr + 2) % n;
        __atomic_store_n(&e.page[0x10 + 2 * p1], 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&e.page[0x11 + 2 * p1], 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&e.page[0x10 + 2 * p2], (1u << 3) | (1u << 4), __ATOMIC_RELAXED);
        __atomic_store_n(&e.page[0x11 + 2 * p2], 0u, __ATOMIC_RELAXED);
        e.hw_ptr = p2;
        __atomic_store_n(&e.page[0x1f], p2, __ATOMIC_RELEASE);
        // Wait for the driver to see both before the next.
        while (!stop.load() && (e.engine->inflight(ArrayView<ExeclistElement>(in)) != 0 || __atomic_load_n(&e.page[0x10 + 2 * p2], __ATOMIC_ACQUIRE) != 0xFFFFFFFFu))
          std::this_thread::yield();
      } else {
        std::this_thread::yield();
      }
    }
  });
  std::thread consumer([&] {
    ExeclistEvent ev[16];
    while (!stop.load()) {
      uint32_t n = 0;
      if (e.engine->process_csb(ArrayView<ExeclistEvent>(ev, 16), &n) != MemStatus::Ok) __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);
      for (uint32_t i = 0; i < n; ++i) {
        promoted += ev[i].kind == ExeclistEventKind::Promoted;
        switched += ev[i].kind == ExeclistEventKind::SwitchedOut;
      }
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> submitters;
  for (int t = 0; t < 2; ++t)
    submitters.emplace_back([&, t] {
      const uint64_t d = desc(Platform::Skylake, 0x10000 + 0x1000 * static_cast<uint64_t>(t), static_cast<uint32_t>(t + 1));
      const ExeclistElement one[1] = {{d, static_cast<uint32_t>(t)}};
      for (int i = 0; i < kPerThread; ++i) {
        // Wait until the engine is idle, then submit; Busy means the other thread got there first.
        for (;;) {
          ExeclistElement in[2];
          if (!e.engine->pending() && e.engine->inflight(ArrayView<ExeclistElement>(in)) == 0) {
            const MemStatus st = e.engine->submit(ArrayView<const ExeclistElement>(one));
            if (st == MemStatus::Ok) break;
          }
          std::this_thread::yield();
        }
        ++submitted;
      }
    });
  for (std::thread& t : submitters) t.join();
  for (int spin = 0; spin < 2'000'000 && (promoted.load() < submitted.load() || switched.load() < promoted.load()); ++spin) std::this_thread::yield();
  stop = true;
  hardware.join();
  consumer.join();
  // A submit that raced another (both saw the engine idle) is refused as Busy and retried: every submission is promoted once and
  // completes once.
  CHECK(submitted.load() == 2 * kPerThread && promoted.load() == submitted.load() && switched.load() == promoted.load());
  CHECK(e.engine->unexpected_waits() == 0);
}

}  // namespace

int main() {
  test_ring_start();
  test_tail_and_semaphores();
  test_descriptors();
  test_status_decode();
  test_execlist_gen8();
  test_execlist_gen12();
  test_execlist_dg2_and_xe();
  test_timeslicer();
  test_execlist_threads();
  if (g_failed) {
    printf("IntelMemEngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemEngineTest: all passed\n");
  return 0;
}
