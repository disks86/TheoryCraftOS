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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Asic.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"

namespace hardware::amd_r600 {

using amd_radeon::RingIndex;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kGttFlags = amd_radeon::gart_flag::kValid | amd_radeon::gart_flag::kReadable | amd_radeon::gart_flag::kWritable |
                               amd_radeon::gart_flag::kSnooped;

// The words of a DMA buffer. Safe: the buffer is at least 4 KiB aligned (allocate() asks for that), so the cast to uint32_t is aligned,
// and the view lives as long as the buffer, which the ASIC keeps until fini().
ArrayView<uint32_t> words_of(const driver::DmaBuffer& buffer) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(buffer.view().data()), buffer.size() / 4);
}

constexpr uint32_t ring_bit(RingIndex ring) { return 1u << static_cast<uint32_t>(ring); }

bool engines_hung(const AmdR600ResetMask& mask) { return mask.gfx || mask.cp || mask.dma || mask.grbm; }

}  // namespace

const char* asic_status_name(AmdR600AsicStatus status) {
  switch (status) {
    case AmdR600AsicStatus::Ok: return "ok";
    case AmdR600AsicStatus::NotPosted: return "card not posted";
    case AmdR600AsicStatus::DeviceLost: return "device lost";
    case AmdR600AsicStatus::NoMemory: return "no video memory";
    case AmdR600AsicStatus::NoGttRoom: return "no room for the GTT";
    case AmdR600AsicStatus::OutOfMemory: return "out of memory";
    case AmdR600AsicStatus::NoFirmware: return "microcode missing";
    case AmdR600AsicStatus::BadFirmware: return "microcode of the wrong size";
    case AmdR600AsicStatus::GartFailed: return "GART failed";
    case AmdR600AsicStatus::RingFailed: return "ring did not start";
    case AmdR600AsicStatus::RingTestFailed: return "ring test failed";
    case AmdR600AsicStatus::IbTestFailed: return "IB test failed";
    case AmdR600AsicStatus::IrqFailed: return "interrupt ring failed";
    case AmdR600AsicStatus::NotRunning: return "not running";
    case AmdR600AsicStatus::StillHung: return "still hung after reset";
  }
  return "unknown";
}

const char* asic_step_name(AmdR600AsicStep step) {
  static constexpr const char* kNames[] = {"none",   "post",      "golden registers", "memory configuration", "address map",
                                           "microcode", "allocation", "PCIe gen 2",   "memory controller",   "GART",
                                           "engine defaults", "write-back", "interrupts", "RLC",            "GFX ring",
                                           "GFX ring test", "DMA ring", "DMA ring test", "IB pool",           "GFX IB test",
                                           "DMA IB test", "done"};
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<uint32_t>(AmdR600AsicStep::Done) + 1);
  const uint32_t index = static_cast<uint32_t>(step);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

void AmdR600Asic::Sink::fence(RingIndex ring) { __atomic_fetch_or(&asic_.pending_fences_, ring_bit(ring), __ATOMIC_ACQ_REL); }

AmdR600Asic::AmdR600Asic(AmdR600Mmio& mmio, allocators::IAllocator& allocator, const AmdR600AsicConfig& config)
    : mmio_(mmio),
      allocator_(allocator),
      config_(config),
      microcode_(allocator),
      gart_(mmio, allocator),
      irq_(mmio, writeback_),
      sink_(*this),
      events_(config.events, config.audio),
      radeon_irq_(irq_, events_),
      gfx_(mmio, writeback_),
      dma_(mmio, writeback_),
      packets_(mmio.chip(), writeback_),
      gfx_source_(mmio, gfx_, writeback_),
      dma_source_(dma_, writeback_),
      gfx_fences_(gfx_source_),
      dma_fences_(dma_source_),
      pool_(allocator),
      scheduler_(mmio.chip().radeon(), packets_, pool_, nullptr),
      gfx_scratch_(mmio),
      dma_scratch_(writeback_) {}

AmdR600Asic::~AmdR600Asic() { fini(); }

AmdR600AsicStatus AmdR600Asic::fail(AmdR600AsicStep step, AmdR600AsicStatus status) {
  failed_step_ = step;
  return status;
}

