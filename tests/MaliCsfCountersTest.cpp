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

// Performance counters (docs/Hardware/Arm/MaliValhallCsf.md 10.12): the sizes and block offsets with every firmware-block rule, sparse shader
// masks, neural blocks and the refusals; block headers and counters with truncation; the ring in the MCU VM over DmaArena memory; enable (every
// GLB field, the ack_irq_mask bits, the level), two samples around "work" with their timestamps and counters, reads into a short buffer, the
// extract index, a broken insert, THRESHOLD / OVERFLOW, disable, an enable that is never answered, and allocation failure at every index.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfCsgFirmware.hpp"
#include "FakeMaliCsfGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCounters.hpp"

using namespace hardware::mali_csf;
using drivertest::DmaArena;
using drivertest::FakeMaliCsfCsgFirmware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kGlbIn = FakeMaliCsfCsgFirmware::kGlbIn, kGlbOut = FakeMaliCsfCsgFirmware::kGlbOut;
constexpr uint32_t kEnable = 1u << 5, kSample = 1u << 6, kThreshold = 1u << 24, kOverflow = 1u << 25;

InterfaceLayout layout_with(uint32_t group_num, uint32_t hw_blocks, uint32_t fw_blocks, uint32_t meta_blocks) {
  InterfaceLayout l;
  l.group_num = group_num;
  l.perfcnt_size = hw_blocks | fw_blocks << 16;
  l.prfcnt_features = meta_blocks;
  return l;
}

void test_sizes() {
  CounterHardware hw;
  hw.block_bytes = 256;
  hw.l2_slices = 2;
  hw.shader_present = 0b1011;   // core 2 fused off: it keeps its slot
  CounterSizes s;
  // Front end, tiler, 2 memory blocks, 4 shader slots = 8 blocks.
  CHECK(counter_sizes(hw, layout_with(8, 8, 9, 1), &s) == Status::Ok);
  CHECK(s.firmware_blocks == 9 && s.shader_blocks == 4 && s.neural_blocks == 0 && s.sample_bytes == (1 + 9 + 8) * 256u);
  CHECK(s.firmware_offset == 256 && s.firmware_block(1) == 512 && s.csf_offset == 10 * 256u && s.tiler_offset == 11 * 256u);
  CHECK(s.memsys_block(0) == 12 * 256u && s.memsys_block(1) == 13 * 256u && s.shader_block(0) == 14 * 256u && s.shader_block(3) == 17 * 256u);
  CHECK(counter_sizes(hw, layout_with(8, 8, 1, 0), &s) == Status::Ok && s.firmware_blocks == 1 && s.csf_offset == 256);
  CHECK(counter_sizes(hw, layout_with(8, 8, 0, 0), &s) == Status::Ok && s.firmware_blocks == 0 && s.csf_offset == 0);
  // Firmware bytes that are none of the three: unsupported.
  CHECK(counter_sizes(hw, layout_with(8, 8, 2, 0), &s) == Status::Unsupported && s.sample_bytes == 0);
  CHECK(counter_sizes(hw, layout_with(8, 8, 8, 0), &s) == Status::Unsupported);
  // Hardware bytes too small for the blocks, or none.
  CHECK(counter_sizes(hw, layout_with(8, 7, 0, 0), &s) == Status::BadFirmware);
  CHECK(counter_sizes(hw, layout_with(8, 0, 0, 0), &s) == Status::BadFirmware);
  // Larger blocks (PRFCNT_FEATURES), neural blocks.
  hw.block_bytes = 512;
  hw.neural = true;
  CHECK(counter_sizes(hw, layout_with(3, 12 * 2, 4 * 2, 0), &s) == Status::Ok && s.neural_blocks == 4 && s.neural_offset == s.shader_offset + 4 * 512u);
  CHECK(counter_sizes(hw, layout_with(3, 11 * 2, 0, 0), &s) == Status::BadFirmware);
  hw.shader_present = 0;
  CHECK(counter_sizes(hw, layout_with(3, 24, 0, 0), &s) == Status::InvalidArgument);
  hw.shader_present = 1;
  hw.block_bytes = 0;
  CHECK(counter_sizes(hw, layout_with(3, 24, 0, 0), &s) == Status::InvalidArgument);
}

