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

// The performance counters of a Bifrost GPU (MaliBifrostCounters, MaliBifrostDevice::counters_*) against docs/Hardware/Arm/MaliBifrost.md section 15
// "Performance counters", section 17 (PERFCNT_ENABLE, PERFCNT_DUMP) and MaliBifrost.Counters.md, with tests/FakeMaliBifrostCounters.hpp on top of the
// GPU and job manager models, single-threaded (KernelStubs): the generated tables, the dump layout (sparse core masks, several L2 slices), the reader's
// bounds (truncation, bit flips), the exact enable, sample and disable sequences, ACE and non-coherent dumps, GPU_ACTIVE following the jobs run, the
// session rules (busy, owner, counter set), the re-enable after a GPU reset and after system suspend, a dead session, a sample that never completes,
// the session keeping the GPU awake, the owner's destruction, and out of memory.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliBifrostCounters.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "FakeMaliBifrostJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDevice.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;
using counters::Block;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;

struct Rig {
  explicit Rig(const FakeMaliBifrostGpu::Config& cfg = FakeMaliBifrostGpu::Config()) : gpu(time, cfg) {}
  FakeDriverTime time;
  DmaArena arena{64 * kMiB};
  FakeMaliBifrostGpu gpu;
  FakeMaliBifrostJobManager jm{gpu, arena};
  FakeMaliBifrostCounters counters{gpu, jm};
  MaliBifrostDevice device;

  bool start(bool coherent = false) {
    DeviceConfig c;
    c.allocator = &arena;
    c.registers = &gpu.regs;
    c.time = &time;
    c.dma_coherent = coherent;
    return device.start(c) == DeviceStartError::None;
  }
};

uint64_t write_chain(MaliBifrostBuffer* jobs, uint64_t at, uint64_t target, uint32_t value) {
  const uint64_t va = jobs->gpu_va + at;
  JobHeader first;
  first.index = 1;
  first.next = va + kJobBytes;
  WriteValue write;
  write.address = target;
  write.type = desc::common::write_value_type::kImmediate32;
  write.immediate = value;
  CHECK(write_write_value_job(jobs->view().subview(at, kJobBytes), first, write));
  JobHeader second;
  second.index = 2;
  CHECK(write_null_job(jobs->view().subview(at + kJobBytes, kJobBytes), second));
  return va;
}

// --- The generated tables and the layout.

void test_tables() {
  CHECK(counters::kNamedCounters == 856 && counters::kChipCount == 6);
  CHECK(counter_chip(Product::G71) == counters::Chip::G71 && counter_chip(Product::G72) == counters::Chip::G72);
  CHECK(counter_chip(Product::G51) == counters::Chip::G51 && counter_chip(Product::G76) == counters::Chip::G76);
  CHECK(counter_chip(Product::G52) == counters::Chip::G52 && counter_chip(Product::G52R1) == counters::Chip::G52);
  CHECK(counter_chip(Product::G31) == counters::Chip::G31);
  uint32_t total = 0;
  for (const counters::ChipCounters& chip : counters::kChips) {
    for (const counters::BlockCounters& block : chip.blocks) {
      CHECK(block.count > 0);
      for (uint32_t i = 0; i < block.count; ++i) {
        CHECK(block.counters[i].index >= perfcnt::kHeaderValues && block.counters[i].index < perfcnt::kValuesPerBlock);   // (no counter in the header)
        if (i) CHECK(block.counters[i].index > block.counters[i - 1].index);
      }
      total += block.count;
    }
  }
  CHECK(total == counters::kNamedCounters);
  // Spot checks against MaliBifrost.Counters.md.
  const counters::ChipCounters& g71 = chip_counters(counters::Chip::G71);
  CHECK(strcmp(g71.name, "Mali-G71") == 0);
  CHECK(g71.blocks[0].counters[0].index == 6 && strcmp(g71.blocks[0].counters[0].name, "GPU_ACTIVE") == 0);
  CHECK(g71.blocks[1].counters[0].index == 4 && strcmp(g71.blocks[1].counters[0].name, "TILER_ACTIVE") == 0);
  CHECK(strcmp(g71.blocks[3].counters[0].name, "FRAG_ACTIVE") == 0 && g71.blocks[3].counters[0].index == 4);
  CHECK(strcmp(g71.blocks[2].counters[0].name, "MMU_REQUESTS") == 0 && g71.blocks[2].counters[0].index == 4);
  CHECK(chip_counters(counters::Chip::G52).blocks[3].count == 52 && chip_counters(counters::Chip::G76).blocks[3].count == 52);
}

