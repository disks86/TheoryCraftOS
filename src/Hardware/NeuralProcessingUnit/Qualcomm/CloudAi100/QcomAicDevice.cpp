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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDevice.hpp"

namespace hardware::qcom_aic {

namespace {

constexpr uint32_t kLinkDown = 0xffffffffu;

const char* pci_text(PciStatus status) {
  switch (status) {
    case PciStatus::Absent:
      return "pci: the function does not answer";
    case PciStatus::WrongBars:
      return "pci: the memory BARs are not the family's (4.1)";
    case PciStatus::BarUnassigned:
      return "pci: a BAR the driver needs has no address";
    case PciStatus::BarTooSmall:
      return "pci: the MHI or DBC BAR is too small";
    case PciStatus::Ok:
      break;
  }
  return "pci: probe failed";
}

const char* no_firmware_text(Family family) {
  return family == Family::Aic200 ? "no firmware: qcom/aic200/sbl.bin" : "no firmware: qcom/aic100/sbl.bin";
}

const char* mhi_text(MhiStatus status, const char* link_down, const char* other) { return status == MhiStatus::LinkDown ? link_down : other; }

}  // namespace

const char* QcomAicDevice::phase_name(Phase phase) {
  switch (phase) {
    case Phase::Stopped:
      return "stopped";
    case Phase::PowerUp:
      return "power-up";
    case Phase::WaitEnvironment:
      return "waiting for the execution environment";
    case Phase::Sbl:
      return "SBL";
    case Phase::Online:
      return "online";
    case Phase::Crashed:
      return "crashed";
    case Phase::Failed:
      return "failed";
    case Phase::Suspended:
      return "suspended";
  }
  return "unknown";
}

QcomAicDevice::Card::Card(driver::IRegisterSpace& mhi_space, driver::IRegisterSpace& dbc_space, driver::ITimeSource& time,
                          allocators::IAllocator& allocator, const FamilyConfig& config, driver::IFirmwareSource* firmware, const Options& options,
                          IQcomAicControlEvents* events)
    : sahara_dumps(allocator, kQcomAicDumpLimit),
      ssr_dumps(allocator, kQcomAicDumpLimit),
      rddm_dumps(allocator, options.rddm_bytes),
      rddm(allocator, options.rddm_bytes, options.rddm_segment_bytes),
      mhi(mhi_space, time, allocator, config),
      data(dbc_space, time, allocator, options.polled_datapath),
      sahara(mhi, allocator, config, firmware, &sahara_dumps),
      boot_log(mhi, allocator),
      boot_timesync(mhi, allocator, options.clock),
      control(mhi, time, allocator, events, options.control_timeout_us),
      manage(control, data, mhi, time, allocator),
      ssr(mhi, data, allocator, &ssr_dumps),
      ras(mhi, allocator),
      periodic(mhi, allocator, options.clock) {}

QcomAicDevice::QcomAicDevice(const driver::DriverServices& services, const PciDeviceInfo& function, const Options& options)
    : services_(services), function_(function), options_(options) {}

QcomAicDevice::Counters QcomAicDevice::counters() {
  kernel::ScopedMutex guard(device_mutex_);
  Counters c = counters_;
  c.interrupts = __atomic_load_n(&counters_.interrupts, __ATOMIC_RELAXED);
  return c;
}

bool QcomAicDevice::fail(const char* text) {
  set_status(text);
  set_phase(Phase::Failed);
  return false;
}

// ----------------------------------------------------------------------------------------------------------------------------------- listener

void QcomAicDevice::on_execution_environment(reg::ExecEnv ee) {
  uint32_t bit = 0;
  if (ee == reg::ExecEnv::Sbl) bit = kSeenSbl;
  if (ee == reg::ExecEnv::Amss) bit = kSeenAmss;
  if (ee == reg::ExecEnv::Rddm) bit = kSeenRddm;
  if (bit) __atomic_fetch_or(&seen_, bit, __ATOMIC_ACQ_REL);
}

void QcomAicDevice::on_mhi_state(uint8_t state) {
  if (state == static_cast<uint8_t>(reg::MhiState::SysErr)) __atomic_fetch_or(&seen_, uint32_t{kSeenSysErr}, __ATOMIC_ACQ_REL);
}

void QcomAicDevice::on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) {
  Card* card = card_.get();
  if (!card) [[unlikely]] return;
  IQcomAicChannelClient* client = nullptr;
  switch (channel & ~1u) {
    case reg::kChannelSahara:
      client = &card->sahara;
      break;
    case reg::kChannelSsr:
      client = &card->ssr;
      break;
    case reg::kChannelControl:
      client = &card->control;
      break;
    case reg::kChannelLogging:
      client = &card->boot_log;
      break;
    case reg::kChannelStatus:
      client = &card->ras;
      break;
    case reg::kChannelTimesync:
      client = &card->boot_timesync;
      break;
    case reg::kChannelTimesyncPeriodic:
      client = &card->periodic;
      break;
    default:
      return;   // a channel this unit never starts: nothing can complete on it
  }
  client->on_transfer(channel, cookie, bytes, code);
}

