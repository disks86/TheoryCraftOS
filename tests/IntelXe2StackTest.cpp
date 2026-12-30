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

// IntelXe2Stack: the device of 7.1 with the real GuC submission backend (10) and the migration VMs (9.8) on a Lunar Lake with both GTs.
// BAR 0 joins tests/FakeIntelXe2Device.hpp and one GuC model per GT (tests/FakeIntelUcGuc.hpp with its CT model); each GuC's CT model
// hands the submission actions to an engine model (tests/FakeIntelXe2Engine.hpp: registration, scheduling, the rings run in GGTT
// memory), so the golden images of 7.2 step 19 are recorded by the backend itself during probe().
//
// Checks: the backend is built during probe() and told each GT's engines; golden images of every class of both GTs; the primary GT's
// migration VM and queue (the media GT has no copy engine, so neither); a user job runs and completes; request_gt_reset runs the GT's
// full reset on its worker (15.4, K4) and the queue keeps working after it; suspend and resume; state_lost() after the GGTT entries
// were lost, and the refused resume; the kernel's xe backend (made at start, the local-memory client, batch slots in the migration VM)
// with a render queue over it whose batches run before and after a power loss; stop gives everything back; a GuC load that fails undoes the backend and the VMs, and a second
// start works.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelMemSync.hpp"
#include "FakeIntelMemUser.hpp"
#include "FakeIntelMemXe.hpp"
#include "FakeIntelUcImages.hpp"
#include "FakeIntelXe2Device.hpp"
#include "FakeIntelXe2Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Stack.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2OaRunner.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeFacts.hpp"

namespace hardware {
void delay_us(uint64_t) {}   // DesignWareI2c's short polls (the stack's I2C master); no I2C controller is modelled here
}  // namespace hardware

using namespace hardware::intel_xe2;
using namespace hardware::intel_uc;
using namespace drivertest;
using hardware::driver::FenceStatus;
using hardware::driver::MemoryFirmwareSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint32_t kMedia = 0x380000;
constexpr uint32_t kGmdId = 0xD8C, kFuse2 = 0x9120, kXehpFuse4 = 0x9114, kGtVeboxVdboxDisable = 0x9140, kFlatCcsLower = 0x8800;
constexpr uint32_t kGgttBase = 8u << 20;
constexpr uint64_t kRoot = 0x0000'0012'3456'7003ull;

struct Bar0 final : hardware::driver::IRegisterSpace {
  FakeIntelXe2Device& dev;
  FakeIntelUcGuc& primary;
  FakeIntelUcGuc& media;
  std::set<uint64_t> device_registers;
  Bar0(FakeIntelXe2Device& d, FakeIntelUcGuc& p, FakeIntelUcGuc& m) : dev(d), primary(p), media(m) {
    device_registers = {0xFD0, 0xFD4, kMedia + 0xFD0, kMedia + 0xFD4, 0xA188, 0xDFC, 0xA278, 0xD84, kMedia + 0xA188, kMedia + 0xDFC,
                        kMedia + 0xA618, kMedia + 0xDF8, 0x138124, 0x138128, 0x13812C, 0x10100C, 0x101010, 0x101018};
    for (uint32_t n = 0; n < 8; ++n) device_registers.insert({kMedia + 0xA540 + 4 * n, kMedia + 0xD50 + 4 * n});
    for (uint32_t n = 0; n < 4; ++n) device_registers.insert({kMedia + 0xA560 + 4 * n, kMedia + 0xD70 + 4 * n});
  }
  int route(uint64_t offset, uint64_t* local) const {
    *local = offset;
    if (offset >= 0x400000 || device_registers.count(offset) != 0) return 0;
    if (offset >= kMedia && offset < kMedia + 0x40000) {
      *local = offset - kMedia;
      return 2;
    }
    if (offset >= 0x190300 && offset < 0x190340) return 2;
    return 1;
  }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    uint64_t local = 0;
    switch (route(offset, &local)) {
      case 0: return dev.regs.read(local, bytes);
      case 1: return primary.gt.read(local, bytes);
      default: return media.gt.read(local, bytes);
    }
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    uint64_t local = 0;
    const int r = route(offset, &local);
    if (r == 0) return dev.regs.write(local, bytes, value);
    if (local == kGmdId) return;
    if (local == 0x941C && (value & 1)) value |= 1u << 3;   // GRDOM_FULL resets the GT's GuC too
    (r == 1 ? primary : media).gt.write(local, bytes, value);
  }
  uint64_t length() const override { return FakeIntelXe2Device::kBar0Bytes; }
};

struct Files {
  std::vector<std::string> names;
  std::vector<std::vector<uint8_t>> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const char* name, std::vector<uint8_t> bytes) {
    for (const std::string& n : names)
      if (n == name) return;
    names.emplace_back(name);
    data.push_back(std::move(bytes));
    images.clear();
    for (size_t i = 0; i < data.size(); ++i) images.push_back({StringView(names[i].c_str()), ConstByteView(data[i].data(), data[i].size())});
  }
};

