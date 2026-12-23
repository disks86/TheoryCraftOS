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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRpmh.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

// Section 15.8: the RSCC sequencer microcode (opaque words, section 19) and the PDC sequencer microcode.
constexpr uint32_t kRsccSequencerA650[] = {0xeaaae5a0, 0xe1a1ebab, 0xa2e0a581, 0xecac82e2, 0x0020edad};
constexpr uint32_t kRsccSequencerA6xx[] = {0xa7a506a0, 0xa1e6a6e7, 0xa2e081e1, 0xe9a982e2, 0x0020e8a8};
constexpr uint32_t kPdcSequencer[] = {0xfebea1e1, 0xa5a4a3a2, 0x8382a6e0, 0xbce3e284, 0x002081fc};

// The RPMh command header of every PDC TCS command: bit 16 write, bit 8 response required, length 8 bytes.
constexpr uint32_t kPdcMessageId = 0x10108;
// One TCS has three commands of four dwords each (MSGID, ADDR, DATA, one unused).
constexpr uint32_t kPdcCommandStride = 4;
constexpr uint32_t kPdcEnable = 0x80000001;

// The registers RPMh init writes, for the window checks.
constexpr uint64_t kPdcBytesNeeded = (uint64_t{reg::pdc::kGpuTcs3Cmd0Data} + 2 * kPdcCommandStride + 1) * 4;
constexpr uint64_t kPdcEnableBytesNeeded = (uint64_t{reg::pdc::kGpuSeqStartAddr} + 1) * 4;
constexpr uint64_t kPdcSeqBytesNeeded = sizeof(kPdcSequencer);

struct TcsCommand {
  uint32_t address, data;
};

void write_tcs(AdrenoGmuRegisterMap& map, uint32_t control, uint32_t enable_bank, uint32_t wait_bank, uint32_t cmd0_msgid,
               const TcsCommand (&commands)[3]) {
  map.pdc_write(enable_bank, 7);
  map.pdc_write(wait_bank, 0);
  map.pdc_write(control, 0);
  uint32_t msgid = cmd0_msgid;
  for (const TcsCommand& command : commands) {
    map.pdc_write(msgid, kPdcMessageId);
    map.pdc_write(msgid + 1, command.address);
    map.pdc_write(msgid + 2, command.data);
    msgid += kPdcCommandStride;
  }
}

}  // namespace

PdcAddresses fixed_pdc_addresses(const ChipInfo& chip) {
  PdcAddresses addresses;
  addresses.mx = 0x30010;
  addresses.cx = 0x30000;
  addresses.xo = chip.chip == Chip::A618 || is_a640_family(chip) ? 0x30090u : chip.chip == Chip::A619 ? 0x300a0u : 0x30080u;
  return addresses;
}

VoteStatus command_db_pdc_addresses(IAdrenoGmuCommandDb& db, PdcAddresses* out) {
  PdcAddresses addresses;
  addresses.mx = db.address("mx.lvl");
  addresses.cx = db.address("cx.lvl");
  addresses.xo = db.address("xo.lvl");
  if (addresses.mx == 0 || addresses.cx == 0 || addresses.xo == 0) [[unlikely]] return VoteStatus::NoResource;
  *out = addresses;
  return VoteStatus::Ok;
}

ArrayView<const uint32_t> rscc_sequencer_words(const ChipInfo& chip) {
  if (is_a650_family(chip) || generation(chip) != Generation::A6xx) return ArrayView<const uint32_t>(kRsccSequencerA650);
  return ArrayView<const uint32_t>(kRsccSequencerA6xx);
}

ArrayView<const uint32_t> pdc_sequencer_words() { return ArrayView<const uint32_t>(kPdcSequencer); }

const char* rpmh_status_name(RpmhStatus status) {
  switch (status) {
    case RpmhStatus::Ok: return "ok";
    case RpmhStatus::Skipped: return "skipped";
    case RpmhStatus::NoRscc: return "no RSCC";
    case RpmhStatus::NoPdcSequencer: return "no PDC sequencer window";
    case RpmhStatus::WindowTooSmall: return "PDC window too small";
    case RpmhStatus::NoResource: return "cmd-db lacks mx.lvl, cx.lvl or xo.lvl";
    case RpmhStatus::Timeout: return "timeout";
  }
  return "?";
}

