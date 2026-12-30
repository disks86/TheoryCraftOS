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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmwareNames.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
namespace mf = nv_memfifo;
namespace nf = nv_falcon;

constexpr uint32_t kPage = 4096;
constexpr uint32_t kInstanceBlockBytes = 4096;

// The ACR files in NvTegraAcrFile order (NvTegraAcr.hpp), for the name in the status.
constexpr nf::NvFalconFirmwareFile kAcrFiles[kAcrFileCount] = {
    nf::NvFalconFirmwareFile::AcrBootloader,   nf::NvFalconFirmwareFile::AcrLoad,   nf::NvFalconFirmwareFile::PmuDesc,
    nf::NvFalconFirmwareFile::PmuImage,        nf::NvFalconFirmwareFile::PmuSig,    nf::NvFalconFirmwareFile::FecsBootloader,
    nf::NvFalconFirmwareFile::FecsInst,        nf::NvFalconFirmwareFile::FecsData,  nf::NvFalconFirmwareFile::FecsSig,
    nf::NvFalconFirmwareFile::GpccsBootloader, nf::NvFalconFirmwareFile::GpccsInst, nf::NvFalconFirmwareFile::GpccsData,
    nf::NvFalconFirmwareFile::GpccsSig,
};

constexpr const char* kStepNames[] = {"running", "configuration", "power", "clocks", "frequency scaling", "mc/privring/ltc", "instance memory",
                                      "firmware",  "secure boot",   "graphics engine", "golden context", "interrupts"};

const char* errno_name(int error) {
  switch (error) {
    case E::kEperm: return "EPERM";
    case E::kEnoent: return "ENOENT";
    case E::kEio: return "EIO";
    case E::kEnomem: return "ENOMEM";
    case E::kEbusy: return "EBUSY";
    case E::kEnodev: return "ENODEV";
    case E::kEinval: return "EINVAL";
    case E::kEtimedout: return "ETIMEDOUT";
    case E::kErange: return "ERANGE";
    case E::kEproto: return "EPROTO";
    default: return "error";
  }
}

}  // namespace

const char* nv_tegra_gpu_step_name(NvTegraGpuStep step) {
  const uint32_t index = static_cast<uint32_t>(step);
  return index < sizeof(kStepNames) / sizeof(kStepNames[0]) ? kStepNames[index] : "?";
}

NvTegraGpuDevice::NvTegraGpuDevice(allocators::IAllocator& allocator)
    : allocator_(allocator), memory_(allocator), space_(allocator, memory_), netlist_(allocator), golden_(allocator) {
  (void)status_.assign("stopped");
}

// ---- Life cycle ----

int NvTegraGpuDevice::start(const Config& config) {
  {
    kernel::ScopedMutex guard(lock_);
    if (started_ || chip_) [[unlikely]] return E::kEbusy;   // once per object: stop() is final
    if (const int error = describe(config); error != 0) [[unlikely]] return error;
    if (const int error = load_firmware(); error != 0) [[unlikely]] return error;
    if (const int error = hardware_up(); error != 0) [[unlikely]] return error;
  }
  if (const int error = quiesce_up(); error != 0) [[unlikely]] {
    kernel::ScopedMutex guard(lock_);
    hardware_down();
    return fail(NvTegraGpuStep::Interrupts, "the deferred work could not be set up", error);
  }
  kernel::ScopedMutex guard(lock_);
  started_ = running_ = true;
  failed_step_ = NvTegraGpuStep::None;
  write_running_status("running: ");
  return 0;
}

void NvTegraGpuDevice::stop() {
  if (!started_) return;
  quiesce_down();
  kernel::ScopedMutex guard(lock_);
  if (running_) hardware_down();
  running_ = started_ = false;
  netlist_.clear();
  golden_.clear();
  backend_.reset();
  (void)status_.assign("stopped");
}

int NvTegraGpuDevice::suspend() {
  if (!started_) [[unlikely]] return E::kEbusy;
  if (!running_) return 0;
  quiesce_down();
  kernel::ScopedMutex guard(lock_);
  hardware_down();
  running_ = false;
  (void)status_.assign("suspended");
  return 0;
}

