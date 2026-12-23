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

// Host test of the A4xx buffer objects (AdrenoA4xxBufferObjects; docs/Hardware/Qualcomm/AdrenoA4xx.md 9, 10, 17) on the GPU model of
// FakeAdrenoA4xxGpu.hpp, with real threads (tests/HostThreads.cpp): GEM_NEW sizes and refusals, handles (stale handles after a slot is reused),
// GEM_INFO, submit with command buffers at offsets in the ring's indirect-buffer packets, every validation refusal leaving the ring untouched, the
// relocation arithmetic (shifts both ways, OR bits, offsets) applied only once the whole submit is valid, implicit fences per buffer (read and write),
// CPU_PREP with NOSYNC / timeouts / BOOST, CLOSE of a buffer still in use (freed when the GPU is done), errors passed through from the GPU, out of
// memory at every allocation, destruction waiting for the GPU, and four threads creating, submitting, waiting and closing at once.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBufferObjects.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIrq = 33 + 32;
constexpr uint8_t kIndirectBufferPfe = 0x3f;

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 1; i < dwords; ++i)
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>((seed + i * 0x01010101u) >> (8 * k));
  return out;
}
const std::vector<uint8_t>& pm4_file() {
  static const std::vector<uint8_t> file = firmware_file(64, 0x1000);
  return file;
}
const std::vector<uint8_t>& pfp_file() {
  static const std::vector<uint8_t> file = firmware_file(48, 0x2000);
  return file;
}

uint32_t dword(ByteView v, uint64_t offset) {
  return uint32_t{v[offset]} | (uint32_t{v[offset + 1]} << 8) | (uint32_t{v[offset + 2]} << 16) | (uint32_t{v[offset + 3]} << 24);
}
// Type-2 fillers, which the model accepts as a command stream.
void fill_nops(ByteView v) {
  for (uint64_t i = 0; i + 4 <= v.size(); i += 4)
    for (uint32_t k = 0; k < 4; ++k) v[i + k] = k == 3 ? 0x80 : 0;
}

struct Rig {
  explicit Rig(uint32_t chip_id = 0x04020000) : res(log), regs("a4xx", 0x40000), gpu(regs, &arena, nullptr, kIrq) {
    device = FakePlatformBus::make("gpu@fdb00000", "qcom,adreno-420.0");
    FakePlatformBus::add_range(device, "kgsl_3d0_reg_memory", 0xfdb00000, 0x40000);
    for (const char* c : {"core_clk", "iface_clk", "rbbmtimer_clk"}) FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Clock, c, 1);
    images[0] = {StringView("qcom/a420_pm4.fw"), ConstByteView(pm4_file().data(), pm4_file().size())};
    images[1] = {StringView("qcom/a420_pfp.fw"), ConstByteView(pfp_file().data(), pfp_file().size())};
    config.allocator = &arena;
    config.time = &time;
    config.registers = &regs;
    config.resources = &res;
    config.firmware = &firmware;
    config.interrupts = &lines;
    config.device = &device;
    config.chip = find_chip(chip_id);
    config.threads = false;
    lines.refuse_attach = true;
  }
  std::vector<FakeAdrenoA4xxGpu::Packet> ring_calls() {
    std::vector<FakeAdrenoA4xxGpu::Packet> out;
    for (const FakeAdrenoA4xxGpu::Packet& p : gpu.packets_copy())
      if (!p.from_ib && p.type == 3 && p.opcode == kIndirectBufferPfe) out.push_back(p);
    return out;
  }

  DmaArena arena;
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl res;
  FakeInterruptLines lines;
  RegisterModel regs;
  FakeAdrenoA4xxGpu gpu;
  driver::PlatformDevice device;
  driver::MemoryFirmwareSource::Image images[2];
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2)};
  AdrenoA4xxGpu::Config config;
  AdrenoA4xxGpu dev;
};