void QcomAicDevice::on_orphan_deactivate(uint32_t dbc_id) {
  if (Card* card = card_.get()) card->manage.on_orphan_deactivate(dbc_id);
}

// ------------------------------------------------------------------------------------------------------------------------------- start, stop

bool QcomAicDevice::start() {
  kernel::ScopedMutex guard(device_mutex_);
  if (card_) return phase() == Phase::Online;
  if (!services_.allocator || !services_.time || !services_.pci) [[unlikely]] return fail("missing services (allocator, time or PCI)");
  id_ = find_device(function_.vendor_id, function_.device_id);
  if (!id_) [[unlikely]] return fail("not a Cloud AI 100 device ID");
  config_ = &family_config(id_->family);
  pci_.emplace(*services_.pci, function_.address);
  const PciStatus probed = pci_.value().probe(*config_);
  if (probed != PciStatus::Ok) [[unlikely]] {
    release_function();
    return fail(pci_text(probed));
  }
  pci_.value().enable();   // 7.1 step 2: decoding, bus mastering, the DMA claimed
  driver::IRegisterSpace* mhi_space = driver::driver_register_space(services_, pci_.value().mhi_base(), kMhiBarMinimum, mhi_storage_);
  driver::IRegisterSpace* dbc_space = driver::driver_register_space(services_, pci_.value().dbc_base(), kDbcBarMinimum, dbc_storage_);
  if (!mhi_space || !dbc_space) [[unlikely]] {
    release_function();
    return fail("pci: the MHI or DBC BAR could not be mapped");
  }
  allocators::IAllocator& allocator = *services_.allocator;
  card_ = UniquePointer<Card>::make(allocator, *mhi_space, *dbc_space, *services_.time, allocator, *config_, services_.firmware, options_,
                                    static_cast<IQcomAicControlEvents*>(this));
  if (!card_) [[unlikely]] {
    release_function();
    return fail("out of memory");
  }
  card_->mhi.set_listener(this);
  session_ids_.emplace(services_.time->now_us() ^ (uint64_t{function_.device_id} << 32));
  MhiStatus status = card_->mhi.map(card_->rddm.enabled());
  if (status != MhiStatus::Ok) [[unlikely]] {
    release_function();
    return fail(mhi_text(status, "MHI: link down", "MHI: BHIOFF or BHIEOFF outside the register block"));
  }
  if (card_->rddm.enabled()) {
    const BhiStatus prepared = card_->rddm.prepare();   // 8.6 step 2
    if (prepared != BhiStatus::Ok) [[unlikely]] {
      release_function();
      return fail(prepared == BhiStatus::NoMemory ? "out of memory (RAM dump buffer)" : "RAM dump: the size needs a vector table over 4 GiB");
    }
  }
  status = card_->mhi.initialize();   // 7.2
  if (status != MhiStatus::Ok) [[unlikely]] {
    release_function();
    return fail("out of memory (MHI structures)");
  }
  (void)attach_interrupt();                                   // false: polled (R2, or no line)
  (void)work_.start("qcom-aic", &QcomAicDevice::on_work, this);   // false: run from poll() and the boot loop
  if (!boot()) [[unlikely]] {
    teardown();
    release_function();
    return false;   // (boot() set the status)
  }
  if (options_.service_thread) {
    __atomic_store_n(&service_stopping_, false, __ATOMIC_RELEASE);
    service_thread_ = kernel::spawn(&QcomAicDevice::service_main, this, "qcom-aic service");
  }
  return true;
}

