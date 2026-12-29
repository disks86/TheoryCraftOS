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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {

namespace {

constexpr uint32_t kStraps = 0x101000;
// The PMC units the deferred work services (14.1): PFIFO (14.3), PTIMER (14.10), GPIO/AUX (14.7), LTC (14.6), PBUS (14.9), PRIVRING
// (14.8). The engines that are not brought up (PGRAPH, the copy and video engines, the PMU, the display) stay masked: an unhandled bit
// re-fires at once.
constexpr uint32_t kServicedUnits =
    reg::kIntrPfifo | reg::kIntrPtimer | reg::kIntrGpioI2c | reg::kIntrLtc | reg::kIntrPbus | reg::kIntrPrivring;
// A fence wait polls this often while nothing interrupts.
constexpr uint64_t kWaitPollUs = 50;

}  // namespace

const char* nvf_start_step_name(NvFermiStartStep step) {
  switch (step) {
    case NvFermiStartStep::None: return "none";
    case NvFermiStartStep::Identify: return "identify";
    case NvFermiStartStep::ByteOrder: return "byte order";
    case NvFermiStartStep::Post: return "DEVINIT";
    case NvFermiStartStep::Pmc: return "PMC";
    case NvFermiStartStep::Ptimer: return "PTIMER";
    case NvFermiStartStep::Fuses: return "fuses";
    case NvFermiStartStep::Memory: return "memory layout";
    case NvFermiStartStep::Thermal: return "thermal";
    case NvFermiStartStep::Clocks: return "clocks";
    case NvFermiStartStep::MemorySpaces: return "BAR spaces";
    case NvFermiStartStep::Pfifo: return "PFIFO";
    case NvFermiStartStep::Interrupts: return "interrupts";
    case NvFermiStartStep::Done: return "done";
  }
  return "?";
}

NvFermiStatus NvFermiDevice::fail(NvFermiStartStep step, NvFermiStatus status, const char* text) {
  // Roll back what start() changed: PFIFO and the memory, the line, both interrupt trees disarmed and the engines as they were found.
  stop_driving();
  // A GPU that went away (BOOT0 all-ones) is left alone; a unit that reported NoDevice on a live bus (PFIFO without PBDMAs) is not that.
  if (step > NvFermiStartStep::Pmc && bar0_.read32(reg::kBoot0) != 0xffffffffu) {
    nvf_pmc_interrupt_disarm(bar0_);
    bar0_.write32(reg::kPmcEnable, saved_enables_);
  }
  failed_ = step;
  status_ = text;
  set_tier(NvFermiTier::Off);
  return status;
}

NvFermiStatus NvFermiDevice::master_setup() {
  nvf_pmc_interrupt_disarm(bar0_);
  nvf_pbus_init(bar0_);
  nvf_privring_init(chip_, bar0_);
  return nvf_ptimer_init(bar0_, crystal_khz_);
}

NvFermiStatus NvFermiDevice::post(const NvFermiDeviceConfig& config) {
  // 7.1 step 2 / 7.2: the POST test first; the image is shadowed only when the scripts must run.
  bool needs_post = config.force_post;
  if (!needs_post) {
    const NvFermiStatus tested = nvf_needs_post(chip_, bar0_, &needs_post);
    if (tested != NvFermiStatus::Ok) [[unlikely]] return tested;
  }
  if (!needs_post) {
    devinit_ = NvFermiDevinitReport{};
    devinit_.step = NvFermiDevinitStep::Posted;
    return NvFermiStatus::Ok;
  }
  const NvFermiStatus loaded = vbios_.load(bar0_, chip_, nvf_crystal_khz(bar0_.read32(kStraps)), config.vbios);
  if (loaded != NvFermiStatus::Ok) [[unlikely]] return loaded;
  const NvFermiStatus ran = nvf_devinit(chip_, bar0_, time_, vbios_, config.force_post, &devinit_);
  // The image is needed only for the run; the display tables are read again when the display is brought up.
  vbios_.clear();
  return ran;
}

NvFermiStatus NvFermiDevice::start(const NvFermiDeviceConfig& config) {
  if (running()) return NvFermiStatus::Ok;
  failed_ = NvFermiStartStep::None;
  stats_ = NvFermiInterruptStats{};
  __atomic_store_n(&fast_claimed_, 0u, __ATOMIC_RELAXED);
  __atomic_store_n(&fast_ignored_, 0u, __ATOMIC_RELAXED);

  // 7.1 step 1.
  NvFermiStatus status = nvf_identify(bar0_, &chip_);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    return fail(NvFermiStartStep::Identify, status, status == NvFermiStatus::NoDevice ? "no device: BAR0 reads all-ones" : "not a Fermi chip");
  }
  status = nvf_set_byte_order(bar0_, config.big_endian_host);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::ByteOrder, status, "the byte order switch did not take");
  // Step 2.
  status = post(config);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    const char* text = status == NvFermiStatus::NoDevice     ? "no device: BAR0 reads all-ones"
                       : status == NvFermiStatus::NoFirmware ? "not posted: no VBIOS image or init table to run"
                       : status == NvFermiStatus::NoSpace    ? "not posted: out of memory for the VBIOS image"
                                                             : "not posted: a VBIOS init script failed";
    return fail(NvFermiStartStep::Post, status, text);
  }
  // Steps 3 and 4.
  saved_enables_ = bar0_.read32(reg::kPmcEnable);
  status = nvf_pmc_enable_all(bar0_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Pmc, status, "no device: the engine enables read all-ones");
  crystal_khz_ = nvf_crystal_khz(bar0_.read32(kStraps));
  status = master_setup();
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Ptimer, status, "PTIMER could not be programmed");
  nvf_pcie_init(bar0_, config.pcie);
  fuses_ = nvf_engine_fuses(bar0_);
  if (fuses_.raw == 0xffffffffu) [[unlikely]] return fail(NvFermiStartStep::Fuses, NvFermiStatus::NoDevice, "no device: the fuses read all-ones");
  copy_engines_ = nvf_usable_copy_engines(chip_, fuses_);
  // Step 5: the memory size and layout.
  status = nvf_fb_detect(chip_, bar0_, &fb_);
  if (status == NvFermiStatus::Ok) status = nvf_ltc_read_layout(chip_, bar0_, &ltc_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Memory, status, "the memory configuration could not be read");
  // Step 7: the sensor and the clocks the VBIOS set.
  status = nvf_therm_init(bar0_, time_, &therm_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Thermal, status, "the temperature sensor could not be set up");
  status = nvf_clock_read_all(chip_, bar0_, crystal_khz_, &clocks_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Clocks, status, "the clocks could not be read");

  if (config.bar1 == nullptr || config.instance_view.empty()) {
    failed_ = NvFermiStartStep::Done;
    set_tier(NvFermiTier::Probe);
    status_ = "identified: engines, memory size, sensor and clocks read (not driven: no BAR1 or instance aperture)";
    return NvFermiStatus::Ok;
  }
  // Steps 6 and 8 (PFIFO) and the interrupts; start_driving() has already rolled itself back when it fails.
  return start_driving(config);
}

