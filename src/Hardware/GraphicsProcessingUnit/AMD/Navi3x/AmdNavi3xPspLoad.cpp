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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspLoad.hpp"

namespace hardware::amd_navi3x {

namespace {

struct Builder {
  PspPlan& plan;
  bool overflow = false;
  void add(UcodeId id, ConstByteView bytes) {
    if (bytes.empty()) return;
    if (plan.count >= kMaxPspImages) [[unlikely]] {
      overflow = true;
      return;
    }
    plan.images[plan.count].id = id;
    plan.images[plan.count].bytes = bytes;
    ++plan.count;
  }
};

constexpr UcodeId kMecStacks[] = {UcodeId::CpRs64MecP0Stack, UcodeId::CpRs64MecP1Stack, UcodeId::CpRs64MecP2Stack,
                                  UcodeId::CpRs64MecP3Stack};
constexpr UcodeId kOtherSdma[] = {UcodeId::Sdma1, UcodeId::Sdma2, UcodeId::Sdma3, UcodeId::Sdma4, UcodeId::Sdma5, UcodeId::Sdma6,
                                  UcodeId::Sdma7};
constexpr UcodeId kTapDelays[] = {UcodeId::Se0TapDelays, UcodeId::Se1TapDelays, UcodeId::Se2TapDelays, UcodeId::Se3TapDelays};

// F32 PFP / ME: the payload without the jump table at its end; MEC: the code before the jump table (FirmwarePspSmu.md 8.6.1).
[[nodiscard]] bool f32_code(const amd_fw::GfxV1& image, bool mec, ConstByteView* out) {
  const uint64_t jt_bytes = uint64_t{image.jt_size} * 4;
  const uint64_t jt_start = uint64_t{image.jt_offset} * 4;
  if (jt_bytes > image.payload.size()) [[unlikely]] return false;
  const uint64_t bytes = mec ? jt_start : image.payload.size() - jt_bytes;
  if (bytes > image.payload.size()) [[unlikely]] return false;
  *out = image.payload.first(bytes);
  return true;
}

}  // namespace

const char* psp_plan_error_name(PspPlanError error) {
  switch (error) {
    case PspPlanError::kNone: return "none";
    case PspPlanError::kMissingImage: return "missing image";
    case PspPlanError::kBadImage: return "bad image";
    case PspPlanError::kTooMany: return "too many images";
    case PspPlanError::kLayout: return "layout overflow";
    case PspPlanError::kBufferTooSmall: return "buffer too small";
  }
  return "?";
}

const PspImage* PspPlan::find(UcodeId id) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (images[i].id == id) return &images[i];
  }
  return nullptr;
}

