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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Device.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Timer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware::nv_nv50 {

namespace mf = nv_memfifo;
namespace vb = nv_vbios;
using S = Nv50FifoStatus;
using U = Nv50IntrUnit;
using E = Nv50Engine;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kAllOnes = 0xffffffffu;

// INTR_0 bits of the units this file owns (5.1), for the storm check.
constexpr uint32_t kIntrFifo = 1u << 8, kIntrGraph = 1u << 12, kIntrTimer = 1u << 20, kIntrGpio = 1u << 21, kIntrBus = 1u << 28;
constexpr uint32_t kIntrMpeg = 1u << 0, kIntrCrypt = 1u << 14;
constexpr uint32_t kIntrHandled = kIntrFifo | kIntrGraph | kIntrTimer | kIntrGpio | kIntrBus;

// The media engines: held in reset after PMC init, until their init after PGRAPH (7.1 step 12) takes those that start out again.
constexpr E kUndriven[] = {E::Pmpeg, E::Pvp, E::Pbsp, E::Pcrypt, E::Msvld, E::Mspdec, E::Msppp, E::Sec, E::Ce0};
// The media engines this unit starts (13.2, 13.4, 8.2).
constexpr Nv50EngineSet kFalconEngines = nv50_engine_bit(E::Msvld) | nv50_engine_bit(E::Mspdec) | nv50_engine_bit(E::Msppp) |
                                         nv50_engine_bit(E::Sec) | nv50_engine_bit(E::Ce0);
constexpr Nv50EngineSet kXtensaEngines = nv50_engine_bit(E::Pvp) | nv50_engine_bit(E::Pbsp);
constexpr Nv50EngineSet kMediaEngines = nv50_engine_bit(E::Pmpeg) | nv50_engine_bit(E::Pcrypt) | kFalconEngines | kXtensaEngines;
// INTR_0 bits of the falcon engines (5.1).
constexpr uint32_t kIntrMsppp = 1u << 0, kIntrSec = 1u << 14, kIntrMsvld = 1u << 15, kIntrMspdec = 1u << 17, kIntrCe0 = 1u << 22;
// and of the xtensa engines (the same bits on VP2 chips).
constexpr uint32_t kIntrBsp = 1u << 15, kIntrVp = 1u << 17;

// The engine whose interrupt is INTR_0 bit `bit` on this chip and has PMC.ENABLE bits; Count for none (5.1 tables).
E engine_of_bit(const Nv50Chip& chip, uint32_t bit) {
  switch (bit) {
    case 0: return chip.video == Nv50VideoGeneration::Vp3 || chip.video == Nv50VideoGeneration::Vp4 ? E::Msppp : E::Pmpeg;
    case 14: return chip.video == Nv50VideoGeneration::Vp2 ? E::Pcrypt : E::Sec;
    case 15: return chip.video == Nv50VideoGeneration::Vp2 ? E::Pbsp : E::Msvld;
    case 17: return chip.video == Nv50VideoGeneration::Vp2 ? E::Pvp : E::Mspdec;
    case 22: return E::Ce0;
    default: return E::Count;
  }
}

bool context_bit(const uint64_t (&bits)[2], uint32_t id) { return id < kNv50Channels && (bits[id / 64] >> (id % 64) & 1) != 0; }

}  // namespace

const char* nv50_start_step_name(Nv50StartStep step) {
  switch (step) {
    case Nv50StartStep::None: return "none";
    case Nv50StartStep::Identify: return "identify";
    case Nv50StartStep::Post: return "devinit";
    case Nv50StartStep::Pmc: return "PMC";
    case Nv50StartStep::Timer: return "PTIMER";
    case Nv50StartStep::Fb: return "PFB";
    case Nv50StartStep::Instmem: return "instance memory";
    case Nv50StartStep::Fifo: return "PFIFO";
    case Nv50StartStep::Graph: return "PGRAPH";
    case Nv50StartStep::Done: return "done";
  }
  return "?";
}

Nv50Device::Nv50Device(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                       INv50VramWindows& windows)
    : allocator_(allocator), bar0_(bar0), time_(time), windows_(windows), vbios_(allocator), therm_(chip_, bar0, time), tag_ranges_(allocator), initial_image_(allocator) {}

bool Nv50Device::fail(Nv50StartStep step, const char* text) {
  failed_step_ = step;
  set_status(text);
  undo();
  return false;
}

void Nv50Device::undo() {
  if (touched_) bar0_.write32(kPmcIntrEn, 0);
  // The display first: its objects live in the instance heap and its scanout in BAR1.
  display_off(false);
  // PCOUNTER first: no domain may still be recording into a channel that is about to be freed.
  pcounter_.shutdown();
  pcounter_status_ = Nv50PcounterStatus::NotConfigured;
  if (touched_) media_stop();
  falcons_.reset();
  xtensas_.reset();
  pmu_.reset();
  touched_ = false;
  if (fifo_) fifo_->stop();
  fifo_.reset();
  if (instmem_) instmem_->stop();
  instmem_.reset();
  flush_page_.release();
  comptags_ = mf::NvMemFifoTagAllocator{};
  tag_ranges_.clear();
  tag_ranges_.shrink_to_fit();
  initial_image_.clear();
  initial_image_.shrink_to_fit();
  if (therm_started_) therm_.stop();
  therm_started_ = false;
  therm_status_ = Nv50ThermStatus::NoSensor;
  vbios_.clear();
  active_ = 0;
}

bool Nv50Device::start(const Nv50DeviceConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  if (running_) [[unlikely]] return true;
  if (suspended_) [[unlikely]] return false;   // resume() or stop() first
  failed_step_ = Nv50StartStep::None;
  stats_ = Nv50InterruptStats{};
  __atomic_store_n(&fast_calls_, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&not_mine_, 0, __ATOMIC_RELAXED);
  for (uint32_t& count : graph_errors_) count = 0;
  for (uint32_t& count : media_errors_) count = 0;
  mpeg_report_ = Nv50MpegInterrupt{};
  crypt_report_ = Nv50CryptInterrupt{};
  falcon_report_ = Nv50FalconInterrupt{};
  xtensa_report_ = Nv50XtensaInterrupt{};
  context_lost_[0] = context_lost_[1] = 0;
  for (uint8_t& count : storm_) count = 0;
  polling_ = false;
  if (!bring_up(config)) return false;
  failed_step_ = Nv50StartStep::Done;
  set_status("running");
  running_ = true;
  return true;
}

