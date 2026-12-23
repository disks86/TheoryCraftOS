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

// Host test of the /dev/kfd rules (AmdgpuCore.md 17.2, Kfd.md): the CRC-16 against its published check value and the gpu_id words,
// uniqueness and the zero rule; the node sizes of 17.2.4 worked by hand for GC 9, 10.1 (with the 0x7000 cap), 11 and 12.5, and the
// versions without CWSR or beyond the formulas; the apertures per generation and their 56-byte encoding; the mmap offsets and mapping
// rules; the doorbell slice and offset; CREATE_QUEUE (decode at the Kfd.md offsets, truncation, every argument rule with its errno,
// the SDMA engine bound, every exact-mapping rule against a model VM, including GFX 7/8 AQL and multi-XCC CWSR); ALLOC_MEMORY_OF_GPU
// (every rule and the handle); and the events (signal page, IDs, limits, CPU and GPU signalling with full and partial IDs and the
// exhaustive fallback, ages, auto-reset, reset and VM-fault data, wait any/all/poll/time-out, destroy during a wait, and signals and
// waits from several threads).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfd.hpp"

using namespace hardware::amd_core;
namespace kfd = hardware::amd_core::uapi::kfd;
using namespace hardware::amd_core::uapi_err;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ByteView bv(std::vector<uint8_t>& b) { return ByteView(b.data(), b.size()); }
ConstByteView cv(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

void put(std::vector<uint8_t>& b, size_t at, uint64_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t get(const std::vector<uint8_t>& b, size_t at, int bytes) {
  uint64_t v = 0;
  for (int i = 0; i < bytes; ++i) v |= uint64_t{b[at + i]} << (8 * i);
  return v;
}

struct RealTime final : hardware::driver::ITimeSource {
  uint64_t now_us() const override {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

// --- gpu_id ---

void test_gpu_id() {
  const char* check = "123456789";
  CHECK(kfd_crc16(0, ConstByteView(reinterpret_cast<const uint8_t*>(check), 9)) == 0xBB3D);   // CRC-16/ARC check value
  CHECK(kfd_crc16(0, ConstByteView()) == 0);

  KfdGpuIdentity gpu;
  gpu.devfn = 0x08;
  gpu.subsystem_vendor = 0x1002;
  gpu.subsystem_device = 0x0123;
  gpu.domain = 0;
  gpu.device_id = 0x1586;
  gpu.bus = 0xC3;
  gpu.local_mem_bytes = 0x1'2000'0000ull;
  gpu.first_xcc = 0;
  gpu.xcc_count = 1;
  // The eight words of 17.2.2, little-endian, through the same CRC.
  std::vector<uint8_t> words(32, 0);
  put(words, 0, 0x08, 4);
  put(words, 4, 0x1002 | (0x0123u << 16), 4);
  put(words, 8, 0, 4);
  put(words, 12, 0x1586, 4);
  put(words, 16, 0xC3, 4);
  put(words, 20, 0x2000'0000, 4);
  put(words, 24, 0x1, 4);
  put(words, 28, 0 | (1u << 16), 4);
  const uint32_t hash = kfd_gpu_id_hash(gpu);
  CHECK(hash == kfd_crc16(0, cv(words)));
  gpu.xcc_count = 2;
  CHECK(kfd_gpu_id_hash(gpu) != hash);

  const uint32_t none[] = {0};
  CHECK(*kfd_assign_gpu_id(0x1234, ArrayView<const uint32_t>(none, 0)) == 0x1234);
  CHECK(*kfd_assign_gpu_id(0, ArrayView<const uint32_t>(none, 0)) == 1);
  const uint32_t taken[] = {0x1234, 0x1235};
  CHECK(*kfd_assign_gpu_id(0x1234, taken) == 0x1236);
  const uint32_t top[] = {0xFFFF, 1};
  CHECK(*kfd_assign_gpu_id(0xFFFF, top) == 2);   // past 0xFFFF to 1 (taken), then 2
  const uint32_t run[] = {7, 8, 9, 10};   // a run of taken values right after the hash
  CHECK(*kfd_assign_gpu_id(7, run) == 11);
}

// --- node sizes ---

void test_node_sizes() {
  KfdNodeShape n;
  n.gfx_target_version = 90000;   // Vega 10: 64 CUs, 4 engines of 1 array
  n.cu_per_xcc = 64;
  n.array_count = 4;
  n.simd_arrays_per_engine = 1;
  n.lds_size_kb = 64;
  Optional<KfdNodeSizes> s = kfd_node_sizes(n);
  CHECK(s && s->cwsr);
  CHECK(s->waves == 2048);                       // min(64 * 40, 4 * 512)
  CHECK(s->ctl_stack_bytes == 0x5000);           // page_align(40 + 2048 * 8 + 8)
  CHECK(s->wg_data_bytes == 340 * 1024);         // 256 + 16 + 64 + 4 KiB
  CHECK(s->cwsr_bytes == 0x5000 + 64 * 340 * 1024);
  CHECK(s->debug_memory_bytes == 2048 * 32);

  n.gfx_target_version = 90008;   // bigger VGPRs; few CUs: the CU bound wins
  n.cu_per_xcc = 8;
  s = kfd_node_sizes(n);
  CHECK(s && s->waves == 320 && s->wg_data_bytes == (512 + 16 + 64 + 4) * 1024);

  n.gfx_target_version = 100100;  // Navi 10: CUs * 32, 12 bytes a wave, capped at 0x7000
  n.cu_per_xcc = 80;
  s = kfd_node_sizes(n);
  CHECK(s && s->waves == 2560 && s->ctl_stack_bytes == 0x7000);
  n.cu_per_xcc = 40;
  s = kfd_node_sizes(n);
  CHECK(s && s->ctl_stack_bytes == 0x4000);      // page_align(40 + 1280 * 12 + 8) = 16384

  n.gfx_target_version = 110000;  // GC 11.0.0, 48 CUs
  n.cu_per_xcc = 48;
  s = kfd_node_sizes(n);
  CHECK(s && s->waves == 1536 && s->ctl_stack_bytes == 0x5000);
  CHECK(s->wg_data_bytes == (384 + 16 + 64 + 4) * 1024);
  CHECK(s->cwsr_bytes == 0x5000 + 48 * 468 * 1024);
  CHECK(s->debug_memory_bytes == 49152);

  n.gfx_target_version = 120500;  // GC 12.5: CUs * 64, the node's LDS, bigger SGPR and hardware-register areas
  n.cu_per_xcc = 4;
  n.lds_size_kb = 160;
  s = kfd_node_sizes(n);
  CHECK(s && s->waves == 256 && s->wg_data_bytes == (512 + 32 + 160 + 32) * 1024);
  CHECK(s->ctl_stack_bytes == 0x1000);           // page_align(40 + 256 * 12 + 8) = 4096

  n.gfx_target_version = 120502;
  CHECK(!kfd_node_sizes(n));
  n.gfx_target_version = 80000;   // before Carrizo
  s = kfd_node_sizes(n);
  CHECK(s && !s->cwsr && s->cwsr_bytes == 0 && s->ctl_stack_bytes == 0);
  n.gfx_target_version = 80001;
  n.simd_arrays_per_engine = 0;
  CHECK(!kfd_node_sizes(n));
  n.simd_arrays_per_engine = 1;
  n.page_bytes = 3000;
  CHECK(!kfd_node_sizes(n));
  CHECK(kfd_eop_bytes(false) == 4096 && kfd_eop_bytes(true) == 0x8000);
}

// --- apertures, mmap, doorbells ---

void test_apertures() {
  KfdApertureInputs in;
  in.gpu = KfdApertureClass::kCikVi;
  in.vm_bytes = 1ull << 40;
  KfdApertures a = kfd_apertures(in);
  CHECK(a.lds_base == 0x2000000000000000ull && a.lds_limit == 0x20000000FFFFFFFFull);
  CHECK(a.scratch_base == 0x2000000100000000ull && a.scratch_limit == 0x20000001FFFFFFFFull);
  CHECK(a.gpuvm_base == 0x10000 && a.gpuvm_limit == (1ull << 40) - 1);

  in.gpu = KfdApertureClass::kGc9To12_0;
  in.vm_bytes = 1ull << 48;
  in.hole_start = 1ull << 47;
  a = kfd_apertures(in);
  CHECK(a.lds_base == 0x0001000000000000ull && a.lds_limit == 0x00010000FFFFFFFFull);
  CHECK(a.scratch_base == 0x0002000000000000ull && a.scratch_limit == 0x00020000FFFFFFFFull);
  CHECK(a.gpuvm_base == 0x10000 && a.gpuvm_limit == (1ull << 47) - 1);
  in.vm_bytes = 1ull << 44;   // a VM below the hole
  CHECK(kfd_apertures(in).gpuvm_limit == (1ull << 44) - 1);

  in.gpu = KfdApertureClass::kGc12_1;
  in.vm_bytes = 1ull << 48;
  in.shared_base = 0x1000'0000'0000ull;
  in.shared_limit = 0x1000'FFFF'FFFFull;
  in.private_base = 0x2000'0000'0000ull;
  in.private_limit = 0x2000'FFFF'FFFFull;
  a = kfd_apertures(in);
  CHECK(a.lds_base == in.shared_base && a.scratch_limit == in.private_limit && a.gpuvm_limit == (1ull << 47) - 1);

  std::vector<uint8_t> out(56, 0xCC);
  CHECK(kfd_encode_apertures(a, 0xBEEF, bv(out)));
  CHECK(get(out, 0, 8) == in.shared_base && get(out, 0x28, 8) == (1ull << 47) - 1);
  CHECK(get(out, 0x30, 4) == 0xBEEF && get(out, 0x34, 4) == 0);
  CHECK(!kfd_encode_apertures(a, 1, ByteView(out.data(), 55)));
}

void test_mmap_and_doorbells() {
  const uint64_t db = kfd_mmap_offset(KfdMmapType::kDoorbell, 0xABCD);
  CHECK(db == (3ull << 62 | 0xABCDull << 46));
  CHECK(kfd_mmap_type(db) == KfdMmapType::kDoorbell && kfd_mmap_gpu_id(db) == 0xABCD);
  CHECK(kfd_mmap_offset(KfdMmapType::kMmio, 0x1'2345, 0x123) == (0x2345ull << 46 | 0x123));   // gpu_id is 16 bits

  const uint64_t slice9 = kfd_doorbell_slice_bytes(true, false, 0, 4096);
  CHECK(slice9 == 8192);
  CHECK(kfd_doorbell_slice_bytes(false, false, 0, 4096) == 4096);
  CHECK(kfd_doorbell_slice_bytes(true, false, 0, 65536) == 65536);
  CHECK(kfd_doorbell_slice_bytes(true, true, 0x4000, 4096) == 0x4000);
  CHECK(kfd_queue_doorbell_offset(0xABCD, true, 0x806, slice9) == (db | (0x806 * 4) % 8192));
  CHECK(kfd_queue_doorbell_offset(0xABCD, false, 0x806, 4096) == db);

  CHECK(kfd_check_mmap(db, slice9, true, slice9, 4096) == 0);
  CHECK(kfd_check_mmap(db, 4096, true, slice9, 4096) == kEinval);
  CHECK(kfd_check_mmap(db, slice9, false, slice9, 4096) == kEnodev);
  const uint64_t mmio = kfd_mmap_offset(KfdMmapType::kMmio, 0xABCD);
  CHECK(kfd_check_mmap(mmio, 4096, true, slice9, 4096) == 0);
  CHECK(kfd_check_mmap(mmio, 8192, true, slice9, 4096) == kEinval);
  CHECK(kfd_check_mmap(mmio, 65536, true, slice9, 65536) == kEinval);   // only with 4 KiB pages
  CHECK(kfd_check_mmap(mmio, 4096, false, slice9, 4096) == kEnodev);
  CHECK(kfd_check_mmap(kfd_mmap_offset(KfdMmapType::kEvents, 1), 4096, true, slice9, 4096) == kEinval);
  CHECK(kfd_check_mmap(kfd_mmap_offset(KfdMmapType::kReservedMem, 1), 4096, true, slice9, 4096) == kEinval);
}

// --- CREATE_QUEUE ---

struct ModelVm final : IKfdVm {
  std::vector<KfdMapping> maps;
  void add(uint64_t va, uint64_t bytes) { maps.push_back({va >> 12, (va + bytes - 1) >> 12}); }
  Optional<KfdMapping> lookup(uint64_t va) override {
    const uint64_t page = va >> 12;
    for (const KfdMapping& m : maps)
      if (page >= m.first_page && page <= m.last_page) return m;
    return {};
  }
};

KfdCreateQueueArgs good_queue() {
  KfdCreateQueueArgs a;
  a.ring_base_address = 0x10'0000;
  a.write_pointer_address = 0x20'0000;
  a.read_pointer_address = 0x21'0000;
  a.ring_size = 0x10000;
  a.gpu_id = 0x1234;
  a.queue_type = kfd::kKfdIocQueueTypeComputeAql;
  a.queue_percentage = 100;
  a.queue_priority = 7;
  a.eop_buffer_address = 0x30'0000;
  a.eop_buffer_size = 4096;
  a.ctx_save_restore_address = 0x100'0000;
  a.ctx_save_restore_size = 0x50'0000;
  a.ctl_stack_size = 0x5000;
  return a;
}

KfdNodeQueueInfo node_info() {
  KfdNodeQueueInfo n;
  n.gfx_target_version = 110000;
  n.eop_bytes = 4096;
  n.ctl_stack_bytes = 0x5000;
  n.cwsr_bytes = 0x40'0000;
  n.debug_memory_bytes = 0xC000;
  n.xcc_count = 1;
  n.sdma_engines = 2;
  n.xgmi_sdma_engines = 0;
  return n;
}

ModelVm vm_for(const KfdCreateQueueArgs& a, const KfdNodeQueueInfo& n) {
  ModelVm vm;
  vm.add(a.write_pointer_address, 4096);
  vm.add(a.read_pointer_address, 4096);
  vm.add(a.ring_base_address, (a.ring_size + a.metadata_ring_size + 4095) & ~4095ull);
  vm.add(a.eop_buffer_address, 4096);
  vm.add(a.ctx_save_restore_address, ((uint64_t{a.ctx_save_restore_size} + n.debug_memory_bytes) * n.xcc_count + 4095) & ~4095ull);
  return vm;
}

void test_create_queue_decode() {
  std::vector<uint8_t> b(96, 0);
  // Offsets typed from Kfd.md.
  put(b, 0x00, 0x1111, 8);
  put(b, 0x08, 0x2222, 8);
  put(b, 0x10, 0x3333, 8);
  put(b, 0x20, 0x4000, 4);
  put(b, 0x24, 0xBEEF, 4);
  put(b, 0x28, 2, 4);
  put(b, 0x2C, 0x0250, 4);
  put(b, 0x30, 9, 4);
  put(b, 0x38, 0x5555, 8);
  put(b, 0x40, 0x6666, 8);
  put(b, 0x48, 0x7777, 8);
  put(b, 0x50, 0x8888, 4);
  put(b, 0x54, 0x9999, 4);
  put(b, 0x58, 3, 4);
  put(b, 0x5C, 0x800, 4);
  KfdCreateQueueArgs a;
  CHECK(kfd_decode_create_queue(cv(b), a));
  CHECK(a.ring_base_address == 0x1111 && a.write_pointer_address == 0x2222 && a.read_pointer_address == 0x3333);
  CHECK(a.ring_size == 0x4000 && a.gpu_id == 0xBEEF && a.queue_type == 2 && a.queue_percentage == 0x250 && a.queue_priority == 9);
  CHECK(a.eop_buffer_address == 0x5555 && a.eop_buffer_size == 0x6666 && a.ctx_save_restore_address == 0x7777);
  CHECK(a.ctx_save_restore_size == 0x8888 && a.ctl_stack_size == 0x9999 && a.sdma_engine_id == 3 && a.metadata_ring_size == 0x800);
  CHECK(!kfd_decode_create_queue(ConstByteView(b.data(), 95), a));
  CHECK(kfd_encode_create_queue_result(bv(b), 42, 0xC000'1234'0000'0800ull));
  CHECK(get(b, 0x34, 4) == 42 && get(b, 0x18, 8) == 0xC000'1234'0000'0800ull);
  CHECK(!kfd_encode_create_queue_result(ByteView(b.data(), 0x30), 1, 1));

  // Every bit of a good request flipped: decoding works, the rules give 0 or one of their errno values, and the buffer checks
  // against the good VM give 0 or EINVAL.
  std::vector<uint8_t> g(96, 0);
  const KfdCreateQueueArgs good = good_queue();
  put(g, 0x00, good.ring_base_address, 8);
  put(g, 0x08, good.write_pointer_address, 8);
  put(g, 0x10, good.read_pointer_address, 8);
  put(g, 0x20, good.ring_size, 4);
  put(g, 0x24, good.gpu_id, 4);
  put(g, 0x28, good.queue_type, 4);
  put(g, 0x2C, good.queue_percentage, 4);
  put(g, 0x30, good.queue_priority, 4);
  put(g, 0x38, good.eop_buffer_address, 8);
  put(g, 0x40, good.eop_buffer_size, 8);
  put(g, 0x48, good.ctx_save_restore_address, 8);
  put(g, 0x50, good.ctx_save_restore_size, 4);
  put(g, 0x54, good.ctl_stack_size, 4);
  const KfdNodeQueueInfo n = node_info();
  ModelVm vm = vm_for(good, n);
  for (size_t bit = 0; bit < g.size() * 8; ++bit) {
    std::vector<uint8_t> f = g;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    KfdCreateQueueArgs x;
    CHECK(kfd_decode_create_queue(cv(f), x));
    KfdQueueProperties q;
    const int err = kfd_queue_properties(x, 1ull << 47, q);
    CHECK(err == 0 || err == kEinval || err == kEfault || err == kEnotsupp);
    if (err == 0) {
      const int buffers = kfd_check_queue_buffers(vm, q, n);
      CHECK(buffers == 0 || buffers == kEinval);
    }
  }
}

void test_create_queue_rules() {
  const uint64_t limit = 1ull << 47;
  KfdQueueProperties q;
  KfdCreateQueueArgs a = good_queue();
  a.queue_percentage = 0x0350;   // 80 %, XCC 3
  CHECK(kfd_queue_properties(a, limit, q) == 0);
  CHECK(q.kind == KfdQueueKind::kCompute && q.aql && q.active && q.percentage == 0x50 && q.target_xcc == 3 && q.priority == 7);
  a = good_queue();
  a.queue_percentage = 101;
  CHECK(kfd_queue_properties(a, limit, q) == kEinval);
  a.queue_percentage = 0xFF64;   // bits 15:8 are not the percentage
  CHECK(kfd_queue_properties(a, limit, q) == 0);
  a = good_queue();
  a.queue_priority = 16;
  CHECK(kfd_queue_properties(a, limit, q) == kEinval);
  a = good_queue();
  a.ring_base_address = limit - 4;
  CHECK(kfd_queue_properties(a, limit, q) == kEfault);
  a = good_queue();
  a.ring_size = 0x3000;
  CHECK(kfd_queue_properties(a, limit, q) == kEinval);
  a.ring_size = 0;
  CHECK(kfd_queue_properties(a, limit, q) == 0 && q.ring_size == 1024);
  a.ring_size = 512;
  CHECK(kfd_queue_properties(a, limit, q) == 0 && q.ring_size == 1024);
  a = good_queue();
  a.metadata_ring_size = 0x300;
  CHECK(kfd_queue_properties(a, limit, q) == kEinval);
  a.metadata_ring_size = 0x400;
  CHECK(kfd_queue_properties(a, limit, q) == 0 && q.metadata_ring_size == 0x400);
  a.queue_type = kfd::kKfdIocQueueTypeCompute;   // metadata is AQL only
  CHECK(kfd_queue_properties(a, limit, q) == 0 && q.metadata_ring_size == 0 && !q.aql);
  a = good_queue();
  a.read_pointer_address = limit - 2;
  CHECK(kfd_queue_properties(a, limit, q) == kEfault);
  a = good_queue();
  a.write_pointer_address = ~0ull;
  CHECK(kfd_queue_properties(a, limit, q) == kEfault);
  a = good_queue();
  a.eop_buffer_address = limit;
  CHECK(kfd_queue_properties(a, limit, q) == kEfault);
  a = good_queue();
  a.ctx_save_restore_address = limit - 3;
  CHECK(kfd_queue_properties(a, limit, q) == kEfault);
  a = good_queue();
  a.queue_type = 5;
  CHECK(kfd_queue_properties(a, limit, q) == kEnotsupp);
  a.queue_priority = 99;   // the priority is checked before the type
  CHECK(kfd_queue_properties(a, limit, q) == kEinval);
  // Inactive queues.
  a = good_queue();
  a.queue_percentage = 0;
  CHECK(kfd_queue_properties(a, limit, q) == 0 && !q.active);
  a = good_queue();
  a.ring_base_address = 0;
  CHECK(kfd_queue_properties(a, limit, q) == 0 && !q.active);
  // Kinds.
  const uint32_t types[] = {kfd::kKfdIocQueueTypeSdma, kfd::kKfdIocQueueTypeSdmaXgmi, kfd::kKfdIocQueueTypeSdmaByEngId};
  const KfdQueueKind kinds[] = {KfdQueueKind::kSdma, KfdQueueKind::kSdmaXgmi, KfdQueueKind::kSdmaByEngineId};
  for (int i = 0; i < 3; ++i) {
    a = good_queue();
    a.queue_type = types[i];
    CHECK(kfd_queue_properties(a, limit, q) == 0 && q.kind == kinds[i]);
  }
  // The SDMA engine bound.
  KfdNodeQueueInfo n = node_info();
  n.xgmi_sdma_engines = 4;
  q.kind = KfdQueueKind::kSdmaByEngineId;
  q.sdma_engine_id = 5;
  CHECK(kfd_check_sdma_engine(q, n) == 0);
  q.sdma_engine_id = 6;
  CHECK(kfd_check_sdma_engine(q, n) == kEinval);
  q.kind = KfdQueueKind::kSdma;
  CHECK(kfd_check_sdma_engine(q, n) == 0);
}

void test_queue_buffers() {
  const uint64_t limit = 1ull << 47;
  const KfdNodeQueueInfo n = node_info();
  KfdCreateQueueArgs a = good_queue();
  KfdQueueProperties q;
  CHECK(kfd_queue_properties(a, limit, q) == 0);
  ModelVm vm = vm_for(a, n);
  CHECK(kfd_check_queue_buffers(vm, q, n) == 0);

  // Each buffer: not starting its mapping, too short, too long, missing.
  ModelVm bad = vm;
  bad.maps[0] = {0x20'0000 >> 12, (0x20'0000 >> 12) + 1};   // write pointer mapping of two pages
  CHECK(kfd_check_queue_buffers(bad, q, n) == kEinval);
  bad = vm;
  bad.maps.erase(bad.maps.begin() + 1);                     // no read pointer mapping
  CHECK(kfd_check_queue_buffers(bad, q, n) == kEinval);
  bad = vm;
  bad.maps[2].first_page -= 1;                              // ring inside a bigger mapping
  CHECK(kfd_check_queue_buffers(bad, q, n) == kEinval);
  bad = vm;
  bad.maps[2].last_page -= 1;                               // ring mapping too short
  CHECK(kfd_check_queue_buffers(bad, q, n) == kEinval);
  bad = vm;
  bad.maps[3].last_page += 1;                               // EOP mapping longer than its page-aligned size
  CHECK(kfd_check_queue_buffers(bad, q, n) == kEinval);
  bad = vm;
  bad.maps[4].last_page -= 1;                               // CWSR mapping too short
  CHECK(kfd_check_queue_buffers(bad, q, n) == kEinval);

  KfdQueueProperties w = q;
  w.eop_size = 2048;   // below the node's EOP size
  CHECK(kfd_check_queue_buffers(vm, w, n) == kEinval);
  w = q;
  w.eop_address = 0;   // no EOP buffer: allowed
  CHECK(kfd_check_queue_buffers(vm, w, n) == 0);
  w = q;
  w.ctl_stack_size = 0x4000;
  CHECK(kfd_check_queue_buffers(vm, w, n) == kEinval);
  w = q;
  w.ctx_save_size = n.cwsr_bytes - 1;
  CHECK(kfd_check_queue_buffers(vm, w, n) == kEinval);
  w = q;
  w.ctx_save_size = 0xFFFF'FFFFu;   // (size + debugger) * XCCs overflows nothing, but the mapping does not match
  CHECK(kfd_check_queue_buffers(vm, w, n) == kEinval);

  // The ring includes the AQL metadata ring.
  a = good_queue();
  a.metadata_ring_size = 0x1000;
  CHECK(kfd_queue_properties(a, limit, q) == 0);
  vm = vm_for(a, n);
  CHECK(kfd_check_queue_buffers(vm, q, n) == 0);
  // GFX 7/8 AQL queues appear twice their size: the mapping is half the ring.
  KfdNodeQueueInfo gfx8 = n;
  gfx8.gfx_target_version = 80003;
  a = good_queue();
  CHECK(kfd_queue_properties(a, limit, q) == 0);
  vm = vm_for(a, gfx8);
  CHECK(kfd_check_queue_buffers(vm, q, gfx8) == kEinval);
  vm.maps[2].last_page = vm.maps[2].first_page + (0x8000 >> 12) - 1;
  CHECK(kfd_check_queue_buffers(vm, q, gfx8) == 0);
  // Four XCCs: the CWSR mapping covers (size + debugger area) * 4.
  KfdNodeQueueInfo xcc4 = n;
  xcc4.xcc_count = 4;
  a = good_queue();
  CHECK(kfd_queue_properties(a, limit, q) == 0);
  vm = vm_for(a, n);
  CHECK(kfd_check_queue_buffers(vm, q, xcc4) == kEinval);
  vm = vm_for(a, xcc4);
  CHECK(kfd_check_queue_buffers(vm, q, xcc4) == 0);
  // A CWSR area in SVM memory instead of a buffer mapping.
  struct Svm final : IKfdQueueSvm {
    bool covered = false;
    uint64_t first = 0, pages = 0;
    bool cwsr_covered(uint64_t f, uint64_t p) override {
      first = f;
      pages = p;
      return covered;
    }
  } svm;
  vm = vm_for(a, n);
  vm.maps.pop_back();
  CHECK(kfd_check_queue_buffers(vm, q, n) == kEinval);
  CHECK(kfd_check_queue_buffers(vm, q, n, &svm) == kEinval && svm.first == (0x100'0000 >> 12) && svm.pages == (0x50C000 >> 12));
  svm.covered = true;
  CHECK(kfd_check_queue_buffers(vm, q, n, &svm) == 0);
  // SDMA queues have no EOP or CWSR buffers.
  a = good_queue();
  a.queue_type = kfd::kKfdIocQueueTypeSdma;
  a.eop_buffer_address = a.ctx_save_restore_address = 0;
  a.ctl_stack_size = 0;
  CHECK(kfd_queue_properties(a, limit, q) == 0);
  vm = vm_for(good_queue(), n);
  CHECK(kfd_check_queue_buffers(vm, q, n) == 0);
}

// --- ALLOC_MEMORY_OF_GPU ---

struct ModelSvm final : IKfdSvmRanges {
  uint64_t first = 0, last = 0;
  bool any = false;
  bool overlaps(uint64_t f, uint64_t l) override { return any && f <= last && l >= first; }
};

void test_alloc() {
  std::vector<uint8_t> b(40, 0);
  put(b, 0x00, 0x7000'0000, 8);
  put(b, 0x08, 0x20'0000, 8);
  put(b, 0x18, 0x5555'0000, 8);
  put(b, 0x20, 0x1234, 4);
  put(b, 0x24, kfd::kKfdIocAllocMemFlagsVram | kfd::kKfdIocAllocMemFlagsWritable, 4);
  KfdAllocArgs a;
  CHECK(kfd_decode_alloc_memory(cv(b), a));
  CHECK(a.va_addr == 0x7000'0000 && a.size == 0x20'0000 && a.mmap_offset == 0x5555'0000 && a.gpu_id == 0x1234);
  CHECK(!kfd_decode_alloc_memory(ConstByteView(b.data(), 39), a));
  CHECK(kfd_encode_alloc_memory_result(bv(b), kfd_memory_handle(0x1234, 9), 0x9000));
  CHECK(get(b, 0x10, 8) == (0x1234ull << 32 | 9) && get(b, 0x18, 8) == 0x9000);
  CHECK(kfd_handle_gpu_id(kfd_memory_handle(0x1234, 9)) == 0x1234 && kfd_handle_index(kfd_memory_handle(0x1234, 9)) == 9);

  KfdAllocDevice d;
  d.doorbell_slice_bytes = 8192;
  ModelSvm svm;
  CHECK(kfd_check_alloc_memory(a, d, svm) == 0);
  KfdAllocArgs x = a;
  x.size = 0;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEinval);
  x = a;
  x.flags = kfd::kKfdIocAllocMemFlagsUserptr;
  d.primary_context = false;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEopnotsupp);
  d.primary_context = true;
  CHECK(kfd_check_alloc_memory(x, d, svm) == 0);
  svm.any = true;
  svm.first = 0x5555'0000 >> 12;
  svm.last = svm.first;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEaddrinuse);   // the USERPTR's CPU address is an SVM range
  svm.first = svm.last = (0x7000'0000 + 0x20'0000 - 1) >> 12;
  CHECK(kfd_check_alloc_memory(a, d, svm) == kEaddrinuse);   // the last page of the VA
  x = a;
  x.va_addr = 0;   // VRAM without a VA skips the SVM check
  svm.first = 0;
  svm.last = 0x1000;
  CHECK(kfd_check_alloc_memory(x, d, svm) == 0);
  x.flags = kfd::kKfdIocAllocMemFlagsGtt;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEaddrinuse);
  svm.any = false;
  x = a;
  x.va_addr = ~0ull - 0x1000;   // wraps
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEinval);
  d.gpu_known = false;
  CHECK(kfd_check_alloc_memory(a, d, svm) == kEinval);
  d.gpu_known = true;
  x = a;
  x.flags |= kfd::kKfdIocAllocMemFlagsPublic;
  d.large_bar = false;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEinval);
  x.flags = kfd::kKfdIocAllocMemFlagsGtt | kfd::kKfdIocAllocMemFlagsPublic;   // PUBLIC concerns VRAM only
  CHECK(kfd_check_alloc_memory(x, d, svm) == 0);
  d.large_bar = true;
  x = a;
  x.flags = kfd::kKfdIocAllocMemFlagsDoorbell;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEinval);
  x.size = 8192;
  CHECK(kfd_check_alloc_memory(x, d, svm) == 0);
  x.flags = kfd::kKfdIocAllocMemFlagsMmioRemap;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEinval);
  x.size = 4096;
  CHECK(kfd_check_alloc_memory(x, d, svm) == 0);
  d.mmio_remap_available = false;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEnomem);
  d.mmio_remap_available = true;
  d.page_bytes = 65536;
  x.size = 65536;
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEnomem);
  d.page_bytes = 4096;
  x = a;
  x.flags = kfd::kKfdIocAllocMemFlagsWritable;   // no memory type
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEinval);
  x.flags = kfd::kKfdIocAllocMemFlagsVram | kfd::kKfdIocAllocMemFlagsGtt;   // two
  CHECK(kfd_check_alloc_memory(x, d, svm) == kEinval);
}

// --- events ---

struct Events {
  drivertest::DmaArena arena{1ull << 20};
  RealTime time;
  AmdCoreKfdEvents events{arena, time};
  std::vector<uint64_t> page = std::vector<uint64_t>(4096, 0x1234);
};

void test_events_basic() {
  Events e;
  KfdEventCreated c;
  CHECK(e.events.create(kfd::kKfdIocEventSignal, true, c) == kEnomem);   // no signal page yet
  CHECK(e.events.create(9, false, c) == kEinval);
  CHECK(e.events.set_signal_page(ArrayView<uint64_t>(e.page.data(), 0)) == kEinval);
  CHECK(e.events.set_signal_page(ArrayView<uint64_t>(e.page.data(), e.page.size())) == 0);
  CHECK(e.page[0] == kKfdUnsignaledSlot && e.page[4095] == kKfdUnsignaledSlot);
  CHECK(e.events.set_signal_page(ArrayView<uint64_t>(e.page.data(), e.page.size())) == kEinval);
  CHECK(e.events.create(kfd::kKfdIocEventSignal, true, c) == 0);
  CHECK(c.event_id == 1 && c.trigger_data == 1 && c.slot_index == 1 && c.page_offset == 2ull << 62);
  CHECK(e.events.create(kfd::kKfdIocEventDebugEvent, false, c) == 0 && c.event_id == 2 && c.slot_index == 2);
  CHECK(e.events.create(kfd::kKfdIocEventMemory, false, c) == 0 && c.event_id == 0x40000000u && c.page_offset == 0);
  CHECK(e.events.create(kfd::kKfdIocEventHwException, false, c) == 0 && c.event_id == 0x40000001u);
  CHECK(e.events.count() == 4);
  // CPU set and reset only for signal events.
  CHECK(e.events.set(2) == kEinval && e.events.reset(2) == kEinval);
  CHECK(e.events.set(0x40000000u) == kEinval && e.events.set(77) == kEinval);
  CHECK(e.events.state(1)->age == 1);
  CHECK(e.events.set(1) == 0);
  CHECK(e.events.state(1)->signaled && e.events.state(1)->age == 2);
  CHECK(e.events.reset(1) == 0 && !e.events.state(1)->signaled);
  // Freed IDs are reused, lowest first.
  CHECK(e.events.destroy(1) == 0 && e.events.destroy(1) == kEinval);
  CHECK(e.events.create(kfd::kKfdIocEventSignal, false, c) == 0 && c.event_id == 1);
  CHECK(e.events.destroy(0x40000000u) == 0);
  CHECK(e.events.create(kfd::kKfdIocEventQueueEvent, false, c) == 0 && c.event_id == 0x40000000u);

  // A small page: 4 slots give 3 signal events (ID 0 is reserved).
  Events small;
  CHECK(small.events.set_signal_page(ArrayView<uint64_t>(small.page.data(), 4)) == 0);
  for (uint32_t i = 1; i <= 3; ++i) CHECK(small.events.create(kfd::kKfdIocEventSignal, false, c) == 0 && c.event_id == i);
  CHECK(small.events.create(kfd::kKfdIocEventSignal, false, c) == kEnospc);
  CHECK(small.events.create(kfd::kKfdIocEventSystemEvent, false, c) == 0);   // other types still work
  CHECK(small.events.destroy(2) == 0);
  CHECK(small.events.create(kfd::kKfdIocEventDebugEvent, false, c) == 0 && c.event_id == 2);
  // Slots past 4096 are not used.
  Events big;
  std::vector<uint64_t> huge(5000, 0);
  CHECK(big.events.set_signal_page(ArrayView<uint64_t>(huge.data(), huge.size())) == 0);
  CHECK(huge[4095] == kKfdUnsignaledSlot && huge[4096] == 0);
}

void test_events_interrupts() {
  Events e;
  CHECK(e.events.set_signal_page(ArrayView<uint64_t>(e.page.data(), e.page.size())) == 0);
  KfdEventCreated c;
  for (int i = 0; i < 40; ++i) CHECK(e.events.create(kfd::kKfdIocEventSignal, false, c) == 0);
  // Full ID (CP end-of-pipe context ID: 32 bits).
  e.page[5] = 1;
  CHECK(e.events.signal_from_interrupt(5, 32, false) == 1);
  CHECK(e.page[5] == kKfdUnsignaledSlot && e.events.state(5)->signaled && e.events.state(5)->age == 2);
  // With the mailbox updated, a full ID whose slot is still unsignalled falls back to the scan (nothing signalled: nothing set).
  CHECK(e.events.signal_from_interrupt(6, 32, true) == 0 && !e.events.state(6)->signaled);
  // Without the mailbox the full ID is set even if the slot was not written.
  CHECK(e.events.signal_from_interrupt(6, 32, false) == 1 && e.events.state(6)->signaled);
  // Partial ID: 4 valid bits = 3; IDs 3, 19, 35 share them; only 35 is signalled.
  e.page[35] = 7;
  CHECK(e.events.signal_from_interrupt(3, 4, false) == 1 && e.events.state(35)->signaled && !e.events.state(3)->signaled);
  // A partial ID that matches no signalled slot: the exhaustive scan sets every signalled slot.
  e.page[10] = 0;
  e.page[20] = 0;
  CHECK(e.events.signal_from_interrupt(1, 4, false) == 2);
  CHECK(e.events.state(10)->signaled && e.events.state(20)->signaled && e.page[10] == kKfdUnsignaledSlot);
  // No ID at all (0 bits): the scan.
  e.page[30] = 0;
  CHECK(e.events.signal_from_interrupt(0, 0, false) == 1 && e.events.state(30)->signaled);
  // An ID with no event: the scan finds nothing.
  CHECK(e.events.signal_from_interrupt(4000, 32, false) == 0);
  // A signalled slot without an event is ignored by the scan.
  e.page[100] = 0;
  CHECK(e.events.signal_from_interrupt(0, 0, false) == 0);
  // IDs at or above the limit are not partial IDs: the scan.
  CHECK(e.events.signal_from_interrupt(5000, 32, false) == 0);
  // Without a page nothing happens.
  Events none;
  CHECK(none.events.signal_from_interrupt(1, 32, false) == 0);
}

void test_events_wait() {
  Events e;
  CHECK(e.events.set_signal_page(ArrayView<uint64_t>(e.page.data(), e.page.size())) == 0);
  KfdEventCreated c;
  CHECK(e.events.create(kfd::kKfdIocEventSignal, false, c) == 0);   // 1: manual reset
  CHECK(e.events.create(kfd::kKfdIocEventSignal, true, c) == 0);    // 2: auto reset
  CHECK(e.events.create(kfd::kKfdIocEventMemory, false, c) == 0);   // 0x40000000
  CHECK(e.events.create(kfd::kKfdIocEventHwException, false, c) == 0);   // 0x40000001

  KfdWaitEntry w[2];
  uint32_t result = 99;
  w[0].event_id = 1;
  w[1].event_id = 2;
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(w, 2), false, 0, result) == 0 && result == kfd::kKfdIocWaitResultTimeout);
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(w, 2), false, 30, result) == 0 && result == kfd::kKfdIocWaitResultTimeout);
  CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(29));
  CHECK(e.events.set(1) == 0);
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(w, 2), false, 0, result) == 0 && result == kfd::kKfdIocWaitResultComplete);
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(w, 2), true, 0, result) == 0 && result == kfd::kKfdIocWaitResultTimeout);
  CHECK(e.events.state(1)->signaled);   // manual reset: still set
  // Auto reset: set with no waiter stays signalled until one wait consumes it.
  CHECK(e.events.set(2) == 0);
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(w, 2), true, 0, result) == 0 && result == kfd::kKfdIocWaitResultComplete);
  CHECK(!e.events.state(2)->signaled);
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(&w[1], 1), false, 0, result) == 0 && result == kfd::kKfdIocWaitResultTimeout);
  // Event ages: an age the caller has not seen completes at once and returns the current age.
  KfdWaitEntry aged;
  aged.event_id = 2;
  aged.last_event_age = 1;
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(&aged, 1), false, 0, result) == 0 && result == kfd::kKfdIocWaitResultComplete);
  CHECK(aged.last_event_age == e.events.state(2)->age);
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(&aged, 1), false, 0, result) == 0 && result == kfd::kKfdIocWaitResultTimeout);
  // Unknown IDs and too many entries.
  KfdWaitEntry bad;
  bad.event_id = 77;
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(&bad, 1), false, 0, result) == kEinval);
  std::vector<KfdWaitEntry> many(4097);
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(many.data(), many.size()), false, 0, result) == kEnomem);

  // A reset and a VM fault set their events with data.
  KfdWaitEntry ex[2];
  ex[0].event_id = 0x40000000u;
  ex[1].event_id = 0x40000001u;
  e.events.signal_reset(0x1234, true, true);
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(ex, 2), true, 0, result) == 0 && result == kfd::kKfdIocWaitResultComplete);
  CHECK(ex[1].hw.reset_type == 0 && ex[1].hw.reset_cause == 1 && ex[1].hw.memory_lost == 1 && ex[1].hw.gpu_id == 0x1234);
  CHECK(ex[0].memory.error_type == kfd::kKfdMemErrSramEcc && ex[0].memory.imprecise == 1 && ex[0].memory.gpu_id == 0x1234);
  KfdMemoryException fault;
  fault.va = 0xDEAD'0000;
  fault.not_present = 1;
  fault.gpu_id = 0x1234;
  e.events.signal_reset(0x1234, false, false);   // a hang: memory events untouched
  KfdWaitEntry mem;
  mem.event_id = 0x40000000u;
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(&mem, 1), false, 0, result) == 0 && result == kfd::kKfdIocWaitResultComplete);
  CHECK(mem.memory.error_type == kfd::kKfdMemErrSramEcc);   // still the earlier (manual-reset) data
  e.events.signal_vm_fault(fault);
  CHECK(e.events.wait(ArrayView<KfdWaitEntry>(&mem, 1), false, 0, result) == 0 && mem.memory.va == 0xDEAD'0000 &&
        mem.memory.not_present == 1);

  // kfd_event_data at the Kfd.md offsets.
  std::vector<uint8_t> b(48, 0);
  put(b, 0x00, 5, 8);
  put(b, 0x28, 0x40000000u, 4);
  KfdWaitEntry d;
  CHECK(kfd_decode_event_data(cv(b), d) && d.event_id == 0x40000000u && d.last_event_age == 5);
  CHECK(!kfd_decode_event_data(ConstByteView(b.data(), 47), d));
  CHECK(kfd_encode_event_data(mem, kfd::kKfdIocEventMemory, bv(b)));
  CHECK(get(b, 0x00, 4) == 1 && get(b, 0x10, 8) == 0xDEAD'0000 && get(b, 0x18, 4) == 0x1234 && get(b, 0x28, 4) == 0x40000000u);
  CHECK(kfd_encode_event_data(ex[1], kfd::kKfdIocEventHwException, bv(b)));
  CHECK(get(b, 0x04, 4) == 1 && get(b, 0x08, 4) == 1 && get(b, 0x0C, 4) == 0x1234);
  CHECK(kfd_encode_event_data(aged, kfd::kKfdIocEventSignal, bv(b)) && get(b, 0, 8) == aged.last_event_age);
  CHECK(!kfd_encode_event_data(aged, kfd::kKfdIocEventSignal, ByteView(b.data(), 40)));
}

