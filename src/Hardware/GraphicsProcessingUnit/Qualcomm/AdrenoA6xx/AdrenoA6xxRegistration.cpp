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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegistration.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"

namespace hardware::adreno_a6xx {

namespace {

constexpr StringView kCompatible[] = {kGpuCompatible};
constexpr const char* kLineName = "adreno-a6xx";

void append_hex(FixedString<160>& text, uint32_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  (void)text.append("0x");
  for (int shift = 28; shift >= 0; shift -= 4) (void)text.push_back(kDigits[(value >> shift) & 0xF]);
}

}  // namespace

bool smmu_layout(uint32_t idr1, uint64_t window_bytes, uint32_t bank, SmmuLayout* out) {
  const uint64_t page = (idr1 & smmu::kIdr1PageSize64K) != 0 ? 0x10000 : 0x1000;
  const uint64_t pages = uint64_t{1} << (((idr1 >> smmu::kIdr1NumPageShift) & smmu::kIdr1NumPageMask) + 1);
  const uint32_t banks = idr1 & smmu::kIdr1NumCbMask;
  if (bank >= banks) [[unlikely]] return false;
  // The banks start after the NUMPAGE global pages; bank n is page NUMPAGE + n. At most 256 pages of 64 KiB: no overflow.
  const uint64_t offset = (pages + bank) * page;
  if (offset > window_bytes || window_bytes - offset < adreno_cs::cb::kBankBytes || window_bytes < 2 * page) [[unlikely]] return false;
  out->page_bytes = page;
  out->global1 = page;
  out->bank = offset;
  out->banks = banks;
  return true;
}

AdrenoA6xxProbe::AdrenoA6xxProbe(const ChipEntry& chip) {
  (void)name_.append("Qualcomm Adreno ");
  (void)name_.append(chip.name);
}

AdrenoA6xxInstance::AdrenoA6xxInstance(const driver::DriverBindContext& context, const GpuDescription& description, ProbeError probe_error)
    : services_(context.services), device_(*context.platform_device), description_(description), probe_error_(probe_error),
      process_spaces_(*context.services.allocator), probe_(*description.chip.entry) {
  (void)name_.append("Qualcomm Adreno ");
  (void)name_.append(description.chip.entry->name);
  (void)status_.assign("not started");
}

bool AdrenoA6xxInstance::fail(const char* why, const char* detail) {
  tear_down();
  (void)status_.assign(why);
  if (detail) (void)status_.append(detail);
  return false;
}

void AdrenoA6xxInstance::tear_down() {
  if (irq_attached_) {
    services_.interrupts->detach(description_.interrupt->number, &AdrenoA6xxGpu::interrupt_routine, gpu_.get());
    irq_attached_ = false;
  }
  if (gpu_) gpu_->stop();
  gpu_ = UniquePointer<AdrenoA6xxGpu>();
  power_ = UniquePointer<AdrenoA6xxWrapperPower>();
  if (sqe_loaded_ && memory_) sqe_.release(*memory_);
  sqe_loaded_ = false;
  // The buffers are unmapped (with a TLB flush through the bank) while the bank is still there; the GPU is powered down by now, so the bank's
  // TTBR1 is not walked again until the next start programs it afresh.
  memory_ = UniquePointer<AdrenoA6xxGpuMemory>();
  if (space_) space_->set_tlb(nullptr);
  space_ = UniquePointer<adreno_cs::AdrenoCsAddressSpace>();
  {
    // Process spaces that files keep flush through process_tlb_, which finds no bank from here on.
    kernel::ScopedMutex guard(vm_mutex_);
    bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>();
  }
  bank_window_ = UniquePointer<driver::RegisterWindow>();
  global1_window_ = UniquePointer<driver::RegisterWindow>();
  gpu_space_ = gmu_space_ = nullptr;
}

bool AdrenoA6xxInstance::map_windows() {
  const driver::PlatformRange* gpu = description_.registers;
  const driver::PlatformRange* gmu = description_.gmu->range("gmu");
  if (!gmu && description_.gmu->range_count > 0) gmu = &description_.gmu->ranges[0];
  if (!gmu || gmu->base < gpu->base) [[unlikely]] return fail("bad node: GMU window missing or below the GPU block");
  gpu_space_ = driver::driver_register_space(services_, gpu->base, gpu->bytes, gpu_storage_);
  gmu_space_ = driver::driver_register_space(services_, gmu->base, gmu->bytes, gmu_storage_);
  if (!gpu_space_ || !gmu_space_) [[unlikely]] return fail("registers could not be mapped");
  driver::IRegisterSpace* cx = description_.cx_mem ? driver::driver_register_space(services_, description_.cx_mem->base, description_.cx_mem->bytes, cx_storage_)
                                                   : nullptr;
  // The GMU node's other windows (AdrenoGmu.md 4.1); a GMU node without the RSCC its chip needs fails the bind below.
  const auto optional = [this](StringView name, driver::MmioRegisterSpace& storage) -> driver::IRegisterSpace* {
    const driver::PlatformRange* range = description_.gmu->range(name);
    return range ? driver::driver_register_space(services_, range->base, range->bytes, storage) : nullptr;
  };
  adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces;
  spaces.gpu = gpu_space_;
  spaces.gmu = gmu_space_;
  spaces.gmu_offset = gmu->base - gpu->base;
  spaces.cx_misc = cx;
  spaces.rscc = optional("rscc", rscc_storage_);
  spaces.pdc = optional("gmu_pdc", pdc_storage_);
  spaces.pdc_seq = optional("gmu_pdc_seq", pdc_seq_storage_);
  if (map_.bind(*description_.chip.gmu, description_.power, spaces) != adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) [[unlikely]]
    return fail("bad node: GMU window does not hold the GMU registers");
  return true;
}

bool AdrenoA6xxInstance::attach_smmu() {
  // 9.1: the GPU is stream 0 of its SMMU and owns context bank 0.
  const driver::PlatformReference* iommu = device_.reference(driver::PlatformReferenceKind::Iommu, "");
  const driver::PlatformDevice* smmu = iommu ? services_.platform->by_phandle(iommu->provider) : nullptr;
  if (!smmu || smmu->range_count == 0) [[unlikely]] return fail("bad node: no SMMU window (iommus)");
  driver::IRegisterSpace* window = driver::driver_register_space(services_, smmu->ranges[0].base, smmu->ranges[0].bytes, smmu_storage_);
  if (!window) [[unlikely]] return fail("SMMU registers could not be mapped");
  SmmuLayout layout;
  if (!smmu_layout(window->read32(smmu::kIdr1), window->length(), 0, &layout)) [[unlikely]] return fail("SMMU: no context bank 0 in its window");
  ConstByteView coherent;
  const bool coherent_walk = services_.platform->property(*smmu, "dma-coherent", &coherent);
  coherent_walk_ = coherent_walk;
  allocators::IAllocator& allocator = *services_.allocator;
  bank_window_ = UniquePointer<driver::RegisterWindow>::make(allocator, *window, layout.bank, adreno_cs::cb::kBankBytes);
  global1_window_ = UniquePointer<driver::RegisterWindow>::make(allocator, *window, layout.global1, layout.page_bytes);
  if (!bank_window_ || !global1_window_) [[unlikely]] return fail("out of memory");
  bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>::make(allocator, *bank_window_, *services_.time, 0, global1_window_.get(), window);
  space_ = UniquePointer<adreno_cs::AdrenoCsAddressSpace>::make(allocator, allocator, adreno_cs::SpaceKind::Kernel, kKernelIas, coherent_walk);
  if (!bank_ || !space_ || !space_->initialize()) [[unlikely]] return fail("out of memory");
  if (bank_->attach_kernel(*space_, kKernelIas, coherent_walk, adreno_cs::FaultMode::LinuxStall) != adreno_cs::BankStatus::Ok) [[unlikely]]
    return fail("SMMU: context bank 0 TLB flush timed out");
  space_->set_tlb(bank_.get());
  {
    // Files that kept their process spaces across a stop and start: the new bank goes back to split mode with one of them.
    kernel::ScopedMutex guard(vm_mutex_);
    if (process_spaces_.count() != 0 && program_split_locked() != adreno_cs::BankStatus::Ok) [[unlikely]] return fail("SMMU: the bank did not take the process table");
  }
  memory_ = UniquePointer<AdrenoA6xxGpuMemory>::make(allocator, allocator, *space_, allows_cached_coherent(*description_.chip.entry));
  if (!memory_) [[unlikely]] return fail("out of memory");
  return true;
}

bool AdrenoA6xxInstance::read_speed_bin_fuse() {
  const ChipInfo& chip = description_.chip;
  // No `speed_bin` cell named: no supported-hw mask, every OPP usable.
  if (!description_.has_speed_bin_cell) {
    if (read_speed_bin(map_, chip, nullptr, &speed_bin_) != adreno_gmu::SpeedBinStatus::Ok) [[unlikely]] return fail("speed bin unreadable");
    return true;
  }
  // The cell is named: any failure to read it aborts the start (7.1 step 2).
  const ConstByteView blob = device_tree_given_ ? device_tree_ : driver::uefi_device_tree(services_.system_table);
  driver::FdtReader tree;
  if (blob.size() == 0 || !tree.open(blob)) [[unlikely]] return fail("speed_bin cell not readable: no device tree");
  // This device's node in the blob: the one node with its name (unit address included) and its first compatible. Found by search rather than
  // through PlatformDevice::node, whose meaning is the bus's.
  driver::FdtNode node{};
  uint32_t matches = 0;
  driver::FdtNode at{};   // invalid: the walk starts at the root
  uint32_t depth = 0;
  while (tree.next_node(&at, &depth)) {
    if (tree.name(at).equals(device_.name.view()) && device_.compatible_count != 0 && tree.is_compatible(at, device_.compatible[0].view())) {
      node = at;
      ++matches;
    }
  }
  if (matches != 1) [[unlikely]] return fail("speed_bin cell not readable: the device tree is not the bus's");
  SpeedBinCell cell;
  const SpeedBinCellStatus located = locate_speed_bin_cell(tree, node, &cell);
  if (located != SpeedBinCellStatus::Found) [[unlikely]] return fail("bad node: malformed speed_bin cell");
  driver::IRegisterSpace* window = driver::driver_register_space(services_, cell.physical, cell.bytes, fuse_storage_);
  uint8_t bytes[kSpeedBinMaxBytes] = {};
  if (!window || !read_speed_bin_cell(*window, cell, bytes)) [[unlikely]] return fail("speed_bin cell not readable: QFPROM not mapped");
  const ConstByteView value(bytes, cell.bytes);
  if (read_speed_bin(map_, chip, &value, &speed_bin_) != adreno_gmu::SpeedBinStatus::Ok) [[unlikely]] return fail("speed bin unreadable");
  return true;
}

bool AdrenoA6xxInstance::bring_up() {
  const ChipInfo& chip = description_.chip;
  if (!map_windows() || !attach_smmu()) [[unlikely]] return false;

  // 7.1 step 2.
  if (!read_speed_bin_fuse()) [[unlikely]] return false;

  // 7.1 step 4 needs the GMU power cycle on GMU parts, which this unit does not drive yet: they stop here, before anything is loaded.
  if (host_has_gmu(chip, description_.power)) [[unlikely]] return fail("GMU power cycle not available (GMU parts: status file H2)");

  // 8.1.
  const SqeLoadReport sqe = load_sqe(services_.firmware, *services_.allocator, chip, *memory_, sqe_);
  if (!sqe.ok()) [[unlikely]] {
    const char* why = sqe.status == SqeLoad::TooOld     ? "firmware too old: qcom/"
                      : sqe.status == SqeLoad::BadImage ? "bad firmware: qcom/"
                      : sqe.status == SqeLoad::NoMemory ? "out of memory for firmware: qcom/"
                                                        : "no firmware: qcom/";
    return fail(why, chip.entry->sqe_firmware);
  }
  sqe_loaded_ = true;

  // 7.5 (the probe refused a machine without a UBWC row).
  const Optional<UbwcProgram> ubwc = ubwc_program(description_.ubwc, *chip.entry);
  if (!ubwc.has_value()) [[unlikely]] return fail("bad UBWC configuration");
  ubwc_ = *ubwc;

  // 7.1 step 4: the power side.
  adreno_gmu::FrequencyTable table;
  if (!services_.resources) [[unlikely]] return fail("no resource control for the wrapper clocks and domains");
  if (!wrapper_frequency_table(*services_.resources, device_, &table)) [[unlikely]] return fail("no GPU frequency: core clock rate unknown");
  WrapperPowerConfig power;
  power.map = &map_;
  power.chip = chip;
  power.time = services_.time;
  power.platform.resources = services_.resources;
  power.platform.gmu = description_.gmu;
  power.platform.gpu = &device_;
  power.table = table;
  power.target_hz = table.max_hz();
  power_ = UniquePointer<AdrenoA6xxWrapperPower>::make(*services_.allocator, power);
  if (!power_) [[unlikely]] return fail("out of memory");

  AdrenoA6xxGpuConfig config;
  config.map = &map_;
  config.gmu_space = gmu_space_;
  config.chip = chip;
  config.power = description_.power;
  config.oob = nullptr;                          // wrapper parts: no OOB vote (15.2)
  config.ubwc = &ubwc_;
  config.memory = memory_.get();
  config.sqe = &sqe_;
  config.zap = adreno_cs::ZapResult::NoNode;     // the zap-shader child is not visible on the bus (status file, D3)
  config.secure = nullptr;                       // no SCM conduit for the aperture call (status file, D3)
  config.power_ops = power_.get();
  config.allocator = services_.allocator;
  config.time = services_.time;
  config.cx_dbgc = description_.cx_dbgc ? driver::driver_register_space(services_, description_.cx_dbgc->base, description_.cx_dbgc->bytes,
                                                                         cx_dbgc_storage_)
                                        : nullptr;
  gpu_ = UniquePointer<AdrenoA6xxGpu>::make(*services_.allocator, config);
  if (!gpu_) [[unlikely]] return fail("out of memory");
  const GpuStatus started = gpu_->start();
  if (started != GpuStatus::Ok) [[unlikely]] {
    if (started == GpuStatus::PowerUp) {
      const char* step = power_->last_failure() == WrapperFailure::Resource ? driver::resource_status_name(power_->last_resource())
                                                                              : wrapper_failure_name(power_->last_failure());
      return fail("no power: ", step);
    }
    if (started == GpuStatus::HwInit) return fail("bring-up: hw_init: ", hw_init_error_name(gpu_->last_init().error));
    return fail("start: ", gpu_status_name(started));
  }

  // 14: the GPU's interrupt line; without it the device polls.
  const driver::PlatformInterrupt& line = *description_.interrupt;
  irq_attached_ = services_.interrupts &&
                  services_.interrupts->attach(line.number, line.level, line.active_high, &AdrenoA6xxGpu::interrupt_routine, gpu_.get(), kLineName);
  gpu_->set_interrupt_attached(irq_attached_);

  params_ = param_device(chip, ubwc, speed_bin_, table.max_hz());
  status_.clear();
  (void)status_.append("running: ");
  (void)status_.append(chip.entry->name);
  (void)status_.append(" chip ");
  append_hex(status_, chip.chip_id);
  (void)status_.append(", sqe ");
  append_hex(status_, sqe.version_word);
  (void)status_.append(irq_attached_ ? ", interrupts" : ", polled");
  (void)status_.append(", core clock rate as the only OPP");
  if (description_.has_speed_bin_cell) {
    (void)status_.append(", speed bin ");
    append_hex(status_, speed_bin_.reported);
  }
  return true;
}

bool AdrenoA6xxInstance::start() {
  if (started_) return true;
  if (probe_error_ != ProbeError::None) [[unlikely]] return fail("bad node: ", probe_error_name(probe_error_));
  if (!services_.allocator || !services_.time || !services_.platform) [[unlikely]] return fail("missing services");
  if (!bring_up()) [[unlikely]] return false;
  started_ = true;
  return true;
}

void AdrenoA6xxInstance::stop() {
  if (!started_) return;
  started_ = false;
  tear_down();
  (void)status_.assign("stopped");
}

bool AdrenoA6xxInstance::suspend() {
  if (!started_) return true;
  const GpuStatus status = gpu_->suspend();
  if (status != GpuStatus::Ok) [[unlikely]] {
    (void)status_.assign("running: suspend refused: ");
    (void)status_.append(gpu_status_name(status));
    return false;
  }
  (void)status_.assign("suspended");
  return true;
}

bool AdrenoA6xxInstance::resume() {
  if (!started_) return true;
  const GpuStatus status = gpu_->resume();
  if (status != GpuStatus::Ok) [[unlikely]] {
    (void)status_.assign("lost at resume: ");
    (void)status_.append(gpu_status_name(status));
    return false;
  }
  (void)status_.assign("running: resumed");
  return true;
}

adreno_cs::uapi::Err AdrenoA6xxInstance::get_param(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::FileState& file, uint64_t* value) {
  if (!started_) [[unlikely]] return adreno_cs::uapi::Err::Inval;
  return adreno_a6xx::get_param(args, params_, file, *gpu_, value);
}

UniquePointer<driver::IDriverInstance> create_adreno_a6xx(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || !services.platform) [[unlikely]]
    return UniquePointer<driver::IDriverInstance>();
  GpuDescription description;
  const ProbeError error = describe_gpu(*services.platform, *context.platform_device, &description);
  // Another generation (or no chip id at all): the next unit gets the node. An A6xx node that is wrong in another way gets an instance whose
  // start() fails with the reason, so that the boot log names it.
  if (error == ProbeError::NoChipId || error == ProbeError::UnknownChip) return UniquePointer<driver::IDriverInstance>();
  if (error != ProbeError::None) {
    // describe_gpu() fills nothing on a failure: the chip alone, for the instance's name.
    if (!node_chip_id(*services.platform, *context.platform_device, &description.chip_id) ||
        !node_chip(*services.platform, *context.platform_device, description.chip_id, &description.chip)) [[unlikely]]
      return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AdrenoA6xxInstance>(*services.allocator, context, description, error);
}

void register_adreno_a6xx(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "adreno-a6xx";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, sizeof(kCompatible) / sizeof(kCompatible[0]));
  description.create = &create_adreno_a6xx;
  (void)registry.add(description);
}

