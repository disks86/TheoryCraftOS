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

// virtio-gpu bring-up (docs/Hardware/Virtual/VirtioGpu.md section 7) against tests/FakeVgpuDevice.hpp over both transports: the exact status
// sequence, feature negotiation, queue setup, capsets, EDID and display information, configuration-change events, every failure step,
// allocation failure at every index, timeouts, suspend and resume, and completion from several threads.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransport.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Fake = FakeVgpuDevice;
constexpr uint32_t kLine = 47;

std::vector<uint8_t> make_edid(uint8_t seed, size_t bytes) {
  std::vector<uint8_t> e(bytes);
  for (size_t i = 0; i < bytes; ++i) e[i] = static_cast<uint8_t>(seed + i);
  return e;
}

// One machine: memory, the device model, time, interrupt lines, and the unit's MMIO transport over the model's window.
struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  Rig() {
    fake.raise = [this] { (void)lines.raise(kLine); };
  }
  VgpuDevice::Settings settings(bool line = true) {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    s.has_line = line;
    s.line = kLine;
    s.level = true;
    s.active_high = true;
    return s;
  }
};

bool no_violations(Fake& fake) {
  const std::vector<std::string> v = fake.violations();
  for (const std::string& s : v) printf("  device model: %s\n", s.c_str());
  return v.empty();
}

// Status values written, in order.
std::vector<uint64_t> status_writes(Fake& fake) {
  std::vector<uint64_t> out;
  for (const Fake::Access& a : fake.accesses())
    if (a.write && a.window == "mmio" && a.offset == 0x070) out.push_back(a.value);
  return out;
}

void test_probe() {
  {
    Rig rig;
    CHECK(rig.mmio.probe() == VgpuMmioTransport::Probe::Ok);
    CHECK(rig.mmio.version() == 2);
  }
  {
    Rig rig;
    rig.fake.mmio_version = 3;   // the virtio 1.2+ version is accepted too
    CHECK(rig.mmio.probe() == VgpuMmioTransport::Probe::Ok);
  }
  {
    Rig rig;
    rig.fake.mmio_version = 1;
    CHECK(rig.mmio.probe() == VgpuMmioTransport::Probe::LegacyVersion);
  }
  {
    Rig rig;
    rig.fake.mmio_version = 7;
    CHECK(rig.mmio.probe() == VgpuMmioTransport::Probe::BadVersion);
  }
  {
    Rig rig;
    rig.fake.device_id = 1;   // a network card: not ours, and nothing written
    CHECK(rig.mmio.probe() == VgpuMmioTransport::Probe::NotGpu);
    bool wrote = false;
    for (const Fake::Access& a : rig.fake.accesses()) wrote |= a.write;
    CHECK(!wrote);
  }
  {
    Rig rig;
    rig.fake.device_id = 0;   // an empty slot
    CHECK(rig.mmio.probe() == VgpuMmioTransport::Probe::NotGpu);
  }
  {
    Rig rig;
    rig.fake.dead = true;
    const VgpuMmioTransport::Probe p = rig.mmio.probe();
    CHECK(p == VgpuMmioTransport::Probe::Dead || p == VgpuMmioTransport::Probe::BadMagic);
  }
}