NvFermiStatus NvFermiDevice::start_driving(const NvFermiDeviceConfig& config) {
  if (config.bar1->length() < kNvfBar1Window) [[unlikely]] {
    return fail(NvFermiStartStep::MemorySpaces, NvFermiStatus::BadArgument, "BAR1 window too small for the USERD array");
  }
  // Step 6: the MMU, the BAR spaces, instance memory, the comptag RAM.
  memory_ = UniquePointer<NvFermiMemory>::make(allocator_, allocator_, chip_, bar0_, time_);
  if (!memory_) [[unlikely]] return fail(NvFermiStartStep::MemorySpaces, NvFermiStatus::NoSpace, "out of memory for the memory manager");
  NvFermiMemoryConfig memory;
  memory.fb = fb_;
  memory.bars = config.bars;
  memory.instance_bytes = config.instance_bytes;
  memory.instance_view = config.instance_view;
  memory.ltc = ltc_;
  NvFermiStatus status = memory_->start(memory);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    return fail(NvFermiStartStep::MemorySpaces, status, "the BAR1/BAR2 spaces or instance memory could not be set up");
  }
  // Step 8: PFIFO.
  fifo_ = UniquePointer<NvFermiFifo>::make(allocator_, allocator_, chip_, bar0_, *config.bar1, time_, *memory_,
                                          static_cast<INvFermiEngineRecovery&>(*this));
  if (!fifo_) [[unlikely]] return fail(NvFermiStartStep::Pfifo, NvFermiStatus::NoSpace, "out of memory for PFIFO");
  NvFermiFifoConfig fifo;
  fifo.userd_bar1 = kNvfUserdBar1;
  status = fifo_->start(fifo);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Pfifo, status, "PFIFO could not be started");

  // The interrupts: the deferred work (a thread, or pumped), the line (or polling), then the PMC trees (14.1).
  (void)work_.start("nv-fermi", &NvFermiDevice::on_work, this);
  lines_ = config.interrupts;
  line_ = config.line;
  msi_ = config.msi;
  set_tier(NvFermiTier::Driving);   // the deferred work may run from here
  const uint32_t armed = nvf_pmc_handled_mask(chip_, copy_engines_, false, false) & kServicedUnits;
  __atomic_store_n(&armed_, armed, __ATOMIC_RELEASE);
  if (lines_ != nullptr) {
    line_attached_ = lines_->attach(line_, config.line_level, true, &NvFermiDevice::on_interrupt, this, "nv-fermi");
  }
  nvf_pmc_interrupt_arm(bar0_, armed);
  if (msi_) nvf_msi_rearm(chip_, bar0_);
  failed_ = NvFermiStartStep::Done;
  status_ = line_attached_ ? "running: PFIFO and channels (interrupt line); PGRAPH, copy, video and display not brought up"
                           : "running: PFIFO and channels (polled); PGRAPH, copy, video and display not brought up";
  return NvFermiStatus::Ok;
}

