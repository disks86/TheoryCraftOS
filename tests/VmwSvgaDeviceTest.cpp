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
// The whole device (Svga.md 7.1, 7.2, 15) over the device model: bring-up on each personality and back end (SVGA II with screen objects, SVGA3
// guest-backed with screen targets, a QEMU-like SVGA II with the legacy unit and no fences or interrupts), the register order of enable and shutdown,
// start() failing at each step and at every allocation with the device left as found, suspend and resume (the picture comes back, objects that
// cannot be re-created refuse the suspend, a device that changed is refused on resume), the interrupt line and polling, and several threads drawing
// and fencing at once. Built twice: with real threads (HostThreads.cpp) and with none (KernelStubs.cpp: the thread half is pumped by the waits).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <optional>
#include <string>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeVmwSvgaBackdoor.hpp"
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDevice.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct ModelWindows final : IVmwSvgaWindows {
  explicit ModelWindows(FakeVmwSvgaDevice& d) : device(d) {}
  IVmwSvgaFifoMemory* map_fifo(uint32_t bytes) override {
    ++fifo_maps;
    if (no_fifo || bytes > device.length_fifo()) return nullptr;
    return &device.fifo();
  }
  ByteView map_vram(uint32_t bytes) override {
    ++vram_maps;
    if (no_vram || bytes > device.vram.size()) return ByteView();
    return ByteView(device.vram.data(), bytes);
  }
  FakeVmwSvgaDevice& device;
  bool no_fifo = false, no_vram = false;
  int fifo_maps = 0, vram_maps = 0;
};

// A register window shorter than the registers.
struct ShortSpace final : hardware::driver::IRegisterSpace {
  uint64_t read(uint64_t, uint8_t) override { return 0; }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return 4; }
};

// The arena, counting what the unit asks for (to walk every allocation index of a start).
struct CountingAllocator final : allocators::IAllocator {
  explicit CountingAllocator(drivertest::DmaArena& a) : arena(a) {}
  void* allocate(uint64_t size) override { return count(arena.allocate(size)); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return count(arena.allocate_aligned(size, alignment)); }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return count(arena.allocate_dma(size, alignment)); }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return count(arena.allocate_device(size, alignment)); }
  void deallocate(void* pointer) override { arena.deallocate(pointer); }
  void* count(void* p) {
    ++calls;
    return p;
  }
  drivertest::DmaArena& arena;
  std::atomic<uint32_t> calls{0};
};

struct Rig {
  explicit Rig(const DeviceConfig& c, bool line = false) : device(c), windows(device) {
    device.arena = &arena;
    device.cb_mob_supported = true;
    config.personality = c.personality;
    config.registers = &device;
    config.windows = &windows;
    config.allocator = &counter;
    config.time = &time;
    config.os_version = 0x01020003;
    if (line) {
      config.lines = &lines;
      config.messages = &target;
      device.interrupt_line = [this] { (void)lines.raise(svga->irq().line()); };
    }
    svga.emplace(config);
  }
  ~Rig() {
    device.interrupt_line = nullptr;
    svga.reset();
  }
  // After a failed start or a stop: the device as it was found.
  bool left_as_found() const {
    return device.reg_value(reg::kRegEnable) == 0 && device.reg_value(reg::kRegConfigDone) == 0 && device.reg_value(reg::kRegIrqmask) == 0 &&
           device.reg_value(reg::kRegTraces) == 0 && lines.total_attached() == 0;
  }
  // The register writes to `index`, in order.
  std::vector<uint32_t> writes_to(uint32_t index) const {
    std::vector<uint32_t> out;
    for (const auto& w : device.register_writes)
      if (w.first == index) out.push_back(w.second);
    return out;
  }
  // The position of the first write of `value` to `index` in the write log, or -1.
  int first_write(uint32_t index, uint32_t value) const {
    for (size_t i = 0; i < device.register_writes.size(); ++i)
      if (device.register_writes[i].first == index && device.register_writes[i].second == value) return static_cast<int>(i);
    return -1;
  }
  int last_write(uint32_t index) const {
    for (size_t i = device.register_writes.size(); i-- > 0;)
      if (device.register_writes[i].first == index) return static_cast<int>(i);
    return -1;
  }
  drivertest::DmaArena arena;
  CountingAllocator counter{arena};
  FakeVmwSvgaDevice device;
  ModelWindows windows;
  drivertest::FakeDriverTime time;
  drivertest::FakeInterruptLines lines;
  RigMessageTarget target;
  VmwSvgaDeviceConfig config;
  std::optional<VmwSvgaDevice> svga;
};

