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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_fw {

const char* smc_status_name(SmcStatus status) {
  switch (status) {
    case SmcStatus::Ok: return "ok";
    case SmcStatus::Misaligned: return "misaligned";
    case SmcStatus::OutOfRange: return "beyond the SMC RAM";
    case SmcStatus::BadImage: return "bad image";
    case SmcStatus::Timeout: return "timeout";
    case SmcStatus::StartFailed: return "SMU start failed";
  }
  return "?";
}

SmcAccessLayout smu7_access_layout() {
  SmcAccessLayout l;
  l.index = smu7::kSmcIndIndex11;
  l.data = smu7::kSmcIndData11;
  l.access_cntl = smu7::kSmcIndAccessCntl;
  l.auto_increment = smu7::kSmcIndAccessCntlAutoIncrementInd11Mask;
  l.ram_limit = kSmcTableLimit;
  l.unaligned_ram = false;
  return l;
}

SmcAccessLayout kv_access_layout() {
  SmcAccessLayout l;
  l.index = kv::kSmcIndIndex0;
  l.data = kv::kSmcIndData0;
  l.access_cntl = kv::kSmcIndAccessCntl;
  l.auto_increment = 1u << 0;   // AUTO_INCREMENT_IND_0 (15.3.3 access table)
  l.ram_limit = kSmcTableLimit;
  l.unaligned_ram = true;
  return l;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ access

void AmdFwSmc::set_index(uint32_t address) {
  // 6.9 step 2: the index, and auto-increment cleared so that the data access touches exactly this address.
  registers_.write32(uint64_t{layout_.index} * 4, address);
  registers_.update32(uint64_t{layout_.access_cntl} * 4, layout_.auto_increment, 0);
}

uint32_t AmdFwSmc::read_locked(uint32_t address) {
  set_index(address);
  return registers_.read32(uint64_t{layout_.data} * 4);
}

void AmdFwSmc::write_locked(uint32_t address, uint32_t value) {
  set_index(address);
  registers_.write32(uint64_t{layout_.data} * 4, value);
}

uint32_t AmdFwSmc::read(uint32_t address) {
  kernel::ScopedMutex guard(mutex_);
  return read_locked(address);
}

void AmdFwSmc::write(uint32_t address, uint32_t value) {
  kernel::ScopedMutex guard(mutex_);
  write_locked(address, value);
}

void AmdFwSmc::update(uint32_t address, uint32_t mask, uint32_t value) {
  kernel::ScopedMutex guard(mutex_);
  const uint32_t old = read_locked(address);
  write_locked(address, (old & ~mask) | (value & mask));
}

SmcStatus AmdFwSmc::check(uint32_t address, uint64_t bytes, uint32_t limit, bool aligned) const {
  if (aligned && (address & 3u)) [[unlikely]] return SmcStatus::Misaligned;
  // Every byte touched (whole dwords included) lies below the limit.
  const uint64_t first = address & ~uint64_t{3};
  const uint64_t end = (uint64_t{address} + bytes + 3) & ~uint64_t{3};
  if (limit > layout_.ram_limit || end > limit || first >= limit) [[unlikely]] return SmcStatus::OutOfRange;
  return SmcStatus::Ok;
}

SmcStatus AmdFwSmc::copy_to_smc(uint32_t address, ConstByteView bytes, uint32_t limit) {
  const SmcStatus status = check(address, bytes.size(), limit, !layout_.unaligned_ram);
  if (status != SmcStatus::Ok) [[unlikely]] return status;
  kernel::ScopedMutex guard(mutex_);
  uint64_t done = 0;
  uint32_t dword = address & ~3u;
  uint32_t lead = address & 3u;   // bytes of the first dword before the string starts
  while (done < bytes.size()) {
    const uint64_t take_max = 4 - lead;
    const uint64_t take = bytes.size() - done < take_max ? bytes.size() - done : take_max;
    uint32_t value;
    if (lead == 0 && take == 4) {
      value = (uint32_t{bytes[done]} << 24) | (uint32_t{bytes[done + 1]} << 16) | (uint32_t{bytes[done + 2]} << 8) | bytes[done + 3];
    } else {
      // A partial dword: the bytes outside the string keep what the SMC holds (read, merge, write).
      value = read_locked(dword);
      for (uint64_t i = 0; i < take; ++i) {
        const uint32_t shift = 8 * (3 - (lead + static_cast<uint32_t>(i)));
        value = (value & ~(0xFFu << shift)) | (uint32_t{bytes[done + i]} << shift);
      }
    }
    write_locked(dword, value);
    done += take;
    dword += 4;
    lead = 0;
  }
  return SmcStatus::Ok;
}

SmcStatus AmdFwSmc::copy_from_smc(uint32_t address, ByteView bytes, uint32_t limit) {
  const SmcStatus status = check(address, bytes.size(), limit, !layout_.unaligned_ram);
  if (status != SmcStatus::Ok) [[unlikely]] return status;
  kernel::ScopedMutex guard(mutex_);
  uint64_t done = 0;
  uint32_t dword = address & ~3u;
  uint32_t lead = address & 3u;
  while (done < bytes.size()) {
    const uint32_t value = read_locked(dword);
    for (uint32_t i = lead; i < 4 && done < bytes.size(); ++i) bytes[done++] = static_cast<uint8_t>(value >> (8 * (3 - i)));
    dword += 4;
    lead = 0;
  }
  return SmcStatus::Ok;
}

SmcStatus AmdFwSmc::read_dword(uint32_t address, uint32_t* value, uint32_t limit) {
  const SmcStatus status = check(address, 4, limit, true);
  if (status != SmcStatus::Ok) [[unlikely]] return status;
  *value = read(address);
  return SmcStatus::Ok;
}

SmcStatus AmdFwSmc::write_dword(uint32_t address, uint32_t value, uint32_t limit) {
  const SmcStatus status = check(address, 4, limit, true);
  if (status != SmcStatus::Ok) [[unlikely]] return status;
  write(address, value);
  return SmcStatus::Ok;
}

SmcStatus AmdFwSmc::upload_firmware(ConstByteView image) {
  if (image.empty() || (image.size() & 3u) || image.size() > kSmcUploadLimit) [[unlikely]] return SmcStatus::BadImage;
  kernel::ScopedMutex guard(mutex_);
  registers_.write32(uint64_t{layout_.index} * 4, kSmcFirmwareStart);
  registers_.update32(uint64_t{layout_.access_cntl} * 4, layout_.auto_increment, layout_.auto_increment);
  ByteReader reader(image);
  const uint64_t data = uint64_t{layout_.data} * 4;
  while (!reader.at_end()) registers_.write32(data, reader.le32());
  registers_.update32(uint64_t{layout_.access_cntl} * 4, layout_.auto_increment, 0);
  return SmcStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ SMU 7 start

namespace {

constexpr uint64_t kPollIntervalUs = 1;

// Polls an SMC-space register until (value & mask) == expected (or != 0 when `nonzero`).
bool smc_wait(AmdFwSmc& smc, driver::ITimeSource& time, uint32_t address, uint32_t mask, uint32_t expected) {
  return driver::IRegisterSpace::poll(time, kPowerplayPolls, kPollIntervalUs, [&] { return (smc.read(address) & mask) == expected; });
}

void set_reset(AmdFwSmc& smc, bool asserted) {
  smc.update(smu7::kSmcSysconResetCntl, smu7::kSmcSysconResetCntlRstRegMask, asserted ? smu7::kSmcSysconResetCntlRstRegMask : 0);
}

void enable_clock(AmdFwSmc& smc) { smc.update(smu7::kSmcSysconClockCntl0, smu7::kSmcSysconClockCntl0CkDisableMask, 0); }

// The jump at SMC address 0 that starts a non-protected image (7.4 step 3.4).
constexpr uint8_t kJump[4] = {0xE0, 0x00, 0x80, 0x40};

}  // namespace

Smu7State smu7_probe(AmdFwSmc& smc) {
  Smu7State s;
  const bool clock_on = (smc.read(smu7::kSmcSysconClockCntl0) & smu7::kSmcSysconClockCntl0CkDisableMask) == 0;
  s.running = clock_on && smc.read(smu7::kSmcPcC) >= kSmcRunningPc;
  const uint32_t firmware = smc.read(smu7::kSmuFirmware);
  s.protected_mode = (firmware & smu7::kSmuFirmwareSmuModeMask) != 0;
  s.hard_key = (firmware & smu7::kSmuFirmwareSmuSelMask) != 0;
  return s;
}

SmcStatus smu7_start(AmdFwSmc& smc, LegacyMailbox& mailbox, driver::ITimeSource& time, const Smu7State& state, ConstByteView image,
                     Smu7StartResult* result) {
  if (state.running) return SmcStatus::Ok;
  if (image.empty() || (image.size() & 3u) || image.size() > kSmcUploadLimit) [[unlikely]] return SmcStatus::BadImage;
  if (!state.protected_mode) {
    // 3.1 to 3.5.
    if (!smc_wait(smc, time, smu7::kRcuUcEvents, smu7::kRcuUcEventsBootSeqDoneMask, smu7::kRcuUcEventsBootSeqDoneMask)) [[unlikely]]
      return SmcStatus::Timeout;
    smc.write(smu7::kFirmwareFlags, 0);
    set_reset(smc, true);
    SmcStatus status = smc.upload_firmware(image);
    if (status != SmcStatus::Ok) [[unlikely]] return status;
    status = smc.copy_to_smc(0, ConstByteView(kJump, sizeof(kJump)), kSmcTableLimit);
    if (status != SmcStatus::Ok) [[unlikely]] return status;
    enable_clock(smc);
    set_reset(smc, false);
    if (!smc_wait(smc, time, smu7::kFirmwareFlags, smu7::kFirmwareFlagsInterruptsEnabledMask, smu7::kFirmwareFlagsInterruptsEnabledMask))
        [[unlikely]]
      return SmcStatus::Timeout;
    return SmcStatus::Ok;
  }
  // 4.1 to 4.5.
  set_reset(smc, true);
  SmcStatus status = smc.upload_firmware(image);
  if (status != SmcStatus::Ok) [[unlikely]] return status;
  smc.write(smu7::kSmuStatus, 0);
  enable_clock(smc);
  set_reset(smc, false);
  if (!smc_wait(smc, time, smu7::kRcuUcEvents, smu7::kRcuUcEventsInterruptsEnabledMask, smu7::kRcuUcEventsInterruptsEnabledMask)) [[unlikely]]
    return SmcStatus::Timeout;
  // The Test message starts the firmware; whether it started is SMU_STATUS's verdict, not the mailbox's.
  const SmuStatus test = mailbox.send(static_cast<uint16_t>(ppsmc::smu7_ppsmc::PPSMC_MSG_Test), kSmcTestArgument, true);
  if (result) result->test_message = test;
  const bool done = driver::IRegisterSpace::poll(time, kPowerplayPolls, kPollIntervalUs,
                                                 [&] { return (smc.read(smu7::kSmuStatus) & smu7::kSmuStatusSmuDoneMask) != 0; });
  if (!done) [[unlikely]] return SmcStatus::Timeout;
  if (!(smc.read(smu7::kSmuStatus) & smu7::kSmuStatusSmuPassMask)) [[unlikely]] return SmcStatus::StartFailed;
  smc.write(smu7::kFirmwareFlags, 0);
  set_reset(smc, true);
  set_reset(smc, false);
  if (!smc_wait(smc, time, smu7::kFirmwareFlags, smu7::kFirmwareFlagsInterruptsEnabledMask, smu7::kFirmwareFlagsInterruptsEnabledMask))
      [[unlikely]]
    return SmcStatus::Timeout;
  return SmcStatus::Ok;
}

SmcStatus smu7_read_header(AmdFwSmc& smc, Smu7FirmwareHeader* out) {
  uint8_t raw[0x3C];
  const SmcStatus status = smc.copy_from_smc(kSmcFirmwareStart, ByteView(raw, sizeof(raw)), kSmcTableLimit);
  if (status != SmcStatus::Ok) [[unlikely]] return status;
  ByteReader r(ConstByteView(raw, sizeof(raw)));
  Smu7FirmwareHeader h;
  (void)r.skip(0x14);   // Digest[5]
  h.version = r.be32();
  h.header_size = r.be32();
  h.flags = r.be32();
  h.entry_point = r.be32();
  h.code_size = r.be32();
  h.image_size = r.be32();
  r.be32();       // Rtos
  h.soft_registers = r.be32();
  h.dpm_table = r.be32();
  h.fan_table = r.be32();
  *out = h;
  return SmcStatus::Ok;
}

bool smu7_ucode_load_status_offset(Chip chip, uint32_t* offset) {
  switch (chip) {
    case Chip::Topaz: *offset = 0x68; return true;
    case Chip::Tonga: case Chip::Fiji: case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12: case Chip::VegaM:
      *offset = 0x6C;
      return true;
    default: return false;
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------ Kaveri

SmuStatus kv_query(LegacyMailbox& mailbox, AmdFwSmc& smc, uint16_t message, uint32_t* result) {
  const SmuStatus status = mailbox.send(message);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *result = smc.read(kKvSysconMsgArg0);
  return SmuStatus::Ok;
}

int32_t kv_temperature(AmdFwSmc& smc) {
  constexpr uint32_t kKvTemperature = 0xC0300E0C;
  return static_cast<int32_t>(smc.read(kKvTemperature) / 8) - 49;
}

}  // namespace hardware::amd_fw
