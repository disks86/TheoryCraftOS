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

// The in-kernel user-space client of the render node (Agx.md 7.3, 9.2, 17): the address plan worked by hand for the reference window and
// others, every refusal; params_global decoded from the encoder's bytes; CPU access across page boundaries; on a running GPU (all four
// firmware combinations) open() checked against the VM's page tables and the queue (zero page read-only, scratch page writable,
// usc_exec_base), buffers in both heaps with their guard pages, zeroed, written and read, released and unmapped (the VM lets the object
// go), heap exhaustion, out of memory at every allocation of open() and allocate(), submits completed by a firmware thread, a submit that
// times out and whose late completion does not satisfy the next one, a refused command buffer, a crash, and nothing left after close.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeAgxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxClient.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTiling.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxVm.hpp"

using namespace agxrig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

template <class T>
void put(std::vector<uint8_t>& b, size_t at, T v) {
  memcpy(b.data() + at, &v, sizeof(T));
}

// One render command (a 64x64 single-sample pass) after its 8-byte header.
std::vector<uint8_t> render_cmdbuf() {
  std::vector<uint8_t> out(8 + 240, 0);
  put<uint16_t>(out, 0, submit::kRender);
  put<uint16_t>(out, 2, 240);
  put<uint16_t>(out, 4, submit::kNoBarrier);
  put<uint16_t>(out, 6, submit::kNoBarrier);
  put<uint32_t>(out, 8 + 0, tiling::kFlagProcessEmptyTiles | tiling::kFlagNoVertexClustering);
  put<uint64_t>(out, 8 + 8, 0x2000000000ull);
  put<uint16_t>(out, 8 + 148, 64);
  put<uint16_t>(out, 8 + 150, 64);
  put<uint16_t>(out, 8 + 152, 1);
  out[8 + 156] = 32;
  out[8 + 157] = 32;
  out[8 + 158] = 1;
  out[8 + 159] = 8;
  return out;
}

void test_plan() {
  AgxAddressPlan p;
  // The reference window (9.1.6, 9.2): worked by hand.
  CHECK(agx_address_plan(vm::kWindowStart, vm::kWindowEnd, vm::kKernelMinBytes, &p) == Status::Ok);
  CHECK(p.zero_page == 0x100000000ull && p.scratch_page == 0x100004000ull && p.printf_buffer == 0x1000000000ull);
  CHECK(p.usc_base == 0x1100000000ull && p.usc_bytes == 0x100000000ull);
  CHECK(p.kernel_start == 0x77ffff8000ull && p.kernel_end == 0x7fffff8000ull);
  // s = 0x12_0000_0000, n = 0x65_ffff_8000: next_pow2(s) = 2^37, largest power of two in n = 2^38, halved = 2^37 = user_start, halved again.
  CHECK(p.user_start == 0x2000000000ull && p.user_bytes == 0x1000000000ull && p.sparse_ro_offset == 0x1000000000ull);
  CHECK(p.user_start + 2 * p.user_bytes <= p.kernel_start);
  // A larger kernel minimum takes its own size; a heap that is not halved twice (2^40 window).
  CHECK(agx_address_plan(0x4000, 1ull << 40, 64ull << 30, &p) == Status::Ok && p.kernel_start == (1ull << 40) - (64ull << 30));
  // s = 2^36 + 8 GiB -> 2^37; n = 2^40 - 64 GiB - s: largest 2^39, halved 2^38 != 2^37.
  CHECK(p.user_start == 1ull << 37 && p.user_bytes == 1ull << 38);
  // vm_start between 2^36 and the next 4 GiB boundary: the USC heap is at that boundary.
  CHECK(agx_address_plan(0x4000, 1ull << 39, 0, &p) == Status::Ok && p.usc_base == 0x1100000000ull);
  CHECK(agx_address_plan(0x100008000ull, 1ull << 40, 0, &p) == Status::Invalid);   // the zero page is outside the window
  CHECK(agx_address_plan(0x4000, 0x4000, 0, &p) == Status::Invalid);
  CHECK(agx_address_plan(0x4000, (1ull << 39) + 0x100, 0, &p) == Status::Invalid);        // misaligned end
  CHECK(agx_address_plan(0x4000, 0x1200000000ull + (32ull << 30), 0, &p) == Status::Invalid);   // no room for a heap
  CHECK(agx_address_plan(0x4000, 1ull << 39, 1ull << 40, &p) == Status::Invalid);         // kernel range larger than the window
  CHECK(p.usc_base == 0 && p.user_bytes == 0);   // a refusal leaves the plan empty
}

