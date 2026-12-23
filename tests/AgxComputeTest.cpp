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

// Compute commands (Agx.md 10.15, 10.11, 10.16, 17.4; Agx.Firmware.md 3.11, 3.12, 9, 13.5 and 14.3): the user command decoder
// (zero-extension, truncation and bit flips), validation, the work item for all five firmware combinations read back at offsets typed from
// the tables (RunCompute, JobParameters 1 and 2, the G14X register list, EncoderParams, JobMeta, the timestamp pointers, the microsequence
// with and without user timestamps and attachments), the preemption buffer in the VM's kernel range, the event values from a real work
// queue reservation through submission and completion, missing inputs, and allocation failure at every step.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxChipConfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxWorkQueue.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

struct Doorbells final : IAgxFirmwareSender {
  std::vector<uint64_t> sent;
  Status send(uint8_t endpoint, uint64_t payload) override {
    sent.push_back((uint64_t{endpoint} << 56) | payload);
    return Status::Ok;
  }
};

struct Sink final : IAgxCompletionSink {
  std::vector<std::pair<uint64_t, Status>> done;
  void completed(uint64_t cookie, Status error) override { done.push_back({cookie, error}); }
};

template <class T>
T get(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}
template <class T>
void put(uint8_t* p, T v) {
  memcpy(p, &v, sizeof(T));
}

struct Case {
  FirmwareLayout layout;
  uint32_t index;   // column of the tables
};
constexpr Case kCases[] = {
    {{GpuLayout::G13, FirmwareVersion::V12_3}, 0}, {{GpuLayout::G14, FirmwareVersion::V12_4}, 1}, {{GpuLayout::G13, FirmwareVersion::V13_5}, 2},
    {{GpuLayout::G14, FirmwareVersion::V13_5}, 3}, {{GpuLayout::G14X, FirmwareVersion::V13_5}, 4},
};

constexpr uint64_t kKernelStart = 0x4000000000ull, kKernelEnd = 0x4020000000ull;

struct Rig {
  DmaArena arena{256ull << 20};
  NullTlb tlb;
  FakeDriverTime time;
  driver::DmaBuffer pagetables, pipe_state, pipe_ring;
  AgxFirmwareSpace space{arena, tlb, 42};
  AgxVm vm{arena, tlb, 42, 3};
  AgxAllocation shared, firmware;
  Optional<AgxEventSlots> slots;
  Optional<AgxEventRouter> router;
  Optional<AgxTxChannel> pipe;
  Doorbells doorbells;
  Sink sink;
  FirmwareLayout layout;
  fw::Combination combination;

  explicit Rig(FirmwareLayout l) : layout(l), combination(combination_of(l)) {
    if (!pagetables.allocate(arena, 0x8000, 0x4000) || space.initialize(pagetables.view(), pagetables.bus()) != Status::Ok) abort();
    if (vm.create(kKernelStart, kKernelEnd) != Status::Ok) abort();
    if (space.allocate(AgxKernelHeap::Shared, 512, 0x80, &shared) != Status::Ok || space.allocate(AgxKernelHeap::Private, 512, 0x80, &firmware) != Status::Ok) abort();
    slots.emplace(shared.cpu, shared.gpu, firmware.cpu, firmware.gpu);
    slots->initialize();
    router.emplace(*slots);
    const uint32_t bytes = run_work_queue_message_bytes(l);
    if (!pipe_state.allocate(arena, 0x30, 0x80) || !pipe_ring.allocate(arena, 0x100 * bytes, 0x80)) abort();
    pipe.emplace(pipe_state.view(), pipe_ring.view(), AgxRingState::channel(), bytes, 0x100, time);
  }
  const uint8_t* cpu(uint64_t gpu) {
    const Optional<uint64_t> physical = space.translate(gpu);
    return physical.has_value() ? driver::dma_pointer(physical.value()) : nullptr;
  }
  void stamp(uint32_t slot, uint32_t value) { __atomic_store_n(reinterpret_cast<uint32_t*>(shared.cpu.data() + slot * 4), value, __ATOMIC_RELEASE); }
};