bool AmdR600Asic::post_if_needed() {
  if (amd_radeon::AmdRadeonBios::posted(mmio_.radeon(), config_.virtual_machine, config_.apple_efi)) return true;
  return config_.board != nullptr && config_.board->post();
}

// --- 7.1

AmdR600AsicStatus AmdR600Asic::init() {
  if (running_) return AmdR600AsicStatus::Ok;
  failed_step_ = AmdR600AsicStep::None;
  AmdR600AsicStatus status = one_time_setup();
  if (status != AmdR600AsicStatus::Ok) [[unlikely]] {
    release_memory();
    return status;
  }
  start_pm_before_startup();
  status = startup();
  if (status != AmdR600AsicStatus::Ok) [[unlikely]] {
    stop_pm();
    stop_engines();
    release_memory();
    return status;
  }
  start_pm_after_startup();
  running_ = true;
  suspended_ = false;
  return AmdR600AsicStatus::Ok;
}

AmdR600AsicStatus AmdR600Asic::one_time_setup() {
  const AmdR600Chip& chip = mmio_.chip();
  if (!post_if_needed()) [[unlikely]] return fail(AmdR600AsicStep::Post, AmdR600AsicStatus::NotPosted);   // steps 1, 2
  if (chip.r7xx()) mmio_.apply_golden_registers();                                                       // step 3
  // Step 4: the scratch registers are the fixed assignment of AmdR600Cp.hpp (scratch::). Step 5: the clocks are the caller's (the
  // BIOS firmware-info table, AmdR600Clocks); AGP boards use the GART like the others (the PCI GART fallback of RadeonKmsCore 9.1).
  switch (read_memory_config(mmio_, config_.bar0_bytes, &memory_)) {                                     // step 6
    case AmdR600MemoryStatus::Ok: break;
    case AmdR600MemoryStatus::DeviceLost: return fail(AmdR600AsicStep::MemoryConfig, AmdR600AsicStatus::DeviceLost);
    default: return fail(AmdR600AsicStep::MemoryConfig, AmdR600AsicStatus::NoMemory);
  }
  if (choose_address_map(memory_, config_.gtt_bytes, nullptr, &map_) != AmdR600MemoryStatus::Ok) [[unlikely]] {
    return fail(AmdR600AsicStep::AddressMap, AmdR600AsicStatus::NoGttRoom);
  }
  accel_status_ = AmdR600AsicStatus::NoFirmware;                                                          // step 7
  if (config_.firmware) {
    const AmdR600FirmwareResult fetched = microcode_.fetch(*config_.firmware, chip);
    accel_status_ = fetched.status == AmdR600FirmwareStatus::Ok          ? AmdR600AsicStatus::Ok
                    : fetched.status == AmdR600FirmwareStatus::WrongSize ? AmdR600AsicStatus::BadFirmware
                                                                         : AmdR600AsicStatus::NoFirmware;
  }
  if (config_.pm) config_.pm->prepare(microcode_);   // 15.7: the method and the DPM set-up need the RLC and SMC images
  // The UVD file (8.1). Missing or unusable: UVD stays off, the rest goes on (7.2 step 8).
  uvd_status_ = AmdR600UvdStatus::Absent;
  if (config_.uvd && config_.uvd->present()) {
    uvd_status_ = config_.firmware ? config_.uvd->fetch(*config_.firmware) : AmdR600UvdStatus::NoFirmware;
    if (uvd_status_ == AmdR600UvdStatus::Ok && !config_.uvd_clocks) [[unlikely]] {
      config_.uvd->clear();
      uvd_status_ = AmdR600UvdStatus::ClockFailed;
    }
  }
  const AmdR600AsicStatus status = allocate();                                                           // steps 8, 9
  if (status == AmdR600AsicStatus::Ok) allocate_uvd();
  return status;
}

