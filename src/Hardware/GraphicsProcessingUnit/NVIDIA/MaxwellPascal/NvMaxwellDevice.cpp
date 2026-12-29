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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPrivring.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellTherm.hpp"

namespace hardware::nv_maxwell {

namespace {

// The fixed stall-tree bits the device handles (14.1, 7.7 step 7); the copy engines' and the RTOS falcon's come from PTOP.
constexpr uint32_t kHandledBits = reg::kIntrPrivring | reg::kIntrLtc | reg::kIntrTherm | reg::kIntrPfifo;
// The USERD window of BAR1: a 2 MiB multiple at a 2 MiB boundary, the largest page the linear view of BAR1 can use (Pascal, 9.2).
constexpr uint64_t kUserdWindowAlign = uint64_t{2} << 20;

void copy_text(char* out, uint32_t size, const char* a, const char* b = nullptr) {
  uint32_t at = 0;
  const char* const parts[] = {a, b};
  for (const char* text : parts) {
    if (!text) continue;
    for (uint32_t i = 0; text[i] != '\0' && at + 1 < size; ++i) out[at++] = text[i];
  }
  out[at] = '\0';
}

}  // namespace

const char* nvmaxwell_stage_name(NvMaxwellStage stage) {
  switch (stage) {
    case NvMaxwellStage::None: return "none";
    case NvMaxwellStage::Identified: return "identified";
    case NvMaxwellStage::Mc: return "MC and privring";
    case NvMaxwellStage::Vbios: return "VBIOS";
    case NvMaxwellStage::Posted: return "posted";
    case NvMaxwellStage::Memory: return "FB and LTC";
    case NvMaxwellStage::Bars: return "MMU and BARs";
    case NvMaxwellStage::Fifo: return "PFIFO";
    case NvMaxwellStage::Vpr: return "VPR";
    case NvMaxwellStage::Acr: return "ACR";
    case NvMaxwellStage::Ce: return "copy engines";
    case NvMaxwellStage::Thermal: return "thermal";
    case NvMaxwellStage::Running: return "running";
  }
  return "?";
}

NvMaxwellDevice::NvMaxwellDevice(const NvMaxwellDeviceConfig& config)
    : config_(config), bar0_(*config.bar0), time_(*config.time), vbios_(*config.allocator),
      memory_(*config.allocator, *config.bar0, *config.time), acr_memory_(*config.allocator, memory_, *config.bar0, *config.time),
      acr_(*config.allocator) {}

void NvMaxwellDevice::set_status(const char* text) { copy_text(status_, sizeof(status_), text); }

NvMaxwellStatus NvMaxwellDevice::fail(NvMaxwellStatus status, const char* step) {
  copy_text(status_, sizeof(status_), step, nvmaxwell_status_name(status));
  return status;
}

NvMaxwellStatus NvMaxwellDevice::start() {
  if (running()) return NvMaxwellStatus::Ok;
  const NvMaxwellStatus s = bring_up();
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    char keep[sizeof(status_)];
    copy_text(keep, sizeof(keep), status_);
    stop();
    copy_text(status_, sizeof(status_), keep);
    return s;
  }
  stage_ = NvMaxwellStage::Running;
  set_status(acr_.state() == NvMaxwellAcrState::Loaded ? "running (FB, MMU and BARs, PFIFO, ACR, CE, sensors; no GR or display yet)"
             : chip_.acr == NvMaxwellAcr::None       ? "running (FB, MMU and BARs, PFIFO, CE, sensors; no GR or display yet)"
                                                     : "running without the ACR firmware (CE; no GR or display)");
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellDevice::bring_up() {
  // 1. PMC_BOOT_0 and the variant.
  const uint32_t boot0 = bar0_.read32(reg::kPmcBoot0);
  if (nvmaxwell_is_dead(boot0)) [[unlikely]] return fail(NvMaxwellStatus::DeviceLost, "PMC_BOOT_0: ");
  if (!nvmaxwell_describe(boot0, &chip_)) [[unlikely]] return fail(NvMaxwellStatus::Unsupported, "not a Maxwell/Pascal chip: ");
  if (chip_.tegra) [[unlikely]] return fail(NvMaxwellStatus::Unsupported, "Tegra part (the Tegra unit drives it): ");
  const char* product = nvmaxwell_product_name(config_.pci_device, config_.subsystem_vendor, config_.subsystem_device);
  // NVIDIA's table spells the vendor already; nouveau's and the chip name do not.
  const char* label = product ? product : chip_.name;
  const bool has_vendor = label[0] == 'N' && label[1] == 'V' && label[2] == 'I' && label[3] == 'D' && label[4] == 'I' && label[5] == 'A';
  copy_text(name_, sizeof(name_), has_vendor ? "" : "NVIDIA ", label);
  stage_ = NvMaxwellStage::Identified;

  // 2. MC and privring (7.1 steps 1-2, 7.3).
  pmc_before_ = bar0_.read32(reg::kPmcEnable);
  pmc_saved_ = true;
  NvMaxwellStatus s = nvmaxwell_mc_init(chip_, bar0_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "MC init: ");
  interrupts_.emplace(chip_, bar0_);
  if (s = nvmaxwell_privring_init(chip_, bar0_, time_); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "privring: ");
  stage_ = NvMaxwellStage::Mc;

  // 3. VBIOS and devinit.
  if (s = post(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  stage_ = NvMaxwellStage::Posted;

  // 4. Engines, FB, LTC.
  if (s = memory(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  stage_ = NvMaxwellStage::Memory;

  // 5. VRAM, the MMU set-up of 7.4 steps 4-8, the LTC set-up of 7.5, BAR1 and BAR2 (7 step 4, 9.4).
  if (s = memory_.start(chip_, fb_, ltc_, config_.bar1_bytes, config_.bar2_bytes); s != NvMaxwellStatus::Ok) [[unlikely]]
    return fail(s, "MMU and BARs: ");
  stage_ = NvMaxwellStage::Bars;

  // 6. PFIFO (7.7 steps 1-6), PTOP included.
  if (s = fifo_start(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  stage_ = NvMaxwellStage::Fifo;

  // 7. The VPR scrub on GP102..GP108 (7.6), on the NVDEC falcon PTOP named.
  s = nvmaxwell_vpr_scrub(chip_, bar0_, time_, fifo_, config_.firmware, *config_.allocator, &vpr_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, vpr_.locked ? "VPR still locked: " : "VPR scrub: ");
  stage_ = NvMaxwellStage::Vpr;

  // 8. The ACR (7 step 6, 8.6 steps 1-4).
  if (s = acr_start(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  stage_ = NvMaxwellStage::Acr;

  // 9. The copy engines (7 step 7, 13.1).
  if (s = ce_start(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  stage_ = NvMaxwellStage::Ce;

  // 10. Thermal (a chip without a usable sensor is not an error).
  thermal();
  stage_ = NvMaxwellStage::Thermal;

  // 11. Interrupts (7.1 steps 3-4, 7.7 step 7), the copy engines' and the RTOS falcon's bits with them.
  interrupts_.value().allow(0, kHandledBits | ce_bits_ | rtos_bit_);
  interrupts_.value().arm();
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellDevice::post() {
  nv_vbios::NvVbiosPciIds ids;
  ids.vendor = 0x10de;
  ids.device = config_.pci_device;
  ids.subsystem_vendor = config_.subsystem_vendor;
  ids.subsystem_device = config_.subsystem_device;
  const uint32_t crystal = nvmaxwell_crystal_khz(bar0_.read32(kNvMaxwellStrap));
  const NvMaxwellStatus loaded = vbios_.load(bar0_, chip_, crystal, ids, config_.vbios);
  if (loaded == NvMaxwellStatus::DeviceLost || loaded == NvMaxwellStatus::OutOfMemory) [[unlikely]] return fail(loaded, "VBIOS: ");
  stage_ = NvMaxwellStage::Vbios;

  NvMaxwellScripts scripts(chip_, bar0_, time_, vbios_);
  NvMaxwellStatus s = nvmaxwell_post_decision(chip_, bar0_, scripts.vga(), config_.resumed, &post_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "posted test: ");
  if (post_ == NvMaxwellPostDecision::NeedsPost && !vbios_.loaded()) [[unlikely]]
    return fail(loaded == NvMaxwellStatus::Ok ? NvMaxwellStatus::NoFirmware : loaded, "not posted and no VBIOS image: ");
  if (s = nvmaxwell_devinit(chip_, bar0_, time_, post_, scripts.inputs(), &devinit_); s != NvMaxwellStatus::Ok) [[unlikely]]
    return fail(s, "devinit: ");
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellDevice::memory() {
  NvMaxwellStatus s = nvmaxwell_read_engines(chip_, bar0_, &engines_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "engine fuses: ");
  if (s = nvmaxwell_fb_detect(chip_, bar0_, time_, &fb_); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "FB size: ");
  if (s = nvmaxwell_fb_mixed_density(chip_, bar0_, fb_); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "mixed density: ");
  if (chip_.fb == NvMaxwellFb::Gp100) {
    // 7.4 step 3: the RAM scripts of the memory clock table (BIT 'P' +4).
    if (!vbios_.loaded()) [[unlikely]] return fail(NvMaxwellStatus::NoFirmware, "GP100 RAM scripts: ");
    NvMaxwellScripts scripts(chip_, bar0_, time_, vbios_);
    s = nvmaxwell_gp100_ram_scripts(chip_, bar0_, vbios_.rom(), vbios_.perf_pointers().rammap, scripts.interpreter());
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "GP100 RAM scripts: ");
  }
  if (s = nvmaxwell_ltc_probe(chip_, bar0_, &ltc_); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "LTC: ");
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellDevice::fifo_start() {
  uint32_t channels = 0;
  NvMaxwellStatus s = nvmaxwell_fifo_channels(chip_, bar0_, &channels);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "PFIFO channels: ");
  // 7.7 step 5: USERD in VRAM, mapped through BAR1. BAR1 keeps the firmware's linear view of VRAM from 0 (NvMaxwellMemory), where the boot
  // framebuffer lives; USERD takes a window at the top of that view instead, 2 MiB aligned at both ends so that no page of the linear
  // mapping is cut (unmap refuses that), backed by its own VRAM block.
  const uint64_t userd_bytes = (uint64_t{channels} * kFifoUserdBytes + kUserdWindowAlign - 1) & ~(kUserdWindowAlign - 1);
  const uint64_t top = memory_.report().bar1_identity_bytes & ~(kUserdWindowAlign - 1);
  if (top < userd_bytes) [[unlikely]] return fail(NvMaxwellStatus::OutOfMemory, "USERD: BAR1 too small: ");
  const Optional<NvMaxwellVramBlock> block = memory_.allocate_vram(userd_bytes, kUserdWindowAlign);
  if (!block.has_value()) [[unlikely]] return fail(NvMaxwellStatus::OutOfMemory, "USERD: ");
  userd_ = block.value();
  const uint64_t window = top - userd_bytes;
  NvMaxwellAddressSpace& bar1 = memory_.bar1();
  if (s = bar1.unmap(window, userd_bytes); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "USERD BAR1 window: ");
  userd_window_ = true;
  userd_bar1_ = window;
  NvMaxwellMapRequest map;
  map.va = window;
  map.bytes = userd_bytes;
  map.aperture = nv_memfifo::NvMemFifoAperture::Vram;
  map.physical = userd_.address;
  map.kind = 0;   // pitch
  if (s = bar1.map(map); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "USERD BAR1 mapping: ");
  userd_mapped_ = true;
  // The BAR1 space is bound (9.4): its TLB holds the old translations of the window.
  if (s = bar1.invalidate(bar0_, time_, true); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "USERD BAR1 invalidate: ");
  NvMaxwellFifoSetup setup;
  setup.userd_bar1 = window;
  setup.bar1_bytes = memory_.report().bar1_bytes;
  setup.ce_fused = engines_.ce_mask;
  if (s = nvmaxwell_fifo_init(chip_, bar0_, setup, &fifo_); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "PFIFO: ");
  fifo_up_ = true;
  return NvMaxwellStatus::Ok;
}

void NvMaxwellDevice::fifo_stop() {
  const bool alive = !nvmaxwell_is_dead(bar0_.read32(reg::kPmcBoot0));
  // No interrupt of PFIFO left enabled (7.7 step 6 undone); PMC_ENABLE, written back after this, resets the unit.
  if (fifo_up_ && alive) bar0_.write32(reg::kFifoIntrEnable, 0);
  fifo_up_ = false;
  fifo_ = NvMaxwellFifoInfo{};
  if (userd_window_) {
    // The linear view of BAR1 back as NvMaxwellMemory set it up. The tables of the window already exist, so this allocates nothing; a
    // failure only leaves the window unmapped until the memory stage, which runs next, takes BAR1 down.
    NvMaxwellAddressSpace& bar1 = memory_.bar1();
    const uint64_t bytes = userd_.bytes;
    if (userd_mapped_) (void)bar1.unmap(userd_bar1_, bytes);
    NvMaxwellMapRequest map;
    map.va = userd_bar1_;
    map.bytes = bytes;
    map.aperture = nv_memfifo::NvMemFifoAperture::Vram;
    map.physical = userd_bar1_;
    map.kind = 0;
    if (bar1.map(map) == NvMaxwellStatus::Ok && alive) (void)bar1.invalidate(bar0_, time_, true);
  }
  userd_window_ = userd_mapped_ = false;
  userd_bar1_ = 0;
  if (userd_.valid) memory_.release_vram(userd_);
  userd_ = NvMaxwellVramBlock{};
}

void NvMaxwellDevice::FifoEvents::mmu_fault(const NvMaxwellMmuFault& fault) {
  ++device_.counters_.mmu_faults;
  device_.last_fault_.valid = true;
  device_.last_fault_.fault = fault;   // fault units 4 and 5 also come through bar_fault()
}

void NvMaxwellDevice::FifoEvents::bar_fault(uint32_t bar) { bars |= 1u << (bar & 31); }

bool NvMaxwellDevice::FifoEvents::software_method(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {
  return false;   // no channel and so no software object exists at this stage: the PBDMA error path reports it
}

void NvMaxwellDevice::FifoEvents::pbdma_error(uint32_t, uint32_t, uint32_t, uint32_t, bool) { ++device_.counters_.pbdma_errors; }

void NvMaxwellDevice::FifoEvents::ctxsw_timeout() {}   // recorded in last_fifo(); no channel can be resident at this stage

void NvMaxwellDevice::FifoEvents::non_stall() {}       // bit 31 is never enabled (7.7 step 6)

void NvMaxwellDevice::fifo_service() {
  ++counters_.fifo_events;
  FifoEvents events(*this);
  nvmaxwell_fifo_intr(chip_, fifo_, bar0_, events, &fifo_report_);
  counters_.fifo_masked += static_cast<uint32_t>(__builtin_popcount(fifo_report_.masked));
  if (events.bars != 0) {
    // 14.3: the BAR spaces map their whole aperture up front (9.4), so there is no mapping to fix: the fault is acknowledged.
    counters_.bar_faults += static_cast<uint32_t>(__builtin_popcount(events.bars));
    (void)nvmaxwell_bar_fault_recover(bar0_);   // a dead read here is reported by the next pass's PMC read
  }
}

NvMaxwellStatus NvMaxwellDevice::acr_start() {
  acr_missing_[0] = '\0';
  if (chip_.acr == NvMaxwellAcr::None) return NvMaxwellStatus::Ok;   // GM107 / GM108: FECS and GPCCS boot unsigned (7.10)
  // 8.1-8.5, 8.6 steps 1-2: the files, the WPR image in VRAM, the ACR space and the HS copies. The GPU is only read so far.
  NvMaxwellStatus s = acr_.prepare(chip_, bar0_, time_, fifo_, config_.firmware, acr_memory_);
  if (s == NvMaxwellStatus::NoFirmware) {
    // A board without linux-firmware's nvidia/<chip>/ files: the device runs without PGRAPH. prepare() released everything.
    const StringView missing = acr_.missing();
    if (!missing.copy_to(ArrayView<char>(acr_missing_, sizeof(acr_missing_)))) acr_missing_[0] = '\0';
    return NvMaxwellStatus::Ok;
  }
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "ACR firmware: ");
  // 8.6 steps 3-4: the HS load with the WPR check, then the RTOS. On a failure stop() runs the unload (the load may have set the WPR).
  if (s = acr_.load(); s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "ACR load: ");
  if (nvmaxwell_acr_rtos(chip_) == NvMaxwellRtos::Sec2) {
    const NvMaxwellEngine* sec2 = fifo_.find(NvMaxwellEngineKind::Sec2, 0);
    // PTOP names SEC2's bit (prepare() already refused a table without SEC2); Pascal's fixed assignment otherwise (5.1).
    rtos_bit_ = sec2 && sec2->has_interrupt && sec2->interrupt < 32 ? 1u << sec2->interrupt : reg::kIntrSec2Pascal;
  }
  return NvMaxwellStatus::Ok;
}

void NvMaxwellDevice::acr_stop() {
  rtos_bit_ = 0;
  const NvMaxwellAcrState state = acr_.state();
  if (state == NvMaxwellAcrState::Loaded || state == NvMaxwellAcrState::Failed) {
    // 8.6 step 6. On a dead GPU the falcon polls read all-ones and fail at once; the memory goes with the memory stage either way.
    acr_unload_ = nvmaxwell_is_dead(bar0_.read32(reg::kPmcBoot0)) ? NvMaxwellStatus::DeviceLost : acr_.unload();
  }
  acr_.release();   // gives acr_memory_ back (WPR area, ACR space, HS copies)
}

NvMaxwellStatus NvMaxwellDevice::ce_start() {
  ce_count_ = 0;
  ce_bits_ = 0;
  last_ce_ = NvMaxwellCeEvent{};
  for (uint32_t i = 0; i < fifo_.engine_count; ++i) {
    const NvMaxwellEngine& engine = fifo_.engines[i];
    if (engine.kind != NvMaxwellEngineKind::Ce) continue;
    // A CE the fuses report absent (fifo_.unfused_ce) has no status registers to read; one without a PTOP interrupt cannot be serviced.
    if (engine.instance >= kMaxCeInstances || ((engines_.ce_mask >> engine.instance) & 1) == 0 || !engine.has_interrupt) continue;
    // nvmaxwell_fifo_engines refused duplicates and the fixed units of 5.1, so the bit is the CE's own.
    if (engine.interrupt >= 32 || ce_count_ >= kMaxCeInstances) [[unlikely]] return fail(NvMaxwellStatus::BadTopology, "copy engines: ");
    // 13.1: a status word left from before the start is logged and cleared before the bit is allowed.
    NvMaxwellCeEvent event;
    const NvMaxwellStatus s = nvmaxwell_ce_intr(chip_, bar0_, engines_.ce_mask, engine.instance, &event);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return fail(s, "copy engines: ");
    if (event.status != 0) {
      ++counters_.ce_stale;
      last_ce_ = event;
    }
    ce_lines_[ce_count_].instance = engine.instance;
    ce_lines_[ce_count_].bit = 1u << engine.interrupt;
    ++ce_count_;
    ce_bits_ |= 1u << engine.interrupt;
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellDevice::ce_service(uint32_t leaf0) {
  NvMaxwellStatus result = NvMaxwellStatus::Ok;
  for (uint32_t i = 0; i < ce_count_; ++i) {
    const CeLine& line = ce_lines_[i];
    if ((leaf0 & line.bit) == 0) continue;
    // 14.1: log and clear. nvmaxwell_ce_intr writes the status back (and clears the Maxwell launch error with 0).
    NvMaxwellCeEvent event;
    const NvMaxwellStatus s = nvmaxwell_ce_intr(chip_, bar0_, engines_.ce_mask, line.instance, &event);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] {
      result = s;
      continue;
    }
    if (event.status == 0) continue;   // nothing pending any more (a bit seen in a shared pass)
    ++counters_.ce_events;
    counters_.ce_launch_errors += event.launch_error;
    counters_.ce_unknown += event.unknown_bits() != 0;
    last_ce_ = event;
  }
  return result;
}

void NvMaxwellDevice::thermal() {
  therm_up_ = nvmaxwell_therm_init(chip_, bar0_, time_) == NvMaxwellStatus::Ok;
  if (chip_.therm == NvMaxwellTherm::Gm107) {
    nv_vbios::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = config_.pci_device;
    ids.subsystem_vendor = config_.subsystem_vendor;
    ids.subsystem_device = config_.subsystem_device;
    const Optional<uint8_t> line = vbios_.fan_tach_line(ids);
    const uint8_t value = line.has_value() ? line.value() : 0;
    // A board whose strap names no known crystal keeps its tachometer off (BadArgument): the fan is still the VBIOS's.
    (void)nvmaxwell_fan_tach_init(chip_, bar0_, bar0_.read32(kNvMaxwellStrap), line.has_value() ? &value : nullptr);
  }
}

void NvMaxwellDevice::stop() {
  if (interrupts_.has_value()) {
    interrupts_.value().hold_off();
    interrupts_.value().block(0, 0xffffffffu);
    interrupts_.value().block(1, 0xffffffffu);
    interrupts_.reset();
  }
  if (stage_ >= NvMaxwellStage::Thermal) (void)nvmaxwell_therm_shutdown(chip_, bar0_);
  ce_count_ = 0;
  ce_bits_ = 0;
  acr_stop();
  fifo_stop();
  vpr_ = NvMaxwellVprReport{};
  memory_.stop();
  therm_up_ = false;
  if (pmc_saved_ && !nvmaxwell_is_dead(bar0_.read32(reg::kPmcBoot0))) bar0_.write32(reg::kPmcEnable, pmc_before_);
  pmc_saved_ = false;
  vbios_.clear();
  if (stage_ != NvMaxwellStage::None) set_status("stopped");
  stage_ = NvMaxwellStage::None;
}

bool NvMaxwellDevice::claim_interrupt() {
  if (!interrupts_.has_value() || stage_ != NvMaxwellStage::Running) return false;
  NvMaxwellInterrupts& irq = interrupts_.value();
  const uint32_t leaf0 = bar0_.read32(reg::kPmcIntr);
  const uint32_t leaf1 = bar0_.read32(reg::kPmcIntr + 4);
  if (nvmaxwell_is_dead(leaf0) || nvmaxwell_is_dead(leaf1)) [[unlikely]] return true;   // the thread half reports the loss
  if (((leaf0 & irq.allowed(0)) | (leaf1 & irq.allowed(1))) == 0) return false;        // not ours (a shared line), or already serviced
  irq.hold_off();
  return true;
}

NvMaxwellStatus NvMaxwellDevice::service() {
  if (!interrupts_.has_value() || stage_ != NvMaxwellStage::Running) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellInterrupts& irq = interrupts_.value();
  const NvMaxwellPending pending = irq.begin_service();
  if (pending.dead) [[unlikely]] {
    set_status("device lost");
    return NvMaxwellStatus::DeviceLost;
  }
  NvMaxwellStatus result = NvMaxwellStatus::Ok;
  // Only the allowed bits are looked at: the others are masked in the tree (7.1 step 3) and nobody here owns them.
  const uint32_t leaf0 = pending.leaf[0] & irq.allowed(0);
  if (leaf0 != 0) ++counters_.services;
  const NvMaxwellUnitsPending units = nvmaxwell_decode_pending(chip_, leaf0, ArrayView<const uint8_t>());
  if (units.has(NvMaxwellUnit::Privring)) {
    ++counters_.privring_errors;
    const NvMaxwellStatus s = nvmaxwell_privring_intr(chip_, bar0_, time_, &privring_);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] result = s;
  }
  if (units.has(NvMaxwellUnit::Ltc)) {
    const NvMaxwellStatus s = nvmaxwell_ltc_intr(chip_, bar0_, ltc_, &ltc_report_);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] result = s;
    counters_.ltc_events += ltc_report_.event_count;
  }
  if (units.has(NvMaxwellUnit::Pfifo)) {
    fifo_service();
    if (fifo_report_.read != NvMaxwellStatus::Ok) [[unlikely]] result = fifo_report_.read;
  }
  if ((leaf0 & ce_bits_) != 0) {
    const NvMaxwellStatus s = ce_service(leaf0);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] result = s;
  }
  if (rtos_bit_ != 0 && (leaf0 & rtos_bit_) != 0) {
    // The RTOS falcon (8.8): messages on SWGEN0, a halt reported. A halted RTOS leaves the ACR Failed; stop() still unloads it.
    ++counters_.rtos_events;
    const NvMaxwellStatus s = acr_.service();
    if (s != NvMaxwellStatus::Ok) [[unlikely]] {
      ++counters_.rtos_errors;
      if (acr_.state() == NvMaxwellAcrState::Failed) {
        interrupts_.value().block(0, rtos_bit_);
        rtos_bit_ = 0;
      }
    }
  }
  if (units.has(NvMaxwellUnit::Therm)) {
    // 15: nothing is programmed, so an alarm is only acknowledged.
    const uint32_t status = bar0_.read32(reg::kThermIntrStatus);
    if (nvmaxwell_check_read(status) == NvMaxwellStatus::Ok) bar0_.write32(reg::kThermIntrStatus, status);
    ++counters_.therm_events;
  }
  // Section 4: the MSI re-arm only when the message is what delivers the interrupt; a polled device just re-arms the tree.
  if (msi_) irq.end_service();
  else irq.arm();
  if (result == NvMaxwellStatus::DeviceLost) [[unlikely]] set_status("device lost");
  return result;
}

int32_t NvMaxwellDevice::temperature_millicelsius() {
  if (stage_ != NvMaxwellStage::Running) return -1;
  NvMaxwellTemperature t;
  if (nvmaxwell_temperature(chip_, bar0_, &t) != NvMaxwellStatus::Ok) return -1;
  return t.millicelsius;
}

}  // namespace hardware::nv_maxwell
