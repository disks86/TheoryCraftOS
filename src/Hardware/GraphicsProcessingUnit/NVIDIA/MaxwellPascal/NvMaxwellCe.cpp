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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellCe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

struct CeScheme {
  uint32_t mask, status, launch_error, stride;
};
constexpr CeScheme kMaxwellScheme{reg::kCeMaxwellMask, reg::kCeMaxwellStatus, reg::kCeMaxwellLaunchError, reg::kCeMaxwellStride};
constexpr CeScheme kPascalScheme{reg::kCePascalMask, reg::kCePascalStatus, reg::kCePascalLaunchError, reg::kCePascalStride};

constexpr const char* kLaunchErrorNames[] = {
    "NO_ERR",
    "2D_LAYER_EXCEEDS_DEPTH",
    "INVALID_ALIGNMENT",
    "MEM2MEM_RECT_OUT_OF_BOUNDS",
    "SRC_LINE_EXCEEDS_PITCH",
    "SRC_LINE_EXCEEDS_NEG_PITCH",
    "DST_LINE_EXCEEDS_PITCH",
    "DST_LINE_EXCEEDS_NEG_PITCH",
    "BAD_SRC_PIXEL_COMP_REF",
    "INVALID_VALUE",
    "UNUSED_FIELD",
    "INVALID_OPERATION",
    "NO_RESOURCES",
    "INVALID_CONFIG",
};

}  // namespace

const char* nvmaxwell_ce_launch_error_name(uint32_t code) {
  return code < sizeof(kLaunchErrorNames) / sizeof(kLaunchErrorNames[0]) ? kLaunchErrorNames[code] : nullptr;
}

NvMaxwellStatus nvmaxwell_ce_intr(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t ce_mask, uint32_t instance,
                                  NvMaxwellCeEvent* event) {
  if (!event || instance >= kMaxCeInstances || (ce_mask & (1u << instance)) == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const CeScheme& scheme = chip.is_pascal() ? kPascalScheme : kMaxwellScheme;
  const uint32_t base = scheme.stride * instance;
  *event = NvMaxwellCeEvent{};
  event->instance = static_cast<uint8_t>(instance);
  const uint32_t status = bar0.read32(scheme.status + base);
  const NvMaxwellStatus read = nvmaxwell_check_read(status);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  if (status == 0) return NvMaxwellStatus::Ok;
  event->status = status;
  event->mask = bar0.read32(scheme.mask + base);
  if ((status & kCeLaunchErr) != 0) {
    const uint32_t value = bar0.read32(scheme.launch_error + base);
    const NvMaxwellStatus error_read = nvmaxwell_check_read(value);
    if (error_read != NvMaxwellStatus::Ok) [[unlikely]] return error_read;
    event->launch_error = true;
    event->launch_error_value = value;
    event->launch_error_code = value & 0xf;
    if (!chip.is_pascal()) bar0.write32(scheme.launch_error + base, 0);
  }
  bar0.write32(scheme.status + base, status);
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