void NvFermiDevice::stop_driving() {
  // Nothing may enter the fast routine or the deferred work once the objects below go.
  __atomic_store_n(&armed_, 0u, __ATOMIC_RELEASE);
  if (line_attached_) lines_->detach(line_, &NvFermiDevice::on_interrupt, this);
  line_attached_ = false;
  lines_ = nullptr;
  work_.stop();
  if (!memory_ && !fifo_) return;
  nvf_pmc_interrupt_disarm(bar0_);
  kernel::ScopedMutex guard(lock_);
  if (fifo_) fifo_->stop();
  fifo_.reset();
  if (memory_) memory_->stop();
  memory_.reset();
}

void NvFermiDevice::set_tier(NvFermiTier tier) {
  kernel::ScopedMutex guard(lock_);
  tier_ = tier;
}

void NvFermiDevice::stop() {
  if (!running()) return;
  stop_driving();
  nvf_pmc_interrupt_disarm(bar0_);
  set_tier(NvFermiTier::Off);
  status_ = "stopped";
}

NvFermiStatus NvFermiDevice::temperature(uint32_t* celsius) {
  *celsius = 0;
  if (!running()) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_therm_temperature(bar0_, therm_, celsius);
}

// ---- The driving tier ----

NvFermiStatus NvFermiDevice::create_channel(const NvFermiChannelConfig& config, uint32_t* id) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  return fifo_->create_channel(config, id);
}

NvFermiStatus NvFermiDevice::destroy_channel(uint32_t id) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  return fifo_->destroy_channel(id);
}