// 13.1: the VCPU buffer in VRAM (CPU-visible, so the firmware can be copied through BAR 0; aligned to its size rounded up to a power
// of two, so it cannot cross a 256 MiB boundary) and the UVD ring in the GTT. Any failure turns only UVD off.
void AmdR600Asic::allocate_uvd() {
  if (!config_.uvd || !config_.uvd->fetched()) return;
  IAmdR600UvdBlock& uvd = *config_.uvd;
  const uint64_t bytes = uvd.buffer_bytes();
  const uint64_t mc = allocate_vram(bytes, uvd.buffer_alignment());
  const uint64_t window = config_.vram->length() < memory_.visible_bytes ? config_.vram->length() : memory_.visible_bytes;
  const uint64_t offset = mc - map_.layout.vram_start;
  AmdR600UvdStatus status = AmdR600UvdStatus::BadBuffer;
  if (mc != 0 && offset <= window && bytes <= window - offset) {
    uvd_buffer_mc_ = mc;
    uvd_window_.emplace(*config_.vram, offset, bytes);
    status = allocate_gtt_block(uvd_ring_memory_, kUvdRingBytes) == AmdR600AsicStatus::Ok
                 ? uvd.set_memory(uvd_window_.value(), mc, words_of(uvd_ring_memory_.memory), uvd_ring_memory_.gpu)
                 : AmdR600UvdStatus::BadRing;
  } else if (mc != 0) {
    release_vram(mc);
  }
  if (status != AmdR600UvdStatus::Ok) [[unlikely]] {
    uvd.clear();
    uvd_status_ = status;
  }
}

AmdR600AsicStatus AmdR600Asic::allocate_gtt_block(GttBlock& block, uint64_t bytes) {
  if (!block.memory.allocate(allocator_, bytes, kPage, driver::DmaZone::Below4G)) [[unlikely]] return AmdR600AsicStatus::OutOfMemory;
  block.gpu = bind_gtt(block.memory);
  if (block.gpu == 0) [[unlikely]] {
    block.memory.release();
    return AmdR600AsicStatus::GartFailed;
  }
  return AmdR600AsicStatus::Ok;
}

AmdR600AsicStatus AmdR600Asic::allocate() {
  const amd_radeon::AddressLayout& layout = map_.layout;
  if (!config_.vram || config_.reserved_vram >= layout.vram_size) [[unlikely]] {
    return fail(AmdR600AsicStep::Allocate, AmdR600AsicStatus::OutOfMemory);
  }
  {
    kernel::ScopedMutex guard(space_lock_);
    if (!vram_space_.reset(config_.reserved_vram, layout.vram_size - config_.reserved_vram) ||
        !gtt_space_.reset(kPage, layout.gtt_size - kPage)) [[unlikely]] {   // GTT offset 0 is never handed out (0 means "none")
      return fail(AmdR600AsicStep::Allocate, AmdR600AsicStatus::OutOfMemory);
    }
    vram_space_bytes_ = layout.vram_size - config_.reserved_vram;
    gtt_space_bytes_ = layout.gtt_size - kPage;
  }
  allocated_ = true;
  // 7.1 step 9: the page table, 8 bytes per GTT page, where the CPU can write it through BAR 0.
  table_bytes_ = (layout.gtt_size / kPage * 8 + kPage - 1) & ~(kPage - 1);
  const uint64_t table = allocate_vram(table_bytes_, kPage);
  // 7.2 step 2: the VRAM scratch page.
  scratch_mc_ = allocate_vram(kVramScratchBytes, kPage);
  if (table == 0 || scratch_mc_ == 0) [[unlikely]] return fail(AmdR600AsicStep::Allocate, AmdR600AsicStatus::OutOfMemory);
  table_mc_ = table;
  const uint64_t table_offset = table - layout.vram_start;
  const uint64_t window = config_.vram->length() < memory_.visible_bytes ? config_.vram->length() : memory_.visible_bytes;
  if (table_offset > window || table_bytes_ > window - table_offset) [[unlikely]] {
    return fail(AmdR600AsicStep::Allocate, AmdR600AsicStatus::OutOfMemory);   // the table must be CPU-visible
  }
  table_window_.emplace(*config_.vram, table_offset, table_bytes_);
  if (!dummy_page_.allocate(allocator_, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]] {
    return fail(AmdR600AsicStep::Allocate, AmdR600AsicStatus::OutOfMemory);
  }
  switch (gart_.init(*table_window_, table_mc_, layout.gtt_start, layout.gtt_size, dummy_page_.bus(), dummy_page_.bus())) {
    case AmdR600GartStatus::Ok: break;
    case AmdR600GartStatus::OutOfMemory: return fail(AmdR600AsicStep::Allocate, AmdR600AsicStatus::OutOfMemory);
    default: return fail(AmdR600AsicStep::Allocate, AmdR600AsicStatus::GartFailed);
  }
  // 7.1 step 8 and 7.2 step 6: the write-back page, the rings, the IB pool.
  AmdR600AsicStatus status = allocate_gtt_block(writeback_page_, amd_radeon::writeback::kPageBytes);
  if (status == AmdR600AsicStatus::Ok) status = allocate_gtt_block(gfx_ring_memory_, kGfxRingBytes);
  if (status == AmdR600AsicStatus::Ok && uses_dma_ring()) status = allocate_gtt_block(dma_ring_memory_, kDmaRingBytes);
  if (status == AmdR600AsicStatus::Ok) status = allocate_gtt_block(ih_ring_memory_, kIhRingBytes);
  if (status == AmdR600AsicStatus::Ok) status = allocate_gtt_block(pool_memory_, amd_radeon::ib_pool::kBytes);
  if (status != AmdR600AsicStatus::Ok) [[unlikely]] return fail(AmdR600AsicStep::Allocate, status);
  writeback_.cpu = writeback_page_.memory.view();
  writeback_.gpu = writeback_page_.gpu;
  if (!pool_.init(words_of(pool_memory_.memory), pool_memory_.gpu)) [[unlikely]] {
    return fail(AmdR600AsicStep::IbPool, AmdR600AsicStatus::OutOfMemory);
  }
  return AmdR600AsicStatus::Ok;
}