void test_bring_up_mmio() {
  Rig rig;
  rig.fake.offered = Fake::kVersion1 | Fake::kEdid | Fake::kVirgl | Fake::kUuid | Fake::kBlob | Fake::kContextInit | Fake::kAccessPlatform |
                     (1ull << 34) /* a bit the unit does not know */;
  rig.fake.scanouts[0].edid = make_edid(0x10, 128);
  rig.fake.capsets.push_back({1, 1, std::vector<uint8_t>(308)});
  rig.fake.capsets.push_back({2, 2, std::vector<uint8_t>(1404)});
  rig.fake.capsets.push_back({4, 0, std::vector<uint8_t>(160)});
  CHECK(rig.mmio.probe() == VgpuMmioTransport::Probe::Ok);
  VgpuDevice device(rig.mmio, rig.settings());
  CHECK(device.start());
  CHECK(device.running());
  CHECK(device.failed_step() == VgpuDevice::Step::None);
  // Section 7: reset, ACK, ACK|DRIVER, +FEATURES_OK, +DRIVER_OK; nothing else.
  const std::vector<uint64_t> status = status_writes(rig.fake);
  CHECK((status == std::vector<uint64_t>{0, 1, 3, 11, 15}));
  CHECK(rig.fake.status() == 15);
  // Features: the known ones, never the unknown bit 34.
  CHECK(rig.fake.accepted() == (Fake::kVersion1 | Fake::kEdid | Fake::kVirgl | Fake::kUuid | Fake::kBlob | Fake::kContextInit | Fake::kAccessPlatform));
  CHECK(device.has(feature::kVirgl) && device.has(feature::kResourceBlob) && !device.has(feature::kBlobAlignment));
  CHECK(rig.fake.queue_ready(0) && rig.fake.queue_ready(1));
  CHECK(rig.fake.queue_size(0) == 256 && rig.fake.queue_size(1) == 16);
  CHECK(device.interrupts_attached());
  CHECK(rig.lines.attached(kLine) == 1);
  // Capsets read one by one, then EDID, then the display information.
  const std::vector<uint32_t> types = rig.fake.command_types();
  CHECK((types == std::vector<uint32_t>{wire::kCmdGetCapsetInfo, wire::kCmdGetCapsetInfo, wire::kCmdGetCapsetInfo, wire::kCmdGetEdid,
                                        wire::kCmdGetDisplayInfo}));
  CHECK(device.capset_count() == 3);
  VgpuCapsetInfo info;
  CHECK(device.capset(1, &info) && info.id == 2 && info.max_version == 2 && info.max_size == 1404);
  CHECK(!device.capset(3, &info));
  CHECK(device.capset_mask() == ((1ull << 1) | (1ull << 2) | (1ull << 4)));
  CHECK(device.scanout_count() == 1);
  VgpuScanout s;
  CHECK(device.scanout(0, &s));
  CHECK(s.enabled && s.width == 1280 && s.height == 800);
  CHECK(s.edid_bytes == 128 && s.edid[0] == 0x10 && s.edid[127] == static_cast<uint8_t>(0x10 + 127));
  CHECK(!device.scanout(1, &s));
  // Status reads are never written back with bits cleared; the model saw no misuse.
  CHECK(no_violations(rig.fake));
  CHECK(rig.memory.live_device_allocations() > 0);
  device.stop();
  CHECK(!device.running());
  CHECK(rig.fake.status() == 0);
  CHECK(rig.lines.attached(kLine) == 0);
  CHECK(rig.memory.live_device_allocations() == 0);
  device.stop();   // twice is harmless
  CHECK(rig.fake.resets() == 2);
}