void test_layout() {
  // MEM_FEATURES[11:8] = 1: two L2 slices; SHADER_PRESENT 0x3.
  CounterLayout a = counter_layout(0x101, 0x3);
  CHECK(a.l2_slices == 2 && a.shader_blocks == 2 && a.blocks() == 6 && a.bytes() == 6 * 256);
  CHECK(*a.block_index(Block::FrontEnd, 0) == 0 && *a.block_index(Block::Tiler, 0) == 1);
  CHECK(*a.block_index(Block::MemorySystem, 0) == 2 && *a.block_index(Block::MemorySystem, 1) == 3);
  CHECK(*a.block_index(Block::ShaderCore, 0) == 4 && *a.block_index(Block::ShaderCore, 1) == 5);
  CHECK(!a.block_index(Block::FrontEnd, 1).has_value() && !a.block_index(Block::Tiler, 1).has_value());
  CHECK(!a.block_index(Block::MemorySystem, 2).has_value() && !a.block_index(Block::ShaderCore, 2).has_value());
  // A sparse core mask: cores 0, 1 and 3; the hole at 2 still takes a block (fls, not popcount).
  CounterLayout b = counter_layout(0x001, 0xB);
  CHECK(b.l2_slices == 1 && b.shader_blocks == 4 && b.blocks() == 7);
  CHECK(b.core_present(0) && b.core_present(1) && !b.core_present(2) && b.core_present(3) && !b.core_present(4) && !b.core_present(200));
  CHECK(*b.block_index(Block::ShaderCore, 3) == 6);
  // The highest slice count and a core above bit 31.
  CounterLayout c = counter_layout(0xF00, uint64_t{1} << 40);
  CHECK(c.l2_slices == 16 && c.shader_blocks == 41 && c.blocks() == 59);
  CHECK(counter_layout(0, 0).blocks() == 3);
}