// One GuC: the shim and CT models; the submission actions go to the engine model, the rest is answered as IntelXe2DeviceTest does.
struct GucSide {
  FakeIntelUcGuc guc;
  FakeIntelUcCtGuc model;
  FakeIntelUcGgtt& ggtt;
  FakeIntelXe2Engine engine;
  std::vector<uint32_t> hwconfig = {70, 1, 8, 1, 1, 2};
  GucSide(FakeDriverTime& time, FakeIntelUcGgtt& memory, bool media) : guc(time, false, media), model(guc, memory), ggtt(memory), engine(memory) {
    guc.memory = [this](uint64_t address, uint64_t bytes) -> const uint8_t* { return ggtt.at(address, bytes); };
    guc.gt.poke(FakeIntelUcGuc::kPmintrmsk, 0x201);
    model.on_message = [this](const Message& m) {
      const uint32_t action = m.hxg[0] & 0xFFFF, type = m.hxg[0] >> 28 & 7;
      std::vector<Message> out = engine.handle(m);
      if (action == 0x3003 && (m.hxg[1] >> 8) == 0) {
        if (uint8_t* p = ggtt.at(m.hxg[2] + 4, 4)) __atomic_store_n(reinterpret_cast<uint32_t*>(p), 3u, __ATOMIC_RELEASE);
      }
      if (action == 0x7000 && m.hxg.size() > 1 && m.hxg[1] != 0x100000) out.push_back(FakeIntelUcCtGuc::event(0x7001, {m.hxg[1]}));
      if (action == 0x7002) out.push_back(FakeIntelUcCtGuc::event(0x7001, {m.hxg[1]}));
      if (type == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
      return out;
    };
    model.other_mmio = [this](const Dwords& r) -> Dwords {
      const uint32_t action = r[0] & 0xFFFF;
      if (action == 0x5507) return Dwords{FakeIntelUcCtGuc::kSuccess};
      if (action == 0x4100) {
        const uint32_t size = static_cast<uint32_t>(hwconfig.size() * 4);
        if (r[1] == 0 && r[2] == 0 && r[3] == 0) return {FakeIntelUcCtGuc::kSuccess | size};
        uint8_t* memory = ggtt.at(r[1] | uint64_t{r[2]} << 32, r[3]);
        if (!memory) return {FakeIntelUcCtGuc::kFailure | 1};
        std::memcpy(memory, hwconfig.data(), r[3] < size ? r[3] : size);
        return {FakeIntelUcCtGuc::kSuccess | r[3]};
      }
      return {FakeIntelUcCtGuc::kFailure | 0x30};
    };
  }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelXe2Device dev;
  FakeIntelUcGgtt uc_ggtt;
  GucSide primary{time, uc_ggtt, false};
  GucSide media{time, uc_ggtt, true};
  Bar0 bar{dev, primary.guc, media.guc};
  DmaArena arena;
  Files files;
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>()};
  Xe2StackOptions options;
  Optional<IntelXe2Stack> stack;

  Rig() {
    dev.add_xe2_wells();
    dev.add_steering(0);
    dev.add_steering(kMedia);
    dev.add_ggtt(16u << 20 >> 12);
    dev.add_flr(FakeIntelXe2Device::FlrBehaviour{});
    primary.guc.gt.poke(kGmdId, FakeIntelXe2Device::gmd(20, 4, 0));
    media.guc.gt.poke(kGmdId, FakeIntelXe2Device::gmd(20, 0, 0));
    primary.guc.gt.poke(kXehpFuse4, 1u << 16);
    primary.guc.gt.poke(0x913C, 0xFFu);   // eight Xe-cores (GT_GEOMETRY_DSS_ENABLE), for EU stall sampling (13.3)
    media.guc.gt.poke(kGtVeboxVdboxDisable, 3u | 1u << 16);
    primary.guc.gt.poke(kFuse2, 1u << 2);
    primary.guc.gt.poke(kFlatCcsLower, 1);
    primary.guc.gt.poke(0x138000, 135u | 18u << 16);
    primary.guc.gt.poke(0x13800C, 60);
    primary.guc.gt.poke(0x138020, 75u | 12u << 16);
    primary.guc.gt.poke(0x13802C, 30);
    options.device.ggtt_bytes = 16u << 20;
    options.device.gsc_firmware = false;
    options.device.guc.log.crash_bytes = 16 * 1024;
    options.device.guc.log.event_bytes = 64 * 1024;
    options.device.guc.log.capture_bytes = 1024 * 1024;
    options.worker = false;
  }
  void add_files(const Xe2Identity& identity) {
    for (Gt gt : {Gt::Primary, Gt::Media}) {
      Xe2UcOptions o;
      o.compute_engines = gt == Gt::Primary ? 1 : 0;
      const UcPlatform p = uc_platform(identity, gt, o);
      UcFirmware guc(arena, UcFirmwareKind::Guc);
      guc.select(p, false);
      CssSpec spec;
      spec.release = (70u << 16) | (53u << 8);
      if (guc.name()) files.add(guc.name(), make_css(spec));
      UcFirmware huc(arena, UcFirmwareKind::Huc);
      huc.select(p, false);
      if (huc.name()) files.add(huc.name(), huc.candidates().huc_css_inside_cpd ? make_huc_cpd() : make_css());
    }
  }
  IntelXe2Stack& make() {
    source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(files.images.data(), files.images.size()));
    Xe2StackParts parts;
    parts.bar0 = &bar;
    parts.time = &time;
    parts.allocator = &arena;
    parts.firmware = &source;
    parts.uc_ggtt = &uc_ggtt;
    return stack.emplace(parts, options);
  }
  bool clean() {
    bool ok = true;
    for (GucSide* side : {&primary, &media}) {
      for (const std::string& v : side->model.violations()) printf("  model: %s\n", v.c_str()), ok = false;
      for (const std::string& v : side->guc.violations()) printf("  guc: %s\n", v.c_str()), ok = false;
      std::lock_guard<std::mutex> g(side->engine.mutex);
      for (const std::string& v : side->engine.errors) printf("  engine: %s\n", v.c_str()), ok = false;
    }
    for (const std::string& v : uc_ggtt.violations()) printf("  ggtt: %s\n", v.c_str()), ok = false;
    for (const std::string& v : dev.regs.violations()) printf("  bar: %s\n", v.c_str()), ok = false;
    return ok;
  }
};

