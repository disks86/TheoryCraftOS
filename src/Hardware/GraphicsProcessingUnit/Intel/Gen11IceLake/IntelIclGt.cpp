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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_icl {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kRingCtl = 0x3C;           // 5.2: bit 0 ring valid
constexpr uint32_t kRingCtlValid = 1u << 0;
constexpr uint32_t kEir = 0xB0, kEsr = 0xB8;  // 5.2: error identity (write 1 to clear) and status
constexpr uint64_t kPage = 4096;
constexpr uint32_t kNoop = 0;                 // MI_NOOP
constexpr uint64_t kStopDrainPollUs = 100;

// PLANE_CTL 12:10 on display version 11 (DisplaySkylakeAndLater.md, the modifier table): linear, X, Y, Yf.
constexpr uint32_t kTilingLinear = 0, kTilingX = 1, kTilingY = 4, kTilingYf = 5;
constexpr uint32_t kPlaneRotationMask = 3u;   // PLANE_CTL 1:0; 1 and 3 are 90 and 270 degrees

// A DmaBuffer is page aligned and a whole number of pages, so the checked cast always succeeds; the view lives as long as the buffer.
ArrayView<uint32_t> dwords_of(const driver::DmaBuffer& buffer) { return buffer.view().cast<uint32_t>(); }

bool engine_present(const IclTopology& topology, uint32_t index) { return topology.has(static_cast<IclEngine>(index)); }

}  // namespace

// ---------------------------------------------------------------- the firmware framebuffer

bool firmware_plane_bytes(uint32_t plane_ctl, uint32_t plane_stride, uint32_t plane_size, uint64_t* bytes) {
  const uint32_t tiling = kPlaneTiling.take(plane_ctl);
  const uint32_t rotation = plane_ctl & kPlaneRotationMask;
  const uint64_t stride = kPlaneStrideUnits.take(plane_stride);
  const uint64_t rows = uint64_t{kPlaneHeight.take(plane_size)} + 1;
  uint64_t unit = 0, tile_rows = 1;
  bool exact = (rotation & 1u) == 0;   // 90 / 270 degrees: the stride counts tile rows
  switch (tiling) {
    case kTilingLinear: unit = 64; break;
    case kTilingX: unit = 512, tile_rows = 8; break;
    case kTilingY:
    case kTilingYf: unit = 128, tile_rows = 32; break;
    default: exact = false; break;
  }
  if (!exact) {
    // A layout the document gives no size rule for: the largest unit and tile height, which covers every layout above.
    unit = 512;
    tile_rows = 32;
  }
  const uint64_t rounded_rows = (rows + tile_rows - 1) / tile_rows * tile_rows;
  *bytes = stride * unit * rounded_rows;
  return exact;
}