void test_features() {
  {
    Rig rig;
    rig.fake.offered = Fake::kEdid;   // no VERSION_1: a legacy-only device is refused
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(!device.start());
    CHECK(device.failed_step() == VgpuDevice::Step::NoVersion1);
    CHECK(rig.fake.status() == 0);
    CHECK(rig.memory.live_device_allocations() == 0);
  }
  {
    Rig rig;
    rig.fake.refuse_features_ok = true;
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(!device.start());
    CHECK(device.failed_step() == VgpuDevice::Step::FeaturesRefused);
    CHECK(rig.fake.status() == 0);
    CHECK(rig.fake.commands().empty());
  }
  {
    // EDID without scanouts is treated as not negotiated; no GET_EDID, no GET_DISPLAY_INFO.
    Rig rig;
    rig.fake.num_scanouts = 0;
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(!device.has(feature::kEdid));
    CHECK(rig.fake.commands().empty());
    CHECK(device.scanout_count() == 0);
    device.stop();
  }
  {
    // BLOB_ALIGNMENT negotiated: blob_alignment read from the configuration.
    Rig rig;
    rig.fake.offered |= Fake::kBlobAlignment | Fake::kBlob;
    rig.fake.blob_alignment = 0x10000;
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(device.blob_alignment() == 0x10000);
    device.stop();
  }
  {
    // The host-visible region is found through the MMIO shared-memory registers.
    Rig rig;
    rig.fake.shm_base = 0x1'0000'0000ull;
    rig.fake.shm_length = 0x4000'0000ull;
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    VgpuSharedMemory window;
    CHECK(device.host_visible(&window) && window.base == 0x1'0000'0000ull && window.length == 0x4000'0000ull);
    device.stop();
  }
  {
    Rig rig;   // no region: all-ones length means absent
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    VgpuSharedMemory window;
    CHECK(!device.host_visible(&window));
    device.stop();
  }
}

void test_reset_waits() {
  {
    Rig rig;
    rig.fake.reset_reads = 20;   // the reset takes a while: the unit waits for status 0
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    device.stop();
  }
  {
    Rig rig;
    rig.fake.reset_stuck = true;
    VgpuDevice device(rig.mmio, rig.settings());
    const uint64_t before = rig.time.now_us();
    CHECK(!device.start());
    CHECK(device.failed_step() == VgpuDevice::Step::Reset);
    const uint64_t waited = rig.time.now_us() - before;
    CHECK(waited >= VgpuTransport::kResetTimeoutUs && waited < VgpuTransport::kResetTimeoutUs + 10'000);
    CHECK(rig.fake.commands().empty());
  }
}

void test_capsets() {
  {
    // An entry with id 0 discards every capset (section 16): the device starts with none.
    Rig rig;
    rig.fake.capsets.push_back({1, 1, std::vector<uint8_t>(308)});
    rig.fake.capsets.push_back({0, 1, std::vector<uint8_t>(16)});
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(device.capset_count() == 0 && device.capset_mask() == 0);
    device.stop();
  }
  {
    Rig rig;
    rig.fake.capsets.push_back({64, 1, std::vector<uint8_t>(16)});   // beyond the 64-bit mask
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(device.capset_count() == 0);
    device.stop();
  }
  {
    // num_capsets claims more than the device answers: the error response discards them all.
    Rig rig;
    rig.fake.capsets.push_back({1, 1, std::vector<uint8_t>(308)});
    rig.fake.num_capsets_override = 2;
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(device.capset_count() == 0);
    CHECK(device.control().error_responses() == 1);
    CHECK(device.control().last_error_type() == wire::kRespErrInvalidParameter);
    device.stop();
  }
  {
    // A huge num_capsets is clamped to kMaxCapsets queries at most.
    Rig rig;
    for (uint32_t i = 0; i < 70; ++i) rig.fake.capsets.push_back({1 + (i % 63), 1, std::vector<uint8_t>(8)});
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(rig.fake.count(wire::kCmdGetCapsetInfo) == VgpuDevice::kMaxCapsets);
    device.stop();
  }
}

void test_display() {
  {
    // Several scanouts, the second disabled, EDID larger than 1024 claimed: only 1024 kept.
    Rig rig;
    rig.fake.num_scanouts = 3;
    rig.fake.scanouts[1].enabled = false;
    rig.fake.scanouts[2].enabled = true;
    rig.fake.scanouts[2].width = 640;
    rig.fake.scanouts[2].height = 480;
    rig.fake.scanouts[2].edid = make_edid(1, 1024);
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(device.scanout_count() == 3);
    VgpuScanout s;
    CHECK(device.scanout(1, &s) && !s.enabled && s.width == 0);
    CHECK(device.scanout(2, &s) && s.enabled && s.width == 640 && s.height == 480 && s.edid_bytes == 1024);
    CHECK(rig.fake.count(wire::kCmdGetEdid) == 3);
    device.stop();
  }
  {
    // num_scanouts above 16 is clamped.
    Rig rig;
    rig.fake.num_scanouts = 40;
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(device.scanout_count() == VgpuDevice::kMaxScanouts);
    device.stop();
  }
  {
    // GET_DISPLAY_INFO never answered: start fails after 5 s and the device is reset.
    Rig rig;
    rig.fake.drop = true;
    VgpuDevice device(rig.mmio, rig.settings(false));
    CHECK(!device.start());
    CHECK(device.failed_step() == VgpuDevice::Step::DisplayInfo);
    CHECK(rig.fake.status() == 0);
    CHECK(rig.memory.live_device_allocations() == 0);
  }
  {
    // Section 14: a display change raises the configuration interrupt; the unit reads events_read, asks again, clears the bit.
    Rig rig;
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    const uint32_t generation = device.display_generation();
    rig.fake.scanouts[0].width = 1920;
    rig.fake.scanouts[0].height = 1080;
    rig.fake.display_event();
    for (int i = 0; i < 1000 && device.display_generation() == generation; ++i) {
      device.poll();
      std::this_thread::yield();
    }
    for (int i = 0; i < 1000 && rig.fake.events_read() != 0; ++i) std::this_thread::yield();
    CHECK(device.display_generation() != generation);
    VgpuScanout s;
    CHECK(device.scanout(0, &s) && s.width == 1920 && s.height == 1080);
    CHECK(rig.fake.events_read() == 0 && rig.fake.events_cleared() == 1);
    CHECK(device.config_events() >= 1);
    device.stop();
  }
  {
    // Without an interrupt line (refused), the same event is found by polling.
    Rig rig;
    rig.lines.refuse_attach = true;
    VgpuDevice device(rig.mmio, rig.settings());
    CHECK(device.start());
    CHECK(!device.interrupts_attached());
    const uint32_t generation = device.display_generation();
    rig.fake.scanouts[0].width = 800;
    rig.fake.display_event();
    device.poll();
    for (int i = 0; i < 1000 && device.display_generation() == generation; ++i) {
      device.poll();
      std::this_thread::yield();
    }
    VgpuScanout s;
    CHECK(device.scanout(0, &s) && s.width == 800);
    CHECK(device.refresh_display());
    device.stop();
    CHECK(!device.refresh_display());
  }
}

void test_allocation_failures() {
  // Allocation failure at every index: start fails cleanly (status 0, no memory kept); once there is enough, it starts.
  bool started = false;
  for (uint32_t n = 0; n < 64 && !started; ++n) {
    Rig rig;
    rig.memory.fail_after(n);
    VgpuDevice device(rig.mmio, rig.settings());
    if (device.start()) {
      started = true;
      device.stop();
      CHECK(rig.memory.live_device_allocations() == 0);
      break;
    }
    CHECK(device.failed_step() == VgpuDevice::Step::Queues);
    CHECK(rig.fake.status() == 0);
    CHECK(rig.memory.live_device_allocations() == 0);
    CHECK(rig.lines.attached(kLine) == 0);
  }
  CHECK(started);
}

void test_suspend_resume() {
  Rig rig;
  rig.fake.capsets.push_back({1, 1, std::vector<uint8_t>(308)});
  VgpuDevice device(rig.mmio, rig.settings());
  CHECK(device.start());
  CHECK(device.suspend());
  CHECK(device.suspended() && !device.running());
  CHECK(rig.fake.status() == 0);
  CHECK(rig.memory.live_device_allocations() == 0);
  CHECK(!device.suspend());
  CHECK(device.resume());
  CHECK(device.running() && !device.suspended());
  CHECK(rig.fake.status() == 15);
  CHECK(device.capset_count() == 1);
  // A queue that does not drain within 5 s keeps the device running.
  rig.fake.auto_answer = false;
  VgpuCommandBuffer<wire::CtrlHdr::kBytes> command(wire::kCmdGetDisplayInfo);
  VgpuRequest request;
  request.command = command.view();
  request.response_bytes = wire::RespDisplayInfo::kBytes;
  VgpuStatus status = VgpuStatus::Ok;
  request.fence = true;
  const uint64_t fence = device.control().submit_async(request, &status);
  CHECK(fence != 0 && status == VgpuStatus::Ok);
  CHECK(!device.suspend());
  CHECK(device.running());
  rig.fake.answer_pending();
  for (int i = 0; i < 1000 && !device.control().fence_done(fence); ++i) device.poll();
  CHECK(device.control().fence_done(fence));
  CHECK(device.suspend());
  device.stop();
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_threads() {
  // Several threads issue display queries while the device raises the line from their notifications; every one is answered.
  Rig rig;
  rig.fake.num_scanouts = 2;
  VgpuDevice device(rig.mmio, rig.settings());
  CHECK(device.start());
  std::vector<std::thread> threads;
  int ok[4] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 50; ++i) ok[t] += device.refresh_display();
    });
  }
  for (std::thread& t : threads) t.join();
  for (int t = 0; t < 4; ++t) CHECK(ok[t] == 50);
  CHECK(device.control().busy_slots() == 0);
  CHECK(no_violations(rig.fake));
  device.stop();
  CHECK(rig.memory.live_device_allocations() == 0);
}