struct CountingMemoryClient final : IXe2LocalMemoryClient {
  int evictions = 0, restores = 0, queries = 0;
  int32_t evict_local_memory() override { return ++evictions, 0; }
  int32_t restore_local_memory() override { return ++restores, 0; }
  uint64_t local_memory_in_use() override { return ++queries, 0; }
};

Xe2PciInfo lunar_lake_pci() {
  Xe2PciInfo pci;
  pci.vendor = 0x8086;
  pci.device = 0x64A0;
  pci.revision = 4;
  pci.class_code = 3;
  pci.subclass = 0;
  return pci;
}

Xe2Identity lunar_lake() {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, 0x64A0, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 4, FakeIntelXe2Device::gmd(20, 4, 0), FakeIntelXe2Device::gmd(20, 0, 0), &id) == IdentifyStatus::Ok);
  return id;
}

// A GuC that was reset or reloaded has forgotten every context (GuCHuC.md 10.2): the model forgets them too.
void guc_reloaded(GucSide& side) {
  std::lock_guard<std::mutex> g(side.engine.mutex);
  side.engine.contexts.clear();
}

uint32_t registrations(GucSide& side) {
  std::lock_guard<std::mutex> g(side.engine.mutex);
  uint32_t n = 0;
  for (const Dwords& m : side.engine.messages) n += (m[0] & 0xFFFF) == 0x4502;
  return n;
}

bool ran_batch(GucSide& side, uint64_t batch) {
  std::lock_guard<std::mutex> g(side.engine.mutex);
  for (uint64_t b : side.engine.ppgtt_batches)
    if (b == batch) return true;
  return false;
}

Xe2QueueDesc render_queue() {
  Xe2QueueDesc d;
  d.engine_class = EngineClass::Render;
  d.has_vm = true;
  d.root_table_entry = kRoot;
  return d;
}

FenceStatus run_job(IntelXe2Stack& stack, uint64_t queue, uint64_t batch) {
  Xe2SubmitJob job;
  job.batch_address = batch;
  uint64_t fence = 0;
  if (stack.submission()->submit(queue, job, &fence) != Xe2SubmitStatus::Ok) return FenceStatus::Failed;
  return stack.submission()->wait(queue, fence, 1'000'000);
}

bool saw_lri(GucSide& side, uint32_t reg, uint32_t value) {
  std::lock_guard<std::mutex> g(side.engine.mutex);
  for (const auto& w : side.engine.lri)
    if (w.first == reg && w.second == value) return true;
  return false;
}