void QcomAicDevice::stop() {
  stop_threads();
  kernel::ScopedMutex guard(device_mutex_);
  if (!card_ && !pci_.has_value()) return;
  teardown();
  release_function();
  set_phase(Phase::Stopped);
  set_status("stopped");
}

void QcomAicDevice::stop_threads() {
  __atomic_store_n(&service_stopping_, true, __ATOMIC_RELEASE);
  if (service_thread_) {
    (void)kernel::join(service_thread_, 0);
    service_thread_ = nullptr;
  }
  work_.stop();
}

void QcomAicDevice::release_function() {
  detach_interrupt();
  work_.stop();
  card_.reset();   // every protocol closed and the MHI structures freed (the device was reset or never given them)
  if (pci_.has_value()) {
    pci_.value().disable();   // decoding and bus mastering off, DMA released
    pci_.reset();
  }
  session_ids_.reset();
}

// ------------------------------------------------------------------------------------------------------------------------------------ boot

bool QcomAicDevice::boot() {
  set_phase(Phase::PowerUp);
  set_status("booting");
  __atomic_store_n(&seen_, 0u, __ATOMIC_RELEASE);
  if (!power_up_and_load()) [[unlikely]] return false;
  if (phase() != Phase::Failed) set_phase(Phase::WaitEnvironment);
  driver::ITimeSource& time = *services_.time;
  const uint64_t start = time.now_us();
  while (phase() != Phase::Online) {
    const bool progressed = advance();
    if (phase() == Phase::Failed) [[unlikely]] return false;
    if (phase() == Phase::Online) break;
    if (__atomic_load_n(&seen_, __ATOMIC_ACQUIRE) & kSeenSysErr) [[unlikely]] return fail("SYS_ERR during boot");
    if (time.now_us() - start >= options_.boot_timeout_us) [[unlikely]] {
      return fail(phase() == Phase::Sbl ? "boot timed out in SBL (no AMSS)" : "boot timed out waiting for the execution environment");
    }
    if (!progressed) time.delay_us(options_.boot_poll_us);
  }
  ++counters_.boots;
  return true;
}

bool QcomAicDevice::power_up_and_load() {
  QcomAicMhi& mhi = card_->mhi;
  reg::ExecEnv ee = reg::ExecEnv::Pbl;
  // 8.6 step 3: the receive vector before every power-up (a SoC reset or SYS_ERR leaves the BHIe block in an unknown state).
  if (card_->rddm.prepared()) card_->rddm.program(mhi.registers(), mhi.bhie_offset(), session_ids_.value());
  MhiStatus status = mhi.power_up(&ee);   // 7.3 steps 1-3
  if (status == MhiStatus::WrongEnvironment && ee == reg::ExecEnv::Sbl) {
    // 7.9: a card left in SBL (a host reboot that did not reset it).
    ++counters_.sbl_recoveries;
    set_status("card left in SBL: resetting it");
    if (mhi.recover_from_sbl() != MhiStatus::Ok) [[unlikely]] return fail("card left in SBL: no PBL within 25 s of a SoC reset");
    status = mhi.power_up(&ee);
  }
  if (status != MhiStatus::Ok) [[unlikely]] {
    if (status == MhiStatus::WrongEnvironment) return fail("card in an execution environment that cannot be powered up (7.3)");
    return fail(mhi_text(status, "MHI: link down at power-up", "MHI: power-up failed (SYS_ERR reset did not finish)"));
  }
  // 7.3 step 4: the interrupt was attached before power-up (or the card is polled).
  if (ee == reg::ExecEnv::Edl) [[unlikely]] return fail("card in EDL: no EDL image is configured (7.4, 8.7)");
  if (ee == reg::ExecEnv::Pbl && !load_first_stage()) [[unlikely]] return false;
  status = mhi.enter_m0();   // 7.5
  if (status != MhiStatus::Ok) [[unlikely]] {
    if (status == MhiStatus::BadOffset) return fail("MHI: CHDBOFF or ERDBOFF outside the register block");
    return fail(mhi_text(status, "MHI: link down entering M0", "MHI: READY or M0 not reached"));
  }
  // A warm restart (7.3 step 5): the card is in mission mode already and may report no EE event for it.
  if (ee == reg::ExecEnv::Amss) __atomic_fetch_or(&seen_, uint32_t{kSeenAmss}, __ATOMIC_ACQ_REL);
  return true;
}

