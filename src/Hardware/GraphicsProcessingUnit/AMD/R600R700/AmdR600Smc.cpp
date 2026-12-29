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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Smc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

// 8.4 vector tables: groups 0-11 share one value, then groups 12, 13 and 14-15 (each group as four bytes).
struct VectorPattern {
  uint8_t common[4];
  uint8_t group12[4];
  uint8_t group13[4];
  uint8_t last[4];
};
constexpr VectorPattern kRv770Vectors{{0x08, 0x10, 0x08, 0x10}, {0x08, 0x10, 0x0C, 0xD7}, {0x08, 0x2B, 0x08, 0x10}, {0x03, 0x51, 0x03, 0x51}};
constexpr VectorPattern kRv730Vectors{{0x08, 0x15, 0x08, 0x15}, {0x08, 0x15, 0x0C, 0xBB}, {0x08, 0x30, 0x08, 0x15}, {0x03, 0x56, 0x03, 0x56}};
constexpr VectorPattern kRv710Vectors{{0x08, 0x04, 0x08, 0x04}, {0x08, 0x04, 0x0C, 0xCB}, {0x08, 0x1F, 0x08, 0x04}, {0x03, 0x51, 0x03, 0x51}};

const VectorPattern* vectors_of(Family family) {
  switch (family) {
    case Family::RV770:
    case Family::RV740:   // the same table as RV770
      return &kRv770Vectors;
    case Family::RV730:
      return &kRv730Vectors;
    case Family::RV710:
      return &kRv710Vectors;
    default:
      return nullptr;
  }
}

constexpr uint32_t be_word(const uint8_t* b) {
  return uint32_t{b[0]} << 24 | uint32_t{b[1]} << 16 | uint32_t{b[2]} << 8 | uint32_t{b[3]};
}

}  // namespace

const char* smc_status_name(AmdR600SmcStatus status) {
  switch (status) {
    case AmdR600SmcStatus::Ok: return "ok";
    case AmdR600SmcStatus::NoSmc: return "no SMC on this chip";
    case AmdR600SmcStatus::BadAddress: return "SMC address outside the region";
    case AmdR600SmcStatus::BadImage: return "SMC image does not fit";
    case AmdR600SmcStatus::NotRunning: return "SMC not running";
    case AmdR600SmcStatus::Failed: return "SMC refused the message";
    case AmdR600SmcStatus::BadResponse: return "SMC gave an unknown answer";
    case AmdR600SmcStatus::Timeout: return "SMC did not answer";
  }
  return "unknown";
}

bool AmdR600Smc::vector_table(ArrayView<uint8_t> out) const {
  const VectorPattern* pattern = vectors_of(mmio_.chip().family());
  if (pattern == nullptr || out.size() != kSmcVectorBytes) [[unlikely]] return false;
  for (uint32_t group = 0; group < 16; ++group) {
    const uint8_t* bytes = group < 12 ? pattern->common : group == 12 ? pattern->group12 : group == 13 ? pattern->group13 : pattern->last;
    for (uint32_t i = 0; i < 4; ++i) out[group * 4 + i] = bytes[i];
  }
  return true;
}

AmdR600SmcStatus AmdR600Smc::check_range(uint32_t address, uint64_t bytes, uint32_t limit) const {
  if (!present()) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  // Every word touched must lie below the limit and inside SMC RAM; the words are whole, so a trailing partial word counts as 4.
  const uint64_t end = uint64_t{address} + ((bytes + 3) & ~uint64_t{3});
  if ((address & 3) != 0 || end > limit || end > kSmcRamBytes) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  return AmdR600SmcStatus::Ok;
}

void AmdR600Smc::set_address(uint32_t address) {
  mmio_.write(r7::kSmcSramAddr, address | r7::kSmcSramAddr_SmcSramAutoIncDis.mask());
}

uint32_t AmdR600Smc::read_word_locked(uint32_t address) {
  set_address(address);
  return mmio_.read(r7::kSmcSramData);
}

void AmdR600Smc::write_word_locked(uint32_t address, uint32_t value) {
  set_address(address);
  mmio_.write(r7::kSmcSramData, value);
}

AmdR600SmcStatus AmdR600Smc::write_ram(uint32_t address, ConstByteView bytes, uint32_t limit) {
  const AmdR600SmcStatus status = check_range(address, bytes.size(), limit);
  if (status != AmdR600SmcStatus::Ok) [[unlikely]] return status;
  kernel::ScopedMutex guard(lock_);
  const uint64_t whole = bytes.size() & ~uint64_t{3};
  uint32_t at = address;
  for (uint64_t i = 0; i < whole; i += 4, at += 4) {
    const uint8_t b[4] = {bytes[i], bytes[i + 1], bytes[i + 2], bytes[i + 3]};
    write_word_locked(at, be_word(b));
  }
  const uint64_t rest = bytes.size() - whole;
  if (rest != 0) {
    // The first bytes of SMC memory are the high-order bytes of the word: replace those, keep the low-order ones.
    uint32_t word = read_word_locked(at);
    for (uint64_t i = 0; i < rest; ++i) {
      const uint32_t shift = 24 - static_cast<uint32_t>(i) * 8;
      word = (word & ~(0xFFu << shift)) | uint32_t{bytes[whole + i]} << shift;
    }
    write_word_locked(at, word);
  }
  return AmdR600SmcStatus::Ok;
}

