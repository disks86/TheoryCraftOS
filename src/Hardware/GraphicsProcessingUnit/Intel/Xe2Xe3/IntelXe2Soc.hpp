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

// The SoC-level services of docs/Hardware/Intel/Xe2Xe3.md 14.7:
//   - IntelXe2SocRemapper: the two agent fields of SG_REMAP_INDEX1 (0x280008), each changed by read-modify-write under one lock because
//     the telemetry reader and the system controller share the register. Battlemage has the telemetry field only, Crescent Island both.
//   - IntelXe2Pmt: Battlemage PMT telemetry. The two capability headers the PMT class driver is fed with, the GUID decode, the remapper
//     index and window offset per record and capability, and the read (PMT lock, refused while runtime suspended, index into bits 31:24,
//     copy from 0x360000 + record offset + caller's offset), with the power unit's counters by name.
//   - read_device_uid: the Crescent Island 64-bit SoC identifier at 0x102008 (high, low, high; at most 5 tries), and its text form.
//   - IntelXe2Mert: Crescent Island MERT errors (GFX_MSTR_IRQ bit 13) and the LMTT invalidation shared by every caller that asks while
//     one is outstanding, finished by the interrupt, waited for at most 250 ms.
//
// Threading: the remapper and PMT reads run in thread context (a kernel::Mutex each). IntelXe2Mert::handle_interrupt() runs inside the
// interrupt handler (one core at a time, IntelXe2Interrupts) and only reads and writes registers and atomics; the wedge a MERT error asks
// for is recorded there and carried out by process_pending() from a thread, as IXe2WedgeSink requires. invalidate_lmtt() may be called
// from any number of threads.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Survivability.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

// --- SoC remapper (14.7)

inline constexpr uint32_t kRemapTelemetryShift = 24;   // bits 31:24: the agent seen through the telemetry window
inline constexpr uint32_t kRemapSysctrlShift = 16;     // bits 23:16: the agent seen through the system-controller window
inline constexpr uint8_t kRemapSysctrlIndex = 3;       // the system controller's agent (GuCHuC.GscServices.md 4.1)

class IntelXe2SocRemapper {
 public:
  // `platform` decides which fields exist (1.4: soc_remapper_telemetry, soc_remapper_sysctrl).
  IntelXe2SocRemapper(IntelXe2Mmio& mmio, Xe2Platform platform);
  IntelXe2SocRemapper(const IntelXe2SocRemapper&) = delete;
  IntelXe2SocRemapper& operator=(const IntelXe2SocRemapper&) = delete;

  bool has_telemetry() const { return telemetry_; }
  bool has_sysctrl() const { return sysctrl_; }
  // Read-modify-write of one field under the lock. False, with nothing written, when the part has no such field.
  [[nodiscard]] bool set_telemetry_index(uint8_t index);
  [[nodiscard]] bool set_sysctrl_index(uint8_t index);   // kRemapSysctrlIndex while the system controller is used, 0 at unload

 private:
  void update(uint32_t shift, uint8_t index);

  IntelXe2Mmio& mmio_;
  const bool telemetry_;
  const bool sysctrl_;
  kernel::Mutex lock_;
};

// --- Battlemage PMT telemetry (14.7)

// A capability header the driver gives the PMT class driver in place of a PCI VSEC capability.
struct PmtCapabilityHeader {
  uint16_t vsec_id;          // 2 telemetry, 4 crash log
  uint8_t revision;          // 1
  uint16_t length;           // 0x10
  uint8_t entries;           // 2
  uint8_t entry_dwords;      // 4 (telemetry), 6 (crash log)
  uint8_t bar;               // 0
  uint32_t discovery_offset; // 0x35B000, 0x35B060
};
// The two headers of 14.7, telemetry first.
ArrayView<const PmtCapabilityHeader> pmt_capability_headers();

inline constexpr uint32_t kPmtDiscoveryBase = 0x35B000;
inline constexpr uint32_t kPmtPowerUnitGuid = 0x35B004;    // the power unit's telemetry GUID
inline constexpr uint32_t kPmtWindowBase = 0x360000;
// 14.7 does not give the data window's size; the unit lets a read reach up to the next documented block (the CSC HECI at 0x373000).
// See the status file's gap "PMT window size".
inline constexpr uint32_t kPmtWindowBytes = 0x373000 - kPmtWindowBase;
inline constexpr uint16_t kPmtBattlemageDevice = 0xE2F8;

