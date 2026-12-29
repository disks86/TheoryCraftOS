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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"

namespace hardware::intel_skl {

namespace dsk = intel_display_skl;
using intel_mem::MemStatus;

namespace {
constexpr uint32_t kPciSubsystem = 0x2C;
constexpr uint8_t kClassBridge = 0x06, kSubclassIsa = 0x01;
constexpr PciAddress kHostBridge{0, 0, 0};

// The one place a window of the aperture becomes a view of bytes: the mapper mapped [aperture + GGTT address, + bytes) 1:1 for this
// object alone, and the view is dropped (release_scanout) before the GGTT range behind it is given back.
ByteView aperture_view(const MmioRegion& window) { return ByteView(reinterpret_cast<uint8_t*>(window.address()), window.length()); }
}  // namespace

const char* display_step_name(SklDisplayStep step) {
  switch (step) {
    case SklDisplayStep::None: return "not started";
    case SklDisplayStep::Disabled: return "switched off";
    case SklDisplayStep::Guest: return "GVT-g vGPU (the host's display)";
    case SklDisplayStep::Headless: return "headless part (OpRegion)";
    case SklDisplayStep::Identify: return "not a display version 9/10 part";
    case SklDisplayStep::OutOfMemory: return "out of memory";
    case SklDisplayStep::Initialize: return "nothing shown";
    case SklDisplayStep::Running: return "running";
  }
  return "unknown";
}

bool cpu_reports_hypervisor() {
#if defined(__x86_64__)
  uint32_t eax = 1, ebx = 0, ecx = 0, edx = 0;
  __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
  return (ecx >> 31) & 1u;
#else
  return false;
#endif
}

// ---------------------------------------------------------------- start and stop

SklDisplayStep IntelSklDisplay::finish(SklDisplayStep step) {
  stop();
  step_ = step;
  return step;
}

SklDisplayStep IntelSklDisplay::start() {
  if (step_ == SklDisplayStep::Running) return step_;
  if (!options_.enabled) return finish(SklDisplayStep::Disabled);
  const driver::DriverServices& services = resources_.services;
  IntelSklGt* gt = resources_.gt;
  if (!resources_.mmio || !resources_.config || !gt || !gt->running() || !services.allocator || !services.time || !services.pci)
      [[unlikely]] {
    return finish(SklDisplayStep::Identify);
  }
  // 15.8: a vGPU's display registers are the host's emulation; the guest shows its picture through the host.
  if (gt->vgpu()) return finish(SklDisplayStep::Guest);
  device_error_ = dsk::SklDisplayError::None;
  // A headless SKU must not be driven, not even read: the OpRegion says so before the display engine is touched.
  find_opregion();
  if (opregion_.has_value() && opregion_->headless()) return finish(SklDisplayStep::Headless);
  // 1.2 to 1.4 of the display document: the version and the fuses (DFSM names fused-off pipes, DMC).
  const IntelSklIdentity& identity = gt->identity();
  identify_status_ = dsk::identify(*resources_.mmio, identity.device_id, identity.revision, &info_);
  if (identify_status_ != dsk::IdentifyStatus::Ok || info_.version != display_version_of(identity)) [[unlikely]] {
    return finish(SklDisplayStep::Identify);
  }
  pch_ = find_pch();
  find_vbt();
  load_dmc();
  reset_stolen();
  bridge_config_.emplace(*services.pci, kHostBridge);
  dsk::IntelDisplaySklDeviceConfig c;
  c.allocator = services.allocator;
  c.registers = resources_.mmio;
  c.time = services.time;
  c.info = info_;
  c.pch = pch_;
  c.host = this;
  c.vbt = vbt_.has_value() ? vbt_->view() : ConstByteView();
  c.dmc = dmc_;
  c.opregion = opregion_.has_value() ? &*opregion_ : nullptr;
  // The VGA plane (12.16.9 there): the host bridge's and the GPU's decode; legacy I/O ports are not reachable from a unit (status file).
  c.vga.host_bridge_config = &*bridge_config_;
  c.vga.gpu_config = resources_.config;
  c.vga.io = nullptr;
  c.s0ix = options_.s0ix;
  c.name = identity.gemini_lake() ? "Intel Gen9.5 display (Gemini Lake)" : "Intel Gen9 display";
  device_ = UniquePointer<dsk::IntelDisplaySklDisplayDevice>::make(*services.allocator, c);
  if (!device_) [[unlikely]] return finish(SklDisplayStep::OutOfMemory);
  if (!device_->initialize()) [[unlikely]] {
    device_error_ = device_->last_error();
    return finish(SklDisplayStep::Initialize);
  }
  step_ = SklDisplayStep::Running;
  return step_;
}

void IntelSklDisplay::stop() {
  // The GT's thread half stops calling into this object first (outside the device's lock: see the lock order in the header).
  if (linked_ && resources_.gt) (void)resources_.gt->set_display(nullptr);
  linked_ = false;
  if (device_) device_->shutdown();
  __atomic_store_n(&routine_, static_cast<dsk::IIntelDisplaySklInterruptRoutine*>(nullptr), __ATOMIC_RELEASE);
  device_ = UniquePointer<dsk::IntelDisplaySklDisplayDevice>();
  release_scanout();
  opregion_.reset();
  opregion_space_ = nullptr;
  vbt_.reset();
  dmc_storage_.reset();
  dmc_ = ConstByteView();
  vbt_source_ = SklVbtSource::None;
  bridge_config_.reset();
  if (step_ == SklDisplayStep::Running) step_ = SklDisplayStep::None;
}

bool IntelSklDisplay::suspend() {
  if (!running()) return true;
  return device_->suspend() == dsk::SuspendStatus::Ok;
}

bool IntelSklDisplay::resume() {
  if (!running()) return true;
  return device_->resume() == dsk::SuspendStatus::Ok;
}

// ---------------------------------------------------------------- identification, OpRegion, VBT, DMC

dsk::PchType IntelSklDisplay::find_pch() const {
  // 1.5 of the display document: the ISA bridges (class 06, subclass 01) in bus order.
  dsk::IsaBridge bridges[kMaxIsaBridges];
  uint32_t count = 0;
  const IPciBus* pci = resources_.services.pci;
  const uint32_t devices = pci ? pci->device_count() : 0;
  for (uint32_t i = 0; i < devices && count < kMaxIsaBridges; ++i) {
    PciDeviceInfo d;
    if (!pci->pci_device(i, &d) || d.class_code != kClassBridge || d.subclass != kSubclassIsa) continue;
    const uint32_t subsystem = pci->read32(d.address, kPciSubsystem);
    bridges[count++] = dsk::IsaBridge{d.vendor_id, d.device_id, uint16_t(subsystem), uint16_t(subsystem >> 16)};
  }
  const bool guest = options_.virtual_machine >= 0 ? options_.virtual_machine != 0 : cpu_reports_hypervisor();
  return dsk::detect_pch(info_, ArrayView<const dsk::IsaBridge>(bridges, count), guest);
}

void IntelSklDisplay::find_opregion() {
  opregion_.reset();
  opregion_space_ = nullptr;
  const uint32_t asls = static_cast<uint32_t>(resources_.config->read(kPciAsls, 4));
  if (asls == 0 || asls == 0xFFFFFFFFu) return;   // no OpRegion (8.6.5 of the display document)
  driver::IRegisterSpace* space = driver::driver_register_space(resources_.services, asls, kOpRegionBytes, opregion_storage_);
  if (!space) [[unlikely]] return;
  opregion_.emplace(*space, *resources_.services.time, resources_.config);
  if (opregion_->parse() != dsk::OpRegionStatus::Ok) {
    opregion_.reset();   // no signature: as if there were none
    return;
  }
  opregion_space_ = space;
  opregion_physical_ = asls;
}

bool IntelSklDisplay::vbt_candidate(driver::IRegisterSpace& space, uint64_t offset, uint32_t size) {
  allocators::IAllocator& allocator = *resources_.services.allocator;
  vbt_.emplace(allocator);
  if (!dsk::IntelDisplaySklOpRegion::copy(space, offset, size, *vbt_)) {
    vbt_.reset();
    return false;
  }
  // 8.6.2: only a VBT that validates is handed on (the device takes it again).
  dsk::IntelDisplaySklVbt check(allocator, info_, pch_);
  if (check.take(vbt_->view()) != dsk::VbtError::None) {
    vbt_.reset();
    return false;
  }
  return true;
}

void IntelSklDisplay::find_vbt() {
  vbt_.reset();
  vbt_source_ = SklVbtSource::None;
  if (!opregion_.has_value() || !opregion_space_) return;   // the defaults of 8.6.6
  using Kind = dsk::OpRegionVbtLocation::Kind;
  const dsk::OpRegionVbtLocation location = opregion_->vbt_location();
  // 8.6.1 source 2: the raw VBT the OpRegion names (2.0: at a physical address; 2.1+: relative to the OpRegion), mapped by itself, then
  // mailbox 4.
  if ((location.kind == Kind::RawRelative || location.kind == Kind::RawPhysical) && location.size != 0) {
    uint64_t physical = location.address;
    const bool relative = location.kind == Kind::RawRelative;
    if (!relative || location.address <= UINT64_MAX - opregion_physical_) {
      if (relative) physical += opregion_physical_;
      driver::IRegisterSpace* raw = driver::driver_register_space(resources_.services, physical, location.size, raw_vbt_storage_);
      if (raw && vbt_candidate(*raw, 0, location.size)) {
        vbt_source_ = SklVbtSource::OpRegionRaw;
        return;
      }
    }
  }
  const uint32_t mailbox4 = (opregion_->has_asle_ext() ? dsk::IntelDisplaySklOpRegion::kMailbox5 : dsk::IntelDisplaySklOpRegion::kBytes) -
                            dsk::IntelDisplaySklOpRegion::kMailbox4;
  if (vbt_candidate(*opregion_space_, dsk::IntelDisplaySklOpRegion::kMailbox4, mailbox4)) vbt_source_ = SklVbtSource::OpRegionMailbox4;
}

void IntelSklDisplay::load_dmc() {
  dmc_storage_.reset();
  dmc_ = ConstByteView();
  // DisplaySkylakeAndLater 8.2: the platform's file (and its fallback); a fused-off DMC or a missing file: no DC5/DC6.
  driver::IFirmwareSource* firmware = resources_.services.firmware;
  const dsk::DmcFile file = dsk::dmc_file(info_);
  if (!firmware || !info_.has_dmc || file.name.empty()) return;
  dmc_storage_.emplace(*resources_.services.allocator);
  const StringView names[2] = {file.name, file.fallback};
  const uint32_t count = file.fallback.empty() ? 1u : 2u;
  if (!firmware->read_first(ArrayView<const StringView>(names, count), *dmc_storage_)) {
    dmc_storage_.reset();
    return;
  }
  dmc_ = dmc_storage_->view();
}

void IntelSklDisplay::reset_stolen() {
  // Section 4: stolen memory after its first 4 KiB, below the firmware's reserved area; offsets from the start of stolen memory.
  kernel::ScopedMutex lock(stolen_mutex_);
  stolen_live_ = 0;
  stolen_ready_ = false;
  uint64_t start = 0, bytes = 0;
  const uint64_t base = resources_.gt->stolen().stolen_base;
  if (resources_.gt->stolen_allocatable_range(&start, &bytes) && start >= base && stolen_.reset(start - base, bytes)) {
    stolen_ready_ = true;
  }
}

// ---------------------------------------------------------------- IIntelDisplaySklHost

bool IntelSklDisplay::scanout(dsk::IntelDisplaySklScanout* out) {
  if (scanout_bound_) {
    out->cpu = aperture_view(aperture_);
    out->ggtt = scanout_ggtt_;
    return true;
  }
  const driver::DriverServices& services = resources_.services;
  intel_mem::IntelMemGgtt* ggtt = resources_.gt ? resources_.gt->ggtt() : nullptr;
  if (!ggtt || !services.registers || resources_.aperture_base == 0) [[unlikely]] return false;
  const uint64_t aperture_bytes = resources_.gt->aperture_bytes();
  if (options_.scanout_bytes == 0 || options_.scanout_bytes > aperture_bytes) [[unlikely]] return false;
  const uint64_t bytes = (options_.scanout_bytes + kScanoutAlignment - 1) & ~(kScanoutAlignment - 1);
  if (bytes > aperture_bytes) [[unlikely]] return false;
  // Section 4: DMA memory below 2^39. The zeroes the allocation wrote go to memory now: the display reads it behind the CPU's caches,
  // and a dirty line written back later would land on top of the picture drawn through the aperture.
  if (!scanout_.allocate(*services.allocator, bytes, 4096, driver::DmaZone::Anywhere) || !dma_reachable(scanout_.bus(), scanout_.size()))
      [[unlikely]] {
    scanout_.release();
    return false;
  }
  scanout_.clean();
  // 9.3 and section 12: uncached from the GPU's point of view, in the mappable range (the CPU draws through the aperture).
  intel_mem::GgttPlacement placement;
  placement.mappable = true;
  placement.alignment = kScanoutAlignment;
  placement.cache = intel_mem::CacheLevel::Uncached;
  uint64_t address = 0;
  if (ggtt->allocate(bytes, placement, &address) != MemStatus::Ok) [[unlikely]] {
    scanout_.release();
    return false;
  }
  if (address > aperture_bytes - bytes) [[unlikely]] {
    (void)ggtt->release(address);   // never bound
    scanout_.release();
    return false;
  }
  if (ggtt->bind_contiguous(address, scanout_.bus(), bytes, intel_mem::CacheLevel::Uncached) != MemStatus::Ok) [[unlikely]] {
    (void)ggtt->release(address);
    scanout_.release();
    return false;
  }
  scanout_ggtt_ = address;
  scanout_bound_ = true;
  // The CPU's view: the aperture at the GGTT address (uncached device memory; write-combining where the mapper can).
  MmioRegion window;
  if (!services.registers->map_registers(resources_.aperture_base + address, bytes, &window) || window.length() < bytes) [[unlikely]] {
    release_scanout();
    return false;
  }
  write_combined_ = services.registers->combine_writes(resources_.aperture_base + address, bytes);
  aperture_ = window;
  out->cpu = aperture_view(aperture_);
  out->ggtt = scanout_ggtt_;
  return true;
}

void IntelSklDisplay::release_scanout() {
  intel_mem::IntelMemGgtt* ggtt = resources_.gt ? resources_.gt->ggtt() : nullptr;
  if (scanout_bound_ && ggtt) {
    // The entries back to the scratch page before the memory is freed: a late fetch of the plane cannot reach reused memory.
    (void)ggtt->unbind(scanout_ggtt_, scanout_.size());
    (void)ggtt->release(scanout_ggtt_);
  }
  scanout_bound_ = false;
  aperture_ = MmioRegion();
  scanout_ggtt_ = 0;
  write_combined_ = false;
  scanout_.release();
}

dsk::IFbcStolenMemory* IntelSklDisplay::fbc_stolen_memory() {
  kernel::ScopedMutex lock(stolen_mutex_);
  return stolen_ready_ ? this : nullptr;
}

bool IntelSklDisplay::attach_interrupt(dsk::IIntelDisplaySklInterruptRoutine& routine) {
  // Called under the device's lock, while the GT has no link yet: set_display() takes the GT's link mutex, and no thread half holding
  // it can be waiting for the device's lock (it would need the link). A second attach (after a shutdown) keeps the link.
  __atomic_store_n(&routine_, &routine, __ATOMIC_RELEASE);
  if (linked_) return true;
  if (!resources_.gt || resources_.gt->set_display(this) != MemStatus::Ok) [[unlikely]] {
    __atomic_store_n(&routine_, static_cast<dsk::IIntelDisplaySklInterruptRoutine*>(nullptr), __ATOMIC_RELEASE);
    return false;
  }
  linked_ = true;
  return true;
}

void IntelSklDisplay::detach_interrupt() {
  // Only the routine: the link is cut by stop() (never under the device's lock).
  __atomic_store_n(&routine_, static_cast<dsk::IIntelDisplaySklInterruptRoutine*>(nullptr), __ATOMIC_RELEASE);
}

void IntelSklDisplay::request_service() {
  if (resources_.gt) resources_.gt->request_display_service();
}

// ---------------------------------------------------------------- IFbcStolenMemory

uint64_t IntelSklDisplay::stolen_size() const { return resources_.gt ? resources_.gt->stolen().stolen_bytes : 0; }

bool IntelSklDisplay::allocate(uint64_t bytes, uint64_t alignment, uint64_t end, uint64_t* offset) {
  kernel::ScopedMutex lock(stolen_mutex_);
  if (!stolen_ready_) [[unlikely]] return false;
  const Optional<uint64_t> at = stolen_.allocate(bytes, alignment);
  if (!at.has_value()) return false;
  // First fit from the bottom: if the lowest fitting block ends above `end`, no other one ends below it.
  if (at.value() > end || bytes > end - at.value()) {
    (void)stolen_.release(at.value());
    return false;
  }
  ++stolen_live_;
  *offset = at.value();
  return true;
}

void IntelSklDisplay::release(uint64_t offset) {
  kernel::ScopedMutex lock(stolen_mutex_);
  if (stolen_ready_ && stolen_.release(offset)) --stolen_live_;
}

// ---------------------------------------------------------------- interrupts

void IntelSklDisplay::service(uint32_t master_bits) {
  if ((master_bits & irq::kMasterGtGroups) == 0) return;
  __atomic_add_fetch(&deferred_, 1u, __ATOMIC_RELAXED);
  if (resources_.gt) resources_.gt->defer_interrupts(master_bits);
}

bool IntelSklDisplay::display_interrupt() {
  dsk::IIntelDisplaySklInterruptRoutine* routine = __atomic_load_n(&routine_, __ATOMIC_ACQUIRE);
  if (!routine) return false;
  // The routine ends by enabling the master, whether the interrupt was the display's or not, unless the device is gone.
  return routine->display_interrupt();
}

void IntelSklDisplay::display_service() {
  if (__atomic_load_n(&routine_, __ATOMIC_ACQUIRE) && device_) device_->service();
}

}  // namespace hardware::intel_skl