// 13.2.3 step 7 on the GPU: IntelXe2OaRunner's kernel queues on the engines the batches name, the batch in the GGTT carried out by
// the engine models, the refusals, and an OAG stream of IntelXe2Oa opened and closed on the stack's registers with its configuration
// batch run through the runner on rcs0.
void check_oa_runner(Rig& rig, IntelXe2Stack& stack) {
  IntelXe2Submission* sub = stack.submission();
  IntelXe2Gt* primary = stack.device().gt(Gt::Primary);
  IntelXe2Gt* media = stack.device().gt(Gt::Media);
  if (!sub || !primary || !media) return;
  Xe2OaRunnerParts parts;
  parts.submission = sub;
  parts.ggtt = stack.device().uc_ggtt();
  parts.engines = primary->engine_mask() | media->engine_mask();
  IntelXe2OaRunner runner(parts);
  uint32_t logical = 9;
  CHECK(runner.logical_instance(EngineId::Vcs1, &logical) && logical == 1);
  CHECK(runner.logical_instance(EngineId::Bcs8, &logical) && logical == 1);
  CHECK(!runner.logical_instance(EngineId::Ccs1, &logical) && !runner.logical_instance(EngineId::Gsccs0, &logical));
  // One LRI and the batch end, on rcs0 and on vcs1.
  const uint32_t batch[] = {0x11000001u, 0xE458u, 0x60000u, 0x05000000u};
  CHECK(runner.run_batch(EngineId::Rcs0, 0, ArrayView<const uint32_t>(batch, 4)));
  CHECK(saw_lri(rig.primary, 0xE458, 0x60000));
  const uint32_t media_batch[] = {0x11000001u, 0x393200u, 0x11u, 0x05000000u};
  CHECK(runner.run_batch(EngineId::Vcs1, 0, ArrayView<const uint32_t>(media_batch, 4)));
  CHECK(saw_lri(rig.media, 0x393200, 0x11));
  CHECK(runner.run_batch(EngineId::Rcs0, 0, ArrayView<const uint32_t>(batch, 4)));   // the same queue again
  // A batch longer than one page grows the block: ten LRIs of 100 registers (MI_LOAD_REGISTER_IMM's length field is 8 bits).
  std::vector<uint32_t> long_batch;
  for (uint32_t l = 0; l < 10; ++l) {
    long_batch.push_back(0x11000000u | (2 * 100 - 1));
    for (uint32_t i = 0; i < 100; ++i) {
      long_batch.push_back(0x13000u + 4 * (i % 64));
      long_batch.push_back(l * 100 + i);
    }
  }
  long_batch.push_back(0x05000000u);
  CHECK(long_batch.size() * 4 > 4096);
  CHECK(runner.run_batch(EngineId::Rcs0, 0, ArrayView<const uint32_t>(long_batch.data(), long_batch.size())));
  CHECK(saw_lri(rig.primary, 0x13000u + 4 * (99 % 64), 999));
  Xe2OaRunnerCounters c = runner.counters();
  CHECK(c.batches == 4 && c.queues_made == 2 && c.failures == 0);
  // Four threads share the runner: one batch at a time, each on its own engine's queue, every one carried out.
  {
    std::atomic<int> failed{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&runner, &failed, t] {
        for (uint32_t i = 0; i < 5; ++i) {
          const bool render = (t & 1) == 0;
          const uint32_t b[] = {0x11000001u, render ? 0xE458u : 0x393200u, 0x1000u * uint32_t(t) + i, 0x05000000u};
          if (!runner.run_batch(render ? EngineId::Rcs0 : EngineId::Vcs1, 0, ArrayView<const uint32_t>(b, 4))) ++failed;
        }
      });
    }
    for (std::thread& th : threads) th.join();
    CHECK(failed == 0 && runner.counters().batches == 4 + 20 && runner.counters().queues_made == 2);
    CHECK(saw_lri(rig.primary, 0xE458, 0x2004) && saw_lri(rig.media, 0x393200, 0x3004));
  }
  // Refusals: a user queue, an empty batch, an engine that is not fused, the GSC engine.
  CHECK(!runner.run_batch(EngineId::Rcs0, 5, ArrayView<const uint32_t>(batch, 4)));
  CHECK(!runner.run_batch(EngineId::Rcs0, 0, ArrayView<const uint32_t>()));
  CHECK(!runner.run_batch(EngineId::Ccs2, 0, ArrayView<const uint32_t>(batch, 4)));
  CHECK(!runner.run_batch(EngineId::Gsccs0, 0, ArrayView<const uint32_t>(batch, 4)));
  c = runner.counters();
  CHECK(c.refused_user_queue == 1 && c.failures == 3 && c.batches == 24);
  // After release() (the kernel queues killed, the blocks given back) the next batch makes a new queue and block.
  {
    runner.release();
    CHECK(runner.run_batch(EngineId::Rcs0, 0, ArrayView<const uint32_t>(batch, 4)));
    CHECK(runner.counters().queues_made == 3);
  }

  // IntelXe2Oa on the stack: an OAG stream with a small configuration; its batch runs on rcs0's kernel queue.
  IntelXe2Mmio* mmio = stack.device().mmio();
  IntelXe2Forcewake* fw = stack.device().forcewake();
  if (!mmio || !fw) return;
  IntelXe2Oa oa(*mmio, *fw, rig.time, rig.arena, runner, stack.device().identity(), parts.engines, primary->clock().reference_hz);
  std::vector<uint8_t> buffer(128 * 1024, 0);
  const uint32_t config[] = {0x13000, 0x1801, 0x13004, 0, 0xE458, 0x70000};
  Xe2OaStreamParams p;
  p.unit = 0;
  p.format = OaFormat::Pec64u64;
  p.ggtt_address = 0x00400000;
  p.buffer = ByteView(buffer.data(), buffer.size());
  p.buffer_bytes = buffer.size();
  p.config = ArrayView<const uint32_t>(config);
  const uint64_t before = runner.counters().batches;
  const OaStatus opened = oa.open(p);
  if (opened != OaStatus::Ok) printf("  oa open: %s\n", oa_status_name(opened));
  CHECK(opened == OaStatus::Ok && oa.is_open(0) && runner.counters().batches == before + 1);
  CHECK(saw_lri(rig.primary, 0xE458, 0x70000) && saw_lri(rig.primary, 0x13000, 0x1801));
  CHECK(oa.close(0) == OaStatus::Ok && !oa.is_open(0));
  // A stream bound to a user queue needs its per-context batch on that queue: refused (BatchFailed), and nothing stays open.
  p.unit = 0;
  p.queue = 77;
  p.queue_engine = EngineId::Rcs0;
  CHECK(oa.open(p) == OaStatus::BatchFailed && !oa.is_open(0));
  runner.release();
}

