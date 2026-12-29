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

// The kernel-owned GPU context of the Mali CSF driver (MaliValhallCsf/MaliCsfContext) on the board of tests/FakeMaliCsfBoard.hpp: its VM and group,
// memory mapped into the VM, a compute dispatch from encoding to completion (the stream decoded with the document's literal encodings: SET_SB_ENTRY,
// REQ_RESOURCE, the COMPUTE staging registers, RUN_COMPUTE, WAIT, FLUSH_CACHE2, all of docs/Hardware/Arm/MaliValhallCsf.Commands.md on v10), the job
// memory busy while a job runs, a failed job, memory kept when its unmap finds the MMU stuck (handed to the device until its reset), and an
// allocation failure at every step of create().
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeMaliCsfBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfContext.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using drivertest::FakeMaliCsfBoard;

namespace {

int failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

constexpr uint32_t kCsgSyncUpdate = 1u << 28;

bool released(FakeMaliCsfBoard& board) {
  return board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0;
}

uint64_t read64(ByteView v, uint64_t at) {
  uint64_t x = 0;
  for (uint32_t i = 0; i < 8; ++i) x |= uint64_t{v[at + i]} << (8 * i);
  return x;
}

// The firmware model does not run streams: the test finishes the job the way the GPU would, with the seqno in the queue's sync object and
// SYNC_UPDATE on the group.
void complete(FakeMaliCsfBoard& board, MaliCsfDevice& device, uint32_t group, uint64_t seqno) {
  DeviceQueueInfo info;
  CHECK(device.queue_info(group, 0, &info) == Status::Ok);
  for (uint32_t i = 0; i < 8; ++i) info.sync[i] = static_cast<uint8_t>(seqno >> (8 * i));
  board.raise_csg_event(device.scheduler()->slot_of(group), kCsgSyncUpdate);
  device.service();
}

// The stream decoded from the document's encodings (v10): opcode [63:56].
struct Decoded {
  uint32_t regs[96] = {};
  std::vector<std::string> ops;
  uint64_t run = 0, flush = 0;
  uint32_t sb = 0;
  std::vector<uint32_t> waits, requests;
  bool unknown = false;
};
Decoded decode(ByteView stream, uint32_t bytes) {
  Decoded d;
  for (uint32_t at = 0; at + 8 <= bytes; at += 8) {
    const uint64_t w = read64(stream, at);
    const uint32_t op = static_cast<uint32_t>(w >> 56), reg = static_cast<uint32_t>((w >> 48) & 0xFF);
    switch (op) {
      case 0: d.ops.push_back("NOP"); break;
      case 1:
        d.regs[reg] = static_cast<uint32_t>(w);
        d.regs[reg + 1] = static_cast<uint32_t>((w >> 32) & 0xFFFF);
        d.ops.push_back("MOVE48");
        break;
      case 2: d.regs[reg] = static_cast<uint32_t>(w); d.ops.push_back("MOVE32"); break;
      case 3: d.waits.push_back(static_cast<uint32_t>((w >> 16) & 0xFFFF)); d.ops.push_back("WAIT"); break;
      case 4: d.run = w; d.ops.push_back("RUN_COMPUTE"); break;
      case 23: d.sb = static_cast<uint32_t>(w & 0xFF); d.ops.push_back("SET_SB_ENTRY"); break;
      case 34: d.requests.push_back(static_cast<uint32_t>(w & 0xFF)); d.ops.push_back("REQ_RESOURCE"); break;
      case 36: d.flush = w; d.ops.push_back("FLUSH_CACHE2"); break;
      default: d.unknown = true; break;
    }
  }
  return d;
}

void test_dispatch() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  {
    MaliCsfContext context(device, board.arena);
    ContextMemory* early = nullptr;
    CHECK(context.allocate(4096, 0, &early) == Status::InvalidArgument && early == nullptr);   // not created
    CHECK(context.create() == Status::Ok && context.ready() && context.cs_reg_count() >= 8);
    CHECK(context.create() == Status::InvalidArgument);
    MaliCsfVm* vm = device.vm(context.vm());
    CHECK(vm != nullptr);
    ContextMemory* data = nullptr;
    ContextMemory* code = nullptr;
    CHECK(context.allocate(100, kMapNoExec, &data) == Status::Ok && data->bytes() == 4096 && data->va != 0);
    CHECK(context.allocate(4096, kMapReadOnly, &code) == Status::Ok);
    CHECK(vm->translate(data->va) && *vm->translate(data->va) == data->buffer.bus());
    ContextMemory* none = nullptr;
    CHECK(context.allocate(0, 0, &none) == Status::InvalidArgument && none == nullptr);

    const ComputeBuffer buffers[1] = {{0, 0, data->va, 4096}};
    const uint32_t push[2] = {7, 9};
    ComputeDispatch d;
    d.program.code_va = code->va;
    d.program.workgroup[0] = 64;
    d.program.stack_bytes = 64;
    d.buffers = ArrayView<const ComputeBuffer>(buffers, 1);
    d.push_words = ArrayView<const uint32_t>(push, 2);
    d.groups[0] = 16;
    uint64_t fence = 0;
    CHECK(context.submit_dispatch(d, &fence) == Status::Ok && fence == 1);
    device.service();
    // The stream.
    const Decoded s = decode(context.job_stream()->host(), context.job_stream_bytes());
    CHECK(!s.unknown && context.job_stream_bytes() % 64 == 0);
    CHECK(s.ops.size() >= 6 && s.ops[0] == "SET_SB_ENTRY" && s.ops[1] == "REQ_RESOURCE" && s.sb == (1u | 2u << 4));
    CHECK(s.requests.size() == 2 && s.requests[0] == 1 && s.requests[1] == 0);
    const uint64_t srt = uint64_t{s.regs[0]} | uint64_t{s.regs[1]} << 32, fau = uint64_t{s.regs[8]} | uint64_t{s.regs[9]} << 32;
    const uint64_t spd = uint64_t{s.regs[16]} | uint64_t{s.regs[17]} << 32, tsd = uint64_t{s.regs[24]} | uint64_t{s.regs[25]} << 32;
    const ContextMemory* arena = context.job_arena();
    CHECK(srt >= arena->va && srt < arena->va + arena->bytes() && (srt & 63) == 4 && fau >> 56 == 1);
    CHECK(spd >= arena->va && spd < arena->va + arena->bytes() && tsd >= arena->va && tsd < arena->va + arena->bytes());
    CHECK(s.regs[33] == (63u | 1u << 31) && s.regs[37] == 16 && s.regs[38] == 1 && s.regs[39] == 1);
    CHECK((s.run & 0x3FFF) == 1 && ((s.run >> 14) & 3) == 2);
    // FLUSH_CACHE2: L2 clean [1:0], LSC clean [5:4], waits for entry 1 [31:16], signals entry 2 [51:48]... with a flush-ID register that holds 0.
    const uint32_t flush_reg = static_cast<uint32_t>((s.flush >> 40) & 0xFF);
    CHECK(s.flush != 0 && (s.flush & 3) == 1 && ((s.flush >> 4) & 3) == 1 && ((s.flush >> 16) & 0xFFFF) == 2 && s.regs[flush_reg] == 0);
    CHECK(flush_reg < context.cs_reg_count() - 4);
    CHECK(s.waits.size() == 1 && s.waits[0] == 4);
    // The SPD in the arena (host view): Shader, Compute, the program's address.
    const uint64_t spd_at = spd - arena->va;
    CHECK((read64(arena->host(), spd_at) & 0xFF) == (8u | 1u << 4) && read64(arena->host(), spd_at + 8) == code->va);
    // The job memory is busy until the job ends.
    uint64_t second = 0;
    CHECK(context.submit_dispatch(d, &second) == Status::Busy && second == 0);
    CHECK(context.wait(fence, 0) == Status::Timeout);
    complete(board, device, context.group(), 1);
    CHECK(context.wait(fence, 0) == Status::Ok && context.job_error(fence) == JobError::None);
    CHECK(context.submit_dispatch(d, &second) == Status::Ok && second == 2);
    device.service();
    complete(board, device, context.group(), 2);
    CHECK(context.wait(second, 0) == Status::Ok);
    // Bad dispatches are refused before anything is submitted.
    ComputeDispatch bad = d;
    bad.program.code_va = 0;
    CHECK(context.submit_dispatch(bad, &second) == Status::InvalidArgument && second == 0);
    bad = d;
    bad.program.workgroup[0] = 2048;
    CHECK(context.submit_dispatch(bad, &second) == Status::InvalidArgument);
    CHECK(context.submit(0x1000'0020, 64, &second) == Status::InvalidArgument && context.submit(context.job_stream()->va, 12, &second) == Status::InvalidArgument);
    CHECK(context.wait(0, 0) == Status::InvalidArgument);
    // Freeing: the job memory stays; other memory goes.
    const uint32_t count = context.memory_count();
    context.free(const_cast<ContextMemory*>(context.job_stream()));
    CHECK(context.memory_count() == count);
    context.free(code);
    CHECK(context.memory_count() == count - 1);
    context.free(nullptr);
  }
  // The context's destructor gave everything back: only the device's own memory is left; it goes at stop().
  device.stop();
  CHECK(released(board));
}

// The unmap finds the MMU stuck: the memory is not freed, the device keeps it until its next reset.
void test_stuck_unmap() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  {
    MaliCsfContext context(device, board.arena);
    CHECK(context.create() == Status::Ok);
    ContextMemory* data = nullptr;
    CHECK(context.allocate(8192, 0, &data) == Status::Ok);
    // Make the context's AS resident (a job), so that unmaps go through the AS commands.
    const ComputeBuffer buffers[1] = {{0, 0, data->va, 64}};
    ComputeDispatch d;
    d.program.code_va = data->va;
    d.buffers = ArrayView<const ComputeBuffer>(buffers, 1);
    uint64_t fence = 0;
    CHECK(context.submit_dispatch(d, &fence) == Status::Ok);
    device.service();
    const uint64_t live = board.arena.live_device_allocations();
    board.gpu.as_stuck = true;
    context.free(data);
    board.gpu.as_stuck = false;
    const bool resident = device.vm(context.vm()) && device.vm(context.vm())->active_as() >= 0;
    CHECK(resident);   // (the job made the AS resident: the stuck path below is the one taken)
    if (resident) {
      CHECK(device.stale_buffer_count() == 1 && board.arena.live_device_allocations() == live && context.stale_memory_count() == 0);
    } else {
      CHECK(device.stale_buffer_count() == 0 && board.arena.live_device_allocations() == live - 1);
    }
    complete(board, device, context.group(), 1);
    (void)context.wait(fence, 0);
  }
  // A full reset gives the kept buffer back.
  device.request_reset();
  device.service();
  CHECK(device.stale_buffer_count() == 0);
  device.stop();
  CHECK(released(board));
}

// Every allocation of create() failing in turn: the status is passed up and nothing is left.
void test_create_failures() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  {
    // (one context first: the device's containers grow to hold a group and keep that capacity, which is not a leak)
    MaliCsfContext warm(device, board.arena);
    CHECK(warm.create() == Status::Ok);
  }
  device.service();
  const uint64_t before = board.arena.live_device_allocations(), heap = board.arena.live_heap_allocations();
  bool reached = false;
  for (uint32_t n = 0; n < 64 && !reached; ++n) {
    {
      MaliCsfContext context(device, board.arena);
      board.arena.fail_after(n);
      const Status s = context.create();
      board.arena.clear_failures();
      if (s == Status::Ok) {
        reached = true;
      } else {
        CHECK(s == Status::OutOfMemory && !context.ready());
        CHECK(board.arena.live_device_allocations() == before);
      }
    }
    device.service();
    if (board.arena.live_device_allocations() != before || board.arena.live_heap_allocations() != heap)
      printf("  n=%u: device %llu (before %llu), heap %llu (before %llu)\n", n, (unsigned long long)board.arena.live_device_allocations(),
             (unsigned long long)before, (unsigned long long)board.arena.live_heap_allocations(), (unsigned long long)heap);
    CHECK(board.arena.live_device_allocations() == before && board.arena.live_heap_allocations() == heap);
  }
  CHECK(reached);
  // A device that is not running.
  MaliCsfDevice off;
  MaliCsfContext none(off, board.arena);
  CHECK(none.create() == Status::InvalidArgument);
  device.stop();
  CHECK(released(board));
}

}  // namespace

int main() {
  test_dispatch();
  test_stuck_unmap();
  test_create_failures();
  if (failures) {
    printf("MaliCsfContextTest: %d failed\n", failures);
    return 1;
  }
  printf("MaliCsfContextTest: all passed\n");
  return 0;
}
