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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

using namespace reg::gmu;

constexpr uint32_t kFenceRangeEnable = 1u << 31;
constexpr uint32_t kA8xxGbifCxConfig = 0x20023000;
constexpr uint32_t kA8xxGbifQos = 0x33;
constexpr uint32_t kA8xxGbifHaltClear = 1u << 3;   // KGSL gen8: clears a halt left by a reset without a GDSC collapse
// GENERAL_11 of A6xx and A7xx: not in the register companion; the offset is AdrenoGmu.Hfi.md section 3's.
constexpr uint32_t kGmuGeneral11A7xx = 0x1f9d0;
constexpr uint32_t kAoInterruptLsr = 1u << 1;
constexpr uint32_t kThrottleSelectMask = 0xffffff00u;   // XOCLK1..3; XOCLK0 (bits 7:0) is the busy counter

constexpr uint32_t throttle_word(uint32_t x1, uint32_t x2, uint32_t x3) { return (x1 << 8) | (x2 << 16) | (x3 << 24); }

bool kgsl_input_valid(const ChipInfo& chip, const KgslBootRegisters& kgsl) {
  if (!kgsl.enabled) return true;
  if (kgsl.throttle == ThrottleCounters::Lm && generation(chip) != Generation::A6xx) return false;
  if (kgsl.a660_variant && chip.chip != Chip::A660) return false;
  return true;
}

GmuStartReport fail(GmuStartReport report, GmuStartStep step) {
  report.failed = step;
  return report;
}

// Step 10: the chip's GBIF CX list in order, then the per-generation additions.
void write_gbif(AdrenoGmuRegisterMap& map, const ChipInfo& chip) {
  using namespace reg::gpu;
  if (chip.gbif) {
    for (const tables::RegisterValue& entry : chip.gbif->entries) map.gpu_write(entry.offset, entry.value);
  }
  const Generation g = generation(chip);
  if (g == Generation::A8xx) {
    map.gpu_write(kGbifCxConfig, kA8xxGbifCxConfig);
    map.gmu_write(kGmuMrcGbifQosCtrl, kA8xxGbifQos);
    map.gpu_write(kGbifHalt, kA8xxGbifHaltClear);
  } else if (chip.chip == Chip::A722) {
    const uint32_t config = map.gpu_read(kGbifCxConfig);
    map.gpu_write(kGbifCxConfig, (config & ~(0x7u << 29)) | (2u << 29));
  } else if (g == Generation::A6xx && has_gbif(chip)) {
    map.gpu_write(kGbifHalt, 0);   // KGSL A6xx, every chip with a GBIF
  }
}

}  // namespace

uint32_t ahb_fence_range(const ChipInfo& chip) {
  const uint32_t count = generation(chip) == Generation::A6xx ? 0x28u : 0x32u;
  return kFenceRangeEnable | (count << 18) | register_set(chip).cp_context_switch_cntl;
}

uint32_t kgsl_gpu_revision(const ChipInfo& chip) {
  switch (chip.chip) {
    case Chip::A830: return 0x080000;
    case Chip::A840: return 0x080200;
    case Chip::A810: return 0x080300;
    default: return 0;
  }
}

uint32_t boot_chip_id_word(const ChipInfo& chip, const KgslBootRegisters& kgsl) {
  const uint32_t linux_form = gmu_chip_id(chip);
  if (!kgsl.enabled) return linux_form;
  const Generation g = generation(chip);
  if (g == Generation::A8xx && kgsl.gpu_revision != 0) return kgsl_revision_word(kgsl.gpu_revision);
  if (g == Generation::A6xx && kgsl.a660_variant && chip.chip == Chip::A660) {
    // The core field shrinks to bits 27:24; bits 31:28 carry the high nibble of the patch level (the firmware tells the variant by it).
    return (linux_form & 0x0fffffffu) | (((kgsl.device_chip_id & 0xffu) >> 4) << 28);
  }
  return linux_form;
}