// The same bring-up over the modern PCI transport.
void test_pci() {
  {
    Rig rig;
    rig.fake.capsets.push_back({1, 1, std::vector<uint8_t>(308)});
    driver::DriverServices services;
    services.allocator = &rig.memory;
    services.time = &rig.time;
    services.pci = &rig.fake.pci();
    services.register_spaces = &rig.fake.spaces();
    VgpuPciTransport pci(services, rig.fake.pci_info());
    CHECK(pci.open() == VgpuPciTransport::Open::Ok);
    CHECK(pci.num_queues() == 2);
    VgpuDevice device(pci, rig.settings(false));
    CHECK(device.start());
    CHECK(rig.fake.status() == 15);
    CHECK(rig.fake.queue_ready(0) && rig.fake.queue_ready(1));
    CHECK(device.capset_count() == 1);
    VgpuScanout s;
    CHECK(device.scanout(0, &s) && s.width == 1280);
    CHECK(no_violations(rig.fake));
    device.stop();
    CHECK(rig.fake.status() == 0);
    CHECK(rig.memory.live_device_allocations() == 0);
  }
  {
    // A notify multiplier of 0: every queue notifies at the start of the area.
    Rig rig;
    rig.fake.notify_multiplier = 0;
    driver::DriverServices services;
    services.allocator = &rig.memory;
    services.time = &rig.time;
    services.pci = &rig.fake.pci();
    services.register_spaces = &rig.fake.spaces();
    VgpuPciTransport pci(services, rig.fake.pci_info());
    CHECK(pci.open() == VgpuPciTransport::Open::Ok);
    VgpuDevice device(pci, rig.settings(false));
    CHECK(device.start());
    CHECK(no_violations(rig.fake));
    device.stop();
  }
  {
    Rig rig;
    rig.fake.pci_capabilities = false;
    driver::DriverServices services;
    services.allocator = &rig.memory;
    services.time = &rig.time;
    services.pci = &rig.fake.pci();
    services.register_spaces = &rig.fake.spaces();
    VgpuPciTransport pci(services, rig.fake.pci_info());
    CHECK(pci.open() == VgpuPciTransport::Open::NoCapabilities);
  }
  {
    Rig rig;
    rig.fake.pci_omit_notify = true;
    driver::DriverServices services;
    services.allocator = &rig.memory;
    services.time = &rig.time;
    services.pci = &rig.fake.pci();
    services.register_spaces = &rig.fake.spaces();
    VgpuPciTransport pci(services, rig.fake.pci_info());
    CHECK(pci.open() == VgpuPciTransport::Open::MissingNotify);
  }
  {
    Rig rig;
    rig.fake.pci_common_length = 0x10000;   // beyond BAR 4's 16 KiB
    driver::DriverServices services;
    services.allocator = &rig.memory;
    services.time = &rig.time;
    services.pci = &rig.fake.pci();
    services.register_spaces = &rig.fake.spaces();
    VgpuPciTransport pci(services, rig.fake.pci_info());
    CHECK(pci.open() == VgpuPciTransport::Open::OutsideBar);
  }
  {
    Rig rig;
    rig.fake.pci_common_length = 0x20;   // too short for the queue fields
    driver::DriverServices services;
    services.allocator = &rig.memory;
    services.time = &rig.time;
    services.pci = &rig.fake.pci();
    services.register_spaces = &rig.fake.spaces();
    VgpuPciTransport pci(services, rig.fake.pci_info());
    CHECK(pci.open() == VgpuPciTransport::Open::BadCapability);
  }
  {
    // The shared memory capability (id 1) in the 64-bit BAR 2.
    Rig rig;
    rig.fake.pci_shm = true;
    rig.fake.pci_shm_offset = 0x10'0000;
    rig.fake.pci_shm_length = 0x100'0000;
    driver::DriverServices services;
    services.allocator = &rig.memory;
    services.time = &rig.time;
    services.pci = &rig.fake.pci();
    services.register_spaces = &rig.fake.spaces();
    VgpuPciTransport pci(services, rig.fake.pci_info());
    CHECK(pci.open() == VgpuPciTransport::Open::Ok);
    VgpuSharedMemory window;
    CHECK(pci.shared_memory(1, &window));
    CHECK(window.base == Fake::kBar2 + 0x10'0000 && window.length == 0x100'0000);
    CHECK(!pci.shared_memory(2, &window));
    CHECK(no_violations(rig.fake));
  }
  {
    // A shared memory region that runs past its BAR is skipped, not trusted.
    Rig rig;
    rig.fake.pci_shm = true;
    rig.fake.pci_shm_offset = Fake::kBar2Bytes - 0x1000;
    rig.fake.pci_shm_length = 0x2000;
    driver::DriverServices services;
    services.allocator = &rig.memory;
    services.time = &rig.time;
    services.pci = &rig.fake.pci();
    services.register_spaces = &rig.fake.spaces();
    VgpuPciTransport pci(services, rig.fake.pci_info());
    CHECK(pci.open() == VgpuPciTransport::Open::Ok);
    VgpuSharedMemory window;
    CHECK(!pci.shared_memory(1, &window));
  }
}

}  // namespace

int main() {
  test_probe();
  test_bring_up_mmio();
  test_features();
  test_reset_waits();
  test_capsets();
  test_display();
  test_allocation_failures();
  test_suspend_resume();
  test_threads();
  test_pci();
  if (g_failed) {
    printf("VgpuDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuDeviceTest: all passed\n");
  return 0;
}