AgxComputeCommand sample_command() {
  AgxComputeCommand c;
  c.sampler_count = 5;
  c.cdm_ctrl_stream_base = 0x1500000000ull;
  c.cdm_ctrl_stream_end = 0x1500010000ull;
  c.sampler_heap = 0x1600000000ull;
  c.helper = AgxHelperProgram{0x12341, 0x10000, 0x1700000040ull};
  return c;
}

AgxComputeInputs sample_inputs(const AgxComputeCommand& command, const AgxEventInfo& event) {
  AgxComputeInputs in;
  in.command = &command;
  in.event = event;
  in.queue_id = 0x1a7;
  in.usc_exec_base = 0x1100000000ull;
  in.vm_slot = 5;
  in.notifier_gpu = 0xffffffa000123400ull;
  in.notifier_buf_gpu = 0xffffffa0001234a8ull;
  in.stats_gpu = 0xffffffa000456700ull;
  in.counter = 77;
  in.flush_stamps = true;
  in.compute_preempt1_size = chip_config(Soc::T8103).compute_preempt1_size;
  return in;
}

AgxEventInfo sample_event() {
  AgxEventInfo e;
  e.slot = 17;
  e.value = 0x11000400;
  e.stamp_gpu = 0xffffffa800000044ull;
  e.fw_stamp_gpu = 0xffffffa000000044ull;
  e.event_seq = 12;
  e.queue_info_gpu = 0xffffffa000999900ull;
  return e;
}

void test_decode() {
  uint8_t bytes[80] = {};
  put<uint32_t>(bytes, 0);
  put<uint32_t>(bytes + 4, 9);
  put<uint64_t>(bytes + 8, 0x1111);
  put<uint64_t>(bytes + 16, 0x2222);
  put<uint64_t>(bytes + 24, 0x3333);
  put<uint32_t>(bytes + 32, 0x41);
  put<uint32_t>(bytes + 36, 0x10000);
  put<uint64_t>(bytes + 40, 0x4444);
  put<uint32_t>(bytes + 48, 1);
  put<uint32_t>(bytes + 52, 8);
  put<uint32_t>(bytes + 56, 2);
  put<uint32_t>(bytes + 60, 16);
  memset(bytes + 64, 0xAB, 16);   // past the structure: ignored
  AgxComputeCommand c = agx_decode_compute_command(ConstByteView(bytes, sizeof(bytes)));
  CHECK(c.flags == 0 && c.sampler_count == 9 && c.cdm_ctrl_stream_base == 0x1111 && c.cdm_ctrl_stream_end == 0x2222 && c.sampler_heap == 0x3333 &&
        c.helper.binary == 0x41 && c.helper.cfg == 0x10000 && c.helper.data == 0x4444 && c.ts_start_handle == 1 && c.ts_start_offset == 8 &&
        c.ts_end_handle == 2 && c.ts_end_offset == 16);
  CHECK(agx_validate_compute_command(c) == Status::Ok);
  // Every truncation zero-extends (the values sit in the low bytes of their fields).
  for (uint32_t n = 0; n <= 64; ++n) {
    const AgxComputeCommand t = agx_decode_compute_command(ConstByteView(bytes, n));
    CHECK(t.sampler_count == (n >= 5 ? 9u : 0u) && t.cdm_ctrl_stream_base == (n >= 10 ? 0x1111u : n == 9 ? 0x11u : 0u) && t.ts_end_offset == (n >= 61 ? 16u : 0u));
  }
  // flags must be 0 (10.15): every bit of it.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    uint8_t f[64];
    memcpy(f, bytes, 64);
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(agx_validate_compute_command(agx_decode_compute_command(ConstByteView(f, 64))) == Status::Invalid);
  }
  // Bit flips elsewhere decode and validate.
  for (uint32_t byte = 4; byte < 64; ++byte) {
    uint8_t f[64];
    memcpy(f, bytes, 64);
    f[byte] ^= 0x80;
    CHECK(agx_validate_compute_command(agx_decode_compute_command(ConstByteView(f, 64))) == Status::Ok);
  }
}