DeviceConfig qemu_config() {
  DeviceConfig c;   // 15AD:0405 under QEMU (Svga.md 16): no IRQMASK, pitch lock, extended FIFO, GMRs or 3D
  c.capabilities = reg::kCapRectCopy | reg::kCapCursor | reg::kCapCursorBypass | reg::kCapCursorBypass2;
  c.fifo_capabilities = 0;
  c.mem_regs = 0;
  c.fifo_bytes = c.fifo_memory_bytes = 64 * 1024;
  c.max_width = 2368;
  c.max_height = 1770;
  return c;
}

void test_svga2_screen_objects() {
  DeviceConfig c;
  c.capabilities |= reg::kCapAlphaCursor | reg::kCapCap2Register;
  c.capabilities2 = reg::kCap2Dx2;
  Rig rig(c);
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.display() == nullptr && d.state() == VmwSvgaDevice::State::Stopped);
  CHECK(d.start());
  CHECK(d.start());   // (idempotent while running)
  CHECK(d.state() == VmwSvgaDevice::State::Running && d.failed_step() == DeviceStep::None);
  CHECK(d.info().backend == DisplayBackend::ScreenObjects && d.fifo() != nullptr && d.command_buffers() == nullptr);
  CHECK(d.sink() != nullptr && !d.sink_is_command_buffers());
  CHECK(rig.windows.fifo_maps >= 1 && rig.windows.vram_maps == 1);
  // 7.1 order: SVGA_REG_ID first, ENABLE | HIDE before CONFIG_DONE, the driver id, then ENABLE = 1 last.
  CHECK(!rig.device.register_writes.empty() && rig.device.register_writes[0].first == reg::kRegId && rig.device.register_writes[0].second == reg::kId2);
  const int hide = rig.first_write(reg::kRegEnable, reg::kRegEnableEnable | reg::kRegEnableHide);
  const int done = rig.first_write(reg::kRegConfigDone, 1);
  const int submit = rig.first_write(reg::kRegGuestDriverId, reg::kRegGuestDriverIdSubmit);
  const int show = rig.first_write(reg::kRegEnable, reg::kRegEnableEnable);
  CHECK(hide >= 0 && done > hide && submit > done && show > submit);
  CHECK(rig.writes_to(reg::kRegGuestDriverVersion1) == std::vector<uint32_t>({0x01020003}));
  CHECK(rig.device.reg_value(reg::kRegEnable) == reg::kRegEnableEnable);
  // Fences, GMRs and the dummy query (a one-page GMR on a device without MOBs), the display and the cursor.
  CHECK(d.fences() != nullptr && d.fences()->started() && d.fences()->emits_commands());
  CHECK(d.gmrs() != nullptr && d.mobs() == nullptr && d.dummy_query().valid() && !d.dummy_query().in_mob());
  CHECK(rig.device.gmrs.count(d.dummy_query().gmr_id()) == 1);
  CHECK(d.three_d());
  VmwSvgaDisplay* display = d.display();
  CHECK(display != nullptr && display->shown() && display->width() == 1280 && rig.device.screens.size() == 1);
  display->put_pixel(3, 4, 0x00ABCDEF);
  display->present();
  CHECK(rig.device.screens[0].image[4 * 1280 + 3] == 0x00ABCDEF);
  CHECK(d.cursor() != nullptr && d.cursor()->image_path() == CursorImagePath::AlphaCommand);
  uint64_t f = 0;
  CHECK(d.fences()->emit(&f) == FenceEmitStatus::Ok && d.fences()->wait(f) == hardware::driver::FenceStatus::Done);

  const size_t before_stop = rig.device.register_writes.size();
  d.stop();
  d.stop();   // (twice is harmless)
  CHECK(d.state() == VmwSvgaDevice::State::Stopped && d.display() == nullptr && d.last_take_down_clean());
  // 7.2: ENABLE | HIDE first, then the saved CONFIG_DONE, ENABLE and TRACES in that order, IRQMASK 0.
  std::vector<std::pair<uint32_t, uint32_t>> tail(rig.device.register_writes.begin() + static_cast<long>(before_stop), rig.device.register_writes.end());
  CHECK(!tail.empty() && tail[0].first == reg::kRegEnable && tail[0].second == (reg::kRegEnableEnable | reg::kRegEnableHide));
  int cd = -1, en = -1, tr = -1;
  for (size_t i = 0; i < tail.size(); ++i) {
    if (tail[i].first == reg::kRegConfigDone && tail[i].second == 0) cd = static_cast<int>(i);
    if (tail[i].first == reg::kRegEnable && tail[i].second == 0) en = static_cast<int>(i);
    if (tail[i].first == reg::kRegTraces && tail[i].second == 0) tr = static_cast<int>(i);
  }
  CHECK(cd >= 0 && en > cd && tr > en);
  CHECK(rig.left_as_found());
  CHECK(rig.device.screens.empty() && rig.device.gmrs.empty());
  CHECK(rig.device.object_errors.empty() && !rig.device.command_error);
  rig.svga.reset();
  CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
}

