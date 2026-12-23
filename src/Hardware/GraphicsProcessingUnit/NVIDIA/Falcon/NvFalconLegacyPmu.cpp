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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyPmu.hpp"

namespace hardware::nv_falcon {
namespace {

constexpr uint32_t kScrubbing = 0x6;                 // DMACTL bits 2:1
constexpr uint32_t kDmemcWrite = 0x01000000;         // auto-increment on write
constexpr uint32_t kDmemcRead = 0x02000000;          // auto-increment on read
constexpr uint32_t kIntrUasFault = 0x20, kIntrMessage = 0x40, kIntrMmioTrap = 0x80;
constexpr uint32_t kUasFaultValid = 1u << 31;
constexpr uint32_t kFifoWrap = 0x8, kFifoIndexMask = 0xf, kFifoSlotMask = 0x7;
constexpr uint32_t kMutexPollUs = 10;
constexpr uint32_t kReplyPollUs = 100;

// Display registers memx reads to choose the VBLANK head (8.10).
constexpr uint32_t kDisplayHeadsActive = 0x610050;
constexpr uint32_t kDisplayHeadResolution = 0x610b40, kDisplayHeadStride = 0x540;

constexpr bool runs_nouveau_fuc(const NvFalconChip& chip) {
  // GT215 .. GM107, and the GM20x boards nouveau runs without secure boot (7.7). GF117 has no PMU; GA100+ hide it behind GSP-RM.
  if (!chip.has_pmu || chip.ga100_or_later) return false;
  return chip.generation == NvFalconGeneration::Unsecured || (chip.chipset >= 0x120 && chip.chipset <= 0x126);
}

void put32(uint8_t* bytes, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}
uint32_t get32(const uint8_t* bytes) {
  return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) | (uint32_t{bytes[3]} << 24);
}

}  // namespace

// --- Bring-up (7.7)

NvFalconStatus NvFalconLegacyPmu::wait_nonzero(uint32_t offset, uint32_t* value) {
  driver::ITimeSource& time = falcon_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    const uint32_t v = falcon_.read(offset);
    if (v == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
    if (v != 0) {
      *value = v;
      return NvFalconStatus::Ok;
    }
    if (time.now_us() - start >= kPmuQueueTimeoutUs) [[unlikely]] return NvFalconStatus::Timeout;
    time.delay_us(kLongPollUs);
  }
}