bool Nv50Device::bring_up(const Nv50DeviceConfig& config) {
  // Step 1 (1.2) with the fuses of step 4.
  const Nv50IdentifyStatus identified = nv50_identify(bar0_, config.cpu_big_endian, &identity_, &chip_);
  if (identified != Nv50IdentifyStatus::Ok) [[unlikely]] {
    return fail(Nv50StartStep::Identify, identified == Nv50IdentifyStatus::NoDevice ? "identify: device does not answer"
                                         : identified == Nv50IdentifyStatus::NotNv50 ? "identify: not an NV50-family chip"
                                                                                     : "identify: unknown NV50-family chipset");
  }
  if (!identity_.endian_switch_works) [[unlikely]] return fail(Nv50StartStep::Identify, "identify: register byte order cannot be set");
  if (!mf::nvmf_describe_chip(chip_.chipset, &memfifo_)) [[unlikely]] return fail(Nv50StartStep::Identify, "identify: no memory description");

  // Step 2: the VBIOS (C1). A board its VBIOS posted runs without one (the thermal and clock tables then use their defaults); one that
  // needs the scripts cannot.
  {
    nv_vbios::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = config.pci_device_id;
    ids.subsystem_vendor = config.subsystem_vendor;
    ids.subsystem_device = config.subsystem_device;
    vbios_status_ = vbios_.load(bar0_, chip_, identity_, config.vbios, ids);
    if (vbios_status_ == Nv50VbiosStatus::DeviceLost) [[unlikely]] return fail(Nv50StartStep::Identify, "identify: device does not answer");
    if (vbios_status_ == Nv50VbiosStatus::OutOfMemory) [[unlikely]] return fail(Nv50StartStep::Post, nv50_vbios_status_name(vbios_status_));
  }

  // Step 3: devinit (C2): the posted test, the boot scripts and the output scripts when the board needs them, the GPIO reset.
  const Nv50DevinitStatus devinit = nv50_devinit(chip_, bar0_, time_, vbios_, config.force_post, &devinit_);
  if (devinit != Nv50DevinitStatus::Ok) [[unlikely]] {
    // Something may have been written by a script: INTR_EN_0 goes back to 0 on the way out.
    touched_ = devinit_.ran_scripts || devinit_.gpio_reset;
    return fail(Nv50StartStep::Post, nv50_devinit_status_name(devinit));
  }

  // Steps 5-7 and PTHERM.
  if (!pmc_timer_therm(config)) [[unlikely]] return false;
  // I1: the clocks the board booted with, the ceiling of set_performance_level() (the boot voltage carries them). Read once, at the first
  // start.
  if (!boot_clocks_read_) boot_clocks_read_ = nv50_clock_read(chip_, bar0_, identity_.crystal_khz, &boot_clocks_);

  // Step 8: the flush page (one page of system memory the GPU writes during a flush, 7.2 step 2) lives as long as the device runs.
  if (!flush_page_.allocate(allocator_, 0x1000, 0x1000, driver::DmaZone::Anywhere)) [[unlikely]] {
    return fail(Nv50StartStep::Fb, "PFB: out of memory for the flush page");
  }
  const Nv50FbStatus fb = nv50_fb_init(chip_, memfifo_, bar0_, flush_page_.bus(), &fb_);
  if (fb != Nv50FbStatus::Ok) [[unlikely]] return fail(Nv50StartStep::Fb, nv50_fb_status_name(fb));
  gddr5_ = fb_.vram.type == mf::NvMemFifoRamType::Gddr5;
  // 9.2: the compression tag pool (0x100320 + 1 cells; the IGPs have none).
  if (!comptags_.initialize(memfifo_, bar0_, 0, 0)) [[unlikely]] return fail(Nv50StartStep::Fb, "PFB: compression tag count unreadable");

  // Steps 9-10: the instance heap at the top of the first VRAM heap (below nvkm's reserved last MiB), 1 MiB aligned.
  Nv50InstmemConfig im;
  im.bar1_bytes = config.bar1_bytes;
  im.bar3_bytes = config.bar3_bytes;
  im.heap_bytes = config.instmem_bytes != 0 ? config.instmem_bytes : nv50_instmem_default_bytes(config.bar3_bytes);
  im.stolen_base = chip_.integrated ? fb_.vram.stolen_base : 0;
  if (fb_.vram.heap_count == 0 || im.heap_bytes == 0 || fb_.vram.heaps[0].bytes < im.heap_bytes + kMiB) [[unlikely]] {
    return fail(Nv50StartStep::Instmem, "instance memory: VRAM too small for the instance heap");
  }
  im.heap_address = (fb_.vram.heaps[0].end() - im.heap_bytes) & ~(kMiB - 1);
  if (im.heap_address < fb_.vram.heaps[0].start) [[unlikely]] {
    return fail(Nv50StartStep::Instmem, "instance memory: VRAM too small for the instance heap");
  }
  instmem_ = UniquePointer<Nv50Instmem>::make(allocator_, allocator_, memfifo_, bar0_, time_, windows_);
  if (!instmem_) [[unlikely]] return fail(Nv50StartStep::Instmem, "instance memory: out of memory");
  const Nv50InstmemStatus instmem = instmem_->start(im);
  if (instmem != Nv50InstmemStatus::Ok) [[unlikely]] return fail(Nv50StartStep::Instmem, nv50_instmem_status_name(instmem));

  // Step 11. PFIFO is told about the media engines that step 12 starts; one that does not start is taken out again there.
  fifo_ = UniquePointer<Nv50Fifo>::make(allocator_, allocator_, chip_, active_ | (identity_.engines & kMediaEngines), memfifo_, bar0_,
                                        time_, *instmem_);
  if (!fifo_) [[unlikely]] return fail(Nv50StartStep::Fifo, "PFIFO: out of memory");
  const S fifo = fifo_->start();
  if (fifo != S::Ok) [[unlikely]] return fail(Nv50StartStep::Fifo, nv50_fifo_status_name(fifo));

  // Step 12: the context program and the initial context image of this chip, unit mask and memory type (8.1, F1-F3), then 7.4.
  const Nv50CtxError generated = nv50_ctxprog_generate(chip_, identity_.graph_units, gddr5_, &ctxprog_);
  if (generated != Nv50CtxError::None) [[unlikely]] return fail(Nv50StartStep::Graph, nv50_ctx_error_name(generated));
  if (!initial_image_.resize(ctxprog_.image_words)) [[unlikely]] return fail(Nv50StartStep::Graph, "PGRAPH: out of memory");
  uint32_t words = 0;
  const Nv50CtxError filled = nv50_ctxvals_fill(chip_, identity_.graph_units, gddr5_, initial_image_.view(), &words);
  if (filled != Nv50CtxError::None || words != ctxprog_.image_words) [[unlikely]] {
    return fail(Nv50StartStep::Graph, filled != Nv50CtxError::None ? nv50_ctx_error_name(filled) : "PGRAPH: context image size mismatch");
  }
  const Nv50GrStatus gr = nv50_gr_init(chip_, bar0_, identity_.tp_mask, ArrayView<const uint32_t>(ctxprog_.words, ctxprog_.count));
  if (gr != Nv50GrStatus::Ok) [[unlikely]] return fail(Nv50StartStep::Graph, nv50_gr_status_name(gr));
  // Step 12, the other engines (section 13).
  media_start(config);
  // Section 12: the display last.
  display_on(config);
  return true;
}

bool Nv50Device::pmc_timer_therm(const Nv50DeviceConfig& config) {
  // Steps 5-6, then the media engines are held in reset until step 12 (5.1).
  touched_ = true;
  nv50_pmc_init(bar0_);
  for (E engine : kUndriven) {
    if (nv50_has(chip_.engines, engine) && chip_.enable_bits(engine) != 0) (void)nv50_engine_enable(chip_, bar0_, engine, false);
  }
  if (bar0_.read32(kPmcEnable) == kAllOnes && bar0_.read32(kBoot0) == kAllOnes) [[unlikely]] {
    return fail(Nv50StartStep::Pmc, "PMC: device stopped answering");
  }
  active_ = identity_.engines & (nv50_engine_bit(E::Pgraph) | nv50_engine_bit(E::Pfifo));

  // Step 7.
  if (!nv50_timer_init(bar0_, identity_.crystal_khz)) [[unlikely]] return fail(Nv50StartStep::Timer, "PTIMER: no usable crystal");

  // PTHERM (I5): the sensor and its alarms from the VBIOS thermal table. A board without a usable sensor or fan runs without them.
  nv_vbios::NvVbiosPciIds ids;
  ids.vendor = 0x10de;
  ids.device = config.pci_device_id;
  ids.subsystem_vendor = config.subsystem_vendor;
  ids.subsystem_device = config.subsystem_device;
  nv_vbios::NvVbiosThermalSensor sensor;
  Nv50FanConfig fan;
  vbios_.thermal_config(chip_, ids, &sensor, &fan);
  therm_status_ = therm_.start(identity_.crystal_khz, sensor, fan);
  therm_started_ = true;
  if (therm_status_ == Nv50ThermStatus::DeviceLost) [[unlikely]] return fail(Nv50StartStep::Pmc, "PMC: device stopped answering");
  if (fan.tach) (void)therm_.start_tachometer();
  // K1: PCOUNTER is always powered (no PMC.ENABLE bit, Pcounter companion 1): every domain back to single mode, the record target off.
  pcounter_status_ = pcounter_.init(chip_, bar0_);
  return true;
}

// ---- Suspend and resume (15.5) ----

bool Nv50Device::suspend() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!running_) [[unlikely]] return false;
    __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
    polling_ = false;
    bar0_.write32(kPmcIntrEn, 0);
    (void)bar0_.read32(kPmcIntrEn);
    // From here every channel call is refused (running_ is false), and the interrupt service runs no more passes.
    running_ = false;
    set_status("suspending");
  }
  deferred_.stop();
  if (poll_thread_ != nullptr) {
    __atomic_store_n(&poll_stop_, true, __ATOMIC_RELEASE);
    (void)kernel::join(poll_thread_, 0);
    poll_thread_ = nullptr;
  }
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&messages_, static_cast<INv50MessageTarget*>(nullptr), __ATOMIC_RELEASE);
  // Steps 1-2: the display suspended first (its channel stopped, the engine's fini, its objects and the scanout mapping given back), so
  // that the heap copy below holds nothing of it; resume() starts it again and takes over what the re-POST lit.
  display_off(true);
  // Steps 3-4: the channels stopped and their contexts saved into their images (a timed-out kick loses that context's last state).
  if (fifo_->suspend() != S::Ok) [[unlikely]] ++stats_.suspend_kick_timeouts;
  // The engines' fini: PMPEG, PCRYPT, the falcons and the xtensa engines stopped (their buffers freed; resume loads them again), and
  // held in reset; PTHERM's alarms off.
  media_stop();
  falcons_.reset();
  xtensas_.reset();
  pmu_.reset();
  for (E engine : kUndriven) {
    if (nv50_has(active_, engine) && chip_.enable_bits(engine) != 0) (void)nv50_engine_enable(chip_, bar0_, engine, false);
  }
  active_ &= nv50_engine_bit(E::Pgraph) | nv50_engine_bit(E::Pfifo);
  if (therm_started_) therm_.stop();
  therm_started_ = false;
  // The performance counters do not survive the sleep; a record buffer must not be written while the heap is copied.
  pcounter_.shutdown();
  pcounter_status_ = Nv50PcounterStatus::NotConfigured;
  // Step 4: instance memory into system memory, the BARs off.
  const Nv50InstmemStatus saved = instmem_->suspend();
  if (saved != Nv50InstmemStatus::Ok) [[unlikely]] {
    // Nothing to come back to: the device is stopped (every channel lost) and the owner starts it again.
    failed_step_ = Nv50StartStep::Instmem;
    set_status(saved == Nv50InstmemStatus::OutOfMemory ? "suspend: out of memory for the instance memory copy" : "suspend: instance memory");
    undo();
    return false;
  }
  suspended_ = true;
  set_status("suspended");
  return true;
}

