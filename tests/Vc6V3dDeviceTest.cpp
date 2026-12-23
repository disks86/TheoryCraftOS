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

// Vc6V3dDevice against the job-taking model of FakeVc6V3dGpu.hpp, single-threaded (KernelStubs: no thread, the device polls and pumps its work
// from wait()): bring-up and every failure of it (7.1, 15.2), buffers (9.4), bin/render/TFU/CSD start sequences (10.2, 10.4, 10.6), cache cleans
// (10.5), the binner's overflow memory (10.3), hang recovery and device loss (10.7, 15.4), runtime suspend and resume (15.3), the MMU fault path
// (14.3), performance monitors and the clock measurement (5.10, 15.5, 17.4), and allocation failure at every step of start().
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVc6V3dGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dLayout.hpp"

using namespace hardware::vc6_v3d;
using drivertest::FakeVc6V3dBoard;
using drivertest::FakeVc6V3dGpu;
using drivertest::RegisterModel;
using G = drivertest::FakeVc6V3dGpu;
using Status = hardware::driver::ResourceStatus;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kVersions[] = {33, 41, 42, 71};

struct Rig {
  FakeVc6V3dBoard board;
  Vc6V3dDevice device;
  explicit Rig(uint32_t version) : board(version) {}
  ~Rig() { device.stop(); }
  const Vc6V3dChipInfo* chip() const { return chip_for(board.device); }
  Vc6V3dDevice::StartError start() { return device.start(board.config(chip())); }
  Vc6V3dBuffer buffer(uint64_t bytes) {
    Vc6V3dBuffer b;
    CHECK(device.create_buffer(bytes, &b) == BufferError::None);
    return b;
  }
  bool clean() const {
    const std::vector<std::string> v = board.gpu.violations();
    for (const std::string& line : v) printf("  violation: %s\n", line.c_str());
    return v.empty();
  }
};

// A frame: a bin list and a render list in their own buffers, tile allocation and tile state.
struct Frame {
  Vc6V3dBuffer bcl, rcl, tiles, state;
  Vc6V3dClSubmit submit(bool bin = true) const {
    Vc6V3dClSubmit s;
    if (bin) {
      s.bcl_start = bcl.gpu_address;
      s.bcl_end = bcl.gpu_address + 64;
      s.qma = tiles.gpu_address;
      s.qms = static_cast<uint32_t>(tiles.size);
      s.qts = state.gpu_address;
    }
    s.rcl_start = rcl.gpu_address;
    s.rcl_end = rcl.gpu_address + 96;
    s.client = 7;
    return s;
  }
};
Frame make_frame(Rig& r) {
  Frame f;
  f.bcl = r.buffer(8192);
  f.rcl = r.buffer(8192);
  f.tiles = r.buffer(64 * 1024);
  f.state = r.buffer(4096);
  return f;
}
void free_frame(Rig& r, Frame& f) {
  for (Vc6V3dBuffer* b : {&f.bcl, &f.rcl, &f.tiles, &f.state}) r.device.destroy_buffer(*b);
}

// The writes to the given registers only, in order.
std::vector<RegisterModel::Write> writes_among(const RegisterModel& m, std::initializer_list<uint64_t> offsets) {
  std::vector<RegisterModel::Write> out;
  for (const RegisterModel::Write& w : m.writes())
    for (uint64_t o : offsets)
      if (w.offset == o) out.push_back(w);
  return out;
}
bool same(const std::vector<RegisterModel::Write>& got, const std::vector<RegisterModel::Write>& wanted) {
  bool ok = got.size() == wanted.size();
  for (uint64_t i = 0; ok && i < got.size(); ++i) ok = got[i].offset == wanted[i].offset && got[i].value == wanted[i].value;
  if (!ok) {
    printf("  got:");
    for (const RegisterModel::Write& w : got) printf(" %llx=%llx", (unsigned long long)w.offset, (unsigned long long)w.value);
    printf("\n");
  }
  return ok;
}

// --- bring-up

void test_start_stop() {
  for (const uint32_t v : kVersions) {
    Rig r(v);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    CHECK(r.device.started() && r.device.powered());
    CHECK(r.device.identity().version() == v);
    CHECK(!r.device.threaded());
    CHECK(r.device.interrupt_driven());
    CHECK(r.board.lines.total_attached() == (v == 42 ? 1u : 2u));
    CHECK(r.board.gpu.powered());
    CHECK(r.clean());
    r.device.stop();
    CHECK(!r.device.started());
    CHECK(r.board.lines.total_attached() == 0);
    CHECK(r.board.resources.all_off());
    CHECK(r.board.resources.unbalanced == 0);
    CHECK(r.board.arena.live_device_allocations() == 0);
    CHECK(r.board.arena.live_heap_allocations() == 0);
    // Started again on the same object.
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    r.device.stop();
    CHECK(r.board.resources.all_off());
  }
  // 15.3 order on 7.1: the domain, then the clock, then the SMS power-on, then the first core access.
  Rig r(71);
  CHECK(r.start() == Vc6V3dDevice::StartError::None);
  CHECK(r.board.log.in_order({"power_on gpu@1002000000 ", "clock_enable gpu@1002000000 "}));
}