// Offsets typed from Agx.Firmware.md 9.3 (RunCompute), 3.11 (StartCompute), 3.12 (FinalizeCompute), 3.6 (Timestamp).
struct Offsets {
  uint32_t size, counter, vm_slot, notifier, job_params1, registers, microsequence, microsequence_size, job_params2, encoder, meta, command_time, ts_pointers,
      user_ts, client_sequence, context_store_req, unk_flag;
  uint32_t start_bytes, start_job_params1, start_registers, start_stats, start_work_queue, start_vm_slot, start_unk_28, start_generation, start_event_seq,
      start_job_params2, start_attachments, start_unk_flag, start_counter, start_notifier_buf;
  uint32_t fin_bytes, fin_job_params2, fin_fw_stamp, fin_stamp_value, fin_restart, fin_has_attachments, fin_unk_flag;
  uint32_t ts_bytes, ts_unk_ts;
  uint32_t p2_preempt, p2_end, p2_unk_g14x;
};
constexpr uint32_t kNo = 0xFFFFFFFFu;
constexpr Offsets kOffsets[5] = {
    {0x2dc, kNo, 0x8, 0xc, 0x68, kNo, 0x1e8, 0x1f0, 0x1f4, 0x254, 0x27c, 0x2a8, 0x2b0, 0x2c0, 0x2d0, kNo, kNo,
     0x154, 0xc, kNo, 0x14, 0x1c, 0x24, 0x28, 0x2c, 0x30, 0x3c, 0x4c, kNo, kNo, kNo,
     0x64, 0x1c, 0x2c, 0x34, 0x5c, 0x60, kNo, 0x34, kNo, 0x24, 0x2c, 0x54},
    {0x2dc, kNo, 0x8, 0xc, 0x68, kNo, 0x1e8, 0x1f0, 0x1f4, 0x254, 0x27c, 0x2a8, 0x2b0, 0x2c0, 0x2d0, kNo, kNo,
     0x154, 0xc, kNo, 0x14, 0x1c, 0x24, 0x28, 0x2c, 0x30, 0x3c, 0x4c, kNo, kNo, kNo,
     0x6c, 0x1c, 0x2c, 0x34, 0x64, 0x68, kNo, 0x34, kNo, 0x24, 0x2c, 0x54},
    {0x31c, 0x4, 0x10, 0x14, 0x70, kNo, 0x1f0, 0x1f8, 0x1fc, 0x25c, 0x284, 0x2b0, 0x2b8, 0x2c8, 0x2d8, 0x2e1, 0x305,
     0x16c, 0xc, kNo, 0x14, 0x1c, 0x24, 0x28, 0x2c, 0x30, 0x3c, 0x4c, 0x154, 0x15c, 0x164,
     0x7c, 0x18, 0x28, 0x30, 0x58, 0x5c, 0x6d, 0x3c, 0x2c, 0x28, 0x30, 0x58},
    {0x31c, 0x4, 0x10, 0x14, 0x70, kNo, 0x1f0, 0x1f8, 0x1fc, 0x25c, 0x284, 0x2b0, 0x2b8, 0x2c8, 0x2d8, 0x2e1, 0x305,
     0x16c, 0xc, kNo, 0x14, 0x1c, 0x24, 0x28, 0x2c, 0x30, 0x3c, 0x4c, 0x154, 0x15c, 0x164,
     0x7c, 0x18, 0x28, 0x30, 0x58, 0x5c, 0x6d, 0x3c, 0x2c, 0x28, 0x30, 0x58},
    {0x87c, 0x4, 0x10, 0x14, kNo, 0x20, 0x750, 0x758, 0x75c, 0x7bc, 0x7e4, 0x810, 0x818, 0x828, 0x838, 0x841, 0x865,
     0x174, 0xc, 0x14, 0x1c, 0x24, 0x2c, 0x30, 0x34, 0x38, 0x44, 0x54, 0x15c, 0x164, 0x16c,
     0x7c, 0x18, 0x28, 0x30, 0x58, 0x5c, 0x6d, 0x3c, 0x2c, 0x28, 0x30, 0x58},
};

