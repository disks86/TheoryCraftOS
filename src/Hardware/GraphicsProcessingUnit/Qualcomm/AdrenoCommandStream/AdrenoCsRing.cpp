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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::adreno_cs {

namespace {

constexpr bool power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }

uint32_t log2_of(uint64_t value) { return 63u - static_cast<uint32_t>(__builtin_clzll(value)); }

uint32_t load_le32(ByteView bytes, uint64_t offset) {
  const ByteView word = bytes.subview(offset, 4);
  return uint32_t{word[0]} | (uint32_t{word[1]} << 8) | (uint32_t{word[2]} << 16) | (uint32_t{word[3]} << 24);
}

void store_le32(ByteView bytes, uint64_t offset, uint32_t value) {
  const ByteView word = bytes.subview(offset, 4);
  word[0] = static_cast<uint8_t>(value);
  word[1] = static_cast<uint8_t>(value >> 8);
  word[2] = static_cast<uint8_t>(value >> 16);
  word[3] = static_cast<uint8_t>(value >> 24);
}

}  // namespace

bool rb_cntl_value(uint32_t ring_bytes, uint32_t block_bytes, bool hardware_shadow, uint32_t* out) {
  if (!power_of_two(ring_bytes) || !power_of_two(block_bytes) || ring_bytes < 8 || block_bytes < 8) [[unlikely]] return false;
  const uint32_t bufsz = log2_of(ring_bytes / 8);
  const uint32_t blksz = log2_of(block_bytes / 8);
  if (bufsz > 63 || blksz > 63) [[unlikely]] return false;
  *out = kRbCntlBufSz.place(bufsz) | kRbCntlBlkSz.place(blksz) | (hardware_shadow ? 0u : kRbCntlNoUpdate);
  return true;
}

RptrPolicy rptr_policy(Generation generation, bool has_apriv, bool firmware_where_am_i) {
  RptrPolicy policy;
  if (generation <= Generation::A4xx) return policy;   // NO_UPDATE, RPTR by MMIO ([KGSL-3.4]: the shadow cannot be trusted there)
  if (generation >= Generation::A6xx && has_apriv) {
    policy.source = RptrSource::HardwareShadow;
    policy.no_update = false;
    policy.shadow_buffer = true;
    policy.privileged_buffers = true;
    return policy;
  }
  // A5xx, and A6xx and later without APRIV: CP_WHERE_AM_I where the firmware has it (Linux uses it on A5xx and A6xx only), else MMIO.
  if (firmware_where_am_i && generation <= Generation::A6xx) {
    policy.source = RptrSource::WhereAmI;
    policy.shadow_buffer = true;
  }
  return policy;
}

// --- Memptrs ---

bool Memptrs::attach(ByteView block, uint64_t gpu_address) {
  if (block.size() != kMemptrsBytes || (driver::dma_bus_address(block.data()) & 7) != 0 || (gpu_address & 7) != 0) [[unlikely]] return false;
  block_ = block;
  gpu_address_ = gpu_address;
  return true;
}

uint32_t Memptrs::load32(uint32_t offset) const { return load_le32(block_, offset); }
uint64_t Memptrs::load64(uint32_t offset) const { return uint64_t{load_le32(block_, offset)} | (uint64_t{load_le32(block_, offset + 4)} << 32); }
void Memptrs::store32(uint32_t offset, uint32_t value) { store_le32(block_, offset, value); }
void Memptrs::store64(uint32_t offset, uint64_t value) {
  store_le32(block_, offset, static_cast<uint32_t>(value));
  store_le32(block_, offset + 4, static_cast<uint32_t>(value >> 32));
}
void Memptrs::clean() const { driver::dma_clean(block_); }
void Memptrs::invalidate() const { driver::dma_invalidate(block_); }

// --- Ring ---

const char* ring_status_name(RingStatus status) {
  static constexpr const char* kNames[] = {"ok", "no space (RPTR did not move)", "packet larger than the ring", "bad stream", "RPTR outside the ring",
                                           "not ready"};
  const uint8_t index = static_cast<uint8_t>(status);
  return index < 6 ? kNames[index] : "unknown";
}