AmdR600SmcStatus AmdR600Smc::read_ram(uint32_t address, ArrayView<uint8_t> out, uint32_t limit) {
  const AmdR600SmcStatus status = check_range(address, out.size(), limit);
  if (status != AmdR600SmcStatus::Ok) [[unlikely]] return status;
  kernel::ScopedMutex guard(lock_);
  uint32_t at = address;
  for (uint64_t i = 0; i < out.size(); i += 4, at += 4) {
    const uint32_t word = read_word_locked(at);
    for (uint64_t k = 0; k < 4 && i + k < out.size(); ++k) out[i + k] = static_cast<uint8_t>(word >> (24 - 8 * k));
  }
  return AmdR600SmcStatus::Ok;
}

AmdR600SmcStatus AmdR600Smc::clear_ram(uint32_t limit) {
  const uint32_t whole = limit & ~3u;
  const AmdR600SmcStatus status = check_range(0, whole, limit);
  if (status != AmdR600SmcStatus::Ok) [[unlikely]] return status;
  if (limit > kSmcRamBytes) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  kernel::ScopedMutex guard(lock_);
  for (uint32_t at = 0; at < whole; at += 4) write_word_locked(at, 0);
  return AmdR600SmcStatus::Ok;
}

void AmdR600Smc::stop() {
  if (!present()) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  // Clock off first, then hold in reset (load step 1).
  mmio_.clear_bits(r7::kSmcIo, r7::kSmcIo_SmcClkEn.mask());
  mmio_.clear_bits(r7::kSmcIo, r7::kSmcIo_SmcRstN.mask());
}

void AmdR600Smc::start() {
  if (!present()) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  // Release reset, then start the clock (load step 5).
  mmio_.set_bits(r7::kSmcIo, r7::kSmcIo_SmcRstN.mask());
  mmio_.set_bits(r7::kSmcIo, r7::kSmcIo_SmcClkEn.mask());
}

bool AmdR600Smc::running() {
  if (!present()) return false;
  const uint32_t io = mmio_.read(r7::kSmcIo);
  const uint32_t both = r7::kSmcIo_SmcRstN.mask() | r7::kSmcIo_SmcClkEn.mask();
  return (io & both) == both;
}

AmdR600SmcStatus AmdR600Smc::load(ConstByteView image) {
  if (!present()) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  if (image.size() == 0 || image.size() > kSmcRamBytes - kSmcVectorBytes - kSmcUcodeStart) [[unlikely]] return AmdR600SmcStatus::BadImage;
  const uint32_t limit = load_limit(static_cast<uint32_t>(image.size()));
  stop();
  AmdR600SmcStatus status = clear_ram(limit);
  if (status != AmdR600SmcStatus::Ok) [[unlikely]] return status;
  // The image is written whole; a trailing partial word replaces the high-order bytes (the limit rounds the word in).
  status = write_ram(kSmcUcodeStart, image, (limit + 3) & ~3u);
  if (status != AmdR600SmcStatus::Ok) [[unlikely]] return status;
  uint8_t table[kSmcVectorBytes];
  if (!vector_table(ArrayView<uint8_t>(table, kSmcVectorBytes))) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  // Groups after the first 0x18 bytes: SMC_ISR_FFD8_FFDB and the nine registers after it, each group one big-endian word.
  for (uint32_t i = kSmcVectorSkip, reg = r7::kSmcIsrFfd8Ffdb; i < kSmcVectorBytes; i += 4, reg += 4) {
    mmio_.write(reg, be_word(&table[i]));
  }
  return AmdR600SmcStatus::Ok;
}

AmdR600SmcStatus AmdR600Smc::send(AmdR600SmcMessage message, uint64_t timeout_us) {
  if (!present()) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  kernel::ScopedMutex guard(lock_);
  if (!running()) [[unlikely]] return AmdR600SmcStatus::NotRunning;
  (void)mmio_.update(r7::kSmcMsg, r7::kSmcMsg_HostSmcMsgMask.mask(), static_cast<uint32_t>(message));
  driver::ITimeSource& time = mmio_.time();
  uint32_t response = 0;
  const bool answered = driver::IRegisterSpace::poll(time, timeout_us, 1, [&] {
    response = r7::kSmcMsg_HostSmcRespMask.take(mmio_.read(r7::kSmcMsg));
    return response != 0;
  });
  if (!answered) [[unlikely]] return AmdR600SmcStatus::Timeout;
  if (response == 0xFF) [[unlikely]] return AmdR600SmcStatus::Failed;
  if (response != 0x01) [[unlikely]] return AmdR600SmcStatus::BadResponse;
  return AmdR600SmcStatus::Ok;
}

AmdR600SmcStatus AmdR600Smc::wait_inactive(uint64_t timeout_us) {
  if (!present()) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  const bool stopped = driver::IRegisterSpace::poll(mmio_.time(), timeout_us, 1, [&] {
    return r7::kSmcIo_SmcStopMode.take(mmio_.read(r7::kSmcIo)) != 0;
  });
  return stopped ? AmdR600SmcStatus::Ok : AmdR600SmcStatus::Timeout;
}

}  // namespace hardware::amd_r600