void test_reader() {
  const CounterLayout layout = counter_layout(0x000, 0x5);   // one slice, cores 0 and 2 (blocks 3, 4, 5)
  std::vector<uint8_t> bytes(layout.bytes());
  auto put = [&](uint32_t block, uint32_t index, uint32_t value) { memcpy(bytes.data() + block * 256 + index * 4, &value, 4); };
  put(0, 2, 0xFFFF);            // front-end header: the enable mask
  put(0, 6, 1234);              // GPU_ACTIVE
  put(3, 9, 7);                 // core 0, FRAG_WARPS
  put(5, 9, 11);                // core 2, FRAG_WARPS
  put(4, 9, 0xDEAD);            // the absent core 1 (its contents are not documented): still read by position
  CounterDump dump(ConstByteView(bytes.data(), bytes.size()), layout, counters::Chip::G52);
  CHECK(dump.complete());
  CHECK(*dump.enable_mask(Block::FrontEnd, 0) == 0xFFFF);
  CHECK(*dump.value_named(Block::FrontEnd, 0, "GPU_ACTIVE") == 1234);
  CHECK(*dump.index_of(Block::ShaderCore, "FRAG_WARPS") == 9);
  CHECK(*dump.value_named(Block::ShaderCore, 2, "FRAG_WARPS") == 11);
  CHECK(*dump.total_named(Block::ShaderCore, "FRAG_WARPS") == 7 + 0xDEAD + 11);
  CHECK(!dump.index_of(Block::ShaderCore, "NO_SUCH_COUNTER").has_value());
  CHECK(!dump.value_named(Block::FrontEnd, 0, "FRAG_WARPS").has_value());   // (a shader-core name in the front-end block)
  CHECK(!dump.value(Block::FrontEnd, 0, 64).has_value() && !dump.value(Block::ShaderCore, 3, 4).has_value());
  CHECK(!dump.value(static_cast<Block>(7), 0, 4).has_value() && !dump.index_of(static_cast<Block>(7), "GPU_ACTIVE").has_value());
  // Truncation at every length: never a read past the data; complete() only at the full size.
  for (uint64_t n = 0; n < bytes.size(); n += 3) {
    CounterDump cut(ConstByteView(bytes.data(), n), layout, counters::Chip::G52);
    CHECK(!cut.complete());
    const Optional<uint32_t> last = cut.value(Block::ShaderCore, 2, 63);
    CHECK(!last.has_value());
    const Optional<uint32_t> first = cut.value(Block::FrontEnd, 0, 0);
    CHECK(first.has_value() == (n >= 4));
    const Optional<uint64_t> total = cut.total_named(Block::ShaderCore, "FRAG_WARPS");
    CHECK(total.has_value() == (n >= 5 * 256 + 9 * 4 + 4));   // (the last core's FRAG_WARPS is the furthest value it reads)
  }
  // Bit flips: every value read is the flipped word, nothing else changes.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    std::vector<uint8_t> flipped = bytes;
    flipped[0 * 256 + 6 * 4 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CounterDump f(ConstByteView(flipped.data(), flipped.size()), layout, counters::Chip::G52);
    CHECK(*f.value_named(Block::FrontEnd, 0, "GPU_ACTIVE") == (1234u ^ (1u << bit)));
    CHECK(*f.enable_mask(Block::FrontEnd, 0) == 0xFFFF);
  }
}

// --- The device.