BoSubmit one_command(const BoSubmitBuffer* list, uint64_t count, const BoCommand* command, uint64_t commands = 1) {
  BoSubmit s;
  s.buffers = ArrayView<const BoSubmitBuffer>(list, count);
  s.commands = ArrayView<const BoCommand>(command, commands);
  return s;
}

void test_create_info_close() {
  Rig rig;
  {
    AdrenoA4xxBufferObjects objects(rig.dev, rig.arena);
    uint32_t h = 0;
    CHECK(objects.create(4096, BoCache::WriteCombined, &h) == BoError::Stopped);   // (the GPU is not started)
  }
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  const uint64_t base_allocations = rig.arena.live_device_allocations();
  {
    AdrenoA4xxBufferObjects objects(rig.dev, rig.arena);
    uint32_t a = 0, b = 0, c = 0;
    CHECK(objects.create(0, BoCache::WriteCombined, &a) == BoError::Invalid);
    CHECK(objects.create(kGpuVaEnd, BoCache::WriteCombined, &a) == BoError::Invalid);
    CHECK(objects.create(16, static_cast<BoCache>(2), &a) == BoError::Invalid);
    CHECK(objects.create(1, BoCache::WriteCombined, &a) == BoError::None);
    CHECK(objects.create(4097, BoCache::Cached, &b) == BoError::None);
    CHECK(a != 0 && b != 0 && a != b && objects.live() == 2);
    BoInfo ia, ib;
    CHECK(objects.info(a, &ia) == BoError::None && ia.bytes == 4096 && ia.cache == BoCache::WriteCombined && ia.gpu != 0 && (ia.gpu & 4095) == 0);
    CHECK(objects.info(b, &ib) == BoError::None && ib.bytes == 8192 && ib.cache == BoCache::Cached && ib.gpu != ia.gpu);
    CHECK(ia.last_read_fence == 0 && ia.last_write_fence == 0);
    ByteView view = objects.cpu_view(b);
    CHECK(view.size() == 8192);
    bool zero = true;
    for (const uint8_t byte : view) zero &= byte == 0;
    CHECK(zero);
    // Bad handles.
    CHECK(objects.info(0, &ia) == BoError::NoEntry && objects.info(0xFFFFFFFFu, &ia) == BoError::NoEntry && objects.info(a + 7, &ia) == BoError::NoEntry);
    CHECK(objects.cpu_view(0).empty() && objects.cpu_fini(0) == BoError::NoEntry && objects.cpu_prep(0, kPrepRead, 0) == BoError::NoEntry);
    // Close, then the slot is reused: the old handle stays dead.
    CHECK(objects.close(a) == BoError::None && objects.close(a) == BoError::NoEntry && objects.live() == 1);
    CHECK(objects.create(4096, BoCache::WriteCombined, &c) == BoError::None && c != a && (c & 0xFFFFF) == (a & 0xFFFFF));
    CHECK(objects.info(a, &ia) == BoError::NoEntry && objects.info(c, &ia) == BoError::None);
    // Idle buffers: prep and fini need no wait.
    CHECK(objects.cpu_prep(b, kPrepRead, 0) == BoError::None && objects.cpu_prep(b, kPrepWrite | kPrepNoSync, 0) == BoError::None);
    CHECK(objects.cpu_prep(b, 0x10, 0) == BoError::Invalid && objects.cpu_fini(b) == BoError::None);
    CHECK(StringView(bo_error_name(BoError::Busy)).equals("busy"));
  }
  CHECK(rig.arena.live_device_allocations() == base_allocations);
  rig.dev.stop();
}