MemStatus read_firmware_framebuffer(driver::IRegisterSpace& mmio, IclFirmwareFramebuffer* out) {
  IclFirmwareFramebuffer fb;
  uint64_t first = ~uint64_t{0}, end = 0;
  for (uint32_t pipe = 0; pipe < kDisplayPipes; ++pipe) {
    const uint32_t block = pipe * kPipeBlockStride;
    const uint32_t ctl = mmio.read32(kPlaneCtl + block);
    if (ctl == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if ((ctl & kPlaneEnable) == 0) continue;
    const uint32_t stride = mmio.read32(kPlaneStride + block);
    const uint32_t size = mmio.read32(kPlaneSize + block);
    const uint32_t surface = mmio.read32(kPlaneSurf + block) & kPlaneSurfaceMask;
    uint64_t bytes = 0;
    (void)firmware_plane_bytes(ctl, stride, size, &bytes);   // an inexact size is an upper bound: kept all the same
    if (bytes == 0) continue;
    const uint64_t plane_end = (uint64_t{surface} + bytes + kPage - 1) & ~(kPage - 1);
    first = surface < first ? surface : first;
    end = plane_end > end ? plane_end : end;
    ++fb.planes;
  }
  if (fb.planes != 0) {
    fb.start = first;
    fb.bytes = end - first;
  }
  *out = fb;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- parts

struct IntelIclGt::Parts {
  Parts(const IclGtResources& r, const IclTopology& topology, const IclFuses& fuses)
      : forcewake(*r.mmio, *r.time, forcewake_config(r.device, &topology)),
        uncore(*r.mmio, *r.time, forcewake, r.device.mem),
        mcr(uncore, steer_topology(topology, fuses)),
        tlb(uncore, &mcr),
        mailbox(*r.mmio, *r.time, r.device.mem),
        pcode(mailbox, *r.time),
        interrupts(uncore, topology),
        workarounds(uncore, mcr, r.device, topology),
        reset(uncore, topology),
        ppgtt(r.device, *r.allocator) {}

  intel_mem::IntelMemForcewake forcewake;
  intel_mem::IntelMemUncore uncore;
  intel_mem::IntelMemMcr mcr;
  intel_mem::IntelMemTlb tlb;
  intel_mem::IntelMemPcode mailbox;
  IntelIclPcode pcode;
  IntelIclInterrupts interrupts;
  IntelIclWorkarounds workarounds;
  IntelIclReset reset;
  IntelIclPpgtt ppgtt;
  UniquePointer<intel_mem::IntelMemGgtt> ggtt;
  UniquePointer<IntelIclPower> power;
  UniquePointer<intel_mem::IntelMemGt> gt;
  UniquePointer<IntelIclUcGgtt> uc_ggtt;
  UniquePointer<IntelIclUcForcewake> uc_forcewake;
  UniquePointer<IntelIclUc> uc;
  bool irq_enabled = false;
  bool gt_up = false;            // IntelMemGt initialised (or resumed) and not yet stopped
  bool needs_gt_reset = false;   // atomic: an engine error whose recovery failed (handled by the next wait())
  uint32_t users = 0;            // atomic: wait() / submit_kernel() calls inside
  kernel::Mutex service_mutex;   // the thread half when it is pumped by several waiters
};

const char* gt_step_name(IclGtStep step) {
  switch (step) {
    case IclGtStep::None: return "none";
    case IclGtStep::Identify: return "identify";
    case IclGtStep::Topology: return "fuses and topology";
    case IclGtStep::Clocks: return "clocks";
    case IclGtStep::Sanitize: return "sanitise (full GT reset)";
    case IclGtStep::InterruptReset: return "interrupt reset";
    case IclGtStep::Memory: return "memory probe";
    case IclGtStep::Buffers: return "kernel buffers";
    case IclGtStep::BringUp: return "GT bring-up";
    case IclGtStep::Interrupts: return "interrupts";
    case IclGtStep::Rc6: return "RC6";
    case IclGtStep::Rps: return "RPS";
    case IclGtStep::Running: return "running";
  }
  return "?";
}

IntelIclGt::IntelIclGt(const IclGtResources& resources, const IclGtOptions& options) : resources_(resources), options_(options) {}

IntelIclGt::EngineSlot* IntelIclGt::slot(IclEngine engine) {
  const uint32_t index = static_cast<uint32_t>(engine);
  if (index >= kIclEngineCount || !topology_.has(engine)) [[unlikely]] return nullptr;
  return &slots_[index];
}

IntelIclScheduler* IntelIclGt::scheduler(IclEngine engine) {
  EngineSlot* s = slot(engine);
  return s ? s->scheduler.get() : nullptr;
}
IntelIclEngine* IntelIclGt::engine(IclEngine engine) {
  EngineSlot* s = slot(engine);
  return s ? s->engine.get() : nullptr;
}
IntelIclContext* IntelIclGt::kernel_context(IclEngine engine) {
  EngineSlot* s = slot(engine);
  return s ? s->context.get() : nullptr;
}
ConstByteView IntelIclGt::default_image(IclEngine engine) const {
  const uint32_t index = static_cast<uint32_t>(engine);
  if (index >= kIclEngineCount || !slots_[index].golden) return ConstByteView();
  return slots_[index].golden->bytes();
}
IntelIclPower* IntelIclGt::power() { return parts_ ? parts_->power.get() : nullptr; }
intel_mem::IntelMemGgtt* IntelIclGt::ggtt() { return parts_ ? parts_->ggtt.get() : nullptr; }
intel_mem::IntelMemUncore* IntelIclGt::uncore() { return parts_ ? &parts_->uncore : nullptr; }
IntelIclPpgtt* IntelIclGt::ppgtt() { return parts_ ? &parts_->ppgtt : nullptr; }
IntelIclUc* IntelIclGt::uc() { return parts_ ? parts_->uc.get() : nullptr; }

int32_t IntelIclGt::huc_status() {
  if (parts_) {
    kernel::ScopedMutex lock(parts_->service_mutex);
    if (parts_->uc) return parts_->uc->huc_user_status();
  }
  if (options_.uc.load && uc_state() == IclUcState::Failed) [[unlikely]] return -intel_mem::err::kNoMem;
  return -intel_mem::err::kOpNotSupp;
}

MemStatus IntelIclGt::fail(IclGtStep step, MemStatus status) {
  failed_step_ = step;
  failed_status_ = status;
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  if (parts_)
    while (__atomic_load_n(&parts_->users, __ATOMIC_ACQUIRE) != 0) resources_.time->delay_us(kStopDrainPollUs);
  work_.stop();
  stop_uc();
  power_down();
  abandon_all();
  if (parts_ && parts_->gt_up) {
    (void)parts_->gt->stop();   // the engines stopped (hook), forcewake released
    parts_->gt_up = false;
  }
  release();
  return status;
}

// ---------------------------------------------------------------- start

MemStatus IntelIclGt::build_parts() {
  parts_ = UniquePointer<Parts>::make(*resources_.allocator, resources_, topology_, fuses_);
  if (!parts_) [[unlikely]] return MemStatus::OutOfMemory;
  parts_->ggtt = UniquePointer<intel_mem::IntelMemGgtt>::make(*resources_.allocator, *resources_.gtt, parts_->uncore, parts_->tlb,
                                                              *resources_.allocator);
  if (!parts_->ggtt) [[unlikely]] return MemStatus::OutOfMemory;
  intel_mem::IntelMemGtParts gt_parts;
  gt_parts.uncore = &parts_->uncore;
  gt_parts.ggtt = parts_->ggtt.get();
  gt_parts.mcr = &parts_->mcr;
  // The sanitising reset (5), the interrupt tree (6, 13) and RC6 / RPS (13) are the unit's: their Gen11 order and values differ from
  // intel_mem's defaults (status file, readings of passes 2 and 3).
  parts_->gt = UniquePointer<intel_mem::IntelMemGt>::make(*resources_.allocator, resources_.device.mem, gt_parts,
                                                         static_cast<intel_mem::IIntelMemGtHooks&>(*this));
  if (!parts_->gt) [[unlikely]] return MemStatus::OutOfMemory;
  return MemStatus::Ok;
}

// 7.1 step 5: an engine whose ring is valid was left running by the firmware.
MemStatus IntelIclGt::sanitize() {
  sanitized_ = false;
  bool running = false;
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    if (!engine_present(topology_, i)) continue;
    uint32_t value = 0;
    if (!parts_->uncore.read32(engine_info(static_cast<IclEngine>(i)).base + kRingCtl, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
    running |= (value & kRingCtlValid) != 0;
  }
  if (!running) return MemStatus::Ok;
  const MemStatus st = parts_->reset.reset_full();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  sanitized_ = true;
  return MemStatus::Ok;
}

MemStatus IntelIclGt::allocate_buffers() {
  allocators::IAllocator& allocator = *resources_.allocator;
  if (!scratch_.allocate(allocator, kPage) || !dma_range_ok(scratch_.bus(), scratch_.size())) [[unlikely]] return MemStatus::OutOfMemory;
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    if (!engine_present(topology_, i)) continue;
    EngineSlot& s = slots_[i];
    const IclEngine e = static_cast<IclEngine>(i);
    if (!s.status_page.allocate(allocator, kPage) || !s.image.allocate(allocator, IntelIclContext::image_bytes(e)) ||
        !s.ring.allocate(allocator, options_.ring_bytes)) [[unlikely]] {
      return MemStatus::OutOfMemory;
    }
    // 4: every address handed to the GPU lies below 2^39.
    if (!dma_range_ok(s.status_page.bus(), s.status_page.size()) || !dma_range_ok(s.image.bus(), s.image.size()) ||
        !dma_range_ok(s.ring.bus(), s.ring.size())) [[unlikely]] {
      return MemStatus::OutOfMemory;
    }
    s.golden = UniquePointer<intel_mem::IntelMemGoldenContext>::make(allocator, allocator);
    if (!s.golden) [[unlikely]] return MemStatus::OutOfMemory;
  }
  return parts_->ppgtt.initialize();
}

MemStatus IntelIclGt::start(bool interrupts_delivered) {
  kernel::ScopedMutex lock(mutex_);
  if (!resources_.mmio || !resources_.gtt || !resources_.time || !resources_.allocator || !resources_.bus.config ||
      !resources_.device.valid()) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (running() || suspended_ || parts_) [[unlikely]] return MemStatus::Busy;
  const uint32_t size = options_.ring_bytes;
  if (size < 4096 || size > (2u << 20) || (size & (size - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  failed_step_ = IclGtStep::None;
  failed_status_ = MemStatus::Ok;
  bring_up_step_ = intel_mem::GtStep::None;
  wa_report_ = WaReport{};
  delivered_ = interrupts_delivered;

  // 2.
  if (!revision_supported(resources_.device.platform(), resources_.device.revision)) [[unlikely]] {
    return fail(IclGtStep::Identify, MemStatus::Unsupported);
  }
  // 3, 4.
  MemStatus st = boot_topology(*resources_.mmio, *resources_.time, resources_.device, &fuses_, &topology_);
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Topology, st);
  st = build_parts();
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Buffers, st);
  {
    // 6.1: the GT's own object starts from a reset of the wells it knows.
    const intel_mem::ForcewakeStatus reset = parts_->forcewake.reset();
    if (reset != intel_mem::ForcewakeStatus::Ok) [[unlikely]] {
      return fail(IclGtStep::Topology, reset == intel_mem::ForcewakeStatus::Dead ? MemStatus::Dead : MemStatus::NoWake);
    }
    if (!parts_->uncore.start()) [[unlikely]] return fail(IclGtStep::Topology, MemStatus::Dead);
  }
  st = measure_clocks(parts_->uncore, &clocks_);
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Clocks, st);
  parts_->power = UniquePointer<IntelIclPower>::make(*resources_.allocator, parts_->uncore, &parts_->mailbox, &parts_->interrupts.gt(),
                                                     topology_, clocks_);
  if (!parts_->power) [[unlikely]] return fail(IclGtStep::Buffers, MemStatus::OutOfMemory);
  // 5.
  st = sanitize();
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Sanitize, st);
  // 6.
  st = parts_->interrupts.reset();
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::InterruptReset, st);
  // 7.
  st = probe_memory(resources_.device, parts_->uncore, resources_.bus, &layout_);
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Memory, st);
  st = read_firmware_framebuffer(*resources_.mmio, &framebuffer_);
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Memory, st);
  if (framebuffer_.bytes != 0 && (framebuffer_.start >= layout_.stolen.ggtt_bytes || framebuffer_.bytes > layout_.stolen.ggtt_bytes ||
                                  framebuffer_.start > layout_.stolen.ggtt_bytes - framebuffer_.bytes)) [[unlikely]] {
    return fail(IclGtStep::Memory, MemStatus::Invalid);   // a plane scanning past the GGTT: the firmware's state makes no sense
  }
  st = allocate_buffers();
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Buffers, st);
  // 7 to 12 (and 13's forcewake release).
  intel_mem::IntelMemGtConfig config;
  config.stolen.device = resources_.bus.config;
  config.ggtt = ggtt_config(layout_, scratch_.bus(), framebuffer_.start, framebuffer_.bytes, options_.uc.load);
  // 8: with the GuC, its objects lie above the GuCHuC unit's floor (at least the 2 MiB WOPCM; more where the WOPCM may be found locked).
  if (options_.uc.load) config.ggtt.wopcm_bytes = icl_guc_ggtt_floor(resources_.device);
  config.engines = engine_set(topology_);
  config.uses_2m_pages = true;   // GTT_CACHE_EN = 0 (16.1, status file reading 2 of pass 2)
  resuming_ = false;
  st = parts_->gt->initialize(config);
  if (st != MemStatus::Ok) [[unlikely]] {
    bring_up_step_ = parts_->gt->failed_step();
    return fail(IclGtStep::BringUp, st);
  }
  parts_->gt_up = true;
  // 13.
  st = power_up();
  if (st != MemStatus::Ok) [[unlikely]] return st;   // power_up() has failed the start
  if (delivered_) (void)work_.start("intel-icl irq", &IntelIclGt::work_routine, this);   // (false: pumped from poll())
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  failed_step_ = IclGtStep::None;
  start_uc();
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- GuC and HuC (8)