void test_params_and_pages() {
  AgxParamsGlobal in;
  in.features = 1;
  in.gpu_generation = 14;
  in.gpu_variant = 'G';
  in.gpu_revision = 0x11;
  in.chip_id = 0x8112;
  in.num_dies = 1;
  in.num_clusters_total = 1;
  in.num_cores_per_cluster = 10;
  in.max_frequency_khz = 1398000;
  in.core_masks[0] = 0x3ff;
  in.core_masks[63] = 0x55;
  in.vm_start = 0x4000;
  in.vm_end = 0x7fffff8000ull;
  in.vm_kernel_min_size = 0x20000000;
  in.max_commands_per_submission = 64;
  in.max_attachments = 16;
  in.command_timestamp_frequency_hz = 1000000000ull;
  uint8_t bytes[uapi::kParamsGlobalBytes];
  agx_encode_params_global(in, ByteView(bytes, sizeof(bytes)));
  AgxParamsGlobal out;
  CHECK(agx_decode_params_global(ConstByteView(bytes, sizeof(bytes)), &out) == Status::Ok);
  CHECK(out.features == 1 && out.gpu_generation == 14 && out.gpu_variant == 'G' && out.chip_id == 0x8112 && out.num_cores_per_cluster == 10 &&
        out.core_masks[0] == 0x3ff && out.core_masks[63] == 0x55 && out.vm_end == 0x7fffff8000ull && out.vm_kernel_min_size == 0x20000000 &&
        out.max_attachments == 16 && out.command_timestamp_frequency_hz == 1000000000ull);
  CHECK(agx_decode_params_global(ConstByteView(bytes, sizeof(bytes) - 1), &out) == Status::Invalid && out.gpu_generation == 0);

  DmaArena arena(8 << 20);
  AgxGemObject gem(arena);
  CHECK(gem.create(3 * uapi::kPageBytes, uapi::kGemWriteback, 0) == Status::Ok);
  std::vector<uint8_t> pattern(2 * uapi::kPageBytes + 40);
  for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<uint8_t>(i * 7 + 3);
  CHECK(agx_gem_fill(gem, 0, gem.size(), 0xEE) == Status::Ok);
  CHECK(agx_gem_write(gem, uapi::kPageBytes - 50, ConstByteView(pattern.data(), pattern.size())) == Status::Ok);
  // Each page holds its part.
  CHECK(gem.page(0)[uapi::kPageBytes - 51] == 0xEE && gem.page(0)[uapi::kPageBytes - 50] == pattern[0] && gem.page(1)[0] == pattern[50] &&
        gem.page(2)[0] == pattern[50 + uapi::kPageBytes] && gem.page(2)[uapi::kPageBytes - 11] == pattern.back() &&
        gem.page(2)[uapi::kPageBytes - 10] == 0xEE);
  std::vector<uint8_t> back(pattern.size());
  CHECK(agx_gem_read(gem, uapi::kPageBytes - 50, ByteView(back.data(), back.size())) == Status::Ok && back == pattern);
  uint8_t one = 0;
  CHECK(agx_gem_read(gem, gem.size(), ByteView(&one, 0)) == Status::Ok);
  CHECK(agx_gem_read(gem, gem.size(), ByteView(&one, 1)) == Status::Range);
  CHECK(agx_gem_write(gem, gem.size() - 1, ConstByteView(pattern.data(), 2)) == Status::Range && gem.page(2)[uapi::kPageBytes - 1] == 0xEE);
  CHECK(agx_gem_fill(gem, UINT64_MAX, 2, 0) == Status::Range);
}

