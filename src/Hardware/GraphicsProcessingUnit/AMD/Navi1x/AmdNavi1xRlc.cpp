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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGoldenTables.hpp"

namespace hardware::amd_navi1x {
namespace {

namespace p10 = amd_core::packet::pm4_gfx10;
using amd_core::pm4::type3_header;

constexpr uint32_t kContextBase = 0xA000;   // context registers: dword index 0xA000 + context index
constexpr uint32_t kPreambleBegin = 0x20000000u, kPreambleEnd = 0x30000000u;
constexpr uint32_t kContextControlLoad = 0x80000000u;
constexpr uint32_t kCePartitionBase = 3, kCePartitionSize = 0x8000;

RlcStatus write_csib(AmdNavi1xGc& gc, uint64_t address, uint32_t bytes) {
  if ((address & 3) != 0 || bytes == 0) [[unlikely]] return RlcStatus::kBadArgument;
  const bool ok = gc.write_guarded(reg::gc::kRlcCsibAddrHi, static_cast<uint32_t>(address >> 32)) &&
                  gc.write_guarded(reg::gc::kRlcCsibAddrLo, static_cast<uint32_t>(address) & ~3u) &&
                  gc.write_guarded(reg::gc::kRlcCsibLength, bytes);
  if (!ok) [[unlikely]] return RlcStatus::kGuardedWriteFailed;
  return RlcStatus::kOk;
}

void gating_off(AmdNavi1xGc& gc) {
  gc.write(reg::gc::kRlcCgcgCglsCtrl, 0);
  gc.write(reg::gc::kRlcPgCntl, 0);
}

}  // namespace

void rlc_stop(AmdNavi1xGc& gc) { (void)gc.update(reg::gc::kRlcCntl, reg::gc::kRlcCntl_RlcEnableF32.mask(), 0); }

void rlc_reset(AmdNavi1xGc& gc) {
  const uint32_t bit = reg::gc::kGrbmSoftReset_SoftResetRlc.mask();
  (void)gc.update(reg::gc::kGrbmSoftReset, bit, bit);
  gc.time().delay_us(kRlcWaitUs);
  (void)gc.update(reg::gc::kGrbmSoftReset, bit, 0);
  gc.time().delay_us(kRlcWaitUs);
}

void rlc_start(AmdNavi1xGc& gc, bool gfxoff_used) {
  if (!gfxoff_used) (void)gc.update(reg::gc::kRlcPgCntl, kRlcPgHandshakeDisable, kRlcPgHandshakeDisable);
  const uint32_t enable = reg::gc::kRlcCntl_RlcEnableF32.mask();
  (void)gc.update(reg::gc::kRlcCntl, enable, enable);
  gc.time().delay_us(kRlcWaitUs);
}

RlcStatus rlc_program_csib(AmdNavi1xGc& gc, uint64_t gpu_address, uint32_t bytes) { return write_csib(gc, gpu_address, bytes); }

void rlc_enable_srm(AmdNavi1xGc& gc) {
  const uint32_t bits = reg::gc::kRlcSrmCntl_AutoIncrAddr.mask() | reg::gc::kRlcSrmCntl_SrmEnable.mask();
  (void)gc.update(reg::gc::kRlcSrmCntl, bits, bits);
}

void rlc_set_spm_vmid(AmdNavi1xGc& gc) {
  (void)gc.update(reg::gc::kRlcSpmMcCntl, reg::gc::kRlcSpmMcCntl_RlcSpmVmid.mask(), reg::gc::kRlcSpmMcCntl_RlcSpmVmid.place(kSpmVmid));
}

RlcStatus rlc_wait_autoload(AmdNavi1xGc& gc) {
  const bool done = driver::IRegisterSpace::poll(gc.time(), kAutoloadTimeoutUs, 1, [&] {
    if (gc.read(reg::gc::kCpStat) != 0) return false;
    return reg::gc::kRlcRlcsBootloadStatus_BootloadComplete.take(gc.read(reg::gc::kRlcRlcsBootloadStatus)) == 1;
  });
  if (!done) [[unlikely]] return RlcStatus::kAutoloadTimeout;
  return RlcStatus::kOk;
}

RlcStatus rlc_bring_up_psp(AmdNavi1xGc& gc, uint64_t csib_address, uint32_t csib_bytes) {
  if ((csib_address & 3) != 0 || csib_bytes == 0) [[unlikely]] return RlcStatus::kBadArgument;
  const RlcStatus wait = rlc_wait_autoload(gc);
  if (wait != RlcStatus::kOk) [[unlikely]] return wait;
  const RlcStatus csib = write_csib(gc, csib_address, csib_bytes);
  if (csib != RlcStatus::kOk) [[unlikely]] return csib;
  rlc_set_spm_vmid(gc);
  rlc_enable_srm(gc);
  return RlcStatus::kOk;
}

RlcStatus rlc_bring_up_direct(AmdNavi1xGc& gc, ConstByteView ucode, uint32_t firmware_version, uint64_t csib_address, uint32_t csib_bytes,
                              bool gfxoff_used) {
  if (ucode.size() == 0 || (ucode.size() & 3) != 0) [[unlikely]] return RlcStatus::kBadImage;
  if ((csib_address & 3) != 0 || csib_bytes == 0) [[unlikely]] return RlcStatus::kBadArgument;
  // Step 1.
  RlcStatus status = write_csib(gc, csib_address, csib_bytes);
  if (status != RlcStatus::kOk) [[unlikely]] return status;
  // Step 2.
  rlc_stop(gc);
  gating_off(gc);
  // Step 3.
  gc.write(reg::gc::kRlcGpmUcodeAddr, kRlcGpmLoadAddress);
  for (uint64_t at = 0; at < ucode.size(); at += 4) {
    const uint32_t word = uint32_t{ucode[at]} | uint32_t{ucode[at + 1]} << 8 | uint32_t{ucode[at + 2]} << 16 | uint32_t{ucode[at + 3]} << 24;
    gc.write(reg::gc::kRlcGpmUcodeData, word);
  }
  gc.write(reg::gc::kRlcGpmUcodeAddr, firmware_version);
  // Step 4.
  status = write_csib(gc, csib_address, csib_bytes);
  if (status != RlcStatus::kOk) [[unlikely]] return status;
  rlc_set_spm_vmid(gc);
  rlc_start(gc, gfxoff_used);
  return RlcStatus::kOk;
}

RlcStatus rlc_backdoor_boot(AmdNavi1xGc& gc, uint64_t rlc_g_ucode_address, uint32_t rlc_g_ucode_bytes, uint64_t csib_address, uint32_t csib_bytes,
                            bool gfxoff_used) {
  if (rlc_g_ucode_bytes == 0 || rlc_g_ucode_bytes > reg::gc::kRlcHypBootloadSize_Size.mask() || (csib_address & 3) != 0 || csib_bytes == 0)
      [[unlikely]] {
    return RlcStatus::kBadArgument;
  }
  // Step 4 first, so that an RLC that cannot boot gets no writes.
  const uint32_t vector = gc.read(reg::gc::kRlcHypResetVector);
  const uint32_t exits = reg::gc::kRlcHypResetVector_ColdBootExit.mask() | reg::gc::kRlcHypResetVector_VddgfxExit.mask();
  const bool running = (gc.read(reg::gc::kRlcCntl) & reg::gc::kRlcCntl_RlcEnableF32.mask()) != 0;
  if ((vector & exits) == 0 || running) [[unlikely]] return RlcStatus::kNotBootable;
  // Step 3.
  gc.write(reg::gc::kRlcHypBootloadAddrHi, static_cast<uint32_t>(rlc_g_ucode_address >> 32));
  gc.write(reg::gc::kRlcHypBootloadAddrLo, static_cast<uint32_t>(rlc_g_ucode_address));
  (void)gc.update(reg::gc::kRlcHypBootloadSize, reg::gc::kRlcHypBootloadSize_Size.mask(), rlc_g_ucode_bytes);
  // Step 5.
  rlc_stop(gc);
  gating_off(gc);
  const RlcStatus csib = write_csib(gc, csib_address, csib_bytes);
  if (csib != RlcStatus::kOk) [[unlikely]] return csib;
  rlc_set_spm_vmid(gc);
  rlc_start(gc, gfxoff_used);
  // Step 6.
  return rlc_wait_autoload(gc);
}

uint32_t clear_state_words(bool with_set_base) {
  uint32_t words = 2 + 3;                                              // PREAMBLE_CNTL, CONTEXT_CONTROL
  for (const golden::Extent& extent : golden::kExtents) words += 2 + extent.count;   // SET_CONTEXT_REG per extent
  words += 3 + 2 + 2;                                                  // tile steering, PREAMBLE_CNTL, CLEAR_STATE
  if (with_set_base) words += 4;
  return words;
}

bool clear_state_default(uint32_t context_index, uint32_t* value) {
  *value = 0;
  for (uint32_t e = 0; e < golden::kExtentCount; ++e) {
    const golden::Extent& extent = golden::kExtents[e];
    if (context_index < extent.first_index || context_index - extent.first_index >= extent.count) continue;
    for (const golden::ContextDefault& entry : golden::kClearStateDefaults) {
      if (entry.extent == e && entry.index == context_index) *value = entry.value;
    }
    return true;
  }
  return false;
}

bool write_clear_state(amd_core::AmdCorePm4Writer& writer, uint32_t tile_steering, bool with_set_base) {
  if (!writer.ok() || writer.room() < clear_state_words(with_set_base)) [[unlikely]] {
    writer.refuse();
    return false;
  }
  writer.word(type3_header(p10::preamble_cntl::kOpcode, 0));
  writer.word(kPreambleBegin);
  writer.word(type3_header(p10::context_control::kOpcode, 1));
  writer.word(kContextControlLoad);
  writer.word(kContextControlLoad);
  for (uint32_t e = 0; e < golden::kExtentCount; ++e) {
    const golden::Extent& extent = golden::kExtents[e];
    writer.word(type3_header(p10::set_context_reg::kOpcode, extent.count));
    writer.word(extent.first_dword - kContextBase);
    // The defaults of an extent are sorted by index: walk them alongside the registers.
    uint32_t next = 0;
    while (next < sizeof(golden::kClearStateDefaults) / sizeof(golden::kClearStateDefaults[0]) && golden::kClearStateDefaults[next].extent < e) ++next;
    for (uint32_t i = 0; i < extent.count; ++i) {
      uint32_t value = 0;
      if (next < sizeof(golden::kClearStateDefaults) / sizeof(golden::kClearStateDefaults[0])) {
        const golden::ContextDefault& entry = golden::kClearStateDefaults[next];
        if (entry.extent == e && entry.index == extent.first_index + i) {
          value = entry.value;
          ++next;
        }
      }
      writer.word(value);
    }
  }
  writer.word(type3_header(p10::set_context_reg::kOpcode, 1));
  writer.word(reg::gc::kPaScTileSteeringOverride / 4 - kContextBase);
  writer.word(tile_steering);
  writer.word(type3_header(p10::preamble_cntl::kOpcode, 0));
  writer.word(kPreambleEnd);
  writer.word(type3_header(p10::clear_state::kOpcode, 0));
  writer.word(0);
  if (with_set_base) {
    writer.word(type3_header(p10::set_base::kOpcode, 2));
    writer.word(kCePartitionBase);
    writer.word(kCePartitionSize);
    writer.word(kCePartitionSize);
  }
  return writer.ok();
}

}  // namespace hardware::amd_navi1x
