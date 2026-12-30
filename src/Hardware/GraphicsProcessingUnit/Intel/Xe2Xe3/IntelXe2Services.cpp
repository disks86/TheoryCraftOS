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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Services.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

// The master the AMC request goes through when the bus could not be started: every transfer fails, so process_alert() reports
// SendFailed and still re-enables INTx (15.9), instead of leaving the alert's interrupt off for good.
struct NoBus final : II2cMaster {
  bool transfer(uint16_t, ConstByteView, ByteView) override { return false; }
};

// A clock count the firmware left: the DesignWare count registers are 16 bits wide; 0 is "not programmed", all-ones a dead read.
constexpr bool usable_count(uint32_t value) { return value != 0 && value <= IntelXe2Services::kFastCountsMax; }

// DesignWareI2c needs a non-zero input clock, but uses it only for a count or an SDA hold time it is not given: every count is given
// below and the hold time is the register value or nothing, so the clock is never used (15.9 and the Linux tree do not give it).
constexpr uint32_t kClockNeverUsedHz = 1;

// The master's configuration from what the firmware left in the controller (15.9 gives no input clock, so no count is computed).
DesignWareI2c::Config read_bus_config(IntelXe2I2cRegisters& regs) {
  DesignWareI2c::Config c;
  c.clock_hz = kClockNeverUsedHz;
  c.bus_hz = 400000;   // fast mode: fast-mode plus (1 MHz, 15.9) needs request R2
  c.ss_hcnt = regs.read32(dw_i2c::kSsHcnt);
  c.ss_lcnt = regs.read32(dw_i2c::kSsLcnt);
  c.fs_hcnt = regs.read32(dw_i2c::kFsHcnt);
  c.fs_lcnt = regs.read32(dw_i2c::kFsLcnt);
  const uint32_t hold = regs.read32(dw_i2c::kSdaHold);
  c.sda_hold_register = hold == 0xFFFFFFFFu ? 0 : hold;
  c.sda_hold_ns = 0;
  return c;
}

}  // namespace

const char* i2c_bus_state_name(Xe2I2cBusState state) {
  switch (state) {
    case Xe2I2cBusState::Absent: return "absent";
    case Xe2I2cBusState::Ready: return "ready";
    case Xe2I2cBusState::NoCounts: return "no clock counts";
    case Xe2I2cBusState::NotDesignWare: return "not a DesignWare controller";
  }
  return "?";
}

IntelXe2Services::IntelXe2Services(const Xe2ServicesParts& parts, const Xe2ServicesOptions& options) : parts_(parts), options_(options) {}

IntelXe2Services::~IntelXe2Services() { stop(); }

bool IntelXe2Services::start() {
  if (started_) [[unlikely]] return false;
  if (!parts_.mmio || !parts_.time || !parts_.wedge || !parts_.survivability || !parts_.identity) [[unlikely]] return false;
  if (parts_.identity->platform >= Xe2Platform::Count) [[unlikely]] return false;
  IntelXe2Mmio& mmio = *parts_.mmio;
  IntelXe2Survivability& surv = *parts_.survivability;
  const Xe2Platform platform = parts_.identity->platform;
  const Xe2PlatformProperties& p = platform_properties(platform);

  // Step 17: the remapper and what reads through it.
  if (surv.allowed(Xe2Service::SocRemapper)) {
    remapper_.emplace(mmio, platform);
    // Telemetry is Battlemage's only: Crescent Island has the field, but no source says what to read through it (14.7, 19.3).
    if (p.soc_remapper_telemetry) {
      pmt_.emplace(mmio, *remapper_, platform);
      if (!pmt_->supported()) pmt_.reset();
    }
  }
  if (p.sysctrl_ras_mert) {
    // The UID is the SoC's and readable in either state; the MERT only translates VF accesses, so it runs with the memory managers.
    uint64_t uid = 0;
    device_uid_status_ = read_device_uid(mmio, platform, false, &uid);
    if (device_uid_status_ == DeviceUidStatus::Ok) device_uid_ = uid;
    if (surv.allowed(Xe2Service::MemoryManager)) mert_.emplace(mmio, *parts_.time, *parts_.wedge, platform);
  }

  // Step 21: the flash, then the I2C controller.
  NvmOptions nvm_options_value;
  if (surv.allowed(Xe2Service::Nvm) && nvm_options(*parts_.identity, mmio, surv.fdo_mode(), &nvm_options_value)) {
    nvm_.emplace(mmio, *parts_.time);
    nvm_status_ = nvm_->probe(nvm_options_value);
  }
  start_i2c();

  // Without a thread (none asked for, or none could start) the routine runs from pump().
  threaded_ = options_.worker && worker_.start("xe2-services", &IntelXe2Services::work_routine, this);
  started_ = true;
  // A request recorded before the worker existed (a CSC error during the probe) is carried out now.
  if (surv.pending()) signal_work();
  return true;
}