void check_job(Rig& rig, const Case& cs, const AgxComputeJob& job, const AgxComputeInputs& in, bool timestamps, uint32_t attachments) {
  const Offsets& o = kOffsets[cs.index];
  const bool g14x = cs.layout.gpu == GpuLayout::G14X, v13 = cs.layout.version == FirmwareVersion::V13_5;
  const AgxComputeCommand& cmd = *in.command;
  const uint64_t ptr = job.command_gpu();
  const uint8_t* run = rig.cpu(ptr);
  CHECK(run != nullptr);
  if (run == nullptr) return;
  CHECK(ptr >= fwspace::kGpuReadOnlyBase && ptr < fwspace::kSharedBase);
  CHECK(job.microsequence_gpu() >= fwspace::kPrivateBase && job.microsequence_gpu() < fwspace::kGpuReadOnlyBase);
  CHECK(job.timestamps_gpu() >= fwspace::kSharedBase && job.timestamps_gpu() < fwspace::kSharedReadOnlyBase);
  CHECK(job.preempt_gpu() >= kKernelStart && job.preempt_gpu() + in.compute_preempt1_size + 32 <= kKernelEnd);
  const uint64_t pre = job.preempt_gpu(), pre2 = pre + in.compute_preempt1_size;
  // RunCompute (13.5).
  CHECK(get<uint32_t>(run) == 3);
  if (o.counter != kNo) CHECK(get<uint64_t>(run + o.counter) == in.counter);
  CHECK(get<uint32_t>(run + o.vm_slot) == 5 && get<uint64_t>(run + o.notifier) == in.notifier_gpu);
  CHECK(get<uint64_t>(run + o.microsequence) == job.microsequence_gpu() && get<uint32_t>(run + o.microsequence_size) == job.microsequence_bytes());
  if (!g14x) {
    const uint8_t* p1 = run + o.job_params1;
    CHECK(get<uint64_t>(p1) == pre && get<uint64_t>(p1 + 8) == cmd.cdm_ctrl_stream_base && get<uint64_t>(p1 + 0x10) == pre2 && get<uint64_t>(p1 + 0x18) == pre2 + 8 &&
          get<uint64_t>(p1 + 0x20) == pre2 + 16 && get<uint64_t>(p1 + 0x28) == pre2 + 24 && get<uint64_t>(p1 + 0x30) == in.usc_exec_base &&
          get<uint64_t>(p1 + 0x38) == 0x8c60 && get<uint32_t>(p1 + 0x40) == cmd.helper.binary && get<uint32_t>(p1 + 0x44) == 0 &&
          get<uint64_t>(p1 + 0x48) == cmd.helper.data && get<uint32_t>(p1 + 0x50) == cmd.helper.cfg && get<uint32_t>(p1 + 0x54) == 0 &&
          get<uint32_t>(p1 + 0x58) == 1 && get<uint32_t>(p1 + 0x5c) == 0 && get<uint32_t>(p1 + 0x60) == 0);
  } else {
    // 14.3: twelve entries in order.
    const uint8_t* r = run + o.registers;
    const uint32_t numbers[12] = {0x1a510, 0x1a420, 0x1a4d0, 0x1a4d8, 0x1a4e0, 0x1a4e8, 0x10071, 0x11841, 0x11849, 0x11f81, 0x1a440, 0x12091};
    const uint64_t values[12] = {pre, cmd.cdm_ctrl_stream_base, pre2, pre2 + 8, pre2 + 16, pre2 + 24, in.usc_exec_base, cmd.helper.binary, cmd.helper.data,
                                 cmd.helper.cfg, 0x24201, 0};
    for (uint32_t i = 0; i < 12; ++i) CHECK(get<uint32_t>(r + 12 * i) == numbers[i] && get<uint64_t>(r + 12 * i + 4) == values[i]);
    CHECK(get<uint32_t>(r + 12 * 12) == 0);
    CHECK(get<uint64_t>(r + 0x700) == ptr + o.registers && get<uint16_t>(r + 0x708) == 12 && get<uint16_t>(r + 0x70a) == 144);
  }
  const uint8_t* p2 = run + o.job_params2;
  CHECK(get<uint64_t>(p2 + o.p2_preempt) == pre && get<uint64_t>(p2 + o.p2_end) == cmd.cdm_ctrl_stream_end && get<uint32_t>(p2 + o.p2_unk_g14x) == (g14x ? 0x24201u : 0u));
  const uint8_t* enc = run + o.encoder;
  CHECK(get<uint32_t>(enc + 0x14) == 0xffffffffu && get<uint64_t>(enc + 0x18) == cmd.sampler_heap && get<uint32_t>(enc + 0x20) == 5 && get<uint32_t>(enc + 0x24) == 6);
  const uint8_t* meta = run + o.meta;
  CHECK(get<uint64_t>(meta + 4) == in.event.stamp_gpu && get<uint64_t>(meta + 0xc) == in.event.fw_stamp_gpu && get<uint32_t>(meta + 0x14) == in.event.value + 0x100 &&
        get<uint32_t>(meta + 0x18) == in.event.slot && get<uint32_t>(meta + 0x20) == (in.flush_stamps ? 1u : 0u) && get<uint32_t>(meta + 0x24) == 0 &&
        get<uint32_t>(meta + 0x28) == static_cast<uint32_t>(in.event.event_seq));
  CHECK(get<uint64_t>(run + o.command_time) == 0);
  CHECK(get<uint64_t>(run + o.ts_pointers) == job.timestamps_gpu() && get<uint64_t>(run + o.ts_pointers + 8) == job.timestamps_gpu() + 8);
  CHECK(get<uint64_t>(run + o.user_ts) == in.user_timestamps.start && get<uint64_t>(run + o.user_ts + 8) == in.user_timestamps.end);
  CHECK(run[o.client_sequence] == 0xa7);
  // The microsequence.
  const uint8_t* seq = rig.cpu(job.microsequence_gpu());
  CHECK(seq != nullptr);
  if (seq == nullptr) return;
  const uint32_t ts = timestamps ? o.ts_bytes : 0;
  CHECK(job.microsequence_bytes() == o.start_bytes + 2 * ts + 4 + o.fin_bytes + 4);
  std::vector<AgxMicrosequenceOp> ops;
  CHECK(agx_walk_microsequence(ConstByteView(seq, job.microsequence_bytes()), rig.combination, [&](const AgxMicrosequenceOp& op) { ops.push_back(op); }) == Status::Ok);
  CHECK(ops.size() == (timestamps ? 6u : 4u));
  // StartCompute.
  CHECK(get<uint32_t>(seq) == 0x29 && get<uint64_t>(seq + 4) == ptr + (v13 ? 0x1c : 0x14));   // unk_pointer -> unk_pointee
  if (!g14x) CHECK(get<uint64_t>(seq + o.start_job_params1) == ptr + o.job_params1);
  else CHECK(get<uint64_t>(seq + o.start_job_params1) == 0 && get<uint64_t>(seq + o.start_registers) == ptr + o.registers);
  CHECK(get<uint64_t>(seq + o.start_stats) == in.stats_gpu && get<uint64_t>(seq + o.start_work_queue) == in.event.queue_info_gpu &&
        get<uint32_t>(seq + o.start_vm_slot) == 5 && get<uint32_t>(seq + o.start_unk_28) == 1 && get<uint32_t>(seq + o.start_generation) == 0x1a7 &&
        get<uint64_t>(seq + o.start_event_seq) == in.event.event_seq && get<uint64_t>(seq + o.start_job_params2) == ptr + o.job_params2);
  const uint8_t* att = seq + o.start_attachments;
  CHECK(get<uint32_t>(att + 0x100) == attachments);
  if (attachments > 0) CHECK(get<uint64_t>(att) == in.attachments->list[0].address && get<uint32_t>(att + 8) == in.attachments->list[0].cache_lines && get<uint16_t>(att + 0xc) == 0x17);
  if (v13) {
    CHECK(get<uint64_t>(seq + o.start_unk_flag) == ptr + o.unk_flag && get<uint64_t>(seq + o.start_counter) == in.counter && get<uint64_t>(seq + o.start_notifier_buf) == in.notifier_buf_gpu);
  }
  uint32_t at = o.start_bytes;
  const auto check_ts = [&](bool start) {
    const uint8_t* t = seq + at;
    CHECK(get<uint32_t>(t) == (start ? 0x80000019u : 0x19u) && get<uint64_t>(t + 4) == ptr + o.command_time && get<uint64_t>(t + 0xc) == ptr + o.ts_pointers &&
          get<uint64_t>(t + 0x14) == ptr + o.ts_pointers + (start ? 0 : 8) && get<uint64_t>(t + 0x1c) == in.event.queue_info_gpu && get<uint64_t>(t + 0x24) == ptr + o.user_ts);
    if (o.ts_unk_ts != kNo) CHECK(get<uint64_t>(t + o.ts_unk_ts) == ptr + o.context_store_req);
    at += o.ts_bytes;
  };
  if (timestamps) check_ts(true);
  CHECK(get<uint32_t>(seq + at) == (g14x ? 0x02u : 0x800001u));
  at += 4;
  if (timestamps) check_ts(false);
  const uint8_t* fin = seq + at;
  CHECK(get<uint32_t>(fin) == 0x2a && get<uint64_t>(fin + 4) == in.stats_gpu && get<uint64_t>(fin + 0xc) == in.event.queue_info_gpu && get<uint32_t>(fin + 0x14) == 5 &&
        get<uint64_t>(fin + o.fin_job_params2) == ptr + o.job_params2 && get<uint64_t>(fin + o.fin_fw_stamp) == in.event.fw_stamp_gpu &&
        get<uint32_t>(fin + o.fin_stamp_value) == in.event.value + 0x100 && get<int32_t>(fin + o.fin_restart) == -static_cast<int32_t>(at) &&
        get<uint32_t>(fin + o.fin_has_attachments) == (attachments > 0 ? 1u : 0u));
  if (o.fin_unk_flag != kNo) CHECK(get<uint64_t>(fin + o.fin_unk_flag) == ptr + o.unk_flag);
  CHECK(get<uint32_t>(fin + o.fin_bytes) == 0x40000018u);
}

