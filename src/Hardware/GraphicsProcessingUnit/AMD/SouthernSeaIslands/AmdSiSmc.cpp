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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

constexpr uint32_t kRstReg = 1u << 0;        // SMC_SYSCON_RESET_CNTL.RST_REG
constexpr uint32_t kCkDisable = 1u << 0;     // SMC_SYSCON_CLOCK_CNTL_0.CK_DISABLE
constexpr uint32_t kCken = 1u << 24;         // SMC_SYSCON_CLOCK_CNTL_0.CKEN
constexpr uint32_t kBootSeqDone = 1u << 7;   // RCU_UC_EVENTS.BOOT_SEQ_DONE
constexpr uint32_t kApuThermal = 0xC0300E0C; // 15.5: the APUs' temperature register (SMC space)

}  // namespace

const char* smc_status_name(SmcStatus status) {
  switch (status) {
    case SmcStatus::Ok: return "ok";
    case SmcStatus::NoMore: return "no more";
    case SmcStatus::NotNow: return "not now";
    case SmcStatus::UnknownVoltageTable: return "unknown voltage table";
    case SmcStatus::UnknownCommand: return "unknown command";
    case SmcStatus::Failed: return "failed";
    case SmcStatus::UnknownResult: return "unknown result";
    case SmcStatus::Timeout: return "no response";
    case SmcStatus::NotRunning: return "not running";
    case SmcStatus::NotPresent: return "no SMC firmware";
    case SmcStatus::BadImage: return "bad SMC image";
    case SmcStatus::BadAddress: return "bad SMC address";
    case SmcStatus::BootTimeout: return "boot sequence not done";
    case SmcStatus::StartTimeout: return "SMC did not start";
  }
  return "unknown";
}

SmcStatus smc_result(Generation generation, uint32_t response) {
  if (generation == Generation::Gfx6) {
    switch (response & 0xFF) {
      case 0x01: return SmcStatus::Ok;
      case 0xFF: return SmcStatus::Failed;
      default: return SmcStatus::UnknownResult;
    }
  }
  switch (response & 0xFFFF) {
    case 0x01: return SmcStatus::Ok;
    case 0x02: return SmcStatus::NoMore;
    case 0x03: return SmcStatus::NotNow;
    case 0xFD: return SmcStatus::UnknownVoltageTable;
    case 0xFE: return SmcStatus::UnknownCommand;
    case 0xFF: return SmcStatus::Failed;
    default: return SmcStatus::UnknownResult;
  }
}

int32_t decode_thermal_status(uint32_t value) {
  const uint32_t temperature = (value & g6::kCgMultThermalStatus_CtfTempMask) >> g6::kCgMultThermalStatus_CtfTempShift;
  // 15.5 as the document gives it: bit 9 of the (9-bit) field clamps to 255; the low 9 bits are degrees otherwise.
  return (temperature & 0x200) != 0 ? 255 : static_cast<int32_t>(temperature & 0x1FF);
}

int32_t decode_apu_temperature(uint32_t value) {
  return value == 0 ? 0 : static_cast<int32_t>(value / 8) - 49;
}

AmdSiSmc::AmdSiSmc(AmdSiRegisterAccess& access, Chip chip)
    : access_(access), generation_(chip_info(chip).generation), apu_(chip_info(chip).apu), ram_limit_(apu_ ? kSmcRamEndApu : 0) {}

uint32_t AmdSiSmc::message_register() const { return generation_ == Generation::Gfx6 ? g6::kSmcMessage0 : g7::kSmcMessage0; }
uint32_t AmdSiSmc::response_register() const { return generation_ == Generation::Gfx6 ? g6::kSmcResp0 : g7::kSmcResp0; }

SmcStatus AmdSiSmc::stop() {
  if (apu_) [[unlikely]] return SmcStatus::NotPresent;
  if (generation_ == Generation::Gfx6) {
    // Four reads of CB_CGTT_SCLK_CTRL as a short delay; the values are discarded.
    for (uint32_t i = 0; i < 4; ++i) (void)access_.read(g6::kCbCgttSclkCtrl);
    (void)access_.smc_update(g6::kSmcSysconResetCntl, kRstReg, kRstReg);
    (void)access_.smc_update(g6::kSmcSysconClockCntl0, kCkDisable, kCkDisable);
    return SmcStatus::Ok;
  }
  if (!access_.wait_smc(g7::kRcuUcEvents, kBootSeqDone, kBootSeqDone)) [[unlikely]] return SmcStatus::BootTimeout;
  access_.smc_write(g7::kSmcSysconMiscCntl, 1);
  (void)access_.smc_update(g7::kSmcSysconClockCntl0, kCkDisable, kCkDisable);
  (void)access_.smc_update(g7::kSmcSysconResetCntl, kRstReg, kRstReg);
  return SmcStatus::Ok;
}

