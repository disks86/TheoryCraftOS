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

// The SoC-level services of a probed Xe2/Xe3 device, joined to the device as 7.1 steps 17 and 21 start them
// (docs/Hardware/Intel/Xe2Xe3.md 7.1, 14.7, 15.6, 15.8, 15.9):
//
//   - step 17: the SoC remapper (Battlemage, Crescent Island), Battlemage PMT telemetry over it, the Crescent Island device UID (read
//     once) and the MERT error and LMTT-invalidation handling (Crescent Island).
//   - step 21: the on-card flash (Battlemage, Crescent Island: probed; in survivability mode only with FDO mode), and the I2C controller
//     with its DesignWare master (the bus in fast mode with the clock counts the firmware left, until request R2) and the AMC alert.
//   - the thread-context halves of the interrupt sources: the runtime-survivability request of a CSC error (14.5.2, 15.6), the wedge a
//     MERT error asks for (14.7) and the AMC alert (15.9), run on one worker (DeferredWork, or pump() where no thread could start).
//
// Each part is made only where the platform has it and IntelXe2Survivability::allowed() lets it run (15.6: the remapper, telemetry and
// I2C in either form of the mode, the flash only with FDO mode, the I2C interrupt never in boot survivability).
//
// The stack (IntelXe2Stack) makes this after the device's probe() and routes the device's tile-0 sources to it: MERT (GFX_MSTR_IRQ
// bit 13) and I2C (bit 12). Suspend puts the I2C controller in D3hot and refuses telemetry reads; resume does the reverse.
//
// Threading: start, stop, suspend and resume one at a time from the owner, while no interrupt is routed here (the stack publishes the
// object after start() and withdraws it before stop()). mert_interrupt, i2c_interrupt and after_interrupt from interrupt context. The
// worker's routine and suspend/resume/stop exclude each other with one mutex, so an AMC request never runs on a powered-down controller.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/I2c/DesignWareI2c.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2I2c.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Nvm.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Soc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Survivability.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

struct Xe2ServicesParts {
  IntelXe2Mmio* mmio = nullptr;
  driver::ITimeSource* time = nullptr;
  IXe2WedgeSink* wedge = nullptr;                   // the device's owner (the stack)
  IntelXe2Survivability* survivability = nullptr;   // the device's (always made by its probe)
  const Xe2Identity* identity = nullptr;            // at least the platform (in boot survivability nothing else is known)
};

struct Xe2ServicesOptions {
  bool worker = true;   // start the worker thread (false: the thread halves run only from pump())
};

// What start() found or did not find, part by part.
enum class Xe2I2cBusState : uint8_t {
  Absent,        // no controller (platform, cookie, or not allowed)
  Ready,         // the DesignWare master is initialised
  NoCounts,      // the firmware left no clock counts (0 or all-ones): the bus is not started (request R2, gap "I2C bus speed")
  NotDesignWare, // the master refused the controller (component type, FIFO depths)
};
const char* i2c_bus_state_name(Xe2I2cBusState state);

struct Xe2ServicesCounters {
  uint32_t mert_interrupts = 0, i2c_interrupts = 0, i2c_not_ours = 0, amc_alerts = 0, amc_failures = 0, amc_wedges = 0;
  uint32_t survivability_entered = 0, mert_wedges = 0, worker_runs = 0;
};

class IntelXe2Services {
 public:
  // The I2C clock counts are the ones the firmware left in the DesignWare count registers (16 bits wide; 0 means not programmed).
  static constexpr uint32_t kFastCountsMax = 0xFFFF;

  IntelXe2Services(const Xe2ServicesParts& parts, const Xe2ServicesOptions& options);
  ~IntelXe2Services();
  IntelXe2Services(const IntelXe2Services&) = delete;
  IntelXe2Services& operator=(const IntelXe2Services&) = delete;