bool Ring::attach(ByteView memory, uint64_t gpu_address) {
  if (!power_of_two(memory.size()) || memory.size() < 64 || memory.size() / 4 > 0x80000000ull || (gpu_address & 3) != 0 ||
      (driver::dma_bus_address(memory.data()) & 3) != 0) [[unlikely]]
    return false;
  memory_ = memory;
  gpu_address_ = gpu_address;
  size_dwords_ = static_cast<uint32_t>(memory.size() / 4);
  reset();
  return true;
}

void Ring::reset() {
  write_ = 0;
  committed_ = 0;
}

uint32_t Ring::dword_at(uint32_t position) const { return load_le32(memory_, uint64_t{position & (size_dwords_ - 1)} * 4); }

void Ring::put(uint32_t value) {
  store_le32(memory_, uint64_t{write_} * 4, value);
  write_ = (write_ + 1) & (size_dwords_ - 1);
}

RingStatus Ring::reserve(uint32_t dwords, IRptrReader& rptr, driver::ITimeSource& time, uint64_t timeout_us) {
  if (!ready()) [[unlikely]] return RingStatus::NotReady;
  if (dwords > size_dwords_ - 1) [[unlikely]] return RingStatus::TooLarge;
  bool bad = false;
  const bool room = driver::IRegisterSpace::poll(time, timeout_us, kRingPollIntervalUs, [&] {
    const uint32_t value = rptr.read_rptr();
    if (value >= size_dwords_) {
      bad = true;
      return true;
    }
    return free_dwords(value) >= dwords;
  });
  if (bad) [[unlikely]] return RingStatus::BadRptr;
  return room ? RingStatus::Ok : RingStatus::NoSpace;
}

RingStatus Ring::write_packet(ArrayView<const uint32_t> packet, IRptrReader& rptr, driver::ITimeSource& time, uint64_t timeout_us) {
  if (packet.size() > 0xFFFFFFFFull) [[unlikely]] return RingStatus::TooLarge;
  const RingStatus status = reserve(static_cast<uint32_t>(packet.size()), rptr, time, timeout_us);
  if (status != RingStatus::Ok) [[unlikely]] return status;
  for (const uint32_t dword : packet) put(dword);
  return RingStatus::Ok;
}

RingStatus Ring::write_stream(Generation generation, ArrayView<const uint32_t> stream, IRptrReader& rptr, driver::ITimeSource& time, uint64_t timeout_us) {
  if (!ready()) [[unlikely]] return RingStatus::NotReady;
  const uint32_t start = write_;
  uint64_t index = 0;
  while (index < stream.size()) {
    const PacketHeader header = decode_header(generation, stream[index]);
    if (!header.ok() || header.total_dwords() > stream.size() - index) [[unlikely]] {
      write_ = start;   // nothing of this stream was committed: drop it whole
      return RingStatus::BadStream;
    }
    const RingStatus status = write_packet(stream.subview(index, header.total_dwords()), rptr, time, timeout_us);
    if (status != RingStatus::Ok) [[unlikely]] {
      write_ = start;
      return status;
    }
    index += header.total_dwords();
  }
  return RingStatus::Ok;
}

uint32_t Ring::commit() {
  if (!ready()) [[unlikely]] return 0;
  if (write_ != committed_) {
    // Clean what was written since the last commit, in one or two pieces when it wrapped.
    if (write_ > committed_) {
      driver::dma_clean(memory_.subview(uint64_t{committed_} * 4, uint64_t{write_ - committed_} * 4));
    } else {
      driver::dma_clean(memory_.subview(uint64_t{committed_} * 4));
      if (write_ != 0) driver::dma_clean(memory_.first(uint64_t{write_} * 4));
    }
  }
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the dwords are in memory before the WPTR write that follows
  committed_ = write_;
  return committed_;
}

}  // namespace hardware::adreno_cs