void test_submit_and_relocations() {
  Rig rig;
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  AdrenoA4xxBufferObjects objects(rig.dev, rig.arena);
  uint32_t cmd = 0, target = 0, other = 0;
  CHECK(objects.create(8192, BoCache::Cached, &cmd) == BoError::None);
  CHECK(objects.create(4096, BoCache::WriteCombined, &target) == BoError::None);
  CHECK(objects.create(4096, BoCache::WriteCombined, &other) == BoError::None);
  fill_nops(objects.cpu_view(cmd));
  CHECK(objects.cpu_fini(cmd) == BoError::None);
  BoInfo ci, ti;
  CHECK(objects.info(cmd, &ci) == BoError::None && objects.info(target, &ti) == BoError::None);
  // Two commands at offsets in the same buffer, relocations outside the commands.
  const BoRelocation relocs[] = {
      {4096, 0, 0, 1, 0x10},          // target + 0x10
      {4100, 0, -2, 1, 0},            // target >> 2
      {4104, 0x3, 4, 1, 0x20},        // ((target + 0x20) << 4) | 3, low 32 bits
      {4108, 0x80000000u, 0, 0, 0},   // the command buffer itself, with a high bit
      {4112, 0, 32, 1, 0},            // shifted out entirely: 0
  };
  const BoSubmitBuffer list[] = {{cmd, kBoRead}, {target, kBoWrite}, {other, 0}};
  const BoCommand commands[] = {{CommandBufferType::Buffer, 0, 64, 64, ArrayView<const BoRelocation>(relocs, 5)},
                                {CommandBufferType::Buffer, 0, 256, 32, {}}};
  const uint64_t before = rig.ring_calls().size();
  uint64_t fence = 0;
  CHECK(objects.submit(one_command(list, 3, commands, 2), &fence) == BoError::None && fence != 0);
  const std::vector<FakeAdrenoA4xxGpu::Packet> calls = rig.ring_calls();
  CHECK(calls.size() >= before + 2);
  if (calls.size() >= before + 2) {
    const FakeAdrenoA4xxGpu::Packet& first = calls[calls.size() - 2];
    const FakeAdrenoA4xxGpu::Packet& second = calls[calls.size() - 1];
    CHECK(first.payload.size() == 2 && first.payload[0] == ci.gpu + 64 && first.payload[1] == 16);
    CHECK(second.payload.size() == 2 && second.payload[0] == ci.gpu + 256 && second.payload[1] == 8);
  }
  const ByteView v = objects.cpu_view(cmd);
  CHECK(dword(v, 4096) == ti.gpu + 0x10);
  CHECK(dword(v, 4100) == ti.gpu >> 2);
  CHECK(dword(v, 4104) == (static_cast<uint32_t>((uint64_t{ti.gpu} + 0x20) << 4) | 3));
  CHECK(dword(v, 4108) == (ci.gpu | 0x80000000u));
  CHECK(dword(v, 4112) == 0);
  CHECK(rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  // Implicit fences: a read, a write, and no flags (a read).
  BoInfo info;
  CHECK(objects.info(cmd, &info) == BoError::None && info.last_read_fence == fence && info.last_write_fence == 0);
  CHECK(objects.info(target, &info) == BoError::None && info.last_write_fence == fence && info.last_read_fence == 0);
  CHECK(objects.info(other, &info) == BoError::None && info.last_read_fence == fence);
  // A context-restore buffer is called for a new context only.
  const BoCommand restore[] = {{CommandBufferType::ContextRestore, 0, 0, 16, {}}, {CommandBufferType::Buffer, 0, 128, 16, {}}};
  BoSubmit s = one_command(list, 1, restore, 2);
  s.context = 7;
  uint64_t f2 = 0, f3 = 0;
  uint64_t calls_before = rig.ring_calls().size();
  CHECK(objects.submit(s, &f2) == BoError::None && rig.ring_calls().size() == calls_before + 2);
  calls_before = rig.ring_calls().size();
  CHECK(objects.submit(s, &f3) == BoError::None && rig.ring_calls().size() == calls_before + 1 && f3 > f2);
  CHECK(rig.dev.wait(f3, 1'000'000) == driver::FenceStatus::Done);
  rig.dev.stop();
  // The GPU's own refusals come through.
  CHECK(objects.submit(one_command(list, 3, commands, 1), &fence) == BoError::Stopped);
}

void test_submit_refusals() {
  Rig rig;
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  AdrenoA4xxBufferObjects objects(rig.dev, rig.arena);
  uint32_t cmd = 0, target = 0;
  CHECK(objects.create(8192, BoCache::WriteCombined, &cmd) == BoError::None);
  CHECK(objects.create(4096, BoCache::WriteCombined, &target) == BoError::None);
  fill_nops(objects.cpu_view(cmd));
  const BoSubmitBuffer list[] = {{cmd, kBoRead}, {target, kBoWrite}};
  const uint64_t submits = rig.dev.statistics().submits;
  uint64_t fence = 0;
  auto refused = [&](const BoSubmit& s) { return objects.submit(s, &fence) == BoError::Invalid && rig.dev.statistics().submits == submits; };
  const BoCommand good{CommandBufferType::Buffer, 0, 0, 64, {}};
  // The lists.
  std::vector<BoSubmitBuffer> many(kMaxSubmitBuffers + 1, BoSubmitBuffer{cmd, kBoRead});
  CHECK(refused(one_command(many.data(), many.size(), &good)));
  CHECK(refused(one_command(list, 2, &good, 0)));
  std::vector<BoCommand> seventeen(kMaxCommandBuffers + 1, good);
  CHECK(refused(one_command(list, 2, seventeen.data(), seventeen.size())));
  const BoSubmitBuffer dump[] = {{cmd, kBoRead | 0x4}};
  CHECK(refused(one_command(dump, 1, &good)));
  const BoSubmitBuffer unknown[] = {{cmd, kBoRead}, {0x00F00003u, kBoRead}};
  CHECK(refused(one_command(unknown, 2, &good)));
  const BoSubmitBuffer twice[] = {{cmd, kBoRead}, {target, kBoWrite}, {cmd, kBoWrite}};
  CHECK(refused(one_command(twice, 3, &good)));
  // The commands.
  const BoCommand bad_commands[] = {
      {static_cast<CommandBufferType>(0), 0, 0, 64, {}}, {static_cast<CommandBufferType>(4), 0, 0, 64, {}},
      {CommandBufferType::Buffer, 2, 0, 64, {}},        {CommandBufferType::Buffer, 0, 2, 64, {}},
      {CommandBufferType::Buffer, 0, 0, 62, {}},        {CommandBufferType::Buffer, 0, 0, 0, {}},
      {CommandBufferType::Buffer, 0, 8192 - 60, 64, {}}, {CommandBufferType::Buffer, 0, 8196, 4, {}},
  };
  for (const BoCommand& c : bad_commands) CHECK(refused(one_command(list, 2, &c)));
  // The relocations: alignment, the end of the buffer, the index, the shift, the address overflow.
  const BoRelocation bad_relocs[] = {{2, 0, 0, 1, 0}, {8192 - 2, 0, 0, 1, 0}, {8192, 0, 0, 1, 0}, {0, 0, 0, 2, 0},
                                     {0, 0, 64, 1, 0}, {0, 0, -64, 1, 0},    {0, 0, 0, 1, UINT64_MAX}};
  for (const BoRelocation& r : bad_relocs) {
    const BoCommand c{CommandBufferType::Buffer, 0, 0, 64, ArrayView<const BoRelocation>(&r, 1)};
    CHECK(refused(one_command(list, 2, &c)));
  }
  // A bad relocation in the second command: the first command's relocation is not applied either.
  const BoRelocation fine{4096, 0, 0, 1, 0}, broken{4097, 0, 0, 1, 0};
  const BoCommand pair[] = {{CommandBufferType::Buffer, 0, 0, 64, ArrayView<const BoRelocation>(&fine, 1)},
                            {CommandBufferType::Buffer, 0, 0, 64, ArrayView<const BoRelocation>(&broken, 1)}};
  CHECK(refused(one_command(list, 2, pair, 2)) && dword(objects.cpu_view(cmd), 4096) == 0x80000000u);
  // The last dword of the buffer is a valid relocation place; the command may end exactly at the end.
  const BoRelocation last{8192 - 4, 0, 0, 1, 0};
  const BoCommand at_end{CommandBufferType::Buffer, 0, 8192 - 64, 64, ArrayView<const BoRelocation>(&last, 1)};
  fill_nops(objects.cpu_view(cmd));
  CHECK(objects.submit(one_command(list, 2, &at_end), &fence) == BoError::None);
  rig.dev.stop();
}

void test_prep_busy_close_and_boost() {
  Rig rig(0x04030002);   // A430: frequency scaling with five points
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  const uint64_t base_allocations = rig.arena.live_device_allocations();
  {
    AdrenoA4xxBufferObjects objects(rig.dev, rig.arena);
    uint32_t cmd = 0, written = 0, read = 0;
    CHECK(objects.create(4096, BoCache::Cached, &cmd) == BoError::None);
    CHECK(objects.create(4096, BoCache::Cached, &written) == BoError::None);
    CHECK(objects.create(4096, BoCache::WriteCombined, &read) == BoError::None);
    fill_nops(objects.cpu_view(cmd));
    CHECK(objects.cpu_fini(cmd) == BoError::None);
    // The fence of this submit is lost: the GPU looks hung until the hang check resets it.
    rig.gpu.drop_fences = 1;
    const BoSubmitBuffer list[] = {{cmd, kBoRead}, {written, kBoWrite}, {read, kBoRead}};
    const BoCommand command{CommandBufferType::Buffer, 0, 0, 64, {}};
    uint64_t fence = 0;
    CHECK(objects.submit(one_command(list, 3, &command), &fence) == BoError::None);
    // Reading a buffer the GPU only reads needs no wait; writing it does.
    CHECK(objects.cpu_prep(read, kPrepRead | kPrepNoSync, 0) == BoError::None);
    CHECK(objects.cpu_prep(read, kPrepWrite | kPrepNoSync, 0) == BoError::Busy);
    CHECK(objects.cpu_prep(written, kPrepRead | kPrepNoSync, 0) == BoError::Busy);
    CHECK(objects.cpu_prep(written, kPrepRead, 1000) == BoError::TimedOut);
    // Closed while in use: the handle goes, the memory stays until the GPU is done.
    const uint64_t held = rig.arena.live_device_allocations();
    CHECK(objects.close(written) == BoError::None && objects.live() == 2 && objects.retiring() == 1);
    CHECK(rig.arena.live_device_allocations() == held && objects.cpu_prep(written, kPrepRead, 0) == BoError::NoEntry);
    // The hang check fails the fence (recovery), and the next call gives the memory back.
    CHECK(objects.cpu_prep(read, kPrepWrite, 2'000'000) == BoError::None);
    uint32_t again = 0;
    CHECK(objects.create(4096, BoCache::Cached, &again) == BoError::None && objects.retiring() == 0);
    CHECK(rig.arena.live_device_allocations() == held);   // (one freed, one made)
    // Boost: from a low level (the governor lowered it during the idle waits, and the cooling state forced at least 3) to the fastest allowed.
    CHECK(rig.dev.set_cooling_state(3) && rig.dev.set_cooling_state(0) && rig.dev.frequency_level() >= 3);
    CHECK(objects.cpu_prep(cmd, kPrepRead | kPrepBoost, 0) == BoError::None && rig.dev.frequency_level() == 0);
    CHECK(rig.dev.set_cooling_state(2) && rig.dev.frequency_level() == 2);
    CHECK(objects.cpu_prep(cmd, kPrepBoost, 0) == BoError::None && rig.dev.frequency_level() == 2);   // (not past the cooling state)
    CHECK(rig.dev.set_cooling_state(0));
    // Destroyed with a submit still in the GPU: the destructor waits for it (the hang check ends it).
    rig.gpu.drop_fences = 1;
    CHECK(objects.submit(one_command(list, 1, &command), &fence) == BoError::None);
  }
  CHECK(rig.arena.live_device_allocations() == base_allocations);
  rig.dev.stop();
}

void test_out_of_memory() {
  Rig rig;
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  const uint64_t base_allocations = rig.arena.live_device_allocations(), base_heap = rig.arena.live_heap_allocations();
  bool saw_failure = false, saw_success = false;
  for (uint32_t n = 0; n < 8; ++n) {
    {
      AdrenoA4xxBufferObjects objects(rig.dev, rig.arena);
      uint32_t h = 0;
      rig.arena.fail_after(n);
      const BoError e = objects.create(4096, BoCache::WriteCombined, &h);
      CHECK(e == BoError::None || e == BoError::OutOfMemory);
      saw_failure |= e == BoError::OutOfMemory;
      saw_success |= e == BoError::None;
      if (e == BoError::None) {
        // The submit's own list may also run out.
        fill_nops(objects.cpu_view(h));
        const BoSubmitBuffer list[] = {{h, kBoRead}};
        const BoCommand command{CommandBufferType::Buffer, 0, 0, 16, {}};
        uint64_t fence = 0;
        const BoError s = objects.submit(one_command(list, 1, &command), &fence);
        CHECK(s == BoError::None || s == BoError::OutOfMemory);
        if (s == BoError::None) CHECK(rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
      }
      rig.arena.clear_failures();
    }
    CHECK(rig.arena.live_device_allocations() == base_allocations && rig.arena.live_heap_allocations() == base_heap);
  }
  CHECK(saw_failure && saw_success);
  rig.dev.stop();
}

// Four threads create, submit (with a shared buffer read by everyone), wait through CPU_PREP and close, while a fifth reads GEM_INFO.
void test_threads() {
  Rig rig;
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  const uint64_t base_allocations = rig.arena.live_device_allocations();
  {
    AdrenoA4xxBufferObjects objects(rig.dev, rig.arena);
    uint32_t shared = 0;
    CHECK(objects.create(4096, BoCache::WriteCombined, &shared) == BoError::None);
    std::atomic<bool> done{false};
    std::thread reader([&] {
      BoInfo info;
      while (!done.load()) CHECK(objects.info(shared, &info) == BoError::None && info.bytes == 4096);
    });
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
      workers.emplace_back([&, t] {
        for (int i = 0; i < 100; ++i) {
          uint32_t own = 0;
          if (objects.create(4096 * static_cast<uint64_t>(1 + (i + t) % 3), (i & 1) ? BoCache::Cached : BoCache::WriteCombined, &own) != BoError::None) {
            CHECK(false);
            continue;
          }
          fill_nops(objects.cpu_view(own));
          CHECK(objects.cpu_fini(own) == BoError::None);
          const BoRelocation r{1024, 0, 0, 1, 0};
          const BoSubmitBuffer list[] = {{own, kBoWrite}, {shared, kBoRead}};
          const BoCommand command{CommandBufferType::Buffer, 0, 0, 64, ArrayView<const BoRelocation>(&r, 1)};
          uint64_t fence = 0;
          const BoError e = objects.submit(one_command(list, 2, &command), &fence);
          CHECK(e == BoError::None || e == BoError::QueueFull);
          if (i % 3 == 0) {
            CHECK(objects.cpu_prep(own, kPrepWrite, 2'000'000) == BoError::None);
          }
          CHECK(objects.close(own) == BoError::None);   // (often still in use: freed later)
        }
      });
    }
    for (std::thread& w : workers) w.join();
    done = true;
    reader.join();
    CHECK(objects.cpu_prep(shared, kPrepWrite, 2'000'000) == BoError::None);
    uint32_t last = 0;
    CHECK(objects.create(4096, BoCache::Cached, &last) == BoError::None && objects.retiring() == 0 && objects.live() == 2);
  }
  CHECK(rig.arena.live_device_allocations() == base_allocations);
  rig.dev.stop();
}

}  // namespace

int main() {
  test_create_info_close();
  test_submit_and_relocations();
  test_submit_refusals();
  test_prep_busy_close_and_boost();
  test_out_of_memory();
  test_threads();
  if (g_failed) {
    printf("AdrenoA4xxBufferObjectsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AdrenoA4xxBufferObjectsTest: all passed\n");
  return 0;
}
