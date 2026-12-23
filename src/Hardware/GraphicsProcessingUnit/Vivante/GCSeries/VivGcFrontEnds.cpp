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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFrontEnds.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

constexpr uint64_t kFourGiB = uint64_t{1} << 32;
constexpr bool kBothRings[2] = {false, true};   // the standard ring, then the priority ring

// Orders two MMIO writes that the device must see in program order (FE_DESC_START before FE_DESC_END) and the descriptor memory before
// the write-pointer register. The register accessors are device accesses; the fence keeps the compiler and the CPU from reordering
// the plain memory stores around them.
void io_barrier() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// True when [address, address + bytes) is a non-empty, 8-byte aligned range below 4 GiB.
bool good_buffer(uint32_t address, uint32_t bytes) {
  return bytes != 0 && (address & 7) == 0 && (bytes & 7) == 0 && uint64_t{address} + bytes <= kFourGiB;
}

}  // namespace

const char* front_end_status_name(FrontEndStatus status) {
  switch (status) {
    case FrontEndStatus::Done: return "done";
    case FrontEndStatus::NotSupported: return "not supported by this core";
    case FrontEndStatus::NotReady: return "front end not set up";
    case FrontEndStatus::BadBuffer: return "bad command buffer";
    case FrontEndStatus::BadChannel: return "no such channel ring";
    case FrontEndStatus::Busy: return "no free descriptor";
  }
  return "unknown";
}

// --- 64-bit fences ------------------------------------------------------------------------------------------------------------------------

bool VivGcFence64::attach(ArrayView<uint64_t> word, uint32_t gpu_address) {
  if (word.size() != 1 || (gpu_address & 7) != 0 || (driver::dma_bus_address(word.data()) & 7) != 0) [[unlikely]] return false;
  word_ = word;
  gpu_address_ = gpu_address;
  return true;
}

uint64_t VivGcFence64::read() const {
  if (word_.empty()) return 0;
  driver::dma_invalidate(word_.cast<uint8_t>());
  return __atomic_load_n(&word_[0], __ATOMIC_ACQUIRE);
}

void VivGcFence64::reset(uint64_t value) {
  if (word_.empty()) [[unlikely]] return;
  __atomic_store_n(&word_[0], value, __ATOMIC_RELEASE);
  driver::dma_clean(word_.cast<uint8_t>());
}

void emit_fence_out(VivGcCommandWriter& writer, uint32_t fence_address, uint64_t value) {
  if ((fence_address & 7) != 0) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.load_state(reg::kGlFenceOutAddress, fence_address);
  writer.load_state(reg::kGlFenceOutDataHigh, static_cast<uint32_t>(value >> 32));
  writer.load_state(reg::kGlFenceOutDataLow, static_cast<uint32_t>(value));   // the low word last: it triggers the write
}

void emit_blt_fence_out(VivGcCommandWriter& writer, uint32_t fence_address, uint64_t value) {
  if ((fence_address & 7) != 0) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.load_state(reg::kBltEnable, 1);
  writer.load_state(reg::kBltFenceOutAddress, fence_address);
  writer.load_state(reg::kBltFenceOutDataHigh, static_cast<uint32_t>(value >> 32));
  writer.load_state(reg::kBltFenceOutDataLow, static_cast<uint32_t>(value));
  writer.load_state(reg::kBltEnable, 0);
}

void emit_wait_fence(VivGcCommandWriter& writer, uint32_t fence_address, uint64_t value, uint32_t wait_cycles) {
  if ((fence_address & 7) != 0 || wait_cycles > 0xFFFF) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.load_state(reg::kFeFenceWaitDataHigh, static_cast<uint32_t>(value >> 32));
  writer.load_state(reg::kFeFenceWaitDataLow, static_cast<uint32_t>(value));
  writer.wait_fence(wait_cycles, fence_address);
}

// --- Asynchronous BLT FE ------------------------------------------------------------------------------------------------------------------

FrontEndStatus VivGcAsyncBltFe::initialize(VivGcHardware& hardware) {
  ready_ = false;
  if (!hardware.identity().has(kMinor10_AsyncBlt)) [[unlikely]] return FrontEndStatus::NotSupported;
  available_ = reg::kFeDescAvail_Count.take(hardware.read(reg::kFeDescAvail));
  hardware.write(kInterruptEnable, 0xFFFFFFFFu);
  ready_ = true;
  return FrontEndStatus::Done;
}

void VivGcAsyncBltFe::refresh(VivGcHardware& hardware) {
  if (!ready_) return;
  available_ = reg::kFeDescAvail_Count.take(hardware.read(reg::kFeDescAvail));
}