void test_svga3_screen_targets() {
  DeviceConfig c = svga3_gb_config();
  c.capabilities2 |= reg::kCap2CursorMob | reg::kCap2ExtraRegs;
  c.num_displays = 2;
  Rig rig(c, true);
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  CHECK(d.info().backend == DisplayBackend::ScreenTargets && d.fifo() == nullptr && d.command_buffers() != nullptr && d.sink_is_command_buffers());
  CHECK(rig.windows.fifo_maps == 0 && rig.windows.vram_maps == 0);   // (screen targets need no VRAM mapping)
  CHECK(rig.device.register_writes[0].first == reg::kRegId && rig.device.register_writes[0].second == reg::kId3);
  CHECK(d.irq().delivered() && d.irq().self_checked() && rig.lines.total_attached() == 1);
  CHECK(d.mobs() != nullptr && d.mobs()->otables_set() && rig.device.otables[def::kOtableMob].set && rig.device.otables[def::kOtableDxcontext].set);
  CHECK(d.command_buffers()->has_pool() && d.dummy_query().in_mob() && rig.device.mobs.count(d.dummy_query().mob_id()) == 1);
  CHECK(d.gb_surfaces() != nullptr && d.three_d());
  CHECK(d.cursor() != nullptr && d.cursor()->image_path() == CursorImagePath::CursorMob);
  VmwSvgaDisplay* display = d.display();
  CHECK(display != nullptr && display->shown() && rig.device.targets.size() == 1);
  display->put_pixel(10, 20, 0x00123456);
  display->present();
  CHECK(rig.device.targets[0].image[20 * 1280 + 10] == 0x00123456);
  // Without SVGA_CAP2_DX2 no driver id is written.
  CHECK(rig.writes_to(reg::kRegGuestDriverId).empty());

  d.stop();
  CHECK(rig.left_as_found() && d.last_take_down_clean());
  CHECK(rig.device.targets.empty() && rig.device.mobs.empty() && rig.device.gb_surfaces.empty());
  for (const auto& t : rig.device.otables) CHECK(!t.set);
  CHECK(!rig.device.context_running(0));
  CHECK(rig.device.object_errors.empty());
  rig.svga.reset();
  CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
}