enum class PmtCapability : uint8_t { CrashLog = 0, Telemetry = 1, Watcher = 2 };
enum class PmtRecord : uint8_t { PowerUnit = 0, Oobmsm0 = 1, Oobmsm1 = 2 };

// 14.7: the fields of a GUID.
struct PmtGuid {
  uint8_t iteration = 0;     // bits 3:0
  uint8_t segment = 0;       // bits 7:4
  uint8_t soc_sku = 0;       // bits 11:8
  uint16_t device = 0;       // bits 27:12 (0xE2F8 on Battlemage; not a PCI id)
  uint8_t capability = 0;    // bits 29:28 (PmtCapability, 3 is not named)
  uint8_t record = 0;        // bits 31:30 (PmtRecord, 3 is not named)
};
constexpr PmtGuid decode_pmt_guid(uint32_t guid) {
  PmtGuid g;
  g.iteration = static_cast<uint8_t>(guid & 0xF);
  g.segment = static_cast<uint8_t>((guid >> 4) & 0xF);
  g.soc_sku = static_cast<uint8_t>((guid >> 8) & 0xF);
  g.device = static_cast<uint16_t>((guid >> 12) & 0xFFFF);
  g.capability = static_cast<uint8_t>((guid >> 28) & 0x3);
  g.record = static_cast<uint8_t>(guid >> 30);
  return g;
}

enum class PmtStatus : uint8_t {
  Ok,
  Unsupported,   // not a Battlemage part
  Suspended,     // the device is runtime suspended: no data
  BadGuid,       // device field not 0xE2F8, or a record and capability pair the table of 14.7 does not list
  OutOfRange,    // the read does not fit the data window
};
const char* pmt_status_name(PmtStatus status);

struct PmtLocation {
  uint8_t remap_index = 0;   // the value for SG_REMAP_INDEX1 bits 31:24
  uint32_t offset = 0;       // the record's offset in the window
};
// The table of 14.7. Crash log: the power unit's at index 2, any other record's at index 4.
[[nodiscard]] PmtStatus pmt_location(uint32_t guid, PmtLocation* out);

// The power unit's telemetry counters the driver reads (offsets in its record; 64 bits each, the unit of the residencies is not given).
enum class PmtCounter : uint8_t {
  Energy,              // 0x30: bits 31:0 package, 63:32 card (the hardware monitor's energy inputs)
  FirmwareVersion,     // 0xA0
  G7Residency,         // 0x4B0
  ModSResidency,       // 0x4D0
  G2Residency,         // 0x530
  G6Residency,         // 0x538
  G8Residency,         // 0x540
  G10Residency,        // 0x548
  PcieL0Residency,     // 0x570
  PcieL1Residency,     // 0x578
  PcieL12Residency,    // 0x580
  Count,
};
uint32_t pmt_counter_offset(PmtCounter counter);
constexpr uint32_t pmt_energy_package(uint64_t energy) { return static_cast<uint32_t>(energy); }
constexpr uint32_t pmt_energy_card(uint64_t energy) { return static_cast<uint32_t>(energy >> 32); }

class IntelXe2Pmt {
 public:
  IntelXe2Pmt(IntelXe2Mmio& mmio, IntelXe2SocRemapper& remapper, Xe2Platform platform);
  IntelXe2Pmt(const IntelXe2Pmt&) = delete;
  IntelXe2Pmt& operator=(const IntelXe2Pmt&) = delete;

  bool supported() const { return supported_; }
  // The owner's runtime power state, set under the PMT lock: a read in flight finishes before suspend goes on.
  void set_runtime_suspended(bool suspended);

  // Copies out.size() bytes of the record `guid` names, from `offset` in it.
  [[nodiscard]] PmtStatus read(uint32_t guid, uint32_t offset, ArrayView<uint8_t> out);
  // The power unit's GUID (0x35B004).
  uint32_t power_unit_guid() { return mmio_.read32(kPmtPowerUnitGuid); }
  // One counter of the power unit's telemetry record (its GUID read first, under the same lock and suspend check).
  [[nodiscard]] PmtStatus read_counter(PmtCounter counter, uint64_t* out);

 private:
  // The read itself, with lock_ held and the device known to be awake.
  PmtStatus read_locked(const PmtLocation& location, uint64_t start, ArrayView<uint8_t> out);

  IntelXe2Mmio& mmio_;
  IntelXe2SocRemapper& remapper_;
  const bool supported_;
  bool suspended_ = false;   // under lock_
  kernel::Mutex lock_;
};

// --- Device UID (14.7)

inline constexpr uint32_t kDeviceUidLow = 0x102008, kDeviceUidHigh = 0x10200C;

