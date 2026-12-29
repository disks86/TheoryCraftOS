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

// Hardware error reporting through the SG unit (docs/Hardware/Intel/Xe2Xe3.md 14.5.1 to 14.5.4): the per-severity DEV_ERR_STAT
// registers, the Battlemage CSC errors, the GT and SoC error trees with their counters, and the scan of errors latched before the
// driver started.
//
// What a part does with these interrupts (HwErrorMode):
//   - integrated parts (Lunar Lake, Panther Lake, Wildcat Lake, Nova Lake): ignored;
//   - Battlemage: the CSC path of 14.5.2; the GT and SoC bits are only cleared (no RAS counters);
//   - Crescent Island: the errors come through the system controller (14.5.6); an interrupt here is a routing fault, only counted;
//   - Trees: a part with RAS counters that reports through the SG trees (the Ponte Vecchio layout the document gives). None of the
//     platforms of this unit uses it; it is selectable for a part that turns out to (19.5 asks for a hardware test on Battlemage).
//
// Threading: handle() runs inside the interrupt handler, which IntelXe2Interrupts runs on one core at a time ("under the interrupt
// lock"), and scan_at_load() before that handler is installed; the two never overlap. The counters may be read from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

namespace hardware::intel_xe2 {

enum class HwSeverity : uint8_t { Correctable = 0, NonFatal = 1, Fatal = 2 };
inline constexpr uint32_t kHwSeverityCount = 3;
// The two counter nodes of 14.5.5 and the components counted here.
enum class RasNode : uint8_t { Correctable = 0, Uncorrectable = 1 };
enum class RasComponent : uint8_t { CoreCompute = 0, SocInternal = 1 };
constexpr RasNode ras_node(HwSeverity s) { return s == HwSeverity::Correctable ? RasNode::Correctable : RasNode::Uncorrectable; }

enum class HwErrorMode : uint8_t { Ignore, ClearOnly, RoutingFault, Trees };
HwErrorMode hw_error_mode(const Xe2Identity& identity);

// --- Registers (14.5.1 to 14.5.4)
constexpr uint64_t dev_err_stat(HwSeverity s) { return 0x10017Cu - 4u * static_cast<uint32_t>(s); }   // 0x10017C, 0x100178, 0x100174
constexpr uint64_t err_stat_gt(HwSeverity s) { return 0x100160u + 4u * static_cast<uint32_t>(s); }    // 0x100160, 0x100164, 0x100168
// GT vectors: correctable 0x1002A0 + 4n (4), non-fatal none, fatal 0x100260 + 4n (8).
constexpr uint32_t gt_vector_count(HwSeverity s) { return s == HwSeverity::Correctable ? 4u : s == HwSeverity::Fatal ? 8u : 0u; }
constexpr uint64_t gt_vector(HwSeverity s, uint32_t n) { return (s == HwSeverity::Correctable ? 0x1002A0u : 0x100260u) + 4u * n; }
inline constexpr uint64_t kIehMaster = 0x282000, kIehSlave = 0x283000;
constexpr uint64_t soc_global_status(uint64_t ieh, HwSeverity s) { return ieh + 0x200u + 0x10u * static_cast<uint32_t>(s); }
constexpr uint64_t soc_local_status(uint64_t ieh, HwSeverity s) { return ieh + (s == HwSeverity::Correctable ? 0x294u : 0x280u); }
constexpr uint64_t soc_event_control(uint64_t ieh) { return ieh + 0x264u; }
inline constexpr uint64_t kCscHeciBase = 0x373000;
inline constexpr uint64_t kCscUncorrErrStatus = kCscHeciBase + 0x118, kCscUncorrFwErrDw0 = kCscHeciBase + 0x124;

inline constexpr uint32_t kDevErrGt = 1u << 0, kDevErrSoc = 1u << 16, kDevErrCsc = 1u << 17;
inline constexpr uint32_t kCscFwReported = 1u << 6;
inline constexpr uint32_t kCscFwErrorBits = 0xF;   // 0 fatal, 1 CSE disabled, 2 flash descriptor corruption, 3 data corruption

// The named bits of each register (an unnamed bit is cleared but not counted).
inline constexpr uint32_t kGtNamedCorrectable = (1u << 15) | (1u << 14) | (1u << 13) | (1u << 1);
inline constexpr uint32_t kGtNamedFatal = (1u << 15) | (1u << 13) | (1u << 6) | (1u << 3);
inline constexpr uint32_t kSocMasterGlobalNamed = 0x3FFFF;                    // 0 local, 1 slave, 2-17 HBM stacks 0 and 1
inline constexpr uint32_t kSocSlaveGlobalNamed = 0x1FFFF | (1u << 18);         // 0 local, 1-16 HBM stacks 2 and 3, 18 ANR MDFI
inline constexpr uint32_t kSocMasterLocalFatalNamed =
    0xFu | (1u << 4) | (1u << 6) | (0x3Fu << 8) | (1u << 20);                   // 0-4, 6, 8-13, 20
inline constexpr uint32_t kSocMasterLocalNonFatalNamed = (1u << 4) | (1u << 6) | (1u << 8) | (1u << 9) | (1u << 10);
inline constexpr uint32_t kSocSlaveLocalFatalNamed = 0xFu | (1u << 20);

// Deferred work a CSC firmware error asks for: the change to runtime survivability mode (15.6). Interrupt context: record and schedule.
class IXe2HwErrorSink {
 public:
  virtual void csc_firmware_error(uint32_t error_bits) = 0;