FrontEndStatus VivGcAsyncBltFe::submit(VivGcHardware& hardware, driver::ITimeSource& time, uint32_t gpu_address, uint32_t bytes,
                                       uint64_t timeout_us) {
  if (!ready_) [[unlikely]] return FrontEndStatus::NotReady;
  if (!good_buffer(gpu_address, bytes)) [[unlikely]] return FrontEndStatus::BadBuffer;
  if (available_ == 0) {
    const bool free = driver::IRegisterSpace::poll(time, timeout_us, kPollUs, [&] {
      available_ = reg::kFeDescAvail_Count.take(hardware.read(reg::kFeDescAvail));
      return available_ != 0;
    });
    if (!free) [[unlikely]] return FrontEndStatus::Busy;
  }
  hardware.write(reg::kFeDescStart, gpu_address);
  io_barrier();
  hardware.write(reg::kFeDescEnd, gpu_address + bytes);
  --available_;
  ++submitted_;
  return FrontEndStatus::Done;
}

void VivGcAsyncBltFe::emit_event(VivGcCommandWriter& writer, uint32_t event) {
  if (event > kMaxEvent) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.load_state(reg::kBltEnable, 1);
  writer.load_state(reg::kGlEvent, reg::kGlEvent_EventId.place(event) | reg::kGlEvent_FromBlt.mask());
  writer.load_state(reg::kBltEnable, 0);
}

// --- Multi-channel FE ---------------------------------------------------------------------------------------------------------------------

bool VivGcMcfe::add_ring(uint32_t channel, bool priority, ArrayView<uint32_t> memory, uint64_t physical, uint32_t gpu_address) {
  if (channel >= kMaxChannels || (channel == 0 && priority)) [[unlikely]] return false;
  if (memory.size() != kRingBytes / 4 || (physical & (kRingAlignment - 1)) != 0 || physical > kFourGiB - kRingBytes ||
      (gpu_address & (kRingAlignment - 1)) != 0 || uint64_t{gpu_address} + kRingBytes > kFourGiB) [[unlikely]]
    return false;
  Ring& r = ring(channel, priority);
  if (r.present) [[unlikely]] return false;
  r.memory = memory;
  r.physical = physical;
  r.gpu_address = gpu_address;
  r.write = r.read = 0;
  r.present = true;
  memory.fill(0);
  driver::dma_clean(memory.cast<uint8_t>());
  ++ring_count_;
  ready_ = false;
  return true;
}

FrontEndStatus VivGcMcfe::program(VivGcHardware& hardware, bool mmu_enabled) {
  ready_ = false;
  if (!hardware.identity().has(kMinor10_Mcfe)) [[unlikely]] return FrontEndStatus::NotSupported;
  if (ring_count_ == 0) [[unlikely]] return FrontEndStatus::NotReady;
  for (uint32_t channel = 0; channel < kMaxChannels; ++channel) {
    for (const bool priority : kBothRings) {
      Ring& r = ring(channel, priority);
      if (!r.present) continue;
      const uint32_t address = mmu_enabled ? r.gpu_address : static_cast<uint32_t>(r.physical);
      hardware.write(register_of(kStandardAddress, kPriorityAddress, channel, priority), address);
      hardware.write(register_of(kStandardDepth, kPriorityDepth, channel, priority), kDepthExponent);
      r.read = hardware.read(register_of(kStandardRead, kPriorityRead, channel, priority)) & (kDescriptors - 1);
      r.write = r.read;
    }
  }
  hardware.write(reg::kHiIntrEnbl, 0xFFFFFFFFu);
  ready_ = true;
  return FrontEndStatus::Done;
}

FrontEndStatus VivGcMcfe::submit(VivGcHardware& hardware, driver::ITimeSource& time, uint32_t channel, bool priority, uint32_t gpu_address,
                                 uint32_t bytes, uint64_t timeout_us) {
  if (!ready_) [[unlikely]] return FrontEndStatus::NotReady;
  if (channel >= kMaxChannels || !ring(channel, priority).present) [[unlikely]] return FrontEndStatus::BadChannel;
  if (!good_buffer(gpu_address, bytes)) [[unlikely]] return FrontEndStatus::BadBuffer;
  Ring& r = ring(channel, priority);
  const uint32_t next = (r.write + 1) & (kDescriptors - 1);
  if (next == r.read) {
    const uint32_t read_register = register_of(kStandardRead, kPriorityRead, channel, priority);
    const bool free = driver::IRegisterSpace::poll(time, timeout_us, kPollUs, [&] {
      r.read = hardware.read(read_register) & (kDescriptors - 1);
      return next != r.read;
    });
    if (!free) [[unlikely]] return FrontEndStatus::Busy;
  }
  ArrayView<uint32_t> descriptor = r.memory.subview(r.write * 2, 2);
  descriptor[0] = gpu_address;
  descriptor[1] = gpu_address + bytes;
  driver::dma_clean(descriptor.cast<uint8_t>());
  io_barrier();
  r.write = next;
  hardware.write(register_of(kStandardWrite, kPriorityWrite, channel, priority), r.write);
  return FrontEndStatus::Done;
}