void IntelXe2Services::start_i2c() {
  IntelXe2Survivability& surv = *parts_.survivability;
  if (!surv.allowed(Xe2Service::I2c)) return;
  i2c_.emplace(*parts_.mmio, parts_.identity->platform, parts_.survivability);
  if (!i2c_->probe()) {
    i2c_.reset();
    return;
  }
  // The interrupt is reset before anything can raise it, and enabled once the handler (the device's, which routes bit 12 here) runs;
  // interrupt_usable() leaves it off in boot survivability (15.6) and when the endpoint says it is not wired.
  i2c_->irq_reset();
  i2c_registers_.emplace(*parts_.mmio, *parts_.time);
  const DesignWareI2c::Config config = read_bus_config(*i2c_registers_);
  const bool counts = usable_count(config.ss_hcnt) && usable_count(config.ss_lcnt) && usable_count(config.fs_hcnt) &&
                      usable_count(config.fs_lcnt);
  if (!counts) [[unlikely]] {
    bus_state_ = Xe2I2cBusState::NoCounts;
  } else {
    bus_.emplace(*i2c_registers_);
    bus_state_ = bus_->initialize(config) ? Xe2I2cBusState::Ready : Xe2I2cBusState::NotDesignWare;
    if (bus_state_ != Xe2I2cBusState::Ready) [[unlikely]] bus_.reset();
  }
  i2c_->irq_postinstall();
}

void IntelXe2Services::stop() {
  // The worker ends first (after a run in progress), so nothing touches the parts while they go.
  worker_.stop();
  threaded_ = false;
  __atomic_store_n(&pending_, false, __ATOMIC_RELEASE);
  kernel::ScopedMutex guard(work_mutex_);
  if (i2c_.has_value()) i2c_->irq_reset();
  bus_.reset();
  i2c_registers_.reset();
  i2c_.reset();
  nvm_.reset();
  mert_.reset();
  pmt_.reset();
  remapper_.reset();
  nvm_status_ = NvmStatus::NotProbed;
  bus_state_ = Xe2I2cBusState::Absent;
  device_uid_.reset();
  device_uid_status_ = DeviceUidStatus::Unsupported;
  suspended_ = false;
  started_ = false;
}

void IntelXe2Services::suspend() {
  if (!started_) return;
  kernel::ScopedMutex guard(work_mutex_);
  suspended_ = true;
  if (pmt_.has_value()) pmt_->set_runtime_suspended(true);
  if (i2c_.has_value()) {
    i2c_->irq_reset();
    i2c_->suspend();
  }
}

void IntelXe2Services::resume(bool from_d3cold) {
  if (!started_) return;
  bool alert = false;
  {
    kernel::ScopedMutex guard(work_mutex_);
    if (i2c_.has_value()) {
      i2c_->resume(from_d3cold);
      // After D3cold the controller lost its programming: the master is set up again with the counts it had (the firmware's).
      if (from_d3cold && bus_.has_value() && !bus_->initialize(read_bus_config(*i2c_registers_))) [[unlikely]] {
        bus_.reset();
        bus_state_ = Xe2I2cBusState::NotDesignWare;
      }
      i2c_->irq_postinstall();
      alert = i2c_->alert_pending();
    }
    if (pmt_.has_value()) pmt_->set_runtime_suspended(false);
    suspended_ = false;
  }
  // An alert that arrived just before the suspend was held back: it is asked about now.
  if (alert) signal_work();
}