void test_start_failures() {
  {
    Rig r(42);
    Vc6V3dDevice::Config c = r.board.config(r.chip());
    c.hub = nullptr;
    CHECK(r.device.start(c) == Vc6V3dDevice::StartError::BadConfig);
    c = r.board.config(r.chip());
    c.cpu_page_bytes = 6000;
    CHECK(r.device.start(c) == Vc6V3dDevice::StartError::BadConfig);
    c = r.board.config(&kChips[3]);   // a 7.1 row without an SMS window
    c.sms = nullptr;
    CHECK(r.device.start(c) == Vc6V3dDevice::StartError::BadConfig);
  }
  {
    Rig r(42);
    r.board.resources.fail("power_on", "", Status::Failed);
    CHECK(r.start() == Vc6V3dDevice::StartError::PowerFailed);
    CHECK(strcmp(r.device.failed_step(), "power domain") == 0);
    CHECK(r.board.resources.all_off());
    CHECK(r.board.arena.live_heap_allocations() == 0);
  }
  {
    Rig r(42);
    r.board.resources.fail("clock_enable", "", Status::Failed);
    CHECK(r.start() == Vc6V3dDevice::StartError::PowerFailed);
    CHECK(r.board.resources.all_off());
  }
  {
    // The firmware's clock (section 8): Unsupported is taken as running, and never disabled.
    Rig r(42);
    r.board.resources.fail("clock_enable", "", Status::Unsupported);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    CHECK(r.device.clock_assumed());
    r.device.stop();
    CHECK(!r.board.log.contains("clock_disable gpu@7ec00000 "));
    CHECK(r.board.resources.all_off());
  }
  {
    Rig r(71);
    r.board.gpu.hw.sms_stuck = true;
    CHECK(r.start() == Vc6V3dDevice::StartError::SmsFailed);
    CHECK(r.board.resources.all_off());
    CHECK(r.board.arena.live_device_allocations() == 0);
  }
  {
    // A 4.2 description on a 7.1 GPU: identification fails and everything is given back.
    Rig r(71);
    Vc6V3dDevice::Config c = r.board.config(&kChips[2]);
    CHECK(r.device.start(c) == Vc6V3dDevice::StartError::Identity);
    CHECK(r.device.identity_error() != IdentityError::None);
    CHECK(r.board.resources.all_off());
    CHECK(r.board.lines.total_attached() == 0);
  }
  {
    // The MMU's TLB clear never ends.
    Rig r(42);
    r.board.gpu.hw.tlb_stuck = true;
    CHECK(r.start() == Vc6V3dDevice::StartError::MmuFailed);
    CHECK(r.board.resources.all_off());
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
}

void test_allocation_failures() {
  for (const uint32_t v : {42u, 71u}) {
    bool started = false;
    for (uint32_t n = 0; n < 64 && !started; ++n) {
      Rig r(v);
      r.board.arena.fail_after(n);
      const Vc6V3dDevice::StartError e = r.start();
      if (e == Vc6V3dDevice::StartError::None) {
        started = true;
        r.board.arena.clear_failures();
        Vc6V3dBuffer b;
        CHECK(r.device.create_buffer(4096, &b) == BufferError::None);
        r.device.destroy_buffer(b);
        r.device.stop();
      } else {
        CHECK(e == Vc6V3dDevice::StartError::OutOfMemory);
        CHECK(r.board.resources.all_off());
        CHECK(r.board.lines.total_attached() == 0);
      }
      CHECK(r.board.arena.live_device_allocations() == 0);
      CHECK(r.board.arena.live_heap_allocations() == 0);
    }
    CHECK(started);
    // A buffer that cannot be allocated, then one more page table level that cannot.
    Rig r(v);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    r.board.arena.fail_after(0);
    Vc6V3dBuffer b;
    CHECK(r.device.create_buffer(4096, &b) == BufferError::OutOfMemory);
    CHECK(!b.valid());
    r.board.arena.clear_failures();
  }
}

// --- buffers

void test_buffers() {
  Rig r(42);
  CHECK(r.start() == Vc6V3dDevice::StartError::None);
  Vc6V3dBuffer b;
  CHECK(r.device.create_buffer(0, &b) == BufferError::BadSize);
  CHECK(r.device.create_buffer(5000, &b) == BufferError::None);
  CHECK(b.size == 8192);
  CHECK((b.gpu_address & 4095) == 0);
  CHECK(r.device.range_mapped(b.gpu_address, 8192, true));
  CHECK(!r.device.range_mapped(b.gpu_address, 8193 + 4096, false));
  CHECK(r.device.address_space()->translate(b.gpu_address + 4100).has_value());
  CHECK(r.device.address_space()->translate(b.gpu_address + 4100).value() == b.memory.bus() + 4100);
  for (const uint8_t byte : b.view()) CHECK(byte == 0);   // zero-filled
  CHECK(r.board.gpu.translate(b.gpu_address, true));
  const uint32_t clears = r.board.gpu.hw.tlb_clears.load();
  const uint32_t address = b.gpu_address;
  r.device.destroy_buffer(b);
  CHECK(!b.valid());
  CHECK(r.board.gpu.hw.tlb_clears.load() > clears);   // 9.3: flushed after the change
  CHECK(!r.device.range_mapped(address, 4096, false));
  CHECK(!r.board.gpu.translate(address, false));
  CHECK(r.board.gpu.stale_translations() == 0);
  r.device.destroy_buffer(b);   // (twice: nothing)
  CHECK(r.clean());
}

// --- jobs

void test_bin_render() {
  for (const uint32_t v : kVersions) {
    Rig r(v);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    Frame f = make_frame(r);
    r.board.gpu.hw.core.clear_log();
    Vc6V3dClSubmit s = f.submit();
    s.flush_cache = true;
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_cl(s, &out) == SubmitError::None);
    CHECK(out.count == 3);
    CHECK(out.jobs[0].queue == Queue::Bin && out.jobs[1].queue == Queue::Render && out.jobs[2].queue == Queue::CacheClean);
    CHECK(out.last.queue == Queue::CacheClean);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    for (uint32_t i = 0; i < out.count; ++i) CHECK(r.device.finished(out.jobs[i]) && r.device.job_error(out.jobs[i]) == JobError::None);
    // 10.2: BPOS = 0, the caches, tile allocation, tile state with ENABLE, then QBA and QEA; the render list's QBA, QEA.
    CHECK(same(writes_among(r.board.gpu.hw.core, {G::kBpos, G::kCt0qma, G::kCt0qms, G::kCt0qts, G::kCt0qba, G::kCt0qea, G::kCt1qba, G::kCt1qea}),
               {{G::kBpos, 0}, {G::kCt0qma, f.tiles.gpu_address}, {G::kCt0qms, f.tiles.size}, {G::kCt0qts, f.state.gpu_address | 2u},
                {G::kCt0qba, s.bcl_start}, {G::kCt0qea, s.bcl_end}, {G::kCt1qba, s.rcl_start}, {G::kCt1qea, s.rcl_end}}));
    CHECK(r.board.gpu.started_count('b') == 1 && r.board.gpu.started_count('r') == 1);
    CHECK(r.board.gpu.hw.wcf_flushes.load() >= 1);   // the cache clean after the render job
    const Vc6V3dStatistics st = r.device.statistics();
    CHECK(st.queues[0].jobs_done == 1 && st.queues[1].jobs_done == 1 && st.queues[4].jobs_done == 1);
    // A render-only job waits for a fence of another queue.
    Vc6V3dClSubmit s2 = f.submit(false);
    s2.render_waits.fences[0] = out.jobs[0];
    s2.render_waits.count = 1;
    CHECK(r.device.submit_cl(s2, &out) == SubmitError::None);
    CHECK(out.count == 1 && out.last.queue == Queue::Render);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(r.board.gpu.started_count('b') == 1 && r.board.gpu.started_count('r') == 2);
    free_frame(r, f);
    CHECK(r.clean());
  }
}