bool QcomAicDevice::load_first_stage() {
  QcomAicMhi& mhi = card_->mhi;
  uint32_t serial = 0;
  if (mhi.read_serial_number(&serial) != MhiStatus::Ok) [[unlikely]] return fail("MHI: link down reading BHI_SERIALNU");   // 7.4 step 1
  serial_ = serial;
  if (!config_->sbl_image) [[unlikely]] return fail("virtual function in PBL: only the physical function boots the card");
  if (!services_.firmware) return fail(no_firmware_text(config_->family));   // ordinary before the file system is mounted (contract 12)
  ByteBuffer image(*services_.allocator);
  if (!services_.firmware->read(StringView(config_->sbl_image), image)) return fail(no_firmware_text(config_->family));
  set_status("PBL: loading the SBL image");
  BhiError error;
  const BhiStatus loaded =
      config_->sbl_over_bhie
          ? bhie_load(mhi.registers(), mhi.bhie_offset(), *services_.time, *services_.allocator, image.view(), config_->bhie_segment_bytes,
                      session_ids_.value(), &error)
          : bhi_load(mhi.registers(), mhi.bhi_offset(), *services_.time, *services_.allocator, image.view(), session_ids_.value(), &error);
  switch (loaded) {
    case BhiStatus::Ok:
      return true;
    case BhiStatus::LinkDown:
      return fail("PBL: link down during the SBL load");
    case BhiStatus::Timeout:
      return fail("PBL: the SBL load timed out");
    case BhiStatus::Failed:
      return fail("PBL: the card refused the SBL image");
    case BhiStatus::NoMemory:
      return fail("out of memory (SBL image buffer)");
    case BhiStatus::BadImage:
      return fail("PBL: the SBL image is empty or too large");
  }
  return fail("PBL: the SBL load failed");
}

bool QcomAicDevice::advance() {
  Card& c = *card_;
  uint32_t processed = 0;
  (void)c.mhi.process_events(&processed);   // DeviceError is counted in device_errors(); the event was given back
  bool progressed = processed != 0;
  const uint32_t seen = __atomic_fetch_and(&seen_, ~uint32_t{kSeenSbl | kSeenAmss}, __ATOMIC_ACQ_REL);
  if ((seen & kSeenSbl) && phase() == Phase::WaitEnvironment) {
    progressed = true;
    if (!enter_sbl()) [[unlikely]] return true;
  }
  if ((seen & kSeenAmss) && (phase() == Phase::WaitEnvironment || phase() == Phase::Sbl)) {
    progressed = true;
    (void)enter_mission_mode();   // (a failure sets the phase)
  }
  return progressed;
}

bool QcomAicDevice::enter_sbl() {
  Card& c = *card_;
  set_phase(Phase::Sbl);
  set_status("SBL: loading the runtime images");
  for (const reg::ChannelPair& pair : reg::kChannelPairs) {
    if (pair.env != reg::ChannelEnv::Sbl || !family_has_channel(*config_, pair)) continue;
    const MhiStatus started = c.mhi.start_pair(pair.uplink);   // 7.6 steps 1-3
    if (pair.uplink == reg::kChannelSahara) {
      // Without Sahara the card never gets its images: the boot cannot go on.
      if (started != MhiStatus::Ok) [[unlikely]] return fail("SBL: the Sahara channels did not start");
      if (c.sahara.open() != MhiStatus::Ok) [[unlikely]] return fail("SBL: Sahara could not post its buffers");
      continue;
    }
    MhiStatus opened = started;
    if (started == MhiStatus::Ok) opened = pair.uplink == reg::kChannelLogging ? c.boot_log.open() : c.boot_timesync.open();
    if (opened != MhiStatus::Ok) [[unlikely]] ++counters_.service_failures;   // the boot goes on without the log or the time
  }
  return true;
}

void QcomAicDevice::stop_sbl_services() {
  Card& c = *card_;
  for (const reg::ChannelPair& pair : reg::kChannelPairs) {
    if (pair.env != reg::ChannelEnv::Sbl) continue;
    // RESET on both channels; whatever the card answers, the host drops them and their elements come back Invalid.
    (void)c.mhi.reset_channel(pair.uplink);
    (void)c.mhi.reset_channel(pair.downlink);
  }
  c.sahara.close();
  c.boot_log.close();
  c.boot_timesync.close();
}