void IntelIclGt::start_uc() {
  __atomic_store_n(&uc_state_, static_cast<uint8_t>(IclUcState::Off), __ATOMIC_RELEASE);
  if (!options_.uc.load || !parts_) return;
  allocators::IAllocator& allocator = *resources_.allocator;
  parts_->uc_ggtt = UniquePointer<IntelIclUcGgtt>::make(allocator, *parts_->ggtt, allocator);
  parts_->uc_forcewake = UniquePointer<IntelIclUcForcewake>::make(allocator, parts_->forcewake);
  if (!parts_->uc_ggtt || !parts_->uc_forcewake) [[unlikely]] {
    __atomic_store_n(&uc_state_, static_cast<uint8_t>(IclUcState::Failed), __ATOMIC_RELEASE);
    return;
  }
  IclUcState state = IclUcState::Failed;
  {
    IclUcResources r;
    r.mmio = resources_.mmio;
    r.time = resources_.time;
    r.allocator = &allocator;
    r.ggtt = parts_->uc_ggtt.get();
    r.forcewake = parts_->uc_forcewake.get();
    r.firmware = resources_.firmware;
    // Built and started before the thread half may see it: interrupts for the GuC are only enabled by its own load.
    UniquePointer<IntelIclUc> uc =
        UniquePointer<IntelIclUc>::make(allocator, r, static_cast<IIclUcHost&>(*this), resources_.device, topology_, options_.uc);
    if (uc) {
      state = uc->start();
      kernel::ScopedMutex lock(parts_->service_mutex);   // the thread half reads parts_->uc under this lock
      parts_->uc = static_cast<UniquePointer<IntelIclUc>&&>(uc);
    }
  }
  __atomic_store_n(&uc_state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE);
}

