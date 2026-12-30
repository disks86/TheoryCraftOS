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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

inline constexpr uint32_t kFuseCopyDisable = 0x021c00, kFuseDisplayDisable = 0x021c04;

NvMaxwellStatus check_fuse(driver::IRegisterSpace& bar0, uint32_t value) {
  if (nvmaxwell_is_dead(value)) {
    if (nvmaxwell_is_dead(bar0.read32(reg::kPmcBoot0))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
    return NvMaxwellStatus::Ok;   // a fuse word may be all-ones on a live chip
  }
  if (nvmaxwell_is_pri_error(value)) [[unlikely]] return NvMaxwellStatus::PrivError;
  return NvMaxwellStatus::Ok;
}

// The VideoBios unit's interface for the PMU reset of 7.2 step 3, over the Falcon unit's PMU (whose configuration carries the chip's reset:
// PMC_ENABLE 0x2000 on GM200..GP100 and GP10B, the 0x3c0 engine reset on GP102..GP108, and the DMACTL scrub wait of 10 ms).
class PmuReset final : public nv_vbios::INvVbiosFalconControl {
 public:
  explicit PmuReset(nv_falcon::NvFalcon& pmu) : pmu_(pmu) {}
  bool reset_pmu() override {
    last_ = pmu_.reset();
    return last_ == nv_falcon::NvFalconStatus::Ok;
  }
  nv_falcon::NvFalconStatus last() const { return last_; }

 private:
  nv_falcon::NvFalcon& pmu_;
  nv_falcon::NvFalconStatus last_ = nv_falcon::NvFalconStatus::Ok;
};

NvMaxwellStatus from_falcon(nv_falcon::NvFalconStatus status) {
  switch (status) {
    case nv_falcon::NvFalconStatus::Ok: return NvMaxwellStatus::Ok;
    case nv_falcon::NvFalconStatus::Timeout: return NvMaxwellStatus::Timeout;
    case nv_falcon::NvFalconStatus::DeviceLost: return NvMaxwellStatus::DeviceLost;
    case nv_falcon::NvFalconStatus::PrivBlocked: return NvMaxwellStatus::PrivError;
    case nv_falcon::NvFalconStatus::Unsupported: return NvMaxwellStatus::Unsupported;
    default: return NvMaxwellStatus::FirmwareError;
  }
}

NvMaxwellStatus from_script(nv_vbios::NvVbiosScriptStatus status) {
  using S = nv_vbios::NvVbiosScriptStatus;
  switch (status) {
    case S::Ok: return NvMaxwellStatus::Ok;
    case S::Unsupported: return NvMaxwellStatus::Unsupported;
    case S::PllFailed:
    case S::MemoryFailed: return NvMaxwellStatus::FirmwareError;
    case S::UnknownOpcode:
    case S::Truncated:
    case S::BadOperand:
    case S::TooDeep:
    case S::TooLong: return NvMaxwellStatus::BadFirmware;
  }
  return NvMaxwellStatus::BadFirmware;
}

NvMaxwellStatus host_devinit(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellDevinitInputs& inputs,
                             NvMaxwellDevinitReport* report) {
  const nv_vbios::NvVbiosScriptEnvironment* env = inputs.scripts;
  if (!env || env->bar0 != &bar0 || env->chipset != chip.chipset || !env->rom || !env->time || !env->vga || !env->init) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  nv_vbios::NvVbiosScriptInterpreter interpreter(*env);
  report->scripts = interpreter.run_boot_scripts();
  return from_script(report->scripts.status);
}

NvMaxwellStatus pmu_devinit(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                            const NvMaxwellDevinitInputs& inputs, NvMaxwellDevinitReport* report) {
  // 7.2 step 1: without BIT 'I' (or its falcon table) the GPU cannot be posted.
  if (inputs.rom && (!inputs.init || !inputs.falcons)) [[unlikely]] return NvMaxwellStatus::NoFirmware;
  if (!inputs.rom) [[unlikely]] return NvMaxwellStatus::BadArgument;
  nv_falcon::NvFalconChip falcon_chip;
  nv_falcon::NvFalconConfig config;
  if (!nv_falcon::nv_falcon_chip(chip.chipset, &falcon_chip)) [[unlikely]] return NvMaxwellStatus::Unsupported;
  const nv_falcon::NvFalconStatus configured = nv_falcon::nv_falcon_config(falcon_chip, nv_falcon::NvFalconEngine::Pmu, {}, &config);
  if (configured != nv_falcon::NvFalconStatus::Ok) [[unlikely]] return from_falcon(configured);
  nv_falcon::NvFalcon pmu(bar0, time, config);
  PmuReset reset(pmu);
  const nv_vbios::NvVbiosDevinitResult result = nv_vbios::run_pmu_devinit(*inputs.rom, *inputs.init, *inputs.falcons, bar0, time, reset, true);
  report->pmu = result.status;
  report->pre_os_started = result.pre_os_started;
  report->pmu_reset = reset.last();
  using D = nv_vbios::NvVbiosDevinitStatus;
  switch (result.status) {
    case D::Done: return NvMaxwellStatus::Ok;
    case D::NoInitTable:
    case D::NoApplication: return NvMaxwellStatus::NoFirmware;
    case D::ResetFailed: {
      const NvMaxwellStatus status = from_falcon(reset.last());
      return status == NvMaxwellStatus::Ok ? NvMaxwellStatus::FirmwareError : status;
    }
    case D::Truncated:
    case D::Invalid: return NvMaxwellStatus::BadFirmware;
    case D::Timeout: return NvMaxwellStatus::Timeout;
  }
  return NvMaxwellStatus::FirmwareError;
}

}  // namespace