// 3D on the assembled device: the managers start with 3D, DX commands go in DX-context buffers, suspend is refused while 3D objects live, and stop()
// destroys them (queries and shaders before their contexts, all before the MOB take-down) with nothing left on the device or in memory.
void test_svga3_3d_objects() {
  DeviceConfig c = svga3_gb_config();
  Rig rig(c, true);
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start() && d.three_d() && d.contexts() != nullptr && d.shaders() != nullptr && d.queries() != nullptr);
  CHECK(d.contexts()->has(ContextKind::Dx) && d.contexts()->has(ContextKind::GuestBacked) && d.contexts()->has(ContextKind::Legacy));
  VmwSvgaContext* dx = nullptr;
  VmwSvgaContext* gb = nullptr;
  CHECK(d.contexts()->create(ContextKind::Dx, &dx) == ContextStatus::Ok && d.contexts()->create(ContextKind::GuestBacked, &gb) == ContextStatus::Ok);
  const uint32_t vgpu[4] = {(1u << 16) | (4u << 4), 4, 0x0100003E, 0};
  const DxSignatureEntry out[1] = {{0, def::kSvgadxSignatureSemanticNamePosition, 0xF, 3, 0}};
  VmwSvgaShader* vs = nullptr;
  CHECK(d.shaders()->create_dx(dx, ArrayView<const uint32_t>(vgpu, 4), DxSignature{{}, ArrayView<const DxSignatureEntry>(out, 1), {}}, &vs) ==
        ShaderStatus::Ok);
  CHECK(d.shaders()->select(dx, def::kShadertypeVs, vs) == ShaderStatus::Ok);
  const uint32_t ps[5] = {0xFFFF0200, 0x02000001, 0x800F0800, 0xA0E40000, 0x0000FFFF};
  VmwSvgaShader* gps = nullptr;
  CHECK(d.shaders()->create_gb(def::kShadertypePs, ArrayView<const uint32_t>(ps, 5), &gps) == ShaderStatus::Ok);
  VmwSvgaQuery* q = nullptr;
  CHECK(d.queries()->create(dx, def::kQuerytypeOcclusion, 0, &q) == QueryStatus::Ok && d.queries()->begin(q) == QueryStatus::Ok);
  // The DX pipeline state (11.3) through the device's DX sink: a sampler in the context's COTable, bound for the pixel stage, and a draw.
  CHECK(d.dx_state() != nullptr);
  uint32_t sampler = def::kInvalidId;
  CHECK(d.dx_state()->define_sampler(dx, DxSamplerState{}, &sampler) == DxStateStatus::Ok && sampler == 0);
  CHECK(d.dx_state()->set_samplers(dx, def::kShadertypePs, 0, ArrayView<const uint32_t>(&sampler, 1)) == DxStateStatus::Ok);
  CHECK(d.dx_state()->set_topology(dx, def::kPrimitiveTrianglelist) == DxStateStatus::Ok && d.dx_state()->draw(dx, 3, 0) == DxStateStatus::Ok);
  CHECK(d.command_buffers()->drain());   // (completions are scanned by the interrupt thread: buffers may still be pending)
  CHECK(rig.device.dx_contexts.size() == 1 && rig.device.dx_shaders.size() == 1 && rig.device.dx_queries.size() == 1 && rig.device.gb_shaders.size() == 1);
  CHECK(!d.suspend() && d.failed_step() == DeviceStep::Refused && d.state() == VmwSvgaDevice::State::Running);
  d.stop();
  CHECK(d.contexts() == nullptr && d.dx_state() == nullptr && d.last_take_down_clean());
  CHECK(rig.device.dx_contexts.empty() && rig.device.gb_contexts.empty() && rig.device.dx_shaders.empty() && rig.device.gb_shaders.empty());
  CHECK(rig.device.dx_queries.empty() && rig.device.mobs.empty() && rig.left_as_found());
  for (const auto& e : rig.device.object_errors) printf("  model: %s\n", e.c_str());
  CHECK(rig.device.object_errors.empty());
  // Started again, the managers are new.
  CHECK(d.start() && d.contexts() != nullptr && d.contexts()->count() == 0 && d.shaders()->live() == 0);
  d.stop();
  rig.svga.reset();
  CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
}

