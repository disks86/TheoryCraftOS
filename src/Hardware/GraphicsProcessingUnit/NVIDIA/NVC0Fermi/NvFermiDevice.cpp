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
// (14.8), PGRAPH (14.4), the PMU and the copy and video engines (14.2) and the display (PDISP, section 12) while they are up. What is
// not brought up (an engine without firmware, a display that is not there) stays masked: an unhandled bit re-fires at once.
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
  pci_device_ = config.vbios.ids.device;
  bar1_bytes_ = config.bars.bar1.bytes;
  {
    kernel::ScopedMutex guard(lock_);
    topology_read_ = false;
    engines_up_ = NvFermiEnginesUp{};
    gr_step_ = NvFermiGraphStep::None;
    gr_status_ = NvFermiStatus::Ok;
    gr_missing_.clear();
    pmu_status_ = NvFermiStatus::NoFirmware;
    display_status_ = NvFermiStatus::Unsupported;
    display_step_ = NvFermiDisplayStep::None;
  }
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
  // Step 8 continued: PGRAPH (not fatal).
  start_graph(config);
  // Step 8 continued: the copy and video engines (not fatal).
  start_engines(config);
  // 7.1 step 7 / 15.5: the PMU (not fatal).
  start_pmu(config);
  // Step 8 continued: the display (not fatal).
  start_display(config);

  // The interrupts: the deferred work (a thread, or pumped), the line (or polling), then the PMC trees (14.1).
  (void)work_.start("nv-fermi", &NvFermiDevice::on_work, this);
  lines_ = config.interrupts;
  line_ = config.line;
  msi_ = config.msi;
  set_tier(NvFermiTier::Driving);   // the deferred work may run from here
  const uint32_t serviced = kServicedUnits | (engines_up_.gr ? reg::kIntrPgraph : 0u) | (pmu_ ? reg::kIntrPmu : 0u) |
                            (engines_ ? engines_->interrupt_mask() : 0u) | (display_ ? reg::kIntrPdisp : 0u);
  const uint32_t armed = nvf_pmc_handled_mask(chip_, copy_engines_, display_ != nullptr, true) & serviced;
  __atomic_store_n(&armed_, armed, __ATOMIC_RELEASE);
  if (lines_ != nullptr) {
    line_attached_ = lines_->attach(line_, config.line_level, true, &NvFermiDevice::on_interrupt, this, "nv-fermi");
  }
  nvf_pmc_interrupt_arm(bar0_, armed);
  if (msi_) nvf_msi_rearm(chip_, bar0_);
  failed_ = NvFermiStartStep::Done;
  // [line attached][PGRAPH: up, not installed, no firmware source, failed]. Which copy and video engines are up: engines_up() and
  // engine_status(); the display: display_status().
  static constexpr const char* kRunning[2][4] = {
      {"running: PFIFO and channels (polled), PGRAPH up",
       "running: PFIFO and channels (polled); PGRAPH not up: NVIDIA's context-switch firmware is not installed (gr_missing_firmware)",
       "running: PFIFO and channels (polled); PGRAPH not up: no firmware source",
       "running: PFIFO and channels (polled); PGRAPH bring-up failed (gr_step, gr_status)"},
      {"running: PFIFO and channels (interrupt line), PGRAPH up",
       "running: PFIFO and channels (interrupt line); PGRAPH not up: NVIDIA's context-switch firmware is not installed (gr_missing_firmware)",
       "running: PFIFO and channels (interrupt line); PGRAPH not up: no firmware source",
       "running: PFIFO and channels (interrupt line); PGRAPH bring-up failed (gr_step, gr_status)"}};
  const uint32_t gr = engines_up_.gr                                                                       ? 0
                      : gr_step_ == NvFermiGraphStep::Firmware && gr_status_ == NvFermiStatus::NoFirmware ? 1
                      : gr_step_ == NvFermiGraphStep::None                                               ? 2
                                                                                                         : 3;
  status_ = kRunning[line_attached_ ? 1 : 0][gr];
  return NvFermiStatus::Ok;
}