void test_submit_errors() {
  Rig r(42);
  Vc6V3dSubmitted out;
  Vc6V3dClSubmit none;
  CHECK(r.device.submit_cl(none, &out) == SubmitError::Stopped);
  CHECK(r.start() == Vc6V3dDevice::StartError::None);
  Frame f = make_frame(r);
  Vc6V3dClSubmit s = f.submit();
  s.rcl_end = s.rcl_start;
  CHECK(r.device.submit_cl(s, &out) == SubmitError::BadJob);
  s = f.submit();
  s.bcl_start = 0x7000'0000;
  s.bcl_end = 0x7000'0040;
  CHECK(r.device.submit_cl(s, &out) == SubmitError::NotMapped);
  s = f.submit();
  s.qma = f.state.gpu_address;   // the last buffer: 8 KiB from it runs into unmapped space
  s.qms = 8192;
  CHECK(r.device.submit_cl(s, &out) == SubmitError::NotMapped);
  // The CLE's read-ahead (256 bytes on 4.2): a list that ends at the very end of the last mapping is refused.
  Vc6V3dBuffer last = r.buffer(4096);
  s = f.submit(false);
  s.rcl_start = last.gpu_address;
  s.rcl_end = last.gpu_address + 4096 - 16;
  CHECK(r.device.submit_cl(s, &out) == SubmitError::NotMapped);
  s.rcl_end = last.gpu_address + 4096 - 256;
  CHECK(r.device.submit_cl(s, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  s = f.submit();
  s.bin_waits.fences[0] = Vc6V3dFence{Queue::Tfu, 5};   // never handed out
  s.bin_waits.count = 1;
  CHECK(r.device.submit_cl(s, &out) == SubmitError::BadFence);
  s.bin_waits.count = kMaxWaits + 1;
  CHECK(r.device.submit_cl(s, &out) == SubmitError::BadFence);
  s = f.submit();
  s.perfmon = 99;
  CHECK(r.device.submit_cl(s, &out) == SubmitError::NoSuchPerfmon);
  // Queue full: the render engine hangs, so jobs pile up.
  r.board.gpu.hang_render = true;
  uint32_t accepted = 0;
  SubmitError e = SubmitError::None;
  Vc6V3dFence first;
  while (e == SubmitError::None && accepted < 40) {
    e = r.device.submit_cl(f.submit(false), &out);
    if (e == SubmitError::None && accepted++ == 0) first = out.last;
  }
  CHECK(e == SubmitError::QueueFull);
  CHECK(accepted == kQueueDepth);
  r.device.stop();
  CHECK(r.device.wait(first, 0) == FenceStatus::Failed);
  CHECK(r.device.job_error(first) == JobError::Stopped);
  CHECK(r.device.wait(out.last, 0) == FenceStatus::Failed);
  CHECK(r.device.wait(Vc6V3dFence{Queue::Render, 1'000'000}, 0) == FenceStatus::Failed);   // a fence never handed out
  CHECK(r.board.resources.all_off());
}

void test_tfu() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    const G& g = r.board.gpu;
    Vc6V3dTfuSubmit t;
    t.icfg = 0x0000'1230;
    t.iia = 0x1000;
    t.iis = 0x2000;
    t.ica = 0x3000;
    t.iua = 0x4000;
    t.ioa = 0x5000;
    t.ios = 0x6000;
    t.ioc = 0x7000;
    t.coef[0] = 0x11;
    t.coef[1] = 0x22;
    t.coef[2] = 0x33;
    t.coef[3] = 0x44;
    r.board.gpu.hw.hub.clear_log();
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_tfu(t, &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    const auto tfu_writes = [&] {
      std::vector<RegisterModel::Write> w;
      for (const RegisterModel::Write& x : r.board.gpu.hw.hub.writes())
        if (x.offset >= g.tfu(0) && x.offset < g.tfu(0x40)) w.push_back(x);
      return w;
    };
    // 10.4: IIA, IIS, ICA, IUA, IOA, (IOC on 7.1), IOS, COEF0, (COEF1-3 on 7.1), then ICFG with IOC.
    if (v == 42) {
      CHECK(same(tfu_writes(), {{g.tfu(0x0c), 0x1000}, {g.tfu(0x14), 0x2000}, {g.tfu(0x10), 0x3000}, {g.tfu(0x18), 0x4000}, {g.tfu(0x1c), 0x5000},
                                {g.tfu(0x20), 0x6000}, {g.tfu(0x24), 0x11}, {g.tfu(0x08), 0x1231}}));
      // With COEF0.USECOEF the other three follow.
      t.coef[0] = 0x8000'0011;
      r.board.gpu.hw.hub.clear_log();
      CHECK(r.device.submit_tfu(t, &out) == SubmitError::None);
      CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
      CHECK(same(tfu_writes(), {{g.tfu(0x0c), 0x1000}, {g.tfu(0x14), 0x2000}, {g.tfu(0x10), 0x3000}, {g.tfu(0x18), 0x4000}, {g.tfu(0x1c), 0x5000},
                                {g.tfu(0x20), 0x6000}, {g.tfu(0x24), 0x8000'0011}, {g.tfu(0x28), 0x22}, {g.tfu(0x2c), 0x33}, {g.tfu(0x30), 0x44},
                                {g.tfu(0x08), 0x1231}}));
    } else {
      CHECK(same(tfu_writes(), {{g.tfu(0x0c), 0x1000}, {g.tfu(0x14), 0x2000}, {g.tfu(0x10), 0x3000}, {g.tfu(0x18), 0x4000}, {g.tfu(0x20), 0x5000},
                                {g.tfu(0x1c), 0x7000}, {g.tfu(0x24), 0x6000}, {g.tfu(0x28), 0x11}, {g.tfu(0x2c), 0x22}, {g.tfu(0x30), 0x33},
                                {g.tfu(0x34), 0x44}, {g.tfu(0x08), 0x1231}}));
    }
    CHECK(r.clean());
  }
}

void test_csd() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    const G& g = r.board.gpu;
    Vc6V3dCsdSubmit c;
    c.cfg[0] = 4u << 16;
    c.cfg[1] = 2u << 16;
    c.cfg[2] = 1u << 16;
    c.cfg[3] = 0x0000'1040;
    c.cfg[4] = 7;
    c.cfg[5] = 0x0010'0000;
    c.cfg[6] = 0x0020'0000;
    r.board.gpu.hw.core.clear_log();
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_csd(c, &out) == SubmitError::None);
    CHECK(out.count == 2 && out.jobs[1].queue == Queue::CacheClean);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    std::vector<RegisterModel::Write> wanted;
    for (uint32_t n = 1; n < 7; ++n) wanted.push_back({g.csd_cfg(n), c.cfg[n]});
    if (v >= 71) wanted.push_back({g.csd_cfg(7), 0});
    wanted.push_back({g.csd_cfg(0), c.cfg[0]});
    CHECK(same(writes_among(r.board.gpu.hw.core, {g.csd_cfg(0), g.csd_cfg(1), g.csd_cfg(2), g.csd_cfg(3), g.csd_cfg(4), g.csd_cfg(5), g.csd_cfg(6), g.csd_cfg(7)}),
               wanted));
    // A zero workgroup count never reaches the hardware (it would mean 65536), and the job completes.
    c.cfg[1] = 0;
    CHECK(r.device.submit_csd(c, &out) == SubmitError::None);
    CHECK(r.device.wait(out.jobs[0], 1'000'000) == FenceStatus::Done);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(r.board.gpu.started_count('c') == 1);
    CHECK(r.clean());
  }
  // 3.3 has no CSD.
  Rig r(33);
  CHECK(r.start() == Vc6V3dDevice::StartError::None);
  Vc6V3dSubmitted out;
  CHECK(r.device.submit_csd(Vc6V3dCsdSubmit{}, &out) == SubmitError::Unsupported);
}