  // Steps 17 and 21 for the parts this platform has. False only for missing parts (nothing is made then); a part that is absent or
  // fails its own probe is simply not offered (the accessors return null, the states say why).
  [[nodiscard]] bool start();
  // Removal: the worker ends, the I2C interrupt is reset (INTx off, the bridge's enable off). Safe in any state.
  void stop();
  // 15.3 step 6 / resume step 4: the I2C controller to D3hot and back (memory and bus master again after D3cold), its interrupt
  // enabled again after the resume; telemetry reads refused while suspended.
  void suspend();
  void resume(bool from_d3cold);

  // Interrupt context: GFX_MSTR_IRQ bit 13 (MERT, steps 1 and 2 of 14.7) and bit 12 (I2C, 15.9). False: no such part here (the caller
  // counts the source as unhandled).
  [[nodiscard]] bool mert_interrupt();
  [[nodiscard]] bool i2c_interrupt();
  // Interrupt context, after the device's handler: wakes the worker when a CSC error asked for runtime survivability (14.5.2).
  void after_interrupt();
  // Runs the worker's routine in the caller if work is pending (no thread, or a poll loop).
  void pump();

  bool started() const { return started_; }
  IntelXe2SocRemapper* remapper() { return remapper_.has_value() ? &*remapper_ : nullptr; }
  IntelXe2Pmt* pmt() { return pmt_.has_value() ? &*pmt_ : nullptr; }
  IntelXe2Mert* mert() { return mert_.has_value() ? &*mert_ : nullptr; }
  IntelXe2Nvm* nvm() { return nvm_.has_value() && nvm_status_ == NvmStatus::Ok ? &*nvm_ : nullptr; }
  NvmStatus nvm_status() const { return nvm_status_; }
  IntelXe2I2c* i2c() { return i2c_.has_value() && i2c_->present() ? &*i2c_ : nullptr; }
  // The bus to the I2C clients (the AMC and the others the endpoint names); null unless bus_state() is Ready.
  II2cMaster* i2c_bus() { return bus_state_ == Xe2I2cBusState::Ready ? &*bus_ : nullptr; }
  Xe2I2cBusState bus_state() const { return bus_state_; }
  // Crescent Island's SoC identifier, read once by start(); empty elsewhere and when it never read the same twice.
  Optional<uint64_t> device_uid() const { return device_uid_; }
  DeviceUidStatus device_uid_status() const { return device_uid_status_; }
  // The last AMC alert processed (status Ok and Unknown before the first).
  AmcResult last_alert() const;
  Xe2ServicesCounters counters() const;

 private:
  static void work_routine(void* context);
  void work();
  void signal_work();
  void start_i2c();
  static void bump(uint32_t& counter) { (void)__atomic_fetch_add(&counter, 1u, __ATOMIC_RELAXED); }

  Xe2ServicesParts parts_;
  Xe2ServicesOptions options_;
  Optional<IntelXe2SocRemapper> remapper_;
  Optional<IntelXe2Pmt> pmt_;
  Optional<IntelXe2Mert> mert_;
  Optional<IntelXe2Nvm> nvm_;
  Optional<IntelXe2I2c> i2c_;
  Optional<IntelXe2I2cRegisters> i2c_registers_;
  Optional<DesignWareI2c> bus_;
  NvmStatus nvm_status_ = NvmStatus::NotProbed;
  Xe2I2cBusState bus_state_ = Xe2I2cBusState::Absent;
  Optional<uint64_t> device_uid_;
  DeviceUidStatus device_uid_status_ = DeviceUidStatus::Unsupported;
  driver::DeferredWork worker_;
  mutable kernel::Mutex work_mutex_;   // the worker's routine against suspend, resume and stop
  bool threaded_ = false;
  bool pending_ = false;               // work asked for (atomic): taken by the worker or pump()
  bool suspended_ = false;      // under work_mutex_
  bool started_ = false;
  AmcResult last_alert_;        // under work_mutex_
  Xe2ServicesCounters counters_;
};

}  // namespace hardware::intel_xe2