// ------------------------------------------------------------------------------------------------------------------ 9.1 per-process spaces

bool AdrenoA6xxInstance::ProcessTlb::flush_tlb() {
  kernel::ScopedMutex guard(instance_.vm_mutex_);
  // No bank (stopped): nothing is cached, the next start flushes as it programs the bank.
  return !instance_.bank_ || instance_.bank_->flush_tlb();
}

adreno_cs::BankStatus AdrenoA6xxInstance::program_split_locked() {
  if (process_spaces_.count() == 0) return bank_->attach_kernel(*space_, kKernelIas, coherent_walk_, adreno_cs::FaultMode::LinuxStall);
  return bank_->enter_split_mode(*process_spaces_[0], kKernelIas, coherent_walk_);
}

adreno_cs::VmStatus AdrenoA6xxInstance::open_process_space(adreno_cs::uapi::FileState& file, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out) {
  using adreno_cs::VmStatus;
  if (!started_ || !space_) [[unlikely]] return VmStatus::NotReady;
  if (file.vm_exists || file.per_process_vm) [[unlikely]] return VmStatus::BadArgument;
  allocators::IAllocator& allocator = *services_.allocator;
  const ChipEntry& chip = *description_.chip.entry;
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> space = UniquePointer<adreno_cs::AdrenoCsAddressSpace>::make(
      allocator, allocator, adreno_cs::SpaceKind::Process, kKernelIas, coherent_walk_, has_quirk(chip, kQuirk4GbVa), file.vm_bind_mode);
  if (!space || !space->initialize()) [[unlikely]] return VmStatus::OutOfMemory;
  adreno_cs::uapi::FileState updated = file;
  if (!set_per_process_range(chip, kKernelIas, &updated)) [[unlikely]] return VmStatus::BadArgument;
  {
    kernel::ScopedMutex guard(vm_mutex_);
    if (!bank_) [[unlikely]] return VmStatus::NotReady;
    if (!process_spaces_.push_back(space.get())) [[unlikely]] return VmStatus::OutOfMemory;
    // Only the first space is installed by the CPU; the CP switches tables per submit afterwards (9.3).
    if (process_spaces_.count() == 1 && program_split_locked() != adreno_cs::BankStatus::Ok) [[unlikely]] {
      (void)process_spaces_.remove_at(process_spaces_.count() - 1);
      (void)program_split_locked();
      return VmStatus::TlbTimeout;
    }
  }
  space->set_tlb(&process_tlb_);
  updated.vm_exists = true;
  file = updated;
  *out = static_cast<UniquePointer<adreno_cs::AdrenoCsAddressSpace>&&>(space);
  return VmStatus::Ok;
}

void AdrenoA6xxInstance::close_process_space(UniquePointer<adreno_cs::AdrenoCsAddressSpace>& space) {
  if (!space) return;
  {
    kernel::ScopedMutex guard(vm_mutex_);
    const uint64_t count = process_spaces_.count();
    for (uint64_t i = 0; i < count; ++i) {
      if (process_spaces_[i] != space.get()) continue;
      (void)process_spaces_.remove_at(i);
      // The last one: the bank goes back to the kernel table alone (EPD0 set) before the table is freed. While other spaces live, TTBR0 is
      // left alone: the CP may be running another file's submit in its own table, and installs a live table at the next submit (9.3); the
      // caller waited for this file's fences, so nothing walks the stale entry meanwhile. A timeout leaves nothing better than freeing it.
      if (bank_ && process_spaces_.count() == 0) (void)program_split_locked();
      break;
    }
  }
  space->set_tlb(nullptr);
  space = UniquePointer<adreno_cs::AdrenoCsAddressSpace>();
}

uint32_t AdrenoA6xxInstance::process_spaces() const {
  kernel::ScopedMutex guard(vm_mutex_);
  return static_cast<uint32_t>(process_spaces_.count());
}

}  // namespace hardware::adreno_a6xx