void test_layouts() {
  for (const Case& cs : kCases) {
    for (uint32_t variant = 0; variant < 3; ++variant) {
      Rig rig(cs.layout);
      const AgxComputeCommand cmd = sample_command();
      AgxComputeInputs in = sample_inputs(cmd, sample_event());
      AgxAttachments atts;
      if (variant >= 1) {
        in.user_timestamps = AgxUserTimestamps{0xffffffae10000010ull, variant == 2 ? 0xffffffae10000018ull : 0};
      }
      if (variant == 2) {
        atts.count = 2;
        atts.list[0] = AgxAttachment{0x1800000000ull, 32};
        atts.list[1] = AgxAttachment{0x1900000000ull, 1};
        in.attachments = &atts;
        in.flush_stamps = false;
      }
      AgxComputeJob job(rig.space, rig.vm, rig.combination);
      CHECK(job.build(in) == Status::Ok && job.built());
      check_job(rig, cs, job, in, variant >= 1, variant == 2 ? 2 : 0);
      CHECK(job.build(in) == Status::Invalid);   // built already
      // The firmware writes the timestamps; the job reads them back.
      AgxFwView t(rig.space.cpu_view(AgxKernelHeap::Shared, job.timestamps_gpu(), 16), fw::job::JobTimestamps::kLayout, rig.combination);
      t.store64(fw::job::JobTimestamps::start, 1000);
      t.store64(fw::job::JobTimestamps::end, 2500);
      CHECK(job.start_time() == 1000 && job.end_time() == 2500);
      job.release();
      CHECK(!job.built() && job.start_time() == 0);
    }
  }
}