bool QcomAicDevice::enter_mission_mode() {
  Card& c = *card_;
  // 7.6: read EXECENV again to confirm mission mode; an event that the register does not confirm is ignored.
  reg::ExecEnv ee = reg::ExecEnv::Pbl;
  const MhiStatus read = c.mhi.read_exec_env(&ee);
  if (read != MhiStatus::Ok) [[unlikely]] return fail("AMSS: link down confirming the execution environment");
  if (ee != reg::ExecEnv::Amss) [[unlikely]] return true;
  stop_sbl_services();
  // 7.8.
  if (c.mhi.start_pair(reg::kChannelControl) != MhiStatus::Ok) [[unlikely]] return fail("AMSS: the control channels did not start");
  if (c.control.open() != ControlStatus::Ok) [[unlikely]] return fail("out of memory (control channel)");
  set_status("AMSS: checking the control protocol");
  const ControlStatus up = c.control.bring_up();
  if (up != ControlStatus::Ok) [[unlikely]] {
    switch (up) {
      case ControlStatus::VersionMismatch:
        return fail("control: the card's protocol is not version 5.0 or below (10.2.6)");
      case ControlStatus::Timeout:
        return fail("control: no answer to STATUS");
      case ControlStatus::DeviceStatus:
        return fail("control: the card answered STATUS with an error");
      case ControlStatus::NoMemory:
        return fail("out of memory (control request)");
      default:
        return fail("control: bring-up failed");
    }
  }
  c.data.set_online(true);   // 7.8 step 4
  // The other AMSS protocols start independently (7.8): a failure leaves the card usable without that service.
  const uint32_t failures_before = counters_.service_failures;
  for (const reg::ChannelPair& pair : reg::kChannelPairs) {
    if (pair.env != reg::ChannelEnv::Amss || !family_has_channel(*config_, pair)) continue;
    if (pair.uplink != reg::kChannelSsr && pair.uplink != reg::kChannelStatus && pair.uplink != reg::kChannelTimesyncPeriodic) continue;
    MhiStatus opened = c.mhi.start_pair(pair.uplink);
    if (opened == MhiStatus::Ok) {
      if (pair.uplink == reg::kChannelSsr) opened = c.ssr.open();
      else if (pair.uplink == reg::kChannelStatus) opened = c.ras.open();
      else opened = c.periodic.open();
    }
    if (opened != MhiStatus::Ok) [[unlikely]] ++counters_.service_failures;
  }
  const QcomAicRas::Counters ras = c.ras.counters();
  const QcomAicSsr::Counters ssr = c.ssr.counters();
  ras_resets_seen_ = ras.soc_resets;
  ssr_resets_seen_ = ssr.soc_resets;
  set_phase(Phase::Online);
  set_status(counters_.service_failures != failures_before ? "running (a service channel did not start)" : "running");
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------- errors, resets

void QcomAicDevice::teardown() {
  if (!card_) return;
  Card& c = *card_;
  // 15.3 step 1: OFFLINE, every waiter woken (control and data path), every DBC released.
  c.data.set_online(false);
  c.control.set_offline();
  c.data.release_all(QcomAicDataPath::Reason::Offline);
  // 15.3 steps 2-3: RESET, the channels dropped (their elements come back Invalid), the rings emptied. A dead link answers LinkDown or Timeout
  // here; the host side is dropped all the same, which is all that can be done.
  (void)c.mhi.power_down();
  c.sahara.close();
  c.boot_log.close();
  c.boot_timesync.close();
  c.control.close();
  c.ssr.close();
  c.ras.close();
  c.periodic.close();
  // The card was reset: memory that timed-out calls had to keep is no longer read by it.
  c.manage.drop_retired();
  __atomic_store_n(&seen_, 0u, __ATOMIC_RELEASE);
}

bool QcomAicDevice::recover_from_sys_err() {
  ++counters_.sys_errors;
  const reg::ExecEnv ee = card_->mhi.exec_env();
  if (ee == reg::ExecEnv::Pbl || ee == reg::ExecEnv::Edl || ee == reg::ExecEnv::Pthru) ++counters_.fatal_errors;   // logged only (15.3)
  set_status("SYS_ERR: booting the card again");
  teardown();
  return boot();   // 15.3 step 4 (power_up() finds PBL, SBL or AMSS and takes the matching path)
}

bool QcomAicDevice::recover_after_reset() {
  ++counters_.card_resets;
  set_status("card reset: waiting for PBL");
  teardown();
  if (card_->mhi.wait_for_pbl() != MhiStatus::Ok) [[unlikely]] return fail("card reset: no PBL within 25 s");
  return boot();
}

void QcomAicDevice::service_locked() {
  if (!card_) return;
  const Phase p = phase();
  if (p != Phase::Online && p != Phase::Crashed) return;   // Stopped, Suspended, Failed: nothing runs until start(), resume() or reset()
  Card& c = *card_;
  (void)advance();   // the event ring (EE events that arrive while ONLINE change nothing)
  if (p == Phase::Crashed) return;
  // 14.2 thread part.
  uint32_t status_word = 0;
  reg::ExecEnv ee = reg::ExecEnv::Amss;
  MhiStatus read = c.mhi.read_register(reg::kMhiMhistatus, &status_word);
  if (read == MhiStatus::Ok) read = c.mhi.read_exec_env(&ee);
  const QcomAicRas::Counters ras = c.ras.counters();
  const QcomAicSsr::Counters ssr = c.ssr.counters();
  const bool reset_requested = ras.soc_resets != ras_resets_seen_ || ssr.soc_resets != ssr_resets_seen_;
  if (read != MhiStatus::Ok || reset_requested || ee == reg::ExecEnv::Pbl) {
    // 6.1, 6.3, 15.6: the link reads all-ones, a SoC reset was requested (RAS uncorrectable error, SSR dump failure), or the card is back in
    // PBL by itself. The card lost all MHI and DBC state: boot it again.
    (void)recover_after_reset();
    return;
  }
  const uint8_t state = static_cast<uint8_t>(reg::kMhiMhistatus_Mhistate.take(status_word));
  const bool sys_err = (__atomic_load_n(&seen_, __ATOMIC_ACQUIRE) & kSeenSysErr) != 0 ||
                       state == static_cast<uint8_t>(reg::MhiState::SysErr) || reg::kMhiMhistatus_Syserr.take(status_word) != 0;
  if (sys_err) {
    __atomic_fetch_and(&seen_, ~uint32_t{kSeenSysErr}, __ATOMIC_ACQ_REL);
    if (ee == reg::ExecEnv::Rddm) {
      // 14.2: in RDDM the host takes no action on the card beyond collecting the RAM dump when a receive vector was given (8.6 step 5).
      // Nothing works any more, so every waiter is woken and the DBCs are released; reset() brings the card back.
      ++counters_.sys_errors;
      c.data.set_online(false);
      c.control.set_offline();
      c.data.release_all(QcomAicDataPath::Reason::Offline);
      set_phase(Phase::Crashed);
      if (!c.rddm.prepared()) {
        set_status("crashed: the card is in RDDM (reset it to recover)");
        return;
      }
      if (c.rddm.collect(c.mhi.registers(), c.mhi.bhie_offset(), *services_.time, c.rddm_dumps) != BhiStatus::Ok) [[unlikely]] {
        ++counters_.rddm_failures;
        set_status("crashed: the card is in RDDM, its RAM dump failed (reset it to recover)");
        return;
      }
      ++counters_.rddm_dumps;
      set_status("crashed: the card is in RDDM, its RAM dump was collected (reset it to recover)");
      return;
    }
    (void)recover_from_sys_err();
    return;
  }
  (void)c.periodic.tick(services_.time->now_us());   // 13.3 (NotOpen, NoClock and the rest are counted by the protocol)
  if (options_.polled_datapath || !interrupt_attached()) c.data.poll();
}

void QcomAicDevice::poll() {
  (void)work_.pump();   // the thread half of an interrupt that came while no thread runs it (it takes device_mutex_ itself)
  kernel::ScopedMutex guard(device_mutex_);
  if (!card_) return;
  if (!options_.polled_datapath && interrupt_attached()) card_->data.service();
  service_locked();
}

bool QcomAicDevice::reset() {
  stop_threads();
  bool ok = false;
  {
    kernel::ScopedMutex guard(device_mutex_);
    if (!card_) [[unlikely]] return fail("reset: not started");
    teardown();
    card_->mhi.soc_reset();   // 6.3
    ++counters_.card_resets;
    set_status("card reset: waiting for PBL");
    ok = card_->mhi.wait_for_pbl() == MhiStatus::Ok ? boot() : fail("card reset: no PBL within 25 s");
    if (ok) (void)work_.start("qcom-aic", &QcomAicDevice::on_work, this);
  }
  if (ok && options_.service_thread) {
    __atomic_store_n(&service_stopping_, false, __ATOMIC_RELEASE);
    service_thread_ = kernel::spawn(&QcomAicDevice::service_main, this, "qcom-aic service");
  }
  return ok;
}

bool QcomAicDevice::force_crash_dump() {
  kernel::ScopedMutex guard(device_mutex_);
  if (!card_ || phase() != Phase::Online) [[unlikely]] return false;
  QcomAicMhi& mhi = card_->mhi;
  mhi.force_sys_err();   // 8.6 step 4
  bool in_rddm = false;
  (void)driver::IRegisterSpace::poll(*services_.time, QcomAicRddm::kForceTimeoutUs, QcomAicRddm::kPollIntervalUs, [&] {
    reg::ExecEnv ee = reg::ExecEnv::Pbl;
    in_rddm = mhi.read_exec_env(&ee) == MhiStatus::Ok && ee == reg::ExecEnv::Rddm;
    return in_rddm;
  });
  if (!in_rddm) [[unlikely]] return false;   // outside a panic the host only waits (no SoC reset here)
  __atomic_fetch_or(&seen_, uint32_t{kSeenSysErr}, __ATOMIC_ACQ_REL);
  service_locked();   // the RDDM branch: everything released, the dump collected
  return true;
}

void QcomAicDevice::before_reset() {
  stop_threads();
  kernel::ScopedMutex guard(device_mutex_);
  if (!card_) return;
  teardown();   // 15.6: OFFLINE, waiters woken, MHI power-down, local state cleaned
  set_phase(Phase::Stopped);
  set_status("PCI reset in progress");
}

bool QcomAicDevice::after_reset() {
  bool ok = false;
  {
    kernel::ScopedMutex guard(device_mutex_);
    if (!card_) [[unlikely]] return fail("reset: not started");
    ok = boot();   // 15.6: MHI power-up (7.3) and the rest of the boot
    if (ok) (void)work_.start("qcom-aic", &QcomAicDevice::on_work, this);
  }
  if (ok && options_.service_thread) {
    __atomic_store_n(&service_stopping_, false, __ATOMIC_RELEASE);
    service_thread_ = kernel::spawn(&QcomAicDevice::service_main, this, "qcom-aic service");
  }
  return ok;
}

// ----------------------------------------------------------------------------------------------------------------------- suspend, resume

bool QcomAicDevice::suspend() {
  {
    kernel::ScopedMutex guard(device_mutex_);
    if (!card_ || phase() != Phase::Online) [[unlikely]] return false;   // 15.5: not ONLINE
    if (card_->data.busy()) [[unlikely]] return false;                   // 15.5: submissions in flight
  }
  stop_threads();   // the periodic timesync timer stops with the service thread
  kernel::ScopedMutex guard(device_mutex_);
  if (!card_ || phase() != Phase::Online || card_->data.busy()) [[unlikely]] {
    // Something changed while the threads stopped: stay up.
    (void)work_.start("qcom-aic", &QcomAicDevice::on_work, this);
    if (options_.service_thread) {
      __atomic_store_n(&service_stopping_, false, __ATOMIC_RELEASE);
      service_thread_ = kernel::spawn(&QcomAicDevice::service_main, this, "qcom-aic service");
    }
    return false;
  }
  card_->periodic.close();
  teardown();   // OFFLINE, local state cleaned, MHI power-down
  const IPciBus& bus = *services_.pci;
  saved_header_ = pci_save_header(bus, function_.address);
  if (msi_.has_value()) msi_.value().disable();   // the message is programmed again on resume (D3hot may lose it)
  pci_.value().disable();
  (void)pci_set_function_power(bus, function_.address, PciFunctionPowerState::D3Hot);   // false: no PM capability, the function stays in D0
  set_phase(Phase::Suspended);
  set_status("suspended");
  return true;
}

bool QcomAicDevice::resume() {
  bool ok = false;
  {
    kernel::ScopedMutex guard(device_mutex_);
    if (!card_) [[unlikely]] return fail("resume: not started");
    if (phase() != Phase::Suspended) return phase() == Phase::Online;
    const IPciBus& bus = *services_.pci;
    if (pci_set_function_power(bus, function_.address, PciFunctionPowerState::D0)) services_.time->delay_us(kPciD3hotToD0Us);
    pci_restore_header(bus, function_.address, saved_header_);
    pci_.value().enable();
    if (interrupt_attached() && msi_.has_value()) {
      // The message is programmed again (D3hot -> D0 may have lost it); if that fails the card is polled.
      uint64_t address = 0;
      if (!options_.msi || !options_.msi->message_address(irq_vector_, &address) ||
          !msi_.value().enable(function_.address, address, static_cast<uint16_t>(irq_vector_))) [[unlikely]]
        detach_interrupt();
    }
    ok = boot();   // 15.5: the card boots from scratch, as after a reset
    if (ok) (void)work_.start("qcom-aic", &QcomAicDevice::on_work, this);
  }
  if (ok && options_.service_thread) {
    __atomic_store_n(&service_stopping_, false, __ATOMIC_RELEASE);
    service_thread_ = kernel::spawn(&QcomAicDevice::service_main, this, "qcom-aic service");
  }
  return ok;
}

// ----------------------------------------------------------------------------------------------------------------------------- interrupts

bool QcomAicDevice::attach_interrupt() {
  driver::IInterruptLines* lines = services_.interrupts;
  if (!lines || !options_.msi) return false;   // R2: without the message address there is nothing to program
  const Optional<driver::IInterruptLines::MessageLine> line = lines->allocate_message_line();
  if (!line.has_value()) return false;
  uint64_t address = 0;
  if (!options_.msi->message_address(line.value().vector, &address)) return false;
  msi_.emplace(*services_.pci);
  // 4.2: one vector (the 17-vector mode needs a block of 32 the shared layer cannot give: G-MSI17). The card sees one enabled vector and sends
  // every DBC interrupt on vector 0, shared with MHI (16.4).
  if (!msi_.value().enable(function_.address, address, static_cast<uint16_t>(line.value().vector))) {
    msi_.reset();
    return false;
  }
  if (!lines->attach(line.value().number, false, true, &QcomAicDevice::on_interrupt, this, "qcom-aic")) {
    msi_.reset();   // (its destructor turns MSI off again)
    return false;
  }
  irq_line_ = line.value().number;
  irq_vector_ = line.value().vector;
  __atomic_store_n(&irq_attached_, true, __ATOMIC_RELEASE);
  return true;
}

void QcomAicDevice::detach_interrupt() {
  if (__atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE)) {
    services_.interrupts->detach(irq_line_, &QcomAicDevice::on_interrupt, this);
    __atomic_store_n(&irq_attached_, false, __ATOMIC_RELEASE);
  }
  msi_.reset();
}