int NvTegraGpuDevice::resume() {
  if (!started_) [[unlikely]] return E::kEbusy;
  if (running_) return 0;
  {
    kernel::ScopedMutex guard(lock_);
    if (const int error = hardware_up(); error != 0) [[unlikely]] return error;
  }
  if (const int error = quiesce_up(); error != 0) [[unlikely]] {
    kernel::ScopedMutex guard(lock_);
    hardware_down();
    return fail(NvTegraGpuStep::Interrupts, "the deferred work could not be set up", error);
  }
  kernel::ScopedMutex guard(lock_);
  running_ = true;
  failed_step_ = NvTegraGpuStep::None;
  write_running_status("running (resumed): ");
  return 0;
}

// What the node and the services allow; the one-time set-up of the parts. Under lock_.
int NvTegraGpuDevice::describe(const Config& config) {
  if (!config.device || !config.bar0 || !config.resources || !config.time || !config.firmware) [[unlikely]] {
    return fail(NvTegraGpuStep::Config, "a service is missing", E::kEinval);
  }
  const NvTegraGpuChipInfo* chip = gpu_chip_by_compatible(*config.device);
  if (!chip || !chip->section_7_7) [[unlikely]] return fail(NvTegraGpuStep::Config, "not a GK20A, GM20B or GP10B node", E::kEinval);
  Config c = config;
  if (chip->chip == NvTegraGpuChip::Gk20a) c.secure_boot = false;   // no ACR on GK20A (8.5)
  if (chip->chip == NvTegraGpuChip::Gp10b && !c.secure_boot) [[unlikely]] {
    return fail(NvTegraGpuStep::Config, "GP10B boots its falcons only through the ACR", E::kEinval);
  }
  config_ = c;
  chip_ = chip;

  NvTegraGpu::Config power;
  power.device = c.device;
  power.bar0 = c.bar0;
  power.resources = c.resources;
  power.time = c.time;
  power.fuses = c.fuses;
  power.pmc = c.pmc;
  if (!gpu_.initialize(power)) [[unlikely]] return fail(NvTegraGpuStep::Config, "BAR0 too short for the GPU's registers", E::kEinval);
  NvTegraGpuUnits::Config units;
  units.bar0 = c.bar0;
  units.time = c.time;
  units.chip = chip->chip;
  units.stream_id = c.stream_id;
  if (!units_.initialize(units)) [[unlikely]] return fail(NvTegraGpuStep::Config, "BAR0 too short for mc, privring and ltc", E::kEinval);

  // The falcons (FECS and GPCCS always; the PMU for the ACR).
  nf::NvFalconChip falcon_chip;
  nf::NvFalconConfig fecs, gpccs, pmu;
  if (!nf::nv_falcon_chip(chip->chip_id, &falcon_chip) || nf::nv_falcon_config(falcon_chip, nf::NvFalconEngine::Fecs, {}, &fecs) != nf::NvFalconStatus::Ok ||
      nf::nv_falcon_config(falcon_chip, nf::NvFalconEngine::Gpccs, {}, &gpccs) != nf::NvFalconStatus::Ok) [[unlikely]] {
    return fail(NvTegraGpuStep::Config, "the falcon unit does not know this chip", E::kEinval);
  }
  fecs_.emplace(*c.bar0, *c.time, fecs);
  gpccs_.emplace(*c.bar0, *c.time, gpccs);
  if (c.secure_boot) {
    if (nf::nv_falcon_config(falcon_chip, nf::NvFalconEngine::Pmu, {}, &pmu) != nf::NvFalconStatus::Ok) [[unlikely]] {
      return fail(NvTegraGpuStep::Config, "the falcon unit has no PMU for this chip", E::kEinval);
    }
    pmu_.emplace(*c.bar0, *c.time, pmu);
    pmu_interrupt_bit_ = pmu.pmc_interrupt;
    acr_.emplace(allocator_, pmu_.value(), chip->chip);
    if (!acr_->initialize(&acr_memory_)) [[unlikely]] return fail(NvTegraGpuStep::Config, "the ACR refused this chip", E::kEinval);
  }
  NvTegraGr::Config gr;
  gr.bar0 = c.bar0;
  gr.time = c.time;
  gr.chip = chip->chip;
  gr.units = &units_;
  gr.fecs = &fecs_.value();
  gr.gpccs = &gpccs_.value();
  gr.secure_boot = c.secure_boot;
  if (!gr_.initialize(gr)) [[unlikely]] return fail(NvTegraGpuStep::Config, "the graphics engine refused its configuration", E::kEinval);

  // The shader compiler of the chip's generation (SM 3.2, 5.3, 6.2).
  nv_isa::Generation generation;
  if (!nv_isa::generation_for_chipset(chip->chip_id, &generation)) [[unlikely]] {
    return fail(NvTegraGpuStep::Config, "the shader unit does not know this chip", E::kEinval);
  }
  generation_.emplace(generation);
  backend_.emplace(allocator_, generation_.value());

  // The stall line (4.4) and the MC hold-off the fast routine writes.
  const driver::PlatformInterrupt* line = c.device->interrupt("stall");
  if (!line && c.device->interrupt_count != 0) line = &c.device->interrupts[0];
  line_attached_ = false;
  if (line) {
    line_ = line->number;
    line_level_ = line->level;
    line_high_ = line->active_high;
  }
  if (chip->chip == NvTegraGpuChip::Gp10b) {
    disarm_offset_ = kGpuPmcIntrEnClear0;
    disarm_value_ = 0xffffffffu;
  } else {
    disarm_offset_ = kGpuPmcIntrEn0;
    disarm_value_ = 0;
  }
  return 0;
}

