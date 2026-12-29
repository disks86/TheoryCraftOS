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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Power.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::amd_r300 {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kFenceWords = 18;            // AmdR300Cp::emit_fence
constexpr uint32_t kIndirectWords = 5;          // AmdR300Cp::emit_indirect_buffer with the position write
constexpr uint32_t kRingAlignWords = 16;        // 10.3: submissions are padded to 16 dwords

// The one place where the unit takes a GPU buffer's bytes as dwords. The ring, write-back and IB buffers are GTT (or VRAM) buffers of
// whole 4 KiB pages (AmdR300Buffers rounds and aligns them to the page), so the start is 4-byte aligned and the length a multiple of 4;
// the view lives as long as the buffer, which the device keeps until release().
ArrayView<uint32_t> as_words(ByteView bytes) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

DeviceError buffer_error(BufferStatus status, DeviceError otherwise) {
  return status == BufferStatus::OutOfMemory ? DeviceError::OutOfMemory : otherwise;
}

}  // namespace

const char* device_error_name(DeviceError error) {
  switch (error) {
    case DeviceError::None: return "running";
    case DeviceError::NoServices: return "missing services";
    case DeviceError::DeviceLost: return "not answering";
    case DeviceError::AgpNotDriven: return "AGP GART not driven";
    case DeviceError::NoBios: return "no video BIOS";
    case DeviceError::PostFailed: return "BIOS initialisation failed";
    case DeviceError::ResetFailed: return "engine stays busy after reset";
    case DeviceError::Memory: return "memory sizing failed";
    case DeviceError::Layout: return "no room for the GART";
    case DeviceError::OutOfMemory: return "out of memory";
    case DeviceError::Gart: return "GART set-up failed";
    case DeviceError::NoFirmware: return "no CP microcode";
    case DeviceError::BadFirmware: return "bad CP microcode";
    case DeviceError::RingTest: return "ring test failed";
    case DeviceError::IbTest: return "IB test failed";
    case DeviceError::NotStarted: return "not started";
  }
  return "?";
}

void AmdR300Device::Events::hotplug(uint32_t pins) {
  // Thread context (RadeonKmsCore's event work). The connectors are re-read by mode setting (L6); the count tells it something changed.
  if (pins != 0) __atomic_add_fetch(&owner_.hotplug_events_, 1u, __ATOMIC_ACQ_REL);
}

void AmdR300Device::Events::audio_format(uint32_t encoders) {
  // Thread context. A late event after the block went off (NotActive) or a source the block cannot describe (BadSource, the old
  // format stays programmed) leaves nothing to do.
  if ((encoders & 1u) != 0) (void)owner_.audio_.format_changed();
}

AmdR300Device::AmdR300Device(const AmdR300Chip& chip, const DeviceEnvironment& environment)
    : environment_(environment),
      allocator_(*environment.allocator),
      access_(*environment.mmio, chip, *environment.time),
      asic_(access_),
      bios_(access_, *environment.allocator),
      mc_(access_, AddressLayout()),
      reset_(access_, environment.pci, environment.function, mc_),
      surfaces_(access_),
      buffers_(*environment.allocator, chip),
      cp_(access_),
      irq_(access_),
      events_(*this),
      common_irq_(irq_, events_),
      audio_(access_, irq_),
      microcode_(*environment.allocator) {
  audio_.connect(&common_irq_);
}

const char* AmdR300Device::status() const { return device_error_name(error_); }

DeviceError AmdR300Device::fail(DeviceError error) {
  release();
  error_ = error;
  return error;
}

void AmdR300Device::enable_pci() {
  if (!environment_.pci) return;
  const uint32_t command = environment_.pci->read32(environment_.function, device_reg::kPciCommand);
  if (!pci_enabled_) saved_pci_command_ = command & 0xFFFFu;
  pci_enabled_ = true;
  // Memory decode and bus mastering (4): the status half is written as zeros (its bits are write-one-to-clear).
  environment_.pci->write32(environment_.function, device_reg::kPciCommand,
                            (command & 0xFFFFu) | device_reg::kPciMemorySpace | device_reg::kPciBusMaster);
}

void AmdR300Device::restore_pci() {
  if (!pci_enabled_ || !environment_.pci) return;
  const uint32_t command = environment_.pci->read32(environment_.function, device_reg::kPciCommand) & 0xFFFFu;
  // Only the two bits this device set go back: the INTx disable bit belongs to PciMsi, which put it back already.
  const uint32_t mine = device_reg::kPciMemorySpace | device_reg::kPciBusMaster;
  environment_.pci->write32(environment_.function, device_reg::kPciCommand, (command & ~mine) | (saved_pci_command_ & mine));
  pci_enabled_ = false;
}

