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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxGpmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a5xx {

using driver::IRegisterSpace;

namespace {
void w(IRegisterSpace& gpu, uint32_t reg, uint32_t value) { gpu.write32(reg::byte(reg), value); }
}  // namespace

const char* gpmu_image_error_name(GpmuImageError error) {
  switch (error) {
    case GpmuImageError::None: return "ok";
    case GpmuImageError::TooShort: return "too short";
    case GpmuImageError::BadCount: return "bad dword count";
    case GpmuImageError::NotGpmu: return "not a GPMU image";
    case GpmuImageError::BadHeader: return "bad header length";
    case GpmuImageError::TooLarge: return "larger than the instruction RAM";
  }
  return "unknown";
}

bool GpmuFirmware::parse(ConstByteView file) {
  microcode_ = ConstByteView();
  if (file.size() < 8 || (file.size() & 3) != 0) [[unlikely]] {
    error_ = GpmuImageError::TooShort;
    return false;
  }
  const uint64_t file_dwords = file.size() / 4;
  ByteReader reader(file);
  const uint32_t count = reader.le32();
  const uint32_t image_id = reader.le32();
  if (!reader.ok() || count < 2 || count >= file_dwords) [[unlikely]] {
    error_ = GpmuImageError::BadCount;
    return false;
  }
  if (image_id != kGpmuImageId) [[unlikely]] {
    error_ = GpmuImageError::NotGpmu;
    return false;
  }
  // count >= 2 and count < file_dwords, so g[2] exists (file_dwords >= 3).
  const uint32_t header = reader.le32();
  if (!reader.ok() || header > count - 2) [[unlikely]] {
    error_ = GpmuImageError::BadHeader;
    return false;
  }
  const uint32_t dwords = count - header - 2;
  if (dwords == 0) [[unlikely]] {
    error_ = GpmuImageError::BadHeader;
    return false;
  }
  if (dwords > kGpmuInstructionRamDwords) [[unlikely]] {
    error_ = GpmuImageError::TooLarge;
    return false;
  }
  // The microcode starts at g[3 + H] and ends at g[count], inside the file because count < file_dwords.
  ConstByteView code;
  if (!file.try_subview((uint64_t{3} + header) * 4, uint64_t{dwords} * 4, &code)) [[unlikely]] {
    error_ = GpmuImageError::BadHeader;
    return false;
  }
  microcode_ = code;
  error_ = GpmuImageError::None;
  return true;
}

uint32_t build_gpmu_load_ib(const GpmuFirmware& firmware, ByteView out) {
  const uint32_t dwords = firmware.microcode_dwords();
  if (dwords == 0 || out.size() < gpmu_ib_bytes(dwords)) [[unlikely]] return 0;
  ByteWriter writer(out);
  ByteReader code(firmware.microcode());
  uint32_t written = 0;
  for (uint32_t offset = 0; offset < dwords; offset += kGpmuChunkDwords) {
    const uint32_t chunk = dwords - offset < kGpmuChunkDwords ? dwords - offset : kGpmuChunkDwords;
    writer.le32(adreno_cs::pkt4(reg::kGpmuInstRamBase + offset, chunk));
    for (uint32_t i = 0; i < chunk; ++i) writer.le32(code.le32());
    written += chunk + 1;
  }
  if (!writer.ok() || !code.ok()) [[unlikely]] return 0;
  return written;
}

void write_gpmu_load_stream(adreno_cs::StreamWriter& out, uint64_t ib_address, uint32_t ib_dwords) {
  out.set_protected_mode(false);
  out.indirect_buffer_with(op::kCpIndirectBufferPfe, ib_address, ib_dwords);
  out.set_protected_mode(true);
}

bool write_agc_message(IRegisterSpace& gpu, const ChipInfo& chip, const AgcParams& params) {
  const bool a540 = chip.kind == ChipKind::A540;
  if (chip.kind != ChipKind::A530 && !a540) [[unlikely]] return false;
  w(gpu, agc::kMsgState, a540 ? agc::kStateA540 : agc::kStateA530);
  w(gpu, agc::kMsgCommand, agc::kPowerConfigProductionId);
  w(gpu, agc::kMsgPayload + 0, agc::kMaxPower);
  w(gpu, agc::kMsgPayload + 1, 1);   // one voltage level follows
  w(gpu, agc::kMsgPayload + 2, params.fast_rate_millivolts);
  w(gpu, agc::kMsgPayload + 3, params.fast_rate_mhz);
  if (a540) {
    w(gpu, agc::kMsgPayload + agc::kA540LmConfigIndex, a540_lm_config(params.chip_id));
    w(gpu, agc::kMsgPayload + agc::kA540LevelConfigIndex, agc::kLevelConfig);
  }
  w(gpu, agc::kMsgPayloadSize, a540 ? agc::kPayloadSizeA540 : agc::kPayloadSizeA530);
  w(gpu, agc::kInitMsgMagic, agc::kMagic);
  return true;
}

static_assert(agc::kInitMsgMagic == reg::kGpmuDataRamBase + 5);

const char* gpmu_status_name(GpmuStatus status) {
  switch (status) {
    case GpmuStatus::Running: return "running";
    case GpmuStatus::NotStarted: return "not started";
    case GpmuStatus::LoadFailed: return "microcode load failed";
    case GpmuStatus::NotGpmuChip: return "no GPMU";
  }
  return "unknown";
}

GpmuResult gpmu_power_init(IRegisterSpace& gpu, const ChipInfo& chip, const AgcParams& agc_params, const GpmuLoad& load, IGpmuRing& ring,
                           driver::ITimeSource& time) {
  GpmuResult result;
  const bool a530 = chip.kind == ChipKind::A530;
  if (!a530 && chip.kind != ChipKind::A540) [[unlikely]] return result;

  // Step 1: limits management.
  if (a530) {
    for (const RegisterValue& entry : kA530LmSequence) w(gpu, entry.reg, entry.value);
    w(gpu, reg::kGpmuTempSensorId, 0x60007);
    w(gpu, reg::kGpmuDeltaTempThreshold, 1);
    w(gpu, reg::kGpmuTempSensorConfig, 1);
    w(gpu, reg::kGpmuGpmuVoltage, kGpmuVoltageLevel0);
    w(gpu, reg::kGpmuBaseLeakage, 0x4E001A);
    w(gpu, reg::kGpmuGpmuPwrThreshold, kGpmuPowerThreshold);
    w(gpu, reg::kGpmuBecEnable, 0x10001FFF);
    w(gpu, reg::kGdpmConfig1, 0x00201FF1);
    w(gpu, reg::kGpmuBecEnable, 0x10001FFF);   // the last two once more
    w(gpu, reg::kGdpmConfig1, 0x00201FF1);
  } else {
    w(gpu, reg::kGpmuGpmuVoltage, kGpmuVoltageLevel0);
    w(gpu, reg::kGpmuGpmuPwrThreshold, kGpmuPowerThreshold);
  }
  (void)write_agc_message(gpu, chip, agc_params);   // (true: the chip was checked above)

  // Step 2: power collapse.
  w(gpu, reg::kGpmuPwrColInterFrameCtrl, 0x7F);
  w(gpu, reg::kGpmuPwrColBinningCtrl, 0);
  w(gpu, reg::kGpmuPwrColInterFrameHyst, 0xA0080);
  w(gpu, reg::kGpmuPwrColStaggerDelay, 0x600040);

  result.status = GpmuStatus::NotStarted;
  if (load.ib_address != 0 && load.ib_dwords != 0) {
    // Step 3: the microcode through the ring.
    if (!ring.run_gpmu_load(load.ib_address, load.ib_dwords)) [[unlikely]] {
      result.status = GpmuStatus::LoadFailed;
      return result;
    }
    if (a530) w(gpu, reg::kGpmuWfiConfig, 0x4014);   // step 4
    w(gpu, reg::kGpmuCm3Sysreset, 0);                 // step 5
    // Step 6: a timeout is not fatal (no advanced power collapse).
    if (gpu.poll32(reg::byte(reg::kGpmuGeneral0), 0xFFFFFFFF, kGpmuRunning, time, kGpmuStartTimeoutUs, kGpmuStartPollUs)) result.status = GpmuStatus::Running;
    if (!a530) result.firmware_error = gpu.read32(reg::byte(reg::kGpmuGeneral1));
  }

  // Step 7: A530 enables limits management.
  if (a530) {
    w(gpu, reg::kGdpmIntMask, 0);
    w(gpu, reg::kGdpmIntEn, 0x0A);
    w(gpu, reg::kGpmuGpmuVoltageIntrEnMask, 1);
    w(gpu, reg::kGpmuTempThresholdIntrEnMask, 0x50000);
    w(gpu, reg::kGpmuThrottleUnmaskForceCtrl, 0x30000);
    w(gpu, reg::kGpmuClockThrottleCtrl, 0x011);
  }
  return result;
}

}  // namespace hardware::adreno_a5xx
