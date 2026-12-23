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

// The per-architecture power and reset operations of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 7.1 step 3): GPU_CONTROL on v10..v13
// (MaliCsfGpuControl, 7.2, 7.3, 7.6), PWR_CONTROL on v14 (MaliCsfPwr, 7.4..7.6), behind one interface for the MCU, reset and runtime-PM paths; and
// the predicates of the errata of section 16 that change those paths.
//
//   MaliCsfPowerOps power(id, control, &pwr, l2_config);        // pwr may be null on v10..v13
//   if (power.soft_reset() != Status::Ok) ...                     // 7.2 or 7.4
//   if (power.l2_power_on() != Status::Ok) ...                    // 7.3 or 7.5
//
// Serialized by the owner (the device's reset and power paths), like the classes it calls.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPwr.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"

namespace hardware::mali_csf {

// --- Errata (section 16, all from kbase).

// The product revision rNpM of GPU_ID: N = ver_major, M = ver_minor.
constexpr bool revision_at_least(const GpuId& id, uint32_t major, uint32_t minor) {
  return id.ver_major > major || (id.ver_major == major && id.ver_minor >= minor);
}
constexpr bool revision_is(const GpuId& id, uint32_t major, uint32_t minor) { return id.ver_major == major && id.ver_minor == minor; }
constexpr bool product_is(const GpuId& id, uint32_t arch_major, uint32_t prod_major) { return id.arch_major == arch_major && id.prod_major == prod_major; }

// TITANHW_2922: MCU_CONTROL = 0 only after the L2 has powered off, on tTUx r0p1 and later, tTIx r0p0 and tKRx r0p0. "tTUx r0p1 and later
// revisions listed" is read as every revision from r0p1 on (unit decision: kbase's list itself is not in the document).
constexpr bool erratum_titanhw_2922(const GpuId& id) {
  return (product_is(id, 11, 2) && revision_at_least(id, 0, 1)) || (product_is(id, 12, 0) && revision_is(id, 0, 0)) ||
         (product_is(id, 13, 0) && revision_is(id, 0, 0));
}
// GPU2019_3901: TODX (10, 2), TGRX (10, 3), TVAX (10, 4), TTUX (11, 2), every revision: an AS flush while the L2 is on goes LOCK, LSC flush through
// GPU_CMD, SHADER_PWRTRANS idle, FLUSH_PT (MaliCsfMmu::set_gpu2019_3901).
constexpr bool erratum_gpu2019_3901(const GpuId& id) {
  return product_is(id, 10, 2) || product_is(id, 10, 3) || product_is(id, 10, 4) || product_is(id, 11, 2);
}

// --- The operations.

class MaliCsfPowerOps {
 public:
  // `pwr` is required on v14 (PwrControl) and ignored otherwise; `l2` is the COHERENCY_ENABLE / ASN hash setting of 7.3 (v10..v13 only: on v14 the
  // L2 is brought up through PWR_CONTROL, 7.5).
  MaliCsfPowerOps(const GpuId& id, MaliCsfGpuControl& control, MaliCsfPwr* pwr, const L2Config& l2)
      : family_(power_family(id)), control_(control), pwr_(pwr), l2_(l2), titanhw_2922_(erratum_titanhw_2922(id)) {}
  MaliCsfPowerOps(const MaliCsfPowerOps&) = delete;
  MaliCsfPowerOps& operator=(const MaliCsfPowerOps&) = delete;

  PowerFamily family() const { return family_; }
  // TITANHW_2922 applies: the MCU is disabled after the L2 is off (MaliCsfMcu::stop_and_power_off).
  bool mcu_disable_after_l2_off() const { return titanhw_2922_; }

  // 7.2 (v10..v13) or 7.4 (v14). Unsupported for other families or a v14 GPU without its PWR block.
  [[nodiscard]] Status soft_reset();
  // 7.3 or 7.5 (L2 up, SHADER and TILER delegated on v14).
  [[nodiscard]] Status l2_power_on();
  // 7.6: the L2 off on v10..v13; on v14 TILER and SHADER forced off, then the L2.
  [[nodiscard]] Status l2_power_off();
  // The GPU interrupt bits of the family's power block: 7.1 steps 5 (v14 PWR_IRQ) and 6 (GPU_IRQ); masked again for suspend (15.2 steps 5, 6).
  void enable_interrupts();
  void mask_interrupts();

 private:
  bool pwr_ready() const { return family_ == PowerFamily::PwrControl && pwr_ != nullptr; }

  PowerFamily family_;
  MaliCsfGpuControl& control_;
  MaliCsfPwr* pwr_;
  L2Config l2_;
  bool titanhw_2922_;
};

}  // namespace hardware::mali_csf
