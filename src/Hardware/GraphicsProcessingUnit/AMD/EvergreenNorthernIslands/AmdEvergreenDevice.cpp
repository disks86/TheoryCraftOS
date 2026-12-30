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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWindows.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFirmware.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_evergreen {

namespace {

namespace eg = reg::eg;
namespace egd = reg::egd;
using amd_radeon::RingIndex;

// The GART entries of the driver's own buffers: system pages the CPU also touches, so snooped (9.3).
constexpr uint32_t kDriverPageFlags =
    amd_radeon::gart_flag::kValid | amd_radeon::gart_flag::kReadable | amd_radeon::gart_flag::kWritable | amd_radeon::gart_flag::kSnooped;
// 9.3: a GART entry holds bits 39:12 of the bus address.
constexpr uint64_t kGartAddressLimit = uint64_t{1} << 40;

// 7.1 step 9, 10.1: ring sizes by bring-up index (0 GFX, 1 DMA0, 2 DMA1).
constexpr uint32_t kRingBytes[3] = {kGfxRingBytes, kDmaRingBytes, kDmaRingBytes};
constexpr uint64_t kRingGtt[3] = {AmdEvergreenDevice::kGttGfxRing, AmdEvergreenDevice::kGttDma0Ring, AmdEvergreenDevice::kGttDma1Ring};

bool reachable(const driver::DmaBuffer& buffer) {
  return buffer.valid() && buffer.bus() < kGartAddressLimit && buffer.size() <= kGartAddressLimit - buffer.bus();
}

void work_routine(void* context) { static_cast<AmdEvergreenDevice*>(context)->poll(); }

}  // namespace

const char* start_step_name(StartStep step) {
  switch (step) {
    case StartStep::None: return "not started";
    case StartStep::Services: return "missing services";
    case StartStep::Bios: return "no ATOM BIOS";
    case StartStep::Reset: return "the GPU stays hung after the reset";
    case StartStep::Post: return "ATOM ASIC_Init failed";
    case StartStep::Vram: return "VRAM sizing or placement failed";
    case StartStep::Firmware: return "firmware missing or of the wrong size";
    case StartStep::Memory: return "out of memory for the rings";
    case StartStep::GartTable: return "no room for the GART table in VRAM";
    case StartStep::McProgram: return "memory controller programming failed";
    case StartStep::McFirmware: return "MC sequencer firmware missing";
    case StartStep::GartEnable: return "GART enable failed";
    case StartStep::GpuInit: return "gpu_init failed";
    case StartStep::RlcBuffers: return "RLC buffers failed";
    case StartStep::Interrupts: return "RLC or IH start failed";
    case StartStep::Rings: return "ring set-up failed";
    case StartStep::Cp: return "CP start failed";
    case StartStep::Dma: return "DMA start failed";
    case StartStep::RingTests: return "ring or IB test failed";
    case StartStep::Done: return "running";
  }
  return "?";
}

AmdEvergreenDevice::AmdEvergreenDevice(const AmdEvergreenChip& chip, const AmdEvergreenDeviceSetup& setup)
    : chip_(chip),
      radeon_chip_(chip.radeon()),
      setup_(setup),
      firmware_(*setup.allocator),
      rlc_mapper_{this},
      uvd_new_file_(*setup.allocator),
      uvd_legacy_file_(*setup.allocator),
      vce_file_(*setup.allocator) {
  windows_ = UniquePointer<amd_radeon::AmdRadeonRegisterAccess>::make(*setup_.allocator, *setup_.mmio, radeon_chip_, *setup_.time);
  if (windows_) hw_ = UniquePointer<AmdEvergreenHardware>::make(*setup_.allocator, AmdEvergreenHardware{*setup_.mmio, *windows_, *setup_.time, chip_});
  vm_geometry_ = amd_radeon::vm_geometry(setup_.vm_gib, -1);
}

AmdEvergreenDevice::~AmdEvergreenDevice() { stop(); }

const char* AmdEvergreenDevice::status() const {
  if (running_) return suspended_ ? "suspended" : "running";
  return start_step_name(failed_);
}

bool AmdEvergreenDevice::fail(StartStep step) {
  failed_ = step;
  halt_engines();
  detach_line();
  if (bus_master_) {
    (void)setup_.platform->set_bus_master(false);
    bus_master_ = false;
  }
  release();
  running_ = false;
  suspended_ = false;
  return false;
}

bool AmdEvergreenDevice::start() {
  if (running_) return true;
  failed_ = StartStep::None;
  if (!hw_ || !setup_.platform) [[unlikely]] return fail(StartStep::Services);
  if (!one_time_setup()) [[unlikely]] return false;
  if (!startup()) [[unlikely]] return false;
  if (!ring_tests()) [[unlikely]] return false;
  pm_after_rings();   // 15.7 once the rings run (a failure leaves the clocks where they are)
  if (!info_) {
    info_ = UniquePointer<amd_radeon::AmdRadeonInfo>::make(*setup_.allocator, radeon_chip_, info_facts(), *this);
    if (!info_) [[unlikely]] return fail(StartStep::Memory);
  }
  failed_ = StartStep::Done;
  running_ = true;
  return true;
}

void AmdEvergreenDevice::stop() {
  if (running_ && !suspended_) wait_idle();
  halt_engines();
  detach_line();
  if (bus_master_) {
    (void)setup_.platform->set_bus_master(false);
    bus_master_ = false;
  }
  release();
  running_ = false;
  suspended_ = false;
  if (failed_ == StartStep::Done) failed_ = StartStep::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 7.1 one-time set-up.

bool AmdEvergreenDevice::one_time_setup() {
  AmdEvergreenHardware& hw = *hw_;
  // Step 1.
  if (!setup_.platform->has_atom_bios()) [[unlikely]] return fail(StartStep::Bios);
  // Step 2: the Evergreen path (Cedar .. Hemlock, the Fusion IGPs, BTC) resets a hung GPU; Cayman and Aruba do not here.
  if (!chip_.cayman_path() && setup_.pci) {
    hardware_touched_ = true;
    ResetOptions options;
    options.hard_reset_option = setup_.hard_reset_option;
    options.vram_start = uint64_t{hw.mmio.read32(eg::kMcVmFbLocation) & 0xFFFF} << 24;
    ResetReport report;
    const bool ok = asic_reset(hw, *setup_.pci, options, &report);
    if (report.soft_reset || report.pci_reset) ++resets_;
    if (!ok) [[unlikely]] return fail(StartStep::Reset);
  }
  // Step 3.
  if (!amd_radeon::AmdRadeonBios::posted(*windows_, setup_.virtual_machine, false)) {
    hardware_touched_ = true;
    if (!setup_.platform->asic_init()) [[unlikely]] return fail(StartStep::Post);
  }
  // Steps 4 and 5.
  hardware_touched_ = true;
  (void)apply_golden_registers(hw.mmio, chip_);   // skipped entries only exist on an aperture smaller than the chip's
  clear_hdp_surfaces(hw.mmio);
  clocks_ = setup_.platform->clock_info();
  // Step 6.
  if (!place_memory()) [[unlikely]] return false;
  // Step 7.
  if (!setup_.firmware || firmware_.load(*setup_.firmware, chip_) != FirmwareError::None) [[unlikely]] return fail(StartStep::Firmware);
  load_uvd_firmware();   // optional: without it the GPU runs without UVD
  load_vce_firmware();   // Aruba; optional as UVD
  // Step 8.
  setup_pm();
  // Step 9.
  if (!allocate_buffers()) [[unlikely]] return false;
  return true;
}

bool AmdEvergreenDevice::place_memory() {
  AmdEvergreenHardware& hw = *hw_;
  layout_ = AmdEvergreenLayout();
  layout_.vram = read_vram_info(hw);
  const uint64_t real = layout_.vram.vram_bytes;
  if (real == 0 || setup_.visible_vram_bytes == 0) [[unlikely]] return fail(StartStep::Vram);
  // R600R700.md 9.1 step 5: an IGP keeps the base its firmware chose; a discrete board starts VRAM at 0.
  const uint64_t base = chip_.igp() ? uint64_t{hw.mmio.read32(eg::kMcVmFbLocation) & 0xFFFF} << 24 : 0;
  const uint64_t mask = (uint64_t{1} << chip_.mc_address_bits()) - 1;
  layout_.visible_vram = setup_.visible_vram_bytes < real ? setup_.visible_vram_bytes : real;
  amd_radeon::place_vram(base, real, layout_.visible_vram, mask, nullptr, &layout_.address);
  const uint64_t gtt_bytes = uint64_t{amd_radeon::gart_size_mib(radeon_chip_, setup_.gtt_mib)} << 20;
  if (!amd_radeon::place_gtt(gtt_bytes, amd_radeon::kGpuPageBytes, mask, nullptr, &layout_.address)) [[unlikely]] {
    return fail(StartStep::Vram);
  }
  if (layout_.address.gtt_size < kGttDriverBytes) [[unlikely]] return fail(StartStep::Vram);
  // The window of the driver's VRAM objects must lie in the VRAM the CPU sees.
  const uint64_t window = setup_.vram_window.size();
  const uint64_t offset = setup_.vram_window_offset;
  const uint64_t usable = layout_.address.vram_size < layout_.visible_vram ? layout_.address.vram_size : layout_.visible_vram;
  if (window == 0 || (offset & (amd_radeon::kGpuPageBytes - 1)) != 0 || offset > usable || window > usable - offset) [[unlikely]] {
    return fail(StartStep::Vram);
  }
  if (!vram_pool_.init(setup_.vram_window, layout_.address.vram_start + offset)) [[unlikely]] return fail(StartStep::Vram);
  const Optional<uint64_t> table = vram_pool_.allocate(gart_table_bytes(layout_.address.gtt_size), amd_radeon::kGpuPageBytes);
  const Optional<uint64_t> scratch = vram_pool_.allocate(amd_radeon::kGpuPageBytes, amd_radeon::kGpuPageBytes);
  if (!table || !scratch) [[unlikely]] return fail(StartStep::GartTable);
  layout_.gart_table = *table;
  layout_.vram_scratch = *scratch;
  return true;
}

bool AmdEvergreenDevice::map_gtt(const driver::DmaBuffer& buffer, uint64_t gtt_offset) {
  const uint64_t pages = buffer.size() / amd_radeon::kGpuPageBytes;
  List<uint64_t> bus(*setup_.allocator);
  if (!bus.resize(pages)) [[unlikely]] return false;
  for (uint64_t i = 0; i < pages; ++i) bus[i] = buffer.bus() + i * amd_radeon::kGpuPageBytes;
  return gart_common_->bind(gtt_offset, bus.view(), static_cast<uint32_t>(amd_radeon::kGpuPageBytes), kDriverPageFlags) ==
         amd_radeon::GartStatus::Ok;
}

bool AmdEvergreenDevice::bind_client_gtt(const driver::DmaBuffer& buffer, uint64_t gtt_offset) {
  constexpr uint64_t kPage = amd_radeon::kGpuPageBytes;
  if (!gart_common_ || !reachable(buffer) || buffer.size() == 0 || buffer.size() % kPage != 0 || buffer.bus() % kPage != 0) [[unlikely]] {
    return false;
  }
  const uint64_t total = gtt_bytes();
  if (gtt_offset < kGttDriverBytes || gtt_offset % kPage != 0 || gtt_offset > total || buffer.size() > total - gtt_offset) [[unlikely]] {
    return false;
  }
  return map_gtt(buffer, gtt_offset);
}

void AmdEvergreenDevice::unbind_client_gtt(uint64_t gtt_offset, uint64_t bytes) {
  constexpr uint64_t kPage = amd_radeon::kGpuPageBytes;
  const uint64_t total = gtt_bytes();
  if (!gart_common_ || gtt_offset < kGttDriverBytes || gtt_offset % kPage != 0 || bytes % kPage != 0 || gtt_offset > total ||
      bytes > total - gtt_offset) [[unlikely]] {
    return;
  }
  (void)gart_common_->unbind(gtt_offset, bytes / kPage, static_cast<uint32_t>(kPage));
}

bool AmdEvergreenDevice::run_gfx_ib(uint64_t gpu_address, uint32_t words, uint64_t timeout_us) {
  amd_radeon::AmdRadeonScheduler* scheduler = this->scheduler();
  if (scheduler == nullptr || suspended_ || words == 0) [[unlikely]] return false;
  amd_radeon::IbSubmission submission;
  submission.ring = RingIndex::Gfx;
  submission.address = gpu_address;
  submission.words = words;
  amd_radeon::AmdRadeonSync sync;
  amd_radeon::RingFence fence;
  if (scheduler->schedule(submission, sync, &fence) != amd_radeon::ScheduleStatus::Ok) [[unlikely]] return false;
  return scheduler->wait(fence, timeout_us) == amd_radeon::ScheduleStatus::Ok;
}

bool AmdEvergreenDevice::create_ring(Ring& ring, RingIndex index, uint64_t gtt_offset, uint32_t bytes) {
  allocators::IAllocator& allocator = *setup_.allocator;
  if (!ring.memory.allocate(allocator, bytes, 4096) || !reachable(ring.memory)) [[unlikely]] return false;
  if (!map_gtt(ring.memory, gtt_offset)) [[unlikely]] return false;
  ring.gtt_offset = gtt_offset;
  ArrayView<uint32_t> words = ring.memory.view().cast<uint32_t>();
  ArrayView<uint32_t> wb = writeback_.view().cast<uint32_t>();
  uint32_t nop = 0, align = 0;
  if (index == RingIndex::Gfx) {
    ring.pointers = UniquePointer<amd_radeon::IAmdRadeonRingHardware>::make_as<AmdEvergreenGfxRing>(allocator, *hw_, 0u, wb);
    nop = AmdEvergreenGfxRing::kNopWord;
    align = AmdEvergreenGfxRing::kAlignWords;
  } else {
    const uint32_t engine = index == RingIndex::Dma0 ? 0 : 1;
    ring.pointers = UniquePointer<amd_radeon::IAmdRadeonRingHardware>::make_as<AmdEvergreenDmaRing>(allocator, hw_->mmio, engine, wb);
    nop = AmdEvergreenDmaRing::kNopWord;
    align = AmdEvergreenDmaRing::kAlignWords;
  }
  if (!ring.pointers) [[unlikely]] return false;
  ring.ring = UniquePointer<amd_radeon::AmdRadeonRing>::make(allocator, *ring.pointers);
  if (!ring.ring || !ring.ring->init(words, nop, align)) [[unlikely]] return false;
  ring.source = UniquePointer<AmdEvergreenFenceSource>::make(allocator, *ring.ring, *ring.pointers, *setup_.time, wb, index);
  if (!ring.source) [[unlikely]] return false;
  ring.fences = UniquePointer<amd_radeon::AmdRadeonFenceRing>::make(allocator, *ring.source);
  return static_cast<bool>(ring.fences);
}

bool AmdEvergreenDevice::allocate_buffers() {
  allocators::IAllocator& allocator = *setup_.allocator;
  if (!writeback_.allocate(allocator, wb::kPageBytes, 4096) || !ih_memory_.allocate(allocator, kIhRingBytes, 4096) ||
      !ib_memory_.allocate(allocator, amd_radeon::ib_pool::kBytes, 4096) || !dummy_page_.allocate(allocator, 4096, 4096)) [[unlikely]] {
    return fail(StartStep::Memory);
  }
  if (!reachable(writeback_) || !reachable(ih_memory_) || !reachable(ib_memory_) || !reachable(dummy_page_)) [[unlikely]] {
    return fail(StartStep::Memory);
  }
  ByteView table;
  if (!vram_pool_.cpu_view(layout_.gart_table, gart_table_bytes(layout_.address.gtt_size), &table)) [[unlikely]] {
    return fail(StartStep::GartTable);
  }
  gart_ = UniquePointer<AmdEvergreenGart>::make(allocator, *hw_);
  if (!gart_) [[unlikely]] return fail(StartStep::Memory);
  gart_table_ = UniquePointer<AmdEvergreenGartTable>::make(allocator, *gart_, table, layout_.gart_table);
  if (!gart_table_ || !gart_table_->valid()) [[unlikely]] return fail(StartStep::GartTable);
  gart_common_ = UniquePointer<amd_radeon::AmdRadeonGart>::make(allocator, allocator, *gart_table_);
  if (!gart_common_ || gart_common_->init(layout_.address.gtt_size, dummy_page_.bus()) != amd_radeon::GartStatus::Ok) [[unlikely]] {
    return fail(StartStep::Memory);
  }
  if (!map_gtt(writeback_, kGttWriteback) || !map_gtt(ih_memory_, kGttIh) || !map_gtt(ib_memory_, kGttIbPool)) [[unlikely]] {
    return fail(StartStep::Memory);
  }
  for (uint32_t i = 0; i < ring_count(); ++i) {
    if (!create_ring(rings_[i], ring_index(i), kRingGtt[i], kRingBytes[i])) [[unlikely]] return fail(StartStep::Memory);
  }
  // Submission.
  RingPacketConfig config;
  config.writeback_address = gtt_address(kGttWriteback);
  packets_ = UniquePointer<AmdEvergreenRingPackets>::make(allocator, chip_, config);
  ib_pool_ = UniquePointer<amd_radeon::AmdRadeonIbPool>::make(allocator, allocator);
  if (!packets_ || !ib_pool_ || !ib_pool_->init(ib_memory_.view().cast<uint32_t>(), gtt_address(kGttIbPool))) [[unlikely]] {
    return fail(StartStep::Memory);
  }
  if (chip_.cayman_path()) {
    vm_ids_ = UniquePointer<amd_radeon::AmdRadeonVmIds>::make(allocator);
    if (!vm_ids_) [[unlikely]] return fail(StartStep::Memory);
  }
  scheduler_ = UniquePointer<amd_radeon::AmdRadeonScheduler>::make(allocator, radeon_chip_, *packets_, *ib_pool_, vm_ids_.get());
  gfx_scratch_ = UniquePointer<AmdEvergreenGfxScratch>::make(allocator, hw_->mmio, eg::kScratchReg0);
  ArrayView<uint32_t> wb = writeback_.view().cast<uint32_t>();
  for (uint32_t e = 0; e + 1 < ring_count(); ++e) {
    dma_scratch_[e] = UniquePointer<AmdEvergreenDmaScratch>::make(allocator, wb, gtt_address(kGttWriteback), e);
    if (!dma_scratch_[e]) [[unlikely]] return fail(StartStep::Memory);
  }
  // Interrupts.
  irq_hw_ = UniquePointer<AmdEvergreenIrqHardware>::make(allocator, *hw_);
  if (!scheduler_ || !gfx_scratch_ || !irq_hw_) [[unlikely]] return fail(StartStep::Memory);
  irq_common_ = UniquePointer<amd_radeon::AmdRadeonIrq>::make(allocator, *irq_hw_, *this);
  if (!irq_common_) [[unlikely]] return fail(StartStep::Memory);
  // 12.6: the HDMI/DP audio blocks (7.2 step 13 sets them up).
  audio_ = UniquePointer<AmdEvergreenAudio>::make(allocator, *hw_);
  if (!audio_) [[unlikely]] return fail(StartStep::Memory);
  (void)work_.start("amd-evergreen", &work_routine, this);   // false: no thread, poll() runs from the waits
  ih_ = UniquePointer<AmdEvergreenIh>::make(allocator, *hw_, ih_memory_.view().cast<uint32_t>(), wb, *irq_common_, &work_);
  if (!ih_) [[unlikely]] return fail(StartStep::Memory);
  for (uint32_t i = 0; i < ring_count(); ++i) irq_common_->get(amd_radeon::irq_ring(ring_index(i)));
  allocate_uvd();
  allocate_vce();
  return true;
}

uint64_t AmdEvergreenDevice::rlc_gpu_address(const void* context, const driver::DmaBuffer& buffer) {
  // The RLC reads its buffers through the GART: each is bound at the next free offset of the RLC area of the GTT. The context is the
  // device's RlcMapper, whose pointer to the device is not const.
  AmdEvergreenDevice* self = static_cast<const RlcMapper*>(context)->device;
  const uint64_t bytes = buffer.size();
  if (!reachable(buffer) || bytes > kGttRlc + kGttRlcBytes - self->rlc_next_gtt_ || !self->map_gtt(buffer, self->rlc_next_gtt_)) [[unlikely]] {
    self->rlc_map_failed_ = true;
    return 0;
  }
  const uint64_t address = self->gtt_address(self->rlc_next_gtt_);
  self->rlc_next_gtt_ += (bytes + amd_radeon::kGpuPageBytes - 1) & ~(amd_radeon::kGpuPageBytes - 1);
  return address;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 7.2 start-up.

bool AmdEvergreenDevice::startup() {
  AmdEvergreenHardware& hw = *hw_;
  // Step 1.
  (void)enable_pcie_gen2(hw, setup_.link);
  (void)program_aspm(hw, setup_.link);
  // Step 2.
  ByteView scratch;
  if (!vram_pool_.cpu_view(layout_.vram_scratch, amd_radeon::kGpuPageBytes, &scratch)) [[unlikely]] return fail(StartStep::McProgram);
  scratch.fill(0);
  // Step 3 (an MC that did not go idle is only logged by the driver, 9.2).
  McLayout mc;
  mc.vram_start = layout_.address.vram_start;
  mc.vram_end = layout_.address.vram_end;
  mc.gtt_start = layout_.address.gtt_start;
  mc.gtt_end = layout_.address.gtt_end;
  mc.vram_scratch = layout_.vram_scratch;
  (void)mc_program(hw, mc);
  // Step 4: DCE5 discrete chips without DPM (DPM is not part of this bring-up, so always).
  if (chip_.has_mc_firmware()) {
    const McFirmwareOutcome outcome = load_mc_firmware(hw, firmware_);
    if (outcome.result == McFirmwareResult::NoImage) [[unlikely]] return fail(StartStep::McFirmware);
  }
  // Step 5: the registers, then the whole table from the shadow (the VRAM copy may have been lost across a suspend).
  GartConfig gart;
  gart.gtt_start = layout_.address.gtt_start;
  gart.gtt_end = layout_.address.gtt_end;
  gart.table_address = layout_.gart_table;
  gart.dummy_page = dummy_page_.bus();
  gart.max_pfn = vm_geometry_.max_pfn;
  gart.vm_block_size = vm_geometry_.block_size;
  // A refused enable may have written the registers before its flush failed: the teardown turns them off again either way.
  gart_enabled_ = true;
  if (!gart_->enable(gart)) [[unlikely]] return fail(StartStep::GartEnable);
  // Only the flushes from here on count: the ones of the binds before the GART was on had nothing to flush.
  const uint32_t failures_before = gart_table_->flush_failures();
  gart_common_->restore();
  if (gart_table_->flush_failures() != failures_before) [[unlikely]] return fail(StartStep::GartEnable);
  // Step 6.
  if (!gpu_init(hw, setup_.pcie, &topology_)) [[unlikely]] return fail(StartStep::GpuInit);
  // Step 7.
  if (chip_.igp() && !rlc_buffers_.valid()) {
    rlc_next_gtt_ = kGttRlc;
    rlc_map_failed_ = false;
    if (!rlc_buffers_.create(chip_, *setup_.allocator, &rlc_gpu_address, &rlc_mapper_) || rlc_map_failed_) [[unlikely]] {
      return fail(StartStep::RlcBuffers);
    }
  }
  // Step 8: the write-back page starts clean (the fence slots and pointer mirrors are written by the engines).
  writeback_.view().fill(0);
  // Step 9 (UVD) is not part of this bring-up. Step 10.
  if (!start_interrupts()) [[unlikely]] return false;
  // Steps 11 and 12. UVD's step 9 (the firmware copy and the cache windows) runs in step 12, right before its VCPU starts (RadeonKmsCore's
  // bring_up does both): nothing between the two reads them.
  if (!start_rings()) [[unlikely]] return false;
  start_uvd();
  start_vce();
  // 7.2 step 13: audio (the pin starts disabled; hot-plug of a sink with audio enables it).
  if (audio_) (void)audio_->init();
  return true;
}

bool AmdEvergreenDevice::start_interrupts() {
  AmdEvergreenHardware& hw = *hw_;
  // R600R700.md 14.1: IH off, the RLC started, the ring programmed, every source off, bus mastering on, then the IH on.
  ih_disable(hw);
  const RlcBufferAddresses addresses = rlc_buffers_.addresses();
  if (!load_rlc(hw, firmware_, chip_.igp() ? &addresses : nullptr)) [[unlikely]] return fail(StartStep::Interrupts);
  rlc_started_ = true;
  ih_memory_.view().fill(0);
  IhSetup ih;
  ih.ring_address = gtt_address(kGttIh);
  ih.ring_bytes = kIhRingBytes;
  ih.writeback_address = gtt_address(kGttWriteback);
  ih.writeback = true;
  ih.dummy_page_address = dummy_page_.bus();
  ih.msi = setup_.msi;
  if (!ih_program(hw, ih)) [[unlikely]] return fail(StartStep::Interrupts);
  irq_hw_->clear_all();
  if (!bus_master_) {
    if (!setup_.platform->set_bus_master(true)) [[unlikely]] return fail(StartStep::Interrupts);
    bus_master_ = true;
  }
  ih_->reset();
  ih_enable(hw);
  ih_started_ = true;
  (void)irq_common_->install();   // the ring sources taken at allocation are programmed now
  if (setup_.interrupts && setup_.interrupt_line_valid && !line_attached_) {
    line_attached_ = setup_.interrupts->attach(setup_.interrupt_line, !setup_.msi, true, &AmdEvergreenIh::on_interrupt_entry, ih_.get(),
                                               "amd-evergreen");
  }
  return true;
}

bool AmdEvergreenDevice::start_rings() {
  AmdEvergreenHardware& hw = *hw_;
  // Step 11: the rings start empty (cp_resume and dma_resume set both pointers to 0).
  for (uint32_t i = 0; i < ring_count(); ++i) {
    rings_[i].memory.view().fill(0);
    if (!rings_[i].ring->restart_at(0)) [[unlikely]] return fail(StartStep::Rings);
  }
  // Step 12.
  if (!load_cp_microcode(hw, firmware_)) [[unlikely]] return fail(StartStep::Cp);
  CpRings cp;
  cp.ring_address[0] = gtt_address(kGttGfxRing);
  cp.ring_bytes[0] = kGfxRingBytes;
  cp.writeback_address = gtt_address(kGttWriteback);
  cp.writeback = true;
  engines_started_ = true;
  if (!cp_resume(hw, cp)) [[unlikely]] return fail(StartStep::Cp);
  if (!cp_start(hw, *rings_[0].ring)) [[unlikely]] return fail(StartStep::Cp);
  for (uint32_t i = 1; i < ring_count(); ++i) {
    DmaRingSetup dma;
    dma.engine = i - 1;
    dma.ring_address = gtt_address(rings_[i].gtt_offset);
    dma.ring_bytes = kRingBytes[i];
    dma.writeback_address = gtt_address(kGttWriteback);
    dma.writeback = true;
    if (!dma_resume(hw, dma)) [[unlikely]] return fail(StartStep::Dma);
  }
  return true;
}

bool AmdEvergreenDevice::ring_tests() {
  for (uint32_t i = 0; i < ring_count(); ++i) {
    amd_radeon::IAmdRadeonScratchTest& scratch =
        i == 0 ? static_cast<amd_radeon::IAmdRadeonScratchTest&>(*gfx_scratch_) : static_cast<amd_radeon::IAmdRadeonScratchTest&>(*dma_scratch_[i - 1]);
    if (amd_radeon::run_ring_test(*rings_[i].ring, scratch, *setup_.time) != amd_radeon::RingTestStatus::Passed) [[unlikely]] {
      return fail(StartStep::RingTests);
    }
    scheduler_->attach(ring_index(i), *rings_[i].ring, *rings_[i].fences);
    rings_[i].attached = true;
    if (amd_radeon::run_ib_test(*scheduler_, *ib_pool_, ring_index(i), scratch) != amd_radeon::RingTestStatus::Passed) [[unlikely]] {
      return fail(StartStep::RingTests);
    }
  }
  test_uvd();
  test_vce();
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 13.1 UVD.

void AmdEvergreenDevice::disable_uvd(amd_radeon::UvdStatus why) {
  uvd_status_ = why;
  halt_uvd();
  if (packets_) packets_->set_uvd_packets(nullptr);
}

void AmdEvergreenDevice::load_uvd_firmware() {
  uvd_firmware_ok_ = false;
  uvd_new_file_.clear();
  uvd_legacy_file_.clear();
  uvd_status_ = amd_radeon::UvdStatus::Unsupported;
  const amd_radeon::UvdFirmwareFiles files = amd_radeon::uvd_firmware_files(chip_.family());
  if (!files.legacy) [[unlikely]] return;
  if (files.new_format && !setup_.firmware->read(StringView(files.new_format), uvd_new_file_)) uvd_new_file_.clear();
  if (!setup_.firmware->read(StringView(files.legacy), uvd_legacy_file_)) uvd_legacy_file_.clear();
  uvd_firmware_ok_ = amd_radeon::select_uvd_firmware(chip_.family(), uvd_new_file_.view(), uvd_legacy_file_.view(), &uvd_firmware_);
}

void AmdEvergreenDevice::allocate_uvd() {
  using amd_radeon::UvdStatus;
  if (!uvd_firmware_ok_) {
    uvd_status_ = UvdStatus::Unsupported;
    return;
  }
  allocators::IAllocator& allocator = *setup_.allocator;
  uvd_ = UniquePointer<amd_radeon::AmdRadeonUvd>::make(allocator, *windows_, uvd_firmware_);
  if (!uvd_) [[unlikely]] return disable_uvd(UvdStatus::Failed);
  const uint64_t bytes = uvd_->buffer_bytes();
  if (bytes == 0) [[unlikely]] return disable_uvd(UvdStatus::BadFirmware);
  const Optional<uint64_t> address = vram_pool_.allocate(bytes, amd_radeon::kGpuPageBytes);
  if (!address) [[unlikely]] return disable_uvd(UvdStatus::BadBuffer);
  uvd_buffer_ = *address;
  ByteView cpu;
  if (!vram_pool_.cpu_view(uvd_buffer_, bytes, &cpu)) [[unlikely]] return disable_uvd(UvdStatus::BadBuffer);
  const UvdStatus buffer = uvd_->set_buffer(cpu, uvd_buffer_);
  if (buffer != UvdStatus::Ok) [[unlikely]] return disable_uvd(buffer);
  // The VCPU takes the ring base and the IB addresses as 32 bits, with bits 39:32 of the firmware buffer (UVD_LMI_EXT40_ADDR).
  const uint64_t ring_address = gtt_address(kGttUvdRing);
  if ((ring_address >> 32) != (uvd_buffer_ >> 32) || ((gtt_address(kGttIbPool) + amd_radeon::ib_pool::kBytes - 1) >> 32) != (uvd_buffer_ >> 32))
      [[unlikely]] {
    return disable_uvd(UvdStatus::BadBuffer);
  }
  // The ring (4 KiB in the GTT, 7.1 step 9) and its fence word inside the firmware buffer (RadeonKmsCore.md 10.3).
  Ring& ring = uvd_ring_;
  if (!ring.memory.allocate(allocator, kUvdRingBytes, 4096) || !reachable(ring.memory) || !map_gtt(ring.memory, kGttUvdRing)) [[unlikely]] {
    return disable_uvd(UvdStatus::BadRing);
  }
  ring.gtt_offset = kGttUvdRing;
  ring.pointers = UniquePointer<amd_radeon::IAmdRadeonRingHardware>::make_as<amd_radeon::AmdRadeonUvdRingHardware>(allocator, *windows_);
  if (!ring.pointers) [[unlikely]] return disable_uvd(UvdStatus::Failed);
  ring.ring = UniquePointer<amd_radeon::AmdRadeonRing>::make(allocator, *ring.pointers);
  if (!ring.ring || !ring.ring->init(ring.memory.view().cast<uint32_t>(), amd_radeon::uvd_packet::kNop, kUvdRingAlignWords)) [[unlikely]] {
    return disable_uvd(UvdStatus::BadRing);
  }
  const uint64_t fence_offset = (uvd_firmware_.image.size() + 7) & ~uint64_t{7};
  if (fence_offset + 4 > bytes) [[unlikely]] return disable_uvd(UvdStatus::BadBuffer);
  ring.source = UniquePointer<AmdEvergreenFenceSource>::make(allocator, *ring.ring, *ring.pointers, *setup_.time, cpu.cast<uint32_t>(),
                                                             static_cast<uint32_t>(fence_offset));
  if (!ring.source) [[unlikely]] return disable_uvd(UvdStatus::Failed);
  ring.fences = UniquePointer<amd_radeon::AmdRadeonFenceRing>::make(allocator, *ring.source);
  uvd_packets_ = UniquePointer<amd_radeon::AmdRadeonUvdPackets>::make(allocator, uvd_packet_form(chip_), uvd_buffer_ + fence_offset);
  if (!ring.fences || !uvd_packets_) [[unlikely]] return disable_uvd(UvdStatus::Failed);
  // Clocks: the UPLL on the discrete chips, the ATOM engine-PLL dividers on the IGPs.
  if (chip_.igp()) {
    IAmdEvergreenEnginePll* pll = setup_.platform->engine_pll();
    if (!pll) [[unlikely]] return disable_uvd(UvdStatus::ClockFailed);
    uvd_clocks_ = UniquePointer<amd_radeon::IAmdRadeonUvdClocks>::make_as<AmdEvergreenIgpUvdClocks>(allocator, *hw_, *pll);
  } else {
    uvd_clocks_ = UniquePointer<amd_radeon::IAmdRadeonUvdClocks>::make_as<AmdEvergreenUpll>(allocator, *hw_, clocks_.reference_10khz);
  }
  if (!uvd_clocks_) [[unlikely]] return disable_uvd(UvdStatus::Failed);
  irq_common_->get(amd_radeon::irq_ring(RingIndex::Uvd));
  uvd_status_ = UvdStatus::Ok;
}

void AmdEvergreenDevice::start_uvd() {
  if (!uvd_ || uvd_status_ != amd_radeon::UvdStatus::Ok) return;
  packets_->set_uvd_packets(uvd_packets_.get());
  const amd_radeon::UvdStatus status = uvd_->bring_up(*uvd_ring_.ring, gtt_address(kGttUvdRing), *uvd_clocks_);
  if (status != amd_radeon::UvdStatus::Ok) [[unlikely]] return disable_uvd(status);
  uvd_started_ = true;
}

void AmdEvergreenDevice::test_uvd() {
  if (!uvd_started_) return;
  scheduler_->attach(RingIndex::Uvd, *uvd_ring_.ring, *uvd_ring_.fences);
  uvd_ring_.attached = true;
  const amd_radeon::UvdStatus status = uvd_->ib_test(*scheduler_, *ib_pool_, *uvd_clocks_);
  if (status != amd_radeon::UvdStatus::Ok) [[unlikely]] return disable_uvd(status);
  uvd_ready_ = true;
}

void AmdEvergreenDevice::halt_uvd() {
  uvd_ready_ = false;
  if (uvd_ring_.attached) scheduler_->detach(RingIndex::Uvd);
  uvd_ring_.attached = false;
  if (uvd_started_) {
    uvd_->stop();
    uvd_started_ = false;
  }
  if (uvd_ring_.fences && uvd_ring_.fences->last_complete() != uvd_ring_.fences->last_emitted()) uvd_ring_.fences->force_complete_failed();
}

void AmdEvergreenDevice::release_uvd() {
  halt_uvd();
  if (packets_) packets_->set_uvd_packets(nullptr);
  uvd_clocks_.reset();
  uvd_packets_.reset();
  uvd_ring_.fences.reset();
  uvd_ring_.source.reset();
  uvd_ring_.ring.reset();
  uvd_ring_.pointers.reset();
  uvd_ring_.memory.release();
  uvd_.reset();
  if (uvd_buffer_ != 0) (void)vram_pool_.release(uvd_buffer_);
  uvd_buffer_ = 0;
  uvd_firmware_ok_ = false;
  uvd_firmware_ = amd_radeon::UvdFirmware();
  uvd_new_file_.clear();
  uvd_legacy_file_.clear();
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 13.2 VCE (Aruba).

void AmdEvergreenDevice::disable_vce(VceState why) {
  vce_status_ = why;
  halt_vce();
}

void AmdEvergreenDevice::load_vce_firmware() {
  vce_firmware_ok_ = false;
  vce_file_.clear();
  vce_status_ = VceState::Unsupported;
  if (!chip_.has_vce()) return;
  const char* name = amd_radeon::vce_firmware_file(chip_.family());
  if (name == nullptr || !setup_.firmware->read(StringView(name), vce_file_)) {
    vce_file_.clear();
    return;
  }
  vce_firmware_ok_ = true;
}

void AmdEvergreenDevice::allocate_vce() {
  if (!vce_firmware_ok_) {
    vce_status_ = VceState::Unsupported;
    return;
  }
  allocators::IAllocator& allocator = *setup_.allocator;
  vce_ = UniquePointer<AmdEvergreenVce>::make(allocator, allocator, *windows_, *setup_.time, vce_file_.view());
  if (!vce_ || !vce_->valid()) [[unlikely]] return disable_vce(VceState::Failed);
  const uint64_t bytes = vce_->buffer_bytes();
  if (bytes == 0) [[unlikely]] return disable_vce(VceState::Unsupported);
  // The firmware buffer: pinned VRAM, page aligned (RadeonKmsCore.md 13.2).
  const Optional<uint64_t> address = vram_pool_.allocate(bytes, amd_radeon::kGpuPageBytes);
  if (!address) [[unlikely]] return disable_vce(VceState::BadBuffer);
  vce_buffer_ = *address;
  ByteView cpu;
  if (!vram_pool_.cpu_view(vce_buffer_, bytes, &cpu)) [[unlikely]] return disable_vce(VceState::BadBuffer);
  const VceState buffer = vce_->set_buffer(cpu, vce_buffer_);
  if (buffer != VceState::Ok) [[unlikely]] return disable_vce(buffer);
  // Two 4 KiB rings in the GTT after the UVD ring (10.1), fences in the write-back page's VCE slots.
  for (uint32_t n = 0; n < AmdEvergreenVce::kRings; ++n) {
    driver::DmaBuffer& memory = vce_ring_memory_[n];
    const uint64_t gtt = n == 0 ? kGttVce1Ring : kGttVce2Ring;
    if (!memory.allocate(allocator, kVceRingBytes, 4096) || !reachable(memory) || !map_gtt(memory, gtt)) [[unlikely]] {
      return disable_vce(VceState::Failed);
    }
    const VceState ring = vce_->create_ring(n, memory.view().cast<uint32_t>(), gtt_address(gtt), writeback_.view().cast<uint32_t>(),
                                            gtt_address(kGttWriteback));
    if (ring != VceState::Ok) [[unlikely]] return disable_vce(ring);
  }
  vce_status_ = VceState::Ok;
}

void AmdEvergreenDevice::start_vce() {
  if (!vce_ || vce_status_ != VceState::Ok) return;
  // The encode clock first (13.2: ECCLK through the ATOM engine-PLL divider computation; EVCLK is not programmed on Aruba).
  IAmdEvergreenEnginePll* pll = setup_.platform->engine_pll();
  if (pll == nullptr || !set_vce_clocks(*hw_, *pll, AmdEvergreenVce::kEncodeEvclk, AmdEvergreenVce::kEncodeEcclk)) [[unlikely]] {
    return disable_vce(VceState::Failed);
  }
  for (driver::DmaBuffer& memory : vce_ring_memory_) memory.view().fill(0);
  const VceState status = vce_->start(*packets_);
  if (status != VceState::Ok) [[unlikely]] return disable_vce(status);
}

void AmdEvergreenDevice::test_vce() {
  if (!vce_ || !vce_->started()) return;
  const VceState status = vce_->test(*scheduler_, *ib_pool_);
  if (status != VceState::Ok) [[unlikely]] return disable_vce(status);
  vce_ready_ = true;
  if (tn_pm_) tn_pm_->attach_vce(static_cast<IAmdEvergreenVceClockControl*>(this));
}

void AmdEvergreenDevice::halt_vce() {
  if (tn_pm_) tn_pm_->attach_vce(nullptr);
  vce_ready_ = false;
  if (vce_) vce_->halt(scheduler_.get(), packets_.get());
}

void AmdEvergreenDevice::release_vce() {
  halt_vce();
  vce_.reset();
  for (driver::DmaBuffer& memory : vce_ring_memory_) memory.release();
  if (vce_buffer_ != 0) (void)vram_pool_.release(vce_buffer_);
  vce_buffer_ = 0;
  vce_firmware_ok_ = false;
  vce_file_.clear();
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 15.8.

void AmdEvergreenDevice::wait_idle() {
  if (vce_) vce_->wait_fences(kSuspendWaitUs);
  for (uint32_t i = 0; i <= ring_count(); ++i) {
    Ring& ring = i < ring_count() ? rings_[i] : uvd_ring_;
    if (!ring.attached || !ring.fences) continue;
    const uint64_t last = ring.fences->last_emitted();
    if (last != 0) (void)ring.fences->wait(last, kSuspendWaitUs);
  }
}

void AmdEvergreenDevice::halt_engines() {
  if (!hw_) return;
  AmdEvergreenHardware& hw = *hw_;
  // 15.8 step 1: power-management suspend (DPM disabled; the profile method keeps no chip state), audio teardown (the pin disabled).
  if (cy_pm_) cy_pm_->disable();
  if (sumo_pm_) sumo_pm_->disable();
  if (ni_pm_) ni_pm_->disable();
  if (tn_pm_) tn_pm_->disable();
  if (audio_) (void)audio_->init();
  // 15.8 step 2 (the common UVD suspend saves nothing: the kernel holds no decode sessions).
  halt_uvd();
  halt_vce();
  for (uint32_t i = 0; i < 3; ++i) {
    if (rings_[i].attached) scheduler_->detach(ring_index(i));
    rings_[i].attached = false;
  }
  // Cayman path: the VM manager first (its IDs belong to the rings that stop now).
  if (vm_ids_) vm_ids_->reset();
  if (engines_started_) {
    // Step 3: CP halted, scratch write-back masked. Step 4: the DMA engines stopped.
    hw.mmio.write32(eg::kCpMeCntl, eg::kCpMeCntl_CpMeHalt.mask() | eg::kCpMeCntl_CpPfpHalt.mask());
    hw.mmio.write32(eg::kScratchUmsk, 0);
    dma_stop(hw);
    engines_started_ = false;
  }
  if (ih_started_ || rlc_started_) {
    // Step 5.
    ih_disable(hw);
    hw.time.delay_us(defs::kIhStopWaitUs);
    (void)acknowledge_display(hw);
    if (irq_common_) irq_common_->uninstall();
    if (irq_hw_) irq_hw_->clear_all();
    stop_rlc(hw);
    ih_started_ = rlc_started_ = false;
  }
  // Step 6 is the write-back flag (nothing to write). Step 7.
  if (gart_enabled_) {
    gart_->disable();
    gart_enabled_ = false;
  }
  // Fences that can no longer complete wake their waiters as failed.
  for (Ring& ring : rings_) {
    if (ring.fences && ring.fences->last_complete() != ring.fences->last_emitted()) ring.fences->force_complete_failed();
  }
}

void AmdEvergreenDevice::detach_line() {
  if (line_attached_) {
    setup_.interrupts->detach(setup_.interrupt_line, &AmdEvergreenIh::on_interrupt_entry, ih_.get());
    line_attached_ = false;
  }
  work_.stop();
}

void AmdEvergreenDevice::release() {
  info_.reset();
  audio_.reset();
  release_uvd();
  release_vce();
  ih_.reset();
  irq_common_.reset();
  irq_hw_.reset();
  for (UniquePointer<AmdEvergreenDmaScratch>& s : dma_scratch_) s.reset();
  gfx_scratch_.reset();
  scheduler_.reset();
  vm_ids_.reset();
  ib_pool_.reset();
  packets_.reset();
  for (Ring& ring : rings_) {
    ring.fences.reset();
    ring.source.reset();
    ring.ring.reset();
    ring.pointers.reset();
    ring.memory.release();
    ring.attached = false;
  }
  rlc_buffers_.release();
  gart_common_.reset();
  gart_table_.reset();
  gart_.reset();
  writeback_.release();
  ih_memory_.release();
  ib_memory_.release();
  dummy_page_.release();
  if (layout_.gart_table != 0) (void)vram_pool_.release(layout_.gart_table);
  if (layout_.vram_scratch != 0) (void)vram_pool_.release(layout_.vram_scratch);
  layout_.gart_table = layout_.vram_scratch = 0;
  firmware_.release();
}

bool AmdEvergreenDevice::suspend() {
  if (!running_ || suspended_) [[unlikely]] return false;
  wait_idle();
  // 15.8 step 1: DPM disabled (the profile method keeps no state on the chip to save; resume programs it again); audio (step 1),
  // UVD (step 2) and steps 3-7.
  halt_engines();
  suspended_ = true;
  return true;
}

bool AmdEvergreenDevice::resume() {
  if (!running_ || !suspended_) [[unlikely]] return false;
  AmdEvergreenHardware& hw = *hw_;
  suspended_ = false;
  // The Evergreen path tries a reset first (the 15.3 policy: soft only unless the hard-reset option is set).
  if (!chip_.cayman_path() && setup_.pci) {
    ResetOptions options;
    options.hard_reset_option = setup_.hard_reset_option;
    options.vram_start = layout_.address.vram_start;
    ResetReport report;
    const bool ok = asic_reset(hw, *setup_.pci, options, &report);
    if (report.soft_reset || report.pci_reset) ++resets_;
    if (!ok) [[unlikely]] return fail(StartStep::Reset);
  }
  // ASIC_Init unconditionally, then the golden registers, then DPM resumed (enabled again with the boot state) before the start-up; the
  // profile method's resume (the Barts .. Cayman defaults, then the profile) and the DPM late enable once the rings run again.
  if (!setup_.platform->asic_init()) [[unlikely]] return fail(StartStep::Post);
  (void)apply_golden_registers(hw.mmio, chip_);
  if (cy_pm_) {
    cy_pm_status_ = cy_pm_->resume(firmware_);
    if (cy_pm_status_ != CyPmStatus::Ok) [[unlikely]] {
      // As at start: a DPM that does not come back leaves the profile method in charge.
      if (const PowerStateTable* table = cy_pm_->table()) setup_profile(*table);
      cy_pm_.reset();
    }
  }
  if (sumo_pm_) {
    sumo_pm_status_ = sumo_pm_->resume();
    if (sumo_pm_status_ != SumoPmStatus::Ok) [[unlikely]] {
      if (const PowerStateTable* table = sumo_pm_->table()) setup_profile(*table);
      sumo_pm_.reset();
    }
  }
  if (ni_pm_) {
    ni_pm_status_ = ni_pm_->resume(firmware_);
    if (ni_pm_status_ != NiPmStatus::Ok) [[unlikely]] {
      if (const PowerStateTable* table = ni_pm_->table()) setup_profile(*table);
      ni_pm_.reset();
    }
  }
  if (tn_pm_) {
    tn_pm_status_ = tn_pm_->resume();
    if (tn_pm_status_ != TnPmStatus::Ok) [[unlikely]] {
      if (const PowerStateTable* table = tn_pm_->table()) setup_profile(*table);
      tn_pm_.reset();
    }
  }
  if (!startup()) [[unlikely]] return false;
  if (!ring_tests()) [[unlikely]] return false;
  if (cy_pm_ || sumo_pm_ || ni_pm_ || tn_pm_) {
    pm_after_rings();
  } else if (pm_ && pm_->ready()) {
    if ((enabled_crtcs() & ~active_crtc_mask()) == 0) {
      pm_last_ = pm_->resume();
      pm_deferred_ = false;
    } else {
      pm_deferred_ = true;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 15.7 power management: the Cypress DPM on Cedar .. Hemlock (with the BTC additions on Barts, Turks and Caicos), the Sumo DPM on Palm,
// Sumo and Sumo2, the NI DPM on Cayman and the Trinity DPM on Aruba when it is selected and starts, the profile method otherwise (as the
// reference driver does when DPM fails).

void AmdEvergreenDevice::setup_pm() {
  pm_.reset();
  cy_pm_.reset();
  cy_pm_status_ = CyPmStatus::NotEnabled;
  dpm_last_ = CyPmStatus::Unchanged;
  sumo_pm_.reset();
  sumo_pm_status_ = SumoPmStatus::NotEnabled;
  sumo_last_ = SumoPmStatus::Unchanged;
  ni_pm_.reset();
  ni_pm_status_ = NiPmStatus::NotEnabled;
  ni_last_ = NiPmStatus::Unchanged;
  tn_pm_.reset();
  tn_pm_status_ = TnPmStatus::NotEnabled;
  tn_last_ = TnPmStatus::Unchanged;
  pm_deferred_ = false;
  pm_init_ = PmInitStatus::NoProfiles;
  amd_radeon::IAmdRadeonAtomRunner* runner = setup_.platform->atom_runner();
  const ConstByteView image_bytes = setup_.platform->bios_image();
  if (!runner || image_bytes.size() == 0) return;   // no interpreter on this architecture (R1): the VBIOS clocks stay
  amd_atom::AmdAtomImage image;
  if (image.open(image_bytes) != amd_atom::AtomError::None) [[unlikely]] return;
  // The table is large (32 states of 8 modes): it is read into the heap, not onto the kernel stack, and the controllers keep a copy.
  UniquePointer<PowerStateTable> table = UniquePointer<PowerStateTable>::make(*setup_.allocator);
  if (!table) [[unlikely]] return;
  PowerDefaults defaults;
  defaults.sclk_10khz = clocks_.default_sclk_10khz;
  defaults.mclk_10khz = clocks_.default_mclk_10khz;
  PmSelectionInput input;
  input.rlc_firmware = firmware_.has(FirmwareImage::Rlc);
  input.smc_firmware = firmware_.has(FirmwareImage::Smc);
  input.subsystem_vendor = setup_.subsystem_vendor;
  input.subsystem_device = setup_.subsystem_device;
  input.option = setup_.dpm_option;
  pm_selection_ = select_pm_method(chip_, input);
  power_source_ = read_power_states(image, chip_, defaults, table.get());
  // The BTC DPM (15.7.1) is the Cypress DPM with the BTC additions (AmdEvergreenBtcDpm), run by the same controller.
  if (pm_selection_.dpm_selected && (pm_selection_.dpm == DpmImplementation::Cypress || pm_selection_.dpm == DpmImplementation::Btc)) {
    cy_pm_ = UniquePointer<AmdEvergreenCypressPm>::make(*setup_.allocator, *setup_.allocator, *hw_, *runner,
                                                       static_cast<IAmdEvergreenCypressPmEnvironment&>(*this));
    cy_pm_status_ = cy_pm_ ? cy_pm_->init(image_bytes, *table, firmware_) : CyPmStatus::NoMemory;
    if (cy_pm_status_ == CyPmStatus::Ok) return;
    cy_pm_.reset();   // RadeonKmsCore.md 15.2: a DPM that does not start leaves the profile method in charge
  }
  if (pm_selection_.dpm_selected && pm_selection_.dpm == DpmImplementation::Sumo) {
    IAmdEvergreenEnginePll* pll = setup_.platform->engine_pll();
    if (pll) {
      sumo_pm_ = UniquePointer<AmdEvergreenSumoPm>::make(*setup_.allocator, *setup_.allocator, *hw_, *pll,
                                                         static_cast<IAmdEvergreenCypressPmEnvironment&>(*this));
      sumo_pm_status_ = sumo_pm_ ? sumo_pm_->init(image_bytes, *table, clocks_.reference_10khz) : SumoPmStatus::NoMemory;
      if (sumo_pm_status_ == SumoPmStatus::Ok) return;
      sumo_pm_.reset();
    } else {
      sumo_pm_status_ = SumoPmStatus::SetupFailed;   // no engine PLL on this platform: no dividers for the levels
    }
  }
  if (pm_selection_.dpm_selected && pm_selection_.dpm == DpmImplementation::Ni) {
    ni_pm_ = UniquePointer<AmdEvergreenCaymanPm>::make(*setup_.allocator, *setup_.allocator, *hw_, *runner,
                                                       static_cast<IAmdEvergreenCypressPmEnvironment&>(*this));
    ni_pm_status_ = ni_pm_ ? ni_pm_->init(image_bytes, *table, firmware_) : NiPmStatus::NoMemory;
    if (ni_pm_status_ == NiPmStatus::Ok) return;
    ni_pm_.reset();
  }
  if (pm_selection_.dpm_selected && pm_selection_.dpm == DpmImplementation::Trinity) {
    IAmdEvergreenEnginePll* pll = setup_.platform->engine_pll();
    if (pll) {
      tn_pm_ = UniquePointer<AmdEvergreenTrinityPm>::make(*setup_.allocator, *setup_.allocator, *hw_, *pll,
                                                          static_cast<IAmdEvergreenCypressPmEnvironment&>(*this));
      tn_pm_status_ = tn_pm_ ? tn_pm_->init(image_bytes, *table, clocks_.reference_10khz, setup_.subsystem_vendor) : TnPmStatus::NoMemory;
      if (tn_pm_status_ == TnPmStatus::Ok) return;
      tn_pm_.reset();
    } else {
      tn_pm_status_ = TnPmStatus::SetupFailed;   // no engine PLL on this platform: no dividers for the levels
    }
  }
  setup_profile(*table);
}

void AmdEvergreenDevice::setup_profile(const PowerStateTable& table) {
  pm_.reset();
  pm_init_ = PmInitStatus::NoProfiles;
  amd_radeon::IAmdRadeonAtomRunner* runner = setup_.platform->atom_runner();
  if (!runner) [[unlikely]] return;
  pm_ = UniquePointer<AmdEvergreenPm>::make(*setup_.allocator, *hw_, *runner, static_cast<IAmdEvergreenPmEnvironment&>(*this));
  if (!pm_) [[unlikely]] return;
  pm_init_ = pm_->init(pm_selection_, table, firmware_.has(FirmwareImage::Mc));
  if (!pm_->ready()) [[unlikely]] pm_.reset();
}

void AmdEvergreenDevice::pm_after_rings() {
  if (tn_pm_) {
    tn_pm_status_ = tn_pm_->late_enable();
    (void)trinity_apply();   // the gating and the thermal range are optional; the state choice runs either way
    return;
  }
  if (ni_pm_) {
    ni_pm_status_ = ni_pm_->late_enable();
    (void)cayman_apply();   // the thermal interrupt is optional; the state choice runs either way
    return;
  }
  if (sumo_pm_) {
    sumo_pm_status_ = sumo_pm_->late_enable();
    (void)sumo_apply();
    return;
  }
  if (!cy_pm_) {
    (void)pm_apply();
    return;
  }
  cy_pm_status_ = cy_pm_->late_enable();
  (void)dpm_apply();   // the thermal interrupt is optional; the state choice runs either way
}

uint32_t AmdEvergreenDevice::enabled_crtcs() {
  const uint32_t bit = egd::kEvergreenCrtcControl_EvergreenCrtcMasterEn.mask();
  uint32_t mask = 0;
  for (uint32_t crtc = 0; crtc < chip_.crtc_count(); ++crtc) {
    mask |= (hw_->mmio.read32(egd::kEvergreenCrtcControl + crtc_offset(crtc)) & bit) != 0 ? 1u << crtc : 0;
  }
  return mask;
}

amd_radeon::PmChangeStatus AmdEvergreenDevice::pm_apply() {
  if (!running_ && failed_ != StartStep::None) [[unlikely]] return amd_radeon::PmChangeStatus::Unchanged;
  if (cy_pm_) {
    (void)dpm_apply();
    return amd_radeon::PmChangeStatus::Unchanged;
  }
  if (sumo_pm_) {
    (void)sumo_apply();
    return amd_radeon::PmChangeStatus::Unchanged;
  }
  if (ni_pm_) {
    (void)cayman_apply();
    return amd_radeon::PmChangeStatus::Unchanged;
  }
  if (tn_pm_) {
    (void)trinity_apply();
    return amd_radeon::PmChangeStatus::Unchanged;
  }
  if (!pm_ || suspended_) return amd_radeon::PmChangeStatus::Unchanged;
  // A CRTC the firmware lit (the boot console) and the display layer does not drive runs a mode whose watermarks this driver cannot
  // compute: a clock change under it could starve the scan-out, so the change waits.
  if ((enabled_crtcs() & ~active_crtc_mask()) != 0) {
    pm_deferred_ = true;
    return amd_radeon::PmChangeStatus::Unchanged;
  }
  pm_deferred_ = false;
  pm_last_ = pm_->apply();
  return pm_last_;
}

CyPmStatus AmdEvergreenDevice::dpm_apply() {
  if (!running_ && failed_ != StartStep::None) [[unlikely]] return CyPmStatus::NotEnabled;
  if (!cy_pm_ || suspended_) return CyPmStatus::NotEnabled;
  // As the profile change: a state change under a CRTC the firmware lit and this driver does not drive could starve its scan-out.
  if ((enabled_crtcs() & ~active_crtc_mask()) != 0) {
    pm_deferred_ = true;
    return CyPmStatus::Unchanged;
  }
  pm_deferred_ = false;
  dpm_last_ = cy_pm_->apply();
  return dpm_last_;
}

SumoPmStatus AmdEvergreenDevice::sumo_apply() {
  if (!running_ && failed_ != StartStep::None) [[unlikely]] return SumoPmStatus::NotEnabled;
  if (!sumo_pm_ || suspended_) return SumoPmStatus::NotEnabled;
  if ((enabled_crtcs() & ~active_crtc_mask()) != 0) {
    pm_deferred_ = true;
    return SumoPmStatus::Unchanged;
  }
  pm_deferred_ = false;
  sumo_last_ = sumo_pm_->apply();
  return sumo_last_;
}

NiPmStatus AmdEvergreenDevice::cayman_apply() {
  if (!running_ && failed_ != StartStep::None) [[unlikely]] return NiPmStatus::NotEnabled;
  if (!ni_pm_ || suspended_) return NiPmStatus::NotEnabled;
  if ((enabled_crtcs() & ~active_crtc_mask()) != 0) {
    pm_deferred_ = true;
    return NiPmStatus::Unchanged;
  }
  pm_deferred_ = false;
  ni_last_ = ni_pm_->apply();
  return ni_last_;
}

TnPmStatus AmdEvergreenDevice::trinity_apply() {
  if (!running_ && failed_ != StartStep::None) [[unlikely]] return TnPmStatus::NotEnabled;
  if (!tn_pm_ || suspended_) return TnPmStatus::NotEnabled;
  if ((enabled_crtcs() & ~active_crtc_mask()) != 0) {
    pm_deferred_ = true;
    return TnPmStatus::Unchanged;
  }
  pm_deferred_ = false;
  tn_last_ = tn_pm_->apply();
  return tn_last_;
}

TnPmStatus AmdEvergreenDevice::trinity_set_vce_active(bool active) {
  if (!tn_pm_ || suspended_) return TnPmStatus::NotEnabled;
  tn_last_ = tn_pm_->set_vce_active(active);
  return tn_last_;
}

void AmdEvergreenDevice::vce_mgcg(bool enable) {
  if (vce_) vce_->set_mgcg(enable);
}

bool AmdEvergreenDevice::vce_clocks(uint32_t evclk_10khz, uint32_t ecclk_10khz) {
  IAmdEvergreenEnginePll* pll = setup_.platform->engine_pll();
  return pll != nullptr && set_vce_clocks(*hw_, *pll, evclk_10khz, ecclk_10khz);
}

void AmdEvergreenDevice::dpm_bandwidth_update(const WatermarkClocks& high, const WatermarkClocks& low) {
  if (display_) {
    display_->set_clocks(high, low);
    return;
  }
  // No display layer: no CRTC is enabled (dpm_apply waits otherwise), so every CRTC gets the disabled watermarks of 12.5.
  WatermarkMode modes[BandwidthReport::kMaxCrtcs];
  BandwidthReport report;
  (void)amd_evergreen::bandwidth_update(*hw_, ArrayView<const WatermarkMode>(modes, chip_.crtc_count()), high, low, false, &report);
}

bool AmdEvergreenDevice::wait_rings_idle() {
  // RadeonKmsCore.md 15.2 step 1: every ring's last fence signalled.
  bool idle = true;
  for (uint32_t i = 0; i <= ring_count(); ++i) {
    Ring& ring = i < ring_count() ? rings_[i] : uvd_ring_;
    if (!ring.attached || !ring.fences) continue;
    const uint64_t last = ring.fences->last_emitted();
    if (last != 0 && ring.fences->wait(last, kSuspendWaitUs) != amd_radeon::FenceWait::Done) [[unlikely]] idle = false;
  }
  return idle;
}

void AmdEvergreenDevice::set_display(AmdEvergreenKms* kms) { display_ = kms; }

void AmdEvergreenDevice::display_clocks(WatermarkClocks* high, WatermarkClocks* low) {
  if (cy_pm_) {
    cy_pm_->watermark_clocks(high, low);   // the running state's high and low levels
    return;
  }
  if (sumo_pm_) {
    sumo_pm_->watermark_clocks(high, low);
    return;
  }
  if (ni_pm_) {
    ni_pm_->watermark_clocks(high, low);
    return;
  }
  if (tn_pm_) {
    tn_pm_->watermark_clocks(high, low);
    return;
  }
  WatermarkClocks now;
  now.sclk_khz = current_sclk_10khz() * 10;
  now.mclk_khz = current_mclk_10khz() * 10;
  *high = now;
  *low = now;
}

void AmdEvergreenDevice::bandwidth_update(const WatermarkClocks& clocks) {
  // The display layer's CRTCs get the watermarks of their modes at the new clocks.
  if (display_) {
    display_->set_clocks(clocks, clocks);
    return;
  }
  // Without one no CRTC is enabled here (pm_apply waits otherwise): every CRTC gets the disabled watermarks of 12.5.
  WatermarkMode modes[BandwidthReport::kMaxCrtcs];
  BandwidthReport report;
  (void)amd_evergreen::bandwidth_update(*hw_, ArrayView<const WatermarkMode>(modes, chip_.crtc_count()), clocks, clocks, false, &report);
}

uint32_t AmdEvergreenDevice::current_sclk_10khz() {
  if (cy_pm_) {
    uint32_t sclk = 0, mclk = 0;
    cy_pm_->current_clocks(&sclk, &mclk);
    return sclk;
  }
  if (sumo_pm_) return sumo_pm_->current_sclk();
  if (tn_pm_) return tn_pm_->current_sclk();
  if (ni_pm_) {
    uint32_t sclk = 0, mclk = 0;
    ni_pm_->current_clocks(&sclk, &mclk);
    return sclk;
  }
  return pm_ ? pm_->current().engine : clocks_.default_sclk_10khz;
}

uint32_t AmdEvergreenDevice::current_mclk_10khz() {
  if (cy_pm_) {
    uint32_t sclk = 0, mclk = 0;
    cy_pm_->current_clocks(&sclk, &mclk);
    return mclk;
  }
  if (ni_pm_) {
    uint32_t sclk = 0, mclk = 0;
    ni_pm_->current_clocks(&sclk, &mclk);
    return mclk;
  }
  return pm_ ? pm_->current().memory : clocks_.default_mclk_10khz;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The thread half and the reported values.

void AmdEvergreenDevice::poll() {
  if (ih_) (void)ih_->take_rings();   // every ring is processed below anyway
  for (Ring& ring : rings_) {
    if (ring.fences) (void)ring.fences->process();
  }
  if (uvd_ring_.fences) (void)uvd_ring_.fences->process();
  if (vce_) vce_->process_fences();
  if (irq_common_) (void)irq_common_->pump();
}

int32_t AmdEvergreenDevice::temperature_millicelsius() { return hw_ ? read_temperature_millicelsius(*hw_) : 0; }

bool AmdEvergreenDevice::temperature(int32_t* millicelsius) {
  if (!hw_) [[unlikely]] return false;
  *millicelsius = read_temperature_millicelsius(*hw_);
  return true;
}

uint64_t AmdEvergreenDevice::gpu_clock_counter() {
  driver::IRegisterSpace& mmio = hw_->mmio;
  mmio.write32(defs::kRlcCaptureGpuClockCount, 1);
  const uint64_t low = mmio.read32(defs::kRlcGpuClockCountLsb);
  const uint64_t high = mmio.read32(defs::kRlcGpuClockCountMsb);
  return low | (high << 32);
}

bool AmdEvergreenDevice::ring_ready(RingIndex ring) {
  if (!running_ || suspended_ || !scheduler_) return false;
  return scheduler_->ready(ring);
}

bool AmdEvergreenDevice::crtc_from_object(uint32_t object_id, uint32_t* index) {
  // No CRTC objects exist: the display is not driven by this unit yet (status file, H5).
  (void)object_id;
  (void)index;
  return false;
}

uint32_t AmdEvergreenDevice::read_register(uint32_t offset) {
  if (!read_register_allowed(chip_, offset)) [[unlikely]] return 0;
  return hw_->mmio.read32(offset);
}

amd_radeon::AmdRadeonInfoFacts AmdEvergreenDevice::info_facts() const {
  amd_radeon::AmdRadeonInfoFacts facts;
  const ChipConfig& config = chip_.config();
  facts.tile_config = topology_.tile_config;
  facts.backend_map = topology_.backend_map;
  facts.max_tile_pipes = config.max_tile_pipes;
  facts.max_pipes = config.max_pipes;
  facts.active_cus = topology_.active_simds;
  if (chip_.cayman_path()) {
    facts.max_backends_per_se = config.backends;
    facts.max_shader_engines = config.shader_engines;
  } else {
    facts.max_backends = config.backends;
    facts.evergreen_num_ses = config.shader_engines ? config.shader_engines : 1;
  }
  facts.reference_clock_10khz = clocks_.reference_10khz;
  facts.max_sclk_10khz = clocks_.default_sclk_10khz;
  return facts;
}

}  // namespace hardware::amd_evergreen
