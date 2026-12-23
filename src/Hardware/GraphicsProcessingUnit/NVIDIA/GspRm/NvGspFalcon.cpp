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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using S = NvGspFalconStatus;

// The little-endian word at `offset` of `bytes`, zero-filled past the end.
uint32_t word_at(ConstByteView bytes, uint64_t offset) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t at = offset + i;
    value |= at < bytes.size() ? uint32_t{bytes[at]} << (8 * i) : 0;
  }
  return value;
}

bool priv_error(uint32_t value) { return (value >> 16) == 0xbadf; }

}  // namespace

const char* nv_gsp_falcon_status_name(NvGspFalconStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Timeout: return "timeout";
    case S::Locked: return "core select locked";
    case S::BadArgument: return "bad transfer arguments";
  }
  return "unknown";
}

void NvGspFalcon::reset_preparation() {
  if (!ga102_) return;
  // Poll reset_ready for up to 150 us; carry on without an error if it never sets (Falcon.md 7.1).
  (void)driver::IRegisterSpace::poll(time_, kResetReadyUs, kPollUs, [&] { return (read(reg::kFalconHwcfg2) & reg::kHwcfg2ResetReady) != 0; });
}

NvGspFalconStatus NvGspFalcon::wait_scrubbing() {
  if (ga102_) {
    const bool done = driver::IRegisterSpace::poll(time_, kScrubTimeoutGa102Us, kPollUs, [&] { return (read(reg::kFalconHwcfg2) & reg::kHwcfg2MemScrubbing) == 0; });
    return done ? S::Ok : S::Timeout;
  }
  const uint32_t scrubbing = reg::kDmactlImemScrubbing | reg::kDmactlDmemScrubbing;
  const bool done = driver::IRegisterSpace::poll(time_, kScrubTimeoutUs, kPollUs, [&] { return (read(reg::kFalconDmactl) & scrubbing) == 0; });
  return done ? S::Ok : S::Timeout;
}

NvGspFalconStatus NvGspFalcon::engine_reset() {
  reset_preparation();
  write(reg::kFalconEngine, read(reg::kFalconEngine) | reg::kEngineReset);
  time_.delay_us(kEngineResetHoldUs);
  write(reg::kFalconEngine, read(reg::kFalconEngine) & ~reg::kEngineReset);
  return wait_scrubbing();
}

NvGspFalconStatus NvGspFalcon::select_falcon_core() {
  if (!ga102_) return S::Ok;
  const uint32_t bcr = read2(reg::kRiscvBcrCtrl);
  if (priv_error(bcr)) [[unlikely]] return S::Locked;
  if ((bcr & reg::kBcrCtrlCoreSelectRiscv) == 0) return S::Ok;
  write2(reg::kRiscvBcrCtrl, 0);
  const bool valid = driver::IRegisterSpace::poll(time_, kCoreSelectUs, kPollUs, [&] { return (read2(reg::kRiscvBcrCtrl) & reg::kBcrCtrlValid) != 0; });
  return valid ? S::Ok : S::Timeout;
}

NvGspFalconStatus NvGspFalcon::reset() {
  // Disable.
  NvGspFalconStatus status = select_falcon_core();
  if (status != S::Ok) [[unlikely]] return status;
  write(reg::kFalconItfen, read(reg::kFalconItfen) & ~3u);
  write(reg::kFalconIrqmclr, 0xffffffffu);
  status = engine_reset();
  if (status != S::Ok) [[unlikely]] return status;
  // Enable.
  status = engine_reset();
  if (status != S::Ok) [[unlikely]] return status;
  status = select_falcon_core();
  if (status != S::Ok) [[unlikely]] return status;
  write(reg::kFalconMailbox0, read(reg::kFalconMailbox0));   // the dummy read-modify-write before the scrub wait
  status = wait_scrubbing();
  if (status != S::Ok) [[unlikely]] return status;
  write(reg::kFalconRm, bar0_.read32(reg::kBoot0));
  return S::Ok;
}

NvGspFalconStatus NvGspFalcon::reset_into_riscv() {
  if (!ga102_) return reset();
  const NvGspFalconStatus status = engine_reset();
  if (status != S::Ok) [[unlikely]] return status;
  write2(reg::kRiscvBcrCtrl, reg::kBcrCtrlRiscvBoot);
  return S::Ok;
}

NvGspFalconStatus NvGspFalcon::load_imem(uint32_t address, uint32_t tag, ConstByteView code, bool secure) {
  if ((address & 0xff) != 0 || code.size() > 0x1000000) [[unlikely]] return S::BadArgument;
  write(reg::kFalconImemc, reg::kMemcAutoIncrementWrite | (secure ? reg::kImemcSecure : 0) | address);
  const uint64_t blocks = (code.size() + 255) / 256;
  for (uint64_t block = 0; block < blocks; ++block) {
    write(reg::kFalconImemt, tag + static_cast<uint32_t>(block));
    for (uint64_t word = 0; word < 64; ++word) write(reg::kFalconImemd, word_at(code, block * 256 + word * 4));
  }
  return S::Ok;
}

