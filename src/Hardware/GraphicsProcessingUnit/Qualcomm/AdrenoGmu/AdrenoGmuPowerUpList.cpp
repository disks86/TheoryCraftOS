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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPowerUpList.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCpDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

// The one place the shared list is seen as 32-bit words. Safe: `bytes` is a 4-byte subview at a multiple of 4 from the start of the buffer,
// whose host view allocate() checked to be 4-byte aligned; the buffer lives until release(), after which nothing reads it.
uint32_t* shared_word(ByteView bytes) { return reinterpret_cast<uint32_t*>(bytes.data()); }

uint32_t aperture_register(Generation generation) {
  return generation == Generation::A8xx ? reg::gpu::kCpApertureCntlHostA8xx : reg::gpu::kCpApertureCntlHostA7xx;
}

uint32_t list_size(const tables::RegisterList* list) { return list ? static_cast<uint32_t>(list->registers.size()) : 0; }

}  // namespace

uint32_t rbbm_perfctr_cntl(const ChipInfo& chip) { return generation(chip) == Generation::A8xx ? kRbbmPerfctrCntlA8xx : kRbbmPerfctrCntlA7xx; }

AdrenoGmuPowerUpList::Status AdrenoGmuPowerUpList::allocate(IAdrenoGmuGpuMemory& memory) {
  if (allocated()) return Status::Ok;
  GpuBuffer buffer;
  if (!memory.allocate_writable(kBufferBytes, true, &buffer)) [[unlikely]] return Status::NoMemory;
  if (buffer.host.size() < kBufferBytes || (driver::dma_bus_address(buffer.host.data()) & 3) != 0 || buffer.gpu_address == 0) [[unlikely]] {
    memory.release(buffer);
    return Status::NoMemory;
  }
  buffer_ = buffer;
  buffer_.host = buffer.host.first(kBufferBytes);
  buffer_.host.fill(0);
  driver::dma_clean(buffer_.host);
  filled_ = false;
  static_pairs_ = static_dynamic_ = perfcounters_ = 0;
  return Status::Ok;
}

void AdrenoGmuPowerUpList::release(IAdrenoGmuGpuMemory& memory) {
  if (!allocated()) return;
  memory.release(buffer_);
  buffer_ = GpuBuffer{};
  chip_ = nullptr;
  filled_ = false;
  static_pairs_ = static_dynamic_ = perfcounters_ = 0;
}

uint32_t AdrenoGmuPowerUpList::load(uint32_t index) const {
  const ConstByteView bytes = buffer_.host.subview(uint64_t{index} * 4, 4);
  driver::dma_invalidate(bytes);
  return __atomic_load_n(shared_word(buffer_.host.subview(uint64_t{index} * 4, 4)), __ATOMIC_ACQUIRE);
}

void AdrenoGmuPowerUpList::store(uint32_t index, uint32_t value) {
  const ByteView bytes = buffer_.host.subview(uint64_t{index} * 4, 4);
  __atomic_store_n(shared_word(bytes), value, __ATOMIC_RELEASE);
  driver::dma_clean(bytes);
}

uint32_t AdrenoGmuPowerUpList::word(uint32_t index) const {
  if (!allocated() || index >= kBufferBytes / 4) [[unlikely]] return 0;
  return load(index);
}

