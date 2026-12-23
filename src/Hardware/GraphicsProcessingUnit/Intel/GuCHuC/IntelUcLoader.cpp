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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLoader.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_uc {

namespace {
// The failure values of 7.4 step 6, as bitmaps indexed by the value (both fields are at most 8 bits).
struct ValueSet {
  uint64_t bits[4] = {};
  template <uint32_t N>
  constexpr explicit ValueSet(const uint8_t (&values)[N]) {
    for (uint8_t v : values) bits[v >> 6] |= uint64_t{1} << (v & 63);
  }
  constexpr bool contains(uint8_t v) const { return (bits[v >> 6] >> (v & 63)) & 1; }
};
constexpr uint8_t kUkernelFailureList[] = {0x02, 0x03, 0x04, 0x07, 0x08, 0x60, 0x70, 0x71, 0x73, 0x74, 0x75, 0x76};
constexpr uint8_t kBootRomFailureList[] = {0x13, 0x2B, 0x50, 0x73, 0x74, 0x75, 0x77, 0x79, 0x7A, 0x7E};
constexpr ValueSet kUkernelFailures{kUkernelFailureList};
constexpr ValueSet kBootRomFailures{kBootRomFailureList};

constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }
}  // namespace

const char* uc_load_error_name(UcLoadError error) {
  switch (error) {
    case UcLoadError::None: return "ok";
    case UcLoadError::ResetTimeout: return "GuC reset timed out";
    case UcLoadError::NotInReset: return "GuC not in reset after GDRST";
    case UcLoadError::DmaTimeout: return "firmware DMA timed out";
    case UcLoadError::BootFailed: return "GuC boot failed";
    case UcLoadError::BootTimeout: return "GuC boot timed out";
    case UcLoadError::BadImage: return "firmware image not loadable";
  }
  return "unknown";
}

UcGucStatus uc_decode_guc_status(uint32_t value) {
  UcGucStatus s;
  s.raw = value;
  s.ukernel = static_cast<uint8_t>(reg::kGucStatus_Ukernel.take(value));
  s.bootrom = static_cast<uint8_t>(reg::kGucStatus_Bootrom.take(value));
  s.auth = static_cast<uint8_t>(reg::kGucStatus_AuthStatus.take(value));
  s.mia = static_cast<uint8_t>(reg::kGucStatus_Mia.take(value));
  s.in_reset = reg::kGucStatus_MiaInReset.take(value) != 0;
  return s;
}
bool uc_ukernel_is_failure(uint8_t ukernel) { return kUkernelFailures.contains(ukernel); }
bool uc_bootrom_is_failure(uint8_t bootrom) { return kBootRomFailures.contains(bootrom); }

uint32_t UcLoader::shim_control_value() const {
  uint32_t value = kShimControlBase;
  if (platform_.graphics_ip < 1250) value |= kShimControlPre1250;   // (xe's bound; i915's 12.55 makes no difference on the platforms it alone drives)
  if (uc_is_xe2_or_pvc(platform_)) value = (value & ~reg::kGucShimControl_MocsIndex.mask()) | reg::kGucShimControl_MocsIndex.place(platform_.uc_mocs_index);
  return value;
}

UcLoadError UcLoader::reset_guc() {
  // Wa_14025883347: a GuC that is running a valid image first stops its idle flow and finishes saving its SRAM. These are waits, not
  // conditions: the reset follows either way.
  if (uc_wa_14025883347(platform_)) {
    const UcGucStatus before = uc_decode_guc_status(gt_.read32(reg::kGucStatus));
    if (!before.in_reset && reg::kBootHashChk_UkernelValid.take(gt_.read32(reg::kBootHashChk)) != 0) {
      gt_.set_bits32(reg::kGucMaxIdleCount, reg::kGucMaxIdleCount_IdleFlowDisable.mask());
      (void)gt_.poll32(reg::kGucStatus, reg::kGucStatus_Ukernel.mask(), reg::kGucStatus_Ukernel.place(kUkernelReady), time_, kIdleFlowReadyTimeoutUs, 100);
      (void)gt_.poll32(reg::kGucSramStatus, reg::kGucSramStatus_SramHandling.mask(), 0, time_, kSramIdleTimeoutUs, 10);
    }
  }
  const uint32_t bit = gdrst_guc_bit();
  gt_.write32(reg::kGdrst, bit);
  if (!gt_.poll32(reg::kGdrst, bit, 0, time_, kGucResetTimeoutUs, 10)) [[unlikely]] return UcLoadError::ResetTimeout;
  if (!uc_decode_guc_status(gt_.read32(reg::kGucStatus)).in_reset) [[unlikely]] return UcLoadError::NotInReset;
  return UcLoadError::None;
}

void UcLoader::write_boot_params(const uint32_t (&params)[kBootParamCount]) {
  gt_.write32(reg::kSoftScratch(0), 0);
  for (uint32_t i = 0; i < kBootParamCount; ++i) gt_.write32(reg::kSoftScratch(1 + i), params[i]);
}