NvGspFalconStatus NvGspFalcon::load_dmem(uint32_t address, ConstByteView data) {
  if ((address & 3) != 0 || data.size() > 0x1000000) [[unlikely]] return S::BadArgument;
  write(reg::kFalconDmemc, reg::kMemcAutoIncrementWrite | address);
  for (uint64_t offset = 0; offset < data.size(); offset += 4) write(reg::kFalconDmemd, word_at(data, offset));
  return S::Ok;
}

NvGspFalconStatus NvGspFalcon::read_dmem(uint32_t address, ByteView out) {
  if ((address & 3) != 0 || out.size() > 0x1000000) [[unlikely]] return S::BadArgument;
  write(reg::kFalconDmemc, reg::kMemcAutoIncrementRead | address);
  for (uint64_t offset = 0; offset < out.size(); offset += 4) {
    const uint32_t word = read(reg::kFalconDmemd);
    for (uint32_t i = 0; i < 4 && offset + i < out.size(); ++i) out[offset + i] = static_cast<uint8_t>(word >> (8 * i));
  }
  return S::Ok;
}

void NvGspFalcon::allow_physical_dma() {
  write(reg::kFalconFbifCtl, read(reg::kFalconFbifCtl) | reg::kFbifCtlAllowPhysNoCtx);
  write(reg::kFalconDmactl, 0);
}

NvGspFalconStatus NvGspFalcon::dma_load(uint64_t source, uint32_t source_offset, uint32_t target, uint32_t bytes, bool imem, bool secure) {
  if (((source | source_offset | target | bytes) & 0xff) != 0 || bytes == 0 || bytes > UINT32_MAX - source_offset) [[unlikely]] {
    return S::BadArgument;
  }
  allow_physical_dma();
  const uint32_t transcfg = read(reg::kFalconFbifTranscfg0);
  write(reg::kFalconFbifTranscfg0, (transcfg & ~reg::kTranscfgDmaMask) | reg::kTranscfgCoherentPhysical);
  write(reg::kFalconDmatrfbase, static_cast<uint32_t>(source >> 8));
  write(reg::kFalconDmatrfbase1, static_cast<uint32_t>(source >> 40));
  const uint32_t command = reg::kDmatrfcmdSize256 | (imem ? reg::kDmatrfcmdImem : 0) | (secure ? reg::kDmatrfcmdSecure : 0);
  for (uint32_t done = 0; done < bytes; done += 256) {
    write(reg::kFalconDmatrfmoffs, target + done);
    write(reg::kFalconDmatrffboffs, source_offset + done);
    write(reg::kFalconDmatrfcmd, command);
    const bool idle = driver::IRegisterSpace::poll(time_, kDmaChunkTimeoutUs, kPollUs, [&] { return (read(reg::kFalconDmatrfcmd) & reg::kDmatrfcmdIdle) != 0; });
    if (!idle) [[unlikely]] return S::Timeout;
  }
  return S::Ok;
}

void NvGspFalcon::set_brom(uint32_t pkc_offset, uint32_t engine_id_mask, uint32_t ucode_id) {
  write2(reg::kBromParaaddr0, pkc_offset);
  write2(reg::kBromEngidmask, engine_id_mask);
  write2(reg::kBromCurrUcodeId, ucode_id & 0xff);
  write2(reg::kModSel, reg::kModSelRsa3k);
}

void NvGspFalcon::start() {
  if ((read(reg::kFalconCpuctl) & reg::kCpuctlAliasEnable) != 0) {
    write(reg::kFalconCpuctlAlias, reg::kCpuctlStart);
  } else {
    write(reg::kFalconCpuctl, reg::kCpuctlStart);
  }
}

NvGspFalconStatus NvGspFalcon::wait_halted(uint64_t timeout_us) {
  const bool halted = driver::IRegisterSpace::poll(time_, timeout_us, kPollUs, [&] { return (read(reg::kFalconCpuctl) & reg::kCpuctlHalted) != 0; });
  return halted ? S::Ok : S::Timeout;
}

NvGspFalconStatus NvGspFalcon::boot(uint32_t mailbox0, uint32_t mailbox1, uint32_t boot_vector, uint32_t* out0, uint32_t* out1) {
  write(reg::kFalconMailbox0, mailbox0);
  write(reg::kFalconMailbox1, mailbox1);
  write(reg::kFalconBootvec, boot_vector);
  start();
  const NvGspFalconStatus status = wait_halted();
  if (out0) *out0 = read(reg::kFalconMailbox0);
  if (out1) *out1 = read(reg::kFalconMailbox1);
  return status;
}

bool NvGspFalcon::riscv_active() {
  if (ga102_) return (read2(reg::kRiscvCpuctl) & reg::kRiscvCpuctlActive) != 0;
  return (read2(reg::kRiscvCoreSwitchStatus) & reg::kRiscvCoreSwitchActive) != 0;
}

bool NvGspFalcon::riscv_halted() {
  return ga102_ && (read2(reg::kRiscvCpuctl) & reg::kRiscvCpuctlHalted) != 0;
}

}  // namespace hardware::nv_gsp