bool Nv50Device::resume(const Nv50DeviceConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  if (!suspended_) [[unlikely]] return running_;
  suspended_ = false;
  failed_step_ = Nv50StartStep::None;
  for (uint8_t& count : storm_) count = 0;
  stats_.masked_bits = 0;
  // Step 1: the same chip must answer (the identification of 1.2 again).
  Nv50Identity identity;
  Nv50Chip chip;
  const Nv50IdentifyStatus identified = nv50_identify(bar0_, config.cpu_big_endian, &identity, &chip);
  if (identified != Nv50IdentifyStatus::Ok || chip.chipset != chip_.chipset || !identity.endian_switch_works) [[unlikely]] {
    return fail(Nv50StartStep::Identify, identified == Nv50IdentifyStatus::NoDevice ? "resume: device does not answer"
                                                                                    : "resume: a different chip answers");
  }
  // Steps 2-3: devinit with the VBIOS read at start (the VideoBios resume rule decides force_post).
  const Nv50DevinitStatus devinit = nv50_devinit(chip_, bar0_, time_, vbios_, config.force_post, &devinit_);
  if (devinit != Nv50DevinitStatus::Ok) [[unlikely]] return fail(Nv50StartStep::Post, nv50_devinit_status_name(devinit));
  // Steps 5-7, PTHERM.
  if (!pmc_timer_therm(config)) [[unlikely]] return false;
  // Step 8: PFB with the same flush page; the VRAM must be what it was (instance memory goes back where it was).
  Nv50FbState fb;
  const Nv50FbStatus fb_status = nv50_fb_init(chip_, memfifo_, bar0_, flush_page_.bus(), &fb);
  if (fb_status != Nv50FbStatus::Ok) [[unlikely]] return fail(Nv50StartStep::Fb, nv50_fb_status_name(fb_status));
  if (fb.vram.size != fb_.vram.size) [[unlikely]] return fail(Nv50StartStep::Fb, "resume: VRAM size changed");
  // Steps 9-10: the instance memory copy back, the BARs as before.
  const Nv50InstmemStatus instmem = instmem_->resume();
  if (instmem != Nv50InstmemStatus::Ok) [[unlikely]] return fail(Nv50StartStep::Instmem, nv50_instmem_status_name(instmem));
  // Step 11: PFIFO and the channels that were running.
  const S fifo = fifo_->resume_channels();
  if (fifo != S::Ok && fifo != S::Timeout) [[unlikely]] return fail(Nv50StartStep::Fifo, nv50_fifo_status_name(fifo));
  // Step 12: PGRAPH with the context program (the channels' images hold what the suspend saved), then the media engines.
  const Nv50GrStatus gr = nv50_gr_init(chip_, bar0_, identity_.tp_mask, ArrayView<const uint32_t>(ctxprog_.words, ctxprog_.count));
  if (gr != Nv50GrStatus::Ok) [[unlikely]] return fail(Nv50StartStep::Graph, nv50_gr_status_name(gr));
  media_start(config);
  // 15.5 resume: the display last, as at start.
  display_on(config);
  failed_step_ = Nv50StartStep::Done;
  ++stats_.resumes;
  running_ = true;
  set_status("running");
  return true;
}

// ---- PMPEG and PCRYPT (13.2, 13.4) ----

void Nv50Device::media_start(const Nv50DeviceConfig& config) {
  if (nv50_has(identity_.engines, E::Pmpeg) && nv50_engine_enable(chip_, bar0_, E::Pmpeg, true)) {
    const Nv50MediaStatus mpeg = nv50_mpeg_init(bar0_, time_);
    if (mpeg == Nv50MediaStatus::Ok) {
      active_ |= nv50_engine_bit(E::Pmpeg);
    } else {
      // A PMPEG that never goes idle is left in reset; the device runs without it.
      nv50_mpeg_fini(bar0_);
      (void)nv50_engine_enable(chip_, bar0_, E::Pmpeg, false);
    }
  }
  if (nv50_has(identity_.engines, E::Pcrypt) && nv50_engine_enable(chip_, bar0_, E::Pcrypt, true)) {
    nv50_crypt_init(bar0_);
    active_ |= nv50_engine_bit(E::Pcrypt);
  }
  // The falcon engines (8.2): out of reset for the load, back into reset when they do not start (unless a running engine shares the
  // bits: GT215's MSPPP and PMPEG; the falcon then sits stopped with its interrupts masked).
  const Nv50EngineSet falcons = identity_.engines & kFalconEngines;
  if (falcons != 0) {
    falcons_ = UniquePointer<Nv50Falcons>::make(allocator_, allocator_, chip_, bar0_, time_, *instmem_);
    for (E engine : kNv50FalconEngines) {
      if (nv50_has(falcons, engine)) (void)nv50_engine_enable(chip_, bar0_, engine, true);
    }
    const Nv50EngineSet started = falcons_ ? falcons_->start(falcons, config.falcons) : 0;
    active_ |= started;
    for (E engine : kNv50FalconEngines) {
      if (!nv50_has(falcons, engine) || nv50_has(started, engine)) continue;
      bool shared = false;
      for (uint8_t e = 0; e < static_cast<uint8_t>(E::Count); ++e) {
        shared |= nv50_has(active_, static_cast<E>(e)) && (chip_.enable_bits(static_cast<E>(e)) & chip_.enable_bits(engine)) != 0;
      }
      if (!shared) (void)nv50_engine_enable(chip_, bar0_, engine, false);
    }
  }
  // The xtensa engines (8.3): out of reset for the load, back into reset when they have no image (their PMC bits are their own).
  const Nv50EngineSet xtensas = identity_.engines & kXtensaEngines;
  if (xtensas != 0) {
    xtensas_ = UniquePointer<Nv50Xtensas>::make(allocator_, allocator_, chip_, bar0_, *instmem_);
    for (E engine : kNv50XtensaEngines) {
      if (nv50_has(xtensas, engine)) (void)nv50_engine_enable(chip_, bar0_, engine, true);
    }
    const Nv50EngineSet loaded = xtensas_ ? xtensas_->start(xtensas, config.falcons.source) : 0;
    active_ |= loaded;
    for (E engine : kNv50XtensaEngines) {
      if (nv50_has(xtensas, engine) && !nv50_has(loaded, engine)) (void)nv50_engine_enable(chip_, bar0_, engine, false);
    }
  }
  // The PMU (15.3) with the owner's microcode. Without it the PMU is not touched; a boot that fails leaves it masked and in reset.
  if (nv50_pmu_present(chip_, identity_.engines)) {
    pmu_ = UniquePointer<Nv50Pmu>::make(allocator_, chip_, bar0_, time_);
    if (pmu_ && pmu_->start(config.falcons.pmu_code, config.falcons.pmu_data) == nv_falcon::NvFalconStatus::Ok) {
      active_ |= nv50_engine_bit(E::Pmu);
    }
  }
  fifo_->set_engines(active_);
}

void Nv50Device::pmu_locked() {
  if (!pmu_ || !nv50_has(active_, E::Pmu)) return;
  if (pmu_->intr()) ++stats_.pmu;
}

Nv50PmuState Nv50Device::pmu_state() {
  kernel::ScopedMutex guard(mutex_);
  return pmu_ ? pmu_->state() : nv50_pmu_present(chip_, identity_.engines) && running_ ? Nv50PmuState::NoFirmware : Nv50PmuState::Absent;
}

nv_falcon::NvFalconStatus Nv50Device::pmu_status() {
  kernel::ScopedMutex guard(mutex_);
  return pmu_ ? pmu_->last_status() : nv_falcon::NvFalconStatus::NoFirmware;
}

Nv50PmuEvents Nv50Device::pmu_events() {
  kernel::ScopedMutex guard(mutex_);
  return pmu_ ? pmu_->events() : Nv50PmuEvents{};
}

nv_falcon::NvFalconStatus Nv50Device::pmu_i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || !pmu_) [[unlikely]] return nv_falcon::NvFalconStatus::BadArgument;
  return pmu_->i2c_read8(port, address, reg, value);
}

nv_falcon::NvFalconStatus Nv50Device::pmu_i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || !pmu_) [[unlikely]] return nv_falcon::NvFalconStatus::BadArgument;
  return pmu_->i2c_write8(port, address, reg, value, sync);
}

