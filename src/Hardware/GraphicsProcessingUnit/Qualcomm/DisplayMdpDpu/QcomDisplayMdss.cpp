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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdss.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

struct SocUbwc {
  const char* soc;
  UbwcConfig config;
};

// The SoC UBWC table: docs/Hardware/Qualcomm/AdrenoA6xx.Tables.md section 4 (A6xx SoCs), AdrenoA7xx.md 9.4 (SM8450, SM8550, SM8650,
// X1E80100, X1P42100, eliza) and AdrenoA8xx.md (SM8750, Kaanapali). Glymur and Milos are missing: the documents do not give their
// highest bank bit (status file, open gaps).
constexpr SocUbwc kSocUbwc[] = {
    {"qcm2290", {ubwc::kNone, 15, false, false}},  {"qcm6490", {ubwc::k3p1, 14, false, false}},
    {"qcs8300", {ubwc::k4p0, 16, false, false}},   {"sa8155p", {ubwc::k3p0, 15, false, false}},
    {"sa8540p", {ubwc::k4p0, 16, false, false}},   {"sa8775p", {ubwc::k4p0, 13, true, false}},
    {"sar2130p", {ubwc::k3p1, 13, false, false}},  {"sc7180", {ubwc::k2p0, 14, false, false}},
    {"sc7280", {ubwc::k3p1, 14, false, false}},    {"sc8180x", {ubwc::k3p1, 16, false, false}},
    {"sc8280xp", {ubwc::k4p0, 16, false, false}},  {"sdm670", {ubwc::k2p0, 14, false, false}},
    {"sdm845", {ubwc::k2p0, 15, false, false}},    {"shikra", {ubwc::kNone, 15, false, false}},
    {"sm4250", {ubwc::k1p0, 14, false, false}},    {"sm6115", {ubwc::k1p0, 14, false, false}},
    {"sm6125", {ubwc::k1p0, 14, false, false}},    {"sm6150", {ubwc::k2p0, 14, false, false}},
    {"sm6350", {ubwc::k2p0, 14, false, false}},    {"sm6375", {ubwc::k2p0, 14, false, false}},
    {"sm7125", {ubwc::k2p0, 14, false, false}},    {"sm7150", {ubwc::k2p0, 14, false, false}},
    {"sm7225", {ubwc::k2p0, 14, false, false}},    {"sm7325", {ubwc::k3p1, 14, false, false}},
    {"sm8150", {ubwc::k3p0, 15, false, false}},    {"sm8250", {ubwc::k4p0, 16, false, false}},
    {"sm8350", {ubwc::k4p0, 16, false, false}},    {"sm8450", {ubwc::k4p0, 16, false, false}},
    {"sm8550", {ubwc::k4p0, 16, false, false}},    {"sm8650", {ubwc::k4p0, 16, false, false}},
    {"x1e80100", {ubwc::k4p0, 16, false, false}},  {"x1p42100", {ubwc::k4p0, 16, false, false}},
    {"eliza", {ubwc::k5p0, 15, false, false}},     {"sm8750", {ubwc::k5p0, 16, false, false}},
    {"kaanapali", {ubwc::k6p0, 16, false, false}},
};

}  // namespace

DisplayGeneration identify_generation(uint32_t raw) {
  if (raw == kDeadRead || raw == 0) [[unlikely]] return DisplayGeneration::Unknown;
  const HwVersion version = decode_hw_version(raw);
  if (version.minor <= 0xff && find_catalog(version.major, static_cast<uint8_t>(version.minor)) != nullptr) return DisplayGeneration::Dpu;
  if (version.major == 1) return DisplayGeneration::Mdp5;
  return DisplayGeneration::Unknown;
}

bool ubwc_config_for_soc(StringView soc, UbwcConfig* out) {
  for (const SocUbwc& entry : kSocUbwc) {
    if (soc.equals_ignore_case(StringView(entry.soc))) {
      *out = entry.config;
      return true;
    }
  }
  return false;   // (an unknown SoC is a normal answer: the caller looks elsewhere)
}

UbwcStatus compute_ubwc_registers(uint32_t raw, const UbwcConfig& config, UbwcRegisters* out) {
  *out = UbwcRegisters{false, false, 0, 0, 0};
  if (raw == kDeadRead) [[unlikely]] return UbwcStatus::DeviceGone;
  if (!hw_version_at_least(raw, 4, 0)) return UbwcStatus::NotWritten;
  if (config.highest_bank_bit < 13 || config.highest_bank_bit > 13 + 7) [[unlikely]] return UbwcStatus::BadHighestBankBit;

  const uint32_t swizzle = ubwc_swizzle(config);
  const uint32_t hbb = uint32_t{config.highest_bank_bit} - 13;
  const uint32_t min_acc = config.version == ubwc::k1p0 ? 1u : 0u;   // 64-byte minimum access only for UBWC 1.0
  const uint32_t macrotile = config.version >= ubwc::k3p1 ? mdss_reg::kMacrotileModeBit : 0u;
  uint32_t value = (hbb << mdss_reg::kHighestBankBitShift) | (min_acc << mdss_reg::kMinAccLenShift);
  if (!hw_version_at_least(raw, 5, 0)) {
    value |= swizzle & 1;                                                         // 4.x
  } else if (!hw_version_at_least(raw, 6, 0)) {
    value |= (swizzle & 1) | macrotile | (config.version >= ubwc::k3p0 ? mdss_reg::kAmsbcBit : 0u);   // 5.x
  } else {
    value |= swizzle | mdss_reg::kBankSpreadBit | macrotile;                      // 6.0 and later
    out->write_ctrl = true;
    out->ctrl_2 = ubwc_version_tag(config.version);
    out->prediction_mode = config.version >= ubwc::k4p0 ? 1u : 0u;
  }
  out->write_static = true;
  out->ubwc_static = value;
  return UbwcStatus::Ok;
}

UbwcStatus Mdss::program_ubwc(const UbwcConfig& config) {
  UbwcRegisters values;
  const UbwcStatus status = compute_ubwc_registers(read_hw_version(), config, &values);
  if (status != UbwcStatus::Ok) return status;
  regs_.write32(mdss_reg::kUbwcStatic, values.ubwc_static);
  if (values.write_ctrl) {
    regs_.write32(mdss_reg::kUbwcCtrl2, values.ctrl_2);
    regs_.write32(mdss_reg::kUbwcPredictionMode, values.prediction_mode);
  }
  return UbwcStatus::Ok;
}

uint32_t Mdss::dispatch(MdssChildHandler handler, void* context) {
  const uint32_t raw = regs_.read32(mdss_reg::kHwIntrStatus);
  if (raw == kDeadRead) [[unlikely]] return 0;   // not a storm of every child: the wrapper is gone
  const uint32_t status = raw & kMdssChildMask;
  uint32_t pending = status;
  while (pending != 0) {
    const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(pending));
    pending &= pending - 1;
    handler(context, static_cast<MdssChild>(bit));
  }
  return status;
}

}  // namespace hardware::qcom_display