void test_client(const Combo& combo) {
  Rig rig(combo);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  {
    std::unique_ptr<AgxClient> client(new AgxClient(rig.arena, rig.device));
    CHECK(client->open() == Status::Ok && client->opened());
    CHECK(client->open() == Status::Busy);
    const AgxParamsGlobal& params = client->params();
    CHECK(params.gpu_generation == rig.device.params().gpu_generation && params.chip_id == rig.device.params().chip_id &&
          params.vm_end == vm::kWindowEnd && params.num_clusters_total == rig.gpu.identity().clusters);
    CHECK(client->chip_class() == chip_class(rig.gpu.identity().generation, rig.gpu.identity().clusters));
    CHECK(client->plan().usc_base == 0x1100000000ull && client->plan().user_start == 0x2000000000ull);
    SharedPointer<AgxUserVm> vm = client->file()->find_vm(client->vm_id());
    SharedPointer<AgxUserQueue> queue = client->file()->find_queue(client->queue_id());
    CHECK(vm && queue && queue->usc_exec_base() == client->plan().usc_base);
    // The zero page and the scratch page, and nothing after them.
    CHECK(vm && vm->vm().translate(client::kZeroPage).has_value() && vm->vm().translate(client::kScratchPage).has_value() &&
          !vm->vm().translate(client::kScratchPage + uapi::kPageBytes).has_value() && vm->kept_objects() == 2);

    // Buffers in both heaps.
    AgxClientBuffer a, b, u;
    CHECK(client->allocate(100, AgxHeapKind::General, false, &a) == Status::Ok && a.valid() && a.mapped == uapi::kPageBytes);
    CHECK(client->allocate(3 * uapi::kPageBytes + 1, AgxHeapKind::General, true, &b) == Status::Ok && b.mapped == 4 * uapi::kPageBytes);
    CHECK(client->allocate(4096, AgxHeapKind::Usc, false, &u) == Status::Ok);
    CHECK(a.gpu >= client->plan().user_start && b.gpu >= a.gpu + a.mapped + client::kGuardBytes &&
          b.gpu + b.mapped <= client->plan().user_start + client->plan().user_bytes);
    uint32_t offset = 0;
    CHECK(client->usc_offset(u.gpu, &offset) && u.gpu == client->plan().usc_base + offset && !client->usc_offset(a.gpu, &offset));
    CHECK(!client->usc_offset(client->plan().usc_base + client->plan().usc_bytes, &offset));
    // Mapped to the object's pages; the guard page after each is not.
    CHECK(vm->vm().translate(a.gpu).value() == a.gem->pages()[0] && !vm->vm().translate(a.gpu + a.mapped).has_value());
    CHECK(vm->vm().translate(b.gpu + 3 * uapi::kPageBytes).value() == b.gem->pages()[3] && !vm->vm().translate(b.gpu + b.mapped).has_value());
    // Zeroed, then written and read back by the CPU.
    std::vector<uint8_t> zero(b.mapped, 0), got(b.mapped, 1);
    CHECK(b.read(0, ByteView(got.data(), got.size())) == Status::Ok && got == zero);
    const uint8_t text[] = {1, 2, 3, 4, 5};
    uint8_t read_back[5] = {};
    CHECK(a.write(98, ConstByteView(text, 5)) == Status::Ok && a.read(98, ByteView(read_back, 5)) == Status::Ok && memcmp(text, read_back, 5) == 0);
    CHECK(a.write(a.mapped - 2, ConstByteView(text, 5)) == Status::Range);
    CHECK(client->live_buffers() == 3 && vm->kept_objects() == 5);
    CHECK(client->allocate(0, AgxHeapKind::General, false, &a) == Status::Invalid && !a.valid());
    // Released: unmapped, the handle closed, the VM lets the pages go, the address range is reused.
    const uint64_t old_a = b.gpu;
    client->release(b);
    CHECK(!b.valid() && !vm->vm().translate(old_a).has_value() && vm->kept_objects() == 4 && client->live_buffers() == 2);
    client->release(b);   // an empty buffer
    AgxClientBuffer c;
    CHECK(client->allocate(uapi::kPageBytes, AgxHeapKind::General, false, &c) == Status::Ok && c.gpu == old_a);
    client->release(c);
    // The USC heap is 4 GiB: a buffer larger than that does not fit.
    CHECK(client->allocate(client::kUscHeapBytes, AgxHeapKind::Usc, false, &c) == Status::OutOfMemory && !c.valid() && client->live_buffers() == 2);

    // Out of memory at every allocation of allocate(): nothing stays.
    for (uint32_t n = 0;; ++n) {
      const uint64_t heap = rig.arena.live_heap_allocations(), device = rig.arena.live_device_allocations();
      const uint32_t kept = vm->kept_objects();
      rig.arena.fail_after(n);
      const Status status = client->allocate(2 * uapi::kPageBytes, AgxHeapKind::General, false, &c);
      rig.arena.clear_failures();
      if (status == Status::Ok) {
        client->release(c);
        CHECK(rig.arena.live_heap_allocations() == heap && rig.arena.live_device_allocations() == device);
        break;
      }
      CHECK(status == Status::OutOfMemory && !c.valid() && client->live_buffers() == 2 && vm->kept_objects() == kept);
      CHECK(rig.arena.live_heap_allocations() == heap && rig.arena.live_device_allocations() == device);
    }

    // Submits, completed by the firmware thread.
    const std::vector<uint8_t> cmdbuf = render_cmdbuf();
    {
      FirmwareThread firmware(rig);
      for (int i = 0; i < 3; ++i) CHECK(client->submit(ConstByteView(cmdbuf.data(), cmdbuf.size())) == Status::Ok);
      CHECK(client->submits() == 3);
    }
    // A command buffer the kernel refuses; an empty one.
    std::vector<uint8_t> bad = cmdbuf;
    put<uint16_t>(bad, 0, 9);
    CHECK(client->submit(ConstByteView(bad.data(), bad.size())) == Status::Invalid);
    CHECK(client->submit(ConstByteView()) == Status::Invalid && client->submits() == 3);
    // No firmware: the wait times out; the late completion does not satisfy the next submit, which waits for its own.
    CHECK(client->submit(ConstByteView(cmdbuf.data(), cmdbuf.size()), 20000) == Status::TimedOut);
    rig.complete_all();
    CHECK(client->submit(ConstByteView(cmdbuf.data(), cmdbuf.size()), 20000) == Status::TimedOut);
    {
      FirmwareThread firmware(rig);
      CHECK(client->submit(ConstByteView(cmdbuf.data(), cmdbuf.size())) == Status::Ok);
    }
    client->release(a);
    client->release(u);
    vm = SharedPointer<AgxUserVm>();
    queue = SharedPointer<AgxUserQueue>();
    client->close();
    CHECK(!client->opened() && client->file() == nullptr);
    client->close();
    rig.device.reap();
    CHECK(rig.device.submits_in_flight() == 0);
    // Reopened after close.
    CHECK(client->open() == Status::Ok);
    client->close();
    rig.device.reap();
  }

  // Out of memory at every allocation of open(): closed. (The queue's firmware context is destroyed lazily, 10.10, so the device keeps
  // memory until it runs the next DestroyContext; the baseline after detach shows that nothing leaked.)
  for (uint32_t n = 0;; ++n) {
    std::unique_ptr<AgxClient> client(new AgxClient(rig.arena, rig.device));
    rig.arena.fail_after(n);
    const Status status = client->open();
    rig.arena.clear_failures();
    if (status == Status::Ok) {
      client->close();
      rig.device.reap();
      break;
    }
    CHECK(status == Status::OutOfMemory && !client->opened() && client->file() == nullptr);
    rig.device.reap();
  }

  // After a crash: refused.
  rig.device.crashed(ConstByteView());
  {
    std::unique_ptr<AgxClient> client(new AgxClient(rig.arena, rig.device));
    CHECK(client->open() == Status::NoDevice && !client->opened());
  }
  rig.device.detach();
  CHECK(rig.gpu.stop() == Status::Ok);
  CHECK(rig.back_to_baseline());
}

}  // namespace

int main() {
  test_plan();
  test_params_and_pages();
  for (const Combo& combo : kCombos) test_client(combo);
  if (g_failed) {
    printf("AgxClientTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxClientTest: all passed\n");
  return 0;
}