void test_out_of_memory() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    Frame f = make_frame(r);
    const uint64_t live = r.board.arena.live_device_allocations();
    r.board.gpu.overflow_requests = 2;
    r.board.gpu.auto_complete = false;
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    r.device.poll();
    r.device.poll();
    CHECK(r.board.gpu.overflow_given() == 2);
    CHECK(r.board.arena.live_device_allocations() == live + 2);
    // 10.3: BPOA before BPOS, 256 KiB each.
    const std::vector<uint64_t> sizes = r.board.gpu.hw.core.writes_to(G::kBpos);
    CHECK(sizes.size() == 3 && sizes[0] == 0 && sizes[1] == uint64_t{kOverflowBlockBytes} && sizes[2] == uint64_t{kOverflowBlockBytes});
    const std::vector<uint64_t> addresses = r.board.gpu.hw.core.writes_to(G::kBpoa);
    CHECK(addresses.size() == 2 && addresses[0] != addresses[1]);
    CHECK(r.board.gpu.hw.core.wrote_in_order({{G::kBpoa, addresses[0]}, {G::kBpos, uint64_t{kOverflowBlockBytes}}, {G::kBpoa, addresses[1]}, {G::kBpos, uint64_t{kOverflowBlockBytes}}}));
    r.board.gpu.complete('b');
    r.device.poll();
    CHECK(r.device.finished(out.jobs[0]));
    // The blocks stay until the render job that reads them ended.
    CHECK(r.board.arena.live_device_allocations() == live + 2);
    r.board.gpu.complete('r');
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(r.board.arena.live_device_allocations() == live);
    // An OUTOMEM after the bin job ended: no memory given.
    r.board.gpu.late_out_of_memory();
    r.device.poll();
    const Vc6V3dStatistics st = r.device.statistics();
    CHECK(st.overflow_blocks == 2 && st.overflow_late == 1 && st.overflow_refused == 0);
    // Out of memory for the block: the request is refused (the binner waits), the hang check ends it.
    r.board.gpu.overflow_requests = 1;
    r.board.arena.fail_after(0, true);
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    r.device.poll();
    CHECK(r.device.statistics().overflow_refused == 1);
    r.board.arena.clear_failures();
    CHECK(r.device.wait(out.last, 2'000'000) == FenceStatus::Failed);
    CHECK(r.device.job_error(out.jobs[0]) == JobError::Hang);
    CHECK(r.device.job_error(out.last) == JobError::DependencyFailed);
    free_frame(r, f);
    CHECK(r.clean());
  }
}