AdrenoGmuPowerUpList::Status AdrenoGmuPowerUpList::fill(AdrenoGmuRegisterMap& map, const ChipInfo& chip, uint32_t slice_mask) {
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (filled_) return Status::Ok;
  const Generation gen = generation(chip);
  if (gen == Generation::A6xx) [[unlikely]] return Status::Unsupported;
  if (gen == Generation::A8xx && (slice_mask & 0xff) == 0) [[unlikely]] return Status::BadInput;

  // Count first: nothing is written for a list that does not fit.
  const uint32_t ifpc = list_size(chip.ifpc), preemption = list_size(chip.power_up);
  const uint32_t pipes = gen == Generation::A8xx ? tables::kPipeCount : 2;   // A7xx: BR and BV
  uint32_t dynamic = 0;
  if (chip.dynamic) {
    for (uint32_t pipe = 0; pipe < pipes; ++pipe)
      for (const tables::DynamicRegister& entry : chip.dynamic->entries) dynamic += (entry.pipes >> pipe) & 1u;
  }
  if (ifpc > 0xff || preemption > 0xff || dynamic > 0xffff) [[unlikely]] return Status::TooLarge;
  const uint32_t dwords = (ifpc + preemption) * 2 + dynamic * 3;
  if (dwords > kCapacityDwords) [[unlikely]] return Status::TooLarge;

  buffer_.host.fill(0);
  uint32_t at = kHeaderDwords;
  const tables::RegisterList* const lists[] = {chip.ifpc, chip.power_up};   // IFPC-only first, then IFPC and preemption
  for (const tables::RegisterList* list : lists) {
    if (!list) continue;
    for (const uint32_t reg : list->registers) {
      store(at++, reg);
      store(at++, map.gpu_read(reg));
    }
  }
  if (dynamic != 0) {
    const uint32_t aperture = aperture_register(gen);
    const int32_t slice = gen == Generation::A8xx ? static_cast<int32_t>(__builtin_ctz(slice_mask & 0xff)) : -1;
    for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
      const CpPipe cp_pipe = static_cast<CpPipe>(pipe + 1);
      bool selected = false;
      for (const tables::DynamicRegister& entry : chip.dynamic->entries) {
        if (((entry.pipes >> pipe) & 1u) == 0) continue;
        if (!selected) {
          map.gpu_write(aperture, aperture_value(gen, cp_pipe, slice));
          selected = true;
        }
        store(at++, aperture_value(gen, cp_pipe));
        store(at++, entry.offset);
        store(at++, map.gpu_read(entry.offset));
      }
    }
    map.gpu_write(aperture, 0);
  }
  store(kLengths, ifpc | (preemption << 8) | (dynamic << 16));
  driver::dma_clean(buffer_.host);
  chip_ = &chip;
  static_pairs_ = ifpc + preemption;
  static_dynamic_ = dynamic;
  perfcounters_ = 0;
  filled_ = true;
  return Status::Ok;
}

bool AdrenoGmuPowerUpList::lock(driver::ITimeSource& time) {
  store(kCpuReq, 1);
  __atomic_thread_fence(__ATOMIC_RELEASE);   // the request is posted before the turn is given away
  store(kTurn, 0);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  const uint64_t start = time.now_us();
  for (;;) {
    if (load(kGpuReq) == 0 || load(kTurn) != 0) return true;
    if (time.now_us() - start >= kLockTimeoutUs) [[unlikely]] break;
    time.delay_us(kLockPollUs);
  }
  // One last look after the deadline, as the CP may have let go during the final wait.
  if (load(kGpuReq) == 0 || load(kTurn) != 0) return true;
  unlock();
  return false;
}

void AdrenoGmuPowerUpList::unlock() {
  __atomic_thread_fence(__ATOMIC_RELEASE);   // every edit of the list is visible before the lock is released
  store(kCpuReq, 0);
}

AdrenoGmuPowerUpList::Status AdrenoGmuPowerUpList::check_lengths() const {
  const uint32_t lengths = load(kLengths);
  const uint32_t expected_dynamic = static_dynamic_ + (perfcounters_ ? perfcounters_ + 1 : 0);
  if ((lengths & 0xff) + ((lengths >> 8) & 0xff) != static_pairs_) [[unlikely]] return Status::Corrupt;
  if ((lengths >> 16) != expected_dynamic) [[unlikely]] return Status::Corrupt;
  return Status::Ok;
}

void AdrenoGmuPowerUpList::set_dynamic_count(uint32_t count) { store(kLengths, (load(kLengths) & 0xffff) | (count << 16)); }