void Nv50Device::xtensa_locked(E engine) {
  if (!xtensas_ || !nv50_has(active_, engine)) return;
  Nv50XtensaInterrupt read;
  if (!xtensas_->intr(engine, &read)) return;
  xtensa_report_ = read;
  ++stats_.xtensa;
  stats_.xtensa_booted += read.fifo_opened;
  stats_.xtensa_watchdogs += read.watchdog;
  // A VM or limit fault is the work of the channel the engine was running.
  if (!read.vm_fault && !read.limit_fault) return;
  ++stats_.xtensa_faults;
  const Optional<uint32_t> id = fifo_->channel_of_instance(read.instance);
  if (id.has_value()) ++media_errors_[id.value()];
}

uint32_t Nv50Device::handled_bits() const {
  uint32_t bits = kIntrHandled;
  bits |= nv50_has(active_, E::Pmpeg) || nv50_has(active_, E::Msppp) ? kIntrMpeg | kIntrMsppp : 0;
  bits |= nv50_has(active_, E::Pcrypt) || nv50_has(active_, E::Sec) ? kIntrCrypt | kIntrSec : 0;
  bits |= nv50_has(active_, E::Msvld) ? kIntrMsvld : 0;
  bits |= nv50_has(active_, E::Mspdec) ? kIntrMspdec : 0;
  bits |= nv50_has(active_, E::Ce0) ? kIntrCe0 : 0;
  bits |= nv50_has(active_, E::Pbsp) ? kIntrBsp : 0;
  bits |= nv50_has(active_, E::Pvp) ? kIntrVp : 0;
  bits |= display_ && display_->running() ? kNv50IntrDisplay : 0;
  bits |= nv50_has(active_, E::Pmu) ? kNv50PmuInterrupt : 0;
  return bits;
}

void Nv50Device::falcon_locked(E engine) {
  if (!falcons_ || !nv50_has(active_, engine)) return;
  Nv50FalconInterrupt read;
  if (!falcons_->intr(engine, &read)) return;
  falcon_report_ = read;
  ++stats_.falcon;
  stats_.falcon_halts += read.halted;
  if (!read.method_error) return;
  if (read.dispatch.status == nv_falcon::NvFalconDispatchStatus::Query) {
    ++stats_.falcon_queries;
    return;
  }
  ++stats_.falcon_method_errors;
  const uint64_t instance = read.dispatch.instance != 0 ? read.dispatch.instance : read.instance;
  const Optional<uint32_t> id = fifo_->channel_of_instance(instance);
  if (id.has_value()) ++media_errors_[id.value()];
}

void Nv50Device::media_stop() {
  if (nv50_has(active_, E::Pmpeg)) nv50_mpeg_fini(bar0_);
  if (nv50_has(active_, E::Pcrypt)) nv50_crypt_fini(bar0_);
  if (falcons_) falcons_->stop();
  if (xtensas_) xtensas_->stop();
  // 15.3 "Stop", and held in reset: nothing runs on for a driver that stopped or sleeps (resume boots it again).
  if (pmu_) pmu_->stop(true);
}

// ---- The display (J1, section 12) ----

void Nv50Device::display_on(const Nv50DeviceConfig& config) {
  display_step_ = Nv50DisplayStep::None;
  display_status_ = Nv50DisplayStatus::Unsupported;
  // 7.1 step 4: 0x154c bit 2 clear means no display engine (nv50_present_engines dropped it).
  if (!config.display || !instmem_ || !nv50_has(identity_.engines, E::Display)) return;
  display_status_ = Nv50DisplayStatus::NotFound;
  if (!vbios_.loaded()) return;   // the outputs, GPIOs and scripts are the VBIOS's (DisplayEvo.md 8)
  if (!display_bios_) {
    display_bios_ = UniquePointer<Nv50DisplayBios>::make(allocator_, chip_, bar0_, time_, vbios_);
    if (!display_bios_) [[unlikely]] {
      display_status_ = Nv50DisplayStatus::OutOfMemory;
      return;
    }
  }
  display_status_ = Nv50DisplayStatus::Unsupported;
  if (display_bios_->dcb_output_count() == 0) return;   // no outputs: a board without a display (or a DCB that could not be read)
  if (!display_memory_) display_memory_ = UniquePointer<Nv50InstmemDisplayMemory>::make(allocator_, *instmem_, windows_);
  if (!display_) {
    // The scanout area: from the start of the first VRAM heap up to the first quarter of VRAM, at most 64 MiB (the 3D device's images start
    // above it), and never into the instance heap.
    const mf::NvMemFifoVram& vram = fb_.vram;
    uint64_t limit = config.display_scanout_limit;
    if (limit == 0) limit = vram.size / 4 < (uint64_t{64} << 20) ? vram.size / 4 : uint64_t{64} << 20;
    const uint64_t heap = instmem_->config().heap_address;
    limit = (limit < heap ? limit : heap) & ~(kMiB - 1);
    Nv50DisplayConfig dc;
    dc.allocator = &allocator_;
    dc.bar0 = &bar0_;
    dc.time = &time_;
    dc.memory = display_memory_.get();
    dc.bios = display_bios_.get();
    dc.chipset = chip_.chipset;
    dc.vram_bytes = vram.size;
    dc.scanout_vram = vram.heap_count != 0 ? vram.heaps[0].start : 0;
    dc.scanout_limit = limit;
    dc.name = chip_.row != nullptr ? chip_.row->code_name : "NVIDIA NV50 display";
    dc.edid = config.display_edid;
    dc.links = config.display_links;
    if (display_memory_) display_ = UniquePointer<Nv50Display>::make(allocator_, dc);
  }
  if (!display_) [[unlikely]] {
    display_status_ = Nv50DisplayStatus::OutOfMemory;
    return;
  }
  // A display that does not start leaves the GPU running without it; display_status() and display_step() say why.
  display_status_ = display_->start();
  display_step_ = display_->step();
}

void Nv50Device::display_off(bool keep) {
  if (display_ && display_->running()) display_->stop();
  if (keep) return;
  display_.reset();
  display_memory_.reset();
  display_bios_.reset();
  display_status_ = Nv50DisplayStatus::Unsupported;
  display_step_ = Nv50DisplayStep::None;
}

void Nv50Device::display_locked() {
  if (!display_ || !display_->running()) return;
  ++stats_.display;
  (void)display_->interrupt();
}

nv_evo::NvEvoDisplayDevice* Nv50Device::display_device() {
  kernel::ScopedMutex guard(mutex_);
  return running_ && display_ && display_->running() ? display_->display() : nullptr;
}

Nv50Display* Nv50Device::display() {
  kernel::ScopedMutex guard(mutex_);
  return running_ && display_ && display_->running() ? display_.get() : nullptr;
}

// ---- Performance levels (I2, I3a, I4; 15.1, 15.3, 15.6) ----

bool Nv50Device::perf_header_locked(vb::NvVbiosPerfHeader* out) const {
  const vb::NvVbiosPerfPointers& pointers = vbios_.perf();
  if (!vbios_.loaded() || pointers.perf == 0) return false;
  return vb::parse_perf_header(vbios_.rom(), pointers.perf, pointers.perf_is_bmp, out) == vb::NvVbiosTableStatus::Ok;
}

bool Nv50Device::perf_level_locked(uint32_t index, Nv50PerfLevel* out) const {
  vb::NvVbiosPerfHeader header;
  if (!perf_header_locked(&header)) return false;
  vb::NvVbiosPerfEntry e;
  if (vb::read_perf_entry(vbios_.rom(), header, index, chip_.chipset, &e) != vb::NvVbiosTableStatus::Ok) return false;
  Nv50PerfLevel l;
  l.index = index;
  l.pstate = e.pstate;
  l.has_voltage = e.has_voltage;
  l.voltage_id = e.voltage_id;
  if (header.version == 0x40) {
    // VideoBios.PerfTables.md: the GT215 family's domains 0 core, 1 shader, 2 memory, 3 video decoder, 6 core intermediate.
    const auto domain = [&e](uint32_t d) { return d < e.domain_count && d < vb::NvVbiosPerfEntry::kMaxDomains ? e.domain_khz[d] : 0u; };
    l.core_khz = domain(0);
    l.shader_khz = domain(1);
    l.memory_khz = domain(2);
    l.vdec_khz = domain(3);
    l.core_intermediate_khz = domain(6);
  } else {
    l.core_khz = e.core_khz;
    l.shader_khz = e.shader_khz;
    l.memory_khz = e.memory_khz;
    l.vdec_khz = e.vdec_khz;
  }
  *out = l;
  return true;
}

bool Nv50Device::ram_bios_locked(Nv50RamBios* out) const {
  Nv50RamBios b;
  if (!perf_header_locked(&b.perf)) return false;
  const vb::NvVbiosRom& rom = vbios_.rom();
  b.rom = &rom;
  const vb::NvVbiosPerfPointers& pointers = vbios_.perf();
  b.has_timing_table = pointers.timing != 0 && vb::parse_timing(rom, pointers.timing, &b.timing) == vb::NvVbiosTableStatus::Ok;
  vb::NvVbiosRamcfg ramcfg;
  if (vb::ramcfg_index(rom, vbios_.memory(), bar0_.read32(kStrap), &ramcfg) != vb::NvVbiosTableStatus::Ok) [[unlikely]] return false;
  b.ramcfg = ramcfg.index;
  b.gpio = vbios_.gpio_table();
  if (!vbios_.pll_limits(kPllM, &b.mpll)) [[unlikely]] return false;
  b.mpll_ref_khz = nv50_clock_pll_reference(chip_, bar0_, identity_.crystal_khz, kPllM);
  *out = b;
  return true;
}