enum class DeviceUidStatus : uint8_t {
  Ok,
  Unsupported,     // not Crescent Island, or a virtual function
  Inconsistent,    // the high dword changed on every one of the 5 tries; the last pair is returned
};
// Reads CRI_DEVICE_UID once (at probe).
[[nodiscard]] DeviceUidStatus read_device_uid(IntelXe2Mmio& mmio, Xe2Platform platform, bool virtual_function, uint64_t* out);
// "0x" and 16 lower-case hex digits and a terminating 0 (19 bytes). False, with nothing written, when `out` is shorter.
[[nodiscard]] bool format_device_uid(uint64_t uid, ArrayView<char> out);
inline constexpr uint32_t kDeviceUidTextBytes = 19;

// --- MERT errors and LMTT invalidation (Crescent Island, 14.7)

inline constexpr uint32_t kMertErrorPort = 0x145190;
inline constexpr uint32_t kMertInvalidate = 0x14CF7C;
inline constexpr uint32_t kMertInvalidateValid = 1u << 0;
inline constexpr uint32_t kMertCodeNone = 0, kMertCodeUnmappedGgtt = 1, kMertCodeLmttFault = 5;
inline constexpr uint64_t kMertInvalidateTimeoutUs = 250'000;
// The wait's poll steps (14.7 gives only the bound): 10 us doubling, at most 1 ms.
inline constexpr uint64_t kMertPollFirstUs = 10, kMertPollMaxUs = 1000;

enum class MertStatus : uint8_t { Ok, Unsupported, TimedOut };
const char* mert_status_name(MertStatus status);

class IntelXe2Mert {
 public:
  IntelXe2Mert(IntelXe2Mmio& mmio, driver::ITimeSource& time, IXe2WedgeSink& wedge, Xe2Platform platform);
  IntelXe2Mert(const IntelXe2Mert&) = delete;
  IntelXe2Mert& operator=(const IntelXe2Mert&) = delete;

  bool supported() const { return supported_; }

  // Interrupt context: GFX_MSTR_IRQ bit 13 (IXe2InterruptSink::tile0_interrupt(Xe2Tile0Source::Mert)). Steps 1 and 2 of 14.7.
  void handle_interrupt();
  // Thread context: declares the device wedged ("rebind and bus reset") once, if a MERT error asked for it. True when it did now.
  bool process_pending();

  // After the LMTT changed: starts an invalidation unless one is outstanding, then waits up to `timeout_us` for the interrupt to finish
  // it. Thread context (it sleeps through ITimeSource::delay_us).
  [[nodiscard]] MertStatus invalidate_lmtt(uint64_t timeout_us = kMertInvalidateTimeoutUs);
  bool invalidation_outstanding() const { return __atomic_load_n(&outstanding_, __ATOMIC_ACQUIRE); }

  // Diagnostics.
  uint32_t lmtt_faults() const { return load(lmtt_faults_); }
  uint32_t last_fault_vf() const { return load(last_fault_vf_); }   // the VF of the last LMTT fault (what Linux logs)
  uint32_t fatal_errors() const { return load(fatal_errors_); }     // code 1 and unnamed codes
  uint32_t last_fatal_code() const { return load(last_fatal_code_); }
  uint32_t dead_reads() const { return load(dead_reads_); }
  uint32_t invalidations_started() const { return load(started_); }
  uint32_t invalidations_finished() const { return load(finished_); }
  bool wedged() const { return __atomic_load_n(&wedged_, __ATOMIC_ACQUIRE); }

 private:
  static uint32_t load(const uint32_t& v) { return __atomic_load_n(&v, __ATOMIC_RELAXED); }
  static void bump(uint32_t& v) { __atomic_fetch_add(&v, 1u, __ATOMIC_RELAXED); }

  IntelXe2Mmio& mmio_;
  driver::ITimeSource& time_;
  IXe2WedgeSink& wedge_;
  const bool supported_;
  kernel::Mutex start_lock_;   // starting an invalidation
  uint32_t requested_ = 0;     // generation of the latest invalidation started (written under start_lock_ before outstanding_)
  uint32_t completed_ = 0;     // generation the interrupt last finished
  bool outstanding_ = false;
  bool wedge_pending_ = false;
  bool wedged_ = false;
  uint32_t lmtt_faults_ = 0, last_fault_vf_ = 0, fatal_errors_ = 0, last_fatal_code_ = 0, dead_reads_ = 0, started_ = 0, finished_ = 0;
};

}  // namespace hardware::intel_xe2