void test_hang() {
  for (const uint32_t v : kVersions) {
    Rig r(v);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    Frame f = make_frame(r);
    G& g = r.board.gpu;
    // A compute job that makes progress (CURRENT_CFG4 counts down) and a render job that does not.
    Vc6V3dSubmitted csd_out, cl_out;
    if (v != 33) {
      g.hang_csd = true;
      g.csd_progress = true;
      Vc6V3dCsdSubmit c;
      c.cfg[0] = c.cfg[1] = c.cfg[2] = 1u << 16;
      c.cfg[4] = 1'000'000;
      c.client = 3;
      CHECK(r.device.submit_csd(c, &csd_out) == SubmitError::None);
    }
    g.hang_render = true;
    CHECK(r.device.submit_cl(f.submit(false), &cl_out) == SubmitError::None);
    const uint64_t before = r.board.time.now_us();
    const uint32_t sms_resets = g.hw.sms_resets.load();
    CHECK(r.device.wait(cl_out.last, 2'000'000) == FenceStatus::Failed);
    CHECK(r.board.time.now_us() - before >= kJobTimeoutUs);
    CHECK(r.device.job_error(cl_out.last) == JobError::Hang);
    CHECK(r.device.reset_count() == 1);
    CHECK(r.device.client_reset_count(7) == 1);
    CHECK(r.device.client_reset_count(3) == 0);
    CHECK(g.resets() == 1);   // the reset line (4.2, 7.1) or the bridge (3.3, 4.1)
    if (v == 71) CHECK(g.hw.sms_resets.load() == sms_resets + 1);   // 15.4 on 7.1: the SMS reset as well
    CHECK(!r.device.lost());
    if (v != 33) {
      // The compute job was put back and started again after the reset.
      CHECK(g.started_count('c') == 2);
      CHECK(r.device.statistics().queues[static_cast<uint32_t>(Queue::Csd)].resubmitted == 1);
      g.complete('c');
      CHECK(r.device.wait(csd_out.last, 1'000'000) == FenceStatus::Done);
    }
    // The GPU works after the reset.
    g.hang_render = false;
    CHECK(r.device.submit_cl(f.submit(), &cl_out) == SubmitError::None);
    CHECK(r.device.wait(cl_out.last, 1'000'000) == FenceStatus::Done);
    free_frame(r, f);
    CHECK(r.clean());
  }
  // A bin job that makes progress is not a hang.
  {
    Rig r(42);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    Frame f = make_frame(r);
    r.board.gpu.hang_bin = true;
    r.board.gpu.bin_progress = true;
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    CHECK(r.device.wait(out.jobs[0], 2'000'000) == FenceStatus::TimedOut);
    CHECK(r.device.reset_count() == 0);
    r.board.gpu.complete('b');
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    free_frame(r, f);
  }
  // The reset fails: the device is lost, every job fails, nothing more is accepted.
  {
    Rig r(42);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    Frame f = make_frame(r);
    r.board.gpu.hang_render = true;
    Vc6V3dSubmitted a, b;
    CHECK(r.device.submit_cl(f.submit(false), &a) == SubmitError::None);
    CHECK(r.device.submit_cl(f.submit(false), &b) == SubmitError::None);
    r.board.resources.fail("reset_release", "", Status::Failed);
    CHECK(r.device.wait(a.last, 2'000'000) == FenceStatus::Failed);
    CHECK(r.device.lost());
    CHECK(r.device.wait(b.last, 0) == FenceStatus::Failed);
    CHECK(r.device.job_error(b.last) == JobError::DeviceLost);
    CHECK(r.device.submit_cl(f.submit(false), &b) == SubmitError::Lost);
    free_frame(r, f);
    r.device.stop();
    CHECK(r.board.arena.live_device_allocations() == 0);
  }
}