SmcStatus AmdSiSmc::load(const AmdSiFirmwareImage& image) {
  if (apu_) [[unlikely]] return SmcStatus::NotPresent;   // the APUs' SMU RAM limit stays as it is
  ram_limit_ = 0;
  if (!image.present() || image.kind() != FirmwareKind::Smc) [[unlikely]] return SmcStatus::NotPresent;
  const ConstByteView payload = image.payload();
  const uint32_t start = image.smc_start();
  if ((payload.size() & 3) != 0 || (start & 3) != 0 || payload.size() > 0xFFFFFFFFull - start) [[unlikely]] return SmcStatus::BadImage;
  const SmcStatus stopped = stop();
  if (stopped != SmcStatus::Ok) [[unlikely]] return stopped;
  if (!access_.smc_upload_big_endian(start, payload)) [[unlikely]] return SmcStatus::BadImage;
  ram_limit_ = static_cast<uint32_t>(start + payload.size());
  return SmcStatus::Ok;
}

SmcStatus AmdSiSmc::start() {
  if (apu_) [[unlikely]] return SmcStatus::NotPresent;
  access_.smc_write(0, generation_ == Generation::Gfx6 ? kSmcJumpGfx6 : kSmcJumpGfx7);
  (void)access_.smc_update(g6::kSmcSysconClockCntl0, kCkDisable, 0);
  (void)access_.smc_update(g6::kSmcSysconResetCntl, kRstReg, 0);
  if (generation_ == Generation::Gfx6) return SmcStatus::Ok;
  uint32_t pc = access_.smc_read(g7::kSmcPcC);
  for (uint32_t poll = 0; pc < kSmcFirmwareEntryGfx7 && poll < kRegisterTimeoutPolls; ++poll) {
    access_.time().delay_us(1);
    pc = access_.smc_read(g7::kSmcPcC);
  }
  if (pc < kSmcFirmwareEntryGfx7) [[unlikely]] return SmcStatus::StartTimeout;
  return SmcStatus::Ok;
}

bool AmdSiSmc::running() {
  if (apu_) return true;
  const bool clock_on = (access_.smc_read(g6::kSmcSysconClockCntl0) & kCkDisable) == 0;
  if (generation_ == Generation::Gfx6) return clock_on && (access_.smc_read(g6::kSmcSysconResetCntl) & kRstReg) == 0;
  return clock_on && access_.smc_read(g7::kSmcPcC) >= kSmcFirmwareEntryGfx7;
}

bool AmdSiSmc::wait_idle() {
  if (generation_ != Generation::Gfx6) return true;   // 8.4 gives the idle wait for GFX6 only
  return access_.wait_smc(g6::kSmcSysconClockCntl0, kCken, 0);
}

SmcStatus AmdSiSmc::read_ram_word(uint32_t address, uint32_t* value) {
  if ((address & 3) != 0 || address >= ram_limit_ || ram_limit_ - address < 4) [[unlikely]] return SmcStatus::BadAddress;
  *value = access_.smc_read(address);
  return SmcStatus::Ok;
}

SmcStatus AmdSiSmc::write_ram_word(uint32_t address, uint32_t value) {
  if ((address & 3) != 0 || address >= ram_limit_ || ram_limit_ - address < 4) [[unlikely]] return SmcStatus::BadAddress;
  access_.smc_write(address, value);
  return SmcStatus::Ok;
}

SmcStatus AmdSiSmc::write_ram(uint32_t address, ConstByteView bytes) {
  if ((address & 3) != 0 || address > ram_limit_ || bytes.size() > uint64_t{ram_limit_} - address) [[unlikely]] return SmcStatus::BadAddress;
  const uint64_t whole = bytes.size() & ~uint64_t{3};
  if (whole != 0 && !access_.smc_upload_big_endian(address, bytes.subview(0, whole))) [[unlikely]] return SmcStatus::BadAddress;
  const uint64_t tail = bytes.size() - whole;
  if (tail == 0) return SmcStatus::Ok;
  // The partial last word: its leading bytes replaced, the rest kept (big-endian: byte 0 is the most significant). The tail lies below the
  // limit, and the limit is word aligned, so the whole word does too.
  const uint32_t at = static_cast<uint32_t>(address + whole);
  uint32_t word = access_.smc_read(at);
  for (uint64_t i = 0; i < tail; ++i) {
    const uint32_t shift = static_cast<uint32_t>(24 - 8 * i);
    word = (word & ~(0xFFu << shift)) | (uint32_t{bytes[whole + i]} << shift);
  }
  access_.smc_write(at, word);
  return SmcStatus::Ok;
}

SmcStatus AmdSiSmc::write_ram_bytes(uint32_t address, ConstByteView bytes) {
  if (address > ram_limit_ || bytes.size() > uint64_t{ram_limit_} - address) [[unlikely]] return SmcStatus::BadAddress;
  if (bytes.empty()) return SmcStatus::Ok;
  // Word by word: the limit is word aligned, so every word the range touches lies below it.
  const uint32_t first = address & ~3u;
  const uint64_t end = uint64_t{address} + bytes.size();
  uint64_t taken = 0;
  for (uint64_t at = first; at < end; at += 4) {
    const uint32_t word_at = static_cast<uint32_t>(at);
    uint32_t word = access_.smc_read(word_at);
    for (uint32_t b = 0; b < 4; ++b) {
      const uint64_t byte_at = at + b;
      if (byte_at < address || byte_at >= end) continue;
      const uint32_t shift = 24 - 8 * b;   // big-endian: byte 0 of a word is its most significant
      word = (word & ~(0xFFu << shift)) | (uint32_t{bytes[taken++]} << shift);
    }
    access_.smc_write(word_at, word);
  }
  return SmcStatus::Ok;
}