bool VivGcMcfe::channel_idle(VivGcHardware& hardware, uint32_t channel) {
  if (!ready_ || channel >= kMaxChannels) [[unlikely]] return false;
  if ((hardware.read(reg::kHiIdleState) | kIdleIgnored) != kAllIdle) return false;
  for (const bool priority : kBothRings) {
    Ring& r = ring(channel, priority);
    if (!r.present) continue;
    r.read = hardware.read(register_of(kStandardRead, kPriorityRead, channel, priority)) & (kDescriptors - 1);
    if (r.read != r.write) return false;
  }
  return true;
}

uint32_t VivGcMcfe::write_pointer(uint32_t channel, bool priority) const {
  if (channel >= kMaxChannels) [[unlikely]] return 0;
  return ring(channel, priority).write;
}

void VivGcMcfe::emit_event(VivGcCommandWriter& writer, uint32_t event) { writer.multi_channel(cmd::MultiChannelOp::Event, event); }
void VivGcMcfe::emit_send_semaphore(VivGcCommandWriter& writer, uint32_t id) { writer.multi_channel(cmd::MultiChannelOp::SendSemaphore, id); }
void VivGcMcfe::emit_wait_semaphore(VivGcCommandWriter& writer, uint32_t id) { writer.multi_channel(cmd::MultiChannelOp::WaitSemaphore, id); }

// --- FE20 ---------------------------------------------------------------------------------------------------------------------------------

ArrayView<uint32_t> VivGcFe20Writer::reserve(uint32_t words) {
  words = (words + 1) & ~1u;
  if (!ok_ || words > words_.size() - position_) [[unlikely]] {
    ok_ = false;
    return ArrayView<uint32_t>();
  }
  ArrayView<uint32_t> at = words_.subview(position_, words);
  at.fill(0);
  position_ += words;
  return at;
}

void VivGcFe20Writer::end(uint32_t interrupt_id) {
  if (interrupt_id > 0x1F) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) at[0] = fe20::header(fe20::Opcode::End) | interrupt_id;
}

void VivGcFe20Writer::states(uint32_t state_offset, uint32_t pipe, ArrayView<const uint32_t> values) {
  if (values.empty() || values.size() > fe20::kMaxStateCount || (state_offset & 3) != 0 || state_offset > fe20::kMaxStateOffset || pipe > 3 ||
      (state_offset / 4) + values.size() - 1 > fe20::kMaxStateOffset / 4) [[unlikely]] {
    ok_ = false;
    return;
  }
  const uint32_t count = static_cast<uint32_t>(values.size());
  ArrayView<uint32_t> at = reserve(1 + count);
  if (at.empty()) [[unlikely]] return;
  at[0] = fe20::header(fe20::Opcode::State) | (count << 16) | (pipe << 12) | (state_offset / 4);
  (void)at.subview(1, count).copy_from(values);
}

void VivGcFe20Writer::jump(fe20::Opcode op, uint32_t count, uint32_t address) {
  if (count == 0 || count > fe20::kMaxFetchCount || (address & 7) != 0) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) {
    at[0] = fe20::header(op) | count;
    at[1] = address;
  }
}

void VivGcFe20Writer::ret() {
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) at[0] = fe20::header(fe20::Opcode::Return);
}

void VivGcFe20Writer::restart(uint32_t count, uint32_t address) {
  if (count > fe20::kMaxFetchCount || (address & 7) != 0) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) {
    at[0] = fe20::header(fe20::Opcode::Restart) | count | (count == 0 ? fe20::kRestartMark : 0u);
    at[1] = address;
  }
}

void VivGcFe20Writer::event_vg21(uint32_t event, fe20::EventSource source) {
  if (event > 0x1F) [[unlikely]] {
    ok_ = false;
    return;
  }
  state(reg::kGlEvent, reg::kGlEvent_EventId.place(event) | reg::kGlEvent_Source.place(static_cast<uint32_t>(source)));
}

void VivGcFe20Writer::event_legacy(uint32_t event, fe20::LegacySource source) {
  if (event > 0x1F) [[unlikely]] {
    ok_ = false;
    return;
  }
  const uint32_t from = source == fe20::LegacySource::Fe ? reg::kGlEvent_FromFe.mask() : reg::kGlEvent_FromPe.mask();
  state(reg::kGlEvent, reg::kGlEvent_EventId.place(event) | from);
}