bool IntelXe2Services::mert_interrupt() {
  if (!mert_.has_value()) return false;
  bump(counters_.mert_interrupts);
  mert_->handle_interrupt();
  signal_work();   // a wedge it recorded is declared from the worker (IXe2WedgeSink is thread context)
  return true;
}

bool IntelXe2Services::i2c_interrupt() {
  if (!i2c_.has_value()) return false;
  bump(counters_.i2c_interrupts);
  // The device's handler saw GFX_MSTR_IRQ bit 12 (that is why it reported the source): the controller's handler is given that bit.
  const I2cIrqResult r = i2c_->handle_interrupt(reg::kI2cIrq);
  if (r == I2cIrqResult::NotOurs) bump(counters_.i2c_not_ours);
  if (r == I2cIrqResult::AlertPending) signal_work();
  return true;
}

void IntelXe2Services::after_interrupt() {
  if (parts_.survivability && parts_.survivability->pending()) signal_work();
}

void IntelXe2Services::signal_work() {
  __atomic_store_n(&pending_, true, __ATOMIC_RELEASE);
  if (threaded_) worker_.signal();
}

void IntelXe2Services::pump() {
  if (__atomic_exchange_n(&pending_, false, __ATOMIC_ACQ_REL)) work();
}

void IntelXe2Services::work_routine(void* context) {
  auto* self = static_cast<IntelXe2Services*>(context);
  if (__atomic_exchange_n(&self->pending_, false, __ATOMIC_ACQ_REL)) self->work();
}

void IntelXe2Services::work() {
  kernel::ScopedMutex guard(work_mutex_);
  bump(counters_.worker_runs);
  if (parts_.survivability && parts_.survivability->process_pending()) bump(counters_.survivability_entered);
  if (mert_.has_value() && mert_->process_pending()) bump(counters_.mert_wedges);
  // The AMC is asked only while the controller is powered; a held-back alert stays pending and resume() wakes the worker again.
  if (suspended_ || !i2c_.has_value() || !i2c_->alert_pending()) return;
  bump(counters_.amc_alerts);
  NoBus no_bus;
  II2cMaster& bus = bus_.has_value() ? static_cast<II2cMaster&>(*bus_) : static_cast<II2cMaster&>(no_bus);
  last_alert_ = i2c_->process_alert(bus, *parts_.time, *parts_.wedge);
  if (last_alert_.status != AmcStatus::Ok) [[unlikely]] bump(counters_.amc_failures);
  if (last_alert_.wedged) bump(counters_.amc_wedges);
}

AmcResult IntelXe2Services::last_alert() const {
  kernel::ScopedMutex guard(work_mutex_);
  return last_alert_;
}

Xe2ServicesCounters IntelXe2Services::counters() const {
  auto load = [](const uint32_t& c) { return __atomic_load_n(&c, __ATOMIC_RELAXED); };
  Xe2ServicesCounters out;
  out.mert_interrupts = load(counters_.mert_interrupts);
  out.i2c_interrupts = load(counters_.i2c_interrupts);
  out.i2c_not_ours = load(counters_.i2c_not_ours);
  out.amc_alerts = load(counters_.amc_alerts);
  out.amc_failures = load(counters_.amc_failures);
  out.amc_wedges = load(counters_.amc_wedges);
  out.survivability_entered = load(counters_.survivability_entered);
  out.mert_wedges = load(counters_.mert_wedges);
  out.worker_runs = load(counters_.worker_runs);
  return out;
}

}  // namespace hardware::intel_xe2