void NvFermiDevice::start_graph(const NvFermiDeviceConfig& config) {
  kernel::ScopedMutex guard(lock_);
  if (config.firmware == nullptr) return;
  // 7.6: the one-time topology read (kept for GRAPH_UNITS too).
  NvFermiGrTopology topology;
  NvFermiStatus status = nvf_gr_read_topology(chip_, bar0_, &topology);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    gr_step_ = NvFermiGraphStep::Init;
    gr_status_ = status;
    return;
  }
  topology_ = topology;
  topology_read_ = true;
  graph_ = UniquePointer<NvFermiGraph>::make(allocator_, allocator_, chip_, bar0_, time_, *memory_, *fifo_);
  if (!graph_) [[unlikely]] {
    gr_step_ = NvFermiGraphStep::Buffers;
    gr_status_ = NvFermiStatus::NoSpace;
    return;
  }
  status = graph_->start(*config.firmware, topology_);
  gr_step_ = graph_->failed_step();
  gr_status_ = status;
  if (status != NvFermiStatus::Ok) {
    // Not up (NoFirmware is the ordinary case on a system without NVIDIA's images): PGRAPH stays masked and its classes unoffered. A
    // failure after the firmware started leaves PGRAPH as the failing step left it; the next start (or the PMC pulse of a recovery)
    // runs 7.6 again from step 1.
    (void)gr_missing_.assign(graph_->missing_firmware().view());
    graph_.reset();
    return;
  }
  engines_up_.gr = true;
}

void NvFermiDevice::start_engines(const NvFermiDeviceConfig& config) {
  kernel::ScopedMutex guard(lock_);
  engines_ = UniquePointer<NvFermiEngineSet>::make(allocator_, allocator_, chip_, fuses_, bar0_, time_, *memory_, *fifo_);
  if (!engines_) [[unlikely]] return;   // engine_status() reports NoSpace for every engine
  NvFermiEngineSetConfig set;
  set.copy = config.copy;
  set.firmware = config.firmware;
  engines_->start(set);
}

void NvFermiDevice::start_pmu(const NvFermiDeviceConfig& config) {
  kernel::ScopedMutex guard(lock_);
  if (!nvf_pmu_present(chip_)) {
    pmu_status_ = NvFermiStatus::Unsupported;   // GF117 (13.4)
    return;
  }
  if (config.pmu.code.empty()) {
    pmu_status_ = NvFermiStatus::NoFirmware;    // the ordinary case: no PMU image exists for Fermi (G6)
    return;
  }
  UniquePointer<NvFermiPmu> pmu = UniquePointer<NvFermiPmu>::make(allocator_, bar0_, time_, chip_);
  if (!pmu) [[unlikely]] {
    pmu_status_ = NvFermiStatus::NoSpace;
    return;
  }
  pmu_status_ = pmu->start(config.pmu);
  if (pmu_status_ != NvFermiStatus::Ok) [[unlikely]] return;   // (NvFermiPmu left it stopped, its interrupts masked)
  pmu_ = util::move(pmu);
}

void NvFermiDevice::start_display(const NvFermiDeviceConfig& config) {
  kernel::ScopedMutex guard(lock_);
  display_step_ = NvFermiDisplayStep::None;
  if (!config.display || config.bar1_scanout.empty()) {
    display_status_ = NvFermiStatus::Unsupported;   // switched off, or no CPU view of BAR1 for the picture
    return;
  }
  // The display tables (VideoBios.md section 6 and 12): the image again (DEVINIT gave it back after its run).
  NvFermiStatus status = vbios_.load(bar0_, chip_, crystal_khz_, config.vbios);
  if (status != NvFermiStatus::Ok) {
    display_status_ = status;   // NoFirmware: no image (the ordinary reason a board runs without its display), NoDevice, NoSpace
    display_step_ = NvFermiDisplayStep::Identify;
    return;
  }
  display_bios_ = UniquePointer<NvFermiDisplayBios>::make(allocator_, chip_, bar0_, time_, vbios_);
  display_memory_ = UniquePointer<NvFermiMemoryDisplayMemory>::make(allocator_, *memory_, bar0_, time_, kNvfBar1Window, config.bar1_scanout);
  if (!display_bios_ || !display_memory_) [[unlikely]] {
    stop_display();
    display_status_ = NvFermiStatus::NoSpace;
    display_step_ = NvFermiDisplayStep::Memory;
    return;
  }
  NvFermiDisplayEngineConfig display;
  display.allocator = &allocator_;
  display.bar0 = &bar0_;
  display.time = &time_;
  display.memory = display_memory_.get();
  display.bios = display_bios_.get();
  display.chip = chip_;
  display.vram_bytes = fb_.vram.size;
  display.name = chip_.code_name;
  display.edid = config.display_edid;
  display.links = config.display_links;
  display_ = UniquePointer<NvFermiDisplayEngine>::make(allocator_, display);
  if (!display_) [[unlikely]] {
    stop_display();
    display_status_ = NvFermiStatus::NoSpace;
    display_step_ = NvFermiDisplayStep::Memory;
    return;
  }
  status = display_->start();
  if (status != NvFermiStatus::Ok) {
    // The engine undid its own steps; the board runs without a display (a fused-off or headless one is an ordinary case).
    display_step_ = display_->step();
    stop_display();
    display_status_ = status;
    return;
  }
  display_status_ = NvFermiStatus::Ok;
}