// The GuC unloaded and its memory given back while the GT can still answer. The thread half is stopped (or holds no reference).
void IntelIclGt::stop_uc() {
  if (!parts_ || !parts_->uc) return;
  UniquePointer<IntelIclUc> uc;
  {
    kernel::ScopedMutex lock(parts_->service_mutex);
    uc = static_cast<UniquePointer<IntelIclUc>&&>(parts_->uc);
  }
  uc->stop();
  uc = UniquePointer<IntelIclUc>();
  parts_->uc_forcewake = UniquePointer<IntelIclUcForcewake>();
  parts_->uc_ggtt = UniquePointer<IntelIclUcGgtt>();
  __atomic_store_n(&uc_state_, static_cast<uint8_t>(IclUcState::Off), __ATOMIC_RELEASE);
}

// CT receive path (in the thread half) or a load: the full reset runs in the next wait(), which reloads the GuC after it.
void IntelIclGt::uc_reset_wanted() {
  if (parts_) __atomic_store_n(&parts_->needs_gt_reset, true, __ATOMIC_RELEASE);
}

// 7.1 step 13 (and after resume or a full reset): interrupts, RC6, RPS.
MemStatus IntelIclGt::power_up() {
  intel_mem::IntelMemWellHold hold(parts_->forcewake);
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Interrupts, st);
  MemStatus st = parts_->interrupts.enable(options_.opregion);
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::Interrupts, st);
  __atomic_store_n(&parts_->irq_enabled, true, __ATOMIC_RELEASE);
  // RC6 and RPS that the part cannot do (a reading of the GT the document gives no meaning, Unsupported) are left off and reported
  // (rc6_on() / rps_on()): 18 "minimal path" runs without them. A GT that stops answering fails the start.
  st = parts_->power->enable_rc6();
  if (st == MemStatus::Dead || st == MemStatus::NoWake) [[unlikely]] return fail(IclGtStep::Rc6, st);
  if (st != MemStatus::Ok) (void)parts_->power->disable_rc6();
  st = parts_->power->enable_rps();
  if (st == MemStatus::Dead || st == MemStatus::NoWake) [[unlikely]] return fail(IclGtStep::Rps, st);
  if (st != MemStatus::Ok) (void)parts_->power->disable_rps();
  return MemStatus::Ok;
}

void IntelIclGt::power_down() {
  if (!parts_) return;
  __atomic_store_n(&parts_->irq_enabled, false, __ATOMIC_RELEASE);
  if (parts_->power) {
    if (parts_->power->rps_on()) (void)parts_->power->disable_rps();   // best effort: the device may be why we are here
    if (parts_->power->rc6_on()) (void)parts_->power->disable_rc6();
  }
  (void)parts_->interrupts.reset();
}

void IntelIclGt::abandon_all() {
  for (EngineSlot& s : slots_)
    if (s.scheduler) s.scheduler->abandon_all();
}

