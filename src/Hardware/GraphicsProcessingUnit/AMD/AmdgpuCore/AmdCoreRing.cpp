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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"

namespace hardware::amd_core {

namespace {

// The SDMA NOP's count field is the same in every version of the packet tables.
constexpr packet::SdmaField kSdmaNopCount = packet::sdma_6::kLayout.nop_count;
static_assert(kSdmaNopCount.dword == packet::sdma_2_4::kLayout.nop_count.dword && kSdmaNopCount.shift == packet::sdma_2_4::kLayout.nop_count.shift &&
                  kSdmaNopCount.shift == packet::sdma_7_1::kLayout.nop_count.shift && kSdmaNopCount.bits == packet::sdma_4::kLayout.nop_count.bits,
              "SDMA NOP count differs between versions");
constexpr uint32_t kSdmaNopOpcode = packet::sdma_6::kLayout.op_nop;

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace

// --- write-back ---------------------------------------------------------------------------------------------------------------------

AmdCoreWriteback::AmdCoreWriteback(ArrayView<uint32_t> memory, uint64_t gpu_address)
    : memory_(memory), gpu_(gpu_address), valid_(memory.size() >= kWords && (gpu_address & 3) == 0) {}

Optional<uint32_t> AmdCoreWriteback::allocate() {
  if (!valid_) [[unlikely]] return {};
  for (uint32_t i = 0; i < kSlots / 64; ++i) {
    uint64_t word = __atomic_load_n(&bitmap_[i], __ATOMIC_RELAXED);
    while (word != ~uint64_t{0}) {
      const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(~word));
      if (__atomic_compare_exchange_n(&bitmap_[i], &word, word | (uint64_t{1} << bit), true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return (i * 64 + bit) * kSlotWords;
      }
      // `word` was reloaded by the failed exchange: try again with the new value.
    }
  }
  return {};
}

void AmdCoreWriteback::free(uint32_t offset) {
  const uint32_t slot = offset / kSlotWords;
  if ((offset % kSlotWords) != 0 || slot >= kSlots) [[unlikely]] return;
  __atomic_fetch_and(&bitmap_[slot / 64], ~(uint64_t{1} << (slot % 64)), __ATOMIC_ACQ_REL);
}

uint32_t AmdCoreWriteback::used() const {
  uint32_t n = 0;
  for (const uint64_t& word : bitmap_) n += static_cast<uint32_t>(__builtin_popcountll(__atomic_load_n(&word, __ATOMIC_RELAXED)));
  return n;
}

uint32_t AmdCoreWriteback::read(uint32_t offset) const {
  uint32_t* word = memory_.try_at(offset);
  return word ? __atomic_load_n(word, __ATOMIC_ACQUIRE) : 0;
}

uint64_t AmdCoreWriteback::read64(uint32_t offset) const {
  if (offset == 0xFFFFFFFFu) [[unlikely]] return 0;
  return uint64_t{read(offset)} | uint64_t{read(offset + 1)} << 32;
}

void AmdCoreWriteback::write(uint32_t offset, uint32_t value) {
  uint32_t* word = memory_.try_at(offset);
  if (word) __atomic_store_n(word, value, __ATOMIC_RELEASE);
}

void AmdCoreWriteback::write64(uint32_t offset, uint64_t value) {
  if (offset == 0xFFFFFFFFu) [[unlikely]] return;
  write(offset, static_cast<uint32_t>(value));
  write(offset + 1, static_cast<uint32_t>(value >> 32));
}

// --- ring defaults ------------------------------------------------------------------------------------------------------------------

RingDefaults ring_defaults(RingType type) {
  switch (type) {
    case RingType::kGfx: return {256, 2, 192, RingPadding::kPm4, false};
    case RingType::kCompute: return {256, 2, 125, RingPadding::kPm4, false};
    case RingType::kKiq: return {256, 256, 0, RingPadding::kPm4, false};     // a compute queue that takes no IBs
    case RingType::kSdma: return {16, 2, 49, RingPadding::kSdma, true};
    case RingType::kSdmaPage: return {16, 256, 49, RingPadding::kSdma, true};
    case RingType::kMes: return {2, 8, 0, RingPadding::kZero, false};
    case RingType::kVideo: return {0, 2, 49, RingPadding::kZero, false};
    case RingType::kJpeg: break;
  }
  return {0, 2, 16, RingPadding::kZero, false};
}

Optional<uint32_t> ring_size_words(uint32_t max_dw_per_submission, uint32_t hw_submissions) {
  const uint64_t bytes = uint64_t{max_dw_per_submission} * 4 * hw_submissions;
  if (bytes == 0 || bytes > (uint64_t{1} << 31)) [[unlikely]] return {};
  const uint64_t rounded = bytes <= 4 ? 4 : uint64_t{1} << (64 - __builtin_clzll(bytes - 1));
  return static_cast<uint32_t>(rounded / 4);
}

Optional<uint32_t> job_timeout_ms(const JobTimeouts& timeouts, RingType type) {
  int32_t value = timeouts.gfx_ms;
  switch (type) {
    case RingType::kGfx: break;
    case RingType::kCompute:
    case RingType::kKiq:
    case RingType::kMes: value = timeouts.compute_ms; break;
    case RingType::kSdma:
    case RingType::kSdmaPage: value = timeouts.sdma_ms; break;
    case RingType::kVideo:
    case RingType::kJpeg: value = timeouts.video_ms; break;
  }
  if (value < 0) return {};
  return value == 0 ? kDefaultJobTimeoutMs : static_cast<uint32_t>(value);
}

// --- ring ---------------------------------------------------------------------------------------------------------------------------

AmdCoreRing::AmdCoreRing(const RingConfig& config, ArrayView<uint32_t> words, uint64_t gpu_address, AmdCoreWriteback& writeback, AmdCoreMmio& mmio,
                         driver::IRegisterSpace* doorbells)
    : config_(config), words_(words), gpu_(gpu_address), writeback_(writeback), mmio_(mmio), doorbells_(doorbells),
      defaults_(ring_defaults(config.type)) {
  const uint64_t size = words.size();
  align_ = config.align_words != 0 ? config.align_words : defaults_.align_words;
  if (align_ == 0) align_ = 1;   // a type without a documented granule is not padded
  const bool align_ok = power_of_two(align_) && (defaults_.align_words != 0 || config.align_words <= 1);
  // A 64-bit doorbell is one naturally aligned 8-byte write: its 32-bit slot index must be even (4.4 numbers 64-bit doorbells in pairs).
  const bool doorbell_ok = doorbells != nullptr && (!config.doorbell_64 || (config.doorbell_slot & 1) == 0);
  const bool publish_ok = config.use_doorbell ? doorbell_ok : config.wptr_reg != 0xFFFFFFFFu;
  valid_ = power_of_two(size) && size <= (uint64_t{1} << 29) && align_ok && align_ <= size && (gpu_address & 0xFFF) == 0 && publish_ok;
  mask_ = valid_ ? static_cast<uint32_t>(size - 1) : 0;
}

AmdCoreRing::~AmdCoreRing() { release_slots(); }

void AmdCoreRing::release_slots() {
  uint32_t* const slots[] = {&rptr_, &wptr_slot_, &fence_, &trail_, &cond_exec_};
  for (uint32_t* slot : slots) {
    if (*slot != kNoSlot) writeback_.free(*slot);
    *slot = kNoSlot;
  }
}

RingError AmdCoreRing::init() {
  if (!valid_ || !writeback_.valid()) [[unlikely]] return RingError::kBadConfig;
  release_slots();
  uint32_t* const slots[] = {&rptr_, &wptr_slot_, &fence_, &trail_, &cond_exec_};
  for (uint32_t* slot : slots) {
    const Optional<uint32_t> got = writeback_.allocate();
    if (!got) [[unlikely]] {
      release_slots();
      return RingError::kNoWriteback;
    }
    *slot = got.value();
  }
  wptr_ = 0;
  reserved_ = 0;
  writeback_.write64(rptr_, 0);
  writeback_.write64(wptr_slot_, 0);
  writeback_.write64(fence_, 0);
  writeback_.write64(trail_, 0);
  writeback_.write(cond_exec_, 1);
  ready_ = true;
  return RingError::kNone;
}

uint32_t AmdCoreRing::read_position() const {
  const uint32_t value = writeback_.read(rptr_);
  return (defaults_.pointers_in_bytes ? value >> 2 : value) & mask_;
}

uint32_t AmdCoreRing::free_words() const {
  const uint32_t used = (position() - read_position()) & mask_;
  return mask_ - used;
}

RingError AmdCoreRing::begin(uint32_t words, uint32_t* start) {
  if (!valid_ || rptr_ == kNoSlot) [[unlikely]] return RingError::kNotReady;
  // The words plus the padding commit() adds if all of them are written (writing fewer only needs less).
  const uint32_t end = (position() + words) & mask_;
  const uint64_t need = uint64_t{words} + ((align_ - (end & (align_ - 1))) & (align_ - 1));
  if (words == 0 || words > mask_ || need > free_words()) [[unlikely]] return RingError::kNoRoom;
  reserved_ = words;
  *start = position();
  return RingError::kNone;
}

void AmdCoreRing::pad(uint32_t at, uint32_t words) {
  if (words == 0) return;
  switch (defaults_.padding) {
    case RingPadding::kPm4:
      for (uint32_t i = 0; i < words; ++i) words_[(at + i) & mask_] = pm4::kPaddingNop;
      break;
    case RingPadding::kSdma:
      words_[at & mask_] = kSdmaNopOpcode | kSdmaNopCount.place(words - 1);
      for (uint32_t i = 1; i < words; ++i) words_[(at + i) & mask_] = 0;
      break;
    case RingPadding::kZero:
      for (uint32_t i = 0; i < words; ++i) words_[(at + i) & mask_] = 0;
      break;
  }
}

void AmdCoreRing::commit(uint32_t written) {
  if (written > reserved_) [[unlikely]] written = reserved_;   // never publish past the reservation
  reserved_ = 0;
  const uint32_t end = (position() + written) & mask_;
  const uint32_t padding = (align_ - (end & (align_ - 1))) & (align_ - 1);
  pad(end, padding);
  wptr_ += uint64_t{written} + padding;
  publish();
}

void AmdCoreRing::publish() {
  const uint64_t value = defaults_.pointers_in_bytes ? wptr_ << 2 : wptr_;
  ring_write_barrier();
  if (config_.wptr_64) {
    writeback_.write64(wptr_slot_, value);
  } else {
    writeback_.write(wptr_slot_, static_cast<uint32_t>(value));
  }
  ring_write_barrier();
  if (config_.use_doorbell) {
    const uint64_t at = uint64_t{config_.doorbell_slot} * 4;
    if (config_.doorbell_64) {
      doorbells_->write64(at, value);
    } else {
      doorbells_->write32(at, static_cast<uint32_t>(value));
    }
    return;
  }
  mmio_.write(config_.wptr_reg, static_cast<uint32_t>(value));
  if (config_.wptr_hi_reg != 0xFFFFFFFFu) mmio_.write(config_.wptr_hi_reg, static_cast<uint32_t>(value >> 32));
}

// --- fences -------------------------------------------------------------------------------------------------------------------------

AmdCoreFences::AmdCoreFences(AmdCoreWriteback& writeback, uint32_t fence_slot, uint32_t hw_submissions, driver::ITimeSource& time)
    : writeback_(writeback), slot_(fence_slot), time_(time) {
  if (power_of_two(hw_submissions) && hw_submissions <= (1u << 15)) slots_ = 2 * hw_submissions;
}

Optional<uint64_t> AmdCoreFences::next() {
  if (slots_ == 0) [[unlikely]] return {};
  const uint64_t candidate = timeline_.last_created() + 1;
  if (candidate > slots_ && candidate - slots_ > timeline_.last_signalled()) {
    process();
    if (candidate - slots_ > timeline_.last_signalled()) return {};   // the slot's job is still running
  }
  return timeline_.create();
}

uint64_t AmdCoreFences::process() {
  const uint64_t last = timeline_.last_signalled();
  const uint64_t created = timeline_.last_created();
  const uint32_t hw = writeback_.read(slot_);
  const int32_t ahead = static_cast<int32_t>(hw - static_cast<uint32_t>(last));
  if (ahead > 0 && last + static_cast<uint64_t>(ahead) <= created) timeline_.signal(last + static_cast<uint64_t>(ahead));
  return timeline_.last_signalled();
}

void AmdCoreFences::force_completion() {
  const uint64_t created = timeline_.last_created();
  for (uint64_t s = timeline_.last_signalled() + 1; s <= created; ++s) timeline_.signal(s, true);
}

driver::FenceStatus AmdCoreFences::wait(uint64_t sequence, uint64_t timeout_us, uint64_t poll_us) {
  const uint64_t start = time_.now_us();
  for (;;) {
    process();
    if (timeline_.finished(sequence)) return timeline_.wait(sequence, 0);
    if (time_.now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    time_.delay_us(poll_us == 0 ? 1 : poll_us);
  }
}

}  // namespace hardware::amd_core