PspPlanError plan_psp_images(const Gc11Firmware& fw, const ChipInfo& chip, PspPlan* out) {
  *out = PspPlan();
  Builder b{*out};
  if (fw.cp == CpArchitecture::kRs64) {
    if (fw.pfp.ucode.empty() || fw.me.ucode.empty() || fw.mec.ucode.empty()) [[unlikely]] return PspPlanError::kMissingImage;
    b.add(UcodeId::CpRs64Pfp, fw.pfp.ucode);
    b.add(UcodeId::CpRs64PfpP0Stack, fw.pfp.data);
    b.add(UcodeId::CpRs64PfpP1Stack, fw.pfp.data);
    b.add(UcodeId::CpRs64Me, fw.me.ucode);
    b.add(UcodeId::CpRs64MeP0Stack, fw.me.data);
    b.add(UcodeId::CpRs64MeP1Stack, fw.me.data);
    b.add(UcodeId::CpRs64Mec, fw.mec.ucode);
    for (UcodeId stack : kMecStacks) b.add(stack, fw.mec.data);
  } else {
    ConstByteView pfp, me, mec;
    if (!f32_code(fw.pfp_f32, false, &pfp) || !f32_code(fw.me_f32, false, &me) || !f32_code(fw.mec_f32, true, &mec)) [[unlikely]] {
      return PspPlanError::kBadImage;
    }
    if (pfp.empty() || me.empty() || mec.empty()) [[unlikely]] return PspPlanError::kMissingImage;
    b.add(UcodeId::CpPfp, pfp);
    b.add(UcodeId::CpMe, me);
    b.add(UcodeId::CpMec1, mec);
    b.add(UcodeId::CpMec1Jt, fw.mec_f32.jump_table);
  }
  if (fw.mes_scheduler.ucode.empty()) [[unlikely]] return PspPlanError::kMissingImage;
  b.add(UcodeId::CpMes, fw.mes_scheduler.ucode);
  b.add(UcodeId::CpMesData, fw.mes_scheduler.data);
  if (fw.has_mes_kiq) {
    if (fw.mes_kiq.ucode.empty()) [[unlikely]] return PspPlanError::kMissingImage;
    b.add(UcodeId::CpMes1, fw.mes_kiq.ucode);
    b.add(UcodeId::CpMes1Data, fw.mes_kiq.data);
  }

  const RlcV2& rlc = fw.rlc;
  if (rlc.rlc_g.empty()) [[unlikely]] return PspPlanError::kMissingImage;
  b.add(UcodeId::RlcG, rlc.rlc_g);
  b.add(UcodeId::RlcRestoreListCntl, rlc.restore_list_cntl.bytes);
  b.add(UcodeId::RlcRestoreListGpmMem, rlc.restore_list_gpm.bytes);
  b.add(UcodeId::RlcRestoreListSrmMem, rlc.restore_list_srm.bytes);
  b.add(UcodeId::RlcIram, rlc.iram);
  b.add(UcodeId::RlcDram, rlc.dram);
  b.add(UcodeId::RlcP, rlc.rlcp.bytes);
  b.add(UcodeId::RlcV, rlc.rlcv.bytes);
  b.add(UcodeId::GlobalTapDelays, rlc.global_tap_delays);
  for (uint32_t se = 0; se < 4; ++se) b.add(kTapDelays[se], rlc.se_tap_delays[se]);

  if (fw.has_imu) {
    if (fw.imu.iram.empty() || fw.imu.dram.empty()) [[unlikely]] return PspPlanError::kMissingImage;
    b.add(UcodeId::ImuI, fw.imu.iram);
    b.add(UcodeId::ImuD, fw.imu.dram);
  } else if (!imu_file_optional(chip, true)) [[unlikely]] {
    return PspPlanError::kMissingImage;
  }

  if (fw.sdma.context_thread.empty() || fw.sdma.control_thread.empty()) [[unlikely]] return PspPlanError::kMissingImage;
  b.add(UcodeId::SdmaUcodeTh0, fw.sdma.context_thread);
  b.add(UcodeId::SdmaUcodeTh1, fw.sdma.control_thread);
  if (b.overflow) [[unlikely]] return PspPlanError::kTooMany;

  amd_fw::FirmwareBufferLayout layout;
  for (uint32_t i = 0; i < out->count; ++i) {
    const uint64_t size = out->images[i].bytes.size();
    if (size > 0xFFFFFFFFu) [[unlikely]] return PspPlanError::kLayout;
    if (layout.add(static_cast<uint32_t>(size), &out->placement[i]) != amd_fw::LayoutError::None) [[unlikely]] return PspPlanError::kLayout;
  }
  out->buffer_bytes = layout.total_bytes();
  return PspPlanError::kNone;
}

PspPlanError fill_psp_buffer(const PspPlan& plan, ByteView buffer, uint64_t gpu_address, ArrayView<amd_fw::PspUcode> out) {
  if (buffer.size() < plan.buffer_bytes || out.size() < plan.count) [[unlikely]] return PspPlanError::kBufferTooSmall;
  if (gpu_address > ~uint64_t{0} - plan.buffer_bytes) [[unlikely]] return PspPlanError::kLayout;
  buffer.first(plan.buffer_bytes).fill(0);
  for (uint32_t i = 0; i < plan.count; ++i) {
    const amd_fw::FirmwareBufferLayout::Placement& place = plan.placement[i];
    ByteView slot;
    if (!buffer.try_subview(place.offset, place.bytes, &slot)) [[unlikely]] return PspPlanError::kBufferTooSmall;
    if (!slot.copy_from(plan.images[i].bytes)) [[unlikely]] return PspPlanError::kBufferTooSmall;
    out[i].id = plan.images[i].id;
    out[i].gpu_address = gpu_address + place.offset;
    out[i].size = place.bytes;
  }
  return PspPlanError::kNone;
}

amd_fw::PspLoadOptions psp_load_options(const ChipInfo& chip, const PspLoadContext& context) {
  amd_fw::PspLoadOptions options;
  options.apu = chip.apu;
  options.in_reset = context.in_reset;
  options.resume = context.resume;
  options.ras_enabled = context.ras_enabled;
  options.display_hardware = context.display_hardware;
  options.memory_training = context.memory_training && !chip.apu;
  // The SDMA image of instance 0 (TH0 / TH1) serves both engines: no SDMA1..7 image is ever planned, and none is to be loaded.
  for (UcodeId id : kOtherSdma) options.skip.set(id);
  if (!context.has_imu && imu_file_optional(chip, true)) {
    options.skip.set(UcodeId::ImuI);
    options.skip.set(UcodeId::ImuD);
  }
  // RAS starts only with RAS on; HDCP and DTM only with display hardware.
  uint8_t tas = amd_fw::ta_bit(amd_fw::TaImage::Rap) | amd_fw::ta_bit(amd_fw::TaImage::SecureDisplay);
  if (context.ras_enabled) tas |= amd_fw::ta_bit(amd_fw::TaImage::Ras);
  if (context.display_hardware) tas |= amd_fw::ta_bit(amd_fw::TaImage::Hdcp) | amd_fw::ta_bit(amd_fw::TaImage::Dtm);
  options.tas = tas;
  return options;
}

}  // namespace hardware::amd_navi3x