void test_qemu_legacy() {
  Rig rig(qemu_config());
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  CHECK(d.info().backend == DisplayBackend::LegacyUnit && !d.info().pitch_lock && !d.irq().supported());
  CHECK(d.fences() != nullptr && !d.fences()->emits_commands() && !d.three_d() && d.gmrs() == nullptr && !d.dummy_query().valid());
  VmwSvgaDisplay* display = d.display();
  CHECK(display != nullptr && display->shown() && display->width() == 1280 && rig.device.reg_value(reg::kRegWidth) == 1280);
  display->fill_rect(0, 0, 2, 2, 0x00FF00FF);
  display->present();
  const auto updates = executed_with(rig.device, cmd::kUpdate);
  CHECK(!updates.empty() && updates.back() == std::vector<uint32_t>({cmd::kUpdate, 0, 0, 2, 2}));
  // No FENCE command reaches this device (QEMU reads its body as the next commands, Svga.md 16).
  CHECK(executed_with(rig.device, cmd::kFence).empty());
  uint64_t f = 0;
  CHECK(d.fences()->emit(&f) == FenceEmitStatus::Ok && d.fences()->wait(f) == hardware::driver::FenceStatus::Done);
  CHECK(executed_with(rig.device, cmd::kFence).empty());
  CHECK(d.cursor() != nullptr && d.cursor()->image_path() == CursorImagePath::MaskCommand);
  d.stop();
  CHECK(rig.left_as_found() && !rig.device.command_error);
}

void test_start_failures() {
  {  // no register window large enough
    Rig rig(DeviceConfig{});
    ShortSpace space;
    VmwSvgaDeviceConfig config = rig.config;
    config.registers = &space;
    VmwSvgaDevice d(config);
    CHECK(!d.start() && d.failed_step() == DeviceStep::Registers);
    CHECK(std::string(device_step_name(d.failed_step())) == "register window too small");
  }
  {  // a service missing
    Rig rig(DeviceConfig{});
    VmwSvgaDeviceConfig config = rig.config;
    config.windows = nullptr;
    VmwSvgaDevice d(config);
    CHECK(!d.start() && d.failed_step() == DeviceStep::Config);
  }
  {  // nothing answers
    Rig rig(DeviceConfig{});
    rig.device.dead = true;
    CHECK(!rig.svga->start() && rig.svga->failed_step() == DeviceStep::Identify && rig.device.register_writes.empty());
  }
  {  // the reason reaches the host's log through the backdoor; a refused suspend is not the device's failure and is not logged
    FakeVmwSvgaBackdoor host;
    Rig rig(DeviceConfig{});
    rig.config.backdoor = &host;
    rig.windows.no_vram = true;
    VmwSvgaDevice d(rig.config);
    CHECK(!d.start() && host.logs.size() == 1 && host.logs[0] == "vmw_svga: start failed: VRAM not mapped");
    CHECK(!d.suspend() && host.logs.size() == 1 && host.open_channels() == 0);
  }
  {  // 0406 that only speaks ID 2
    DeviceConfig c = svga3_gb_config();
    c.max_id = reg::kId2;
    Rig rig(c);
    CHECK(!rig.svga->start() && rig.svga->failed_step() == DeviceStep::Identify && rig.left_as_found());
  }
  {  // the FIFO BAR cannot be mapped
    Rig rig(DeviceConfig{});
    rig.windows.no_fifo = true;
    CHECK(!rig.svga->start() && rig.svga->failed_step() == DeviceStep::FifoWindow && rig.left_as_found());
  }
  {  // VRAM cannot be mapped
    Rig rig(DeviceConfig{});
    rig.windows.no_vram = true;
    CHECK(!rig.svga->start() && rig.svga->failed_step() == DeviceStep::VramWindow && rig.left_as_found());
  }
  {  // the FIFO set-up reads back wrong: the saved registers come back
    Rig rig(DeviceConfig{}, true);
    rig.device.corrupt_readback = true;
    CHECK(!rig.svga->start() && rig.svga->failed_step() == DeviceStep::Enable && rig.left_as_found());
  }
  {  // SVGA3 whose command buffers do not start has no command path
    DeviceConfig c = svga3_gb_config();
    Rig rig(c, true);
    rig.device.refuse_device_context = true;
    CHECK(!rig.svga->start() && rig.svga->failed_step() == DeviceStep::CommandPath && rig.left_as_found());
    rig.svga.reset();
    CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
  }
  {  // SVGA II with command buffers that do not start: the FIFO carries everything (Linux's fallback)
    DeviceConfig c;
    c.capabilities |= reg::kCapCommandBuffers;
    Rig rig(c);
    rig.device.refuse_device_context = true;
    CHECK(rig.svga->start() && rig.svga->command_buffers() == nullptr && rig.svga->sink() != nullptr && !rig.svga->sink_is_command_buffers());
    CHECK(rig.svga->display() != nullptr && rig.svga->display()->shown());
    rig.svga->stop();
    CHECK(rig.left_as_found());
  }
  {  // no mode can be shown: VRAM too small for any mode
    DeviceConfig c = qemu_config();
    c.vram_bytes = 4096;
    Rig rig(c);
    CHECK(!rig.svga->start() && rig.svga->failed_step() == DeviceStep::Display && rig.left_as_found());
  }
}