void test_enable_sample_disable(bool coherent) {
  FakeMaliBifrostGpu::Config cfg;
  cfg.coherency_features = 0x3;   // ACE-Lite and ACE
  cfg.mem_features = 0x101;       // two L2 slices
  cfg.shader_present = 0x5;       // a hole at core 1
  auto rig = std::make_unique<Rig>(cfg);
  CHECK(rig->start(coherent));
  MaliBifrostDevice& d = rig->device;
  CHECK(d.coherency() == (coherent ? reg::kCoherencyAce : reg::kCoherencyNone));
  const CounterLayout layout = d.counter_layout();
  CHECK(layout.blocks() == 2 + 2 + 3 && layout.bytes() == rig->counters.dump_bytes());
  MaliBifrostContext* context = d.create_context();
  CHECK(context != nullptr);
  CHECK(!d.counters_enabled());

  const uint64_t mark = rig->gpu.regs.write_count();
  CHECK(d.counters_enable(*context, 1) == CounterError::None);
  CHECK(d.counters_enabled());
  // Step 1 in Linux's order (the address space binding, AS 0, lies between the clear and the cycle counter).
  CHECK(rig->gpu.regs.wrote_in_order({{reg::kGpuIntClear, 0x10000}, {reg::kGpuCmd, reg::kGpuCmdPerfcntClear}, {reg::as(0, reg::kAsCommand), reg::kAsCommandUpdate},
                                      {reg::kGpuCmd, reg::kGpuCmdCycleCountStart}, {reg::kPrfcntJmEn, 0xFFFFFFFF}, {reg::kPrfcntShaderEn, 0xFFFFFFFF},
                                      {reg::kPrfcntMmuL2En, 0xFFFFFFFF}, {reg::kPrfcntTilerEn, 0xFFFFFFFF}, {reg::kPerfcntCfg, 0 << 4 | 1 << 8 | 1}}));
  CHECK(rig->gpu.regs.writes().size() > mark);
  CHECK(rig->counters.clears == 1 && (rig->gpu.regs.peek(reg::kGpuStatus) & reg::kGpuStatusCycleCountActive) != 0);

  // Work between two dumps: GPU_ACTIVE follows the jobs run (two per chain in the model).
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* target = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &target) == VmError::None);
  std::vector<uint8_t> out(layout.bytes() + 100, 0xEE);
  uint32_t state = 99;
  const uint64_t before_sample = rig->gpu.regs.write_count();
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::None && state == 0);
  CounterDump first(ConstByteView(out.data(), out.size()), layout, counter_chip(d.properties().id.model->product));
  CHECK(*first.value_named(Block::FrontEnd, 0, "GPU_ACTIVE") == 0);
  CHECK(out[layout.bytes()] == 0xEE);   // nothing past the dump
  // Step 2: PERFCNT_BASE, the clear of both bits, the sample; a CLEAN_CACHES after it unless ACE.
  const std::vector<RegisterModel::Write> all = rig->gpu.regs.writes();
  std::vector<RegisterModel::Write> sample(all.begin() + static_cast<long>(before_sample), all.end());
  std::vector<uint64_t> commands;
  for (const RegisterModel::Write& w : sample)
    if (w.offset == reg::kGpuCmd) commands.push_back(w.value);
  CHECK(sample.size() >= 4 && sample[2].offset == reg::kGpuIntClear && sample[2].value == 0x30000 && sample[3].offset == reg::kGpuCmd &&
        sample[3].value == reg::kGpuCmdPerfcntSample);
  CHECK(sample[0].offset == reg::kPerfcntBaseLo && sample[1].offset == reg::kPerfcntBaseHi);
  const uint64_t base = sample[0].value | sample[1].value << 32;
  CHECK(base != 0 && rig->jm.host_address(0, base, static_cast<uint32_t>(layout.bytes())) != nullptr);
  if (coherent) {
    CHECK(commands.size() == 1 && commands[0] == reg::kGpuCmdPerfcntSample);
  } else {
    CHECK(commands.size() == 2 && commands[1] == reg::kGpuCmdCleanCaches);
  }
  CHECK(rig->counters.sample_sets.size() == 1 && rig->counters.sample_sets[0] == 1);

  JobHandle h;
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK(d.submit(*context, Submission{write_chain(jobs, i * 256, target->gpu_va + 4 * i, i), false, false}, &h) == SubmitError::None);
    CHECK(d.wait(h, 1'000'000) == driver::FenceStatus::Done);
  }
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::None && state == 0);
  CounterDump second(ConstByteView(out.data(), out.size()), layout, counter_chip(d.properties().id.model->product));
  CHECK(*second.value_named(Block::FrontEnd, 0, "GPU_ACTIVE") == 6000);
  // Header value 2 of every block is the enable mask (all ones); present blocks carry the model's markers, the absent core's block is zero.
  for (uint32_t type = 0; type < 4; ++type) {
    for (uint32_t instance = 0;; ++instance) {
      const Optional<uint32_t> mask = second.enable_mask(static_cast<Block>(type), instance);
      if (!mask.has_value()) break;
      const bool absent = type == 3 && !layout.core_present(instance);
      CHECK(*mask == (absent ? 0u : 0xFFFFFFFFu));
      CHECK(*second.value(static_cast<Block>(type), instance, 9) == (absent ? 0u : FakeMaliBifrostCounters::marker(type, instance, 9)));
    }
  }
  // The session keeps the GPU awake (the cycle counter has a user).
  rig->time.advance(kAutosuspendUs * 4);
  d.poll();
  CHECK(d.powered());

  // Step 4: PERFCNT_CFG = OFF, the four enables = 0, the cycle counter stopped.
  const uint64_t before_disable = rig->gpu.regs.write_count();
  CHECK(d.counters_disable(*context) == CounterError::None && !d.counters_enabled());
  {
    const std::vector<RegisterModel::Write> since = rig->gpu.regs.writes();
    const RegisterModel::Write wanted[] = {{reg::kPerfcntCfg, 0},     {reg::kPrfcntJmEn, 0},    {reg::kPrfcntShaderEn, 0},
                                           {reg::kPrfcntMmuL2En, 0},  {reg::kPrfcntTilerEn, 0}, {reg::kGpuCmd, reg::kGpuCmdCycleCountStop}};
    CHECK(since.size() >= before_disable + 6);
    for (uint32_t i = 0; i < 6 && before_disable + i < since.size(); ++i)
      CHECK(since[before_disable + i].offset == wanted[i].offset && since[before_disable + i].value == wanted[i].value);
  }
  CHECK((rig->gpu.regs.peek(reg::kGpuStatus) & reg::kGpuStatusCycleCountActive) == 0);
  CHECK(d.counters_disable(*context) == CounterError::NotOwner);
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::NotOwner);
  // Now the GPU may sleep again.
  rig->time.advance(kAutosuspendUs + 1);
  d.poll();
  CHECK(!d.powered());
  d.destroy_context(context);
  d.stop();
  CHECK(rig->arena.live_device_allocations() == 0 && rig->arena.live_heap_allocations() == 0);
}