void test_invalid() {
  Rig rig(kCases[2].layout);
  AgxComputeCommand cmd = sample_command();
  AgxComputeJob job(rig.space, rig.vm, rig.combination);
  AgxComputeInputs in = sample_inputs(cmd, sample_event());
  const uint64_t device = rig.arena.live_device_allocations();
  cmd.flags = 1;
  CHECK(job.build(in) == Status::Invalid && !job.built());
  cmd.flags = 0;
  in.command = nullptr;
  CHECK(job.build(in) == Status::Invalid);
  in = sample_inputs(cmd, sample_event());
  in.event.slot = event::kNoSlot;
  CHECK(job.build(in) == Status::Invalid);
  in = sample_inputs(cmd, sample_event());
  in.event.queue_info_gpu = 0;
  CHECK(job.build(in) == Status::Invalid);
  in = sample_inputs(cmd, sample_event());
  in.notifier_gpu = 0;
  CHECK(job.build(in) == Status::Invalid);
  in = sample_inputs(cmd, sample_event());
  in.compute_preempt1_size = 0;
  CHECK(job.build(in) == Status::Invalid);
  CHECK(rig.arena.live_device_allocations() == device);
  // A per-chip size larger than the VM's kernel range can hold.
  in = sample_inputs(cmd, sample_event());
  in.compute_preempt1_size = 0xFFFFFFF0u;
  CHECK(job.build(in) != Status::Ok && !job.built());
}