void test_block_reads() {
  std::vector<uint8_t> sample(512, 0);
  const uint64_t ts = 0x1122'3344'5566'7788ull;
  memcpy(sample.data() + 256, &ts, 8);
  const uint32_t mask = 0xF0F0, value = 77;
  memcpy(sample.data() + 256 + 8, &mask, 4);
  memcpy(sample.data() + 256 + 16 + 4 * 3, &value, 4);
  const ConstByteView view(sample.data(), sample.size());
  CounterBlockHeader h;
  uint32_t v = 9;
  CHECK(read_block_header(view, 256, &h) && h.timestamp == ts && h.enable == mask);
  CHECK(read_counter(view, 256, 256, 3, &v) && v == value);
  // The last counter of the block, one past it, and a block past the sample.
  CHECK(read_counter(view, 256, 256, 59, &v) && !read_counter(view, 256, 256, 60, &v) && v == 0);
  CHECK(!read_block_header(view, 500, &h) && h.timestamp == 0);
  CHECK(!read_counter(view, 512, 256, 0, &v));
  CHECK(!read_counter(view, 0xFFFFFFF0u, 256, 0, &v));
}

// The firmware's side of 10.12 on doorbell 0, written from the document.
struct CounterFirmware {
  FakeMaliCsfCsgFirmware& fw;
  MaliCsfVm& vm;
  uint32_t sample_bytes = 0, block_bytes = 256, shader_offset = 0;
  bool ignore = false;
  uint32_t enables = 0, disables = 0, samples = 0;
  uint32_t as = 0, config = 0, csg_select = 0, shader_enable = 0, csf_enable = 0, tiler_enable = 0, l2_enable = 0, fw_enable = 0, csg_enable = 0;
  uint64_t base = 0;
  uint32_t work = 0;   // what the shader cores counted since the last sample

  void respond() {
    if (ignore) return;
    const uint32_t req = fw.r32(kGlbIn), ack = fw.r32(kGlbOut);
    uint32_t next = ack;
    if ((req ^ ack) & kEnable) {
      if (req & kEnable) {
        ++enables;
        as = fw.r32(kGlbIn + 0x24);
        base = fw.r64(kGlbIn + 0x28);
        config = fw.r32(kGlbIn + 0x40);
        csg_select = fw.r32(kGlbIn + 0x44);
        fw_enable = fw.r32(kGlbIn + 0x48);
        csg_enable = fw.r32(kGlbIn + 0x4C);
        csf_enable = fw.r32(kGlbIn + 0x50);
        shader_enable = fw.r32(kGlbIn + 0x54);
        tiler_enable = fw.r32(kGlbIn + 0x58);
        l2_enable = fw.r32(kGlbIn + 0x5C);
        fw.w32(kGlbOut + 0x18, 0);   // insert
      } else {
        ++disables;
      }
      next ^= kEnable;
    }
    if (((req ^ ack) & kSample) && (req & kEnable)) {
      const uint32_t count = config & 0xFF, insert = fw.r32(kGlbOut + 0x18);
      const Optional<uint64_t> at = vm.translate(base + uint64_t{insert & (count - 1)} * sample_bytes);
      if (at.has_value()) {
        uint8_t* p = reinterpret_cast<uint8_t*>(at.value());
        memset(p, 0, sample_bytes);
        // Every block: the timestamp and its enable mask; shader core 0 counts `work` in counter 0.
        for (uint32_t off = 0; off + block_bytes <= sample_bytes; off += block_bytes) {
          const uint64_t ts = 1000 + insert;
          memcpy(p + off, &ts, 8);
          memcpy(p + off + 8, &shader_enable, 4);
        }
        memcpy(p + shader_offset + 16, &work, 4);
        work = 0;
      }
      fw.w32(kGlbOut + 0x18, insert + 1);
      ++samples;
      next ^= kSample;
    }
    fw.w32(kGlbOut, next);
    if ((next ^ ack) & fw.r32(kGlbIn + 0x04)) fw.irq |= 1u << 31;
  }
};