uint64_t AmdR600Asic::bind_gtt(const driver::DmaBuffer& memory) {
  const uint64_t bytes = memory.size();
  if (bytes == 0 || (bytes & (kPage - 1)) != 0 || !allocated_ || !gart_.ready()) [[unlikely]] return 0;
  uint64_t offset = 0;
  {
    kernel::ScopedMutex guard(space_lock_);
    const Optional<uint64_t> found = gtt_space_.allocate(bytes, kPage);
    if (!found.has_value()) return 0;   // full: an ordinary outcome
    offset = found.value();
  }
  // One entry at a time: the buffer is contiguous, so page i is at bus() + i x 4 KiB; no list needs allocating.
  for (uint64_t page = 0; page < bytes / kPage; ++page) {
    const uint64_t bus = memory.bus() + page * kPage;
    if (gart_.bind(offset + page * kPage, ArrayView<const uint64_t>(&bus, 1), kGttFlags) != AmdR600GartStatus::Ok) [[unlikely]] {
      if (page != 0) (void)gart_.unbind(offset, page);
      kernel::ScopedMutex guard(space_lock_);
      (void)gtt_space_.release(offset);
      return 0;
    }
  }
  return map_.layout.gtt_start + offset;
}

void AmdR600Asic::unbind_gtt(uint64_t gpu, uint64_t bytes) {
  if (gpu < map_.layout.gtt_start || bytes == 0) [[unlikely]] return;
  const uint64_t offset = gpu - map_.layout.gtt_start;
  (void)gart_.unbind(offset, bytes / kPage);
  kernel::ScopedMutex guard(space_lock_);
  (void)gtt_space_.release(offset);
}

uint64_t AmdR600Asic::allocate_vram(uint64_t bytes, uint64_t alignment) {
  kernel::ScopedMutex guard(space_lock_);
  const Optional<uint64_t> found = vram_space_.allocate(bytes, alignment);
  return found.has_value() ? map_.layout.vram_start + found.value() : 0;
}

void AmdR600Asic::release_vram(uint64_t mc) {
  if (mc < map_.layout.vram_start) [[unlikely]] return;
  kernel::ScopedMutex guard(space_lock_);
  (void)vram_space_.release(mc - map_.layout.vram_start);
}

uint64_t AmdR600Asic::vram_usage() const {
  kernel::ScopedMutex guard(space_lock_);
  if (vram_space_bytes_ == 0) return 0;
  return config_.reserved_vram + (vram_space_bytes_ - vram_space_.free_bytes());
}

