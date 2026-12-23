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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngineRegisters.hpp"

namespace hardware::nv_tegra {

namespace r = engine_reg;

const char* falcon_status_name(NvTegraFalconStatus status) {
  switch (status) {
    case NvTegraFalconStatus::Ok: return "ok";
    case NvTegraFalconStatus::BadArgument: return "image address out of reach";
    case NvTegraFalconStatus::ScrubTimeout: return "memory scrubbing timed out";
    case NvTegraFalconStatus::DmaTimeout: return "firmware DMA timed out";
    case NvTegraFalconStatus::IdleTimeout: return "did not become idle";
    case NvTegraFalconStatus::ReadyTimeout: return "firmware did not report ready";
    case NvTegraFalconStatus::BootRomFailed: return "boot ROM did not pass";
    case NvTegraFalconStatus::DeviceLost: return "registers read all-ones";
  }
  return "?";
}

NvTegraFalconStatus NvTegraFalcon::wait(uint32_t offset, uint32_t mask, uint32_t expected, uint64_t timeout_us, uint64_t interval_us,
                                        NvTegraFalconStatus on_timeout) {
  uint32_t last = 0;
  if (registers_.poll32(offset, mask, expected, time_, timeout_us, interval_us, &last)) return NvTegraFalconStatus::Ok;
  return last == 0xFFFFFFFFu ? NvTegraFalconStatus::DeviceLost : on_timeout;
}

NvTegraFalconStatus NvTegraFalcon::copy(const NvTegraFalconSection& section, bool imem) {
  const uint32_t command = r::kDmatrfcmdSize256 | r::dmatrfcmd_ctx(1) | (imem ? r::kDmatrfcmdImem : 0);
  for (uint64_t offset = 0; offset < section.size; offset += kFalconChunkBytes) {
    const NvTegraFalconStatus status = wait(r::kFalconDmatrfcmd, r::kDmatrfcmdFull, 0, r::kDmaTimeoutUs, r::kPollUs, NvTegraFalconStatus::DmaTimeout);
    if (status != NvTegraFalconStatus::Ok) [[unlikely]] return status;
    registers_.write32(r::kFalconDmatrfmoffs, static_cast<uint32_t>(offset));
    registers_.write32(r::kFalconDmatrffboffs, static_cast<uint32_t>(section.offset + offset));
    registers_.write32(r::kFalconDmatrfcmd, command);
  }
  return NvTegraFalconStatus::Ok;
}

NvTegraFalconStatus NvTegraFalcon::boot(uint64_t image_iova, const NvTegraFalconImage& image, bool riscv) {
  const uint64_t base = image_iova + image.bin_data_offset;
  if (image_iova > UINT64_MAX - image.bin_data_offset || (base & (kFalconChunkBytes - 1)) != 0 || (base >> 40) != 0) [[unlikely]] {
    return NvTegraFalconStatus::BadArgument;
  }
  if (riscv) registers_.write32(r::kFalconDebuginfo, r::kDebuginfoDummy);
  // 1. Scrubbing done, then DMACTL = 0.
  NvTegraFalconStatus status = wait(r::kFalconDmactl, r::kDmactlDmemScrubbing | r::kDmactlImemScrubbing, 0, r::kScrubTimeoutUs, r::kPollUs,
                                    NvTegraFalconStatus::ScrubTimeout);
  if (status != NvTegraFalconStatus::Ok) [[unlikely]] return status;
  registers_.write32(r::kFalconDmactl, 0);
  // 2. The payload's base. 3, 4. Data, then code, in 256-byte chunks. 5. Wait for the DMA.
  registers_.write32(r::kFalconDmatrfbase, static_cast<uint32_t>(base >> 8));
  status = copy(image.data, false);
  if (status != NvTegraFalconStatus::Ok) [[unlikely]] return status;
  status = copy(image.code, true);
  if (status != NvTegraFalconStatus::Ok) [[unlikely]] return status;
  status = wait(r::kFalconDmatrfcmd, r::kDmatrfcmdIdle, r::kDmatrfcmdIdle, r::kDmaTimeoutUs, r::kPollUs, NvTegraFalconStatus::DmaTimeout);
  if (status != NvTegraFalconStatus::Ok) [[unlikely]] return status;
  // 6, 7. Interrupts and the interface.
  registers_.write32(r::kFalconIrqmset, r::kBootIrqmset);
  registers_.write32(r::kFalconIrqdest, r::kBootIrqdest);
  registers_.write32(r::kFalconItfen, r::kItfenMthden | r::kItfenCtxen);
  // 8. Start.
  if (riscv) {
    registers_.write32(r::kRiscvBcrCtrl, r::kRiscvBcrCoreSelectRiscv);
    registers_.write32(r::kRiscvBootVectorHi, 0);
    registers_.write32(r::kRiscvBootVectorLo, r::kRiscvBootVector);
    registers_.write32(r::kRiscvCpuctl, r::kRiscvCpuctlStartcpu);
  } else {
    registers_.write32(r::kFalconBootvec, 0);
    registers_.write32(r::kFalconCpuctl, r::kCpuctlStartcpu);
  }
  // 9. Idle; a RISC-V firmware then clears DEBUGINFO when it is ready.
  status = wait_idle(riscv);
  if (status != NvTegraFalconStatus::Ok || !riscv) return status;
  return wait(r::kFalconDebuginfo, 0xFFFFFFFFu, 0, r::kRiscvReadyTimeoutUs, r::kRiscvReadyPollUs, NvTegraFalconStatus::ReadyTimeout);
}

void NvTegraFalcon::execute_method(uint32_t method, uint32_t data) { execute_method_word(method >> 2, data); }

void NvTegraFalcon::execute_method_word(uint32_t word, uint32_t data) {
  registers_.write32(r::kUclassMethodOffset, word);
  registers_.write32(r::kUclassMethodData, data);
}

NvTegraFalconStatus NvTegraFalcon::wait_idle(bool riscv) {
  if (riscv) {
    return wait(r::kRiscvCpuctl, r::kRiscvCpuctlActiveStat, r::kRiscvCpuctlActiveStat, r::kIdleTimeoutUs, r::kPollUs, NvTegraFalconStatus::IdleTimeout);
  }
  return wait(r::kFalconIdlestate, 0xFFFFFFFFu, 0, r::kIdleTimeoutUs, r::kPollUs, NvTegraFalconStatus::IdleTimeout);
}

NvTegraFalconStatus NvTegraFalcon::boot_rom_start(const NvTegraBootRomStage& stage) {
  const uint64_t addresses[] = {stage.manifest, stage.code, stage.data};
  for (const uint64_t address : addresses) {
    // Bits 51:8 go into the two halves (the high halves are 12 bits wide, 5.8); a low byte would be cut off.
    if ((address & 0xFF) != 0 || (address >> 52) != 0) [[unlikely]] return NvTegraFalconStatus::BadArgument;
  }
  registers_.write32(r::kFalconDebuginfo, r::kDebuginfoDummy);
  registers_.write32(r::kBrBcrCtrl, r::kRiscvBcrCoreSelectRiscv);
  const auto pair = [&](uint32_t lo, uint32_t hi, uint64_t address) {
    const uint64_t shifted = address >> 8;
    registers_.write32(lo, static_cast<uint32_t>(shifted));
    registers_.write32(hi, static_cast<uint32_t>(shifted >> 32));
  };
  pair(r::kBrPkcparamLo, r::kBrPkcparamHi, stage.manifest);
  pair(r::kBrFmccodeLo, r::kBrFmccodeHi, stage.code);
  pair(r::kBrFmcdataLo, r::kBrFmcdataHi, stage.data);
  registers_.write32(r::kBrBcrDmacfgSec, r::br_dmacfg_sec_gscid(1));
  registers_.write32(r::kBrBcrDmacfg, r::kBrDmacfgTargetLocalFb | r::kBrDmacfgLock);
  registers_.write32(r::kBrCpuctl, r::kRiscvCpuctlStartcpu);
  NvTegraFalconStatus status = wait(r::kBrRetcode, r::kBrRetcodeResultMask, r::kBrRetcodePass, r::kBootRomTimeoutUs, r::kPollUs,
                                    NvTegraFalconStatus::BootRomFailed);
  if (status != NvTegraFalconStatus::Ok) [[unlikely]] return status;
  return wait(r::kFalconDebuginfo, 0xFFFFFFFFu, 0, r::kBootRomTimeoutUs, r::kPollUs, NvTegraFalconStatus::ReadyTimeout);
}

}  // namespace hardware::nv_tegra