struct Fixture {
  explicit Fixture(uint32_t hw_blocks = 7, uint32_t fw_blocks = 9, uint32_t meta = 1) : fw(time, config(hw_blocks, fw_blocks, meta)), window(ByteView(fw.memory(), fw.memory_bytes())), vm(arena, false), model{fw, vm} {
    CHECK(parse_interface(window, FakeMaliCsfCsgFirmware::kSectionVa, &layout) == InterfaceError::None);
    CHECK(vm.initialize_mcu(48) == Status::Ok);
    counters = std::make_unique<MaliCsfCounters>(window, layout, fw.gpu(), 24, time, arena, vm);
    fw.on_doorbell0 = [this] { model.respond(); };
  }
  ~Fixture() {
    counters.reset();
    fw.on_doorbell0 = nullptr;
  }
  static FakeMaliCsfCsgFirmware::Config config(uint32_t hw, uint32_t fwb, uint32_t meta) {
    FakeMaliCsfCsgFirmware::Config c;
    c.perfcnt_size = hw | fwb << 16;
    c.prfcnt_features = meta;
    return c;
  }
  DmaArena arena;
  drivertest::FakeDriverTime time;
  FakeMaliCsfCsgFirmware fw;
  MaliCsfInterfaceWindow window;
  InterfaceLayout layout;
  MaliCsfVm vm;
  CounterFirmware model;
  std::unique_ptr<MaliCsfCounters> counters;

  CounterSizes sizes() {
    CounterHardware hw;
    hw.block_bytes = 256;
    hw.l2_slices = 1;
    hw.shader_present = 0xF;
    CounterSizes s;
    CHECK(counter_sizes(hw, layout, &s) == Status::Ok);
    model.sample_bytes = s.sample_bytes;
    model.shader_offset = s.shader_block(0);
    return s;
  }
};