void test_session_rules() {
  auto rig = std::make_unique<Rig>();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* a = d.create_context();
  MaliBifrostContext* b = d.create_context();
  CHECK(a && b);
  CHECK(d.counters_enable(*a, 2) == CounterError::BadArgument);
  CHECK(d.counters_enable(*a, 0) == CounterError::None);
  CHECK(d.counters_enable(*a, 0) == CounterError::Busy);
  CHECK(d.counters_enable(*b, 1) == CounterError::Busy);
  std::vector<uint8_t> out(d.counter_layout().bytes());
  uint32_t state = 0;
  CHECK(d.counters_dump(*b, ByteView(out.data(), out.size()), &state) == CounterError::NotOwner);
  CHECK(d.counters_disable(*b) == CounterError::NotOwner);
  CHECK(d.counters_dump(*a, ByteView(out.data(), out.size() - 1), &state) == CounterError::BufferTooSmall);
  CHECK(d.counters_dump(*a, ByteView(out.data(), out.size()), &state) == CounterError::None);
  CHECK(rig->counters.sample_sets.back() == 0);
  // A sample that never completes: TimedOut after 1 s, the session stays usable.
  rig->counters.sample_never_completes = true;
  const uint64_t begin = rig->time.now_us();
  CHECK(d.counters_dump(*a, ByteView(out.data(), out.size()), &state) == CounterError::TimedOut);
  CHECK(rig->time.now_us() - begin >= perfcnt::kSampleTimeoutUs && d.statistics().counter_timeouts == 1);
  rig->counters.sample_never_completes = false;
  CHECK(d.counters_dump(*a, ByteView(out.data(), out.size()), &state) == CounterError::None && state == 0);
  // Destroying the owner ends the session; another context may open one.
  const uint64_t mark = rig->gpu.regs.write_count();
  d.destroy_context(a);
  CHECK(!d.counters_enabled());
  CHECK(rig->gpu.regs.write_count() > mark && rig->gpu.regs.peek(reg::kPerfcntCfg) == 0 && rig->gpu.regs.peek(reg::kPrfcntJmEn) == 0);
  CHECK(d.counters_enable(*b, 1) == CounterError::None);
  // A context of no device, and a stopped device.
  MaliBifrostContext* c = d.create_context();
  d.destroy_context(c);
  d.stop();
  CHECK(d.counters_enable(*b, 0) == CounterError::Stopped);
  CHECK(rig->arena.live_device_allocations() == 0 && rig->arena.live_heap_allocations() == 0);
}