NvFermiStatus NvFermiDevice::submit(uint32_t id, const NvFermiSubmission& submission, uint64_t* fence) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  return fifo_->submit(id, submission, fence);
}

NvFermiStatus NvFermiDevice::wait_on(uint32_t id, uint32_t other, uint64_t fence) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  return fifo_->wait_on(id, other, fence);
}

driver::FenceStatus NvFermiDevice::wait_fence(uint32_t id, uint64_t fence, uint64_t timeout_us) {
  const uint64_t begin = time_.now_us();
  for (;;) {
    driver::FenceStatus status = driver::FenceStatus::Failed;
    {
      kernel::ScopedMutex guard(lock_);
      if (!driving() || fifo_->channel_state(id) != NvFermiChannelState::Live) [[unlikely]] return driver::FenceStatus::Failed;
      driver::FenceTimeline* timeline = fifo_->timeline(id);
      if (timeline == nullptr || fence == 0 || fence > timeline->last_created()) [[unlikely]] return driver::FenceStatus::Failed;
      fifo_->update_fences();
      status = timeline->wait(fence, 0);
    }
    if (status != driver::FenceStatus::TimedOut) return status;
    if (time_.now_us() - begin >= timeout_us) return driver::FenceStatus::TimedOut;
    pump_interrupts();
    time_.delay_us(kWaitPollUs);
  }
}

NvFermiStatus NvFermiDevice::map_channel(uint32_t id, const NvFermiMapping& mapping, NvFermiMapped* out, uint64_t* va) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiVm* vm = fifo_->channel_vm(id);
  if (vm == nullptr || mapping.bytes == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint64_t alignment = mapping.page_shift > 12 ? uint64_t{1} << mapping.page_shift : uint64_t{memory_->big_page_bytes()};
  const Optional<uint64_t> range = fifo_->allocate_va(id, mapping.bytes, alignment);
  if (!range.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  NvFermiMapping placed = mapping;
  placed.va = range.value();
  const NvFermiStatus status = memory_->map(*vm, placed, out);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    (void)fifo_->release_va(id, placed.va);
    return status;
  }
  *va = placed.va;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiDevice::unmap_channel(uint32_t id, uint64_t va, uint64_t bytes, const NvFermiMapped& mapped) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiVm* vm = fifo_->channel_vm(id);
  if (vm == nullptr) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiStatus status = memory_->unmap(*vm, va, bytes, mapped);
  if (!fifo_->release_va(id, va)) [[unlikely]] return status == NvFermiStatus::Ok ? NvFermiStatus::BadArgument : status;
  return status;
}

Optional<nv_memfifo::NvMemFifoVramBlock> NvFermiDevice::allocate_vram(const nv_memfifo::NvMemFifoVramRequest& request) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return Optional<nv_memfifo::NvMemFifoVramBlock>();
  return memory_->allocate_vram(request);
}

bool NvFermiDevice::release_vram(uint64_t address) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return false;
  return memory_->release_vram(address);
}

// ---- Interrupts ----

bool NvFermiDevice::on_interrupt(void* context) { return static_cast<NvFermiDevice*>(context)->claim(); }

bool NvFermiDevice::claim() {
  const uint32_t armed = __atomic_load_n(&armed_, __ATOMIC_ACQUIRE);
  if (armed == 0) return false;   // starting or stopping: not ours to handle
  const uint32_t stall = bar0_.read32(reg::kPmcIntr0);
  if (stall != 0xffffffffu && (stall & armed) == 0) {
    __atomic_fetch_add(&fast_ignored_, 1u, __ATOMIC_RELAXED);
    return false;   // a shared line: another device's
  }
  // 14.1: disarm both trees (the deferred work reads the status again, dispatches and re-arms). A dead GPU reads all-ones: the deferred
  // work finds that too and leaves the trees disarmed.
  bar0_.write32(reg::kPmcIntrEn0, 0);
  bar0_.write32(reg::kPmcIntrEn1, 0);
  __atomic_fetch_add(&fast_claimed_, 1u, __ATOMIC_RELAXED);
  work_.signal();
  return true;
}

