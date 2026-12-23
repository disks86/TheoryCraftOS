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

// The crash dumps of a Bifrost GPU (MaliBifrostCrashDump, MaliBifrostDevice::copy_crash_dump) against docs/Hardware/Arm/MaliBifrost.md section 15
// "Crash dumps": the object layout byte for byte (magic, type, size, offset, the REG and BO unions), the register list read from the GPU model (no
// write-only register read, none written), the size limit, the reader's bounds (every truncation, bit flips in every header word), and the device taking a
// dump before the reset of a chain timeout and after a fatal MMU fault, single-threaded (KernelStubs).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "FakeMaliBifrostJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDevice.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;

uint32_t le32(const ByteBuffer& b, uint64_t at) {
  uint32_t v;
  memcpy(&v, b.view().subview(at, 4).data(), 4);
  return v;
}
uint64_t le64(const ByteBuffer& b, uint64_t at) {
  uint64_t v;
  memcpy(&v, b.view().subview(at, 8).data(), 8);
  return v;
}

void test_layout() {
  DmaArena arena;
  ByteBuffer registers(arena);
  CHECK(registers.put32(0x0000) && registers.put32(0x72021000) && registers.put32(0x1800) && registers.put32(0x12345640));
  std::vector<uint8_t> a(5000), b(4096);
  for (uint32_t i = 0; i < a.size(); ++i) a[i] = static_cast<uint8_t>(i * 7);
  for (uint32_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>(i ^ 0x5A);
  const CrashSource sources[] = {{0x2000000, ConstByteView(a.data(), a.size()), 0x80000000}, {0x40000000, ConstByteView(b.data(), b.size()), 0x90001000}};
  ByteBuffer dump(arena);
  CHECK(build_crash_dump(registers.view(), 0x12345640, 0x72021000, ArrayView<const CrashSource>(sources, 2), crash_dump::kMaxBytes, dump));
  // Five objects: REG, BOMAP, BO, BO, TRAILER; headers first, then the payloads in the same order.
  const uint64_t headers = 5 * 2000;
  CHECK(dump.view().size() == headers + 16 + 3 * 8 + 5000 + 4096);
  const uint32_t types[] = {0, 1, 2, 2, 3};
  const uint32_t sizes[] = {16, 24, 5000, 4096, 0};
  uint64_t offset = headers;
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK(le32(dump, i * 2000) == 0x464E4150 && le32(dump, i * 2000 + 4) == types[i]);
    CHECK(le32(dump, i * 2000 + 8) == sizes[i] && le32(dump, i * 2000 + 12) == offset);
    offset += sizes[i];
  }
  // REG's union: job chain u64, GPU_ID, major 1, minor 0, (pad), buffer count u64 at 24.
  CHECK(le64(dump, 16) == 0x12345640 && le32(dump, 24) == 0x72021000 && le32(dump, 28) == 1 && le32(dump, 32) == 0 && le64(dump, 40) == 2);
  // The pairs, the page addresses (two pages of a, one of b), the BO unions (valid, (pad), GPU VA at 8, first page, pages).
  CHECK(le32(dump, headers) == 0 && le32(dump, headers + 4) == 0x72021000 && le32(dump, headers + 8) == 0x1800);
  CHECK(le64(dump, headers + 16) == 0x80000000 && le64(dump, headers + 24) == 0x80001000 && le64(dump, headers + 32) == 0x90001000);
  CHECK(le32(dump, 2 * 2000 + 16) == 1 && le64(dump, 2 * 2000 + 24) == 0x2000000 && le32(dump, 2 * 2000 + 32) == 0 && le32(dump, 2 * 2000 + 36) == 2);
  CHECK(le32(dump, 3 * 2000 + 16) == 1 && le64(dump, 3 * 2000 + 24) == 0x40000000 && le32(dump, 3 * 2000 + 32) == 2 && le32(dump, 3 * 2000 + 36) == 1);
  CHECK(memcmp(dump.view().subview(headers + 40, 5000).data(), a.data(), 5000) == 0);
  CHECK(memcmp(dump.view().subview(headers + 40 + 5000, 4096).data(), b.data(), 4096) == 0);

  // The reader gives the same back.
  CrashDumpReader reader(dump.view());
  CrashObject object;
  std::vector<CrashObject> objects;
  while (reader.next(&object)) objects.push_back(object);
  CHECK(reader.finished() && !reader.failed() && objects.size() == 5);
  CrashRegisterHeader reg_header;
  CHECK(read_register_header(objects[0], &reg_header) && reg_header.job_chain == 0x12345640 && reg_header.gpu_id == 0x72021000);
  CHECK(reg_header.major == 1 && reg_header.minor == 0 && reg_header.buffers == 2);
  uint32_t value = 0;
  CHECK(crash_register(objects[0], 0x1800, &value) && value == 0x12345640 && !crash_register(objects[0], 0x1804, &value));
  CrashBufferHeader bo;
  CHECK(read_buffer_header(objects[3], &bo) && bo.valid == 1 && bo.gpu_va == 0x40000000 && bo.first_page == 2 && bo.pages == 1);
  CHECK(!read_buffer_header(objects[0], &bo) && !read_register_header(objects[2], &reg_header) && !crash_register(objects[1], 0, &value));
  CHECK(objects[2].payload.size() == 5000 && objects[2].payload[4999] == a[4999]);

  // The limit: only what fits is taken, in order; the count says so.
  const uint64_t fixed = 3 * 2000 + 16;
  CHECK(build_crash_dump(registers.view(), 1, 2, ArrayView<const CrashSource>(sources, 2), fixed + 2000 + 16 + 5000, dump));
  CHECK(le64(dump, 40) == 1 && dump.view().size() == fixed + 2000 + 16 + 5000);
  CHECK(build_crash_dump(registers.view(), 1, 2, ArrayView<const CrashSource>(sources, 2), fixed, dump) && le64(dump, 40) == 0);
  CHECK(!build_crash_dump(registers.view(), 1, 2, ArrayView<const CrashSource>(sources, 2), fixed - 1, dump) && dump.view().empty());
  // A register payload that is not whole pairs.
  CHECK(registers.put8(1));
  CHECK(!build_crash_dump(registers.view(), 1, 2, ArrayView<const CrashSource>(), crash_dump::kMaxBytes, dump) && dump.view().empty());
  // Out of memory: nothing is left half-built.
  registers.truncate(16);
  for (uint32_t fail = 0; fail < 3; ++fail) {
    DmaArena small;
    ByteBuffer out(small);
    small.fail_after(fail);
    const bool built = build_crash_dump(registers.view(), 1, 2, ArrayView<const CrashSource>(sources, 2), crash_dump::kMaxBytes, out);
    small.clear_failures();
    CHECK(built || out.view().empty());
  }
}