void NvFermiDevice::stop_display() {
  if (display_) display_->stop();   // the display device first, the scanout area unmapped, the objects given back
  display_.reset();
  display_memory_.reset();
  display_bios_.reset();
  vbios_.clear();
}

nv_evo::NvEvoDisplayDevice* NvFermiDevice::display_device() {
  kernel::ScopedMutex guard(lock_);
  return display_ && display_->running() ? display_->display() : nullptr;
}

NvFermiStatus NvFermiDevice::display_status() {
  kernel::ScopedMutex guard(lock_);
  return display_status_;
}

NvFermiDisplayStep NvFermiDevice::display_step() {
  kernel::ScopedMutex guard(lock_);
  return display_step_;
}

bool NvFermiDevice::display_lit() {
  kernel::ScopedMutex guard(lock_);
  return display_ && display_->lit();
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
  // The display first (7.1 in reverse): its scanout mapping and objects live in the memory stopped last.
  stop_display();
  if (fifo_) fifo_->stop();
  // After PFIFO: the channels (and their address spaces) are gone, so the contexts only give their memory back.
  if (graph_) graph_->stop();
  graph_.reset();
  if (engines_) engines_->stop();   // the falcons shut down (8.1), the contexts and kept images given back
  engines_.reset();
  if (pmu_) pmu_->stop();
  pmu_.reset();
  engines_up_ = NvFermiEnginesUp{};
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

// ---- Section 17 ----

uint64_t NvFermiDevice::vram_in_use() {
  kernel::ScopedMutex guard(lock_);
  return memory_ ? memory_->vram_in_use() : 0;
}

NvFermiStatus NvFermiDevice::gpu_time_ns(uint64_t* time_ns) {
  *time_ns = 0;
  kernel::ScopedMutex guard(lock_);
  if (tier_ == NvFermiTier::Off) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_ptimer_read(bar0_, time_ns);
}

NvFermiStatus NvFermiDevice::gr_topology(NvFermiGrTopology* out) {
  kernel::ScopedMutex guard(lock_);
  if (tier_ == NvFermiTier::Off) [[unlikely]] return NvFermiStatus::BadArgument;
  if (!topology_read_) {
    NvFermiGrTopology topology;
    const NvFermiStatus status = nvf_gr_read_topology(chip_, bar0_, &topology);
    if (status != NvFermiStatus::Ok) [[unlikely]] return status;
    topology_ = topology;
    topology_read_ = true;
  }
  *out = topology_;
  return NvFermiStatus::Ok;
}

NvFermiEnginesUp NvFermiDevice::engines_up() {
  kernel::ScopedMutex guard(lock_);
  if (tier_ != NvFermiTier::Driving) return NvFermiEnginesUp{};
  NvFermiEnginesUp up = engines_up_;
  // nvf_falcon_bit of CE0/CE1 is kNvfCopyEngine0/1; the video bits are MSVLD, MSPDEC, MSPPP from bit 0.
  up.copy = engines_ ? engines_->copy_up() : 0;
  up.video = engines_ ? engines_->video_up() : 0;
  return up;
}

NvFermiStatus NvFermiDevice::engine_status(NvFermiFalconId id) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) return NvFermiStatus::NoFirmware;
  return engines_ ? engines_->status(id) : NvFermiStatus::NoSpace;
}