// Allocation failure at every index of start(): each failure undoes everything; a start that succeeds (a failed pool only means inline buffers) stops
// cleanly. The number of allocations is counted on a start where nothing fails.
void allocation_walk(const DeviceConfig& c, bool line) {
  uint32_t total = 0;
  {
    Rig rig(c, line);
    CHECK(rig.svga->start());
    total = rig.counter.calls.load();
    rig.svga->stop();
  }
  CHECK(total >= 2);
  int failures = 0;
  for (uint32_t n = 0; n <= total; ++n) {
    Rig rig(c, line);
    rig.arena.fail_after(n);
    const bool ok = rig.svga->start();
    if (!ok) {
      ++failures;
      CHECK(rig.left_as_found());
      if (!rig.left_as_found()) printf("  (allocation %u, step %s)\n", n, device_step_name(rig.svga->failed_step()));
    } else {
      CHECK(rig.svga->display() != nullptr && rig.svga->display()->shown());
      rig.svga->stop();
      CHECK(rig.left_as_found());
    }
    rig.arena.clear_failures();
    rig.svga.reset();
    CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
    CHECK(rig.device.object_errors.empty());
    if (n == total) CHECK(ok);   // (nothing failed)
  }
  CHECK(failures > 0);
  printf("  allocation walk: %u allocations, %d failing starts undone\n", total, failures);
}

void test_allocation_failures() {
  allocation_walk(svga3_gb_config(), false);
  DeviceConfig c;
  allocation_walk(c, false);
}

void test_suspend_resume_screen_targets() {
  DeviceConfig c = svga3_gb_config();
  c.capabilities |= reg::kCapAlphaCursor;
  Rig rig(c, true);
  VmwSvgaDevice& d = *rig.svga;
  CHECK(!d.suspend() && d.failed_step() == DeviceStep::NotSuspended);
  CHECK(!d.resume() && d.failed_step() == DeviceStep::NotSuspended);
  CHECK(d.start());
  CHECK(d.resume());   // running: nothing to do
  CHECK(d.cursor() != nullptr);
  VmwSvgaDisplay* display = d.display();
  display->put_pixel(5, 6, 0x00FEDCBA);
  display->present();

  // A guest-backed surface that is not the display's cannot be re-created: suspend is refused and nothing changes.
  GbSurfaceParams p;
  p.desc.format = def::kB8g8r8a8Unorm;
  p.desc.width = 16;
  p.desc.height = 16;
  VmwSvgaGbSurface* extra = nullptr;
  CHECK(d.gb_surfaces()->create(p, &extra) == SurfaceOpStatus::Ok);
  CHECK(!d.suspend() && d.failed_step() == DeviceStep::Refused && d.state() == VmwSvgaDevice::State::Running);
  CHECK(rig.device.targets.size() == 1 && rig.device.reg_value(reg::kRegEnable) == reg::kRegEnableEnable);
  CHECK(d.gb_surfaces()->destroy(extra) == SurfaceOpStatus::Ok);

  CHECK(d.suspend() && d.state() == VmwSvgaDevice::State::Suspended && d.last_take_down_clean());
  CHECK(rig.left_as_found());
  CHECK(rig.device.targets.empty() && rig.device.mobs.empty() && rig.device.gb_surfaces.empty());
  for (const auto& t : rig.device.otables) CHECK(!t.set);
  CHECK(d.display() == display && display->suspended());
  // While asleep: drawing is kept, nothing is sent, modes do not change.
  const size_t sent = rig.device.executed.size();
  display->put_pixel(7, 8, 0x00010101);
  display->present();
  CHECK(rig.device.executed.size() == sent && !display->set_display_mode(0, 800, 600));
  CHECK(d.cursor() == nullptr && d.mobs() == nullptr);

  CHECK(d.resume() && d.state() == VmwSvgaDevice::State::Running);
  CHECK(rig.device.reg_value(reg::kRegEnable) == reg::kRegEnableEnable && rig.device.otables[def::kOtableMob].set);
  CHECK(rig.device.targets.size() == 1 && !display->suspended());
  // The picture survived and was presented whole.
  CHECK(rig.device.targets[0].image[6 * 1280 + 5] == 0x00FEDCBA && rig.device.targets[0].image[8 * 1280 + 7] == 0x00010101);
  CHECK(d.dummy_query().valid() && d.cursor() != nullptr && d.irq().delivered());
  CHECK(display->set_display_mode(0, 800, 600) && rig.device.targets[0].width == 800);
  d.stop();
  CHECK(rig.writes_to(reg::kRegId).size() >= 2);   // negotiated again (read once the thread half is gone)
  CHECK(rig.left_as_found() && rig.device.object_errors.empty());
  rig.svga.reset();
  CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
}

