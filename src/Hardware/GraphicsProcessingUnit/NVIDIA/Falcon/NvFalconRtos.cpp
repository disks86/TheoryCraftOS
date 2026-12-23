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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRtos.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStructures.hpp"

namespace hardware::nv_falcon {
namespace {

constexpr uint32_t kMaxQueueIndex = 8;          // the register tables have at most 8 queues per kind
constexpr uint32_t kDrainLimit = 4096;          // messages handled per drain, so a runaway firmware cannot keep the host in the loop
constexpr uint8_t kPmuAcrInitWprRegion = 0x00, kPmuAcrBootstrapFalcon = 0x01, kPmuAcrBootstrapMultiple = 0x03;
constexpr uint8_t kSec2AcrBootstrapFalcon = 0x00;

constexpr uint32_t align4(uint32_t value) { return (value + 3) & ~3u; }

uint32_t le32(ConstByteView bytes, uint32_t at) {
  return uint32_t{bytes[at]} | (uint32_t{bytes[at + 1]} << 8) | (uint32_t{bytes[at + 2]} << 16) | (uint32_t{bytes[at + 3]} << 24);
}
uint16_t le16(ConstByteView bytes, uint32_t at) { return static_cast<uint16_t>(bytes[at] | (bytes[at + 1] << 8)); }
void put32(ByteView bytes, uint32_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

// A register value that is no queue pointer: the GPU is gone or the falcon is not reachable.
[[nodiscard]] NvFalconStatus register_status(uint32_t value) {
  if (value == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(value)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  return NvFalconStatus::Ok;
}

[[nodiscard]] NvFalconStatus ensure_probed(NvFalcon& falcon) { return falcon.probed() ? NvFalconStatus::Ok : falcon.probe(); }

// One ACR command and its reply: the reply must come from the same unit and be at least `reply_min` bytes long.
[[nodiscard]] NvFalconStatus exchange(NvFalconRtos& rtos, ConstByteView command, uint32_t reply_min, ByteView reply) {
  uint32_t size = 0;
  const NvFalconStatus status = rtos.send(command, reply, &size, kRtosAcrTimeoutUs);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (size < reply_min || reply[0] != command[0]) [[unlikely]] return NvFalconStatus::Protocol;
  return NvFalconStatus::Ok;
}

}  // namespace

NvFalconStatus nv_falcon_queue_registers(const NvFalconChip& chip, NvFalconEngine engine, NvFalconQueueRegisters* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconQueueRegisters r;
  if (engine == NvFalconEngine::Pmu && chip.tegra && chip.generation == NvFalconGeneration::SecureBootPmu) {
    r = {reg::kQueuePmuCmdHead, reg::kQueuePmuCmdTail, reg::kQueuePmuCmdHeadStride, reg::kQueuePmuMsgHead, reg::kQueuePmuMsgTail, 0};
  } else if (engine == NvFalconEngine::Sec2 && chip.generation == NvFalconGeneration::SecureBootSec2) {
    r = {reg::kQueueSec2Gp102CmdHead, reg::kQueueSec2Gp102CmdTail, reg::kQueueSec2Gp102CmdHeadStride,
         reg::kQueueSec2Gp102MsgHead, reg::kQueueSec2Gp102MsgTail, reg::kQueueSec2Gp102MsgHeadStride};
  } else if (engine == NvFalconEngine::Sec2 &&
             (chip.generation == NvFalconGeneration::TuringAcr || chip.generation == NvFalconGeneration::AmperePkc)) {
    r = {reg::kQueueSec2Tu102CmdHead, reg::kQueueSec2Tu102CmdTail, reg::kQueueSec2Tu102CmdHeadStride,
         reg::kQueueSec2Tu102MsgHead, reg::kQueueSec2Tu102MsgTail, reg::kQueueSec2Tu102MsgHeadStride};
  } else {
    return NvFalconStatus::Unsupported;
  }
  *out = r;
  return NvFalconStatus::Ok;
}

// --- NvFalconRtos

NvFalconStatus NvFalconRtos::configure() {
  const NvFalconStatus status = nv_falcon_queue_registers(chip_, falcon_.config().engine, &registers_);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (falcon_.config().engine == NvFalconEngine::Pmu) {
    init_bytes_ = layout::NvPmuInitMsg::kSize;
    init_unit_ = kPmuUnitInit;
  } else {
    init_bytes_ = chip_.ga102_or_later ? layout::NvSec2InitMsgV1::kSize : layout::NvSec2InitMsg::kSize;
    init_unit_ = kSec2UnitInit;
  }
  reset();
  configured_ = true;
  return NvFalconStatus::Ok;
}

void NvFalconRtos::reset() {
  kernel::ScopedMutex guard(mutex_);
  initialized_ = false;
  commands_[0] = commands_[1] = Queue{};
  messages_ = Queue{};
  for (Sequence& sequence : sequences_) sequence.state = Slot::Free;
  next_sequence_ = 0;
}

bool NvFalconRtos::initialized() {
  kernel::ScopedMutex guard(mutex_);
  return initialized_;
}

uint32_t NvFalconRtos::unsolicited() {
  kernel::ScopedMutex guard(mutex_);
  return unsolicited_;
}

NvFalconStatus NvFalconRtos::receive() {
  kernel::ScopedMutex guard(mutex_);
  if (!configured_) [[unlikely]] return NvFalconStatus::BadArgument;
  falcon_.clear_interrupts(reg::kIrqSwgen0);
  return receive_locked();
}

NvFalconStatus NvFalconRtos::receive_locked() {
  if (!configured_) [[unlikely]] return NvFalconStatus::BadArgument;
  if (!initialized_) {
    const NvFalconStatus status = process_init_locked();
    if (status != NvFalconStatus::Ok || !initialized_) return status;
  }
  return drain_locked();
}

NvFalconStatus NvFalconRtos::set_queue(Queue& queue, uint32_t index, bool command, uint32_t offset, uint32_t size) {
  if (index >= kMaxQueueIndex || size < 2 * kRtosHeaderBytes || (offset & 3) != 0 || (size & 3) != 0 || offset > UINT32_MAX - size) [[unlikely]] {
    return NvFalconStatus::Protocol;
  }
  // The queue must lie in the falcon's DMEM (or in the EMEM window above 0x01000000).
  if (falcon_.probed() && offset < kEmemAddress && offset + size > falcon_.capabilities().dmem_bytes) [[unlikely]] return NvFalconStatus::Protocol;
  queue.head = (command ? registers_.command_head : registers_.message_head) + index * (command ? registers_.command_stride : registers_.message_stride);
  queue.tail = (command ? registers_.command_tail : registers_.message_tail) + index * (command ? registers_.command_stride : registers_.message_stride);
  queue.offset = offset;
  queue.size = size;
  queue.valid = true;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconRtos::process_init_locked() {
  // The init message sits at the tail of message queue 0 (8.7).
  const uint32_t head = falcon_.read(registers_.message_head);
  const uint32_t tail = falcon_.read(registers_.message_tail);
  NvFalconStatus status = register_status(head);
  if (status == NvFalconStatus::Ok) status = register_status(tail);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (head == tail) return NvFalconStatus::Ok;   // not posted yet
  uint8_t bytes[layout::NvSec2InitMsgV1::kSize] = {};
  ByteView message(bytes, init_bytes_);
  if (head < tail || head - tail < init_bytes_) [[unlikely]] return NvFalconStatus::Protocol;
  status = falcon_.dmem_read(tail, message);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (message[1] != init_bytes_ || message[0] != init_unit_ || message[4] != 0) [[unlikely]] {
    falcon_.write(registers_.message_tail, head);   // resynchronise: the firmware's next message starts at its head
    return NvFalconStatus::Protocol;
  }
  Queue commands[2];
  Queue messages;
  if (falcon_.config().engine == NvFalconEngine::Pmu) {
    // Five {u16 size, u16 offset, u8 index, u8 pad} records: 0 high-priority commands, 1 low-priority commands, 4 messages.
    namespace M = layout::NvPmuInitMsg;
    constexpr uint32_t kRecords[3] = {0, 1, 4};
    for (uint32_t r = 0; r < 3; ++r) {
      const uint32_t i = kRecords[r];
      const uint32_t size = le16(message, M::kQueueInfoSize + i * M::kQueueInfoSizeStride);
      const uint32_t offset = le16(message, M::kQueueInfoOffset + i * M::kQueueInfoOffsetStride);
      const uint32_t index = message[M::kQueueInfoIndex + i * M::kQueueInfoIndexStride];
      status = r < 2 ? set_queue(commands[r], index, true, offset, size) : set_queue(messages, index, false, offset, size);
      if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    }
  } else {
    // Two {u32 offset, u16 size, u8 index, u8 id} records: id 0 the command queue, id 1 the message queue (the same layout in v1).
    namespace M = layout::NvSec2InitMsg;
    static_assert(M::kQueueInfoOffset == layout::NvSec2InitMsgV1::kQueueInfoOffset && M::kQueueInfoId == layout::NvSec2InitMsgV1::kQueueInfoId,
                  "v1 keeps the queue records");
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t offset = le32(message, M::kQueueInfoOffset + i * M::kQueueInfoOffsetStride);
      const uint32_t size = le16(message, M::kQueueInfoSize + i * M::kQueueInfoSizeStride);
      const uint32_t index = message[M::kQueueInfoIndex + i * M::kQueueInfoIndexStride];
      const uint32_t id = message[M::kQueueInfoId + i * M::kQueueInfoIdStride];
      if (id > 1) [[unlikely]] return NvFalconStatus::Protocol;
      status = id == 0 ? set_queue(commands[0], index, true, offset, size) : set_queue(messages, index, false, offset, size);
      if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    }
    if (!commands[0].valid || !messages.valid) [[unlikely]] return NvFalconStatus::Protocol;
  }
  // Consume the init message: the tail moves past it.
  falcon_.write(registers_.message_tail, tail + align4(init_bytes_));
  commands_[0] = commands[0];
  commands_[1] = commands[1];
  messages_ = messages;
  initialized_ = true;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconRtos::drain_locked() {
  const Queue& q = messages_;
  uint32_t position = falcon_.read(q.tail);
  NvFalconStatus status = register_status(position);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const uint32_t end = q.offset + q.size;
  for (uint32_t handled = 0; handled < kDrainLimit; ++handled) {
    const uint32_t head = falcon_.read(q.head);
    status = register_status(head);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    if (head < q.offset || head > end) [[unlikely]] return NvFalconStatus::Protocol;   // (no resynchronisation to a head outside the queue)
    if (head < position) position = q.offset;   // the firmware wrapped to the start of the queue
    if (head == position) {
      falcon_.write(q.tail, position);
      return NvFalconStatus::Ok;
    }
    if (position < q.offset || head - position < kRtosHeaderBytes) [[unlikely]] {
      falcon_.write(q.tail, head);
      return NvFalconStatus::Protocol;
    }
    uint8_t bytes[kRtosMessageMax] = {};
    status = falcon_.dmem_read(position, ByteView(bytes, kRtosHeaderBytes));
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    if (bytes[0] == kRtosUnitRewind) {
      position = q.offset;
      falcon_.write(q.tail, position);
      continue;
    }
    const uint32_t size = bytes[1];
    if (size < kRtosHeaderBytes || size > kRtosMessageMax || size > head - position) [[unlikely]] {
      falcon_.write(q.tail, head);
      return NvFalconStatus::Protocol;
    }
    if (size > kRtosHeaderBytes) {
      status = falcon_.dmem_read(position + kRtosHeaderBytes, ByteView(bytes + kRtosHeaderBytes, size - kRtosHeaderBytes));
      if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    }
    position += align4(size);
    falcon_.write(q.tail, position);
    dispatch(ConstByteView(bytes, size));
  }
  return NvFalconStatus::Ok;
}

void NvFalconRtos::dispatch(ConstByteView message) {
  const uint32_t id = message[3];
  if (id >= kRtosSequences) [[unlikely]] {
    ++unsolicited_;
    return;
  }
  Sequence& sequence = sequences_[id];
  if (sequence.state == Slot::Waiting) {
    ByteView(sequence.reply, kRtosMessageMax).first(message.size()).copy_from(message);
    sequence.size = static_cast<uint32_t>(message.size());
    sequence.state = Slot::Done;
  } else if (sequence.state == Slot::Cancelled) {
    sequence.state = Slot::Free;   // the late reply of a command that timed out
  } else {
    ++unsolicited_;
  }
}

NvFalconStatus NvFalconRtos::reserve(const Queue& q, uint32_t bytes, uint32_t* current, uint32_t* head_out, bool* rewind) {
  uint32_t head = falcon_.read(q.head);
  *current = head;
  const uint32_t tail = falcon_.read(q.tail);
  NvFalconStatus status = register_status(head);
  if (status == NvFalconStatus::Ok) status = register_status(tail);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const uint32_t end = q.offset + q.size;
  if (head < q.offset || head > end || tail < q.offset || tail > end) [[unlikely]] return NvFalconStatus::Protocol;
  *rewind = false;
  uint32_t free = 0;
  if (head >= tail) {
    // Up to the end of the queue, less room for a REWIND header; if the command does not fit, it goes to the start.
    free = end - head >= kRtosHeaderBytes ? end - head - kRtosHeaderBytes : 0;
    if (bytes > free) {
      *rewind = true;
      head = q.offset;
      free = 0;
    }
  }
  if (head < tail) free = tail - head - 1;
  if (bytes > free) return NvFalconStatus::QueueFull;   // (not an error yet: the firmware is consuming)
  *head_out = head;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconRtos::push(const Queue& q, ConstByteView command, uint8_t sequence) {
  const uint32_t bytes = align4(static_cast<uint32_t>(command.size()));
  uint32_t current = 0, head = 0;
  bool rewind = false;
  NvFalconStatus status = reserve(q, bytes, &current, &head, &rewind);
  if (status != NvFalconStatus::Ok) return status;
  if (rewind) {
    // A REWIND header where the head was; the firmware continues reading at the start of the queue.
    const uint8_t marker[kRtosHeaderBytes] = {kRtosUnitRewind, kRtosHeaderBytes, 0, 0};
    status = falcon_.dmem_write(current, ConstByteView(marker, kRtosHeaderBytes));
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  uint8_t buffer[kRtosMessageMax] = {};
  ByteView copy(buffer, command.size());
  (void)copy.copy_from(command);
  copy[2] = kRtosCtrlStatus | kRtosCtrlIntr;
  copy[3] = sequence;
  status = falcon_.dmem_write(head, copy);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  falcon_.write(q.head, head + bytes);   // the doorbell
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconRtos::wait_initialized(uint64_t timeout_us) {
  driver::ITimeSource& time = falcon_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    {
      kernel::ScopedMutex guard(mutex_);
      const NvFalconStatus status = receive_locked();
      if (status != NvFalconStatus::Ok) [[unlikely]] return status;
      if (initialized_) return NvFalconStatus::Ok;
    }
    if (time.now_us() - start >= timeout_us) return NvFalconStatus::Timeout;
    time.delay_us(kRtosPollUs);
  }
}

NvFalconStatus NvFalconRtos::send(ConstByteView command, ByteView reply, uint32_t* reply_bytes, uint64_t timeout_us, NvFalconRtosQueue queue) {
  if (!reply_bytes || command.size() < kRtosHeaderBytes || command.size() > kRtosMessageMax || command[1] != command.size() ||
      command[0] == kRtosUnitRewind) [[unlikely]] {
    return NvFalconStatus::BadArgument;
  }
  if (!configured_) [[unlikely]] return NvFalconStatus::BadArgument;
  // 1. The queues exist only once the init message has been processed (1 s).
  NvFalconStatus status = wait_initialized(kRtosInitTimeoutUs);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  driver::ITimeSource& time = falcon_.time();
  const uint32_t index = static_cast<uint32_t>(queue);
  uint32_t sequence = kRtosSequences;
  {
    kernel::ScopedMutex guard(mutex_);
    if (index > 1 || !commands_[index].valid) [[unlikely]] return NvFalconStatus::BadArgument;
    // 2. A free sequence number.
    for (uint32_t i = 0; i < kRtosSequences; ++i) {
      const uint32_t candidate = (next_sequence_ + i) % kRtosSequences;
      if (sequences_[candidate].state == Slot::Free) {
        sequence = candidate;
        break;
      }
    }
    if (sequence == kRtosSequences) [[unlikely]] return NvFalconStatus::QueueFull;
    sequences_[sequence].state = Slot::Waiting;
    next_sequence_ = (sequence + 1) % kRtosSequences;
  }
  // 3 to 5. Room in the queue (2 s), then the command and the doorbell.
  const uint64_t queued = time.now_us();
  for (;;) {
    {
      kernel::ScopedMutex guard(mutex_);
      if (!initialized_) [[unlikely]] {
        status = NvFalconStatus::Timeout;   // reset() meanwhile: the RTOS went away
      } else {
        status = push(commands_[index], command, static_cast<uint8_t>(sequence));
      }
      if (status != NvFalconStatus::QueueFull || time.now_us() - queued >= kRtosQueueSpaceTimeoutUs) {
        if (status != NvFalconStatus::Ok) [[unlikely]] {
          sequences_[sequence].state = Slot::Free;
          return status;
        }
        break;
      }
      // Messages may be what the firmware waits to post before it takes more commands.
      (void)drain_locked();
    }
    time.delay_us(kRtosPollUs);
  }
  // 6. The reply with this sequence number.
  const uint64_t sent = time.now_us();
  for (;;) {
    {
      kernel::ScopedMutex guard(mutex_);
      Sequence& slot = sequences_[sequence];
      if (slot.state == Slot::Waiting && initialized_) status = drain_locked();
      if (slot.state == Slot::Done) {
        const uint32_t size = slot.size;
        slot.state = Slot::Free;
        if (reply.size() < size) [[unlikely]] return NvFalconStatus::BadArgument;
        (void)reply.first(size).copy_from(ConstByteView(slot.reply, size));
        *reply_bytes = size;
        return NvFalconStatus::Ok;
      }
      const bool gone = slot.state == Slot::Free || !initialized_;   // reset() meanwhile
      if (gone || status == NvFalconStatus::DeviceLost || status == NvFalconStatus::PrivBlocked || time.now_us() - sent >= timeout_us) {
        if (slot.state == Slot::Waiting) slot.state = Slot::Cancelled;   // a late reply frees it
        if (gone) return NvFalconStatus::Timeout;
        return status == NvFalconStatus::DeviceLost || status == NvFalconStatus::PrivBlocked ? status : NvFalconStatus::Timeout;
      }
    }
    time.delay_us(kRtosPollUs);
  }
}

// --- ACR commands

uint8_t nv_falcon_sec2_acr_unit(const NvFalconChip& chip) { return chip.generation == NvFalconGeneration::SecureBootSec2 ? 0x08 : 0x07; }
uint8_t nv_falcon_sec2_unload_unit(const NvFalconChip& chip) { return chip.generation == NvFalconGeneration::SecureBootSec2 ? 0x06 : 0x05; }

NvFalconStatus nv_falcon_pmu_acr_init_wpr_region(NvFalconRtos& pmu) {
  namespace C = layout::NvPmuAcrInitWprRegionCmd;
  namespace M = layout::NvPmuAcrInitWprRegionMsg;
  uint8_t command[C::kSize] = {};
  ByteView c(command, C::kSize);
  c[C::kCmdHdrUnitId] = kPmuUnitAcr;
  c[C::kCmdHdrSize] = C::kSize;
  c[C::kCmdCmdType] = kPmuAcrInitWprRegion;
  put32(c, C::kRegionId, kAcrWprRegionId);
  put32(c, C::kWprOffset, 0);
  uint8_t reply[kRtosMessageMax] = {};
  const NvFalconStatus status = exchange(pmu, c, M::kSize, ByteView(reply, kRtosMessageMax));
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  return le32(ConstByteView(reply, kRtosMessageMax), M::kErrorCode) == 0 ? NvFalconStatus::Ok : NvFalconStatus::FirmwareError;
}

NvFalconStatus nv_falcon_pmu_acr_bootstrap_falcon(NvFalconRtos& pmu, uint32_t falcon_id, bool reset) {
  if (falcon_id != kLsfPmu && falcon_id != kLsfFecs && falcon_id != kLsfGpccs) [[unlikely]] return NvFalconStatus::BadArgument;
  namespace C = layout::NvPmuAcrBootstrapFalconCmd;
  namespace M = layout::NvPmuAcrBootstrapFalconMsg;
  uint8_t command[C::kSize] = {};
  ByteView c(command, C::kSize);
  c[C::kCmdHdrUnitId] = kPmuUnitAcr;
  c[C::kCmdHdrSize] = C::kSize;
  c[C::kCmdCmdType] = kPmuAcrBootstrapFalcon;
  put32(c, C::kFlags, reset ? 0 : 1);
  put32(c, C::kFalconId, falcon_id);
  uint8_t reply[kRtosMessageMax] = {};
  const NvFalconStatus status = exchange(pmu, c, M::kSize, ByteView(reply, kRtosMessageMax));
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  return le32(ConstByteView(reply, kRtosMessageMax), M::kFalconId) == falcon_id ? NvFalconStatus::Ok : NvFalconStatus::FirmwareError;
}

NvFalconStatus nv_falcon_pmu_acr_bootstrap_falcons(NvFalconRtos& pmu, uint32_t falcon_mask, uint32_t use_va_mask, uint64_t wpr_address, bool reset) {
  constexpr uint32_t kAllowed = (1u << kLsfPmu) | (1u << kLsfFecs) | (1u << kLsfGpccs);
  if (falcon_mask == 0 || (falcon_mask & ~kAllowed) != 0 || (use_va_mask & ~falcon_mask) != 0) [[unlikely]] return NvFalconStatus::BadArgument;
  namespace C = layout::NvPmuAcrBootstrapMultipleFalconsCmd;
  namespace M = layout::NvPmuAcrBootstrapMultipleFalconsMsg;
  uint8_t command[C::kSize] = {};
  ByteView c(command, C::kSize);
  c[C::kCmdHdrUnitId] = kPmuUnitAcr;
  c[C::kCmdHdrSize] = C::kSize;
  c[C::kCmdCmdType] = kPmuAcrBootstrapMultiple;
  put32(c, C::kFlags, reset ? 0 : 1);
  put32(c, C::kFalconMask, falcon_mask);
  put32(c, C::kUseVaMask, use_va_mask);
  put32(c, C::kWprLo, static_cast<uint32_t>(wpr_address));
  put32(c, C::kWprHi, static_cast<uint32_t>(wpr_address >> 32));
  uint8_t reply[kRtosMessageMax] = {};
  const NvFalconStatus status = exchange(pmu, c, M::kSize, ByteView(reply, kRtosMessageMax));
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  return le32(ConstByteView(reply, kRtosMessageMax), M::kFalconMask) == falcon_mask ? NvFalconStatus::Ok : NvFalconStatus::FirmwareError;
}

NvFalconStatus nv_falcon_sec2_acr_bootstrap_falcon(NvFalconRtos& sec2, uint32_t falcon_id, bool reset) {
  if (falcon_id != kLsfFecs && falcon_id != kLsfGpccs && falcon_id != kLsfSec2) [[unlikely]] return NvFalconStatus::BadArgument;
  const bool v1 = sec2.chip().ga102_or_later;
  namespace C = layout::NvSec2AcrBootstrapFalconCmdV1;   // the original form is its first 16 bytes
  namespace M = layout::NvSec2AcrBootstrapFalconMsg;
  static_assert(layout::NvSec2AcrBootstrapFalconCmd::kFalconId == C::kFalconId && M::kFalconId == layout::NvSec2AcrBootstrapFalconMsgV1::kFalconId,
                "v1 extends the original command and message");
  const uint32_t size = v1 ? C::kSize : layout::NvSec2AcrBootstrapFalconCmd::kSize;
  uint8_t command[C::kSize] = {};
  ByteView c(command, size);
  c[C::kCmdHdrUnitId] = nv_falcon_sec2_acr_unit(sec2.chip());
  c[C::kCmdHdrSize] = static_cast<uint8_t>(size);
  c[C::kCmdCmdType] = kSec2AcrBootstrapFalcon;
  put32(c, C::kFlags, reset ? 0 : 1);
  put32(c, C::kFalconId, falcon_id);   // (v1: unkn08 / unkn0c stay 0)
  uint8_t reply[kRtosMessageMax] = {};
  const uint32_t reply_min = v1 ? layout::NvSec2AcrBootstrapFalconMsgV1::kSize : M::kSize;
  const NvFalconStatus status = exchange(sec2, c, reply_min, ByteView(reply, kRtosMessageMax));
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const ConstByteView r(reply, kRtosMessageMax);
  return le32(r, M::kErrorCode) == 0 && le32(r, M::kFalconId) == falcon_id ? NvFalconStatus::Ok : NvFalconStatus::FirmwareError;
}

NvFalconStatus nv_falcon_sec2_acr_unload(NvFalconRtos& sec2) {
  const uint8_t command[kRtosHeaderBytes] = {nv_falcon_sec2_unload_unit(sec2.chip()), kRtosHeaderBytes, 0, 0};
  uint8_t reply[kRtosMessageMax] = {};
  uint32_t size = 0;
  return sec2.send(ConstByteView(command, kRtosHeaderBytes), ByteView(reply, kRtosMessageMax), &size, kRtosAcrTimeoutUs);
}

// --- Bring-up and teardown

NvFalconStatus nv_falcon_sec2_rtos_start(NvFalconRtos& sec2, bool reset, uint64_t timeout_us) {
  NvFalcon& falcon = sec2.falcon();
  if (falcon.config().engine != NvFalconEngine::Sec2) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconStatus status = sec2.configure();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = ensure_probed(falcon);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (reset) {
    status = falcon.reset();
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  falcon.disable_interrupts(0xffffffffu);
  falcon.start_cpu();
  return timeout_us ? sec2.wait_initialized(timeout_us) : NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_sec2_rtos_stop(NvFalconRtos& sec2) {
  NvFalcon& falcon = sec2.falcon();
  NvFalconStatus first = NvFalconStatus::Ok;
  if (sec2.initialized()) {
    first = nv_falcon_sec2_acr_unload(sec2);
    if (first == NvFalconStatus::Ok) first = falcon.wait(reg::kCpuctl, reg::kCpuctl_Halted.mask(), reg::kCpuctl_Halted.mask(), kHaltTimeoutUs, kLongPollUs);
  }
  const NvFalconStatus disabled = falcon.disable();
  sec2.reset();
  return first != NvFalconStatus::Ok ? first : disabled;
}

NvFalconStatus nv_falcon_pmu_rtos_start(NvFalconRtos& pmu, uint64_t timeout_us) {
  NvFalcon& falcon = pmu.falcon();
  if (falcon.config().engine != NvFalconEngine::Pmu) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconStatus status = pmu.configure();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = ensure_probed(falcon);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  namespace A = layout::NvPmuArgs;
  const uint32_t dmem = falcon.capabilities().dmem_bytes;
  if (dmem < A::kSize) [[unlikely]] return NvFalconStatus::OutOfRange;
  uint8_t args[A::kSize] = {};
  args[A::kSecureMode] = 1;
  status = falcon.dmem_write(dmem - A::kSize, ConstByteView(args, A::kSize));
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  falcon.start_cpu();
  return timeout_us ? pmu.wait_initialized(timeout_us) : NvFalconStatus::Ok;
}

}  // namespace hardware::nv_falcon