DeviceError AmdR300Device::start() {
  if (running_) return DeviceError::None;
  if (suspended_) [[unlikely]] return DeviceError::NotStarted;   // resume() first
  if (!access_.valid() || !environment_.firmware) [[unlikely]] return fail(!access_.valid() ? DeviceError::NoServices : DeviceError::NoFirmware);
  if (access_.read(device_reg::kRbbmStatus) == 0xFFFFFFFFu) [[unlikely]] return fail(DeviceError::DeviceLost);
  // No AGP bridge driver: AGP is off by default (PowerAgp 7.1), and a chip identified with the AGP GART is refused (status file).
  if (access_.chip().gart_kind() == GartKind::Agp) [[unlikely]] return fail(DeviceError::AgpNotDriven);
  // 8: the microcode first, so a machine without the file is refused before the card is touched (the pool offers it again later).
  if (!environment_.firmware->read(access_.chip().firmware_name(), microcode_)) [[unlikely]] return fail(DeviceError::NoFirmware);
  if (microcode_.size() == 0 || microcode_.size() % 8 != 0) [[unlikely]] return fail(DeviceError::BadFirmware);

  enable_pci();
  // 7.1 steps 2 to 4.
  asic_.cold_start();
  // Steps 5 to 7.
  DeviceError error = read_bios();
  if (error != DeviceError::None) [[unlikely]] return fail(error);
  const ResetResult reset = reset_.reset(false);
  if (reset.status == ResetStatus::DeviceLost) [[unlikely]] return fail(DeviceError::DeviceLost);
  if (reset.status == ResetStatus::Failed || (reset.status == ResetStatus::NoPci && reset_.engine_busy())) [[unlikely]] {
    return fail(DeviceError::ResetFailed);
  }
  const DeviceOptions& options = environment_.options;
  if (bios_.present()) {
    if (bios_.post_if_needed(options.virtual_machine, options.apple_efi, environment_.combios_i2c, &post_) != BiosStatus::Ok) [[unlikely]] {
      return fail(DeviceError::PostFailed);
    }
    bios_.scratch_startup();
  } else if (!bios_.posted(options.virtual_machine, options.apple_efi)) [[unlikely]] {
    return fail(DeviceError::NoBios);   // nothing to post it with
  }
  // Without a PLL table the fallback limits stand in (AmdR300Bios::clocks); only a broken table leaves them unset.
  if (bios_.clocks(&clocks_) != BiosStatus::Ok) clocks_ = BiosClocks();
  // Steps 8 and 9.
  error = setup_memory();
  if (error != DeviceError::None) [[unlikely]] return fail(error);
  error = setup_buffers();
  if (error != DeviceError::None) [[unlikely]] return fail(error);
  // Scratch registers: the fence, the tests (and the IB position for hang attribution), the R420 resync.
  asic_.reset_scratch();
  if (!asic_.allocate_scratch(&fence_scratch_) || !asic_.allocate_scratch(&test_scratch_) || !asic_.allocate_scratch(&resync_scratch_))
      [[unlikely]] {
    return fail(DeviceError::NoServices);
  }
  fence_source_.emplace(cp_, access_, fence_scratch_, options.fence_timeout_us);
  fence_ring_.emplace(fence_source_.value());
  irq_.connect(&common_irq_, &fence_work_);
  (void)fence_work_.start("amd-r300-fence", &AmdR300Device::on_fence_work, this);   // false: pumped from the wait loops
  if (!fence_irq_ref_) common_irq_.get(amd_radeon::irq_ring(amd_radeon::RingIndex::Gfx));   // the fence interrupt (10.6)
  fence_irq_ref_ = true;
  attach_interrupt();
  // Step 11.
  error = startup(false);
  if (error != DeviceError::None) [[unlikely]] return fail(error);
  // PowerAgp 5: clock gating as the option asks (a missing ATOM table keeps the BIOS clocks; not an error).
  (void)pm_clock_gating_startup(access_, bios_.atom_runner(), bios_.atom(), options.dynclks, memory_.bus_width_bits);
  running_ = true;
  error_ = DeviceError::None;
  return DeviceError::None;
}