static_assert(fe20::kGlFlushMmuState == reg::kGlFlushMmu);

StreamCheck check_fe20_stream(ArrayView<const uint32_t> stream) {
  StreamCheck result;
  const uint64_t total = stream.size();
  if ((total & 1) != 0) [[unlikely]] {
    result.error = StreamError::Misaligned;
    return result;
  }
  constexpr uint32_t kEventIndex = reg::kGlEvent / 4, kFlushIndex = reg::kGlFlushMmu / 4;
  uint64_t word = 0;
  while (word < total) {
    const uint32_t header = stream[word];
    result.word = static_cast<uint32_t>(word);
    if ((header >> 28) != static_cast<uint32_t>(fe20::Opcode::State)) [[unlikely]] {
      result.error = StreamError::ForbiddenCommand;
      return result;
    }
    const uint32_t count = (header >> 16) & fe20::kMaxStateCount;
    const uint32_t first = header & 0xFFF;
    const uint32_t pipe = (header >> 12) & 3;
    // Bits 15:14 belong to no field: the writer never sets them, and neither may user space.
    if (count == 0 || (header & 0xC000u) != 0 || first + count - 1 > fe20::kMaxStateOffset / 4) [[unlikely]] {
      result.error = StreamError::ForbiddenCommand;
      return result;
    }
    const uint64_t length = (uint64_t{count} + 2) & ~uint64_t{1};   // header and values, padded to 8 bytes
    if (length > total - word) [[unlikely]] {
      result.error = StreamError::Overrun;
      return result;
    }
    const bool covers_event = first <= kEventIndex && kEventIndex - first < count;
    const bool covers_flush = first <= kFlushIndex && kFlushIndex - first < count;
    if (pipe == 0 && (covers_event | covers_flush)) [[unlikely]] {
      result.error = StreamError::KernelState;
      result.state = covers_event ? reg::kGlEvent : reg::kGlFlushMmu;
      return result;
    }
    word += length;
  }
  result.word = 0;
  return result;
}

// --- VG core ------------------------------------------------------------------------------------------------------------------------------

bool VivGcVgCore::has_fe20(const VivGcIdentity& identity) { return identity.has(kFeatures_PipeVg) && identity.has(kFeatures_Fe20); }
bool VivGcVgCore::vg21(const VivGcIdentity& identity) { return identity.has(kMinor0_Vg21); }

bool VivGcVgCore::soft_reset() {
  const uint32_t isolate = reg::kHiClockControl_IsolateGpu.mask(), reset = reg::kHiClockControl_SoftReset.mask();
  const uint32_t idle_both = reg::kHiClockControl_Idle3d.mask() | reg::kHiClockControl_Idle2d.mask();
  const uint64_t start = time_.now_us();
  attempts_ = 0;
  for (;;) {
    ++attempts_;
    hardware_.write_pm(reg::kPmModuleControls, 0);
    time_.delay_us(kResetStepUs);
    const uint32_t control = hardware_.read(reg::kHiClockControl) & ~(isolate | reset);
    hardware_.write(reg::kHiClockControl, control | isolate);
    hardware_.write(reg::kHiClockControl, control | isolate | reset);
    time_.delay_us(kResetStepUs);
    hardware_.write(reg::kHiClockControl, control | isolate);
    hardware_.write(reg::kHiClockControl, control);
    const bool fe_idle = (hardware_.read(reg::kHiIdleState) & reg::kHiIdleState_Fe.mask()) != 0;
    const bool pipes_idle = (hardware_.read(reg::kHiClockControl) & idle_both) == idle_both;
    if (fe_idle && pipes_idle) return true;
    if (time_.now_us() - start >= kResetTimeoutUs) [[unlikely]] return false;
  }
}

void VivGcVgCore::write_page_table(uint32_t table_physical) {
  static constexpr uint32_t kTables[] = {reg::kMcMmuFePageTable, reg::kMcMmuTxPageTable, reg::kMcMmuPePageTable, reg::kMcMmuPezPageTable,
                                         reg::kMcMmuRaPageTable};
  for (const uint32_t table : kTables) hardware_.write(table, table_physical);
}

void VivGcVgCore::enable_events(uint32_t mask) { hardware_.write(reg::kHiIntrEnbl, mask); }

bool VivGcVgCore::start(uint32_t address, uint32_t count) {
  if (count == 0 || count > fe20::kMaxFetchCount || (address & (fe20::kBufferAlignment - 1)) != 0) [[unlikely]] return false;
  hardware_.write(fe20::kStartAddress, address);
  hardware_.write(fe20::kStartCount, count);
  return true;
}

}  // namespace hardware::viv_gc