void test_out_of_memory() {
  for (const Case& cs : kCases) {
    bool succeeded = false;
    for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
      Rig rig(cs.layout);
      const AgxComputeCommand cmd = sample_command();
      AgxComputeInputs in = sample_inputs(cmd, sample_event());
      in.user_timestamps.start = 0xffffffae10000000ull;
      AgxComputeJob job(rig.space, rig.vm, rig.combination);
      rig.arena.fail_after(n);
      const Status s = job.build(in);
      rig.arena.clear_failures();
      if (s == Status::Ok) {
        succeeded = true;
        check_job(rig, cs, job, in, true, 0);
      } else {
        CHECK(s == Status::OutOfMemory && !job.built());
        // Nothing of the job stays: a heap may keep a chunk it grew, but no piece is handed out.
        AgxAllocation probe;
        CHECK(rig.space.allocate(AgxKernelHeap::GpuReadOnly, 0x80, 0x80, &probe) == Status::Ok);
        (void)rig.space.free(AgxKernelHeap::GpuReadOnly, probe.gpu);
      }
    }
    CHECK(succeeded);
  }
}

// The job on a real compute work queue: values from the reservation, the ring entry, completion through the stamp.
void test_work_queue() {
  for (const Case& cs : kCases) {
    Rig rig(cs.layout);
    AgxQueueContext context(rig.space, cs.layout);
    AgxWorkQueue queue(rig.space, rig.arena, cs.layout);
    CHECK(context.create(0x1a7) == Status::Ok && queue.create(context, wq::kPipeCompute, 2, 0x1a7) == Status::Ok);
    const bool v13 = cs.layout.version == FirmwareVersion::V13_5;
    CHECK((context.notifier_buf_gpu() != 0) == v13);
    if (v13) CHECK(context.notifier_buf_gpu() == context.notifier_gpu() + 0x14 + 0x94);
    const AgxComputeCommand cmd = sample_command();
    for (uint32_t round = 0; round < 3; ++round) {
      AgxReservation r;
      CHECK(queue.reserve(*rig.router, 2, &r) == Status::Ok && r.event_seq == 2 * round);
      AgxComputeJob jobs[2] = {AgxComputeJob(rig.space, rig.vm, rig.combination), AgxComputeJob(rig.space, rig.vm, rig.combination)};
      AgxQueuedCommand commands[2];
      for (uint32_t i = 0; i < 2; ++i) {
        AgxComputeInputs in = sample_inputs(cmd, agx_event_info(r, i, queue.queue_info_gpu()));
        in.notifier_gpu = context.notifier_gpu();
        in.notifier_buf_gpu = context.notifier_buf_gpu();
        in.counter = context.take_counter(1);
        in.flush_stamps = i == 1;
        CHECK(in.counter == 2 * round + i);
        CHECK(jobs[i].build(in) == Status::Ok);
        check_job(rig, cs, jobs[i], in, false, 0);
        commands[i] = AgxQueuedCommand{jobs[i].command_gpu(), r.value(i), 100 + i};
      }
      CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(commands, 2), *rig.pipe, rig.doorbells) == Status::Ok);
      CHECK(queue.event_seq() == 2 * (round + 1));
      // The firmware completes both: the stamp takes the second command's value.
      rig.sink.done.clear();
      rig.stamp(r.slot, r.value(1));
      rig.router->complete_slot(r.slot, rig.sink);
      CHECK(rig.sink.done.size() == 2 && rig.sink.done[0].first == 100 && rig.sink.done[1].first == 101 && rig.sink.done[1].second == Status::Ok);
      for (AgxComputeJob& job : jobs) job.release();
    }
    CHECK(queue.release() == Status::Ok);
    context.release();
  }
}

}  // namespace

int main() {
  test_decode();
  test_layouts();
  test_invalid();
  test_out_of_memory();
  test_work_queue();
  if (g_failed != 0) {
    printf("AgxComputeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxComputeTest: all passed\n");
  return 0;
}