void IntelIclGt::release() {
  for (EngineSlot& s : slots_) {
    s.scheduler = UniquePointer<IntelIclScheduler>();
    s.context = UniquePointer<IntelIclContext>();
    s.engine = UniquePointer<IntelIclEngine>();
    s.golden = UniquePointer<intel_mem::IntelMemGoldenContext>();
    if (parts_ && parts_->ggtt && parts_->ggtt->ready()) {
      // The entries go back to the scratch page before the memory is freed.
      const uint64_t addresses[] = {s.status_ggtt, s.image_ggtt, s.ring_ggtt};
      for (uint64_t address : addresses)
        if (address != 0) (void)parts_->ggtt->release(address);
    }
    s.status_ggtt = s.image_ggtt = s.ring_ggtt = 0;
    s.status_page.release();
    s.image.release();
    s.ring.release();
    s.next_sequence = 1;
  }
  parts_ = UniquePointer<Parts>();
  scratch_.release();
  suspended_ = false;
}

// ---------------------------------------------------------------- hooks (7.1 steps 9 to 12)

MemStatus IntelIclGt::load_firmware(bool) {
  // 8: the GuC and HuC are not loaded here: when they are wanted (IclGtOptions::uc) start_uc() loads them after step 13, once the
  // default images exist for the GuC's golden contexts. The unit submits through execlists either way.
  return MemStatus::Ok;
}

void IntelIclGt::unload_firmware() {}