FixedString<64> NvFermiDevice::engine_missing_firmware(NvFermiFalconId id) {
  kernel::ScopedMutex guard(lock_);
  return driving() && engines_ ? engines_->missing(id) : FixedString<64>();
}

NvFermiGraphStep NvFermiDevice::gr_step() {
  kernel::ScopedMutex guard(lock_);
  return gr_step_;
}

NvFermiStatus NvFermiDevice::gr_status() {
  kernel::ScopedMutex guard(lock_);
  return gr_status_;
}

FixedString<64> NvFermiDevice::gr_missing_firmware() {
  kernel::ScopedMutex guard(lock_);
  return gr_missing_;
}

uint32_t NvFermiDevice::gr_context_bytes() {
  kernel::ScopedMutex guard(lock_);
  return driving() && engines_up_.gr && graph_ ? graph_->info().context_bytes : 0;
}

NvFermiStatus NvFermiDevice::zbc_color(uint8_t format, const uint32_t (&ds)[4], const uint32_t (&l2)[4], uint8_t* index) {
  *index = 0;
  kernel::ScopedMutex guard(lock_);
  if (!driving() || !engines_up_.gr || !graph_) [[unlikely]] return NvFermiStatus::Unsupported;
  return graph_->zbc_color(format, ds, l2, index);
}

NvFermiStatus NvFermiDevice::zbc_depth(uint8_t format, uint32_t ds, uint32_t l2, uint8_t* index) {
  *index = 0;
  kernel::ScopedMutex guard(lock_);
  if (!driving() || !engines_up_.gr || !graph_) [[unlikely]] return NvFermiStatus::Unsupported;
  return graph_->zbc_depth(format, ds, l2, index);
}

bool NvFermiDevice::pmu_up() {
  kernel::ScopedMutex guard(lock_);
  return driving() && pmu_;
}

NvFermiStatus NvFermiDevice::pmu_status() {
  kernel::ScopedMutex guard(lock_);
  return pmu_status_;
}

NvFermiStatus NvFermiDevice::pmu_i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value) {
  *value = 0;
  kernel::ScopedMutex guard(lock_);
  if (!driving() || !pmu_) [[unlikely]] return NvFermiStatus::Unsupported;
  return pmu_->i2c_read8(port, address, reg, value);
}

NvFermiStatus NvFermiDevice::pmu_i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync) {
  kernel::ScopedMutex guard(lock_);
  if (!driving() || !pmu_) [[unlikely]] return NvFermiStatus::Unsupported;
  return pmu_->i2c_write8(port, address, reg, value, sync);
}

NvFermiStatus NvFermiDevice::pmu_run_memx(ArrayView<const NvFermiMemxOp> ops, nv_falcon::NvFalconMemxResult* result) {
  *result = nv_falcon::NvFalconMemxResult{};
  kernel::ScopedMutex guard(lock_);
  if (!driving() || !pmu_) [[unlikely]] return NvFermiStatus::Unsupported;
  return pmu_->run_memx(ops, result);
}

// ---- The driving tier ----