uint64_t AmdR600Asic::gtt_usage() const {
  kernel::ScopedMutex guard(space_lock_);
  if (gtt_space_bytes_ == 0) return 0;
  return gtt_space_bytes_ - gtt_space_.free_bytes();
}

void AmdR600Asic::release_memory() {
  if (config_.pm) config_.pm->release();   // it may hold a view of the SMC image
  if (config_.uvd) config_.uvd->clear();
  uvd_window_.reset();
  uvd_ring_memory_.memory.release();
  uvd_buffer_mc_ = 0;
  writeback_ = AmdR600Writeback{};
  pool_memory_.memory.release();
  ih_ring_memory_.memory.release();
  dma_ring_memory_.memory.release();
  gfx_ring_memory_.memory.release();
  writeback_page_.memory.release();
  dummy_page_.release();
  table_window_.reset();
  scratch_mc_ = table_mc_ = 0;
  microcode_.clear();
  allocated_ = false;
  kernel::ScopedMutex guard(space_lock_);
  vram_space_bytes_ = gtt_space_bytes_ = 0;
}

// --- 7.2

AmdR600AsicStatus AmdR600Asic::startup() {
  failed_step_ = AmdR600AsicStep::None;
  accelerated_ = false;
  (void)enable_pcie_gen2(mmio_, config_.pcie);                       // step 1 (any outcome leaves a working link)
  // Step 2 is the scratch page allocated by init(); step 3:
  (void)program_mc(mmio_, map_, scratch_mc_);                         // (waits that ran out are the reference's "go on" cases)
  if (accel_status_ == AmdR600AsicStatus::NoFirmware || accel_status_ == AmdR600AsicStatus::BadFirmware) {
    failed_step_ = AmdR600AsicStep::Firmware;
    start_audio();
    return AmdR600AsicStatus::Ok;                                     // 7.1 step 7: mode setting only
  }
  accel_status_ = start_acceleration();
  accelerated_ = accel_status_ == AmdR600AsicStatus::Ok;
  if (!accelerated_) [[unlikely]] stop_engines();                     // 7.1 step 10: acceleration off, the MC stays programmed
  else failed_step_ = AmdR600AsicStep::Done;
  start_audio();                                                      // step 14 (display: also without acceleration)
  return AmdR600AsicStatus::Ok;
}