AdrenoGmuPowerUpList::Status AdrenoGmuPowerUpList::set_perfcounter(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, uint32_t aperture,
                                                                   uint32_t select, uint32_t countable, bool write_register) {
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (!filled_ || !chip_) [[unlikely]] return Status::NotFilled;
  const uint32_t cntl = rbbm_perfctr_cntl(*chip_);
  if (!lock(time)) [[unlikely]] return Status::Busy;
  Status status = check_lengths();
  if (status != Status::Ok) [[unlikely]] {
    unlock();
    return status;
  }
  const uint32_t first = dynamic_start() + static_dynamic_ * 3;
  bool found = false;
  for (uint32_t i = 0; i < perfcounters_; ++i) {
    const uint32_t at = first + i * 3;
    if (load(at) == aperture && load(at + 1) == select) {
      store(at + 2, countable);
      found = true;
      break;
    }
  }
  if (!found) {
    // The new triple takes the place of RBBM_PERFCTR_CNTL, which moves one triple further (or is added after the first counter).
    const uint32_t at = first + perfcounters_ * 3;
    if (at + 6 > kHeaderDwords + kCapacityDwords) [[unlikely]] {
      unlock();
      return Status::Full;
    }
    store(at + 3, 0);
    store(at + 4, cntl);
    store(at + 5, 1);
    store(at, aperture);
    store(at + 1, select);
    store(at + 2, countable);
    const bool first_counter = perfcounters_ == 0;
    ++perfcounters_;
    set_dynamic_count(static_dynamic_ + perfcounters_ + 1);
    if (first_counter) map.gpu_write(cntl, 1);
  }
  if (write_register) map.gpu_write(select, countable);
  unlock();
  return Status::Ok;
}

AdrenoGmuPowerUpList::Status AdrenoGmuPowerUpList::remove_perfcounter(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, uint32_t aperture,
                                                                      uint32_t select) {
  if (!allocated()) [[unlikely]] return Status::NotAllocated;
  if (!filled_ || !chip_) [[unlikely]] return Status::NotFilled;
  if (!lock(time)) [[unlikely]] return Status::Busy;
  Status status = check_lengths();
  if (status != Status::Ok) [[unlikely]] {
    unlock();
    return status;
  }
  const uint32_t first = dynamic_start() + static_dynamic_ * 3;
  uint32_t index = perfcounters_;
  for (uint32_t i = 0; i < perfcounters_; ++i) {
    if (load(first + i * 3) == aperture && load(first + i * 3 + 1) == select) {
      index = i;
      break;
    }
  }
  if (index == perfcounters_) {
    unlock();
    return Status::NotFound;
  }
  // Shift the later triples (and RBBM_PERFCTR_CNTL behind them) down by one, then clear the freed last triple.
  const uint32_t end = first + (perfcounters_ + 1) * 3;
  for (uint32_t at = first + index * 3; at + 3 < end; ++at) store(at, load(at + 3));
  for (uint32_t at = end - 3; at < end; ++at) store(at, 0);
  --perfcounters_;
  if (perfcounters_ == 0) {
    for (uint32_t at = first; at < first + 3; ++at) store(at, 0);   // RBBM_PERFCTR_CNTL alone is dropped too
    set_dynamic_count(static_dynamic_);
    map.gpu_write(rbbm_perfctr_cntl(*chip_), 0);
  } else {
    set_dynamic_count(static_dynamic_ + perfcounters_ + 1);
  }
  unlock();
  return Status::Ok;
}

bool AdrenoGmuPowerUpList::restore_perfctr_cntl(AdrenoGmuRegisterMap& map) const {
  if (!filled_ || !chip_ || perfcounters_ == 0) return false;
  map.gpu_write(rbbm_perfctr_cntl(*chip_), 1);
  return true;
}

}  // namespace hardware::adreno_gmu