void test_suspend_resume() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    Frame f = make_frame(r);
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    r.board.time.advance(kAutosuspendUs - 1000);
    r.device.poll();
    CHECK(r.device.powered());
    r.board.time.advance(2000);
    r.device.poll();
    CHECK(!r.device.powered());
    CHECK(!r.board.gpu.powered());
    CHECK(!r.board.resources.powered(r.board.device));
    // Buffers change while off: no register access (the resume reloads the table).
    Vc6V3dBuffer extra = r.buffer(4096);
    r.device.destroy_buffer(extra);
    extra = r.buffer(4096);
    // The next job powers it up again, with the MMU programmed (the model checks).
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    CHECK(r.device.powered());
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(r.board.gpu.translate(extra.gpu_address, true));
    Vc6V3dStatistics st = r.device.statistics();
    CHECK(st.power_downs == 1 && st.power_ups == 2);
    if (v == 71) {
      // 15.3 step 6: the SMS does not power off; the GPU stays on and keeps working.
      r.board.gpu.hw.sms_stuck = true;
      r.board.time.advance(kAutosuspendUs + 1000);
      r.device.poll();
      CHECK(r.device.powered());
      CHECK(r.device.statistics().suspend_refusals == 1);
      CHECK(r.board.gpu.hw.hub.writes_to(r.board.gpu.hw.gmp_cfg()).size() >= 2);   // STOP_REQ, then cleared
      r.board.gpu.hw.sms_stuck = false;
      CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
      CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    }
    // System sleep.
    CHECK(r.device.suspend());
    CHECK(!r.device.powered());
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::Stopped);
    r.device.resume();
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    r.device.destroy_buffer(extra);
    free_frame(r, f);
    CHECK(r.clean());
  }
}