NvMaxwellStatus nvmaxwell_read_engines(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellEngines* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellEngines engines;
  engines.ce_mask = chip.ce_mask;
  engines.display = chip.has_display();
  engines.nvdec_mask = chip.nvdec_mask;
  engines.nvenc_mask = chip.nvenc_mask;
  if (!chip.tegra) {
    NvMaxwellStatus status = check_fuse(bar0, bar0.read32(kFuseCopyDisable));
    if (status == NvMaxwellStatus::Ok) status = check_fuse(bar0, bar0.read32(kFuseDisplayDisable));
    if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
    const nv_vbios::NvVbiosEngineFuses fuses = nv_vbios::read_engine_fuses(bar0, chip.chipset);
    if (!fuses.present(nv_vbios::kEngineCopy0)) engines.ce_mask = static_cast<uint8_t>(engines.ce_mask & ~0x1u);
    if (!fuses.present(nv_vbios::kEngineCopy2)) engines.ce_mask = static_cast<uint8_t>(engines.ce_mask & ~0x4u);
    if (!fuses.present(nv_vbios::kEngineDisplay)) engines.display = false;
  }
  *out = engines;
  return NvMaxwellStatus::Ok;
}

const char* nvmaxwell_post_decision_name(NvMaxwellPostDecision decision) {
  switch (decision) {
    case NvMaxwellPostDecision::Posted: return "posted";
    case NvMaxwellPostDecision::NeedsPost: return "needs devinit";
    case NvMaxwellPostDecision::NoDevinit: return "no devinit (Tegra)";
  }
  return "?";
}

NvMaxwellStatus nvmaxwell_post_decision(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, nv_vbios::NvVbiosVga& vga, bool resuming,
                                        NvMaxwellPostDecision* out) {
  if (!out || vga.chipset() != chip.chipset) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip.devinit == NvMaxwellDevinit::None) {
    *out = NvMaxwellPostDecision::NoDevinit;
    return NvMaxwellStatus::Ok;
  }
  if (resuming) {
    *out = NvMaxwellPostDecision::NeedsPost;
    return NvMaxwellStatus::Ok;
  }
  const uint32_t devinit = bar0.read32(nv_vbios::kDevinitDone);
  if (nvmaxwell_is_dead(devinit) && nvmaxwell_is_dead(bar0.read32(reg::kPmcBoot0))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  if (nvmaxwell_is_pri_error(devinit)) [[unlikely]] return NvMaxwellStatus::PrivError;
  const nv_vbios::NvVbiosPostState state = nv_vbios::posted_state(bar0, vga, chip.chipset);
  *out = state == nv_vbios::NvVbiosPostState::Posted ? NvMaxwellPostDecision::Posted : NvMaxwellPostDecision::NeedsPost;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_devinit(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                  NvMaxwellPostDecision decision, const NvMaxwellDevinitInputs& inputs, NvMaxwellDevinitReport* report) {
  if (!report) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *report = NvMaxwellDevinitReport{};
  if (decision != NvMaxwellPostDecision::NeedsPost) return NvMaxwellStatus::Ok;
  report->ran = true;
  switch (chip.devinit) {
    case NvMaxwellDevinit::Host: return host_devinit(chip, bar0, inputs, report);
    case NvMaxwellDevinit::Pmu: return pmu_devinit(chip, bar0, time, inputs, report);
    case NvMaxwellDevinit::None: break;
  }
  report->ran = false;
  return NvMaxwellStatus::Ok;   // GM20B, GP10B: nothing to post
}

}  // namespace hardware::nv_maxwell