// 4. The gr netlist and the ACR's files, read once. Under lock_.
int NvTegraGpuDevice::load_firmware() {
  uint32_t falcons = NvTegraGrNetlist::kAllFalcons;
  if (config_.secure_boot) falcons = chip_->chip == NvTegraGpuChip::Gm20b ? NvTegraGrNetlist::kGpccsOnly : 0;
  if (const int error = netlist_.load(*config_.firmware, chip_->chip, falcons); error != 0) [[unlikely]] {
    FixedString<64> name;
    const bool named = nv_tegra_gr_file_name(chip_->chip, netlist_.missing(), &name);
    const char* what = error == E::kEnoent ? "no firmware: " : "bad firmware: ";
    status_.clear();
    (void)status_.append(what);
    (void)status_.append(named ? name.c_str() : "gr netlist");
    failed_step_ = NvTegraGpuStep::Firmware;
    return error;
  }
  if (acr_.has_value()) {
    if (const int error = acr_->load_firmware(*config_.firmware); error != 0) [[unlikely]] {
      netlist_.clear();
      status_.clear();
      (void)status_.append(error == E::kEnoent ? "no firmware: " : "bad firmware: ");
      nf::NvFalconChip falcon_chip;
      nf::NvFalconFirmwareNames names;
      const uint32_t index = static_cast<uint32_t>(acr_->missing());
      if (index < kAcrFileCount && nf::nv_falcon_chip(chip_->chip_id, &falcon_chip) &&
          nf::nv_falcon_firmware_names(falcon_chip, kAcrFiles[index], &names) == nf::NvFalconStatus::Ok && names.count != 0) {
        (void)status_.append(names.names[0]);
      } else {
        (void)status_.append("ACR files");
      }
      failed_step_ = NvTegraGpuStep::Firmware;
      return error;
    }
  }
  return 0;
}