NvFalconStatus NvFalconLegacyPmu::start(ConstByteView code, ConstByteView data) {
  if (!runs_nouveau_fuc(chip_) || falcon_.config().engine != NvFalconEngine::Pmu) [[unlikely]] return NvFalconStatus::Unsupported;
  if (code.empty()) [[unlikely]] return NvFalconStatus::BadImage;
  started_ = false;
  // 1. A running PMU: mask its interrupts and wait until it is idle.
  if (falcon_.pmc_enabled()) {
    falcon_.disable_interrupts(0x0000ffff);
    const NvFalconStatus status = falcon_.wait(reg::kIdlestate, 0xffffffffu, 0, kPmuStopTimeoutUs, kLongPollUs);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  // 2. Reset (GT215: 0x022210 bit 0; GF100+: PMC_ENABLE bit 13), then wait for the scrubbing.
  falcon_.pmc_enable(false);
  falcon_.pmc_enable(true);
  NvFalconStatus status = falcon_.wait(reg::kDmactl, kScrubbing, 0, kPmuStopTimeoutUs, kLongPollUs);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (!falcon_.probed()) {
    status = falcon_.probe();
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  // 3, 4. Data, then code (a tag every 64 words, no padding).
  status = falcon_.dmem_write(0, data);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = falcon_.imem_write(0, code, 0, false, 0, false);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  // 5. Start.
  falcon_.write(reg::kDmactl, 0);
  falcon_.write(reg::kBootvec, 0);
  falcon_.write(reg::kCpuctl, 2);
  // 6. The firmware publishes its queues: bits 15:0 the DMEM base, bits 31:16 the size.
  uint32_t h2d = 0, d2h = 0;
  status = wait_nonzero(reg::kPmuH2d, &h2d);
  if (status == NvFalconStatus::Ok) status = wait_nonzero(reg::kPmuD2h, &d2h);
  if (status != NvFalconStatus::Ok) [[unlikely]] {
    stop();
    return status;
  }
  send_base_ = h2d & 0xffff;
  send_size_ = h2d >> 16;
  receive_base_ = d2h & 0xffff;
  receive_size_ = d2h >> 16;
  // Each queue holds 8 slots of 16 bytes inside DMEM.
  const uint32_t dmem = falcon_.capabilities().dmem_bytes;
  constexpr uint32_t kQueueBytes = kPmuQueueSlots * kPmuQueueSlotBytes;
  if (send_size_ < kQueueBytes || receive_size_ < kQueueBytes || send_base_ > dmem - kQueueBytes || receive_base_ > dmem - kQueueBytes ||
      ((send_base_ | receive_base_) & 3) != 0) [[unlikely]] {
    stop();
    return NvFalconStatus::Protocol;
  }
  // 7.
  falcon_.enable_interrupts(kPmuInterruptsHost);
  started_ = true;
  return NvFalconStatus::Ok;
}

void NvFalconLegacyPmu::stop() {
  falcon_.disable_interrupts(kPmuInterruptsStop);
  started_ = false;
}

// --- FIFO (8.9)

NvFalconStatus NvFalconLegacyPmu::acquire_mutex(uint32_t owner, uint64_t timeout_us) {
  if (owner == 0) [[unlikely]] return NvFalconStatus::BadArgument;
  driver::ITimeSource& time = falcon_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    falcon_.write(reg::kPmuMutex, owner);
    const uint32_t value = falcon_.read(reg::kPmuMutex);
    if (value == owner) return NvFalconStatus::Ok;
    if (value == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
    if (time.now_us() - start >= timeout_us) [[unlikely]] return NvFalconStatus::Timeout;
    time.delay_us(kMutexPollUs);
  }
}

void NvFalconLegacyPmu::release_mutex() { falcon_.write(reg::kPmuMutex, 0); }

NvFalconStatus NvFalconLegacyPmu::send(const NvFalconPmuMessage& message) {
  if (!started_) [[unlikely]] return NvFalconStatus::BadArgument;
  // 1. Room in the FIFO: the PMU's get differs from put with the wrap bit flipped.
  const uint32_t put = falcon_.read(reg::kPmuFifoPut) & kFifoIndexMask;
  NvFalconStatus status = NvFalconStatus::Ok;
  {
    driver::ITimeSource& time = falcon_.time();
    const uint64_t start = time.now_us();
    for (;;) {
      const uint32_t get = falcon_.read(reg::kPmuFifoGet);
      if (get == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
      if ((get & kFifoIndexMask) != (put ^ kFifoWrap)) break;
      if (time.now_us() - start >= kPmuQueueTimeoutUs) [[unlikely]] return NvFalconStatus::QueueFull;
      time.delay_us(kLongPollUs);
    }
  }
  // 2..4.
  status = acquire_mutex(kPmuMutexSend);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  uint8_t slot[kPmuQueueSlotBytes];
  put32(slot + 0, message.process);
  put32(slot + 4, message.message);
  put32(slot + 8, message.data0);
  put32(slot + 12, message.data1);
  status = falcon_.dmem_write(((put & kFifoSlotMask) << 4) + send_base_, ConstByteView(slot, sizeof(slot)));
  if (status == NvFalconStatus::Ok) falcon_.write(reg::kPmuFifoPut, (put + 1) & kFifoIndexMask);
  release_mutex();
  return status;
}

NvFalconStatus NvFalconLegacyPmu::receive(NvFalconPmuMessage* out, bool* got) {
  if (!out || !got) [[unlikely]] return NvFalconStatus::BadArgument;
  *got = false;
  if (!started_) [[unlikely]] return NvFalconStatus::BadArgument;
  const uint32_t get = falcon_.read(reg::kPmuRfifoGet);
  const uint32_t put = falcon_.read(reg::kPmuRfifoPut);
  if (get == 0xffffffffu || put == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if ((get & kFifoIndexMask) == (put & kFifoIndexMask)) return NvFalconStatus::Ok;   // empty
  NvFalconStatus status = acquire_mutex(kPmuMutexReceive);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  uint8_t slot[kPmuQueueSlotBytes];
  status = falcon_.dmem_read(((get & kFifoSlotMask) << 4) + receive_base_, ByteView(slot, sizeof(slot)));
  if (status == NvFalconStatus::Ok) falcon_.write(reg::kPmuRfifoGet, (get + 1) & kFifoIndexMask);
  release_mutex();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  out->process = get32(slot + 0);
  out->message = get32(slot + 4);
  out->data0 = get32(slot + 8);
  out->data1 = get32(slot + 12);
  *got = true;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconLegacyPmu::call(const NvFalconPmuMessage& message, NvFalconPmuMessage* reply, uint64_t timeout_us) {
  if (!reply) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconStatus status = send(message);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  driver::ITimeSource& time = falcon_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    NvFalconPmuMessage received;
    bool got = false;
    status = receive(&received, &got);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    if (got) {
      if (received.process == message.process) {
        *reply = received;
        // The message bit is acknowledged by whoever drained the FIFO (8.9).
        falcon_.clear_interrupts(kIntrMessage);
        return NvFalconStatus::Ok;
      }
      if (listener_) {
        listener_->on_message(received);
      } else {
        ++dropped_;
      }
      continue;
    }
    if (time.now_us() - start >= timeout_us) [[unlikely]] return NvFalconStatus::Timeout;
    time.delay_us(kReplyPollUs);
  }
}

uint32_t NvFalconLegacyPmu::service_interrupts(INvFalconPmuListener& listener) {
  const uint32_t stat = falcon_.read(reg::kIrqstat);
  if (stat == 0xffffffffu) [[unlikely]] return 0;
  const uint32_t pending = stat & falcon_.read(reg::kIrqmask);
  uint32_t rest = pending;
  if (rest & kIntrUasFault) {
    const uint32_t fault = falcon_.read(reg::kPmuUasFaultStatus);
    if (fault & kUasFaultValid) {
      listener.on_uas_fault(fault, falcon_.read(reg::kPmuUasFaultAddr));
      falcon_.write(reg::kPmuUasFaultStatus, 0);
      rest &= ~kIntrUasFault;
    }
  }
  if (rest & kIntrMessage) {
    for (uint32_t i = 0; i < 2 * kPmuQueueSlots; ++i) {   // (bounded: the FIFO holds 8)
      NvFalconPmuMessage message;
      bool got = false;
      if (receive(&message, &got) != NvFalconStatus::Ok || !got) break;
      listener.on_message(message);
    }
    falcon_.write(reg::kPmuIntrAck, kIntrMessage);
    rest &= ~kIntrMessage;
  }
  if (rest & kIntrMmioTrap) {
    listener.on_mmio_trap(falcon_.read(reg::kPmuMmioAddr), falcon_.read(reg::kPmuMmioData));
    falcon_.write(reg::kPmuIntrAck, kIntrMmioTrap);
    rest &= ~kIntrMmioTrap;
  }
  if (rest != 0) {
    listener.on_other(rest);
    falcon_.write(reg::kPmuIntrAck, rest);
  }
  return pending;
}

// --- Process messages

NvFalconStatus NvFalconLegacyPmu::memx_info(uint32_t which, uint32_t* base, uint32_t* size) {
  if (!base || !size || which > kPmuMemxInfoTrain) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconPmuMessage reply;
  const NvFalconStatus status = call({kPmuProcessMemx, kPmuMemxInfo, which, 0}, &reply);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  // The buffer must lie inside DMEM.
  const uint32_t dmem = falcon_.capabilities().dmem_bytes;
  if (reply.data0 > dmem || reply.data1 > dmem - reply.data0 || (reply.data0 & 3) != 0) [[unlikely]] return NvFalconStatus::Protocol;
  *base = reply.data0;
  *size = reply.data1;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconLegacyPmu::memx_exec(uint32_t start, uint32_t end, uint32_t* elapsed_ns, uint32_t* input) {
  if (end < start) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconPmuMessage reply;
  const NvFalconStatus status = call({kPmuProcessMemx, kPmuMemxExec, start, end}, &reply);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (elapsed_ns) *elapsed_ns = reply.data0;
  if (input) *input = reply.data1;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconLegacyPmu::i2c_word(uint8_t port, uint16_t address, uint8_t reg, uint32_t* word) {
  if (address > 0x3ff) [[unlikely]] return NvFalconStatus::BadArgument;   // bits 23:14 hold the address
  *word = (uint32_t{port} << 24) | (uint32_t{address} << 14) | reg;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconLegacyPmu::i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value) {
  if (!value) [[unlikely]] return NvFalconStatus::BadArgument;
  uint32_t word = 0;
  NvFalconStatus status = i2c_word(port, address, reg, &word);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  NvFalconPmuMessage reply;
  status = call({kPmuProcessI2c, kPmuI2cRd08, word, 0}, &reply);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (reply.data0 != 0) [[unlikely]] return NvFalconStatus::FirmwareError;   // the transfer failed (data0 = status)
  *value = static_cast<uint8_t>(reply.data1);
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconLegacyPmu::i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync) {
  constexpr uint32_t kSync = 1u << 8;
  uint32_t word = 0;
  NvFalconStatus status = i2c_word(port, address, reg, &word);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const NvFalconPmuMessage message{kPmuProcessI2c, kPmuI2cWr08, word | (sync ? kSync : 0u), value};
  if (!sync) return send(message);
  NvFalconPmuMessage reply;
  status = call(message, &reply);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  return reply.data0 == 0 ? NvFalconStatus::Ok : NvFalconStatus::FirmwareError;
}

NvFalconStatus NvFalconLegacyPmu::read_train_result(ArrayView<uint32_t> out, uint32_t* words) {
  if (!words) [[unlikely]] return NvFalconStatus::BadArgument;
  *words = 0;
  if (!chip_.gt215_pmu) [[unlikely]] return NvFalconStatus::Unsupported;   // TRAIN exists in the GT215 firmware only (8.10)
  uint32_t base = 0, size = 0;
  NvFalconStatus status = memx_info(kPmuMemxInfoTrain, &base, &size);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const uint64_t count = size / 4 < out.size() ? size / 4 : out.size();
  status = acquire_mutex(kPmuMutexMemx);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  falcon_.write(reg::kDmemc, kDmemcRead | base);
  for (uint64_t i = 0; i < count; ++i) out[i] = falcon_.read(reg::kDmemd);
  release_mutex();
  *words = static_cast<uint32_t>(count);
  return NvFalconStatus::Ok;
}

// --- memx (8.10)

NvFalconStatus NvFalconMemx::begin() {
  abort();
  status_ = NvFalconStatus::Ok;
  NvFalconStatus status = pmu_.memx_info(kPmuMemxInfoData, &base_, &size_);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status_ = status;
  status = pmu_.acquire_mutex(kPmuMutexMemx);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status_ = status;
  pmu_.falcon().write(reg::kDmemc, kDmemcWrite | base_);
  active_ = true;
  written_words_ = 0;
  opcode_ = 0;
  pending_count_ = 0;
  return NvFalconStatus::Ok;
}

void NvFalconMemx::flush() {
  if (opcode_ == 0 || status_ != NvFalconStatus::Ok) return;
  const uint32_t words = 1 + pending_count_;
  if (words > size_ / 4 - written_words_) [[unlikely]] {   // the script buffer is full
    status_ = NvFalconStatus::OutOfRange;
    return;
  }
  NvFalcon& falcon = pmu_.falcon();
  falcon.write(reg::kDmemd, (pending_count_ << 16) | opcode_);
  for (uint32_t i = 0; i < pending_count_; ++i) falcon.write(reg::kDmemd, pending_[i]);
  written_words_ += words;
  opcode_ = 0;
  pending_count_ = 0;
}

void NvFalconMemx::command(uint32_t opcode, const uint32_t* args, uint32_t count) {
  if (!active_) [[unlikely]] {
    if (status_ == NvFalconStatus::Ok) status_ = NvFalconStatus::BadArgument;
    return;
  }
  if (status_ != NvFalconStatus::Ok) [[unlikely]] return;
  if (pending_count_ + count >= kMaxPendingWords || (opcode_ != 0 && opcode_ != opcode)) flush();
  opcode_ = opcode;
  for (uint32_t i = 0; i < count; ++i) pending_[pending_count_++] = args[i];
}

void NvFalconMemx::wr32(uint32_t address, uint32_t data) {
  const uint32_t args[2] = {address, data};
  command(kWr32, args, 2);
}

void NvFalconMemx::wait(uint32_t address, uint32_t mask, uint32_t data, uint32_t timeout_ns) {
  const uint32_t args[4] = {address, mask, data, timeout_ns};
  command(kWait, args, 4);
  flush();
}

void NvFalconMemx::delay(uint32_t ns) {
  command(kDelay, &ns, 1);
  flush();
}

void NvFalconMemx::vblank() {
  if (pmu_.chip().chipset >= 0x0d0) return;   // GF119+: not available, skipped (8.10)
  driver::IRegisterSpace& bar0 = pmu_.falcon().bar0();
  uint64_t best = 0;
  uint32_t head = 0;
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t active = bar0.read32(kDisplayHeadsActive);
    if (active == 0xffffffffu || (active & (2u << (i * 8))) == 0) continue;
    const uint32_t resolution = bar0.read32(kDisplayHeadResolution + kDisplayHeadStride * i);
    // Width in bits 15:0, height in bits 31:16: the head with the most pixels (status file: settled from nouveau).
    const uint64_t pixels = uint64_t{resolution & 0xffff} * (resolution >> 16);
    if (pixels > best) {
      best = pixels;
      head = i;
    }
  }
  if (best == 0) return;   // no active head: the op is not emitted
  command(kVblank, &head, 1);
  flush();
}

void NvFalconMemx::train() {
  if (!pmu_.chip().gt215_pmu) [[unlikely]] {
    if (status_ == NvFalconStatus::Ok) status_ = NvFalconStatus::Unsupported;
    return;
  }
  command(kTrain, nullptr, 0);
}

NvFalconStatus NvFalconMemx::finish(NvFalconMemxResult* result) {
  if (!active_) [[unlikely]] return status_ == NvFalconStatus::Ok ? NvFalconStatus::BadArgument : status_;
  flush();
  NvFalcon& falcon = pmu_.falcon();
  const uint32_t end = falcon.read(reg::kDmemc) & 0xffffff;
  pmu_.release_mutex();
  active_ = false;
  if (status_ != NvFalconStatus::Ok) [[unlikely]] return status_;
  // The end offset must be where the words written leave it.
  if (end != base_ + written_words_ * 4) [[unlikely]] return status_ = NvFalconStatus::Protocol;
  NvFalconMemxResult outcome;
  outcome.start = base_;
  outcome.end = end;
  const NvFalconStatus status = pmu_.memx_exec(base_, end, &outcome.elapsed_ns, &outcome.input);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status_ = status;
  if (result) *result = outcome;
  return NvFalconStatus::Ok;
}

void NvFalconMemx::abort() {
  if (!active_) return;
  pmu_.release_mutex();
  active_ = false;
  opcode_ = 0;
  pending_count_ = 0;
}

}  // namespace hardware::nv_falcon