uint32_t Nv50Device::performance_level_count() {
  kernel::ScopedMutex guard(mutex_);
  vb::NvVbiosPerfHeader header;
  return running_ && perf_header_locked(&header) ? header.entry_count : 0;
}

bool Nv50Device::performance_level(uint32_t index, Nv50PerfLevel* out) {
  if (out == nullptr) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  return running_ && perf_level_locked(index, out);
}

Nv50ReclockResult Nv50Device::set_performance_level(uint32_t index, bool memory) {
  Nv50ReclockResult r;
  kernel::ScopedMutex guard(mutex_);
  Nv50PerfLevel level;
  if (!running_ || !boot_clocks_read_ || !perf_level_locked(index, &level)) [[unlikely]] {
    r.refused = true;
    r.engine = Nv50ClockStatus::BadArgument;
    return r;
  }
  // No voltage control: nothing above what the board booted with.
  const Nv50Clocks& boot = boot_clocks_;
  const bool above = level.core_khz > boot.core || level.shader_khz > boot.shader || (memory && level.memory_khz > boot.memory) ||
                     (level.vdec_khz != 0 && level.vdec_khz > boot.vdec);
  if (above) [[unlikely]] {
    r.refused = true;
    return r;
  }
  if (chip_.clocks == Nv50ClockFamily::Nv50) {
    Nv50PllLimits nvpll, spll;
    if (!vbios_.pll_limits(kPllNv, &nvpll) || !vbios_.pll_limits(kPllS, &spll)) [[unlikely]] {
      r.engine = Nv50ClockStatus::NoSolution;
    } else {
      Nv50ClockTarget t;
      t.core = level.core_khz;
      t.shader = level.shader_khz;
      t.vdec = chip_.chipset == 0x50 ? 0 : level.vdec_khz;
      r.engine = nv50_clock_set(chip_, bar0_, time_, identity_.crystal_khz, nvpll, spll, t);
      r.engine_changed = r.engine == Nv50ClockStatus::Ok && t.core != 0;
    }
  } else if (chip_.clocks == Nv50ClockFamily::Gt215) {
    Nv50Gt215PllLimits core_pll, shader_pll;
    if (!vbios_.gt215_pll_limits(kGt215PllCore, &core_pll) || !vbios_.gt215_pll_limits(kGt215PllShader, &shader_pll)) [[unlikely]] {
      r.engine = Nv50ClockStatus::NoSolution;
    } else {
      Nv50Gt215ClockTarget t;
      t.core = level.core_khz;
      t.core_intermediate = level.core_intermediate_khz;
      t.shader = level.shader_khz;
      t.vdec = level.vdec_khz;
      r.engine = nv50_gt215_clock_set(chip_, bar0_, time_, identity_.crystal_khz, core_pll, shader_pll, t);
      r.engine_changed = r.engine == Nv50ClockStatus::Ok && t.core != 0;
    }
  } else {
    r.engine = Nv50ClockStatus::Unsupported;   // MCP77/79: 15.1 gives the reading of their tree, not a reclock sequence
  }
  if (memory && level.memory_khz != 0) {
    Nv50RamBios bios;
    if (chip_.clocks != Nv50ClockFamily::Nv50 || chip_.integrated) {
      r.memory = Nv50RamStatus::Unsupported;   // GT215 family: the MEMX script (I4b); MCP7x / MCP89: system memory
    } else if (!ram_bios_locked(&bios)) [[unlikely]] {
      r.memory = Nv50RamStatus::BadTable;
    } else {
      r.memory = nv50_ram_set(chip_, bar0_, time_, fb_.vram.type, bios, level.memory_khz);
      r.memory_changed = r.memory == Nv50RamStatus::Ok;
    }
  }
  return r;
}

void Nv50Device::mpeg_locked() {
  Nv50MpegInterrupt read;
  if (!nv50_mpeg_intr(bar0_, &read)) return;
  mpeg_report_ = read;
  ++stats_.mpeg;
  stats_.mpeg_binds += read.bind;
  stats_.mpeg_errors += read.unhandled != 0;
}

void Nv50Device::crypt_locked() {
  Nv50CryptInterrupt read;
  if (!nv50_crypt_intr(bar0_, &read)) return;
  crypt_report_ = read;
  ++stats_.crypt;
  stats_.crypt_queries += read.query;
  if (read.errors == 0) return;
  ++stats_.crypt_errors;
  const Optional<uint32_t> id = fifo_->channel_of_instance(read.instance);
  if (id.has_value()) ++media_errors_[id.value()];
}

Nv50FifoStatus Nv50Device::attach_media_context(uint32_t id, const Nv50ClassInfo& info, bool* attached) {
  *attached = false;
  const Nv50FifoEngine engine = info.engine;
  if (fifo_->has_context(id, engine)) return S::Ok;
  // 10.8: PMPEG 512 bytes with two words; PCRYPT and the falcon engines 256 zeroed bytes.
  const bool mpeg = info.unit == E::Pmpeg;
  // The xtensa engines 0x10000 zeroed bytes (10.8, 13.3).
  const bool xtensa = info.unit == E::Pvp || info.unit == E::Pbsp;
  const uint64_t bytes = mpeg ? kMpegContextBytes : info.unit == E::Pcrypt ? kCryptContextBytes : xtensa ? kNv50XtensaContextBytes
                                                                                                      : kNv50FalconContextBytes;
  Nv50Object image;
  const S status = fifo_->attach_context(id, engine, bytes, &image);
  if (status != S::Ok) [[unlikely]] {
    // attach_context made the image (and the slot) when only its flush timed out.
    *attached = fifo_->has_context(id, engine);
    return status;
  }
  *attached = true;
  if (mpeg) {
    // The image is zeroed by attach_context; PMPEG's two words go in, then the write path is flushed again.
    if (nv50_mpeg_context_fill(image.view) != Nv50MediaStatus::Ok) [[unlikely]] return S::BadArgument;
    if (instmem_->flush() != mf::NvMemFifoWait::Ok) [[unlikely]] return S::Timeout;
  }
  return S::Ok;
}

void Nv50Device::drop_engines_locked(Nv50EngineSet engines) {
  if ((active_ & engines) == 0) return;
  if (nv50_has(active_ & engines, E::Pmpeg)) nv50_mpeg_fini(bar0_);
  if (nv50_has(active_ & engines, E::Pcrypt)) nv50_crypt_fini(bar0_);
  if (falcons_) {
    for (E engine : kNv50FalconEngines) {
      if (nv50_has(active_ & engines, engine)) falcons_->stop_engine(engine);
    }
  }
  if (xtensas_) {
    for (E engine : kNv50XtensaEngines) {
      if (nv50_has(active_ & engines, engine)) xtensas_->stop_engine(engine);
    }
  }
  active_ &= ~engines;
  fifo_->set_engines(active_);
}

bool Nv50Device::enable_interrupts(INv50MessageTarget* messages) {
  bool use_messages = false;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!running_ || armed_ || polling_) [[unlikely]] return false;
    use_messages = messages != nullptr;
    __atomic_store_n(&messages_, messages, __ATOMIC_RELEASE);
    polling_ = !use_messages;
  }
  // Without a scheduler (early boot, the host tests) no thread can exist and the owner runs the service through poll(). With one, a
  // thread that cannot be started is a failure: the message path falls back to polling, and a poll thread that cannot be started either
  // leaves the device unarmed with a status that says so, instead of an armed device nobody services.
  const bool threads = kernel::running();
  if (use_messages) {
    if (deferred_.start("nv50-interrupt", &deferred_entry, this) || !threads) {
      kernel::ScopedMutex guard(mutex_);
      __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
      rearm_locked();
      return true;
    }
    kernel::ScopedMutex guard(mutex_);
    __atomic_store_n(&messages_, static_cast<INv50MessageTarget*>(nullptr), __ATOMIC_RELEASE);
    polling_ = true;
  }
  // (under the mutex: the storm path of service_locked reads poll_thread_ under it, and the new thread takes it before its first pass)
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&poll_stop_, false, __ATOMIC_RELEASE);
  poll_thread_ = kernel::spawn(&poll_main, this, "nv50-poll");
  if (poll_thread_ == nullptr && threads) [[unlikely]] {
    polling_ = false;
    set_status("running, interrupt service not started (no thread)");
    return false;
  }
  if (use_messages) set_status("running (no interrupt thread: polling)");
  return true;
}