// Steps 1-3, 5 and 6. On failure everything done is undone. Under lock_.
int NvTegraGpuDevice::hardware_up() {
  failed_step_ = NvTegraGpuStep::None;
  if (const int error = gpu_.power_up(); error != 0) [[unlikely]] return fail(NvTegraGpuStep::Power, gpu_.status(), error);
  if (const int error = gpu_.clocks_init(); error != 0) [[unlikely]] {
    const char* why = error == E::kEnodev ? "no speedo from the SoC fuses (R14)" : gpu_.status();
    hardware_down();
    return fail(NvTegraGpuStep::Clocks, why, error);
  }
  if (const int error = gpu_.scaling_init(); error != 0) [[unlikely]] {
    hardware_down();
    return fail(NvTegraGpuStep::Scaling, "the idle counters", error);
  }
  if (const int error = units_.init(); error != 0) [[unlikely]] {
    hardware_down();
    return fail(NvTegraGpuStep::Units, error == E::kEtimedout ? "the priv ring did not start" : "no usable LTC", error);
  }
  units_ready_ = true;
  units_.mc_hold_off();   // nothing delivered until step 7
  if (const int error = memory_up(); error != 0) [[unlikely]] {
    hardware_down();
    return fail(NvTegraGpuStep::Memory, "instance memory or the MMU set-up", error);
  }
  if (acr_.has_value()) {
    if (const int error = acr_->boot(); error != 0) [[unlikely]] {
      hardware_down();
      return fail(NvTegraGpuStep::SecureBoot, error == E::kErange ? "the WPR blob does not fit the carve-out" : "the ACR or the PMU failed", error);
    }
  }
  if (const int error = gr_.discover(); error != 0) [[unlikely]] {
    hardware_down();
    return fail(NvTegraGpuStep::Gr, "unit counts out of range", error);
  }
  if (const int error = gr_.init(netlist_); error != 0) [[unlikely]] {
    hardware_down();
    return fail(NvTegraGpuStep::Gr, "GR init", error);
  }
  if (const int error = gr_.start(netlist_); error != 0) [[unlikely]] {
    hardware_down();
    return fail(NvTegraGpuStep::Gr, "the FECS/GPCCS start", error);
  }
  if (const int error = golden_context(); error != 0) [[unlikely]] {
    hardware_down();
    return fail(NvTegraGpuStep::Golden, "the golden context", error);
  }
  return 0;
}

// Undoes whatever hardware_up() did, in reverse. Under lock_.
void NvTegraGpuDevice::hardware_down() {
  if (units_ready_) units_.mc_hold_off();
  // The PMU is stopped (if it runs) and the WPR blob and the HS copy are given back: they live in the kernel space, which goes next. The files stay.
  if (acr_.has_value()) acr_->shutdown();
  for (Mapped& buffer : acr_buffers_) free_mapped(buffer);
  free_mapped(acr_instance_);
  space_.shutdown();
  memory_.shutdown();
  units_ready_ = false;
  gpu_.power_down();
}

// 3. Instance memory, fb_init, the kernel space and the ACR instance block. Under lock_.
int NvTegraGpuDevice::memory_up() {
  NvTegraGpuMemory::Config m;
  m.chip = chip_->chip;
  m.iommu = config_.iommu;
  m.cpu = config_.iommu ? config_.cpu : nullptr;
  m.l2 = &units_;
  if (!memory_.initialize(m)) [[unlikely]] return E::kEinval;
  if (const int error = memory_.fb_init(*config_.bar0); error != 0) [[unlikely]] return error;
  // Identity mapping: GPU addresses are below 1 << iommu_bit without an IOMMU and have that bit set with one, so [0, 2 << iommu_bit) holds both.
  const uint64_t bytes = uint64_t{2} << memory_.iommu_bit();
  if (!space_.initialize(memory_.memfifo(), memory_.space_config(0, bytes))) [[unlikely]] return E::kEnomem;
  if (acr_.has_value()) {
    if (const int error = allocate_mapped(kInstanceBlockBytes, kPage, &acr_instance_); error != 0) [[unlikely]] return error;
    if (const int error = memory_.bind_instance(acr_instance_.object, space_); error != 0) [[unlikely]] return error;
  }
  return 0;
}

