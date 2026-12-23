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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2HwError.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

// The offsets written out above against the generated Registers companion.
static_assert(dev_err_stat(HwSeverity::Correctable) == reg::kDevErrStatCorrectable);
static_assert(dev_err_stat(HwSeverity::NonFatal) == reg::kDevErrStatNonfatal);
static_assert(dev_err_stat(HwSeverity::Fatal) == 0x100174);
static_assert(err_stat_gt(HwSeverity::Correctable) == reg::kErrStatGtCor && err_stat_gt(HwSeverity::NonFatal) == reg::kErrStatGtNonfatal &&
              err_stat_gt(HwSeverity::Fatal) == reg::kErrStatGtFatal);
static_assert(gt_vector(HwSeverity::Correctable, 1) == reg::kErrStatGtCorVector1 && gt_vector(HwSeverity::Fatal, 1) == reg::kErrStatGtFatalVector1);
static_assert(kIehMaster == reg::kSocPvcMasterBase && kIehSlave == reg::kSocPvcSlaveBase);
static_assert(soc_global_status(0, HwSeverity::NonFatal) == reg::kSocGnferrsts && soc_event_control(0) == reg::kSocGsysevtctl &&
              soc_local_status(0, HwSeverity::Fatal) == reg::kSocLerruncsts && soc_local_status(0, HwSeverity::Correctable) == reg::kSocLerrcorsts);
static_assert(kCscUncorrErrStatus == kCscHeciBase + reg::engine::kHecUncorrErrStatus && kCscUncorrFwErrDw0 == kCscHeciBase + reg::engine::kHecUncorrFwErrDw0);
static_assert(kGtNamedCorrectable == (reg::kEuGrfCorErr | reg::kEuIcCorErr | reg::kSlmCorErr | reg::kGucCorErr));
static_assert(kGtNamedFatal == (reg::kEuGrfFatErr | reg::kSlmFatErr | reg::kGucFatErr | reg::kFpuFatErr));
static_assert(kDevErrCsc == 1u << reg::kXeCscError && kDevErrSoc == 1u << reg::kXeSocError && kDevErrGt == 1u << reg::kXeGtError);
static_assert(kCscFwReported == reg::kUncorrFwReportedErr);

HwErrorMode hw_error_mode(const Xe2Identity& identity) {
  if (!identity.valid()) [[unlikely]] return HwErrorMode::Ignore;
  switch (identity.platform) {
    case Xe2Platform::Battlemage: return HwErrorMode::ClearOnly;
    case Xe2Platform::CrescentIsland: return HwErrorMode::RoutingFault;
    default: return HwErrorMode::Ignore;   // integrated parts take no part (14.5)
  }
}

void IntelXe2HwError::count(RasNode node, RasComponent component, uint64_t n) {
  if (n == 0) return;
  __atomic_fetch_add(&counters_[static_cast<uint32_t>(node)][static_cast<uint32_t>(component)], n, __ATOMIC_RELAXED);
}

void IntelXe2HwError::handle(uint32_t severities) {
  if (mode_ == HwErrorMode::Ignore) return;
  if (mode_ == HwErrorMode::RoutingFault) {
    // The system controller reports these (14.5.6): an interrupt here is only noted.
    if ((severities & 7u) != 0) bump(routing_faults_);
    return;
  }
  for (uint32_t s = 0; s < kHwSeverityCount; ++s) {
    if ((severities >> s) & 1u) handle_severity(static_cast<HwSeverity>(s));
  }
}

void IntelXe2HwError::handle_severity(HwSeverity s) {
  // Step 1.
  const uint64_t offset = dev_err_stat(s);
  const uint32_t status = mmio_.read32(offset);
  if (status == 0) {
    bump(blank_[static_cast<uint32_t>(s)]);
    return;
  }
  if (status == 0xFFFFFFFFu) [[unlikely]] {   // the device is not answering: nothing to examine or clear
    bump(dead_reads_);
    return;
  }
  if ((status & kDevErrCsc) != 0) {
    // Step 2: the CSC error ends the examination.
    handle_csc();
  } else if (mode_ == HwErrorMode::Trees) {
    // Step 3. (Step 4: without RAS counters, ClearOnly, only step 5 follows.)
    if ((status & kDevErrGt) != 0) gt_tree(s);
    if ((status & kDevErrSoc) != 0) soc_tree(s);
  }
  // Step 5.
  mmio_.write32(offset, status);
}

void IntelXe2HwError::handle_csc() {
  const uint32_t status = mmio_.read32(kCscUncorrErrStatus);
  if (status == 0) {
    bump(csc_blank_);
    return;
  }
  if (status == 0xFFFFFFFFu) [[unlikely]] {
    bump(dead_reads_);
    return;
  }
  if ((status & kCscFwReported) != 0) {
    const uint32_t errors = mmio_.read32(kCscUncorrFwErrDw0) & kCscFwErrorBits;
    if (errors != 0) {
      bump(csc_firmware_errors_, static_cast<uint32_t>(__builtin_popcount(errors)));
      sink_.csc_firmware_error(errors);
    }
  }
  mmio_.write32(kCscUncorrErrStatus, status);
}

