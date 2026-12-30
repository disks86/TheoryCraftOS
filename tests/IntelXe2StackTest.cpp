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
// were lost, and the refused resume; stop gives everything back; a GuC load that fails undoes the backend and the VMs, and a second
// start works.
#include <stdint.h>
#include <stdio.h>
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
#include "FakeIntelUcImages.hpp"
#include "FakeIntelXe2Device.hpp"
#include "FakeIntelXe2Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Stack.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Firmware.hpp"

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

  // 15.3 without a power loss.
  CHECK(!stack.state_lost());
  CHECK(stack.suspend() && stack.device().state() == DeviceState::Suspended);
  CHECK(!stack.state_lost());
  CHECK(stack.resume(false) && stack.running());
  guc_reloaded(rig.primary);
  guc_reloaded(rig.media);
  CHECK(run_job(stack, q, 0x7000'2000) == FenceStatus::Done);
  // A power loss: the GGTT entries read 0, the resume is refused and the device stays suspended for a re-probe.
  CHECK(stack.suspend());
  rig.dev.regs.poke(kGgttBase, 0);
  CHECK(stack.state_lost());
  CHECK(!stack.resume(stack.state_lost()) && stack.device().failed_step() == DeviceStep::Ggtt);
  CHECK(rig.clean());

  stack.stop();
  CHECK(stack.submission() == nullptr && stack.migrate(Gt::Primary) == nullptr && stack.device().state() == DeviceState::Off);
  CHECK(stack.services() == nullptr);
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
    CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0);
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
        CHECK(stack.submission() == nullptr && stack.device().state() == DeviceState::Failed);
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