void test_enable_sample_read() {
  Fixture f;
  const CounterSizes s = f.sizes();
  CHECK(s.sample_bytes == (1 + 9 + 7) * 256u);
  CounterSelection sel;
  sel.csf = 0x1;
  sel.shader = 0xFF;
  sel.tiler = 0x3;
  sel.mmu_l2 = 0x7;
  sel.firmware = 0x5;
  sel.csg = 0x9;
  sel.set = 1;
  CHECK(f.counters->enable(sel) == Status::InvalidArgument);   // not configured
  CHECK(f.counters->configure(s, 3) == Status::InvalidArgument && f.counters->configure(s, 256) == Status::InvalidArgument);
  CHECK(f.counters->configure(s, 0) == Status::InvalidArgument);
  CHECK(f.counters->configure(s, 4) == Status::Ok && f.counters->configure(s, 4) == Status::Busy);
  CHECK(f.counters->ring_va() >= kMcuAutoVaStart && f.counters->ring_va() < kMcuAutoVaEnd);
  CHECK(f.vm.translate(f.counters->ring_va() + 4 * s.sample_bytes - 1).has_value());
  sel.set = 3;
  CHECK(f.counters->enable(sel) == Status::InvalidArgument);
  sel.set = 1;
  sel.neural = 1;
  CHECK(f.counters->enable(sel) == Status::InvalidArgument);   // no neural engine
  sel.neural = 0;
  CHECK(f.counters->sample() == Status::InvalidArgument && f.counters->disable() == Status::InvalidArgument);
  CHECK(f.counters->enable(sel) == Status::Ok && f.counters->enabled() && f.counters->enable(sel) == Status::Busy);
  // Every GLB field of steps 1..4.
  CHECK(f.model.enables == 1 && f.model.as == 0 && f.model.base == f.counters->ring_va());
  CHECK(f.model.config == (4u | 1u << 8 | 1u << 10) && f.model.csg_select == 0xFF);
  CHECK(f.model.csf_enable == 1 && f.model.shader_enable == 0xFF && f.model.tiler_enable == 3 && f.model.l2_enable == 7);
  CHECK(f.model.fw_enable == 5 && f.model.csg_enable == 9);
  CHECK((f.fw.r32(kGlbIn + 0x04) & (kEnable | kSample | kThreshold | kOverflow)) == (kEnable | kSample | kThreshold | kOverflow));
  CHECK((f.fw.r32(kGlbIn) & kEnable) != 0 && f.fw.r32(kGlbIn + 0x30) == 0);
  // Two samples around some work: the second holds only the counts since the first.
  f.model.work = 0;
  CHECK(f.counters->sample() == Status::Ok);
  f.model.work = 1234;
  CHECK(f.counters->sample() == Status::Ok && f.counters->ready() == 2 && f.model.samples == 2);
  std::vector<uint8_t> out(2 * s.sample_bytes + 100, 0xEE);
  uint32_t n = 0;
  CHECK(f.counters->read_samples(ByteView(out.data(), out.size()), &n) == Status::Ok && n == 2 && f.counters->ready() == 0);
  CHECK(f.fw.r32(kGlbIn + 0x30) == 2);
  const ConstByteView first(out.data(), s.sample_bytes), second(out.data() + s.sample_bytes, s.sample_bytes);
  CounterBlockHeader h;
  uint32_t v = 0;
  CHECK(read_block_header(first, s.csf_offset, &h) && h.timestamp == 1000 && h.enable == 0xFF);
  CHECK(read_block_header(second, s.csf_offset, &h) && h.timestamp == 1001);
  CHECK(read_counter(first, s.shader_block(0), s.block_bytes, 0, &v) && v == 0);
  CHECK(read_counter(second, s.shader_block(0), s.block_bytes, 0, &v) && v == 1234);
  CHECK(out[2 * s.sample_bytes] == 0xEE);
  // A short buffer takes whole samples only; the rest stays for the next read. The ring wraps (indices 2, 3, 0).
  for (int i = 0; i < 3; ++i) CHECK(f.counters->sample() == Status::Ok);
  std::vector<uint8_t> small(s.sample_bytes + 10);
  CHECK(f.counters->read_samples(ByteView(small.data(), small.size()), &n) == Status::Ok && n == 1 && f.counters->ready() == 2);
  CHECK(read_block_header(ConstByteView(small.data(), s.sample_bytes), 0, &h) && h.timestamp == 1002);
  CHECK(f.counters->read_samples(ByteView(out.data(), out.size()), &n) == Status::Ok && n == 2 && f.counters->ready() == 0);
  CHECK(read_block_header(ConstByteView(out.data() + s.sample_bytes, s.sample_bytes), 0, &h) && h.timestamp == 1004);
  // A firmware whose insert ran more than `count` samples ahead broke the ring.
  f.fw.w32(kGlbOut + 0x18, f.fw.r32(kGlbIn + 0x30) + 5);
  CHECK(f.counters->read_samples(ByteView(out.data(), out.size()), &n) == Status::BadFirmware && n == 0);
  f.fw.w32(kGlbOut + 0x18, f.fw.r32(kGlbIn + 0x30));
  // THRESHOLD and OVERFLOW: acknowledged by copying the ack bits into req.
  f.fw.w32(kGlbOut, f.fw.r32(kGlbOut) ^ (kThreshold | kOverflow));
  CHECK(f.counters->handle_events() == (kThreshold | kOverflow) && f.counters->thresholds() == 1 && f.counters->overflows() == 1);
  CHECK(((f.fw.r32(kGlbIn) ^ f.fw.r32(kGlbOut)) & (kThreshold | kOverflow)) == 0 && f.counters->handle_events() == 0);
  // Disable: the level cleared and acknowledged, the four mask bits cleared.
  CHECK(f.counters->disable() == Status::Ok && !f.counters->enabled() && f.model.disables == 1);
  CHECK((f.fw.r32(kGlbIn) & kEnable) == 0 && (f.fw.r32(kGlbIn + 0x04) & (kEnable | kSample | kThreshold | kOverflow)) == 0);
  const uint64_t va = f.counters->ring_va();
  f.counters->release();
  CHECK(!f.counters->configured() && !f.vm.translate(va).has_value());
}