void test_reader_bounds() {
  DmaArena arena;
  ByteBuffer registers(arena);
  CHECK(registers.put32(0) && registers.put32(0x60000000));
  std::vector<uint8_t> a(300, 0x11);
  const CrashSource sources[] = {{0x2000000, ConstByteView(a.data(), a.size()), 0x1000}};
  ByteBuffer dump(arena);
  CHECK(build_crash_dump(registers.view(), 7, 0x60000000, ArrayView<const CrashSource>(sources, 1), crash_dump::kMaxBytes, dump));
  const ConstByteView whole = dump.view();
  // Every truncation: the reader stops with an error before the trailer, never reads past the end.
  for (uint64_t n = 0; n < whole.size(); n += 7) {
    CrashDumpReader reader(whole.first(n));
    CrashObject object;
    uint32_t count = 0;
    while (reader.next(&object)) {
      CHECK(object.payload.data() >= whole.data() && object.payload.data() + object.payload.size() <= whole.data() + n);
      ++count;
    }
    CHECK(reader.failed() && !reader.finished() && count < 4);
  }
  // Bit flips in each of the four header words of each object: either the object is refused or everything it gives lies inside the dump.
  std::vector<uint8_t> bytes(whole.data(), whole.data() + whole.size());
  uint32_t refused = 0;
  for (uint32_t object_index = 0; object_index < 4; ++object_index) {
    for (uint32_t bit = 0; bit < 128; ++bit) {
      std::vector<uint8_t> flipped = bytes;
      flipped[object_index * 2000 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      CrashDumpReader reader(ConstByteView(flipped.data(), flipped.size()));
      CrashObject object;
      while (reader.next(&object)) {
        CHECK(object.payload.data() >= flipped.data() && object.payload.data() + object.payload.size() <= flipped.data() + flipped.size());
        uint32_t v = 0;
        (void)crash_register(object, 0, &v);
        CrashBufferHeader bo;
        (void)read_buffer_header(object, &bo);
      }
      refused += reader.failed();
    }
  }
  CHECK(refused > 200);   // (the magic, type and offset bits are always caught; some size and offset flips still describe a valid range)
  // A header that claims a payload inside the headers, a trailer with a payload, an odd REG size.
  auto poke = [&](uint64_t at, uint32_t v) {
    std::vector<uint8_t> copy = bytes;
    memcpy(copy.data() + at, &v, 4);
    return copy;
  };
  for (const std::vector<uint8_t>& bad : {poke(12, 100), poke(3 * 2000 + 8, 4), poke(8, 12)}) {
    CrashDumpReader reader(ConstByteView(bad.data(), bad.size()));
    CrashObject object;
    while (reader.next(&object)) {
    }
    CHECK(reader.failed());
  }
}

struct Rig {
  FakeDriverTime time;
  DmaArena arena{64 * kMiB};
  FakeMaliBifrostGpu gpu{time};
  FakeMaliBifrostJobManager jm{gpu, arena};
  MaliBifrostDevice device;
  bool start() {
    DeviceConfig c;
    c.allocator = &arena;
    c.registers = &gpu.regs;
    c.time = &time;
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

void test_registers() {
  auto rig = std::make_unique<Rig>();
  CHECK(rig->start());
  ByteBuffer pairs(rig->arena);
  const uint64_t writes = rig->gpu.regs.write_count();
  rig->gpu.regs.clear_log();
  CHECK(collect_crash_registers(rig->gpu.regs, rig->device.properties(), pairs));
  CHECK(rig->gpu.regs.write_count() == 0);
  (void)writes;
  // 100 global registers, 23 per job slot (JS_PRESENT 0x7), 14 per address space (AS_PRESENT 0xFF).
  CHECK(pairs.view().size() == (100 + 3 * 23 + 8 * 14) * 8u);
  // No write-only register is read.
  for (const RegisterModel::Access& access : rig->gpu.regs.accesses()) {
    CHECK(!access.write);
    CHECK(access.offset != reg::kGpuCmd && access.offset != reg::kGpuIntClear && access.offset != reg::kJobIntClear && access.offset != reg::kMmuIntClear);
    CHECK(access.offset != reg::kPwrKey && access.offset != reg::kShaderPwronLo && access.offset != reg::kL2PwroffLo);
    if (access.offset >= reg::kJobSlotBase && access.offset < reg::kJobSlotBase + reg::kJobSlotStride * 16)
      CHECK((access.offset - reg::kJobSlotBase) % reg::kJobSlotStride != reg::kJsCommand);
    if (access.offset >= reg::kAddressSpaceBase && access.offset < reg::kAddressSpaceBase + reg::kAddressSpaceStride * 16)
      CHECK((access.offset - reg::kAddressSpaceBase) % reg::kAddressSpaceStride != reg::kAsCommand);
  }
  CrashObject object;
  object.type = crash_dump::kTypeRegisters;
  object.payload = pairs.view();
  uint32_t value = 0;
  CHECK(crash_register(object, reg::kGpuId, &value) && value == rig->gpu.config.gpu_id);
  CHECK(crash_register(object, reg::kShaderReadyLo, &value) && value == 0x3);
  CHECK(crash_register(object, reg::as(7, reg::kAsTranscfgLo), &value) && !crash_register(object, reg::as(8, reg::kAsTranscfgLo), &value));
  CHECK(crash_register(object, reg::js(2, reg::kJsHeadNextLo), &value) && !crash_register(object, reg::js(3, reg::kJsHeadLo), &value));
  rig->device.stop();
}

void test_device_dumps() {
  auto rig = std::make_unique<Rig>();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  DmaArena scratch;   // (the copies live outside the device's arena, whose allocations are counted at the end)
  ByteBuffer dump(scratch);
  CHECK(!d.copy_crash_dump(dump));
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* target = nullptr;
  MaliBifrostBuffer* heap = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 8192, bo_flag::kNoExec, &target) == VmError::None);
  CHECK(d.create_buffer(*context, 8 * kMiB, bo_flag::kNoExec | bo_flag::kHeap, &heap) == VmError::None);
  // A chain that hangs: the dump is taken before the reset, with the slot's registers as the hang left them.
  rig->jm.hang_chains = 1;
  JobHandle h;
  const uint64_t head = write_chain(jobs, 0, target->gpu_va, 1);
  CHECK(d.submit(*context, Submission{head, false, false}, &h) == SubmitError::None);
  CHECK(d.wait(h, 2'000'000) == driver::FenceStatus::Failed && d.chain_failure(h).error == ChainError::TimedOut);
  CHECK(d.statistics().crash_dumps == 1 && d.statistics().crash_dumps_failed == 0);
  CHECK(d.copy_crash_dump(dump));
  CrashDumpReader reader(dump.view());
  CrashObject object;
  std::vector<CrashObject> objects;
  while (reader.next(&object)) objects.push_back(object);
  CHECK(reader.finished() && objects.size() == 5);   // REG, BOMAP, the two ordinary buffers (the heap has no chunk backed), TRAILER
  CrashRegisterHeader header;
  CHECK(objects.size() == 5 && read_register_header(objects[0], &header) && header.job_chain == head && header.gpu_id == rig->gpu.config.gpu_id);
  CHECK(header.buffers == 2);
  uint32_t value = 0;
  CHECK(crash_register(objects[0], reg::js(1, reg::kJsHeadLo), &value) && value == static_cast<uint32_t>(head));
  CHECK(crash_register(objects[0], reg::kJobIntJsState, &value));
  if (objects.size() == 5) {
    CrashBufferHeader bo;
    CHECK(read_buffer_header(objects[2], &bo) && bo.valid == 1 && (bo.gpu_va == jobs->gpu_va || bo.gpu_va == target->gpu_va));
    const MaliBifrostBuffer* which = bo.gpu_va == jobs->gpu_va ? jobs : target;
    CHECK(objects[2].payload.size() == which->bytes && memcmp(objects[2].payload.data(), which->view().data(), which->bytes) == 0);
    CHECK(objects[1].payload.size() == 3 * 8);   // one page of jobs, two of target
  }
  // A fatal MMU fault: another dump (no job chain address), now with a grown heap chunk among the buffers.
  CHECK(d.submit(*context, Submission{write_chain(jobs, 256, heap->gpu_va + 8, 2), false, false}, &h) == SubmitError::None);
  CHECK(d.wait(h, 1'000'000) == driver::FenceStatus::Done);
  CHECK(d.submit(*context, Submission{write_chain(jobs, 512, 0x9000'0000, 3), false, false}, &h) == SubmitError::None);
  CHECK(d.wait(h, 1'000'000) == driver::FenceStatus::Failed && d.statistics().fatal_faults == 1);
  CHECK(d.statistics().crash_dumps == 2 && d.copy_crash_dump(dump));
  CrashDumpReader second(dump.view());
  objects.clear();
  while (second.next(&object)) objects.push_back(object);
  CHECK(second.finished() && objects.size() == 6 && read_register_header(objects[0], &header) && header.job_chain == 0 && header.buffers == 3);
  CHECK(crash_register(objects[0], reg::as(0, reg::kAsFaultstatus), &value) && (value & 0xF8) == 0xC0);
  d.stop();
  CHECK(!d.copy_crash_dump(dump));
  CHECK(rig->arena.live_device_allocations() == 0 && rig->arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  test_layout();
  test_reader_bounds();
  test_registers();
  test_device_dumps();
  if (g_failed) {
    printf("MaliBifrostCrashDumpTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostCrashDumpTest: all passed\n");
  return 0;
}