void UcLoader::prepare_shim() {
  gt_.write32(reg::kGucShimControl, shim_control_value());
  gt_.write32(uc_is_gen9_lp(platform_) ? kGtPmConfigGen9Lp : reg::kGtPmConfig, reg::kGtPmConfig_DoorbellEnable.mask());
  gt_.clear_bits32(reg::kPmintrmsk, reg::kPmintrmsk_AratExpiredIntrmsk.mask());
  if (uc_is_gen9(platform_)) {
    gt_.set_bits32(reg::kMisccpctl, reg::kMisccpctl_DopClockGateGucEnable.mask());
    gt_.write32(reg::kGucAratC6dis, kGucAratC6disGen9);
  }
}

UcLoadError UcLoader::write_signature(const UcUpload& guc) {
  const UcCssImage& css = guc.css;
  if (css.rsa_size == kRsaScratchBytes) {
    ConstByteView signature;
    if (!guc.image.try_subview(css.signature_offset(), kRsaScratchBytes, &signature)) [[unlikely]] return UcLoadError::BadImage;
    ByteReader words(signature);
    for (uint32_t i = 0; i < reg::kUosRsaScratchCount; ++i) gt_.write32(reg::kUosRsaScratch(i), words.le32());
    return UcLoadError::None;
  }
  // A longer signature is read by the boot ROM from memory: its GGTT address goes into the first scratch register.
  const uint64_t address = guc.ggtt + css.signature_offset();
  if (css.rsa_size < kRsaScratchBytes || address >= kGucGgttTop) [[unlikely]] return UcLoadError::BadImage;
  gt_.write32(reg::kUosRsaScratch(0), static_cast<uint32_t>(address));
  return UcLoadError::None;
}

UcLoadError UcLoader::dma_copy(uint64_t source_ggtt, uint32_t destination, uint32_t bytes, uint32_t move_flag) {
  if (source_ggtt >> 48 != 0 || bytes == 0) [[unlikely]] return UcLoadError::BadImage;
  gt_.write32(reg::kDmaAddr0Low, static_cast<uint32_t>(source_ggtt));
  gt_.write32(reg::kDmaAddr0High, static_cast<uint32_t>((source_ggtt >> 32) & 0xFFFF) | (kDmaSpaceGgtt << 16));
  gt_.write32(reg::kDmaAddr1Low, destination);
  gt_.write32(reg::kDmaAddr1High, kDmaSpaceWopcm << 16);
  gt_.write32(reg::kDmaCopySize, bytes);
  const uint32_t start = reg::kDmaCtrl_StartDma.mask();
  gt_.write32(reg::kDmaCtrl, masked_set(move_flag | start));
  const bool done = gt_.poll32(reg::kDmaCtrl, start, 0, time_, kDmaTimeoutUs, 100);
  gt_.write32(reg::kDmaCtrl, masked_clear(move_flag));   // (also after a timeout: nothing is left set)
  if (!done) [[unlikely]] return UcLoadError::DmaTimeout;
  return UcLoadError::None;
}

UcLoadError UcLoader::wait_for_boot(UcGucStatus* status) {
  UcGucStatus last;
  enum class Outcome : uint8_t { Waiting, Ready, Failed } outcome = Outcome::Waiting;
  (void)driver::IRegisterSpace::poll(time_, kBootTimeoutUs, kBootPollUs, [&] {
    last = uc_decode_guc_status(gt_.read32(reg::kGucStatus));
    if (last.ukernel == kUkernelReady) {
      outcome = Outcome::Ready;
      return true;
    }
    if (uc_ukernel_is_failure(last.ukernel) || uc_bootrom_is_failure(last.bootrom)) [[unlikely]] {
      outcome = Outcome::Failed;
      return true;
    }
    return false;
  });
  if (status) *status = last;
  if (outcome == Outcome::Ready) return UcLoadError::None;
  return outcome == Outcome::Failed ? UcLoadError::BootFailed : UcLoadError::BootTimeout;
}

UcLoadError UcLoader::upload_huc(const UcUpload& huc) {
  if (huc.css.ucode_size == 0) [[unlikely]] return UcLoadError::BadImage;
  return dma_copy(huc.ggtt + huc.css.css_offset, kHucWopcmDestination, huc.css.upload_size(), reg::kDmaCtrl_HucUkernel.mask());
}

UcLoadError UcLoader::load_guc(const UcUpload& guc, const uint32_t (&params)[kBootParamCount], UcGucStatus* status) {
  if (guc.css.ucode_size == 0) [[unlikely]] return UcLoadError::BadImage;
  write_boot_params(params);
  prepare_shim();
  UcLoadError error = write_signature(guc);
  if (error != UcLoadError::None) [[unlikely]] return error;
  error = dma_copy(guc.ggtt + guc.css.css_offset, kGucWopcmDestination, guc.css.upload_size(), reg::kDmaCtrl_UosMove.mask());
  if (error != UcLoadError::None) [[unlikely]] return error;
  return wait_for_boot(status);
}

}  // namespace hardware::intel_uc