// 17: the xe user interface's facts from the running stack, and IntelMem's real ioctls over the stack's backend with them: the
// engines and GTs the device query reports, then a buffer, a VM and an exec queue on the second video decode engine of the media GT
// (instance 1 of class 2 on GT 1, which IntelXe2Submission must place on vcs1), whose batch runs on the media GT.
void check_xe_interface(Rig& rig, IntelXe2Stack& stack, IntelXe2XeBackend& xe) {
  namespace im = hardware::intel_mem;
  namespace ux = hardware::intel_mem::uapi_xe;
  Xe2XeFactsInputs in;
  CHECK(!stack.xe_facts_inputs(8ull << 30, true, nullptr));
  CHECK(stack.xe_facts_inputs(8ull << 30, true, &in));
  CHECK(in.primary.topology == &stack.device().gt(Gt::Primary)->topology() && in.media.topology != nullptr && in.local == nullptr);
  CHECK(in.guc_submission && in.guc_major == 1);
  im::XeDeviceFacts facts;
  CHECK(make_xe_facts(in, &facts) == Xe2XeFactsStatus::Ok);
  // rcs0, bcs0, bcs8 and ccs0 on GT 0; vcs0, vcs1 and vecs0 on GT 1 (the rig's fuses); no gsccs0 (no GSC firmware).
  CHECK(facts.engine_count == 7 && facts.gt_count == 2);
  CHECK(facts.class_instances(2, 1) == 2 && facts.class_instances(4, 0) == 1 && facts.class_instances(1, 0) == 2);
  CHECK(facts.gts[0].ip_ver_major == 20 && facts.gts[0].ip_ver_minor == 4 && facts.gts[1].type == ux::kDrmXeQueryGtTypeMedia);
  CHECK(facts.eu_stall.supported && facts.oa_unit_count == 3);
  const im::XeDeviceConfig config = make_xe_config(stack.device().identity(), stack.device().flat_ccs(), true);
  CHECK(!config.page_faults && !config.multi_queue && config.has_uc);

  FakeIntelMemXeWaiter waiter;
  FakeIntelMemSyncFiles files(rig.arena);
  im::IntelMemSyncObjects sync(waiter, files, rig.arena);
  im::IntelMemSyncObjFile syncfile(sync, rig.arena);
  FakeIntelMemUser user;
  im::IntelMemXeDevice device(facts, config, xe, sync, rig.arena);
  xe.set_events(&device.user_fence_events());
  {
    im::IntelMemXeFile file(device, syncfile, rig.arena);
    // DEVICE_QUERY over the facts: the size of the engine list.
    im::XeQueryRuntime rt;
    ux::XeDeviceQuery q{};
    q.query = ux::kDrmXeDeviceQueryEngines;
    CHECK(im::xe_device_query(facts, rt, im::IntelMemCaller{}, &q, user) == 0 && q.size == 8 + 7 * sizeof(ux::XeEngine));
    user.map(0x100000, 0x10000);
    ux::XeGemCreate gc{};
    gc.size = 0x10000;
    gc.placement = 1;
    gc.cpu_caching = ux::kDrmXeGemCpuCachingWb;
    CHECK(file.gem_create(&gc, user) == 0 && gc.handle != 0);
    ux::XeVmCreate vc{};
    vc.flags = ux::kDrmXeVmCreateFlagScratchPage;
    CHECK(file.vm_create(&vc) == 0);
    // A fault-mode VM is refused: the part has no page-fault handling yet (F9).
    ux::XeVmCreate fault{};
    fault.flags = ux::kDrmXeVmCreateFlagLrMode | ux::kDrmXeVmCreateFlagFaultMode;
    CHECK(file.vm_create(&fault) == -im::err::kInval);
    ux::XeVmBind vb{};
    vb.vm_id = vc.vm_id;
    vb.num_binds = 1;
    vb.bind.obj = gc.handle;
    vb.bind.addr = 0x2000000;
    vb.bind.range = 0x10000;
    vb.bind.op = ux::kDrmXeVmBindOpMap;
    vb.bind.pat_index = static_cast<uint16_t>(pat_indices(2004).write_back);
    CHECK(file.vm_bind(vb, user) == 0);
    ux::XeEngineClassInstance eci{2, 1, 1, 0};
    CHECK(user.poke(0x108000, &eci, sizeof(eci)));
    ux::XeExecQueueCreate qc{};
    qc.width = 1;
    qc.num_placements = 1;
    qc.vm_id = vc.vm_id;
    qc.instances = 0x108000;
    CHECK(file.exec_queue_create(&qc, im::IntelMemCaller{}, user) == 0);
    // An instance the facts do not report (a third video decode engine) is refused.
    ux::XeEngineClassInstance missing{2, 2, 1, 0};
    CHECK(user.poke(0x108000, &missing, sizeof(missing)));
    ux::XeExecQueueCreate bad = qc;
    bad.exec_queue_id = 0;
    CHECK(file.exec_queue_create(&bad, im::IntelMemCaller{}, user) == -im::err::kInval);
    ux::XeExec ex{};
    ex.exec_queue_id = qc.exec_queue_id;
    ex.address = 0x2000000;
    ex.num_batch_buffer = 1;
    CHECK(file.exec(ex, user) == 0);
    for (int i = 0; i < 2000 && !ran_batch(rig.media, 0x2000000); ++i) {
      stack.poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(ran_batch(rig.media, 0x2000000) && !ran_batch(rig.primary, 0x2000000));
    for (int i = 0; i < 20; ++i) stack.poll();
  }
  for (int i = 0; i < 200 && xe.live_vms() != 1; ++i) {
    stack.poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  xe.set_events(nullptr);
}

void test_bring_up() {
  Rig rig;
  rig.add_files(lunar_lake());
  IntelXe2Stack& stack = rig.make();
  CHECK(stack.submission() == nullptr && stack.migrate(Gt::Primary) == nullptr);
  const bool started = stack.start(lunar_lake_pci());
  if (!started) printf("  start: %s gt %d\n", device_step_name(stack.device().failed_step()), int(stack.device().gt_failed()));
  CHECK(started && stack.running());
  // The SoC-level services exist from start() on; a Lunar Lake has none of their parts (no remapper, MERT, flash or I2C, 1.4).
  IntelXe2Services* services = stack.services();
  CHECK(services != nullptr && services->started());
  if (services) CHECK(!services->remapper() && !services->mert() && !services->nvm() && !services->i2c() && !services->pmt());
  // 13.3: EU stall sampling of the primary GT's Xe-cores; the sample buffer is the opener's.
  IntelXe2EuStall* eu = stack.eu_stall();
  CHECK(eu != nullptr && eu->supported() && !eu->is_open());
  std::vector<uint8_t> eu_buffer;
  Xe2EuStallConfig eu_config;
  if (eu) {
    eu_buffer.assign(size_t(eu_stall_buffer_bytes(stack.device().gt(Gt::Primary)->topology())), 0);
    eu_config.ggtt_address = 0x2000'0000;
    eu_config.buffer = ConstByteView(eu_buffer.data(), eu_buffer.size());
    eu_config.rate_multiplier = 2;
  }
  // An integrated part has no local memory to manage (7.1 step 16).
  CHECK(stack.vram() == nullptr && stack.vram_status() == VramStatus::NotReady);
  IntelXe2Submission* sub = stack.submission();
  CHECK(sub != nullptr);
  if (!sub) return;
  // Golden images of every class of both GTs (7.2 step 19), recorded by the backend through the engine models.
  CHECK(!sub->golden_image(Gt::Primary, EngineClass::Render).empty());
  CHECK(!sub->golden_image(Gt::Primary, EngineClass::Copy).empty());
  CHECK(!sub->golden_image(Gt::Primary, EngineClass::Compute).empty());
  CHECK(!sub->golden_image(Gt::Media, EngineClass::Video).empty());
  CHECK(!sub->golden_image(Gt::Media, EngineClass::VideoEnhance).empty());
  CHECK(sub->counters().golden_images == 5);
  // 9.8: the primary GT's migration VM and its queue on bcs0; the media GT has no copy engine (7.4).
  CHECK(stack.migrate(Gt::Primary) != nullptr && stack.migrate(Gt::Media) == nullptr);
  // The golden-recording contexts are deregistered and released as the GuC confirms (polled here: no worker thread).
  for (int i = 0; i < 8; ++i) stack.poll();
  const uint32_t queues = sub->queue_count();
  if (queues != 1) printf("  queues after start: %u\n", queues);
  CHECK(queues == 1);
  // What the backend reads from the stack.
  Xe2WaTarget target;
  CHECK(stack.workaround_target(Gt::Media, &target) && target.gt == Gt::Media && target.engines == stack.device().gt(Gt::Media)->engine_mask());
  CHECK(stack.guc_ct(Gt::Primary) != nullptr && stack.guc_ggtt_floor(Gt::Primary) >= (1u << 20));
  CHECK(stack.guc_submission_version(Gt::Primary).major == 1);

  // A user job on render and one on the media GT.
  uint64_t q = 0;
  CHECK(sub->create_queue(render_queue(), &q) == Xe2SubmitStatus::Ok);
  CHECK(run_job(stack, q, 0x7000'0000) == FenceStatus::Done && ran_batch(rig.primary, 0x7000'0000));
  Xe2QueueDesc video = render_queue();
  video.gt = Gt::Media;
  video.engine_class = EngineClass::Video;
  uint64_t v = 0;
  CHECK(sub->create_queue(video, &v) == Xe2SubmitStatus::Ok);
  CHECK(run_job(stack, v, 0x7100'0000) == FenceStatus::Done && ran_batch(rig.media, 0x7100'0000));

  // The kernel's xe backend: made at start over the submission backend, the stack's local-memory client, and the primary GT's
  // migration VM carries the batch slots of its kernel jobs (9.8).
  IntelXe2XeBackend* xe = stack.xe_backend();
  CHECK(xe != nullptr && stack.xe_status() == 0 && stack.visible_vram() == nullptr);
  CHECK(stack.local_memory_client() == static_cast<IXe2LocalMemoryClient*>(xe));
  CHECK(stack.migrate(Gt::Primary)->batch_slots() == rig.options.migrate_batch_slots);
  Optional<IntelXe2RenderQueue> render;
  if (xe) {
    Xe2RenderQueueConfig rc;
    rc.pat_index = pat_indices(2004).write_back;
    rc.poll_backend = true;   // the rig has no worker threads
    render.emplace(rig.arena, *xe, rig.time, rc);
    CHECK(render->initialize() == Xe2RenderStatus::Ok);
    const uint32_t noop[] = {0, 0};
    CHECK(render->run(ArrayView<const uint32_t>(noop, 2)) == Xe2RenderStatus::Ok && ran_batch(rig.primary, render->batch_address()));
    IntelXe2XeBackend::VmInfo vm;
    CHECK(xe->vm_info(render->vm_token(), &vm) && vm.mappings >= 1 && vm.asid != 0);
    check_xe_interface(rig, stack, *xe);
    check_oa_runner(rig, stack);
    CHECK(xe->live_vms() == 1);   // the file's VM went with the file; the render queue's stays
  }
  // No copy engine on the media GT: such a queue is refused.
  Xe2QueueDesc copy = video;
  copy.engine_class = EngineClass::Copy;
  uint64_t c = 0;
  CHECK(sub->create_queue(copy, &c) == Xe2SubmitStatus::BadArgument);

  // 15.4 through the backend's request: the GT resets on its worker, the contexts are registered again and the queue still runs.
  const uint32_t before = registrations(rig.primary);
  stack.request_gt_reset(Gt::Primary);
  IntelXe2Gt* gt = stack.device().gt(Gt::Primary);
  for (int i = 0; i < 2000 && gt->counters().resets == 0 && gt->counters().failed_resets == 0; ++i) {
    stack.poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(gt->counters().resets == 1 && gt->counters().failed_resets == 0 && gt->state() == GtState::Running);
  guc_reloaded(rig.primary);
  CHECK(stack.counters().gt_reset_requests == 1);
  CHECK(run_job(stack, q, 0x7000'1000) == FenceStatus::Done && ran_batch(rig.primary, 0x7000'1000));
  CHECK(registrations(rig.primary) > before);

  // 15.3 without a power loss. An EU stall stream open at the suspend is closed there; one can be opened again after the resume.
  if (eu) {
    const EuStallStatus opened = eu->open(eu_config);
    if (opened != EuStallStatus::Ok) printf("  eu stall open: %s\n", eu_stall_status_name(opened));
    CHECK(opened == EuStallStatus::Ok && eu->is_open());
  }
  CHECK(!stack.state_lost());
  CHECK(stack.suspend() && stack.device().state() == DeviceState::Suspended);
  CHECK(!stack.state_lost());
  CHECK(stack.resume(false) && stack.running());
  guc_reloaded(rig.primary);
  guc_reloaded(rig.media);
  CHECK(run_job(stack, q, 0x7000'2000) == FenceStatus::Done);
  CHECK(stack.counters().eu_stall_streams_closed == (eu ? 1u : 0u));
  if (eu) {
    CHECK(!eu->is_open() && eu->poll().status == EuStallStatus::NotOpen);
    CHECK(eu->open(eu_config) == EuStallStatus::Ok);   // left open: the power-loss suspend below closes it again
    CHECK(stack.eu_stall() == eu);
  }
  // A power loss (D3cold, 15.3): every GGTT entry reads 0. The resume writes the GGTT again from its copies, invalidates it by
  // MMIO (the GuCs are down), takes C6 back (RC_CONTROL = RC_STATE = 0 on both GTs) and restarts the GTs; work runs again.
  IntelXe2Ggtt* ggtt = stack.device().ggtt();
  CHECK(stack.suspend());
  std::vector<uint64_t> before_loss;
  for (uint64_t a = 0; a < (16u << 20); a += 4096) before_loss.push_back(ggtt->read_entry(a));
  for (uint64_t i = 0; i < (16u << 20 >> 12); ++i) rig.dev.regs.poke(kGgttBase + 8 * i, 0);
  CHECK(stack.state_lost());
  rig.dev.regs.clear_log();
  rig.primary.guc.gt.clear_log();
  rig.media.guc.gt.clear_log();
  const bool back = stack.resume(stack.state_lost());
  if (!back) printf("  resume after loss: %s\n", device_step_name(stack.device().failed_step()));
  CHECK(back && stack.running() && stack.device().ggtt_restores() == 1);
  bool same = true;
  uint64_t index = 0;
  for (uint64_t a = 0; a < (16u << 20); a += 4096) same = same && ggtt->read_entry(a) == before_loss[index++];
  CHECK(same);
  CHECK(rig.primary.guc.gt.writes_to(0xCF7C).size() >= 1);   // PVC_GUC_TLB_INV_DESC0: the MMIO invalidation
  CHECK(rig.primary.guc.gt.writes_to(0xA090).size() >= 1 && rig.primary.guc.gt.writes_to(0xA094).size() >= 1);
  CHECK(rig.media.guc.gt.writes_to(0xA090).size() >= 1);
  CHECK(!stack.state_lost());
  guc_reloaded(rig.primary);
  guc_reloaded(rig.media);
  CHECK(run_job(stack, q, 0x7000'3000) == FenceStatus::Done && ran_batch(rig.primary, 0x7000'3000));
  // The xe backend's objects and page tables are system memory: its queue was registered again and its batches run.
  if (render) {
    const uint64_t replaced = render->queues_replaced();
    const uint32_t noop[] = {0, 0};
    CHECK(render->run(ArrayView<const uint32_t>(noop, 2)) == Xe2RenderStatus::Ok && render->queues_replaced() == replaced);
  }
  // An integrated part keeps no buffers in local memory: the client is never asked to move anything.
  CountingMemoryClient memory;
  stack.set_local_memory_client(&memory);
  // Runtime suspend without D3cold permission: the light path, and back.
  CHECK(stack.runtime_suspend() == Xe2RuntimePath::Light && stack.device().state() == DeviceState::Suspended);
  CHECK(stack.runtime_suspend() == Xe2RuntimePath::Refused);
  CHECK(stack.runtime_resume(stack.state_lost()) && stack.running());
  guc_reloaded(rig.primary);
  guc_reloaded(rig.media);
  CHECK(run_job(stack, q, 0x7000'4000) == FenceStatus::Done);
  CHECK(stack.counters().runtime_light == 1 && stack.counters().runtime_d3cold == 0);
  CHECK(stack.counters().eu_stall_streams_closed == 2);   // the second stream went with the power-loss suspend
  CHECK(stack.suspend() && stack.resume(stack.state_lost()));
  guc_reloaded(rig.primary);
  guc_reloaded(rig.media);
  CHECK(memory.evictions == 0 && memory.restores == 0);
  stack.set_local_memory_client(nullptr);
  CHECK(rig.clean());
  render.reset();   // kernel clients go before the stack stops

  stack.stop();
  CHECK(stack.submission() == nullptr && stack.migrate(Gt::Primary) == nullptr && stack.device().state() == DeviceState::Off);
  CHECK(stack.services() == nullptr && stack.xe_backend() == nullptr && stack.local_memory_client() == nullptr);
  CHECK(stack.eu_stall() == nullptr);
  CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0);
  CHECK(stack.counters().unknown == 0 && stack.counters().client_calls_without_backend == 0);
}

void test_failures() {
  {
    // No firmware: the primary GT's GuC load fails before any golden image; nothing is left, and a start with the files works.
    Rig rig;
    IntelXe2Stack& stack = rig.make();
    CHECK(!stack.start(lunar_lake_pci()) && stack.device().failed_step() == DeviceStep::Gt);
    CHECK(stack.submission() == nullptr && stack.migrate(Gt::Primary) == nullptr && stack.services() == nullptr);
    CHECK(stack.eu_stall() == nullptr);
    CHECK(stack.xe_backend() == nullptr);
    CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0);
  }
  {
    // Without the xe backend: none is made, nothing is the local-memory client, the migration VM has no batch slots.
    Rig rig;
    rig.add_files(lunar_lake());
    rig.options.xe_backend = false;
    IntelXe2Stack& stack = rig.make();
    CHECK(stack.start(lunar_lake_pci()) && stack.xe_backend() == nullptr && stack.local_memory_client() == nullptr);
    CHECK(stack.migrate(Gt::Primary) != nullptr && stack.migrate(Gt::Primary)->batch_slots() == 0);
    stack.stop();
    CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0);
  }
  {
    // A client set before start keeps its place: the backend is made but does not take it over.
    Rig rig;
    rig.add_files(lunar_lake());
    CountingMemoryClient memory;
    IntelXe2Stack& stack = rig.make();
    stack.set_local_memory_client(&memory);
    CHECK(stack.start(lunar_lake_pci()) && stack.xe_backend() != nullptr);
    CHECK(stack.local_memory_client() == &memory);
    stack.stop();
    CHECK(stack.local_memory_client() == &memory && rig.arena.live_device_allocations() == 0);
  }
  {
    // The context memory runs out at each allocation until start succeeds: every failure leaves nothing behind.
    bool succeeded = false;
    for (int n = 0; n < 400 && !succeeded; n += 7) {
      Rig rig;
      rig.add_files(lunar_lake());
      IntelXe2Stack& stack = rig.make();
      rig.uc_ggtt.fail_after(n);
      succeeded = stack.start(lunar_lake_pci());
      if (!succeeded) {
        CHECK(stack.submission() == nullptr && stack.xe_backend() == nullptr && stack.device().state() == DeviceState::Failed);
        CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0);
      }
      stack.stop();
      CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0);
    }
    CHECK(succeeded);
  }
  {
    // A device that does not answer.
    Rig rig;
    rig.primary.guc.gt.poke(kGmdId, 0xFFFFFFFFu);
    IntelXe2Stack& stack = rig.make();
    CHECK(!stack.start(lunar_lake_pci()) && stack.device().failed_step() == DeviceStep::Identify && stack.submission() == nullptr);
  }
  {
    // Missing parts.
    Rig rig;
    Xe2StackParts parts;
    IntelXe2Stack stack(parts, rig.options);
    CHECK(!stack.start(lunar_lake_pci()));
  }
}

}  // namespace

int main() {
  test_bring_up();
  test_failures();
  if (g_failed != 0) {
    printf("IntelXe2StackTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2StackTest: all checks passed\n");
  return 0;
}