DeviceError AmdR300Device::read_bios() {
  const BiosStatus status = environment_.bios_sources ? bios_.read(*environment_.bios_sources) : BiosStatus::NoImage;
  if (status == BiosStatus::OutOfMemory) [[unlikely]] return DeviceError::OutOfMemory;
  // 7.1 step 5: AVIVO parts need their AtomBIOS; the others run without a BIOS (the posted test of step 6 decides).
  if (status != BiosStatus::Ok && access_.chip().avivo()) [[unlikely]] return DeviceError::NoBios;
  return DeviceError::None;
}

DeviceError AmdR300Device::setup_memory() {
  MemoryInputs inputs;
  inputs.bar0_base = environment_.bar0_base;
  inputs.bar0_size = environment_.bar0_bytes;
  inputs.user_limit = environment_.options.vram_limit;
  inputs.gart_size = environment_.options.gart_bytes;
  IgpSystemInfo info;
  bool sideport = false;
  if (bios_.igp_system_info(&info, &sideport)) inputs.sideport_present = sideport;
  if (!size_memory(access_, inputs, &memory_)) [[unlikely]] return DeviceError::Memory;
  if (compute_layout(access_.chip(), inputs, memory_, &layout_) != LayoutError::Ok) [[unlikely]] return DeviceError::Layout;
  mc_.set_layout(layout_);
  return DeviceError::None;
}

DeviceError AmdR300Device::setup_buffers() {
  ByteView aperture = environment_.aperture;
  if (aperture.size() > memory_.visible_size) aperture = aperture.first(memory_.visible_size);
  BufferStatus status = buffers_.init_vram(layout_, aperture);
  if (status != BufferStatus::Ok) [[unlikely]] return buffer_error(status, DeviceError::Memory);
  ByteView table;
  uint64_t table_address = 0;
  status = buffers_.init_gart_memory(&table, &table_address);
  if (status != BufferStatus::Ok) [[unlikely]] return buffer_error(status, DeviceError::Gart);
  gart_.emplace(access_, access_.chip().gart_kind(), table, table_address, layout_);
  if (!gart_.value().valid()) [[unlikely]] return DeviceError::Gart;
  gart_shadow_.emplace(allocator_, gart_.value());
  const amd_radeon::GartStatus shadow = gart_shadow_.value().init(layout_.gtt_size, buffers_.dummy_page_bus());
  if (shadow != amd_radeon::GartStatus::Ok) [[unlikely]] {
    return shadow == amd_radeon::GartStatus::OutOfMemory ? DeviceError::OutOfMemory : DeviceError::Gart;
  }
  status = buffers_.init_gtt(gart_shadow_.value());
  if (status != BufferStatus::Ok) [[unlikely]] return buffer_error(status, DeviceError::Gart);
  // 7.1 step 9 and 7.2 steps 7 and 10: the write-back page, the 1 MiB ring and the IB of the IB test, all in the GTT (the CP reads
  // them by 32-bit GPU address, 9.6).
  const uint32_t ring_bytes = environment_.options.ring_bytes;
  if (ring_bytes < kPage || (ring_bytes & (ring_bytes - 1)) != 0) [[unlikely]] return DeviceError::NoServices;
  status = buffers_.create(Domain::Gtt, ring_bytes, kPage, &ring_buffer_);
  if (status == BufferStatus::Ok) status = buffers_.create(Domain::Gtt, kPage, kPage, &writeback_buffer_);
  if (status == BufferStatus::Ok) status = buffers_.create(Domain::Gtt, kPage, kPage, &ib_buffer_);
  if (status != BufferStatus::Ok) [[unlikely]] return buffer_error(status, DeviceError::Gart);
  writeback_buffer_.cpu.fill(0);
  return DeviceError::None;
}

DeviceError AmdR300Device::enable_gart() {
  if (!gart_.has_value()) [[unlikely]] return DeviceError::Gart;
  return gart_.value().enable() == Wait::Ok ? DeviceError::None : DeviceError::Gart;
}