void test_suspend_resume_screen_objects() {
  Rig rig(DeviceConfig{});
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  VmwSvgaDisplay* display = d.display();
  CHECK(display->set_display_mode(0, 1024, 768));
  CHECK(d.suspend() && rig.device.screens.empty() && rig.left_as_found() && rig.device.gmrs.empty());
  CHECK(d.resume());
  CHECK(rig.device.screens.size() == 1 && rig.device.screens[0].width == 1024 && display->width() == 1024);
  CHECK(d.dummy_query().valid() && rig.device.gmrs.size() == 1);
  display->put_pixel(1, 1, 0x00777777);
  display->present();
  CHECK(rig.device.screens[0].image[1 * 1024 + 1] == 0x00777777);
  // The host changed the device while the guest slept: refused, everything undone.
  CHECK(d.suspend());
  rig.device.reg_ref(reg::kRegCapabilities) &= ~reg::kCapScreenObject2;
  CHECK(!d.resume() && d.failed_step() == DeviceStep::Changed && d.state() == VmwSvgaDevice::State::Stopped);
  CHECK(rig.left_as_found());
  d.stop();
  rig.svga.reset();
  CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
}

void test_resume_failure_undone() {
  Rig rig(svga3_gb_config());
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  CHECK(d.suspend());
  rig.arena.fail_after(0, true);   // no device memory for the OTables on the way back
  CHECK(!d.resume() && d.failed_step() == DeviceStep::CommandPath && d.state() == VmwSvgaDevice::State::Stopped);
  rig.arena.clear_failures();
  CHECK(rig.left_as_found());
  rig.svga.reset();
  CHECK(rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == 0);
}

// The overlay is offered on a FIFO with VIDEO and ESCAPE, its streams are stopped before the device is disabled, and it is offered again after resume.
void test_overlay() {
  {
    Rig rig(DeviceConfig{});
    CHECK(rig.svga->start() && rig.svga->overlay() == nullptr);   // (no VIDEO / ESCAPE)
    rig.svga->stop();
  }
  DeviceConfig c;
  c.fifo_capabilities |= reg::kFifoCapVideo | reg::kFifoCapEscape;
  Rig rig(c);
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  VmwSvgaOverlay* overlay = d.overlay();
  CHECK(overlay != nullptr);
  if (!overlay) return;
  OverlayStream s;
  s.format = reg::kOverlayFormatYuy2;
  s.width = s.src_width = s.dst_width = 32;
  s.height = s.src_height = s.dst_height = 16;
  s.data_offset = 8u << 20;
  CHECK(overlay->show(2, s) == OverlayStatus::Ok);
  CHECK(d.suspend() && d.overlay() == nullptr);
  const auto e = executed_with(rig.device, cmd::kEscape);
  // show (SET_REGS, FLUSH), then the stop before ENABLE | HIDE: SET_REGS {ENABLED 0}, FLUSH.
  CHECK(e.size() == 4 && e[2] == std::vector<uint32_t>({cmd::kEscape, 0, 16, reg::kEscapeVmwareVideoSetRegs, 2, reg::kVideoEnabled, 0}));
  CHECK(d.resume() && d.overlay() == overlay && overlay->shown_count() == 0 && overlay->show(2, s) == OverlayStatus::Ok);
  d.stop();
  CHECK(executed_with(rig.device, cmd::kEscape).size() == 8 && rig.left_as_found() && !rig.device.command_error);
}

