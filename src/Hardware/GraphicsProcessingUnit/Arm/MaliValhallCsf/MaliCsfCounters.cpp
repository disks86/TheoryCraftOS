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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_csf {

namespace gi = reg::glb_input;
namespace go = reg::glb_output;
namespace gr = reg::glb_req;

namespace {
constexpr uint32_t kCounterIrqBits = gr::kPerfcntEnable | gr::kPerfcntSample | gr::kPerfcntThreshold | gr::kPerfcntOverflow;
constexpr uint32_t kConfigWriteMetadata = 1u << 10;
constexpr bool power_of_two(uint32_t value) { return value != 0 && (value & (value - 1)) == 0; }
}  // namespace

Status counter_sizes(const CounterHardware& hardware, const InterfaceLayout& layout, CounterSizes* out) {
  *out = CounterSizes{};
  if (hardware.block_bytes == 0 || hardware.shader_present == 0 || hardware.l2_slices == 0 || hardware.l2_slices > 16) [[unlikely]]
    return Status::InvalidArgument;
  CounterSizes s;
  s.block_bytes = hardware.block_bytes;
  s.hardware_bytes = (layout.perfcnt_size & 0xFFFFu) * 256u;
  s.firmware_bytes = (layout.perfcnt_size >> 16) * 256u;
  s.metadata_bytes = (layout.prfcnt_features & 0xFu) * 256u;
  const uint64_t per_slot = uint64_t{1 + layout.group_num} * s.block_bytes;
  if (s.firmware_bytes == 0) s.firmware_blocks = 0;
  else if (s.firmware_bytes == s.block_bytes) s.firmware_blocks = 1;
  else if (s.firmware_bytes == per_slot) s.firmware_blocks = 1 + layout.group_num;
  else [[unlikely]] return Status::Unsupported;
  if (s.hardware_bytes == 0) [[unlikely]] return Status::BadFirmware;
  s.l2_slices = hardware.l2_slices;
  s.shader_blocks = 64u - static_cast<uint32_t>(__builtin_clzll(hardware.shader_present));   // (absent cores keep their slots)
  s.neural_blocks = hardware.neural ? s.shader_blocks : 0;
  const uint64_t blocks = 2u + s.l2_slices + s.shader_blocks + s.neural_blocks;   // front end, tiler, memory system, shader cores, neural
  if (blocks * s.block_bytes > s.hardware_bytes) [[unlikely]] return Status::BadFirmware;
  s.firmware_offset = s.metadata_bytes;
  s.csf_offset = s.metadata_bytes + s.firmware_bytes;
  s.tiler_offset = s.csf_offset + s.block_bytes;
  s.memsys_offset = s.tiler_offset + s.block_bytes;
  s.shader_offset = s.memsys_offset + s.l2_slices * s.block_bytes;
  s.neural_offset = s.shader_offset + s.shader_blocks * s.block_bytes;
  s.sample_bytes = s.metadata_bytes + s.firmware_bytes + s.hardware_bytes;   // (each at most 0xFFFF * 256: no overflow)
  *out = s;
  return Status::Ok;
}

bool read_block_header(ConstByteView sample, uint32_t offset, CounterBlockHeader* out) {
  *out = CounterBlockHeader{};
  ConstByteView block;
  if (!sample.try_subview(Slice(offset, kCounterHeaderWords * 4), &block)) [[unlikely]] return false;
  ByteReader reader(block);
  out->timestamp = reader.le64();
  out->enable = reader.le32();
  return reader.ok();
}

bool read_counter(ConstByteView sample, uint32_t offset, uint32_t block_bytes, uint32_t index, uint32_t* value) {
  *value = 0;
  const uint64_t at = uint64_t{kCounterHeaderWords + index} * 4;
  if (at + 4 > block_bytes) [[unlikely]] return false;
  ConstByteView word;
  if (!sample.try_subview(Slice(uint64_t{offset} + at, 4), &word)) [[unlikely]] return false;
  ByteReader reader(word);
  *value = reader.le32();
  return reader.ok();
}

Status MaliCsfCounters::ring_global() {
  if (doorbells_ == 0) [[unlikely]] return Status::InvalidArgument;
  gpu_.write32(reg::kDoorbellBase, 1);
  return Status::Ok;
}

Status MaliCsfCounters::configure(const CounterSizes& sizes, uint32_t count) {
  if (!power_of_two(count) || count > kMaxCounterSamples || sizes.sample_bytes == 0 || sizes.block_bytes == 0) [[unlikely]]
    return Status::InvalidArgument;
  if (ring_va_ != 0 || ring_stale_) [[unlikely]] return Status::Busy;
  if (!ring_.allocate(allocator_, uint64_t{count} * sizes.sample_bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return Status::OutOfMemory;
  ring_.clean();
  uint64_t va = 0;
  const Status mapped = vm_.map_auto(ring_, kMapNoExec | kMapUncached, &va);
  if (mapped != Status::Ok) [[unlikely]] {
    // (a VA comes back only when the tables were written: unmap it, and keep the ring if that finds the MMU stuck too)
    if (va != 0 && vm_.unmap(va, ring_.size()) == Status::MmuStuck) {
      ring_stale_ = true;
      return mapped;
    }
    ring_.release();
    return mapped;
  }
  sizes_ = sizes;
  ring_va_ = va;
  count_ = count;
  return Status::Ok;
}

Status MaliCsfCounters::enable(const CounterSelection& selection) {
  if (!configured() || selection.set > 2 || (selection.neural != 0 && sizes_.neural_blocks == 0)) [[unlikely]] return Status::InvalidArgument;
  if (enabled_) [[unlikely]] return Status::Busy;
  // Step 1.
  window_.write32(glb_in(gi::kPerfcntAs), 0);   // the MCU VM
  window_.write64_split(glb_in(gi::kPerfcntBase), ring_va_);
  window_.write32(glb_in(gi::kPerfcntExtract), 0);
  // Step 2.
  window_.write32(glb_in(gi::kPerfcntCsfEnable), selection.csf);
  window_.write32(glb_in(gi::kPerfcntShaderEnable), selection.shader);
  window_.write32(glb_in(gi::kPerfcntTilerEnable), selection.tiler);
  window_.write32(glb_in(gi::kPerfcntMmuL2Enable), selection.mmu_l2);
  window_.write32(glb_in(gi::kPerfcntFwEnable), selection.firmware);
  window_.write32(glb_in(gi::kPerfcntCsgEnable), selection.csg);
  if (sizes_.neural_blocks) window_.write32(glb_in(gi::kPerfcntNeuralEnable), selection.neural);
  window_.write32(glb_in(gi::kPerfcntCsgSelect), layout_.group_num >= 32 ? 0xFFFFFFFFu : (1u << layout_.group_num) - 1);
  // Step 3.
  window_.write32(glb_in(gi::kPerfcntConfig), (count_ & 0xFF) | (selection.set & 3) << 8 | kConfigWriteMetadata);
  // Step 4.
  const uint32_t mask = glb_in(gi::kAckIrqMask);
  window_.write32(mask, window_.read32(mask) | kCounterIrqBits);
  request_config(window_, glb_in(gi::kReq), gr::kPerfcntEnable, gr::kPerfcntEnable);
  Status s = ring_global();
  if (s == Status::Ok) s = wait_ack(window_, glb_in(gi::kReq), glb_out(go::kAck), gr::kPerfcntEnable, time_, kAckTimeoutUs, hook_);
  if (s != Status::Ok) [[unlikely]] {
    // Withdrawn: the level back to 0 and the events masked again.
    request_config(window_, glb_in(gi::kReq), gr::kPerfcntEnable, 0);
    window_.write32(mask, window_.read32(mask) & ~kCounterIrqBits);
    return s;
  }
  enabled_ = true;
  return Status::Ok;
}

Status MaliCsfCounters::disable() {
  if (!enabled_) [[unlikely]] return Status::InvalidArgument;
  enabled_ = false;
  request_config(window_, glb_in(gi::kReq), gr::kPerfcntEnable, 0);
  Status s = ring_global();
  if (s == Status::Ok) s = wait_ack(window_, glb_in(gi::kReq), glb_out(go::kAck), gr::kPerfcntEnable, time_, kAckTimeoutUs, hook_);
  const uint32_t mask = glb_in(gi::kAckIrqMask);
  window_.write32(mask, window_.read32(mask) & ~kCounterIrqBits);
  return s;
}

Status MaliCsfCounters::sample() {
  if (!enabled_) [[unlikely]] return Status::InvalidArgument;
  request_toggle(window_, glb_in(gi::kReq), glb_out(go::kAck), gr::kPerfcntSample);
  const Status s = ring_global();
  if (s != Status::Ok) [[unlikely]] return s;
  return wait_ack(window_, glb_in(gi::kReq), glb_out(go::kAck), gr::kPerfcntSample, time_, kAckTimeoutUs, hook_);
}

uint32_t MaliCsfCounters::ready() const {
  return window_.read32(glb_out(go::kPerfcntInsert)) - window_.read32(glb_in(gi::kPerfcntExtract));
}

Status MaliCsfCounters::read_samples(ByteView out, uint32_t* samples) {
  *samples = 0;
  if (!configured()) [[unlikely]] return Status::InvalidArgument;
  const uint32_t insert = window_.read32(glb_out(go::kPerfcntInsert));
  const uint32_t extract = window_.read32(glb_in(gi::kPerfcntExtract));
  const uint32_t ready = insert - extract;   // (free-running indices: the difference survives wrap-around)
  if (ready > count_) [[unlikely]] return Status::BadFirmware;
  const uint64_t room = out.size() / sizes_.sample_bytes;
  const uint32_t n = ready < room ? ready : static_cast<uint32_t>(room);
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t index = (extract + i) & (count_ - 1);
    const ByteView source = ring_.view().subview(uint64_t{index} * sizes_.sample_bytes, sizes_.sample_bytes);
    driver::dma_invalidate(source);
    if (!out.subview(uint64_t{i} * sizes_.sample_bytes, sizes_.sample_bytes).copy_from(ConstByteView(source))) [[unlikely]] return Status::InvalidArgument;
  }
  window_.write32(glb_in(gi::kPerfcntExtract), extract + n);
  *samples = n;
  return Status::Ok;
}

uint32_t MaliCsfCounters::handle_events() {
  const uint32_t events = pending_bits(window_, glb_in(gi::kReq), glb_out(go::kAck), gr::kPerfcntThreshold | gr::kPerfcntOverflow);
  if (events == 0) return 0;
  acknowledge(window_, glb_in(gi::kReq), glb_out(go::kAck), events);
  thresholds_ += (events & gr::kPerfcntThreshold) != 0;
  overflows_ += (events & gr::kPerfcntOverflow) != 0;
  return events;
}

void MaliCsfCounters::release() {
  if (enabled_) (void)disable();   // (best effort: the device may be going away)
  if (ring_va_ != 0 && vm_.unmap(ring_va_, ring_.size()) == Status::MmuStuck) [[unlikely]] ring_stale_ = true;
  if (!ring_stale_) ring_.release();
  ring_va_ = 0;
  count_ = 0;
}

}  // namespace hardware::mali_csf