uint32_t throttle_counter_select(const ChipInfo& chip, ThrottleCounters throttle) {
  switch (throttle) {
    case ThrottleCounters::None: return 0;
    case ThrottleCounters::Bcl: return throttle_word(0x13, 0x17, 0x19);
    case ThrottleCounters::Lm: return chip.chip == Chip::A650 ? throttle_word(0x10, 0x16, 0x0f) : throttle_word(0x10, 0x15, 0x19);
  }
  return 0;
}

GmuBootKind choose_boot_kind(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, bool allow_warm) {
  if (!allow_warm) return GmuBootKind::Cold;
  const Generation g = generation(chip);
  if (g == Generation::A7xx || g == Generation::A8xx) {
    if (!map.has_cx_misc()) return GmuBootKind::Cold;
    return map.cx_misc_read(reg::cx_misc::kCxMiscTcmRetCntl) == 1 ? GmuBootKind::Warm : GmuBootKind::Cold;
  }
  if (power == PowerControl::LegacyGmu) return map.gmu_read(kGmuGeneral7) == 1 ? GmuBootKind::Warm : GmuBootKind::Cold;
  return GmuBootKind::Cold;
}

const char* gmu_start_step_name(GmuStartStep step) {
  switch (step) {
    case GmuStartStep::None: return "none";
    case GmuStartStep::Input: return "input";
    case GmuStartStep::TcmRetention: return "TCM retention";
    case GmuStartStep::RscStart: return "RSC start";
    case GmuStartStep::Load: return "firmware load";
    case GmuStartStep::Handshake: return "boot handshake";
    case GmuStartStep::LegacyGxRail: return "legacy GX rail";
    case GmuStartStep::Sptprac: return "SPTPRAC enable";
    case GmuStartStep::HfiStart: return "HFI start";
  }
  return "?";
}