void test_interrupt_paths() {
  // No line could be attached: the device polls INT_STS from wait().
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    r.board.lines.refuse_attach = true;
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    CHECK(!r.device.interrupt_driven());
    Frame f = make_frame(r);
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    Vc6V3dTfuSubmit t;
    CHECK(r.device.submit_tfu(t, &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    free_frame(r, f);
    CHECK(r.clean());
  }
  // BCM2711's shared line: a hub TFUC arrives on the one line, and an interrupt that is not the V3D's is passed on.
  {
    Rig r(42);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_tfu(Vc6V3dTfuSubmit{}, &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(!r.board.lines.raise(74));   // nothing pending: not ours
    CHECK(r.board.lines.unhandled(74) == 1);
  }
  // An MMU fault (14.3): the client, the address and the kind are kept; nothing is reset.
  {
    Rig r(42);
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    r.board.gpu.fault(1u << 27, 0x0005, 0x0012'3000, 1u << 4);
    r.device.poll();
    const Vc6V3dStatistics st = r.device.statistics();
    CHECK(st.mmu_faults == 1);
    CHECK(st.last_fault.page_invalid && !st.last_fault.write_violation);
    CHECK(st.last_fault.axi_id == 5);
    CHECK(st.last_fault.address == 0x0012'3000);
    CHECK(r.device.reset_count() == 0);
    CHECK((r.board.gpu.hw.mmu_ctl() & (1u << 27)) == 0);   // the latched status written back
  }
}

void test_perfmon() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    uint32_t id = 0, other = 0;
    const uint8_t sources[3] = {1, 2, 3};
    CHECK(r.device.perfmon_create(sources, 3, &id) == PerfmonError::Invalid);   // not started
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    CHECK(r.device.perfmon_create(sources, 0, &id) == PerfmonError::Invalid);
    CHECK(r.device.perfmon_create(sources, kMaxPerfmonCounters + 1, &id) == PerfmonError::Invalid);
    const uint8_t high[1] = {90};   // 4.2 has 87 sources, 7.1 93
    CHECK(r.device.perfmon_create(high, 1, &other) == (v == 71 ? PerfmonError::None : PerfmonError::Invalid));
    if (v == 71) CHECK(r.device.perfmon_destroy(other) == PerfmonError::None);
    CHECK(r.device.perfmon_create(sources, 3, &id) == PerfmonError::None);
    CHECK(id != 0);
    const char* category = nullptr;
    const char* name = nullptr;
    const uint32_t sources_count = v == 71 ? 93 : 87;
    CHECK(r.device.perfmon_counter(sources_count - 1, &category, &name) == PerfmonError::None);
    CHECK(category && name && name[0] != 0);
    CHECK(r.device.perfmon_counter(sources_count, &category, &name) == PerfmonError::Invalid);
    Frame f = make_frame(r);
    r.board.gpu.job_counts[0] = 10;
    r.board.gpu.job_counts[1] = 20;
    r.board.gpu.job_counts[2] = 30;
    r.board.gpu.hw.core.clear_log();
    Vc6V3dClSubmit s = f.submit();
    s.perfmon = id;
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_cl(s, &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    // 5.10: the sources in byte n of PCTR_SRC_0, then EN, CLR and OVERFLOW for the three counters.
    CHECK(r.board.gpu.hw.core.wrote_in_order({{G::kPctrSrc, 0x030201u}, {G::kPctrEn, 7}, {G::kPctrClr, 7}, {G::kOverflow, 7}, {G::kCt0qea, s.bcl_end}}));
    uint64_t values[3] = {};
    uint64_t small[2] = {};
    CHECK(r.device.perfmon_values(id, small, 2) == PerfmonError::Invalid);
    CHECK(r.device.perfmon_values(id + 100, values, 3) == PerfmonError::Invalid);
    CHECK(r.device.perfmon_values(id, values, 3) == PerfmonError::None);
    CHECK(values[0] == 20 && values[1] == 40 && values[2] == 60);   // the bin job and the render job
    // A job without a monitor counts nothing.
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(r.device.perfmon_values(id, values, 3) == PerfmonError::None);
    CHECK(values[0] == 20);
    // 17.4: the global monitor.
    CHECK(r.device.perfmon_create(sources, 1, &other) == PerfmonError::None);
    CHECK(r.device.perfmon_set_global(2, id) == PerfmonError::Invalid);
    CHECK(r.device.perfmon_set_global(1, 0) == PerfmonError::Invalid);   // none set
    CHECK(r.device.perfmon_set_global(0, 12345) == PerfmonError::Invalid);
    CHECK(r.device.perfmon_set_global(0, other) == PerfmonError::None);
    CHECK(r.device.global_perfmon() == other);
    CHECK(r.device.perfmon_set_global(0, id) == PerfmonError::Busy);
    CHECK(r.device.submit_cl(s, &out) == SubmitError::PerfmonGlobal);
    uint64_t clock = 0;
    CHECK(!r.device.measure_clock(&clock));   // the counters are taken
    CHECK(r.device.submit_cl(f.submit(), &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    uint64_t global[1] = {};
    CHECK(r.device.perfmon_values(other, global, 1) == PerfmonError::None);
    CHECK(global[0] >= 20);
    CHECK(r.device.perfmon_set_global(1, 0) == PerfmonError::None);
    CHECK(r.device.global_perfmon() == 0);
    // Destroyed: gone for submissions too.
    CHECK(r.device.perfmon_destroy(other) == PerfmonError::None);
    CHECK(r.device.perfmon_destroy(other) == PerfmonError::Invalid);
    CHECK(r.device.perfmon_destroy(id) == PerfmonError::None);
    CHECK(r.device.submit_cl(s, &out) == SubmitError::NoSuchPerfmon);
    // The table fills up.
    uint32_t made = 0, last = 0;
    PerfmonError e = PerfmonError::None;
    while (e == PerfmonError::None && made <= kMaxPerfmons) {
      e = r.device.perfmon_create(sources, 1, &last);
      made += e == PerfmonError::None;
    }
    CHECK(e == PerfmonError::Full && made == kMaxPerfmons);
    free_frame(r, f);
    CHECK(r.clean());
  }
}

void test_measure_clock() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    r.board.gpu.clock_hz = 500'000'000;
    CHECK(r.start() == Vc6V3dDevice::StartError::None);
    uint64_t hertz = 0;
    CHECK(r.device.measure_clock(&hertz));
    CHECK(hertz == 500'000'000);
    // 15.5: the cycle source (32 on 4.x, 0 on 7.1) on counter 0, CLR, EN.
    CHECK(r.board.gpu.hw.core.wrote_in_order({{G::kPctrSrc, v >= 71 ? 0u : 32u}, {G::kPctrClr, 1}, {G::kPctrEn, 1}, {G::kPctrEn, 0}}));
    // Powered down meanwhile: measuring powers it up.
    r.board.time.advance(kAutosuspendUs * 2);
    r.device.poll();
    CHECK(!r.device.powered());
    CHECK(r.device.measure_clock(&hertz));
    CHECK(hertz == 500'000'000);
    CHECK(r.clean());
  }
}

}  // namespace

int main() {
  test_start_stop();
  test_start_failures();
  test_allocation_failures();
  test_buffers();
  test_bin_render();
  test_submit_errors();
  test_tfu();
  test_csd();
  test_out_of_memory();
  test_hang();
  test_suspend_resume();
  test_interrupt_paths();
  test_perfmon();
  test_measure_clock();
  if (g_failed) {
    printf("Vc6V3dDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dDeviceTest: all passed\n");
  return 0;
}