int NvTegraGpuDevice::allocate_mapped(uint64_t bytes, uint32_t align, Mapped* out) {
  *out = Mapped();
  if (const int error = memory_.allocate(bytes, align < kPage ? kPage : align, &out->object); error != 0) [[unlikely]] {
    out->object = nullptr;
    return error;
  }
  mf::NvMemFifoMapRequest request;
  request.va = out->object->gpu_address;
  request.bytes = out->object->bytes;
  request.aperture = mf::NvMemFifoAperture::SystemNonCoherent;   // 9.4: the only aperture the integrated GPUs' PTEs use
  request.physical = out->object->gpu_address;
  request.page_shift = 12;
  if (space_.map(request) != mf::NvMemFifoMapResult::Done) [[unlikely]] {
    (void)memory_.free(out->object);
    *out = Mapped();
    return E::kEnomem;
  }
  out->mapped = true;
  if (const int error = invalidate_space(); error != 0) [[unlikely]] {
    free_mapped(*out);
    return error;
  }
  return 0;
}

void NvTegraGpuDevice::free_mapped(Mapped& mapped) {
  if (!mapped.object) return;
  if (mapped.mapped) {
    (void)space_.unmap(mapped.object->gpu_address, mapped.object->bytes);
    (void)invalidate_space();   // (a timeout leaves stale translations of a range nothing uses any more)
  }
  if (mapped.acquired) (void)memory_.release(mapped.object, NvTegraGpuAccess::ReadWrite);
  (void)memory_.free(mapped.object);
  mapped = Mapped();
}

// MemoryAndFifo 6.4: every VA of the kernel space's PDB, once the GPU may have walked it.
int NvTegraGpuDevice::invalidate_space() {
  const Optional<mf::NvMemFifoPdb> pdb = space_.pdb();
  if (!pdb.has_value()) [[unlikely]] return E::kEinval;
  const mf::NvMemFifoWait wait =
      mf::nvmf_tlb_invalidate(memory_.memfifo(), *config_.bar0, *config_.time, pdb.value().aperture, pdb.value().address, mf::nvmf_invalidate_from_type(1));
  if (wait == mf::NvMemFifoWait::Ok) return 0;
  return wait == mf::NvMemFifoWait::Timeout ? E::kEtimedout : E::kEio;
}

// 6. The golden context on a temporary channel (11.4; NvTegraGr::generate_golden). Under lock_.
int NvTegraGpuDevice::golden_context() {
  Mapped instance, context, pool, bundle, attrib;
  int error = allocate_mapped(kInstanceBlockBytes, kPage, &instance);
  if (error == 0) error = allocate_mapped(uint64_t{kGrContextReserved} + gr_.context_size(), kPage, &context);
  if (error == 0) error = allocate_mapped(gr_.page_pool_bytes(), kPage, &pool);
  if (error == 0) error = allocate_mapped(gr_.bundle_bytes(), kPage, &bundle);
  if (error == 0) error = allocate_mapped(gr_.attrib_bytes(), kPage, &attrib);
  if (error == 0) error = memory_.bind_instance(instance.object, space_);
  if (error == 0) {
    NvTegraGrGoldenTarget target;
    target.memory = &memory_;
    target.instance = instance.object;
    target.context = context.object;
    target.context_va = context.object->gpu_address;
    target.buffers.page_pool = pool.object->gpu_address;
    target.buffers.bundle = bundle.object->gpu_address;
    target.buffers.attrib = attrib.object->gpu_address;
    error = gr_.generate_golden(netlist_, target, golden_);
  }
  Mapped* const all[] = {&attrib, &bundle, &pool, &context, &instance};
  for (Mapped* mapped : all) free_mapped(*mapped);
  return error;
}

// ---- The ACR's memory ----

