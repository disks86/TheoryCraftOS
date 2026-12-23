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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_r600 {
namespace {

// Writes every big-endian word of `image` to `data_reg` in file order.
void write_words(AmdR600Mmio& mmio, uint32_t data_reg, ConstByteView image) {
  ByteReader reader(image);
  while (reader.remaining() >= 4) mmio.write(data_reg, reader.be32());
}

AmdR600FirmwareResult fetch_one(driver::IFirmwareSource& source, AmdR600FirmwarePart part, const char* name, uint32_t bytes,
                                ByteBuffer& out) {
  AmdR600FirmwareResult result;
  result.part = part;
  result.name = name;
  if (!source.read(StringView(name), out)) {
    out.clear();
    result.status = AmdR600FirmwareStatus::Missing;
    return result;
  }
  if (out.size() != bytes) [[unlikely]] {
    out.clear();
    result.status = AmdR600FirmwareStatus::WrongSize;
  }
  return result;
}

// 8.3 step 2, in the document's order.
constexpr uint32_t kRlcClearedRegisters[] = {r6::kRlcHbCntl,        r6::kRlcHbBase,        r6::kRlcHbRptr,  r6::kRlcHbWptr,
                                             r6::kRlcHbWptrLsbAddr, r6::kRlcHbWptrMsbAddr, r6::kRlcMcCntl, r6::kRlcUcodeCntl};

}  // namespace

const char* firmware_part_name(AmdR600FirmwarePart part) {
  switch (part) {
    case AmdR600FirmwarePart::Pfp: return "PFP";
    case AmdR600FirmwarePart::Me: return "ME";
    case AmdR600FirmwarePart::Rlc: return "RLC";
    case AmdR600FirmwarePart::Smc: return "SMC";
  }
  return "unknown";
}

const char* firmware_status_name(AmdR600FirmwareStatus status) {
  switch (status) {
    case AmdR600FirmwareStatus::Ok: return "ok";
    case AmdR600FirmwareStatus::Missing: return "firmware file missing";
    case AmdR600FirmwareStatus::WrongSize: return "firmware file of the wrong size";
    case AmdR600FirmwareStatus::NotLoaded: return "firmware not loaded";
  }
  return "unknown";
}

uint32_t smc_file_bytes(const AmdR600Chip& chip) { return (chip.firmware_sizes().smc_bytes + 3) & ~3u; }

void AmdR600Microcode::clear() {
  pfp_.clear();
  me_.clear();
  rlc_.clear();
  smc_.clear();
}

AmdR600FirmwareResult AmdR600Microcode::fetch(driver::IFirmwareSource& source, const AmdR600Chip& chip) {
  clear();
  const AmdR600FirmwareNames names = chip.firmware_names();
  const AmdR600FirmwareSizes sizes = chip.firmware_sizes();
  AmdR600FirmwareResult result = fetch_one(source, AmdR600FirmwarePart::Pfp, names.pfp, sizes.pfp_bytes, pfp_);
  if (result.status == AmdR600FirmwareStatus::Ok) result = fetch_one(source, AmdR600FirmwarePart::Me, names.me, sizes.me_bytes, me_);
  if (result.status == AmdR600FirmwareStatus::Ok) result = fetch_one(source, AmdR600FirmwarePart::Rlc, names.rlc, sizes.rlc_bytes, rlc_);
  if (result.status == AmdR600FirmwareStatus::Ok && names.smc) {
    const AmdR600FirmwareResult smc = fetch_one(source, AmdR600FirmwarePart::Smc, names.smc, smc_file_bytes(chip), smc_);
    // 8.1: a missing SMC file is tolerated (DPM through the SMC is then unavailable); a wrong-sized one fails the set.
    if (smc.status == AmdR600FirmwareStatus::WrongSize) [[unlikely]] result = smc;
  }
  if (result.status != AmdR600FirmwareStatus::Ok) [[unlikely]] clear();
  return result;
}

AmdR600FirmwareStatus load_cp_microcode(AmdR600Mmio& mmio, const AmdR600Microcode& microcode) {
  if (!microcode.has_cp()) [[unlikely]] return AmdR600FirmwareStatus::NotLoaded;
  const AmdR600Chip& chip = mmio.chip();
  const AmdR600FirmwareSizes sizes = chip.firmware_sizes();
  if (microcode.pfp().size() != sizes.pfp_bytes || microcode.me().size() != sizes.me_bytes) [[unlikely]] {
    return AmdR600FirmwareStatus::WrongSize;
  }
  const uint32_t halt = r6::kCpMeCntl_CpMeHalt.mask() | (chip.r7xx() ? r6::kCpMeCntl_CpPfpHalt.mask() : 0);
  mmio.write(r6::kCpMeCntl, halt);                                                             // step 1
  mmio.write(r6::kScratchUmsk, 0);
  mmio.write(r6::kCpRbCntl, r6::kCpRbCntl_RbNoUpdate.mask() | r6::kCpRbCntl_RbBlksz.place(15) | r6::kCpRbCntl_RbBufsz.place(3));
  mmio.write(r6::kGrbmSoftReset, r6::kGrbmSoftReset_SoftResetCp.mask());                       // step 3
  mmio.posting_read(r6::kGrbmSoftReset);
  mmio.time().delay_us(kCpResetDelayUs);
  mmio.write(r6::kGrbmSoftReset, 0);
  if (chip.r7xx()) {                                                                           // R7xx: PFP first
    mmio.write(r6::kCpPfpUcodeAddr, 0);
    write_words(mmio, r6::kCpPfpUcodeData, microcode.pfp());
    mmio.write(r6::kCpMeRamWaddr, 0);
    write_words(mmio, r6::kCpMeRamData, microcode.me());
  } else {
    mmio.write(r6::kCpMeRamWaddr, 0);
    write_words(mmio, r6::kCpMeRamData, microcode.me());
    mmio.write(r6::kCpPfpUcodeAddr, 0);
    write_words(mmio, r6::kCpPfpUcodeData, microcode.pfp());
  }
  mmio.write(r6::kCpPfpUcodeAddr, 0);                                                          // step 6
  mmio.write(r6::kCpMeRamWaddr, 0);
  mmio.write(r6::kCpMeRamRaddr, 0);
  return AmdR600FirmwareStatus::Ok;
}

void stop_rlc(AmdR600Mmio& mmio) {
  if (mmio.chip().r7xx()) {
    mmio.write(r6::kSrbmSoftReset, r6::kSrbmSoftReset_SoftResetRlc.mask());
    mmio.posting_read(r6::kSrbmSoftReset);
    mmio.time().delay_us(kRlcResetDelayUs);
    mmio.write(r6::kSrbmSoftReset, 0);
    mmio.posting_read(r6::kSrbmSoftReset);
  }
  mmio.write(r6::kRlcCntl, 0);
}

AmdR600FirmwareStatus load_rlc_microcode(AmdR600Mmio& mmio, const AmdR600Microcode& microcode) {
  stop_rlc(mmio);
  if (!microcode.has_rlc()) [[unlikely]] return AmdR600FirmwareStatus::NotLoaded;
  if (microcode.rlc().size() != mmio.chip().firmware_sizes().rlc_bytes) [[unlikely]] return AmdR600FirmwareStatus::WrongSize;
  for (uint32_t reg : kRlcClearedRegisters) mmio.write(reg, 0);
  ByteReader reader(microcode.rlc());
  for (uint32_t index = 0; reader.remaining() >= 4; ++index) {
    mmio.write(r6::kRlcUcodeAddr, index);
    mmio.write(r6::kRlcUcodeData, reader.be32());
  }
  mmio.write(r6::kRlcUcodeAddr, 0);
  mmio.write(r6::kRlcCntl, r6::kRlcCntl_RlcEnable.mask());
  return AmdR600FirmwareStatus::Ok;
}

uint64_t AmdR600GpuClock::read() {
  kernel::ScopedMutex guard(lock_);
  mmio_.write(r6::kRlcCaptureGpuClockCount, 1);
  const uint64_t low = mmio_.read(r6::kRlcGpuClockCountLsb);
  const uint64_t high = mmio_.read(r6::kRlcGpuClockCountMsb);
  return low | (high << 32);
}

}  // namespace hardware::amd_r600