void Nv50Device::stop() {
  {
    kernel::ScopedMutex guard(mutex_);
    __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
    polling_ = false;
    if (touched_) {
      bar0_.write32(kPmcIntrEn, 0);
      (void)bar0_.read32(kPmcIntrEn);
    }
  }
  // Neither the deferred work nor the poll thread may be joined with the mutex held: both take it.
  deferred_.stop();
  if (poll_thread_ != nullptr) {
    __atomic_store_n(&poll_stop_, true, __ATOMIC_RELEASE);
    (void)kernel::join(poll_thread_, 0);
    poll_thread_ = nullptr;
  }
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&messages_, static_cast<INv50MessageTarget*>(nullptr), __ATOMIC_RELEASE);
  if (!running_ && !suspended_) return;
  undo();
  suspended_ = false;
  running_ = false;
  set_status("stopped");
}

// ---- Interrupts (14.1) ----

bool Nv50Device::interrupt() {
  __atomic_fetch_add(&fast_calls_, 1, __ATOMIC_RELAXED);
  // Not armed (before enable_interrupts, after stop, or polling after a storm): INTR_EN_0 is 0, so the line is someone else's.
  if (!__atomic_load_n(&armed_, __ATOMIC_ACQUIRE)) {
    __atomic_fetch_add(&not_mine_, 1, __ATOMIC_RELAXED);
    return false;
  }
  bar0_.write32(kPmcIntrEn, 0);
  (void)bar0_.read32(kPmcIntrEn);
  const uint32_t pending = bar0_.read32(kPmcIntr);
  // An MSI is this device's own; a message always needs the deferred pass, which re-arms it (section 4).
  const bool message = __atomic_load_n(&messages_, __ATOMIC_ACQUIRE) != nullptr;
  if (pending == 0 && !message) {
    __atomic_fetch_add(&not_mine_, 1, __ATOMIC_RELAXED);
    bar0_.write32(kPmcIntrEn, 1);
    return false;
  }
  deferred_.signal();
  return true;
}

void Nv50Device::deferred_entry(void* self) {
  Nv50Device* device = static_cast<Nv50Device*>(self);
  kernel::ScopedMutex guard(device->mutex_);
  if (device->running_ && device->armed_) device->service_locked(true);
}

void Nv50Device::poll_main(void* self) {
  Nv50Device* device = static_cast<Nv50Device*>(self);
  while (!__atomic_load_n(&device->poll_stop_, __ATOMIC_ACQUIRE)) {
    device->time_.delay_us(kPollIntervalUs);
    kernel::ScopedMutex guard(device->mutex_);
    if (device->running_ && device->polling_) device->service_locked(false);
  }
}

bool Nv50Device::poll() {
  if (deferred_.pump()) return true;
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || !polling_) return false;
  service_locked(false);
  return true;
}

void Nv50Device::rearm_locked() {
  if (!armed_ || polling_) return;
  if (!nv50_intr_rearm(chip_, bar0_, messages_ != nullptr) && messages_ != nullptr) messages_->rearm_through_config();
}

void Nv50Device::service_locked(bool rearm) {
  ++stats_.passes;
  const uint32_t intr0 = bar0_.read32(kPmcIntr);
  if (intr0 == kAllOnes) [[unlikely]] {
    // 1.2: an all-ones read means the device fell off the bus; nothing more is written to it, and it is not armed again.
    stats_.device_lost = true;
    set_status("device lost (INTR_0 reads all-ones)");
    __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
    polling_ = false;
    return;
  }
  // The display is a decoded unit only while it runs (bit 26 is otherwise stray: the VBIOS's display, or none).
  const Nv50EngineSet units = active_ | (display_ && display_->running() ? nv50_engine_bit(E::Display) : Nv50EngineSet{0});
  const Nv50IntrDecode decode = nv50_intr_decode(chip_, units, intr0);
  // Step 3: the PFB fault check first, so that the faulting channel is stopped before its engines' handlers look at it.
  if (decode.units & nv50_intr_bit(U::FbFault)) fb_fault_locked();
  if (decode.units & nv50_intr_bit(U::Pfifo)) fifo_locked();
  if (decode.units & nv50_intr_bit(U::Pgraph)) graph_locked();
  if (decode.units & nv50_intr_bit(U::Pmpeg)) mpeg_locked();
  if (decode.units & nv50_intr_bit(U::Pcrypt)) crypt_locked();
  if (decode.units & nv50_intr_bit(U::Msvld)) falcon_locked(E::Msvld);
  if (decode.units & nv50_intr_bit(U::Mspdec)) falcon_locked(E::Mspdec);
  if (decode.units & nv50_intr_bit(U::Msppp)) falcon_locked(E::Msppp);
  if (decode.units & nv50_intr_bit(U::Sec)) falcon_locked(E::Sec);
  if (decode.units & nv50_intr_bit(U::Ce0)) falcon_locked(E::Ce0);
  if (decode.units & nv50_intr_bit(U::Pbsp)) xtensa_locked(E::Pbsp);
  if (decode.units & nv50_intr_bit(U::Pvp)) xtensa_locked(E::Pvp);
  if (decode.units & nv50_intr_bit(U::Display)) display_locked();
  if (decode.units & nv50_intr_bit(U::Pmu)) pmu_locked();
  if (decode.units & nv50_intr_bit(U::Bus)) {
    Nv50PbusReport bus;
    // PBUS bit 16 is PTHERM's on G84-GT200 and MCP7x (15.4); GT215 and later poll.
    INv50ThermalAlarm* alarm = therm_started_ && chip_.thermal == Nv50Thermal::G84 ? &therm_ : nullptr;
    if (nv50_pbus_intr(bar0_, alarm, &bus)) {
      ++stats_.bus;
      stats_.mmio_faults += bus.mmio_fault;
    }
  }
  if ((decode.units & nv50_intr_bit(U::Timer)) && nv50_timer_intr(bar0_)) ++stats_.timer_alarms;
  if (decode.units & nv50_intr_bit(U::Gpio)) {
    Nv50GpioEvents events;
    if (nv50_gpio_intr(chip_, bar0_, &events)) {
      ++stats_.gpio;
      stats_.gpio_rising |= events.rising;
      stats_.gpio_falling |= events.falling;
      // The hot-plug lines are the display's (DisplayEvo.md 12.13.2): the edges this pass acknowledged.
      if (display_ && display_->running() && display_->gpio_edges(events) != 0) ++stats_.display_hotplug;
    }
  }
  // Bits no handler here takes: the undecoded inputs, and units that are decoded but not driven by this unit (PTHERM's PMC bit, the PMU
  // when it is not running, the software bit, the display when it is not running). Counted, and masked by the storm check if they keep coming.
  const uint32_t stray = intr0 & ~handled_bits();
  if (stray != 0) {
    ++stats_.unclaimed;
    stats_.last_unclaimed = stray;
  }
  storm_check_locked(bar0_.read32(kPmcIntr));
  if (rearm) rearm_locked();
}

void Nv50Device::storm_check_locked(uint32_t still_pending) {
  if (still_pending == kAllOnes) [[unlikely]] return;
  still_pending &= ~stats_.masked_bits;
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const bool set = (still_pending >> bit & 1) != 0;
    storm_[bit] = set ? static_cast<uint8_t>(storm_[bit] + (storm_[bit] < 0xff)) : 0;
    if (set && storm_[bit] >= kStormPasses) [[unlikely]] {
      storm_[bit] = 0;
      mask_bit_locked(bit);
    }
  }
}

void Nv50Device::mask_bit_locked(uint32_t bit) {
  if (bit == 12) {
    // PGRAPH keeps interrupting after its handler: reset it and run 7.4 again.
    (void)recover_graph_locked();
    return;
  }
  if (bit == 26 && display_ && display_->running()) {
    // The display keeps interrupting after its handler: it is stopped (its engine's interrupts off, DisplayEvo.md 7.2 fini) and the GPU
    // goes on without it; display_status() says why.
    display_->stop();
    display_status_ = Nv50DisplayStatus::BadState;
    stats_.masked_bits |= 1u << bit;
    return;
  }
  if (kNv50PmuInterrupt == 1u << bit && pmu_ && nv50_has(active_, E::Pmu)) {
    // The PMU keeps interrupting after its handler: stopped (interrupts masked) and held in reset through 0x022210; the GPU goes on
    // without it.
    pmu_->stop(true);
    active_ &= ~nv50_engine_bit(E::Pmu);
    stats_.masked_bits |= 1u << bit;
    return;
  }
  const E engine = engine_of_bit(chip_, bit);
  if (engine != E::Count && chip_.enable_bits(engine) != 0 && nv50_has(chip_.engines, engine)) {
    // Every engine that shares the reset bits goes with it (GT215: PMPEG and MSPPP share 0x00400002, 5.1).
    Nv50EngineSet shared = nv50_engine_bit(engine);
    for (uint8_t e = 0; e < static_cast<uint8_t>(E::Count); ++e) {
      if ((chip_.enable_bits(static_cast<E>(e)) & chip_.enable_bits(engine)) != 0) shared |= nv50_engine_bit(static_cast<E>(e));
    }
    drop_engines_locked(shared);
    (void)nv50_engine_enable(chip_, bar0_, engine, false);
    stats_.masked_bits |= 1u << bit;
    return;
  }
  // Nothing to hold in reset: stop arming and poll, so that a level that never drops cannot keep the CPU in the interrupt.
  stats_.masked_bits |= 1u << bit;
  if (!polling_) {
    polling_ = true;
    __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
    bar0_.write32(kPmcIntrEn, 0);
    set_status("running (interrupt storm: polling)");
    if (poll_thread_ == nullptr) {
      // (stop() joins the deferred work, which is where this runs, before it looks at the poll thread)
      __atomic_store_n(&poll_stop_, false, __ATOMIC_RELEASE);
      poll_thread_ = kernel::spawn(&poll_main, this, "nv50-poll");
      if (poll_thread_ == nullptr && kernel::running()) [[unlikely]] {
        set_status("running, interrupt service stopped (interrupt storm, no poll thread)");
      }
    }
  }
}

