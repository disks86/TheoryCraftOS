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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu8.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_fw {

namespace {

namespace msg = ppsmc::cz_ppsmc;

constexpr uint32_t kScratchAlign = 32;
// The scratch sizes, in Smu8Scratch order (8.6.2; MultimediaPowerLogData and Fusion_ClkTable from the TablesSmu7 companion).
constexpr uint32_t kScratchSizes[kSmu8ScratchCount] = {132, 8192, 4096, 48, 744};

constexpr uint32_t align_up(uint32_t v) { return (v + kScratchAlign - 1) & ~(kScratchAlign - 1); }

constexpr uint8_t id(Smu8FwId f) { return static_cast<uint8_t>(f); }

// Stoney has one SDMA and one MEC jump table: the second IDs map to the first (8.6.2).
Smu8FwId remap(Smu8FwId f, bool stoney) {
  if (!stoney) return f;
  if (f == Smu8FwId::Sdma1) return Smu8FwId::Sdma0;
  if (f == Smu8FwId::CpMecJt2) return Smu8FwId::CpMecJt1;
  return f;
}

class TocWriter {
 public:
  TocWriter(ByteView toc, const Smu8TocInput& in) : toc_(toc), in_(in) {}

  bool failed() const { return failed_; }
  bool missing() const { return missing_; }
  uint32_t count() const { return count_; }

  // Appends one task; `last` ends its chain. Returns the task index.
  uint8_t task(Smu8TaskType type, uint8_t argument, uint64_t address, uint32_t bytes, bool last) {
    const uint32_t index = count_++;
    const uint64_t offset = kSmu8JobListBytes + uint64_t{index} * kSmu8TaskBytes;
    if (offset + kSmu8TaskBytes > toc_.size() || index >= kSmu8NoJob) [[unlikely]] {
      failed_ = true;
      return kSmu8NoJob;
    }
    ByteWriter w(toc_.subview(offset, kSmu8TaskBytes));
    w.u8(static_cast<uint8_t>(type));
    w.u8(argument);
    w.le16(last ? kSmu8TaskEnd : static_cast<uint16_t>(index + 1));
    w.le32(static_cast<uint32_t>(address >> 32));
    w.le32(static_cast<uint32_t>(address));
    w.le32(bytes);
    return static_cast<uint8_t>(index);
  }

  uint8_t ucode_load(Smu8FwId requested, bool last) {
    const Smu8FwId f = remap(requested, in_.stoney);
    const Smu8Image& image = in_.images[id(f)];
    if (image.bytes == 0) [[unlikely]] missing_ = true;
    return task(Smu8TaskType::UcodeLoad, id(f), image.address, image.bytes, last);
  }

  uint8_t scratch(Smu8TaskType type, Smu8FwId fw, Smu8Scratch area, bool last) {
    const Smu8ScratchArea a = smu8_scratch_area(area);
    return task(type, id(fw), in_.scratch_address + a.offset, a.bytes, last);
  }

  void job(uint32_t number, uint8_t first_task) { toc_[number] = first_task; }

 private:
  ByteView toc_;
  const Smu8TocInput& in_;
  uint32_t count_ = 0;
  bool failed_ = false, missing_ = false;
};

}  // namespace

Smu8ScratchArea smu8_scratch_area(Smu8Scratch which) {
  uint32_t offset = 0;
  const uint32_t n = static_cast<uint32_t>(which);
  for (uint32_t i = 0; i < n; ++i) offset = align_up(offset + kScratchSizes[i]);
  return Smu8ScratchArea{offset, kScratchSizes[n]};
}

uint32_t smu8_scratch_bytes() {
  const Smu8ScratchArea last = smu8_scratch_area(Smu8Scratch::ClockTable);
  return align_up(last.offset + last.bytes);
}

uint32_t smu8_load_mask(bool stoney) {
  const uint32_t all = (1u << id(Smu8FwId::Sdma0)) | (1u << id(Smu8FwId::Sdma1)) | (1u << id(Smu8FwId::CpCe)) |
                       (1u << id(Smu8FwId::CpPfp)) | (1u << id(Smu8FwId::CpMe)) | (1u << id(Smu8FwId::CpMecJt1)) |
                       (1u << id(Smu8FwId::CpMecJt2)) | (1u << id(Smu8FwId::RlcG));
  const uint32_t stoney_absent = (1u << id(Smu8FwId::Sdma1)) | (1u << id(Smu8FwId::CpMecJt2));
  return stoney ? all & ~stoney_absent : all;
}

Smu8Error smu8_build_toc(ByteView toc, const Smu8TocInput& in, Smu8Toc* out) {
  if (toc.size() < kSmu8TocBytes) [[unlikely]] return Smu8Error::BufferTooSmall;
  toc.first(kSmu8TocBytes).fill(0);
  toc.first(kSmu8JobListBytes).fill(kSmu8NoJob);
  TocWriter w(toc, in);
  Smu8Toc result;
  // 1. ARAM save.
  result.aram_save = w.scratch(Smu8TaskType::UcodeSave, Smu8FwId::RlcSrmAram, Smu8Scratch::RlcSrmAram, true);
  // 2. Job 0: GFX save (VDDGFX off).
  w.job(kSmu8JobGfxSave, w.scratch(Smu8TaskType::UcodeSave, Smu8FwId::RlcScratch, Smu8Scratch::RlcScratch, false));
  w.scratch(Smu8TaskType::UcodeSave, Smu8FwId::RlcSrmDram, Smu8Scratch::RlcSrmDram, true);
  // 3. Job 1: GFX restore (VDDGFX on). Stoney loads MEC_JT1 where the others load MEC_JT2 (the remapping).
  w.job(kSmu8JobGfxRestore, w.ucode_load(Smu8FwId::CpCe, false));
  w.ucode_load(Smu8FwId::CpPfp, false);
  w.ucode_load(Smu8FwId::CpMe, false);
  w.ucode_load(Smu8FwId::CpMecJt1, false);
  w.ucode_load(Smu8FwId::CpMecJt2, false);
  w.ucode_load(Smu8FwId::RlcG, false);
  w.scratch(Smu8TaskType::UcodeLoad, Smu8FwId::RlcScratch, Smu8Scratch::RlcScratch, false);
  w.scratch(Smu8TaskType::UcodeLoad, Smu8FwId::RlcSrmAram, Smu8Scratch::RlcSrmAram, false);
  w.scratch(Smu8TaskType::UcodeLoad, Smu8FwId::RlcSrmDram, Smu8Scratch::RlcSrmDram, true);
  // 4. Power profiling: initialise argument 0 (the multimedia power log).
  const Smu8ScratchArea log = smu8_scratch_area(Smu8Scratch::MmPowerLog);
  result.power_profiling = w.task(Smu8TaskType::Initialize, 0, in.scratch_address + log.offset, log.bytes, true);
  // 5. Boot-up.
  result.boot_up = w.ucode_load(Smu8FwId::Sdma0, false);
  if (!in.stoney) w.ucode_load(Smu8FwId::Sdma1, false);
  w.ucode_load(Smu8FwId::CpCe, false);
  w.ucode_load(Smu8FwId::CpPfp, false);
  w.ucode_load(Smu8FwId::CpMe, false);
  w.ucode_load(Smu8FwId::CpMecJt1, false);
  if (!in.stoney) w.ucode_load(Smu8FwId::CpMecJt2, false);
  w.ucode_load(Smu8FwId::RlcG, true);
  // 6. Clock table: initialise argument 1.
  const Smu8ScratchArea clock = smu8_scratch_area(Smu8Scratch::ClockTable);
  result.clock_table = w.task(Smu8TaskType::Initialize, 1, in.scratch_address + clock.offset, clock.bytes, true);
  if (w.failed()) [[unlikely]] return Smu8Error::BufferTooSmall;
  if (w.missing()) [[unlikely]] return Smu8Error::MissingImage;
  result.task_count = w.count();
  *out = result;
  return Smu8Error::None;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ SMU

uint32_t AmdFwSmu8::sram_read(uint32_t smn_address) {
  kernel::ScopedMutex guard(mutex_);
  registers_.write32(uint64_t{smu8::kMp0pubIndIndex} * 4, smn_address);
  return registers_.read32(uint64_t{smu8::kMp0pubIndData} * 4);
}

void AmdFwSmu8::sram_write(uint32_t smn_address, uint32_t value) {
  kernel::ScopedMutex guard(mutex_);
  registers_.write32(uint64_t{smu8::kMp0pubIndIndex} * 4, smn_address);
  registers_.write32(uint64_t{smu8::kMp0pubIndData} * 4, value);
}

uint32_t AmdFwSmu8::firmware_version() { return sram_read(kSmu8SramBase + kSmu8HeaderOffset); }

SmuStatus AmdFwSmu8::load_firmware(const Smu8Toc& toc, uint64_t toc_address, bool stoney) {
  sram_write(kSmu8UcodeLoadStatus, 0);
  SmuStatus status = mailbox_.send(msg::PPSMC_MSG_DriverDramAddrHi, static_cast<uint32_t>(toc_address >> 32), true);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = mailbox_.send(msg::PPSMC_MSG_DriverDramAddrLo, static_cast<uint32_t>(toc_address), true);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = mailbox_.send(msg::PPSMC_MSG_InitJobs);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  const uint8_t jobs[3] = {toc.aram_save, toc.power_profiling, toc.boot_up};
  for (const uint8_t task : jobs) {
    status = mailbox_.send(msg::PPSMC_MSG_ExecuteJob, task, true);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  const uint32_t mask = smu8_load_mask(stoney);
  const bool loaded = driver::IRegisterSpace::poll(time_, kPowerplayPolls, 1, [&] { return (sram_read(kSmu8UcodeLoadStatus) & mask) == mask; });
  if (!loaded) [[unlikely]] return SmuStatus::Timeout;
  return SmuStatus::Ok;
}

void AmdFwSmu8::point_mec(uint64_t mec_address) {
  constexpr uint32_t kMe1Halt = 1u << 30, kMe2Halt = 1u << 28;
  registers_.update32(uint64_t{kGc8CpMecCntl} * 4, kMe1Halt | kMe2Halt, kMe1Halt | kMe2Halt);
  // VMID 3:0, ATC 23, CACHE_POLICY 24, MTYPE 28:27.
  constexpr uint32_t kFields = 0xFu | (1u << 23) | (1u << 24) | (3u << 27);
  registers_.update32(uint64_t{kGc8CpCpcIcBaseCntl} * 4, kFields, 1u << 27);
  registers_.write32(uint64_t{kGc8CpCpcIcBaseLo} * 4, static_cast<uint32_t>(mec_address) & 0xFFFFF000u);
  registers_.write32(uint64_t{kGc8CpCpcIcBaseHi} * 4, static_cast<uint32_t>(mec_address >> 32));
}

SmuStatus AmdFwSmu8::clock_table(const Smu8Toc& toc, uint64_t address, uint16_t transfer) {
  SmuStatus status = mailbox_.send(msg::PPSMC_MSG_SetClkTableAddrHi, static_cast<uint32_t>(address >> 32), true);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = mailbox_.send(msg::PPSMC_MSG_SetClkTableAddrLo, static_cast<uint32_t>(address), true);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = mailbox_.send(msg::PPSMC_MSG_ExecuteJob, toc.clock_table, true);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return mailbox_.send(transfer);
}

SmuStatus AmdFwSmu8::clock_table_to_dram(const Smu8Toc& toc, uint64_t address) {
  return clock_table(toc, address, msg::PPSMC_MSG_ClkTableXferToDram);
}

SmuStatus AmdFwSmu8::clock_table_to_smu(const Smu8Toc& toc, uint64_t address) {
  return clock_table(toc, address, msg::PPSMC_MSG_ClkTableXferToSmu);
}

}  // namespace hardware::amd_fw