DeviceError AmdR300Device::startup(bool resume) {
  const AmdR300Chip& chip = access_.chip();
  const Group group = chip.group();
  DeviceError error = DeviceError::None;
  // Step 1 (legacy display parts; on RS400/RS480 the MC program of step 2 then writes only MC_FB_LOCATION, AmdR300MemoryController).
  if (chip.needs_common_register_clear()) asic_.common_register_clear();
  // Step 2. An MC that does not go idle is reported by the sources and the start goes on.
  (void)mc_.program();
  // Step 3.
  asic_.clock_start();
  // The R400 group runs its GART enable before its pipe init.
  if (group == Group::R400) {
    error = enable_gart();
    if (error != DeviceError::None) [[unlikely]] return error;
  }
  // Step 4 (each variant waits for idle itself; RS400/RS480 and the IGPs end with their MC idle wait).
  gpu_init_ = asic_.gpu_init();
  // Steps 5 and 6.
  switch (group) {
    case Group::R300:
      if (chip.gart_kind() == GartKind::Pcie) error = enable_gart();
      if (error != DeviceError::None) [[unlikely]] return error;
      if (chip.is(Family::R300) || chip.is(Family::R350) || chip.is(Family::RV350)) clear_bus_master_disable();
      if (chip.gart_kind() == GartKind::Pci) error = enable_gart();
      break;
    case Group::R400:
      // Once at driver load, R420 only.
      if (!resume && !bus_master_done_ && chip.is(Family::R420)) clear_bus_master_disable();
      bus_master_done_ = true;
      break;
    case Group::Rs400:
      clear_bus_master_disable();   // and again inside the chipset GART enable
      error = enable_gart();
      break;
    default:
      error = enable_gart();        // RS600 and RS690/RS740 clear bit 14 inside it; the R500 group never writes BUS_CNTL
      break;
  }
  if (error != DeviceError::None) [[unlikely]] return error;
  // Step 7: the write-back page is given to the CP in step 10; the fence numbers continue across a resume (the scratch copy keeps
  // the last one written).
  // Step 8.
  irq_.capture_controls();
  (void)common_irq_.install();   // false: the event work has no thread and runs from poll()
  irq_installed_ = true;
  // Step 9.
  host_path_cntl_ = access_.read(device_reg::kHostPathCntl);
  // Steps 10 and 11.
  error = start_cp();
  if (error != DeviceError::None) [[unlikely]] return error;
  // Step 12: the HDMI audio block of RS600/RS690/RS740 (codec off, nothing routed until a mode set asks for audio).
  if (chip.has_hdmi_block()) (void)audio_.init();   // fails only on chips without the block
  return DeviceError::None;
}

DeviceError AmdR300Device::start_cp() {
  bool gui_timeout = false;
  if (cp_.load_microcode(microcode_.view(), &gui_timeout) != CpStatus::Ok) [[unlikely]] return DeviceError::BadFirmware;
  if (cp_.start(as_words(ring_buffer_.cpu), ring_buffer_.gpu_address, writeback_buffer_.cpu, writeback_buffer_.gpu_address) != CpStatus::Ok)
      [[unlikely]] {
    return DeviceError::RingTest;
  }
  if (cp_.emit_ring_start(gpu_init_.pipes, gpu_init_.tile_config) != CpStatus::Ok) [[unlikely]] return DeviceError::RingTest;
  if (cp_.ring_test(test_scratch_) != CpStatus::Ok) [[unlikely]] return DeviceError::RingTest;
  // Step 11: the R400 group's CP resynchronisation (16).
  if (access_.chip().needs_cp_resync() && cp_.emit_resync(resync_scratch_) != CpStatus::Ok) [[unlikely]] return DeviceError::RingTest;
  if (cp_.ib_test(test_scratch_, as_words(ib_buffer_.cpu), ib_buffer_.gpu_address) != CpStatus::Ok) [[unlikely]] return DeviceError::IbTest;
  return DeviceError::None;
}

void AmdR300Device::shutdown() {
  // 7.7 step 1 and 2: DC_FINISH on the R420 group, the CP stopped, the write-back no longer used (nothing is written to the chip for
  // it), interrupts off, the GART off. Bus mastering stays on. RS600/RS690/RS740 shut the HDMI audio block down first.
  audio_.shutdown();
  if (cp_.running()) {
    if (access_.chip().needs_cp_resync()) (void)cp_.emit_dc_finish();
    (void)cp_.stop();
  }
  if (irq_installed_) {
    common_irq_.uninstall();
    irq_installed_ = false;
  }
  if (gart_.has_value() && gart_.value().enabled()) gart_.value().disable();
}

