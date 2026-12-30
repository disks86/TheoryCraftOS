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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiReset.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;

constexpr uint64_t kWaitStepUs = 100;                       // a polled wait looks at the IH this often
constexpr uint32_t kPciCommandMemory = 1u << 1;
constexpr ComputeQueueId kComputeIds[kComputeQueues] = {{1, 0, 0}, {1, 0, 1}};
constexpr FenceRing kCpFenceRings[3] = {FenceRing::Cp0, FenceRing::Cp1, FenceRing::Cp2};
constexpr FenceRing kDmaFenceRings[kDmaEngineCount] = {FenceRing::Dma0, FenceRing::Dma1};

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

bool ring_size_ok(uint32_t bytes, uint32_t min, uint32_t max) { return power_of_two(bytes) && bytes >= min && bytes <= max; }

}  // namespace

const char* engine_status_name(EngineStatus status) {
  static constexpr const char* kNames[] = {
      "running",
      "not started",
      "bad engine options",
      "no video memory",
      "no display stop (DisplayCore)",
      "display could not be stopped",
      "memory controller busy",
      "memory controller not answering",
      "out of memory",
      "no room for the GART",
      "VM set-up refused",
      "RLC start failed",
      "interrupt ring failed",
      "CP microcode missing",
      "CP ring test failed",
      "compute queue test failed",
      "DMA ring test failed",
      "CP IB test failed",
      "DMA IB test failed",
  };
  const uint32_t index = static_cast<uint32_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

// 7.7 step 3 for the bring-up: the RLC buffers of 15.3 programmed between the RLC reset and its registers, with the GFX7 gating set-up,
// then power gating and clock gating (15.2, 15.1) in the drivers' order.
class AmdSiEngines::RlcSetup final : public IAmdSiRlcGating {
 public:
  RlcSetup(AmdSiRegisterAccess& access, const ChipInfo& info, const AmdSiRlcBuffers& buffers, const GfxConfig& config, AmdSiGating& gating)
      : access_(access), info_(info), buffers_(buffers), config_(config), gating_(gating) {}
  void init_gating() override {
    buffers_.program(access_);
    AmdSiRlcBuffers::program_gating_setup(access_, info_, config_);
    gating_.init_power_gating(config_, buffers_.save_restore_gpu(), buffers_.clear_state_gpu());
    gating_.init_clock_gating();
    ran = true;
  }
  bool ran = false;

 private:
  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
  const AmdSiRlcBuffers& buffers_;
  const GfxConfig& config_;
  AmdSiGating& gating_;
};

AmdSiEngines::AmdSiEngines(allocators::IAllocator& allocator, const EngineContext& context)
    : allocator_(allocator),
      context_(context),
      access_(*context.access),
      info_(chip_info(context.identity.chip)),
      vram_(*context.vram_window, context.fb.start, context.vram_bytes),
      vm_(*context.access, context.identity.chip),
      gart_(vram_, vm_),
      ih_(*context.access, chip_info(context.identity.chip)),
      rlc_(*context.access, context.identity.chip),
      rlc_buffers_(context.identity.chip),
      gating_(*context.access, context.identity.chip, GatingFeatures{}),
      cp_(*context.access, context.identity.chip),
      gfx_(*context.access, context.identity.chip),
      cp_rings_{{*context.access, 0}, {*context.access, 1}, {*context.access, 2}},
      dma_rings_{{*context.access, 0}, {*context.access, 1}},
      mec_(*context.access, context.identity.chip),
      compute_{{*context.access, context.identity.chip, kComputeIds[0]}, {*context.access, context.identity.chip, kComputeIds[1]}} {}

EngineStatus AmdSiEngines::start(const EngineOptions& options, bool message_interrupt) {
  stop();
  report_ = EngineReport();
  const EngineStatus status = bring_up(options, message_interrupt);
  status_ = status;
  if (status != EngineStatus::Running) [[unlikely]] {
    stop();
    status_ = status;
    return status;
  }
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return status;
}

EngineStatus AmdSiEngines::bring_up(const EngineOptions& options, bool message_interrupt) {
  if (!context_.firmware || !context_.firmware->loaded() || !context_.vram_window) [[unlikely]] return EngineStatus::BadOptions;
  const bool gfx7 = is_gfx7(info_);
  if (!ring_size_ok(options.ih_ring_bytes, AmdSiIh::kMinRingBytes, AmdSiIh::kMaxRingBytes) ||
      !ring_size_ok(options.gfx_ring_bytes, AmdSiCpRing::kMinBytes, AmdSiCpRing::kMaxBytes) ||
      (!gfx7 && !ring_size_ok(options.aux_ring_bytes, AmdSiCpRing::kMinBytes, AmdSiCpRing::kMaxBytes)) ||
      !ring_size_ok(options.dma_ring_bytes, AmdSiDmaRing::kMinBytes, AmdSiDmaRing::kMaxBytes) ||
      (gfx7 && !ring_size_ok(options.compute_ring_bytes, AmdSiComputeQueue::kMinBytes, AmdSiComputeQueue::kMaxBytes))) [[unlikely]] {
    return EngineStatus::BadOptions;
  }
  // 3. Golden registers (7.2).
  apply_golden_registers(access_, context_.identity.chip);
  // 4. Memory sizing (9.7); the firmware was loaded by the device before anything was written.
  report_.mc_arb_ramcfg = access_.read(g6::kMcArbRamcfg);
  report_.mc_shared_chmap = access_.read(g6::kMcSharedChmap);
  // 5. PCIe link speed and ASPM (7.3), discrete cards.
  if (options.pcie && !info_.apu && context_.pci) {
    AmdSiPcie pcie(access_, info_, *context_.pci, context_.address);
    report_.pcie_speed = pcie.raise_link_speed(options.pcie_options);
    report_.pcie_aspm = pcie.program_aspm(options.pcie_options);
  }
  // 6. Memory controller address map (7.4) and MC microcode (8.3).
  EngineStatus status = map_memory(options);
  if (status != EngineStatus::Running) [[unlikely]] return status;
  // 7. VM (7.5).
  status = enable_vm(options);
  if (status != EngineStatus::Running) [[unlikely]] return status;
  // 8. Graphics block (7.6).
  gfx_config_ = gfx_.configure(report_.mc_arb_ramcfg);
  // 9. RLC buffers, write-back page, IH ring, CP and DMA rings.
  status = allocate_rings(options);
  if (status != EngineStatus::Running) [[unlikely]] return status;
  // 10. Interrupts (14), with the RLC started first (14.1 step 2).
  status = start_interrupts(options, message_interrupt);
  if (status != EngineStatus::Running) [[unlikely]] return status;
  // 11. CP microcode, rings, compute queues, DMA.
  status = start_rings(options);
  if (status != EngineStatus::Running) [[unlikely]] return status;
  // 14. Indirect-buffer tests through the fences and their interrupts.
  return run_ib_tests();
}

EngineStatus AmdSiEngines::map_memory(const EngineOptions& options) {
  const uint64_t visible = vram_.visible_bytes();
  const uint64_t reserved = options.reserved_vram_bytes < visible / 2 ? options.reserved_vram_bytes : visible / 2;
  if (!vram_.reset(reserved)) [[unlikely]] return EngineStatus::NoVideoMemory;
  // 7.4 step 6: MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR's scratch page.
  const Optional<uint64_t> scratch = vram_.allocate(kPageBytes, kPageBytes);
  if (!scratch.has_value()) [[unlikely]] return EngineStatus::NoVideoMemory;
  scratch_page_ = scratch.value();
  switch (program_mc_address_map(access_, info_, context_.fb, scratch_page_, context_.display)) {
    case McMapStatus::Ok:
      break;
    case McMapStatus::NoDisplayStop:
      return EngineStatus::NoDisplayStop;
    case McMapStatus::DisplayStopFailed:
      return EngineStatus::DisplayStopFailed;
    case McMapStatus::McBusy:
      return EngineStatus::McBusy;
    case McMapStatus::BadRange:
      return EngineStatus::NoVideoMemory;
  }
  if (!info_.apu) {
    report_.mc = load_mc_microcode(access_, context_.identity.chip, context_.identity.device, context_.mc_seq_misc0,
                                   context_.firmware->image(FirmwareKind::Mc));
    if (report_.mc.status == McLoadStatus::Dead) [[unlikely]] return EngineStatus::McNotAnswering;
    // NotPresent with the sequencer stopped was refused when the firmware was loaded (8.1); here it means the MC already runs.
  }
  return EngineStatus::Running;
}

EngineStatus AmdSiEngines::enable_vm(const EngineOptions& options) {
  // The dummy page faulting accesses go to (7.5) and INTERRUPT_CNTL2 points at (14.1): system memory (status file).
  if (!dummy_page_.allocate(allocator_, kPageBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return EngineStatus::NoMemory;
  const uint64_t gart_bytes = options.gart_bytes != 0 ? options.gart_bytes : default_gart_bytes(context_.identity.chip);
  uint64_t gart_start = 0;
  if (!place_gart(context_.fb, gart_bytes, &gart_start)) [[unlikely]] return EngineStatus::GartPlacement;
  if (!gart_.create(gart_start, gart_bytes)) [[unlikely]] return EngineStatus::NoMemory;
  VmConfig config;
  config.gart_start = gart_start;
  config.gart_bytes = gart_bytes;
  config.gart_table = gart_.table();
  config.dummy_page = dummy_page_.bus();
  if (!vm_space_layout(options.vm_size_gib, &config.space)) [[unlikely]] return EngineStatus::BadOptions;
  if (!vm_.enable(config)) [[unlikely]] return EngineStatus::VmFailed;
  vm_enabled_ = true;
  report_.gart_start = gart_start;
  report_.gart_bytes = gart_bytes;
  return EngineStatus::Running;
}

EngineStatus AmdSiEngines::allocate_rings(const EngineOptions& options) {
  switch (rlc_buffers_.create(allocator_, gart_, *context_.firmware)) {
    case RlcBufferStatus::Ready:
      break;
    case RlcBufferStatus::NoMemory:
      return EngineStatus::NoMemory;
    case RlcBufferStatus::NoFirmware:
    case RlcBufferStatus::BadJumpTable:
      return EngineStatus::RlcFailed;
  }
  if (!writeback_.create(allocator_, gart_)) [[unlikely]] return EngineStatus::NoMemory;
  if (!fences_.init(info_.generation, writeback_, 0)) [[unlikely]] return EngineStatus::NoMemory;
  if (!ih_.create(allocator_, gart_, options.ih_ring_bytes, options.ih_writeback, dummy_page_.bus())) [[unlikely]] return EngineStatus::NoMemory;
  const uint32_t cp_rings = is_gfx7(info_) ? 1 : 3;
  for (uint32_t i = 0; i < cp_rings; ++i) {
    if (!cp_rings_[i].create(allocator_, gart_, i == 0 ? options.gfx_ring_bytes : options.aux_ring_bytes)) [[unlikely]] {
      return EngineStatus::NoMemory;
    }
  }
  for (AmdSiDmaRing& ring : dma_rings_) {
    if (!ring.create(allocator_, gart_, options.dma_ring_bytes)) [[unlikely]] return EngineStatus::NoMemory;
  }
  if (is_gfx7(info_)) {
    for (AmdSiComputeQueue& queue : compute_) {
      if (!queue.create(allocator_, gart_, options.compute_ring_bytes)) [[unlikely]] return EngineStatus::NoMemory;
    }
  }
  return EngineStatus::Running;
}

void AmdSiEngines::set_bus_master(bool on) {
  if (!context_.pci) return;
  const uint32_t command = context_.pci->read32(context_.address, kPciCommandOffset);
  if (on) {
    if (!bus_master_changed_) saved_command_ = command & 0xFFFFu;
    bus_master_changed_ = true;
    // Bus mastering and memory decoding on; the status half written 0 (it is write-one-to-clear: nothing cleared).
    context_.pci->write32(context_.address, kPciCommandOffset, (command & 0xFFFFu) | kPciCommandBusMaster | kPciCommandMemory);
  } else if (bus_master_changed_) {
    context_.pci->write32(context_.address, kPciCommandOffset, (command & 0xFFFFu & ~(kPciCommandBusMaster | kPciCommandMemory)) |
                                                                   (saved_command_ & (kPciCommandBusMaster | kPciCommandMemory)));
    bus_master_changed_ = false;
  }
}

EngineStatus AmdSiEngines::start_interrupts(const EngineOptions& options, bool message_interrupt) {
  // 14.1 step 1: the ring off and every source masked.
  ih_.disable();
  ih_.disable_all_sources(context_.display);
  // Step 2 (7.7): the RLC, with the buffers of 15.3 programmed in its gating step.
  GatingFeatures features = gating_features(context_.identity.chip, options.gating_driver);
  if (!options.clock_gating) features.clock = 0;
  if (!options.power_gating) features.power = 0;
  gating_.set_features(features);
  report_.gating = features;
  RlcSetup setup(access_, info_, rlc_buffers_, gfx_config_, gating_);
  report_.rlc = rlc_.start(context_.firmware->image(FirmwareKind::Rlc), context_.mc_seq_misc0, &setup);
  gating_set_ = setup.ran;
  if (report_.rlc.status != RlcStartStatus::Started) [[unlikely]] return EngineStatus::RlcFailed;
  rlc_started_ = true;
  // Steps 3 to 8: bus mastering, then the ring.
  set_bus_master(true);
  if (!ih_.enable(message_interrupt)) [[unlikely]] return EngineStatus::IhFailed;
  ih_enabled_ = true;
  (void)work_.start("amd-si", &AmdSiEngines::on_work, this);   // false: no thread, every wait processes the IH itself
  __atomic_store_n(&live_, true, __ATOMIC_RELEASE);
  // 14.3: the fence sources of the rings the bring-up uses.
  const uint32_t cp_rings = is_gfx7(info_) ? 1 : 3;
  for (uint32_t i = 0; i < cp_rings; ++i) (void)ih_.set_ring_fence_interrupt(i, true);
  if (is_gfx7(info_)) {
    (void)ih_.set_privileged_interrupts(true);
    (void)ih_.set_compute_fence_interrupt(kComputeIds[0].me, kComputeIds[0].pipe, true);
  }
  for (uint32_t engine = 0; engine < kDmaEngineCount; ++engine) (void)ih_.set_dma_trap(engine, true);
  // 18.6: the IH delivers.
  if (options.interrupt_self_test) interrupt_self_test();
  return EngineStatus::Running;
}

void AmdSiEngines::interrupt_self_test() {
  report_.interrupt_test_run = true;
  const uint64_t fence = srbm_timeline_.create();
  ih_.set_srbm_read_error(true);
  (void)access_.read(kMissingSrbmRegister);
  report_.interrupt_test_passed = wait_timeline(&srbm_timeline_, FenceRing::Count, fence, kInterruptTestTimeoutUs);
  ih_.set_srbm_read_error(false);
  // Whatever happens, the number is used up: a late entry must not satisfy the next test.
  if (!report_.interrupt_test_passed) srbm_timeline_.signal(fence, true);
}

EngineStatus AmdSiEngines::start_rings(const EngineOptions& options) {
  const bool gfx7 = is_gfx7(info_);
  // 7.8 microcode (the engines stay halted), then the rings with their ring tests.
  report_.cp = cp_.load(*context_.firmware);
  cp_loaded_ = true;   // halted from here on: stop() halts again
  if (report_.cp.status != CpLoadStatus::Loaded) [[unlikely]] return EngineStatus::CpLoadFailed;
  AmdSiCpRing* const rings[3] = {&cp_rings_[0], gfx7 ? nullptr : &cp_rings_[1], gfx7 ? nullptr : &cp_rings_[2]};
  report_.cp_rings = start_cp_rings(access_, context_.identity.chip, rings, writeback_, options.start_state, allocator_);
  if (!report_.cp_rings.ok) [[unlikely]] return EngineStatus::CpRingFailed;
  // 7.9 GFX7 compute: MEC 1 pipe 0, two queues on doorbells 0x10 and 0x11 (6.5).
  if (gfx7) {
    if (!mec_.start(allocator_, gart_, 1u << ((kComputeIds[0].me - 1) * kMecPipes + kComputeIds[0].pipe))) [[unlikely]] {
      return EngineStatus::ComputeFailed;
    }
    for (uint32_t i = 0; i < kComputeQueues; ++i) {
      const ComputeProgramStatus programmed = compute_[i].program(context_.doorbells, kComputeDoorbellBase + i);
      if (programmed != ComputeProgramStatus::Programmed && programmed != ComputeProgramStatus::DequeueTimedOut) [[unlikely]] {
        return EngineStatus::ComputeFailed;
      }
      report_.compute_ring_test[i] = compute_ring_test(access_, compute_[i]);
      if (report_.compute_ring_test[i] != RingTestStatus::Passed) [[unlikely]] return EngineStatus::ComputeFailed;
    }
  }
  // 7.10 copy engines with their ring tests.
  AmdSiDmaRing* const dma[kDmaEngineCount] = {&dma_rings_[0], &dma_rings_[1]};
  dma_started_ = true;
  report_.dma = start_dma_engines(access_, dma, writeback_, *context_.firmware);
  if (!report_.dma.ok) [[unlikely]] return EngineStatus::DmaFailed;
  return EngineStatus::Running;
}

namespace {
struct IbWait {
  AmdSiEngines* engines;
  FenceRing ring;
  uint64_t fence;
};
}  // namespace

bool AmdSiEngines::wait_ib_fence(void* context, uint64_t timeout_us) {
  const IbWait* wait = static_cast<const IbWait*>(context);
  return wait->engines->wait_fence(wait->ring, wait->fence, timeout_us);
}

EngineStatus AmdSiEngines::run_ib_tests() {
  const uint8_t opcode = context_.firmware->indirect_buffer_opcode(info_.generation);
  const uint32_t cp_rings = is_gfx7(info_) ? 1 : 3;
  for (uint32_t i = 0; i < cp_rings; ++i) {
    IbWait wait{this, kCpFenceRings[i], fences_.next(kCpFenceRings[i])};
    const IbFenceWaiter waiter{&AmdSiEngines::wait_ib_fence, &wait};
    report_.ib_test[i] = ib_test(access_, cp_rings_[i], allocator_, gart_, writeback_, fences_.fence_slot(wait.ring),
                                 AmdSiFences::sequence_word(wait.fence), opcode, &waiter);
    if (report_.ib_test[i] != RingTestStatus::Passed) [[unlikely]] return EngineStatus::IbTestFailed;
  }
  for (uint32_t e = 0; e < kDmaEngineCount; ++e) {
    IbWait wait{this, kDmaFenceRings[e], fences_.next(kDmaFenceRings[e])};
    const IbFenceWaiter waiter{&AmdSiEngines::wait_ib_fence, &wait};
    report_.dma_ib_test[e] = dma_ib_test(access_, dma_rings_[e], allocator_, gart_, writeback_, fences_.fence_slot(wait.ring),
                                         AmdSiFences::sequence_word(wait.fence), &waiter);
    if (report_.dma_ib_test[e] != RingTestStatus::Passed) [[unlikely]] return EngineStatus::DmaIbTestFailed;
  }
  return EngineStatus::Running;
}

void AmdSiEngines::stop() {
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  // The interrupt paths first: nothing processes the IH from here on.
  __atomic_store_n(&live_, false, __ATOMIC_RELEASE);
  work_.stop();
  // 15.7: every outstanding fence fails (waiters return), then the sources and the IH ring.
  fences_.abandon_all();
  if (ih_enabled_) {
    ih_.disable_all_sources(context_.display);
    ih_.disable();
    ih_enabled_ = false;
  }
  // The engines halted: CP (and on GFX7 the compute queues dequeued and the MEC), DMA / SDMA.
  if (cp_loaded_) {
    cp_.halt_graphics(true);
    cp_loaded_ = false;
  }
  for (AmdSiComputeQueue& queue : compute_) queue.destroy();
  mec_.stop();
  if (dma_started_) {
    stop_dma_engines(access_);
    for (AmdSiDmaRing& ring : dma_rings_) ring.disable();
    dma_started_ = false;
  }
  if (rlc_started_) {
    (void)rlc_.stop();
    rlc_started_ = false;
  }
  // 15.7: gating torn down after the RLC stop (power, then clock gating).
  if (gating_set_) {
    gating_.disable_gating();
    gating_set_ = false;
  }
  // The VM off before any table goes back (the GPU would walk freed memory).
  if (vm_enabled_) {
    vm_.disable();
    vm_enabled_ = false;
  }
  for (AmdSiDmaRing& ring : dma_rings_) ring.destroy();
  for (AmdSiCpRing& ring : cp_rings_) ring.destroy();
  ih_.destroy();
  fences_.detach();
  writeback_.destroy();
  rlc_buffers_.destroy();
  gart_.destroy();
  dummy_page_.release();
  if (scratch_page_ != 0) {
    (void)vram_.release(scratch_page_);
    scratch_page_ = 0;
  }
  set_bus_master(false);
  if (status_ == EngineStatus::Running) status_ = EngineStatus::NotStarted;
}

// --- interrupts -------------------------------------------------------------------------------------------------------------------------

bool AmdSiEngines::interrupt() {
  if (!__atomic_load_n(&live_, __ATOMIC_ACQUIRE)) return false;
  work_.signal();
  return true;
}

void AmdSiEngines::on_work(void* context) { (void)static_cast<AmdSiEngines*>(context)->process_interrupts(); }

namespace {
// What one process_interrupts() collected: on the caller's stack, so a second caller (which the IH turns away) cannot disturb it.
struct Collected {
  AmdSiEngines* engines;
  uint32_t fence_rings = 0;
  bool srbm = false;
};
}  // namespace

void AmdSiEngines::on_event(void* context, const IhEvent& event) {
  Collected* collected = static_cast<Collected*>(context);
  AmdSiEngines* self = collected->engines;
  __atomic_fetch_add(&self->entries_, 1, __ATOMIC_ACQ_REL);
  collected->fence_rings |= fence_rings_of(self->info_.generation, event);
  switch (event.source) {
    case IhSource::SrbmReadError:
      self->ih_.acknowledge_srbm_read_error();
      __atomic_fetch_add(&self->srbm_read_errors_, 1, __ATOMIC_ACQ_REL);
      collected->srbm = true;
      break;
    case IhSource::VmFault: {
      VmFault fault;
      if (self->vm_.read_fault(&fault)) {
        {
          kernel::ScopedMutex guard(self->fault_mutex_);
          self->last_fault_ = fault;
        }
        __atomic_fetch_add(&self->vm_faults_, 1, __ATOMIC_ACQ_REL);
      }
      self->vm_.acknowledge_fault();
      break;
    }
    case IhSource::VerticalBlank:
    case IhSource::VerticalLine:
    case IhSource::PageFlip:
    case IhSource::Hotplug:
    case IhSource::HotplugRx:
      if (self->context_.display_engine) (void)self->context_.display_engine->handle_interrupt(event);
      break;
    case IhSource::Uvd:
    case IhSource::Vce:
      if (IAmdSiVideoInterrupts* sink = __atomic_load_n(&self->video_sink_, __ATOMIC_ACQUIRE)) sink->video_interrupt(event.source, event.queue);
      break;
    case IhSource::PrivilegedRegister:
    case IhSource::PrivilegedInstruction:
    case IhSource::SdmaIllegal:
    case IhSource::ThermalLowToHigh:
    case IhSource::ThermalHighToLow: {
      {
        kernel::ScopedMutex guard(self->fault_mutex_);
        self->last_error_event_ = event;
      }
      uint64_t* counter = event.source == IhSource::SdmaIllegal                                                    ? &self->sdma_illegal_faults_
                          : event.source == IhSource::ThermalLowToHigh || event.source == IhSource::ThermalHighToLow ? &self->thermal_events_
                                                                                                                     : &self->privileged_faults_;
      __atomic_fetch_add(counter, 1, __ATOMIC_ACQ_REL);
      break;
    }
    default:
      break;   // fence sources are collected above; GUI idle (233) has no waiter (the context busy / empty bits feed the RLC)
  }
}

IhEvent AmdSiEngines::last_error_event() const {
  kernel::ScopedMutex guard(fault_mutex_);
  return last_error_event_;
}

uint32_t AmdSiEngines::process_interrupts() {
  if (!__atomic_load_n(&live_, __ATOMIC_ACQUIRE)) return 0;
  Collected collected{this};
  const uint32_t handled = ih_.process(&AmdSiEngines::on_event, &collected);
  if (handled == 0) return 0;   // nothing pending, or another CPU is in (it handles the fences of what it read)
  fences_.process_mask(collected.fence_rings);
  if (collected.srbm) srbm_timeline_.signal(srbm_timeline_.last_created());
  return handled;
}

bool AmdSiEngines::delivered_by_thread() const { return __atomic_load_n(&line_attached_, __ATOMIC_ACQUIRE) && work_.threaded(); }

bool AmdSiEngines::wait_timeline(driver::FenceTimeline* timeline, FenceRing ring, uint64_t fence, uint64_t timeout_us) {
  const bool blocking = delivered_by_thread();
  for (uint64_t waited = 0;; waited += kWaitStepUs) {
    // No thread or no line: the IH ring fills all the same; handle it here. (The fence words are read only for the rings an IH entry
    // names, so a test passes only when the interrupt was raised.)
    if (!blocking) (void)process_interrupts();
    const uint64_t step = blocking ? kWaitStepUs : 0;
    const driver::FenceStatus status = timeline ? timeline->wait(fence, step) : fences_.wait(ring, fence, step);
    if (status == driver::FenceStatus::Done) return true;
    if (status == driver::FenceStatus::Failed) [[unlikely]] return false;
    if (waited >= timeout_us) [[unlikely]] return false;
    if (!blocking) access_.time().delay_us(kWaitStepUs);
  }
}

bool AmdSiEngines::wait_fence(FenceRing ring, uint64_t fence, uint64_t timeout_us) {
  if (!fence_ring_exists(info_.generation, ring) || fence == 0) [[unlikely]] return false;
  return wait_timeline(nullptr, ring, fence, timeout_us);
}

// --- 11.5 compute dispatch ------------------------------------------------------------------------------------------------------------

DispatchStatus AmdSiEngines::dispatch(FenceRing ring, const ComputeDispatch& request, uint64_t* fence) {
  *fence = 0;
  if (!running()) [[unlikely]] return DispatchStatus::NotRunning;
  const Generation generation = info_.generation;
  const bool queue = ring == FenceRing::Compute0 || ring == FenceRing::Compute1;
  const bool cp = ring == FenceRing::Cp0 || ring == FenceRing::Cp1 || ring == FenceRing::Cp2;
  if (!fence_ring_exists(generation, ring) || (!queue && !cp)) [[unlikely]] return DispatchStatus::WrongRing;
  const DispatchRing kind = queue ? DispatchRing::ComputeQueue : DispatchRing::CpRing;
  const RingKind ring_kind = queue ? RingKind::Compute : RingKind::Graphics;
  const bool async = ring != FenceRing::Cp0;   // GFX6 rings 1 and 2 and the GFX7 queues (section 16)
  const Chip chip = context_.identity.chip;

  // Everything is encoded into this buffer first; the fence word is filled in under the ring's lock.
  uint32_t words[256];
  AmdSiPm4Writer writer(generation, ArrayView<uint32_t>(words, 256));
  // 10.5 / 10.3: what the CPU wrote is visible, and the shader caches of VMID 0 hold nothing stale.
  const uint8_t requester = queue ? hdp_flush_requester_bit(RingKind::Compute, 1, 0) : 0;
  writer.hdp_flush(ring_kind, requester);
  writer.flush_shader_caches(ring_kind, 0);
  DispatchStatus status = write_compute_preamble(writer, chip, gfx_config_, request.border_color_base);
  if (status == DispatchStatus::Ok) status = write_compute_state(writer, chip, request.program, request.grid, kind, async);
  if (status == DispatchStatus::Ok) {
    status = request.indirect ? write_dispatch_indirect(writer, request.grid, kind, request.indirect_arguments)
                              : write_dispatch_direct(writer, request.grid);
  }
  if (status != DispatchStatus::Ok) [[unlikely]] return status;
  if (!writer.ok()) [[unlikely]] return DispatchStatus::NoRoom;

  const uint32_t index = static_cast<uint32_t>(ring);
  kernel::ScopedMutex lock(submit_mutex_[index]);
  // Room for the packets, the fence and the worst padding before a fence number is taken: once taken it must be written.
  const uint32_t before_fence = writer.position();
  writer.fence(ring_kind, fences_.address(ring), 0, true);
  if (!writer.ok()) [[unlikely]] return DispatchStatus::NoRoom;
  const uint32_t needed = writer.position() + 15;
  AmdSiCpRing* cp_ring = cp ? &cp_rings_[index - static_cast<uint32_t>(FenceRing::Cp0)] : nullptr;
  AmdSiComputeQueue* compute = queue ? &compute_[index - static_cast<uint32_t>(FenceRing::Compute0)] : nullptr;
  const uint32_t free = cp_ring ? cp_ring->free_words() : compute->free_words();
  if (free < needed) return DispatchStatus::RingFull;   // the engine has not caught up: an ordinary outcome
  const uint64_t number = fences_.next(ring);
  if (number == 0) [[unlikely]] return DispatchStatus::NotRunning;
  // The fence again, now with its sequence (the same length: only the data word changes).
  AmdSiPm4Writer tail(generation, ArrayView<uint32_t>(words, 256).subview(before_fence));
  tail.fence(ring_kind, fences_.address(ring), AmdSiFences::sequence_word(number), true);
  const ArrayView<const uint32_t> packets(words, before_fence + tail.position());
  const bool submitted = cp_ring ? cp_ring->submit(packets) : compute->submit(packets);
  if (!submitted) [[unlikely]] {
    // Cannot happen after the room check unless the ring went away underneath (stop): the number taken will never be written, so
    // the ring's outstanding fences fail rather than wait for ever.
    fences_.abandon(ring);
    return DispatchStatus::NotRunning;
  }
  *fence = number;
  return DispatchStatus::Ok;
}

VmFault AmdSiEngines::last_vm_fault() const {
  kernel::ScopedMutex guard(fault_mutex_);
  return last_fault_;
}

}  // namespace hardware::amd_si