 protected:
  ~IXe2HwErrorSink() = default;
};

class IntelXe2HwError {
 public:
  IntelXe2HwError(IntelXe2Mmio& mmio, HwErrorMode mode, IXe2HwErrorSink& sink) : mmio_(mmio), mode_(mode), sink_(sink) {}
  IntelXe2HwError(const IntelXe2HwError&) = delete;
  IntelXe2HwError& operator=(const IntelXe2HwError&) = delete;

  HwErrorMode mode() const { return mode_; }
  // 14.5.1, from the interrupt handler: `severities` is GFX_MSTR_IRQ bits 28:26 shifted down (IXe2InterruptSink::hardware_error).
  void handle(uint32_t severities);
  // 14.5.4 end: at driver load, before the interrupt handler is reset and installed (discrete parts with the SG path): the errors
  // latched in GFX_MSTR_IRQ before the driver started, then the master value written back.
  void scan_at_load();

  uint64_t counter(RasNode node, RasComponent component) const {
    return __atomic_load_n(&counters_[static_cast<uint32_t>(node)][static_cast<uint32_t>(component)], __ATOMIC_RELAXED);
  }
  // The clear-error-counter command of the Driver backend (14.5.5): the counter starts again from 0. Any thread.
  void clear_counter(RasNode node, RasComponent component) {
    __atomic_store_n(&counters_[static_cast<uint32_t>(node)][static_cast<uint32_t>(component)], uint64_t{0}, __ATOMIC_RELAXED);
  }
  // Diagnostics (what Linux logs).
  uint32_t blank_reads(HwSeverity s) const { return load(blank_[static_cast<uint32_t>(s)]); }
  uint32_t csc_blank_reads() const { return load(csc_blank_); }
  uint32_t csc_firmware_errors() const { return load(csc_firmware_errors_); }   // one per bit 0-3 found set
  uint32_t routing_faults() const { return load(routing_faults_); }
  uint32_t dead_reads() const { return load(dead_reads_); }

 private:
  static uint32_t load(const uint32_t& v) { return __atomic_load_n(&v, __ATOMIC_RELAXED); }
  static void bump(uint32_t& v, uint32_t n = 1) { __atomic_fetch_add(&v, n, __ATOMIC_RELAXED); }
  void count(RasNode node, RasComponent component, uint64_t n);
  void handle_severity(HwSeverity s);
  void handle_csc();
  void gt_tree(HwSeverity s);
  void soc_tree(HwSeverity s);

  IntelXe2Mmio& mmio_;
  const HwErrorMode mode_;
  IXe2HwErrorSink& sink_;
  uint64_t counters_[2][2] = {};
  uint32_t blank_[kHwSeverityCount] = {};
  uint32_t csc_blank_ = 0, csc_firmware_errors_ = 0, routing_faults_ = 0, dead_reads_ = 0;
};

}  // namespace hardware::intel_xe2