void IntelXe2HwError::gt_tree(HwSeverity s) {
  const RasNode node = ras_node(s);
  // Step 1.
  if (s == HwSeverity::NonFatal) {
    count(node, RasComponent::CoreCompute, 1);
    return;
  }
  const uint32_t named = s == HwSeverity::Correctable ? kGtNamedCorrectable : kGtNamedFatal;
  uint32_t values[8] = {};
  bool status_done = false;
  const uint32_t vectors = gt_vector_count(s);
  for (uint32_t n = 0; n < vectors; ++n) {
    // Step 2.
    const uint32_t value = mmio_.read32(gt_vector(s, n));
    values[n] = value;
    if (value == 0) continue;
    count(node, RasComponent::CoreCompute, static_cast<uint64_t>(__builtin_popcount(value)));
    // Step 3: ERR_STAT_GT once, for the first non-zero Xe-core vector that finds it non-zero.
    if (n < 2 && !status_done) {
      const uint32_t status = mmio_.read32(err_stat_gt(s));
      if (status != 0) {
        count(node, RasComponent::CoreCompute, static_cast<uint64_t>(__builtin_popcount(status & named)));
        mmio_.write32(err_stat_gt(s), status);
        status_done = true;
      }
    }
  }
  // Step 4.
  for (uint32_t n = 0; n < vectors; ++n) {
    if (values[n] != 0) mmio_.write32(gt_vector(s, n), values[n]);
  }
}

void IntelXe2HwError::soc_tree(HwSeverity s) {
  const RasNode node = ras_node(s);
  const uint32_t bit = 1u << static_cast<uint32_t>(s);
  // Step 1.
  mmio_.write32(soc_event_control(kIehMaster), ~bit);
  mmio_.write32(soc_event_control(kIehSlave), ~bit);
  if (s == HwSeverity::Correctable) {
    // Step 2: cleared, not counted.
    static constexpr uint64_t kIehs[] = {kIehMaster, kIehSlave};
    for (const uint64_t ieh : kIehs) {
      mmio_.write32(soc_global_status(ieh, s), 0xFFFFFFFFu);
      mmio_.write32(soc_local_status(ieh, s), 0xFFFFFFFFu);
    }
  } else {
    const bool fatal = s == HwSeverity::Fatal;
    // Step 3.
    const uint32_t master = mmio_.read32(soc_global_status(kIehMaster, s));
    if ((master & 2u) != 0) {
      const uint32_t slave = mmio_.read32(soc_global_status(kIehSlave, s));
      if ((slave & 1u) != 0) {
        const uint32_t local = mmio_.read32(soc_local_status(kIehSlave, s));
        if (fatal) count(node, RasComponent::SocInternal, static_cast<uint64_t>(__builtin_popcount(local & kSocSlaveLocalFatalNamed)));
        mmio_.write32(soc_local_status(kIehSlave, s), local);
      }
      count(node, RasComponent::SocInternal, static_cast<uint64_t>(__builtin_popcount(slave & kSocSlaveGlobalNamed)));
      mmio_.write32(soc_global_status(kIehSlave, s), slave);
    }
    // Step 4.
    if ((master & 1u) != 0) {
      const uint32_t local = mmio_.read32(soc_local_status(kIehMaster, s));
      const uint32_t named = fatal ? kSocMasterLocalFatalNamed : kSocMasterLocalNonFatalNamed;
      count(node, RasComponent::SocInternal, static_cast<uint64_t>(__builtin_popcount(local & named)));
      mmio_.write32(soc_local_status(kIehMaster, s), local);
    }
    // Step 5.
    count(node, RasComponent::SocInternal, static_cast<uint64_t>(__builtin_popcount(master & kSocMasterGlobalNamed)));
    mmio_.write32(soc_global_status(kIehMaster, s), master);
  }
  // Step 6.
  mmio_.write32(soc_event_control(kIehMaster), 7);
  mmio_.write32(soc_event_control(kIehSlave), 7);
}

void IntelXe2HwError::scan_at_load() {
  if (mode_ != HwErrorMode::ClearOnly && mode_ != HwErrorMode::Trees) return;
  const uint32_t master = mmio_.read32(reg::kGfxMstrIrq);
  if (master == 0xFFFFFFFFu) [[unlikely]] {
    bump(dead_reads_);
    return;
  }
  handle((master & kErrorIrqMask) >> kErrorIrqShift);
  mmio_.write32(reg::kGfxMstrIrq, master);
}

}  // namespace hardware::intel_xe2