void test_events_threads() {
  Events e;
  CHECK(e.events.set_signal_page(ArrayView<uint64_t>(e.page.data(), e.page.size())) == 0);
  KfdEventCreated c;
  CHECK(e.events.create(kfd::kKfdIocEventSignal, true, c) == 0);    // 1
  CHECK(e.events.create(kfd::kKfdIocEventSignal, false, c) == 0);   // 2
  CHECK(e.events.create(kfd::kKfdIocEventSignal, false, c) == 0);   // 3

  // An infinite wait woken by a GPU interrupt from another thread.
  std::atomic<uint32_t> result{99};
  std::thread waiter([&]() {
    KfdWaitEntry w;
    w.event_id = 1;
    uint32_t r = 99;
    if (e.events.wait(ArrayView<KfdWaitEntry>(&w, 1), false, kKfdWaitInfinite, r) == 0) result = r;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  __atomic_store_n(&e.page[1], 0, __ATOMIC_RELEASE);
  CHECK(e.events.signal_from_interrupt(1, 32, true) == 1);
  waiter.join();
  CHECK(result == kfd::kKfdIocWaitResultComplete);
  CHECK(!e.events.state(1)->signaled);   // auto reset: consumed by the waiter it woke

  // A destroyed event ends the wait with FAIL.
  result = 99;
  std::thread doomed([&]() {
    KfdWaitEntry w;
    w.event_id = 2;
    uint32_t r = 99;
    if (e.events.wait(ArrayView<KfdWaitEntry>(&w, 1), false, 5000, r) == 0) result = r;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK(e.events.destroy(2) == 0);
  doomed.join();
  CHECK(result == kfd::kKfdIocWaitResultFail);

  // Many setters and waiters: every waiter of "all" completes once both events fired, and no registration is left behind.
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&]() {
      KfdWaitEntry w[1];
      w[0].event_id = 3;
      uint32_t r = 99;
      if (e.events.wait(ArrayView<KfdWaitEntry>(w, 1), true, 5000, r) == 0 && r == kfd::kKfdIocWaitResultComplete) ++done;
    });
  }
  for (int i = 0; i < 2; ++i) {
    threads.emplace_back([&]() {
      for (int k = 0; k < 200; ++k) {
        if (e.events.set(3) != 0) return;
        if (e.events.reset(3) != 0) return;
      }
      (void)e.events.set(3);
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(done == 4);
  CHECK(e.events.state(3)->signaled);
  CHECK(e.events.state(3)->age == 1 + 2 * 201);
}

}  // namespace

int main() {
  test_gpu_id();
  test_node_sizes();
  test_apertures();
  test_mmap_and_doorbells();
  test_create_queue_decode();
  test_create_queue_rules();
  test_queue_buffers();
  test_alloc();
  test_events_basic();
  test_events_interrupts();
  test_events_wait();
  test_events_threads();
  if (g_failed != 0) {
    printf("AmdCoreKfdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreKfdTest: all passed\n");
  return 0;
}