RpmhStatus AdrenoGmuRpmh::init(AdrenoGmuRegisterMap& map, const ChipInfo& chip, IAdrenoGmuCommandDb* db) {
  if (generation(chip) == Generation::A8xx || !map.has_pdc()) return RpmhStatus::Skipped;
  if (!map.has_rscc()) [[unlikely]] return RpmhStatus::NoRscc;
  const bool program_pdc = host_programs_pdc(chip);
  if (program_pdc && !map.has_pdc_seq()) [[unlikely]] return RpmhStatus::NoPdcSequencer;
  if (map.pdc_bytes() < (program_pdc ? kPdcBytesNeeded : kPdcEnableBytesNeeded)) [[unlikely]] return RpmhStatus::WindowTooSmall;
  if (program_pdc && map.pdc_seq_bytes() < kPdcSeqBytesNeeded) [[unlikely]] return RpmhStatus::WindowTooSmall;
  PdcAddresses addresses = fixed_pdc_addresses(chip);
  if (program_pdc && db && command_db_pdc_addresses(*db, &addresses) != VoteStatus::Ok) [[unlikely]] return RpmhStatus::NoResource;

  using namespace reg::rscc;
  const bool a740 = has_a740_rscc_sequencer(chip);
  map.rscc_write(kGpuRsccRscStatus0Drv0, 1u << 24);   // disables "SDE" clock gating (KGSL's name)
  map.rscc_write(kRsccPdcSlaveIdDrv0, 1);
  map.rscc_write(kRsccHiddenTcsCmd0Data, 0);
  map.rscc_write(kRsccHiddenTcsCmd0Addr, 0);
  map.rscc_write(kRsccHiddenTcsCmd0Data + 2, 0);
  map.rscc_write(kRsccHiddenTcsCmd0Addr + 2, 0);
  map.rscc_write(kRsccHiddenTcsCmd0Data + 4, a740 ? 0x80000021u : 0x80000000u);
  map.rscc_write(kRsccHiddenTcsCmd0Addr + 4, 0);
  map.rscc_write(kRsccOverrideStartAddr, 0);
  map.rscc_write(kRsccPdcSeqStartAddr, 0x4520);
  map.rscc_write(kRsccPdcMatchValueLo, 0x4510);
  map.rscc_write(kRsccPdcMatchValueHi, 0x4514);
  uint32_t seq = a740 ? kRsccSeqMem0Drv0A740 : kRsccSeqMem0Drv0;
  for (uint32_t word : rscc_sequencer_words(chip)) map.rscc_write(seq++, word);

  if (program_pdc) {
    uint32_t mem = reg::pdc_seq::kMem0;
    for (uint32_t word : pdc_sequencer_words()) map.pdc_seq_write(mem++, word);
    using namespace reg::pdc;
    // TCS1 (the sleep vote: MX 1, CX 0, XO 0) and TCS3 (the wake vote: MX 2, CX 2 or 3, XO 3); see section 15.8.
    const TcsCommand sleep[3] = {{addresses.mx, 1}, {addresses.cx, 0}, {addresses.xo, 0}};
    const bool cx_two = chip.chip == Chip::A618 || chip.chip == Chip::A619 || is_a650_family(chip);
    const TcsCommand wake[3] = {{addresses.mx, 2}, {addresses.cx, cx_two ? 2u : 3u}, {addresses.xo, 3}};
    write_tcs(map, kGpuTcs1Control, kGpuTcs1CmdEnableBank, kGpuTcs1CmdWaitForCmplBank, kGpuTcs1Cmd0Msgid, sleep);
    write_tcs(map, kGpuTcs3Control, kGpuTcs3CmdEnableBank, kGpuTcs3CmdWaitForCmplBank, kGpuTcs3Cmd0Msgid, wake);
  }
  map.pdc_write(reg::pdc::kGpuSeqStartAddr, 0);
  map.pdc_write(reg::pdc::kGpuEnablePdc, kPdcEnable);
  device_write_barrier();
  asleep_ = false;   // after probe the RSC is taken to be awake: the first start does nothing
  return RpmhStatus::Ok;
}

RpmhStatus AdrenoGmuRpmh::start(AdrenoGmuRegisterMap& map, driver::ITimeSource& time) {
  if (!asleep_) return RpmhStatus::Ok;
  asleep_ = false;
  map.gmu_write(reg::gmu::kGmuRsccControlReq, 0x2);
  bool ok = map.gmu_poll(reg::gmu::kGmuRsccControlAck, 0x2, 0x2, time, kTimeoutUs, kPollUs);
  if (ok) ok = map.rscc_poll(reg::rscc::kRsccSeqBusyDrv0, 0xffffffffu, 0, time, kTimeoutUs, kPollUs);
  map.gmu_write(reg::gmu::kGmuRsccControlReq, 0);
  if (!ok) [[unlikely]] return RpmhStatus::Timeout;
  return RpmhStatus::Ok;
}

RpmhStatus AdrenoGmuRpmh::stop(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time) {
  if (!firmware_started_) return RpmhStatus::Ok;
  firmware_started_ = false;
  saved_log_write_index_ = map.gmu_read(map.set().log_write_index);
  map.gmu_write(reg::gmu::kGmuRsccControlReq, 0x1);
  const uint32_t bit = 1u << rsc_stop_status_bit(chip);
  const bool ok = map.rscc_poll(reg::rscc::kGpuRsccRscStatus0Drv0, bit, bit, time, kTimeoutUs, kPollUs);
  map.gmu_write(reg::gmu::kGmuRsccControlReq, 0);
  asleep_ = true;
  if (!ok) [[unlikely]] return RpmhStatus::Timeout;
  return RpmhStatus::Ok;
}

RpmhStatus AdrenoGmuRpmh::wait_tcs_idle(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time, uint32_t* first_busy) {
  using namespace reg::rscc;
  static constexpr uint32_t kStatus[] = {kRsccTcs0Drv0Status, kRsccTcs1Drv0Status, kRsccTcs2Drv0Status, kRsccTcs3Drv0Status,
                                         kRsccTcs4Drv0Status, kRsccTcs5Drv0Status, kRsccTcs6Drv0Status, kRsccTcs7Drv0Status,
                                         kRsccTcs8Drv0Status, kRsccTcs9Drv0Status};
  const bool extended = has_extended_rscc_tcs(chip);
  const uint32_t count = extended ? 10 : 4;
  const uint32_t shift = extended ? 4 : 0;
  RpmhStatus status = RpmhStatus::Ok;
  for (uint32_t tcs = 0; tcs < count; ++tcs) {
    const uint64_t timeout = tcs == 3 || tcs == 7 || tcs == 9 ? kShortTimeoutUs : kTimeoutUs;
    if (map.rscc_poll(kStatus[tcs] + shift, 1, 1, time, timeout, kPollUs)) continue;
    if (status == RpmhStatus::Ok && first_busy) *first_busy = tcs;
    status = RpmhStatus::Timeout;
  }
  return status;
}

}  // namespace hardware::adreno_gmu