void AmdR300Device::attach_interrupt() {
  driver::IInterruptLines* lines = environment_.interrupts;
  if (!environment_.options.use_interrupts || !lines || !environment_.pci) return;   // the polling path
  const uint64_t destination =
      environment_.options.msi_destination.has_value() ? environment_.options.msi_destination.value() : kernel::core_hardware_id(0);
  if (destination > device_reg::kMsiMaxDestination) return;
  const Optional<driver::IInterruptLines::MessageLine> line = lines->allocate_message_line();
  if (!line.has_value() || line.value().vector > 0xFFFF) return;   // no message lines here (AArch64, RISC-V): poll
  msi_address_ = device_reg::kMsiAddressBase | (destination << 12);
  msi_data_ = static_cast<uint16_t>(line.value().vector);
  msi_.emplace(*environment_.pci);
  if (!msi_.value().enable(environment_.function, msi_address_, msi_data_)) {
    msi_.reset();   // no MSI capability
    return;
  }
  // A message is an edge: one per run of the handler, which re-arms the chip at its end (14).
  if (!lines->attach(line.value().number, false, true, &AmdR300Irq::on_interrupt, &irq_, "amd-r300")) {
    msi_.reset();
    return;
  }
  irq_.set_msi(true);
  line_ = line.value().number;
  line_attached_ = true;
}

void AmdR300Device::detach_interrupt() {
  if (line_attached_ && environment_.interrupts) environment_.interrupts->detach(line_, &AmdR300Irq::on_interrupt, &irq_);
  line_attached_ = false;
  irq_.set_msi(false);
  msi_.reset();   // MSI off, the legacy pin back
}

void AmdR300Device::release() {
  shutdown();
  detach_interrupt();
  fence_work_.stop();
  irq_.connect(nullptr, nullptr);
  if (fence_irq_ref_) common_irq_.put(amd_radeon::irq_ring(amd_radeon::RingIndex::Gfx));
  fence_irq_ref_ = false;
  if (fence_ring_.has_value()) fence_ring_.value().force_complete_failed();   // nobody may wait for lost work
  if (ring_buffer_.live()) buffers_.destroy(ring_buffer_);
  if (writeback_buffer_.live()) buffers_.destroy(writeback_buffer_);
  if (ib_buffer_.live()) buffers_.destroy(ib_buffer_);
  buffers_.shutdown();
  gart_shadow_.reset();
  gart_.reset();
  restore_pci();
  running_ = false;
  suspended_ = false;
}

void AmdR300Device::stop() {
  if (!running_ && !suspended_ && error_ == DeviceError::NotStarted) return;
  if (running_) drain_fences(kIdleTimeoutUs);
  release();
  fence_ring_.reset();
  fence_source_.reset();
  error_ = DeviceError::NotStarted;
}

bool AmdR300Device::suspend() {
  if (!running_) return true;   // nothing running: nothing to quiesce
  drain_fences(kIdleTimeoutUs);
  bios_.save_scratch();
  shutdown();
  running_ = false;
  suspended_ = true;
  return true;
}

DeviceError AmdR300Device::resume() {
  if (!suspended_) return running_ ? DeviceError::None : DeviceError::NotStarted;
  if (access_.read(device_reg::kRbbmStatus) == 0xFFFFFFFFu) [[unlikely]] return fail(DeviceError::DeviceLost);
  enable_pci();
  if (msi_.has_value()) {   // the capability may have lost its message across the sleep
    msi_.value().disable();
    if (!msi_.value().enable(environment_.function, msi_address_, msi_data_)) [[unlikely]] detach_interrupt();
  }
  bios_.restore_scratch();
  // The head of 7.2: GART disable, clock start, chip reset, BIOS re-post, clock start again, surface registers.
  if (gart_.has_value()) gart_.value().disable();
  asic_.clock_start();
  const ResetResult reset = reset_.reset(false);
  if (reset.status == ResetStatus::DeviceLost) [[unlikely]] return fail(DeviceError::DeviceLost);
  if (reset.status == ResetStatus::Failed) [[unlikely]] return fail(DeviceError::ResetFailed);
  if (bios_.present() && bios_.post(true, environment_.combios_i2c, &post_) != BiosStatus::Ok) [[unlikely]] return fail(DeviceError::PostFailed);
  asic_.clock_start();
  surfaces_.resume();
  // The table may have lost its contents (a PCIE or RS600 table lives in video memory): written again from the shadow.
  if (gart_shadow_.has_value()) gart_shadow_.value().restore();
  const DeviceError error = startup(true);
  if (error != DeviceError::None) [[unlikely]] return fail(error);
  suspended_ = false;
  running_ = true;
  error_ = DeviceError::None;
  return DeviceError::None;
}