bool QcomAicDevice::on_interrupt(void* context) {
  // A message interrupt is this function's alone. 14.2 hard part / 14.3 hard part: the DBCs with responses are noted (register reads and
  // atomics only), and the thread half does the rest.
  QcomAicDevice* device = static_cast<QcomAicDevice*>(context);
  __atomic_fetch_add(&device->counters_.interrupts, 1u, __ATOMIC_RELAXED);
  if (Card* card = device->card_.get()) (void)card->data.interrupt();
  device->work_.signal();
  return true;
}

void QcomAicDevice::on_work(void* context) {
  QcomAicDevice* device = static_cast<QcomAicDevice*>(context);
  Card* card = device->card_.get();
  if (!card) [[unlikely]] return;
  // The DBC responses first: they need no device state, and a boot or recovery in progress must not hold them back.
  if (!device->options_.polled_datapath && device->interrupt_attached()) card->data.service();
  if (!device->device_mutex_.try_lock()) return;   // a boot, recovery or suspend runs: it processes the events itself
  device->service_locked();
  device->device_mutex_.unlock();
}

void QcomAicDevice::service_main(void* context) {
  QcomAicDevice* device = static_cast<QcomAicDevice*>(context);
  while (!__atomic_load_n(&device->service_stopping_, __ATOMIC_ACQUIRE)) {
    device->services_.time->delay_us(device->options_.service_interval_us);
    if (__atomic_load_n(&device->service_stopping_, __ATOMIC_ACQUIRE)) break;
    if (device->work_.threaded()) {
      device->work_.signal();
    } else {
      on_work(device);
    }
  }
}

}  // namespace hardware::qcom_aic