void test_reset_reenables() {
  auto rig = std::make_unique<Rig>();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* target = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &target) == VmError::None);
  CHECK(d.counters_enable(*context, 1) == CounterError::None);
  // A chain that hangs: the 500 ms timeout resets the GPU, which loses the counter configuration (the model clears it).
  rig->jm.hang_chains = 1;
  JobHandle h;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 0, target->gpu_va, 1), false, false}, &h) == SubmitError::None);
  const uint32_t cfg_writes = static_cast<uint32_t>(rig->gpu.regs.writes_to(reg::kPerfcntCfg).size());
  CHECK(d.wait(h, 2'000'000) == driver::FenceStatus::Failed && d.chain_failure(h).error == ChainError::TimedOut);
  CHECK(d.statistics().resets == 1 && d.statistics().counter_reenables == 1);
  // Step 5: the register part of the enable ran again after the reset (address space, cycle counter, enables, PERFCNT_CFG).
  const std::vector<uint64_t> cfg = rig->gpu.regs.writes_to(reg::kPerfcntCfg);
  CHECK(cfg.size() == cfg_writes + 1 && cfg.back() == (0 << 4 | 1 << 8 | 1));
  CHECK(rig->gpu.regs.peek(reg::kPrfcntTilerEn) == 0xFFFFFFFF && rig->gpu.regs.peek(reg::kPerfcntCfg) == 0x101);
  CHECK((rig->gpu.regs.peek(reg::kGpuStatus) & reg::kGpuStatusCycleCountActive) != 0);
  // The next dump says the counters were interrupted; the one after it does not.
  std::vector<uint8_t> out(d.counter_layout().bytes());
  uint32_t state = 0;
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::None && state == perfcnt::kStateInterrupted);
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::None && state == 0);
  // System suspend and resume: a full reset on resume, the session re-enabled again.
  CHECK(d.suspend() && !d.powered());
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::Stopped);
  CHECK(d.resume() && d.powered());
  CHECK(rig->gpu.regs.peek(reg::kPerfcntCfg) == 0x101 && (rig->gpu.regs.peek(reg::kGpuStatus) & reg::kGpuStatusCycleCountActive) != 0);
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::None && state == perfcnt::kStateInterrupted);
  // A reset whose re-enable cannot bind the address space (the MMU does not answer): the session is dead, a dump says so without sampling.
  rig->jm.hang_chains = 1;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 256, target->gpu_va + 4, 2), false, false}, &h) == SubmitError::None);
  rig->gpu.as_stuck = true;
  CHECK(d.wait(h, 3'000'000) == driver::FenceStatus::Failed);
  rig->gpu.as_stuck = false;
  const uint32_t samples = rig->counters.samples;
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::None && state == perfcnt::kStateDead);
  CHECK(rig->counters.samples == samples);
  CHECK(d.counters_disable(*context) == CounterError::None && !d.counters_enabled());
  CHECK(d.counters_enable(*context, 0) == CounterError::None);
  CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::None && state == 0);
  d.stop();
  CHECK(rig->arena.live_device_allocations() == 0 && rig->arena.live_heap_allocations() == 0);
}

void test_out_of_memory() {
  for (uint32_t fail = 0; fail < 8; ++fail) {
    auto rig = std::make_unique<Rig>();
    CHECK(rig->start());
    MaliBifrostDevice& d = rig->device;
    MaliBifrostContext* context = d.create_context();
    rig->arena.fail_after(fail);
    const CounterError error = d.counters_enable(*context, 0);
    rig->arena.clear_failures();
    CHECK(error == CounterError::None || error == CounterError::OutOfMemory);
    CHECK(d.counters_enabled() == (error == CounterError::None));
    if (error == CounterError::OutOfMemory) CHECK((rig->gpu.regs.peek(reg::kGpuStatus) & reg::kGpuStatusCycleCountActive) == 0);
    std::vector<uint8_t> out(d.counter_layout().bytes());
    uint32_t state = 0;
    if (error == CounterError::None) CHECK(d.counters_dump(*context, ByteView(out.data(), out.size()), &state) == CounterError::None);
    d.stop();
    CHECK(rig->arena.live_device_allocations() == 0 && rig->arena.live_heap_allocations() == 0);
  }
}

}  // namespace

int main() {
  test_tables();
  test_layout();
  test_reader();
  test_enable_sample_disable(false);
  test_enable_sample_disable(true);
  test_session_rules();
  test_reset_reenables();
  test_out_of_memory();
  if (g_failed) {
    printf("MaliBifrostCountersTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostCountersTest: all passed\n");
  return 0;
}