DeviceError AmdR300Device::recover() {
  if (!running_ || !fence_ring_.has_value()) [[unlikely]] return DeviceError::NotStarted;
  kernel::ScopedMutex guard(ring_lock_);
  // 15.3: the work in flight is lost; waiters learn it.
  fence_ring_.value().force_complete_failed();
  shutdown();
  const ResetResult reset = reset_.reset(true);
  if (reset.status == ResetStatus::DeviceLost || reset.status == ResetStatus::Failed || reset.status == ResetStatus::NoPci) [[unlikely]] {
    running_ = false;
    error_ = reset.status == ResetStatus::DeviceLost ? DeviceError::DeviceLost : DeviceError::ResetFailed;
    return error_;
  }
  asic_.clock_start();
  surfaces_.resume();
  if (gart_shadow_.has_value()) gart_shadow_.value().restore();
  const DeviceError error = startup(true);
  if (error != DeviceError::None) [[unlikely]] {
    running_ = false;
    error_ = error;
    return error;
  }
  fence_ring_.value().clear_reset();
  return DeviceError::None;
}

void AmdR300Device::poll() {
  if (!line_attached_) (void)irq_.service();
  (void)fence_work_.pump();
  (void)common_irq_.pump();
}

void AmdR300Device::on_fence_work(void* context) {
  AmdR300Device* self = static_cast<AmdR300Device*>(context);
  if (self->fence_ring_.has_value()) (void)self->fence_ring_.value().process();
}

bool AmdR300Device::wait_ring_room(uint32_t words) {
  const uint32_t rounded = (words + kRingAlignWords - 1) & ~(kRingAlignWords - 1);
  amd_radeon::AmdRadeonRing& ring = cp_.ring();
  if (!ring.ready() || rounded >= ring.size_words()) [[unlikely]] return false;
  driver::ITimeSource& time = access_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    if (ring.free_words(cp_.read_rptr() & ring.mask()) - 1 >= rounded) return true;
    if (time.now_us() - start >= kRingRoomTimeoutUs) return false;   // a ring that does not drain: the CP is stuck
    poll();
    time.delay_us(kPollUs);
  }
}

bool AmdR300Device::emit_fence_locked(uint64_t* fence) {
  if (!running_ || !fence_ring_.has_value() || !wait_ring_room(kFenceWords)) [[unlikely]] return false;
  const uint64_t number = fence_ring_.value().next();
  if (cp_.emit_fence(fence_scratch_, static_cast<uint32_t>(number), host_path_cntl_) != CpStatus::Ok) [[unlikely]] {
    // The number exists and can never be written: everything outstanding is failed, as after a hang.
    fence_ring_.value().force_complete_failed();
    return false;
  }
  *fence = number;
  return true;
}

bool AmdR300Device::emit_fence(uint64_t* fence) {
  kernel::ScopedMutex guard(ring_lock_);
  return emit_fence_locked(fence);
}

bool AmdR300Device::submit_indirect_buffer(uint64_t gpu, uint32_t dwords, uint64_t* fence) {
  kernel::ScopedMutex guard(ring_lock_);
  if (!running_ || !wait_ring_room(kIndirectWords + kFenceWords)) [[unlikely]] return false;
  if (cp_.emit_indirect_buffer(gpu, dwords, test_scratch_) != CpStatus::Ok) [[unlikely]] return false;
  return emit_fence_locked(fence);
}

amd_radeon::FenceWait AmdR300Device::wait_fence(uint64_t fence, uint64_t timeout_us) {
  if (!fence_ring_.has_value()) [[unlikely]] return amd_radeon::FenceWait::Deadlock;
  amd_radeon::AmdRadeonFenceRing& ring = fence_ring_.value();
  driver::ITimeSource& time = access_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    poll();
    (void)ring.process();
    const amd_radeon::FenceWait now = ring.wait(fence, 0);   // answers at once: done, failed, or not yet
    if (now != amd_radeon::FenceWait::TimedOut) return now;
    bool locked = false;
    {
      kernel::ScopedMutex guard(ring_lock_);
      locked = running_ && fence_source_.has_value() && fence_source_.value().locked_up();
    }
    if (locked) [[unlikely]] return amd_radeon::FenceWait::Deadlock;
    if (time.now_us() - start >= timeout_us) return amd_radeon::FenceWait::TimedOut;
    time.delay_us(kPollUs);
  }
}

void AmdR300Device::drain_fences(uint64_t timeout_us) {
  if (!fence_ring_.has_value()) return;
  const uint64_t last = fence_ring_.value().last_emitted();
  if (last != 0 && wait_fence(last, timeout_us) != amd_radeon::FenceWait::Done) fence_ring_.value().force_complete_failed();
}

}  // namespace hardware::amd_r300