AmdR600AsicStatus AmdR600Asic::start_acceleration() {
  const bool r7xx = mmio_.chip().r7xx();
  if (gart_.enable() != AmdR600GartStatus::Ok) [[unlikely]] return fail(AmdR600AsicStep::Gart, AmdR600AsicStatus::GartFailed);   // 4
  engine_ = program_engine_defaults(mmio_);                                                                                   // 5
  // Step 6: the write-back page is bound in the GTT; the rings program its addresses when they start. Step 7: the fence rings read
  // their slots from it. Step 8: the UVD firmware and windows (13.1 "Resume"); a failure turns only UVD off.
  if (config_.uvd && config_.uvd->fetched()) uvd_status_ = config_.uvd->load();
  irq_.disable();                                                                                                             // 9
  if (!irq_.init(words_of(ih_ring_memory_.memory), ih_ring_memory_.gpu)) [[unlikely]] return fail(AmdR600AsicStep::Irq, AmdR600AsicStatus::IrqFailed);
  switch (load_rlc_microcode(mmio_, microcode_)) {
    case AmdR600FirmwareStatus::Ok: break;
    case AmdR600FirmwareStatus::WrongSize: return fail(AmdR600AsicStep::Rlc, AmdR600AsicStatus::BadFirmware);
    default: return fail(AmdR600AsicStep::Rlc, AmdR600AsicStatus::NoFirmware);
  }
  if (!radeon_irq_.installed()) {
    radeon_irq_thread_ = radeon_irq_.install();
  } else {
    radeon_irq_.reset();
  }
  if (!irq_.enable(dummy_page_.bus(), config_.msi)) [[unlikely]] return fail(AmdR600AsicStep::Irq, AmdR600AsicStatus::IrqFailed);
  irq_.set_enables(radeon_irq_.enabled());

  // Steps 10, 11: the GFX ring.
  if (gfx_.init(words_of(gfx_ring_memory_.memory), gfx_ring_memory_.gpu) != AmdR600CpStatus::Ok) [[unlikely]] {
    return fail(AmdR600AsicStep::GfxRing, AmdR600AsicStatus::RingFailed);
  }
  switch (load_cp_microcode(mmio_, microcode_)) {
    case AmdR600FirmwareStatus::Ok: break;
    case AmdR600FirmwareStatus::WrongSize: return fail(AmdR600AsicStep::GfxRing, AmdR600AsicStatus::BadFirmware);
    default: return fail(AmdR600AsicStep::GfxRing, AmdR600AsicStatus::NoFirmware);
  }
  if (gfx_.start() != AmdR600CpStatus::Ok) [[unlikely]] return fail(AmdR600AsicStep::GfxRing, AmdR600AsicStatus::RingFailed);
  if (amd_radeon::run_ring_test(gfx_.ring(), gfx_scratch_, mmio_.time()) != amd_radeon::RingTestStatus::Passed) [[unlikely]] {
    return fail(AmdR600AsicStep::GfxRingTest, AmdR600AsicStatus::RingTestFailed);
  }
  gfx_fences_.clear_reset();
  scheduler_.attach(RingIndex::Gfx, gfx_.ring(), gfx_fences_);
  if ((ring_irqs_ & ring_bit(RingIndex::Gfx)) == 0) {
    radeon_irq_.get(amd_radeon::irq_ring(RingIndex::Gfx));
    ring_irqs_ |= ring_bit(RingIndex::Gfx);
  }
  if (r7xx) {                                                                                                                 // R7xx
    if (dma_.init(words_of(dma_ring_memory_.memory), dma_ring_memory_.gpu) != AmdR600CpStatus::Ok || dma_.start() != AmdR600CpStatus::Ok) [[unlikely]] {
      return fail(AmdR600AsicStep::DmaRing, AmdR600AsicStatus::RingFailed);
    }
    if (amd_radeon::run_ring_test(dma_.ring(), dma_scratch_, mmio_.time()) != amd_radeon::RingTestStatus::Passed) [[unlikely]] {
      return fail(AmdR600AsicStep::DmaRingTest, AmdR600AsicStatus::RingTestFailed);
    }
    dma_fences_.clear_reset();
    scheduler_.attach(RingIndex::Dma0, dma_.ring(), dma_fences_);
    if ((ring_irqs_ & ring_bit(RingIndex::Dma0)) == 0) {
      radeon_irq_.get(amd_radeon::irq_ring(RingIndex::Dma0));
      ring_irqs_ |= ring_bit(RingIndex::Dma0);
    }
  }
  // Step 12: the UVD ring (13.1 "Start"); step 13: the IB tests.
  start_uvd();
  if (amd_radeon::run_ib_test(scheduler_, pool_, RingIndex::Gfx, gfx_scratch_) != amd_radeon::RingTestStatus::Passed) [[unlikely]] {
    return fail(AmdR600AsicStep::GfxIbTest, AmdR600AsicStatus::IbTestFailed);
  }
  if (r7xx && amd_radeon::run_ib_test(scheduler_, pool_, RingIndex::Dma0, dma_scratch_) != amd_radeon::RingTestStatus::Passed) [[unlikely]] {
    return fail(AmdR600AsicStep::DmaIbTest, AmdR600AsicStatus::IbTestFailed);
  }
  if (uvd_running()) {
    uvd_status_ = config_.uvd->ib_test(scheduler_, pool_, *config_.uvd_clocks);
    if (uvd_status_ != AmdR600UvdStatus::Ok) [[unlikely]] stop_uvd();
  }
  return AmdR600AsicStatus::Ok;
}

// 7.2 resume paragraph: on R7xx the power-state restore comes after the golden registers and before the start-up sequence (at load,
// the same place: after the microcode, before step 10 of 7.1); RV6xx and RS780 start DPM once the start-up sequence has run.
void AmdR600Asic::start_pm_before_startup() {
  if (config_.pm && mmio_.chip().r7xx()) config_.pm->start();
}