// A firmware that never answers: Timeout, and the request is withdrawn.
void test_timeout() {
  Fixture f;
  const CounterSizes s = f.sizes();
  CHECK(f.counters->configure(s, 2) == Status::Ok);
  f.model.ignore = true;
  const uint64_t start = f.time.now_us();
  CHECK(f.counters->enable(CounterSelection{}) == Status::Timeout && !f.counters->enabled());
  CHECK(f.time.now_us() - start >= kAckTimeoutUs);
  CHECK((f.fw.r32(kGlbIn) & kEnable) == 0 && (f.fw.r32(kGlbIn + 0x04) & kEnable) == 0);
  f.model.ignore = false;
  CHECK(f.counters->enable(CounterSelection{}) == Status::Ok);
  f.model.ignore = true;
  CHECK(f.counters->sample() == Status::Timeout);
  CHECK(f.counters->disable() == Status::Timeout && !f.counters->enabled());
}

// Allocation failure at every index of configure(): nothing left behind.
void test_allocation_failures() {
  for (uint32_t n = 0; n < 16; ++n) {
    Fixture f;
    const CounterSizes s = f.sizes();
    f.arena.fail_after(n);
    const Status st = f.counters->configure(s, 8);
    f.arena.clear_failures();
    CHECK(st == Status::Ok || st == Status::OutOfMemory);
    if (st != Status::Ok) CHECK(!f.counters->configured() && f.counters->configure(s, 8) == Status::Ok);
    CHECK(f.counters->enable(CounterSelection{}) == Status::Ok && f.counters->sample() == Status::Ok && f.counters->ready() == 1);
  }
}

// The ring on an active AS whose unmap finds the MMU stuck (9.4): release() takes the entries out but keeps the memory (the TLB may still reach
// it), configure() answers Busy meanwhile, and the memory goes with the object.
void test_stale_ring() {
  Fixture f;
  drivertest::FakeMaliCsfGpu::Config config;
  config.gpu_id = 0xA8670000;
  config.as_present = 0xFF;
  drivertest::FakeMaliCsfGpu gpu(config, &f.time);
  MaliCsfGpuControl control(gpu.registers(), f.time, decode_gpu_id(0xA8670000));
  MaliCsfMmu mmu(gpu.registers(), f.time, control, 0xFF, false);
  CHECK(mmu.enable(0, f.vm) == Status::Ok);
  const CounterSizes s = f.sizes();
  const uint64_t before = f.arena.live_device_allocations();
  CHECK(f.counters->configure(s, 4) == Status::Ok);
  const uint64_t ring = f.counters->ring_va(), with_ring = f.arena.live_device_allocations();
  CHECK(with_ring > before && f.vm.translate(ring));
  gpu.as_stuck = true;
  f.counters->release();
  gpu.as_stuck = false;
  CHECK(f.counters->ring_stale() && !f.counters->configured() && !f.vm.translate(ring) && f.arena.live_device_allocations() == with_ring);
  CHECK(f.counters->configure(s, 4) == Status::Busy);
  CHECK(mmu.disable(0) == Status::Ok);
  f.counters.reset();
  CHECK(f.arena.live_device_allocations() < with_ring);
}

}  // namespace

int main() {
  test_stale_ring();
  test_sizes();
  test_block_reads();
  test_enable_sample_read();
  test_timeout();
  test_allocation_failures();
  if (g_failed) {
    printf("MaliCsfCountersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfCountersTest: all passed\n");
  return 0;
}