void Nv50Device::fb_fault_locked() {
  mf::NvMemFifoNv50Trap trap;
  if (!mf::nvmf_nv50_vm_trap(memfifo_, bar0_, &trap)) return;
  ++stats_.fb_faults;
  vm_trap_ = trap;
  const Optional<uint32_t> id = fifo_->channel_of_instance(trap.instance);
  if (id.has_value() && !fifo_->channel_faulted(id.value())) {
    release_pcounter_locked(id.value());
    (void)fifo_->fault_channel(id.value());
    ++stats_.channel_faults;
  }
}

void Nv50Device::fifo_locked() {
  // 14.2: channel switching stopped while the handler runs (0x2500 saved, 0, restored).
  const uint32_t caches = bar0_.read32(kFifoCaches);
  bar0_.write32(kFifoCaches, 0);
  mf::NvMemFifoPfifoReport& report = fifo_report_;
  report = mf::NvMemFifoPfifoReport{};
  const bool handled = mf::nvmf_nv04_pfifo_intr(memfifo_, bar0_, fifo_.get(), &report);
  if (chip_.gt215_family && mf::nvmf_gt215_nonstall_intr(memfifo_, bar0_)) ++stats_.non_stall;
  bar0_.write32(kFifoCaches, caches);
  if (!handled || report.device_gone || report.status == 0) return;
  ++stats_.fifo;
  stats_.non_stall += report.non_stall;
  if (report.cache_error && !report.cache.handled) ++stats_.cache_errors_dropped;
  if (report.vm_trap) {
    ++stats_.fb_faults;
    vm_trap_ = report.trap;
  }
  if (report.dma_pusher) {
    ++stats_.dma_pusher;
    const uint32_t id = report.pusher.channel;
    if (fifo_->channel_open(id) && !fifo_->channel_faulted(id)) {
      release_pcounter_locked(id);
      (void)fifo_->fault_channel(id);
      ++stats_.channel_faults;
    }
  }
}

void Nv50Device::graph_locked() {
  Nv50GrInterrupt& gr = graph_report_;
  gr = Nv50GrInterrupt{};
  if (!nv50_gr_intr(chip_, bar0_, identity_.tp_mask, identity_.mp_mask, &gr)) return;
  ++stats_.graph;
  stats_.graph_traps += gr.trap != 0;
  stats_.graph_data_errors += gr.data_error;
  if (gr.trap == 0 && !gr.data_error && gr.reported == 0) return;
  const Optional<uint32_t> id = fifo_->channel_of_instance(uint64_t{gr.channel_instance} << 12);
  if (id.has_value()) ++graph_errors_[id.value()];
}

// ---- Recovery (15.5) ----

bool Nv50Device::write_initial_context(const Nv50Object& image) {
  if (image.bytes < initial_image_.count() * 4) [[unlikely]] return false;
  uint64_t offset = 0;
  for (const uint32_t word : initial_image_.view()) {
    if (!mf::nvmf_store32(image.view, offset, word)) [[unlikely]] return false;
    offset += 4;
  }
  return true;
}

Nv50GrStatus Nv50Device::recover_graph() {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50GrStatus::Unsupported;
  return recover_graph_locked();
}

Nv50GrStatus Nv50Device::recover_graph_locked() {
  ++stats_.graph_resets;
  (void)nv50_engine_reset(chip_, bar0_, E::Pgraph);
  const Nv50GrStatus gr = nv50_gr_init(chip_, bar0_, identity_.tp_mask, ArrayView<const uint32_t>(ctxprog_.words, ctxprog_.count));
  if (gr != Nv50GrStatus::Ok) [[unlikely]] return gr;
  for (uint32_t id = 0; id < kNv50Channels; ++id) {
    const Nv50Object image = fifo_->context_image(id, Nv50FifoEngine::Graph);
    if (!image.valid()) continue;
    if (write_initial_context(image)) context_lost_[id / 64] |= uint64_t{1} << (id % 64);
  }
  return instmem_->flush() == mf::NvMemFifoWait::Ok ? Nv50GrStatus::Ok : Nv50GrStatus::Timeout;
}

// ---- Channels ----

Nv50FifoStatus Nv50Device::open_channel(uint32_t* id) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || id == nullptr) [[unlikely]] return S::NotReady;
  uint32_t opened = 0;
  const S status = fifo_->open_channel(&opened);
  if (status != S::Ok) [[unlikely]] return status;
  Nv50Object image;
  const S attached = fifo_->attach_context(opened, Nv50FifoEngine::Graph, ctxprog_.image_words * uint64_t{4}, &image);
  if (attached != S::Ok) [[unlikely]] {
    (void)fifo_->close_channel(opened);
    return attached;
  }
  if (!write_initial_context(image)) [[unlikely]] {
    (void)fifo_->close_channel(opened);
    return S::BadArgument;
  }
  if (instmem_->flush() != mf::NvMemFifoWait::Ok) [[unlikely]] {
    (void)fifo_->close_channel(opened);
    return S::Timeout;
  }
  graph_errors_[opened] = 0;
  media_errors_[opened] = 0;
  context_lost_[opened / 64] &= ~(uint64_t{1} << (opened % 64));
  *id = opened;
  return S::Ok;
}

Nv50FifoStatus Nv50Device::start_channel(uint32_t id, uint64_t ib_va, uint32_t ib_entries) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return S::NotReady;
  return fifo_->start_channel(id, ib_va, ib_entries);
}

Nv50FifoStatus Nv50Device::close_channel(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return S::NotReady;
  release_pcounter_locked(id);
  return fifo_->close_channel(id);
}

void Nv50Device::release_pcounter_locked(uint32_t id) {
  const Nv50Object block = fifo_->instance_block(id);
  if (block.valid()) (void)pcounter_.release_channel(block.address);
}

// ---- PCOUNTER (K1) ----

Nv50PcounterStatus Nv50Device::pcounter_start(uint32_t domain, const Nv50PcounterConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.start(domain, config);
}

Nv50PcounterStatus Nv50Device::pcounter_start_record(uint32_t domain, const Nv50PcounterConfig& config, uint32_t channel,
                                                     uint32_t dma_handle, uint64_t va, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  // The channel must be open and healthy, and the handle one of its DMA objects (RECORD_DMA takes its offset >> 4).
  const Nv50Object block = fifo_->instance_block(channel);
  if (!block.valid() || fifo_->channel_faulted(channel)) [[unlikely]] return Nv50PcounterStatus::BadArgument;
  const Optional<uint32_t> dma = fifo_->dma_object(channel, dma_handle);
  if (!dma.has_value()) [[unlikely]] return Nv50PcounterStatus::BadArgument;
  return pcounter_.start_record(domain, config, block.address, dma.value(), va, bytes);
}

Nv50PcounterStatus Nv50Device::pcounter_restart_record(uint32_t domain) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.restart_record(domain);
}

Nv50PcounterStatus Nv50Device::pcounter_record_progress(uint32_t domain, Nv50PcounterRecordProgress* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.record_progress(domain, out);
}

Nv50PcounterStatus Nv50Device::pcounter_stop(uint32_t domain) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.stop(domain);
}

Nv50PcounterStatus Nv50Device::pcounter_read(uint32_t domain, Nv50PcounterSample* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.read(domain, out);
}

Nv50PcounterStatus Nv50Device::pcounter_swap(uint32_t domain) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.swap(domain);
}

Nv50PcounterStatus Nv50Device::pcounter_collect(uint32_t domain, Nv50PcounterSample* out, bool* got) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.collect(domain, out, got);
}

Nv50PcounterStatus Nv50Device::pcounter_hold(bool record_reset, bool periodic_reset) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.hold(record_reset, periodic_reset);
}

Nv50PcounterStatus Nv50Device::pcounter_user_trigger(uint32_t domain, uint32_t bits) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.user_trigger(domain, bits);
}

Nv50PcounterStatus Nv50Device::pcounter_signal(uint32_t domain, uint8_t number, bool* level) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50PcounterStatus::NotConfigured;
  return pcounter_.signal(domain, number, level);
}