void NvFermiDevice::on_work(void* context) { static_cast<NvFermiDevice*>(context)->service(); }

void NvFermiDevice::service() {
  kernel::ScopedMutex guard(lock_);
  const uint32_t armed = __atomic_load_n(&armed_, __ATOMIC_ACQUIRE);
  if (!driving() || armed == 0) return;
  ++stats_.runs;
  const NvFermiPmcInterrupt pmc = nvf_pmc_interrupt(chip_, bar0_, armed, msi_, *this);
  if (pmc.device_lost) [[unlikely]] {
    stats_.device_lost = true;
    __atomic_store_n(&armed_, 0u, __ATOMIC_RELEASE);
    return;
  }
  if (pmc.masked != 0) [[unlikely]] {
    stats_.masked_units += static_cast<uint32_t>(__builtin_popcount(pmc.masked));
    __atomic_store_n(&armed_, armed & ~pmc.masked, __ATOMIC_RELEASE);
  }
  // 10.11: the channels the PFIFO pass queued.
  if (fifo_->recovery_pending()) {
    const NvFermiRecoveryReport recovery = fifo_->recover();
    ++stats_.recoveries;
    stats_.channels_killed += recovery.channels_killed;
  }
}

void NvFermiDevice::on_unit_interrupt(uint32_t bit) {
  switch (1u << bit) {
    case reg::kIntrPfifo:
      ++stats_.pfifo;
      stats_.last_fifo = fifo_->interrupt();
      break;
    case reg::kIntrPbus:
      ++stats_.pbus;
      (void)nvf_pbus_interrupt(bar0_, &stats_.last_pbus);
      break;
    case reg::kIntrPrivring: {
      ++stats_.privring;
      NvFermiPrivringReport report;
      (void)nvf_privring_interrupt(bar0_, time_, &report);   // a Timeout leaves the bit pending: the next pass tries again
      break;
    }
    case reg::kIntrPtimer: {
      ++stats_.ptimer;
      uint32_t other = 0;
      (void)nvf_ptimer_interrupt(bar0_, &other);
      break;
    }
    case reg::kIntrGpioI2c: {
      ++stats_.gpio;
      NvFermiGpioReport report;
      (void)nvf_gpio_interrupt(bar0_, &report);
      break;
    }
    case reg::kIntrLtc: {
      ++stats_.ltc;
      NvFermiLtcReport report;
      (void)nvf_ltc_interrupt(bar0_, &report);
      break;
    }
    default:
      break;   // not armed (kServicedUnits): nvf_pmc_interrupt never dispatches it
  }
}

void NvFermiDevice::pump_interrupts() {
  if (!line_attached_) (void)claim();
  (void)work_.pump();
}

void NvFermiDevice::poll() {
  if (!driving()) return;
  pump_interrupts();
}

NvFermiInterruptStats NvFermiDevice::interrupt_stats() {
  kernel::ScopedMutex guard(lock_);
  NvFermiInterruptStats copy = stats_;
  copy.fast_claimed = __atomic_load_n(&fast_claimed_, __ATOMIC_RELAXED);
  copy.fast_ignored = __atomic_load_n(&fast_ignored_, __ATOMIC_RELAXED);
  return copy;
}

bool NvFermiDevice::reinit_engine(NvFermiEngine engine) {
  // 10.11 step 3 needs the engine's own initialisation (PGRAPH: 7.7 with its firmware; the copy engines: their Falcon). None of them is
  // brought up by this device yet, so the pulsed engine stays unusable and the recovery reports it (NvFermiRecoveryReport).
  (void)engine;
  return false;
}

}  // namespace hardware::nv_fermi