MemStatus IntelIclGt::bind_buffers() {
  intel_mem::IntelMemGgtt& ggtt = *parts_->ggtt;
  const intel_mem::GgttPlacement placement;
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    if (!engine_present(topology_, i)) continue;
    EngineSlot& s = slots_[i];
    struct Bind {
      driver::DmaBuffer* buffer;
      uint64_t* address;
    } const binds[] = {{&s.status_page, &s.status_ggtt}, {&s.image, &s.image_ggtt}, {&s.ring, &s.ring_ggtt}};
    for (const Bind& b : binds) {
      uint64_t address = 0;
      MemStatus st = ggtt.allocate(b.buffer->size(), placement, &address);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      *b.address = address;
      st = ggtt.bind_contiguous(address, b.buffer->bus(), b.buffer->size(), intel_mem::CacheLevel::Cached);
      if (st != MemStatus::Ok) [[unlikely]] return st;
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelIclGt::build_engines() {
  allocators::IAllocator& allocator = *resources_.allocator;
  IclSchedulerConfig sc;
  sc.request_timeout_us = options_.request_timeout_us;
  sc.poll_interval_us = options_.poll_interval_us;
  sc.interrupts = delivered_;
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    if (!engine_present(topology_, i)) continue;
    EngineSlot& s = slots_[i];
    IclEngineConfig ec;
    ec.engine = static_cast<IclEngine>(i);
    ec.status_page = dwords_of(s.status_page);
    ec.status_page_ggtt = s.status_ggtt;
    s.engine = UniquePointer<IntelIclEngine>::make(allocator, parts_->uncore, parts_->workarounds, resources_.device, topology_, ec);
    if (!s.engine) [[unlikely]] return MemStatus::OutOfMemory;
    s.scheduler = UniquePointer<IntelIclScheduler>::make(allocator, *s.engine, parts_->reset, parts_->uncore, sc);
    if (!s.scheduler) [[unlikely]] return MemStatus::OutOfMemory;
    s.context = UniquePointer<IntelIclContext>::make(allocator, resources_.device);
    if (!s.context) [[unlikely]] return MemStatus::OutOfMemory;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclGt::start_engines(bool resume) {
  MemStatus st = MemStatus::Ok;
  if (!resume) {
    st = bind_buffers();
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = build_engines();
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  // 8: the GT workarounds (the GTT ones were written with the PAT).
  st = parts_->workarounds.apply_gt();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 10: each engine's MOCS table, execlists, its workarounds and whitelist (7.4).
  for (EngineSlot& s : slots_) {
    if (!s.engine) continue;
    uint32_t esr = 0;
    st = s.engine->start(false, &esr);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

void IntelIclGt::stop_engines() {
  for (EngineSlot& s : slots_)
    if (s.engine) (void)s.engine->stop();   // a Timeout leaves it stopped all the same; nothing is submitted any more
}

MemStatus IntelIclGt::apply_workarounds(bool) {
  // 11: the L3 MOCS table.
  MemStatus st = parts_->workarounds.program_l3cc();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 18 item 16 / 16: what was written is read back. A register that does not hold its value is reported (workaround_report()).
  wa_report_ = WaReport{};
  auto checked = [](MemStatus s) { return s == MemStatus::Ok || s == MemStatus::Invalid; };
  st = parts_->workarounds.verify_gt(&wa_report_);
  if (!checked(st)) [[unlikely]] return st;
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    if (!engine_present(topology_, i)) continue;
    st = parts_->workarounds.verify_engine(static_cast<IclEngine>(i), &wa_report_);
    if (!checked(st)) [[unlikely]] return st;
  }
  st = parts_->workarounds.verify_l3cc(&wa_report_);
  if (!checked(st)) [[unlikely]] return st;
  return MemStatus::Ok;
}

MemStatus IntelIclGt::create_golden_contexts() {
  // 7.3 / 10.2: the render image must hold what the hardware saves.
  uint32_t lines = 0;
  MemStatus st = render_context_fits(parts_->uncore, &lines);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    if (!engine_present(topology_, i)) continue;
    EngineSlot& s = slots_[i];
    uint32_t id = 0;
    if (!s.engine->ids().allocate(&id)) [[unlikely]] return MemStatus::NoSpace;
    IclContextSetup setup;
    setup.engine = static_cast<IclEngine>(i);
    setup.image = dwords_of(s.image);
    setup.image_ggtt = s.image_ggtt;
    setup.ring_ggtt = s.ring_ggtt;
    setup.ring_size = options_.ring_bytes;
    setup.pml4 = parts_->ppgtt.pml4();
    setup.power_clock_state = 0;   // 15.4: no request, everything on
    setup.software_id = id;
    st = s.context->create(setup);   // restore inhibited: the first run starts from the hardware's defaults
    if (st != MemStatus::Ok) [[unlikely]] return st;
    s.next_sequence = 1;
    st = run_first_request(setup.engine);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = s.golden->capture(s.context->logical());
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

// 10.2 / 16.3: the engine's first request (the context workarounds on the render engine), run to completion before the image is saved.
MemStatus IntelIclGt::run_first_request(IclEngine e) {
  IclRequest request;
  request.has_batch = false;
  request.invalidate = false;
  request.flush = false;
  uint64_t fence = 0;
  MemStatus st = submit_locked(e, request, &fence);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  EngineSlot& s = *slot(e);
  driver::ITimeSource& time = *resources_.time;
  const uint64_t begin = time.now_us();
  for (;;) {
    IclHangResult result = IclHangResult::None;
    st = s.scheduler->check_hang(ConstByteView(), &result);   // (services the CSB first)
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (s.context->timeline().finished(fence)) break;
    if (result == IclHangResult::Recovered || result == IclHangResult::NeedsGtReset) [[unlikely]] return MemStatus::Timeout;
    if (time.now_us() - begin >= options_.first_request_timeout_us) [[unlikely]] return MemStatus::Timeout;
    time.delay_us(options_.poll_interval_us);
  }
  return s.context->timeline().wait(fence, 0) == driver::FenceStatus::Done ? MemStatus::Ok : MemStatus::Timeout;
}

// ---------------------------------------------------------------- kernel requests

MemStatus IntelIclGt::submit_locked(IclEngine e, const IclRequest& in, uint64_t* fence) {
  EngineSlot* s = slot(e);
  if (!s || !s->context || !s->context->created()) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(submit_mutex_);
  IntelIclContext& c = *s->context;
  IclRequest r = in;
  r.engine = e;
  r.sequence = c.last_sequence() + 1;
  r.sequence_ggtt = c.sequence_ggtt();
  r.preempt_ggtt = s->engine->preempt_ggtt();
  r.context_workarounds = e == IclEngine::Rcs0 && c.first_request();
  const uint32_t bytes = request_dwords(resources_.device, r) * 4;
  const uint32_t size = c.ring_size();
  const uint32_t start = c.ring_end();
  // A request does not wrap: the rest of the ring is filled with MI_NOOP and the request starts at 0.
  const uint32_t pad = bytes > size - start ? size - start : 0;
  if (bytes >= size || uint64_t{pad} + bytes > s->scheduler->ring_free(c)) return MemStatus::NoSpace;
  const ArrayView<uint32_t> ring = dwords_of(s->ring);
  if (pad != 0) ring.subview(start / 4, pad / 4).fill(kNoop);
  const uint32_t at = pad != 0 ? 0 : start;
  intel_mem::IntelMemCommandWriter writer(ring.subview(at / 4, bytes / 4));
  MemStatus st = emit_request(resources_.device, &parts_->workarounds, r, writer);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (writer.count() * 4 != bytes) [[unlikely]] return MemStatus::Invalid;
  driver::dma_clean(s->ring.view());
  const uint32_t tail = (at + bytes) & (size - 1);
  st = s->scheduler->queue(c, tail, r.sequence, fence);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (c.first_request()) c.first_request_emitted();   // (the render engine's carried the context workarounds)
  return MemStatus::Ok;
}

MemStatus IntelIclGt::submit_kernel(IclEngine e, const IclRequest& request, uint64_t* fence) {
  if (!parts_) [[unlikely]] return MemStatus::NotReady;
  __atomic_add_fetch(&parts_->users, 1u, __ATOMIC_ACQ_REL);
  MemStatus st = MemStatus::NotReady;
  if (running()) st = submit_locked(e, request, fence);
  __atomic_sub_fetch(&parts_->users, 1u, __ATOMIC_ACQ_REL);
  return st;
}

driver::FenceStatus IntelIclGt::wait(IclEngine e, uint64_t fence, uint64_t timeout_us) {
  if (!parts_) [[unlikely]] return driver::FenceStatus::Failed;
  __atomic_add_fetch(&parts_->users, 1u, __ATOMIC_ACQ_REL);
  driver::FenceStatus result = driver::FenceStatus::Failed;
  driver::ITimeSource& time = *resources_.time;
  const uint64_t begin = time.now_us();
  for (;;) {
    IntelIclScheduler* scheduler = running() ? this->scheduler(e) : nullptr;
    IntelIclContext* context = scheduler ? kernel_context(e) : nullptr;
    if (!scheduler || !context) [[unlikely]] break;
    driver::FenceTimeline& timeline = context->timeline();
    if (timeline.finished(fence)) {
      result = timeline.wait(fence, 0);
      break;
    }
    poll();
    IclHangResult hang = IclHangResult::None;
    (void)scheduler->check_hang(default_image(e), &hang);
    if (timeline.finished(fence)) {
      result = timeline.wait(fence, 0);
      break;
    }
    if (hang == IclHangResult::NeedsGtReset || __atomic_exchange_n(&parts_->needs_gt_reset, false, __ATOMIC_ACQ_REL)) [[unlikely]] {
      // The engine could not be reset alone: the whole GT (15.5); every outstanding request fails, this one included.
      __atomic_sub_fetch(&parts_->users, 1u, __ATOMIC_ACQ_REL);
      (void)reset_and_reinitialize();
      return driver::FenceStatus::Failed;
    }
    if (time.now_us() - begin >= timeout_us) {
      result = driver::FenceStatus::TimedOut;
      break;
    }
    time.delay_us(options_.poll_interval_us);
  }
  __atomic_sub_fetch(&parts_->users, 1u, __ATOMIC_ACQ_REL);
  return result;
}

// ---------------------------------------------------------------- interrupts

bool IntelIclGt::on_interrupt() {
  Parts* parts = parts_.get();
  if (!parts || !running() || !__atomic_load_n(&parts->irq_enabled, __ATOMIC_ACQUIRE)) return false;
  if (!parts->interrupts.on_interrupt()) return false;
  work_.signal();
  return true;
}

void IntelIclGt::poll() {
  Parts* parts = parts_.get();
  if (!parts || !__atomic_load_n(&parts->irq_enabled, __ATOMIC_ACQUIRE)) return;
  if (!delivered_ && parts->interrupts.on_interrupt()) work_.signal();
  if (!work_.threaded()) {
    if (!delivered_) {
      // No thread: the thread half runs here (DeferredWork has no routine without start()).
      service();
    } else {
      (void)work_.pump();
    }
  }
}

void IntelIclGt::service() {
  Parts* parts = parts_.get();
  if (!parts || !running()) return;
  kernel::ScopedMutex lock(parts->service_mutex);
  IclInterruptEvents events;
  const MemStatus st = parts->interrupts.service(&events);
  if (st != MemStatus::Ok) [[unlikely]] return;   // the device stopped answering: the master stays off
  __atomic_add_fetch(&serviced_, 1u, __ATOMIC_RELAXED);
  dispatch(events);
  if (parts->uc) parts->uc->service();   // the GuC log, outside the CT receive path
  // 12.8 / 14.3 step 5: the display's routine runs before the master is enabled again (it enables it itself at its end), then its thread
  // half. GT bits it finds come back through defer_interrupts() and are serviced next time.
  IIclDisplayLink* link = __atomic_load_n(&display_, __ATOMIC_ACQUIRE);
  const bool requested = __atomic_exchange_n(&display_requested_, false, __ATOMIC_ACQ_REL);
  if (link != nullptr && (events.display || requested)) {
    if (events.display) link->display_interrupt();
    link->display_service();
    __atomic_add_fetch(&display_services_, 1u, __ATOMIC_RELAXED);
  }
  parts->interrupts.finish();
}

MemStatus IntelIclGt::set_display(IIclDisplayLink* link) {
  Parts* parts = parts_.get();
  if (link != nullptr && (!parts || !running())) [[unlikely]] return MemStatus::NotReady;
  if (!parts) {
    __atomic_store_n(&display_, static_cast<IIclDisplayLink*>(nullptr), __ATOMIC_RELEASE);
    return MemStatus::Ok;
  }
  kernel::ScopedMutex lock(parts->service_mutex);   // no thread half is using the old link after this
  parts->interrupts.set_display_owned(link != nullptr);
  __atomic_store_n(&display_, link, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

void IntelIclGt::defer_interrupts(uint32_t master) {
  Parts* parts = parts_.get();
  if (!parts) [[unlikely]] return;
  parts->interrupts.defer(master);
  work_.signal();
}

void IntelIclGt::request_display_service() {
  __atomic_store_n(&display_requested_, true, __ATOMIC_RELEASE);
  work_.signal();
}

// 14.3 step 6.
void IntelIclGt::dispatch(const IclInterruptEvents& events) {
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    const uint16_t bits = events.engine[i];
    EngineSlot& s = slots_[i];
    if (bits == 0 || !s.scheduler) continue;
    if (bits & intel_mem::kEventError) [[unlikely]] {
      // The engine's EIR and ESR are read, EIR cleared, the hang reported and the engine reset.
      const uint32_t base = engine_info(static_cast<IclEngine>(i)).base;
      uint32_t eir = 0, esr = 0;
      if (parts_->uncore.read32(base + kEir, &eir) && parts_->uncore.read32(base + kEsr, &esr) && eir != 0 && eir != kAllOnes) {
        (void)parts_->uncore.write32(base + kEir, eir);
      }
      IclHangResult result = IclHangResult::None;
      (void)s.scheduler->recover(ConstByteView(s.golden ? s.golden->bytes() : ConstByteView()), &result);
      if (result == IclHangResult::NeedsGtReset) [[unlikely]] __atomic_store_n(&parts_->needs_gt_reset, true, __ATOMIC_RELEASE);
      continue;
    }
    if (bits & (intel_mem::kEventUser | intel_mem::kEventContextSwitch)) (void)s.scheduler->service();
  }
  if (events.pm != 0 && parts_->power && parts_->power->rps_on()) (void)parts_->power->on_pm_events(events.pm);
  if (events.guc != 0 && parts_->uc) parts_->uc->interrupt(events.guc);   // class 4 instance 0 (8, 14.3 step 6)
  if (events.display) __atomic_add_fetch(&display_events_, 1u, __ATOMIC_RELAXED);   // the display unit's (checklist M7)
}

// ---------------------------------------------------------------- life cycle

void IntelIclGt::stop() {
  kernel::ScopedMutex lock(mutex_);
  if (!parts_) return;
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  while (__atomic_load_n(&parts_->users, __ATOMIC_ACQUIRE) != 0) resources_.time->delay_us(kStopDrainPollUs);
  work_.stop();
  stop_uc();
  if (parts_->gt_up) power_down();
  abandon_all();
  if (parts_->gt_up) {
    (void)parts_->gt->stop();
    parts_->gt_up = false;
  }
  release();
}

MemStatus IntelIclGt::suspend(uint64_t drain_us) {
  kernel::ScopedMutex lock(mutex_);
  if (!running() || !parts_) [[unlikely]] return MemStatus::NotReady;
  // Outstanding work gets its time to finish.
  driver::ITimeSource& time = *resources_.time;
  const uint64_t begin = time.now_us();
  for (;;) {
    uint32_t outstanding = 0;
    for (EngineSlot& s : slots_) {
      if (!s.scheduler) continue;
      (void)s.scheduler->service();
      outstanding += s.scheduler->outstanding();
    }
    if (outstanding == 0 || time.now_us() - begin >= drain_us) break;
    poll();
    time.delay_us(options_.poll_interval_us);
  }
  // GuCHuC.md 15.3 "Suspend": the GuC soft-reset while the GT still answers; resume() reloads it.
  if (parts_->uc) parts_->uc->suspend();
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  while (__atomic_load_n(&parts_->users, __ATOMIC_ACQUIRE) != 0) time.delay_us(kStopDrainPollUs);
  work_.stop();
  power_down();
  abandon_all();
  const MemStatus st = parts_->gt->suspend();
  parts_->gt_up = false;
  suspended_ = true;
  return st;
}

MemStatus IntelIclGt::resume() {
  kernel::ScopedMutex lock(mutex_);
  if (!suspended_ || !parts_) [[unlikely]] return MemStatus::NotReady;
  failed_step_ = IclGtStep::None;
  MemStatus st = parts_->gt->resume();
  if (st != MemStatus::Ok) [[unlikely]] {
    bring_up_step_ = parts_->gt->failed_step();
    suspended_ = false;
    return fail(IclGtStep::BringUp, st);   // IntelMemGt left the GT stopped
  }
  parts_->gt_up = true;
  suspended_ = false;
  // The hardware lost every context's state: each kernel context reloads its image on its next submission.
  for (EngineSlot& s : slots_) {
    if (!s.context || !s.context->created()) continue;
    st = s.context->repair(s.context->ring_end(), ConstByteView());
    if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::BringUp, st);
  }
  {
    intel_mem::IntelMemWellHold hold(parts_->forcewake);
    if (MemStatus h = hold.status(); h != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::InterruptReset, h);
    st = parts_->interrupts.reset();
    if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::InterruptReset, st);
  }
  st = power_up();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (delivered_) (void)work_.start("intel-icl irq", &IntelIclGt::work_routine, this);
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  if (parts_->uc) __atomic_store_n(&uc_state_, static_cast<uint8_t>(parts_->uc->resume()), __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

// 15.5 "Full GT reset" and its re-initialisation (checklist J2).
MemStatus IntelIclGt::reinitialize_locked() {
  intel_mem::IntelMemUncore& uncore = parts_->uncore;
  intel_mem::IntelMemWellHold hold(parts_->forcewake);
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return st;
  // "redo the GT workarounds, MOCS, PAT and every engine's initialisation"
  MemStatus st = intel_mem::IntelMemPat::program(uncore, &parts_->mcr);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = apply_gtt_workarounds(uncore);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = parts_->workarounds.apply_gt();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  for (EngineSlot& s : slots_) {
    if (!s.engine) continue;
    st = s.engine->start(false);   // MOCS (lost with the GT) first, then 7.4 steps 2 to 8
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  st = parts_->workarounds.program_l3cc();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The interrupt enables, RC6 and RPS are written again too (the document does not say whether the GT reset keeps them; writing
  // them again is harmless when it does).
  st = parts_->interrupts.enable(options_.opregion);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (parts_->power->rc6_on()) {
    st = parts_->power->enable_rc6();
    if (st == MemStatus::Dead || st == MemStatus::NoWake) [[unlikely]] return st;
  }
  if (parts_->power->rps_on()) {
    st = parts_->power->enable_rps();
    if (st == MemStatus::Dead || st == MemStatus::NoWake) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclGt::reset_and_reinitialize() {
  kernel::ScopedMutex lock(mutex_);
  if (!running() || !parts_) [[unlikely]] return MemStatus::NotReady;
  __atomic_add_fetch(&full_resets_, 1u, __ATOMIC_RELAXED);
  MemStatus st = MemStatus::Ok;
  {
    // The thread half waits meanwhile (it is never called with the GT half reset). Released before fail(), which joins its thread.
    kernel::ScopedMutex service_lock(parts_->service_mutex);
    // Every engine stopped (15.5 steps 1 and 2 for each) and the GT reset.
    st = parts_->reset.reset_full();
    if (st == MemStatus::Ok) {
      // Everything that was outstanding is lost: its fences fail, and each kernel context restarts at the end of its ring.
      abandon_all();
      for (EngineSlot& s : slots_) {
        if (st != MemStatus::Ok || !s.context || !s.context->created()) continue;
        st = s.context->repair(s.context->ring_end(), default_image(s.context->engine()));
      }
    }
    if (st == MemStatus::Ok) st = reinitialize_locked();
  }
  if (st != MemStatus::Ok) [[unlikely]] return fail(IclGtStep::BringUp, st);
  // 15.5: "if the GuC firmware was loaded it is lost": loaded again on the re-initialised GT.
  if (parts_->uc) __atomic_store_n(&uc_state_, static_cast<uint8_t>(parts_->uc->after_gt_reset()), __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_icl