bool Nv50Device::pcounter_recording() {
  kernel::ScopedMutex guard(mutex_);
  return running_ && pcounter_.recording();
}

Nv50FifoStatus Nv50Device::kick(uint32_t id, uint32_t ib_put) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return S::NotReady;
  return fifo_->kick(id, ib_put);
}

Nv50FifoStatus Nv50Device::create_object(uint32_t id, uint32_t handle, uint16_t cls) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return S::NotReady;
  if (!fifo_->channel_open(id) || fifo_->channel_faulted(id)) [[unlikely]] return S::BadArgument;
  const Optional<Nv50ClassInfo> info = nv50_class_info(chip_, active_, cls);
  if (!info.has_value()) [[unlikely]] return S::BadArgument;
  const Nv50FifoEngine engine = info.value().engine;
  if (engine == Nv50FifoEngine::Software || engine == Nv50FifoEngine::Graph) return fifo_->create_object(id, handle, cls);
  // 10.8: the channel's first object of a media class brings the engine's context image; it goes again if the object cannot be made.
  if (fifo_->lookup(id, handle).has_value()) [[unlikely]] return S::Exists;
  bool attached = false;
  const S context = attach_media_context(id, info.value(), &attached);
  if (context != S::Ok) [[unlikely]] {
    if (attached) (void)fifo_->detach_context(id, engine);
    return context;
  }
  const S status = fifo_->create_object(id, handle, cls);
  if (status != S::Ok && attached) [[unlikely]] (void)fifo_->detach_context(id, engine);
  return status;
}

Nv50FifoStatus Nv50Device::create_dma_object(uint32_t id, uint32_t handle, const mf::NvMemFifoDmaObject& object) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return S::NotReady;
  if (!fifo_->channel_open(id) || fifo_->channel_faulted(id)) [[unlikely]] return S::BadArgument;
  return fifo_->create_dma_object(id, handle, object);
}

Nv50FifoStatus Nv50Device::ib_get(uint32_t id, uint32_t* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || out == nullptr) [[unlikely]] return S::NotReady;
  if (!fifo_->channel_running(id)) [[unlikely]] return S::BadArgument;
  const uint32_t get = bar0_.read32(Nv50Fifo::userd(id) + 0x88);
  if (get == 0xffffffffu) [[unlikely]] return S::NoDevice;
  *out = get;
  return S::Ok;
}

Optional<uint32_t> Nv50Device::allocate_comptags(uint64_t bytes, uint8_t comp_mode) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return {};
  const Optional<uint32_t> count = comptags_.tags_for(bytes, comp_mode);
  if (!count.has_value()) [[unlikely]] return {};
  const Optional<uint32_t> first = comptags_.allocate(count.value());
  if (!first.has_value()) return {};
  if (!tag_ranges_.push_back(TagRange{first.value(), count.value()})) [[unlikely]] {
    (void)comptags_.release(first.value());
    return {};
  }
  return first;
}

bool Nv50Device::release_comptags(uint32_t first) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return false;
  for (uint64_t i = 0; i < tag_ranges_.count(); ++i) {
    if (tag_ranges_[i].first != first) continue;
    if (!comptags_.release(first)) [[unlikely]] return false;
    return tag_ranges_.remove_at(i);
  }
  return false;
}

Nv50FifoStatus Nv50Device::map(uint32_t id, const mf::NvMemFifoMapRequest& request) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return S::NotReady;
  if (request.tags) {
    // 9.2: tags only for VRAM in SINGLE or DOUBLE mode, and only cells this pool handed out for one buffer (the GPU writes them).
    const Optional<uint32_t> count = comptags_.tags_for(request.bytes, request.nv50_comp);
    if (!count.has_value() || request.aperture != mf::NvMemFifoAperture::Vram) [[unlikely]] return S::BadArgument;
    bool inside = false;
    for (const TagRange& range : tag_ranges_) {
      inside |= request.comptag_first >= range.first && request.comptag_first - range.first <= range.count &&
                count.value() <= range.count - (request.comptag_first - range.first);
    }
    if (!inside) [[unlikely]] return S::BadArgument;
  }
  const S status = fifo_->vm_map(id, request);
  if (status != S::Timeout || !fifo_->has_context(id, Nv50FifoEngine::Graph)) return status;
  // 9.3: PGRAPH did not go idle for its TLB flush: a hung PGRAPH. Reset it (the TLB is flushed by the reset) and flush every engine of
  // the channel again for the others.
  if (recover_graph_locked() != Nv50GrStatus::Ok) [[unlikely]] return S::Timeout;
  return nv50_gr_tlb_flush(chip_, memfifo_, bar0_, time_) == Nv50GrStatus::Ok ? S::Ok : S::Timeout;
}

Nv50FifoStatus Nv50Device::unmap(uint32_t id, uint64_t va, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return S::NotReady;
  const S status = fifo_->vm_unmap(id, va, bytes);
  if (status != S::Timeout || !fifo_->has_context(id, Nv50FifoEngine::Graph)) return status;
  if (recover_graph_locked() != Nv50GrStatus::Ok) [[unlikely]] return S::Timeout;
  return nv50_gr_tlb_flush(chip_, memfifo_, bar0_, time_) == Nv50GrStatus::Ok ? S::Ok : S::Timeout;
}

bool Nv50Device::channel_faulted(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  return running_ && fifo_->channel_faulted(id);
}

bool Nv50Device::graph_context_lost(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  return context_bit(context_lost_, id);
}

uint32_t Nv50Device::graph_errors(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  return id < kNv50Channels ? graph_errors_[id] : 0;
}

uint32_t Nv50Device::media_errors(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  return id < kNv50Channels ? media_errors_[id] : 0;
}

Nv50MpegInterrupt Nv50Device::last_mpeg_interrupt() {
  kernel::ScopedMutex guard(mutex_);
  return mpeg_report_;
}

Nv50FalconState Nv50Device::falcon_state(E engine) {
  kernel::ScopedMutex guard(mutex_);
  return falcons_ ? falcons_->state(engine) : Nv50FalconState::Absent;
}

Nv50XtensaState Nv50Device::xtensa_state(E engine) {
  kernel::ScopedMutex guard(mutex_);
  return xtensas_ ? xtensas_->state(engine) : Nv50XtensaState::Absent;
}

Nv50XtensaInterrupt Nv50Device::last_xtensa_interrupt() {
  kernel::ScopedMutex guard(mutex_);
  return xtensa_report_;
}

Nv50FalconInterrupt Nv50Device::last_falcon_interrupt() {
  kernel::ScopedMutex guard(mutex_);
  return falcon_report_;
}

Nv50CryptInterrupt Nv50Device::last_crypt_interrupt() {
  kernel::ScopedMutex guard(mutex_);
  return crypt_report_;
}

Nv50InterruptStats Nv50Device::stats() {
  kernel::ScopedMutex guard(mutex_);
  Nv50InterruptStats copy = stats_;
  copy.fast_calls = __atomic_load_n(&fast_calls_, __ATOMIC_RELAXED);
  copy.not_mine = __atomic_load_n(&not_mine_, __ATOMIC_RELAXED);
  return copy;
}

Nv50GrInterrupt Nv50Device::last_graph_interrupt() {
  kernel::ScopedMutex guard(mutex_);
  return graph_report_;
}

mf::NvMemFifoNv50Trap Nv50Device::last_vm_trap() {
  kernel::ScopedMutex guard(mutex_);
  return vm_trap_;
}

// ---- PTHERM and clocks (I5, I1) ----

Nv50ThermStatus Nv50Device::temperature(int32_t* celsius) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50ThermStatus::NoSensor;
  if (celsius == nullptr) [[unlikely]] return Nv50ThermStatus::BadArgument;
  // poll() reads the sensor and, on the GT215 family, compares it with the thresholds.
  const Nv50ThermStatus status = therm_.poll();
  if (status != Nv50ThermStatus::Ok) [[unlikely]] return status;
  *celsius = therm_.state().last_celsius;
  return Nv50ThermStatus::Ok;
}

Nv50ThermStatus Nv50Device::set_fan_percent(uint32_t percent) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50ThermStatus::NoFan;
  return therm_.set_fan_percent(percent);
}

Nv50ThermStatus Nv50Device::fan_percent(uint32_t* percent) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50ThermStatus::NoFan;
  return therm_.fan_percent(percent);
}

Nv50ThermStatus Nv50Device::fan_pulses(uint32_t* pulses) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return Nv50ThermStatus::NoFan;
  return therm_.tachometer_pulses(pulses);
}

Nv50ThermState Nv50Device::thermal_state() {
  kernel::ScopedMutex guard(mutex_);
  return therm_.state();
}

bool Nv50Device::clocks(Nv50Clocks* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || out == nullptr) [[unlikely]] return false;
  return nv50_clock_read(chip_, bar0_, identity_.crystal_khz, out);
}

}  // namespace hardware::nv_nv50