void test_polling_and_refused_line() {
  DeviceConfig c = svga3_gb_config();
  Rig rig(c, true);
  rig.lines.refuse_attach = true;
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start() && !d.irq().delivered() && d.irq().supported());
  uint64_t f = 0;
  CHECK(d.fences()->emit(&f) == FenceEmitStatus::Ok && d.fences()->wait(f) == hardware::driver::FenceStatus::Done);
  d.stop();
  CHECK(rig.left_as_found());
}

#if !defined(VMWSVGA_NO_THREADS)
// Several threads at once, within the display's rule (one thread draws): one draws and presents, one emits and waits for fences, one moves the
// cursor and one reads the connectors, while the interrupt line delivers completions to the thread half.
void test_threads() {
  DeviceConfig c = svga3_gb_config();
  c.capabilities |= reg::kCapAlphaCursor;
  Rig rig(c, true);
  VmwSvgaDevice& d = *rig.svga;
  CHECK(d.start());
  VmwSvgaDisplay* display = d.display();
  VmwSvgaCursor* cursor = d.cursor();
  CHECK(cursor != nullptr);
  if (!cursor) return;
  std::vector<std::thread> threads;
  std::atomic<int> errors{0};
  threads.emplace_back([&] {
    for (int i = 0; i < 60; ++i) {
      display->fill_rect(static_cast<uint32_t>(i), 10, 4, 4, 0x00010000u * static_cast<uint32_t>(i + 1));
      display->present();
    }
  });
  threads.emplace_back([&] {
    for (int i = 0; i < 60; ++i) {
      uint64_t f = 0;
      if (d.fences()->emit(&f) != FenceEmitStatus::Ok || d.fences()->wait(f) != hardware::driver::FenceStatus::Done) ++errors;
    }
  });
  threads.emplace_back([&] {
    const std::vector<uint32_t> px(16 * 16, 0xFF00FF00u);
    if (cursor->define(ArrayView<const uint32_t>(px.data(), px.size()), 16, 16, 0, 0) != CursorStatus::Ok) ++errors;
    for (int i = 0; i < 60; ++i)
      if (cursor->move(i, i, true) != CursorStatus::Ok) ++errors;
  });
  threads.emplace_back([&] {
    for (int i = 0; i < 60; ++i) {
      hardware::ConnectorInfo ci;
      if (!display->connector_info(0, &ci) || !ci.connected) ++errors;
      (void)display->refresh_connectors();
    }
  });
  for (std::thread& t : threads) t.join();
  CHECK(errors.load() == 0 && display->present_errors() == 0);
  d.stop();
  CHECK(rig.left_as_found() && rig.device.object_errors.empty());
}
#endif

}  // namespace

int main() {
  test_svga2_screen_objects();
  test_svga3_screen_targets();
  test_svga3_3d_objects();
  test_qemu_legacy();
  test_start_failures();
  test_allocation_failures();
  test_suspend_resume_screen_targets();
  test_suspend_resume_screen_objects();
  test_resume_failure_undone();
  test_overlay();
  test_polling_and_refused_line();
#if !defined(VMWSVGA_NO_THREADS)
  test_threads();
#endif
  if (g_failed) {
    printf("VmwSvgaDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaDeviceTest: all passed\n");
  return 0;
}