NvFermiStatus NvFermiDevice::create_channel(const NvFermiChannelConfig& config, uint32_t* id) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  if (config.graph && (!engines_up_.gr || !graph_)) [[unlikely]] return NvFermiStatus::Unsupported;
  if (config.engines != 0 && (!engines_ || (config.engines & ~engines_->up()) != 0)) [[unlikely]] return NvFermiStatus::Unsupported;
  uint32_t created = kNvfChannels;
  NvFermiStatus status = fifo_->create_channel(config, &created);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  if (config.graph) {
    status = graph_->attach(created);
    if (status != NvFermiStatus::Ok) [[unlikely]] {
      (void)fifo_->destroy_channel(created);
      return status;
    }
  }
  if (config.engines != 0) {
    status = engines_->attach(created, config.engines);
    if (status != NvFermiStatus::Ok) [[unlikely]] {
      (void)fifo_->destroy_channel(created);
      if (config.graph) graph_->forget(created);
      return status;
    }
  }
  *id = created;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiDevice::destroy_channel(uint32_t id) {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  // PFIFO first (disable, preempt, off the runlist, unbind): the context is no longer in use when its memory goes back.
  const NvFermiStatus status = fifo_->destroy_channel(id);
  if (fifo_->channel_state(id) == NvFermiChannelState::Free) {
    if (graph_) graph_->forget(id);
    if (engines_) engines_->forget(id);
  }
  return status;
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

NvFermiStatus NvFermiDevice::map_bar1(const NvFermiMapping& mapping, NvFermiMapped* out) {
  kernel::ScopedMutex guard(lock_);
  if (!driving() || out == nullptr) [[unlikely]] return NvFermiStatus::BadArgument;
  // Only VRAM, only above the USERD array, never over the display's scanout mapping (kNvfBar1Window up), never past BAR1.
  if (mapping.aperture != nv_memfifo::NvMemFifoAperture::Vram || mapping.bytes == 0 || mapping.va < kNvfBar1Window ||
      mapping.va > bar1_bytes_ || mapping.bytes > bar1_bytes_ - mapping.va) [[unlikely]]
    return NvFermiStatus::BadArgument;
  if (display_memory_ && display_memory_->mapped()) {
    const uint64_t first = kNvfBar1Window, end = kNvfBar1Window + display_memory_->scanout_bytes();
    if (mapping.va < end && first < mapping.va + mapping.bytes) [[unlikely]] return NvFermiStatus::BadArgument;
  }
  return memory_->map(memory_->bar1(), mapping, out);
}

NvFermiStatus NvFermiDevice::unmap_bar1(uint64_t va, uint64_t bytes, const NvFermiMapped& mapped) {
  kernel::ScopedMutex guard(lock_);
  if (!driving() || va < kNvfBar1Window || bytes == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  return memory_->unmap(memory_->bar1(), va, bytes, mapped);
}

NvFermiStatus NvFermiDevice::bar_flush() {
  kernel::ScopedMutex guard(lock_);
  if (!driving()) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_bar_write_flush(bar0_, time_);
}

bool NvFermiDevice::display_scanout(uint64_t* vram, uint64_t* bytes) {
  kernel::ScopedMutex guard(lock_);
  if (!display_ || !display_->running() || !display_memory_ || !display_memory_->mapped()) return false;
  *vram = display_memory_->scanout_vram();
  *bytes = display_memory_->scanout_bytes();
  return true;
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
  // A PMU whose firmware halted was taken down in its pass: its bit leaves the armed set (the routine re-armed with the old one).
  if ((armed & reg::kIntrPmu) != 0 && !pmu_) [[unlikely]] {
    const uint32_t now = __atomic_load_n(&armed_, __ATOMIC_ACQUIRE) & ~reg::kIntrPmu;
    __atomic_store_n(&armed_, now, __ATOMIC_RELEASE);
    nvf_pmc_interrupt_arm(bar0_, now);
  }
  // An engine whose firmware halted was taken down in its pass: its bit leaves the armed set.
  constexpr uint32_t kEngineBits = reg::kIntrCe0 | reg::kIntrCe1 | reg::kIntrMsvld | reg::kIntrMspdec | reg::kIntrMsppp;
  const uint32_t engines_lost = armed & kEngineBits & ~(engines_ ? engines_->interrupt_mask() : 0u);
  if (engines_lost != 0) [[unlikely]] {
    const uint32_t now = __atomic_load_n(&armed_, __ATOMIC_ACQUIRE) & ~engines_lost;
    __atomic_store_n(&armed_, now, __ATOMIC_RELEASE);
    nvf_pmc_interrupt_arm(bar0_, now);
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
      if (nvf_gpio_interrupt(bar0_, &report) && display_) {
        // DisplayEvo.md 12.13.2: the edges of the hot-plug lines the display watches.
        stats_.hotplug_changes += display_->gpio_edges(report.rising, report.falling) != 0 ? 1u : 0u;
      }
      break;
    }
    case reg::kIntrPdisp: {
      ++stats_.display;
      if (display_) (void)display_->interrupt();   // (not armed without the display)
      break;
    }
    case reg::kIntrPgraph: {
      ++stats_.pgraph;
      if (!graph_) break;   // (not armed without PGRAPH)
      NvFermiGrReport report;
      (void)graph_->interrupt(&report);
      if (report.channel_error) {
        // 14.4: the channel whose work faulted is recovered by PFIFO (10.11) with PGRAPH among its engines.
        const Optional<uint32_t> channel = fifo_->channel_of_instance(report.channel_instance);
        if (channel.has_value()) {
          fifo_->queue_recovery(channel.value(), 1u << static_cast<uint32_t>(NvFermiEngine::Graph));
          ++stats_.gr_channel_errors;
        }
      }
      stats_.last_gr = report;
      break;
    }
    case reg::kIntrPmu: {
      ++stats_.pmu;
      if (!pmu_) break;   // (not armed without the PMU)
      (void)pmu_->interrupt();
      stats_.last_pmu = pmu_->events();
      if (!pmu_->started()) {
        // 14.2 bit 4: the firmware stopped. Nothing answers the queues any more; the PMU stays off until the next start.
        pmu_.reset();
        pmu_status_ = NvFermiStatus::DeviceError;
      }
      break;
    }
    case reg::kIntrCe0: engine_interrupt(NvFermiFalconId::Ce0); break;
    case reg::kIntrCe1: engine_interrupt(NvFermiFalconId::Ce1); break;
    case reg::kIntrMsvld: engine_interrupt(NvFermiFalconId::Msvld); break;
    case reg::kIntrMspdec: engine_interrupt(NvFermiFalconId::Mspdec); break;
    case reg::kIntrMsppp: engine_interrupt(NvFermiFalconId::Msppp); break;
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

void NvFermiDevice::engine_interrupt(NvFermiFalconId id) {
  if (nvf_falcon_is_video(id)) {
    ++stats_.video;
  } else {
    ++stats_.copy;
  }
  if (!engines_) return;   // (not armed without the set)
  const NvFermiEngineInterrupt report = engines_->interrupt(id);
  stats_.engine_channel_errors += report.channel_queued ? 1u : 0u;
  stats_.engines_halted += report.halted ? 1u : 0u;
  stats_.last_engine = report;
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
  // 10.11 step 3: the engine's own initialisation after its PMC pulse. Runs in the deferred work, under the device lock.
  if (engine == NvFermiEngine::Graph && graph_ && engines_up_.gr) {
    ++stats_.gr_recoveries;
    if (graph_->recover()) return true;
    // 7.7 failed: PGRAPH is off until the next start; its interrupt is masked and its classes are no longer offered.
    engines_up_.gr = false;
    gr_step_ = NvFermiGraphStep::Init;
    gr_status_ = NvFermiStatus::DeviceError;
    const uint32_t armed = __atomic_load_n(&armed_, __ATOMIC_ACQUIRE) & ~reg::kIntrPgraph;
    __atomic_store_n(&armed_, armed, __ATOMIC_RELEASE);
    nvf_pmc_interrupt_arm(bar0_, armed);   // (the routine re-armed the trees with the old mask before the recovery ran)
    return false;
  }
  // A copy or video engine: its firmware again (an engine that was never up, or whose restart fails, stays unusable).
  const Optional<NvFermiFalconId> falcon = nvf_falcon_of_fifo_engine(engine);
  if (!falcon.has_value() || !engines_) return false;
  const uint32_t restarts = engines_->restarts();
  const bool ok = engines_->reinit(falcon.value());
  stats_.engine_restarts += engines_->restarts() - restarts;
  if (!ok) {
    // Its interrupt leaves the armed set at once (the routine re-armed the trees with the old mask before the recovery ran).
    const uint32_t armed = __atomic_load_n(&armed_, __ATOMIC_ACQUIRE) & ~nvf_falcon_info(falcon.value()).pmc_interrupt;
    __atomic_store_n(&armed_, armed, __ATOMIC_RELEASE);
    nvf_pmc_interrupt_arm(bar0_, armed);
  }
  return ok;
}

}  // namespace hardware::nv_fermi