GmuStartReport start_gmu_firmware(AdrenoGmuRegisterMap& map, AdrenoGmuRpmh& rpmh, AdrenoGmuOob& oob, driver::ITimeSource& time,
                                  const GmuStartInput& input) {
  GmuStartReport report;
  if (!input.chip || !input.image || !input.buffers || (input.power != PowerControl::Gmu && input.power != PowerControl::LegacyGmu)) [[unlikely]] {
    return fail(report, GmuStartStep::Input);
  }
  const AdrenoGmuBuffers& buffers = *input.buffers;
  if (!buffers.has(AdrenoGmuBuffers::kHfi) || !buffers.has(AdrenoGmuBuffers::kLog)) [[unlikely]] return fail(report, GmuStartStep::Input);
  const ChipInfo& chip = *input.chip;
  if (!kgsl_input_valid(chip, input.kgsl)) [[unlikely]] return fail(report, GmuStartStep::Input);
  const Generation g = generation(chip);
  const AdrenoGmuRegisterSet& set = map.set();
  const KgslBootRegisters& kgsl = input.kgsl;

  // KGSL A8xx: a known power state before the GMU turns GX on.
  if (kgsl.enabled && g == Generation::A8xx) map.gmu_write(set.rpmh_power_state, kKgslInitialPowerState);
  // 1. FAL10 veto.
  if (needs_fal10_veto(chip)) {
    map.gmu_write(set.cx_falnext_intf, 1);
    map.gmu_write(set.cx_fal_intf, 1);
  }
  // 2. TCM retention.
  if (g == Generation::A7xx) {
    if (!map.has_cx_misc()) [[unlikely]] return fail(report, GmuStartStep::TcmRetention);
    map.cx_misc_write(reg::cx_misc::kCxMiscTcmRetCntl, 1);
  } else if (g == Generation::A6xx) {
    map.gmu_write(kGmuGeneral7, 1);
  }
  // 3. Wake the RSC if the last stop put it to sleep.
  report.rsc = rpmh.start(map, time);
  if (report.rsc != RpmhStatus::Ok) [[unlikely]] return fail(report, GmuStartStep::RscStart);
  // 4. Cold boot: the firmware load (a warm boot keeps the retained TCMs).
  if (input.boot == GmuBootKind::Cold) {
    report.load = load_gmu_image(map, *input.image, buffers);
    if (report.load != GmuLoadStatus::Ok) [[unlikely]] return fail(report, GmuStartStep::Load);
    report.loaded = true;
  }
  // 5, 6. Boot configuration and the HFI queue table.
  map.gmu_write(kGmuCm3FwInitResult, 0);
  map.gmu_write(kGmuCm3BootConfig, kBootConfig);
  map.gmu_write(kGmuHfiQtblAddr, buffers.buffer(AdrenoGmuBuffers::kHfi).gmu_address);
  map.gmu_write(kGmuHfiQtblInfo, 1);
  // KGSL A6xx with LSR: the doorbell/IPC interrupt on the AO line.
  if (kgsl.enabled && kgsl.lsr && g == Generation::A6xx) map.gmu_write(kGmuAoInterruptEn, kAoInterruptLsr);
  // 7. The AHB fence range.
  map.gmu_write(kGmuAhbFenceRange0, ahb_fence_range(chip));
  // 8. Keep the GMU away from its NMI path.
  map.gmu_write(kGmuCm3Cfg, kCm3Config);
  // 9. GMU chip id and log buffer.
  const IAdrenoGmuMemory::Mapping& log = buffers.buffer(AdrenoGmuBuffers::kLog);
  if (kgsl.enabled && kgsl.vrb_address != 0) map.gmu_write(g == Generation::A8xx ? kGmuGeneral11 : kGmuGeneral11A7xx, kgsl.vrb_address);
  map.gmu_write(set.chip_id, boot_chip_id_word(chip, kgsl));
  map.gmu_write(set.log_address, log_buffer_word(log.gmu_address, log.bytes));
  // 10. GBIF CX settings.
  write_gbif(map, chip);
  // 11. Power configuration, then KGSL's throttle counters (XOCLK0 keeps its busy countable).
  power_config(map, chip, input.idle);
  if (kgsl.enabled && kgsl.throttle != ThrottleCounters::None) {
    const uint32_t select = map.gmu_read(set.power_counter_select_0);
    map.gmu_write(set.power_counter_select_0, (select & ~kThrottleSelectMask) | throttle_counter_select(chip, kgsl.throttle));
    if (g == Generation::A6xx) map.gmu_write(kGmuAoSpareCntl, 1);
  }
  // 12. Start the core.
  const bool metadata_versions =
      g == Generation::A8xx && gmu_capability(input.image->common_capabilities(), kCapabilityVersionInfo) &&
      (input.image->versions().present & (1u << GmuVersions::kCore));
  report.core_version = metadata_versions ? input.image->versions().value[GmuVersions::kCore] : map.gmu_read(kGmuCoreFwVersion);
  report.handshake = gmu_boot_handshake(chip, report.core_version);
  map.gmu_write(kGmuCm3Sysreset, 1);
  map.gmu_write(set.log_write_index, kgsl.enabled ? kgsl.log_write_index : 0);
  map.gmu_write(kGmuCm3Sysreset, 0);
  rpmh.mark_firmware_started();
  if (!map.gmu_poll(kGmuCm3FwInitResult, report.handshake.mask, report.handshake.value, time, kHandshakeTimeoutUs, kHandshakePollUs,
                    &report.last_init_result)) [[unlikely]] {
    return fail(report, GmuStartStep::Handshake);
  }
  // 13. Legacy chips: the GX rail, then SPTPRAC when the host controls it.
  if (input.power == PowerControl::LegacyGmu) {
    report.oob = legacy_gx_rail_on(map, oob, input.top_gx_vote);
    if (report.oob != OobStatus::Ok) [[unlikely]] return fail(report, GmuStartStep::LegacyGxRail);
    report.boot_slumber_held = true;
    if (input.idle == IdleLevel::Active) {
      if (!sptprac_enable(map, time)) [[unlikely]] return fail(report, GmuStartStep::Sptprac);
      report.sptprac_enabled = true;
    }
  }
  // 14. Start HFI.
  map.gmu_write(kGmuHfiCtrlInit, 1);
  if (!map.gmu_poll(kGmuHfiCtrlStatus, 1, 1, time, kHfiStartTimeoutUs, kHfiStartPollUs)) [[unlikely]] return fail(report, GmuStartStep::HfiStart);
  return report;
}

}  // namespace hardware::adreno_gmu