void AmdR600Asic::start_pm_after_startup() {
  if (!config_.pm) return;
  if (!mmio_.chip().r7xx()) config_.pm->start();
  // The late enable (Dpm 5.5 last paragraph, 7.9): the thermal interrupt needs the handler, which only an accelerated start-up installs.
  if (radeon_irq_.installed() && irq_.enabled()) config_.pm->late_start(radeon_irq_);
}

// 7.2 suspend order: "stop power management" is the first step of both generations.
void AmdR600Asic::stop_pm() {
  if (config_.pm) config_.pm->stop();
}

// 7.2 step 14: HDMI audio (12.3), with the interrupt counts for its format-change interrupt.
void AmdR600Asic::start_audio() {
  if (!config_.audio) return;
  audio_status_ = config_.audio->start(&radeon_irq_);
}

// 7.2 suspend order: "stop power management, stop audio" come first in both generations.
void AmdR600Asic::stop_audio() {
  if (!config_.audio) return;
  config_.audio->stop();
  audio_status_ = AmdR600AudioStatus::NotStarted;
}

void AmdR600Asic::start_uvd() {
  if (!config_.uvd || !config_.uvd->fetched() || uvd_status_ != AmdR600UvdStatus::Ok || !config_.uvd_clocks) return;
  IAmdR600UvdBlock& uvd = *config_.uvd;
  uvd_status_ = uvd.start(*config_.uvd_clocks);
  if (uvd_status_ != AmdR600UvdStatus::Ok) [[unlikely]] return;
  packets_.set_uvd(uvd.packets());
  scheduler_.attach(RingIndex::Uvd, uvd.ring(), uvd.fences());
  if ((ring_irqs_ & ring_bit(RingIndex::Uvd)) == 0) {
    radeon_irq_.get(amd_radeon::irq_ring(RingIndex::Uvd));
    ring_irqs_ |= ring_bit(RingIndex::Uvd);
  }
}

// 13.1 "Stop": the ring leaves the scheduler first, then the block stops and its pending fences fail.
void AmdR600Asic::stop_uvd() {
  scheduler_.detach(RingIndex::Uvd);
  packets_.set_uvd(nullptr);
  if (config_.uvd) config_.uvd->stop();
}

// The engine half of 7.2 "Suspend order" and of 7.7: audio first (power management is not started by this sequence); R6xx halts the
// CP, then stops UVD; R7xx stops UVD, halts the CP and then stops the DMA ring; then interrupts and the RLC, the write-back (halt()
// turns the scratch write-back off: SCRATCH_UMSK = 0) and the GART. Every fence still pending completes as failed.
void AmdR600Asic::stop_engines() {
  stop_audio();
  scheduler_.detach(RingIndex::Gfx);
  scheduler_.detach(RingIndex::Dma0);
  if (mmio_.chip().r7xx()) {
    stop_uvd();
    gfx_.halt();
    dma_.halt();
  } else {
    gfx_.halt();
    stop_uvd();
  }
  gfx_fences_.force_complete_failed();
  dma_fences_.force_complete_failed();
  pool_.release_all_pending();
  irq_.suspend();
  stop_rlc(mmio_);
  gart_.disable();
  __atomic_store_n(&pending_fences_, 0u, __ATOMIC_RELEASE);
  accelerated_ = false;
}

void AmdR600Asic::fini() {
  if (!running_ && !allocated_) return;
  if (running_ && !suspended_) {
    stop_pm();
    stop_engines();
  }
  static constexpr RingIndex kRings[] = {RingIndex::Gfx, RingIndex::Dma0, RingIndex::Uvd};
  for (RingIndex ring : kRings) {
    if (ring_irqs_ & ring_bit(ring)) radeon_irq_.put(amd_radeon::irq_ring(ring));
  }
  ring_irqs_ = 0;
  if (radeon_irq_.installed()) radeon_irq_.uninstall();
  release_memory();
  running_ = suspended_ = accelerated_ = false;
  accel_status_ = AmdR600AsicStatus::NotRunning;
}

AmdR600AsicStatus AmdR600Asic::suspend() {
  if (!running_ || suspended_) [[unlikely]] return AmdR600AsicStatus::NotRunning;
  stop_pm();
  stop_engines();
  suspended_ = true;
  return AmdR600AsicStatus::Ok;
}