SmcStatus AmdSiSmc::header_address(SmcHeaderField field, uint32_t* address) {
  if (generation_ != Generation::Gfx6) [[unlikely]] return SmcStatus::BadAddress;   // GFX7 uses SMU7_Firmware_Header (smu7_header_word)
  return read_ram_word(kSmcHeaderGfx6 + static_cast<uint32_t>(field), address);
}

SmcStatus AmdSiSmc::smu7_header_word(Smu7HeaderField field, uint32_t* value) {
  if (generation_ != Generation::Gfx7) [[unlikely]] return SmcStatus::BadAddress;
  // The whole header must have been loaded, not only the word asked for: a truncated header is not a header.
  if (ram_limit_ < kSmcHeaderGfx7 || ram_limit_ - kSmcHeaderGfx7 < kSmu7HeaderBytes) [[unlikely]] return SmcStatus::BadAddress;
  return read_ram_word(kSmcHeaderGfx7 + static_cast<uint32_t>(field), value);
}

SmcStatus AmdSiSmc::send_locked(uint32_t message, bool with_argument, uint32_t argument) {
  if (!running()) [[unlikely]] return SmcStatus::NotRunning;
  const uint32_t mask = generation_ == Generation::Gfx6 ? 0xFFu : 0xFFFFu;
  // GFX6 takes a message's parameter in SMC_SCRATCH0 (the reference drivers' si_send_msg_to_smc_with_parameter: 6.4 gives only the GFX7
  // register; status file, open-gap table), GFX7 in SMC_MSG_ARG_0.
  if (with_argument) access_.write(generation_ == Generation::Gfx6 ? g6::kSmcScratch0 : g7::kSmcMsgArg0, argument);
  access_.write(message_register(), message & mask);
  uint32_t response = access_.read(response_register()) & mask;
  for (uint32_t poll = 0; response == 0 && poll < kRegisterTimeoutPolls; ++poll) {
    access_.time().delay_us(1);
    response = access_.read(response_register()) & mask;
  }
  if (response == 0) [[unlikely]] return SmcStatus::Timeout;
  return smc_result(generation_, access_.read(response_register()));   // 6.4: read once more as the result
}

SmcStatus AmdSiSmc::send(uint32_t message) {
  kernel::ScopedMutex lock(mailbox_mutex_);
  return send_locked(message, false, 0);
}

SmcStatus AmdSiSmc::send(uint32_t message, uint32_t argument) {
  kernel::ScopedMutex lock(mailbox_mutex_);
  return send_locked(message, true, argument);
}

uint32_t AmdSiSmc::reply_argument() {
  if (generation_ == Generation::Gfx6) return 0;
  if (apu_) return access_.smc_read(g7::kSmcSysconMsgArg0);
  return access_.read(g7::kSmcMsgArg0);
}

int32_t AmdSiSmc::temperature_millicelsius() {
  if (apu_) return decode_apu_temperature(access_.smc_read(kApuThermal)) * 1000;
  if (generation_ == Generation::Gfx6) return decode_thermal_status(access_.read(g6::kCgMultThermalStatus)) * 1000;
  return decode_thermal_status(access_.smc_read(g7::kCgMultThermalStatus)) * 1000;
}

uint32_t timer_reference_khz(Generation generation, bool apu, uint32_t reference_khz, uint32_t cg_clkpin_cntl, uint32_t cg_clkpin_cntl_2,
                             uint32_t general_pwrmgt) {
  if (generation == Generation::Gfx6) {
    if (g6::kCgClkpinCntl2_MuxTclkToXclk.take(cg_clkpin_cntl_2) != 0) return kTclkKhz;
    return g6::kCgClkpinCntl_XtalinDivide.take(cg_clkpin_cntl) != 0 ? reference_khz / 4 : reference_khz;
  }
  if (apu) return g7::kGeneralPwrmgt_GpuCounterClk.take(general_pwrmgt) != 0 ? reference_khz / 2 : reference_khz;
  return g7::kCgClkpinCntl_XtalinDivide.take(cg_clkpin_cntl) != 0 ? reference_khz / 4 : reference_khz;
}

uint32_t AmdSiSmc::timer_reference_khz(uint32_t reference_khz) {
  if (generation_ == Generation::Gfx6) {
    return amd_si::timer_reference_khz(generation_, false, reference_khz, access_.read(g6::kCgClkpinCntl), access_.read(g6::kCgClkpinCntl2), 0);
  }
  if (apu_) return amd_si::timer_reference_khz(generation_, true, reference_khz, 0, 0, access_.smc_read(g7::kGeneralPwrmgt));
  return amd_si::timer_reference_khz(generation_, false, reference_khz, access_.smc_read(g7::kCgClkpinCntl), 0, 0);
}

}  // namespace hardware::amd_si