int NvTegraGpuDevice::AcrMemory::allocate(uint64_t bytes, uint64_t align, NvTegraAcrBuffer* out) {
  NvTegraGpuDevice& d = device_;
  if (bytes == 0 || align > kGpuImemMaxAlign || (align & (align - 1)) != 0) [[unlikely]] return E::kEinval;
  for (uint32_t i = 0; i < kGpuAcrBuffers; ++i) {
    Mapped& slot = d.acr_buffers_[i];
    if (slot.object) continue;
    if (const int error = d.allocate_mapped(bytes, static_cast<uint32_t>(align), &slot); error != 0) [[unlikely]] return E::kEnomem;
    ByteView view;
    if (d.memory_.acquire(slot.object, NvTegraGpuAccess::ReadWrite, &view) != 0) [[unlikely]] {
      d.free_mapped(slot);
      return E::kEnomem;
    }
    slot.acquired = true;
    out->cpu = view.first(bytes);
    out->gpu_address = slot.object->gpu_address;
    out->handle = i + 1;
    return 0;
  }
  return E::kEnomem;
}

void NvTegraGpuDevice::AcrMemory::free(const NvTegraAcrBuffer& buffer) {
  if (buffer.handle == 0 || buffer.handle > kGpuAcrBuffers) [[unlikely]] return;
  device_.free_mapped(device_.acr_buffers_[buffer.handle - 1]);
}

uint64_t NvTegraGpuDevice::AcrMemory::instance_address() const {
  return device_.acr_instance_.object ? device_.acr_instance_.object->gpu_address : 0;
}

// ---- Interrupts and scaling ----

uint32_t NvTegraGpuDevice::allowed_sources() const {
  uint32_t bits = kGpuMcIntrPrivring | kGpuMcIntrLtc;
  if (acr_.has_value()) bits |= pmu_interrupt_bit_;
  return bits;
}

// 7 and 8. Not under lock_ (the work's thread takes it).
int NvTegraGpuDevice::quiesce_up() {
  {
    kernel::ScopedMutex guard(lock_);
    if (units_.mc_allow(0, allowed_sources()) != 0) [[unlikely]] return E::kEinval;
    last_scaling_us_ = config_.time->now_us();
  }
  (void)work_.start("nv-tegra-gpu", &on_work, this);   // no thread: poll() pumps it
  line_attached_ = false;
  if (config_.interrupts && config_.device->interrupt_count != 0) {
    line_attached_ = config_.interrupts->attach(line_, line_level_, line_high_, &on_interrupt, this, "nv-tegra-gpu");
  }
  __atomic_store_n(&scaling_stop_, false, __ATOMIC_RELEASE);
  scaling_thread_ = config_.scaling_thread ? kernel::spawn(&scaling_main, this, "nv-tegra-gpu-scaling") : nullptr;
  kernel::ScopedMutex guard(lock_);
  __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
  units_.mc_arm();
  return 0;
}

// Not under lock_: joins the threads that take it.
void NvTegraGpuDevice::quiesce_down() {
  if (scaling_thread_) {
    __atomic_store_n(&scaling_stop_, true, __ATOMIC_RELEASE);
    (void)kernel::join(scaling_thread_, 0);
    scaling_thread_ = nullptr;
  }
  {
    kernel::ScopedMutex guard(lock_);
    __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
    if (units_ready_) units_.mc_hold_off();
  }
  if (line_attached_) {
    config_.interrupts->detach(line_, &on_interrupt, this);
    line_attached_ = false;
  }
  work_.stop();
}

