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
// The cache flushes the driver of an Xe2/Xe3 device must issue (docs/Hardware/Intel/Xe2Xe3.md 9.7):
//
//   - discrete parts, after the CPU wrote local memory the GPU must see: a serialising write of 0 to VF_CAP_REG (0x1901F8);
//   - discrete parts of versions 20.xx and 30.xx, before the display reads a framebuffer in the transient display cache and at
//     suspend: the TD flush (bit 0 of XE2_TDF_CTRL, polled clear for up to 300 us) with the primary GT's GT well held; where
//     workaround 16023588340 applies the L2 flush replaces it (1 to XE2_GLOBAL_INVAL, bit 0 polled clear for up to 1 ms, busy-waiting,
//     under one lock shared by every L2 flush);
//   - workaround 16023588340 only: the same L2 flush after the CPU wrote display page tables or a display state buffer;
//   - nothing on version 35 and later and on integrated parts (Lunar Lake flushes L3 at the end of every job; 10.6).
//
// Around the TD flush only, when workaround 22019338487 applies and RP0 is above 2600 MHz, the GuC's maximum frequency is lowered to
// 2600 MHz (and reached) first and restored afterwards (15.1). That control belongs to the GuC power interface; this class reaches it
// through IXe2FrequencyCap, so that it can be tested here and supplied by the GuC object later.
//
// Threading: any thread; the L2 flushes are serialised by one mutex. Not for interrupt context (forcewake and the lock may sleep).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kTdFlushTimeoutUs = 300;
inline constexpr uint64_t kL2FlushTimeoutUs = 1000;
inline constexpr uint32_t kFlushFrequencyCapMhz = 2600;

// The frequency limit of 9.7 and 15.1 (implemented over the GuC's SLPC).
class IXe2FrequencyCap {
 public:
  // Lowers the maximum frequency to `mhz` and waits until the actual frequency is at or below it. False when it could not.
  [[nodiscard]] virtual bool cap_max(uint32_t mhz) = 0;
  // Restores the maximum frequency in force before cap_max().
  virtual void restore_max() = 0;

 protected:
  ~IXe2FrequencyCap() = default;
};

enum class FlushKind : uint8_t { None, TransientDisplay, GlobalL2 };

enum class FlushStatus : uint8_t {
  Ok,            // done, or nothing to do on this part
  Timeout,       // the request bit did not clear in time
  Forcewake,     // the GT well could not be taken: nothing was written
};
const char* flush_status_name(FlushStatus status);

// Which flush 9.7 asks for before the display reads a framebuffer (and at suspend).
FlushKind display_flush_kind(const Xe2Identity& identity);

class IntelXe2Flush {
 public:
  // `cap` may be null; it is needed only where workaround 22019338487 applies (see frequency_capped()). `rp0_mhz` is the primary
  // GT's RP0 (15.1), 0 while unknown.
  IntelXe2Flush(IntelXe2Mmio& mmio, IntelXe2Forcewake& forcewake, driver::ITimeSource& time, const Xe2Identity& identity,
                IXe2FrequencyCap* cap = nullptr, uint32_t rp0_mhz = 0);
  IntelXe2Flush(const IntelXe2Flush&) = delete;
  IntelXe2Flush& operator=(const IntelXe2Flush&) = delete;

  void set_rp0(uint32_t mhz) { __atomic_store_n(&rp0_mhz_, mhz, __ATOMIC_RELAXED); }

  // Discrete parts: the serialising write after CPU writes to local memory. Returns whether it wrote (false on integrated parts).
  [[nodiscard]] bool serialize_local_memory_writes();
  // Before the display reads a framebuffer that may sit in the transient display cache, and at suspend.
  [[nodiscard]] FlushStatus flush_for_display();
  // After the CPU wrote display page tables or a display state buffer: the L2 flush where 16023588340 applies, nothing otherwise.
  [[nodiscard]] FlushStatus flush_after_display_tables();

  FlushKind kind() const { return kind_; }
  // How often the frequency cap around a TD flush could not be applied (the flush went ahead uncapped; see the status file).
  uint32_t cap_failures() const { return __atomic_load_n(&cap_failures_, __ATOMIC_RELAXED); }
  uint32_t timeouts() const { return __atomic_load_n(&timeouts_, __ATOMIC_RELAXED); }

 private:
  FlushStatus td_flush();
  FlushStatus l2_flush();

  IntelXe2Mmio& mmio_;
  IntelXe2Forcewake& forcewake_;
  driver::ITimeSource& time_;
  IXe2FrequencyCap* cap_;
  const bool discrete_;
  const bool frequency_cap_wa_;
  const FlushKind kind_;
  const bool l2_after_tables_;
  uint32_t rp0_mhz_;
  uint32_t cap_failures_ = 0;
  uint32_t timeouts_ = 0;
  kernel::Mutex l2_lock_;
};

}  // namespace hardware::intel_xe2