AmdR600AsicStatus AmdR600Asic::resume() {
  if (!running_ || !suspended_) [[unlikely]] return AmdR600AsicStatus::NotRunning;
  // 7.2: resume is preceded by ATOM asic_init (no reset first), then on R7xx the golden registers.
  const bool posted = config_.board ? config_.board->post()
                                    : amd_radeon::AmdRadeonBios::posted(mmio_.radeon(), config_.virtual_machine, config_.apple_efi);
  if (!posted) [[unlikely]] return fail(AmdR600AsicStep::Post, AmdR600AsicStatus::NotPosted);
  if (mmio_.chip().r7xx()) mmio_.apply_golden_registers();
  if (accel_status_ != AmdR600AsicStatus::NoFirmware && accel_status_ != AmdR600AsicStatus::BadFirmware) accel_status_ = AmdR600AsicStatus::Ok;
  start_pm_before_startup();
  const AmdR600AsicStatus status = startup();
  if (status != AmdR600AsicStatus::Ok) [[unlikely]] return status;
  start_pm_after_startup();
  suspended_ = false;
  return AmdR600AsicStatus::Ok;
}

// --- 15.1 to 15.3

AmdR600AsicStatus AmdR600Asic::recover() {
  if (!running_ || suspended_) [[unlikely]] return AmdR600AsicStatus::NotRunning;
  __atomic_fetch_add(&reset_count_, 1u, __ATOMIC_RELAXED);
  const AmdR600Chip& chip = mmio_.chip();
  AmdR600ResetMask mask = detect_hang(mmio_);
  if (!engines_hung(mask)) {   // the fence path decided on a lockup the status bits no longer show: reset the command engines
    mask.gfx = mask.cp = true;
    mask.dma = chip.r7xx();
  }
  set_hang_flag(mmio_, true);
  stop_pm();   // the recovery follows the suspend order and then the resume path
  stop_engines();
  last_reset_ = soft_reset(mmio_, mask, map_.layout.vram_start);
  if (engines_hung(detect_hang(mmio_))) {
    if (!config_.pci) [[unlikely]] return fail(AmdR600AsicStep::None, AmdR600AsicStatus::StillHung);
    if (pci_config_reset(mmio_, *config_.pci) != AmdR600PciResetStatus::Ok) [[unlikely]] {
      return fail(AmdR600AsicStep::None, AmdR600AsicStatus::DeviceLost);
    }
    // After the configuration reset the chip is as at power-on: post it, then the golden registers.
    if (!config_.board || !config_.board->post()) [[unlikely]] return fail(AmdR600AsicStep::Post, AmdR600AsicStatus::NotPosted);
    if (chip.r7xx()) mmio_.apply_golden_registers();
    if (engines_hung(detect_hang(mmio_))) [[unlikely]] return fail(AmdR600AsicStep::None, AmdR600AsicStatus::StillHung);
  }
  if (accel_status_ != AmdR600AsicStatus::NoFirmware && accel_status_ != AmdR600AsicStatus::BadFirmware) accel_status_ = AmdR600AsicStatus::Ok;
  start_pm_before_startup();
  const AmdR600AsicStatus status = startup();
  if (status != AmdR600AsicStatus::Ok) [[unlikely]] return status;
  start_pm_after_startup();
  if (!accelerated_) [[unlikely]] return accel_status_;
  set_hang_flag(mmio_, false);
  return AmdR600AsicStatus::Ok;
}

// --- Interrupts

uint32_t AmdR600Asic::handle_interrupt() {
  if (!irq_.enabled()) return 0;
  return irq_.process(sink_);
}

bool AmdR600Asic::service() {
  const uint32_t pending = __atomic_exchange_n(&pending_fences_, 0u, __ATOMIC_ACQ_REL);
  // The slots are read whatever the interrupt said: a lost interrupt or a polled device still completes its fences.
  if (gfx_.started()) (void)gfx_fences_.process();
  if (dma_.started()) (void)dma_fences_.process();
  if (uvd_running()) (void)config_.uvd->fences().process();
  if (!radeon_irq_thread_) (void)radeon_irq_.pump();
  return pending != 0;
}

}  // namespace hardware::amd_r600