// The fast routine (interrupt context): registers and atomics only.
bool NvTegraGpuDevice::on_interrupt(void* context) {
  NvTegraGpuDevice& d = *static_cast<NvTegraGpuDevice*>(context);
  if (!__atomic_load_n(&d.armed_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t pending = d.config_.bar0->read32(kGpuPmcIntr0);
  if (pending == 0 || pending == 0xffffffffu) return false;   // not ours, or the GPU is gone
  d.config_.bar0->write32(d.disarm_offset_, d.disarm_value_);   // the line drops until the deferred work arms the MC again
  d.work_.signal();
  return true;
}

void NvTegraGpuDevice::on_work(void* context) {
  NvTegraGpuDevice& d = *static_cast<NvTegraGpuDevice*>(context);
  kernel::ScopedMutex guard(d.lock_);
  d.service_locked();
}

// PMC_INTR(0) with the MC held off: PRIVRING and LTC to the units, the PMU's bit to the RTOS queue; the rest is not ours (masked, counted).
void NvTegraGpuDevice::service_locked() {
  if (!running_ && !__atomic_load_n(&armed_, __ATOMIC_ACQUIRE)) return;
  if (!units_ready_) return;
  units_.mc_hold_off();
  const uint32_t pending = units_.mc_pending(0);
  if (pending != 0 && pending != 0xffffffffu) {
    uint32_t left = pending & ~units_.service(pending);
    if ((left & pmu_interrupt_bit_) != 0 && acr_.has_value()) {
      (void)acr_->pmu_interrupt();   // (an RTOS protocol error is the waiting sender's to report)
      left &= ~pmu_interrupt_bit_;
    }
    __atomic_fetch_add(&interrupts_serviced_, 1, __ATOMIC_RELAXED);
    if (left != 0) {
      __atomic_fetch_add(&interrupts_unhandled_, 1, __ATOMIC_RELAXED);
      (void)units_.mc_disallow(0, left);   // a source nothing here services would hold the line asserted
    }
  }
  if (__atomic_load_n(&armed_, __ATOMIC_ACQUIRE)) units_.mc_arm();
}

void NvTegraGpuDevice::scaling_locked() {
  if (!running_) return;
  const uint64_t now = config_.time->now_us();
  if (now - last_scaling_us_ < uint64_t{kGpuScalingIntervalMs} * 1000) return;
  last_scaling_us_ = now;
  __atomic_fetch_add(&scaling_steps_, 1, __ATOMIC_RELAXED);
  if (gpu_.scaling_step() != 0) [[unlikely]] __atomic_fetch_add(&scaling_failures_, 1, __ATOMIC_RELAXED);
}

void NvTegraGpuDevice::scaling_main(void* context) {
  NvTegraGpuDevice& d = *static_cast<NvTegraGpuDevice*>(context);
  while (!__atomic_load_n(&d.scaling_stop_, __ATOMIC_ACQUIRE)) {
    d.config_.time->delay_us(uint64_t{kGpuScalingIntervalMs} * 1000);
    if (__atomic_load_n(&d.scaling_stop_, __ATOMIC_ACQUIRE)) return;
    kernel::ScopedMutex guard(d.lock_);
    d.scaling_locked();
  }
}

void NvTegraGpuDevice::poll() {
  if (!work_.threaded()) (void)work_.pump();
  kernel::ScopedMutex guard(lock_);
  if (!running_) return;
  if (!line_attached_ && config_.bar0->read32(kGpuPmcIntr0) != 0) service_locked();
  if (!scaling_thread_) scaling_locked();
}

// ---- Status ----

int NvTegraGpuDevice::fail(NvTegraGpuStep step, const char* detail, int error) {
  failed_step_ = step;
  status_.clear();
  (void)status_.append(nv_tegra_gpu_step_name(step));
  (void)status_.append(": ");
  (void)status_.append(detail ? detail : "");
  (void)status_.append(" (");
  (void)status_.append(errno_name(error));
  (void)status_.append(")");
  return error;
}

void NvTegraGpuDevice::write_running_status(const char* prefix) {
  status_.clear();
  (void)status_.append(prefix);
  (void)status_.append(chip_->name);
  (void)status_.append(", ");
  (void)status_.append_uint(gr_.topology().gpc_count);
  (void)status_.append(" GPC ");
  (void)status_.append_uint(gr_.topology().tpc_total);
  (void)status_.append(" TPC, ");
  (void)status_.append_uint(gpu_.pstates().count);
  (void)status_.append(" pstates, ");
  (void)status_.append(config_.secure_boot ? "secure boot, " : "");
  (void)status_.append(memory_.iommu() ? "IOMMU, " : "");
  (void)status_.append(line_attached_ ? "interrupts" : "polled");
  if (backend_.has_value()) {
    (void)status_.append(", shaders: ");
    (void)status_.append(backend_->name());
  }
}

}  // namespace hardware::nv_tegra
