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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegistration.hpp"

namespace hardware::adreno_a5xx {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

namespace {

constexpr StringView kCompatible[] = {StringView("qcom,adreno")};

void append_hex(FixedString<160>& text, uint32_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  (void)text.append("0x");
  for (int shift = 28; shift >= 0; shift -= 4) (void)text.push_back(kDigits[(value >> shift) & 0xF]);
}

// The root node's description: the device of the bus without a node name (FdtPlatformBus lists the root because it has a compatible).
const driver::PlatformDevice* root_of(const driver::IPlatformBus& bus) {
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* d = bus.device(i);
    if (d && d->name.empty() && d->compatible_count != 0) return d;
  }
  return nullptr;
}

bool accept(ResourceStatus status) { return status == ResourceStatus::Ok || status == ResourceStatus::Unsupported; }

}  // namespace

bool smmu_bank_layout(uint32_t idr1, uint64_t window_bytes, uint32_t bank, SmmuLayout* out) {
  const uint64_t page = (idr1 & smmu::kIdr1PageSize64K) != 0 ? 0x10000 : 0x1000;
  const uint64_t global_pages = uint64_t{1} << (((idr1 >> smmu::kIdr1NumPageShift) & smmu::kIdr1NumPageMask) + 1);
  const uint32_t banks = idr1 & smmu::kIdr1NumCbMask;
  if (bank >= banks) [[unlikely]] return false;
  // Context bank n is page (global pages + n) of the window. At most 256 + 255 pages of 64 KiB: no overflow.
  const uint64_t offset = (global_pages + bank) * page;
  if (window_bytes < 2 * page || offset > window_bytes || window_bytes - offset < adreno_cs::cb::kBankBytes) [[unlikely]] return false;
  out->page_bytes = page;
  out->global1 = page;
  out->bank = offset;
  out->banks = banks;
  return true;
}

SmmuKind smmu_kind(const driver::PlatformDevice& smmu) {
  for (uint32_t i = 0; i < smmu.compatible_count; ++i)
    if (smmu.compatible[i].equals("qcom,msm-iommu-v2") || smmu.compatible[i].equals("qcom,msm-iommu-v1")) return SmmuKind::MsmIommuV2;
  for (uint32_t i = 0; i < smmu.compatible_count; ++i) {
    const StringView c = smmu.compatible[i].view();
    if (c.contains(StringView("smmu")) || c.equals("arm,mmu-500") || c.equals("arm,mmu-401")) return SmmuKind::SmmuV2;
  }
  return SmmuKind::Unknown;
}

const char* node_error_name(NodeError error) {
  switch (error) {
    case NodeError::None: return "ok";
    case NodeError::NotA5xx: return "not an A5xx";
    case NodeError::UnknownChip: return "unknown A5xx chip ID";
    case NodeError::NoRegisters: return "bad node: no register region (kgsl_3d0_reg_memory)";
    case NodeError::NoSmmu: return "bad node: no SMMU (iommus)";
    case NodeError::SmmuNotSupported: return "IOMMU not supported (qcom,msm-iommu-v2 or unknown)";
    case NodeError::NoBankBit: return "no highest bank bit for this SoC (no SMEM)";
  }
  return "unknown";
}

bool soc_has_zap_node(StringView machine) {
  static constexpr StringView kSocs[] = {StringView("qcom,msm8953"), StringView("qcom,msm8996"), StringView("qcom,apq8096"), StringView("qcom,sdm630"),
                                         StringView("qcom,sdm636"), StringView("qcom,sdm660"), StringView("qcom,sda660")};
  for (const StringView soc : kSocs)
    if (machine.equals(soc)) return true;
  return false;
}

NodeError describe_gpu_node(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu, GpuNodeDescription* out) {
  *out = GpuNodeDescription{};
  // 1: the chip ID from `qcom,adreno-XYZ.W` / `qcom,adreno-%08x`, else the old `qcom,chipid` property.
  Optional<uint32_t> id;
  for (uint32_t i = 0; i < gpu.compatible_count && !id; ++i) id = chip_id_from_compatible(gpu.compatible[i].view());
  if (!id) {
    ConstByteView property;
    if (bus.property(gpu, "qcom,chipid", &property)) id = chip_id_from_property(property);
  }
  if (!id || (*id >> 24) != 5) return NodeError::NotA5xx;
  out->chip_id = *id;
  out->chip = find_chip(*id);
  if (!out->chip) [[unlikely]] return NodeError::UnknownChip;
  // 4: the register region (by name; a node without reg-names has it first), the interrupt.
  const driver::PlatformRange* registers = gpu.range(kRegisterRegion);
  if (!registers && gpu.range_count != 0 && gpu.ranges[0].name.empty()) registers = &gpu.ranges[0];
  if (!registers || registers->bytes < kRegisterRegionMinBytes) [[unlikely]] return NodeError::NoRegisters;
  out->registers = registers;
  out->interrupt = gpu.interrupt_count != 0 ? &gpu.interrupts[0] : nullptr;
  // 4, 9: the GPU's own SMMU.
  const driver::PlatformReference* iommu = gpu.reference(PlatformReferenceKind::Iommu, StringView());
  out->smmu = iommu ? bus.by_phandle(iommu->provider) : nullptr;
  if (!out->smmu || !out->smmu->enabled || out->smmu->range_count == 0) [[unlikely]] return NodeError::NoSmmu;
  out->smmu_kind = smmu_kind(*out->smmu);
  if (out->smmu_kind != SmmuKind::SmmuV2) [[unlikely]] return NodeError::SmmuNotSupported;
  // 9: the highest bank bit from the machine's compatibles (the root lists the board first, then the SoC). This OS has no SMEM.
  if (const driver::PlatformDevice* root = root_of(bus)) {
    out->machine = root->compatible[0].view();
    for (uint32_t i = 0; i < root->compatible_count; ++i) {
      const StringView c = root->compatible[i].view();
      if (out->soc_hbb == 0) {
        out->soc_hbb = soc_highest_bank_bit(c);
        if (out->soc_hbb != 0) out->machine = c;
      }
      out->zap_expected = out->zap_expected || soc_has_zap_node(c);
    }
  }
  const Optional<uint8_t> hbb = highest_bank_bit(out->machine, 0);
  if (!hbb) [[unlikely]] return NodeError::NoBankBit;
  out->highest_bank_bit = *hbb;
  return NodeError::None;
}

// --- the probe ---

AdrenoA5xxProbe::AdrenoA5xxProbe(AdrenoA5xxInstance& instance, const ChipInfo& chip) : instance_(instance) {
  (void)name_.append("Qualcomm Adreno ");
  (void)name_.append_uint(chip.gpu_id);
}

const char* AdrenoA5xxProbe::status() const { return instance_.status(); }
bool AdrenoA5xxProbe::start() { return instance_.running(); }
bool AdrenoA5xxProbe::resume() { return instance_.running(); }

// --- the instance ---

AdrenoA5xxInstance::AdrenoA5xxInstance(const driver::DriverBindContext& context, const GpuNodeDescription& description, NodeError error)
    : services_(context.services), node_(*context.platform_device), description_(description), node_error_(error),
      probe_(*this, description.chip ? *description.chip : kChips[0]) {
  (void)name_.append("Qualcomm Adreno ");
  if (description.chip) (void)name_.append_uint(description.chip->gpu_id);
  (void)status_.assign("not started");
}

bool AdrenoA5xxInstance::fail(const char* why) {
  status_.clear();
  (void)status_.append(why);
  tear_down();
  return false;
}

// The SMMU's own power domain and clocks (on for as long as the GPU uses its tables). Unsupported: left as the firmware set it.
bool AdrenoA5xxInstance::smmu_power(bool on) {
  driver::IResourceControl& resources = *services_.resources;
  const driver::PlatformDevice& smmu = *description_.smmu;
  if (!on) {
    for (uint32_t i = smmu.reference_count; i-- > 0;)
      if (smmu_clocks_on_ & (1u << i)) (void)resources.clock_disable(smmu, smmu.references[i].name.view());
    if (smmu_domain_on_) (void)resources.power_off(smmu, StringView());
    smmu_clocks_on_ = 0;
    smmu_domain_on_ = false;
    return true;
  }
  if (smmu_domain_on_ || smmu_clocks_on_ != 0) return true;
  if (smmu.reference_count_of(PlatformReferenceKind::PowerDomain) != 0) {
    const ResourceStatus s = resources.power_on(smmu, StringView());
    if (!accept(s)) [[unlikely]] return false;
    smmu_domain_on_ = s == ResourceStatus::Ok;
  }
  for (uint32_t i = 0; i < smmu.reference_count; ++i) {
    const driver::PlatformReference& r = smmu.references[i];
    if (r.kind != PlatformReferenceKind::Clock) continue;
    const ResourceStatus s = resources.clock_enable(smmu, r.name.view());
    if (!accept(s)) [[unlikely]] {
      (void)smmu_power(false);
      return false;
    }
    if (s == ResourceStatus::Ok) smmu_clocks_on_ |= 1u << i;
  }
  return true;
}

bool AdrenoA5xxInstance::attach_smmu() {
  allocators::IAllocator& allocator = *services_.allocator;
  const driver::PlatformDevice& smmu = *description_.smmu;
  driver::IRegisterSpace* window = driver::driver_register_space(services_, smmu.ranges[0].base, smmu.ranges[0].bytes, smmu_storage_);
  if (!window) [[unlikely]] return fail("SMMU: registers could not be mapped");
  // 9: the GPU masters as stream 0, which the kernel gives context bank 0.
  SmmuLayout layout;
  if (!smmu_bank_layout(window->read32(smmu::kIdr1), window->length(), 0, &layout)) [[unlikely]] return fail("SMMU: no context bank 0 in its window");
  ConstByteView coherent;
  const bool coherent_walk = services_.platform->property(smmu, "dma-coherent", &coherent);
  bank_window_ = UniquePointer<driver::RegisterWindow>::make(allocator, *window, layout.bank, adreno_cs::cb::kBankBytes);
  global1_window_ = UniquePointer<driver::RegisterWindow>::make(allocator, *window, layout.global1, layout.page_bytes);
  if (!bank_window_ || !global1_window_) [[unlikely]] return fail("out of memory");
  bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>::make(allocator, *bank_window_, *services_.time, 0, global1_window_.get(), window);
  space_ = UniquePointer<AdrenoA5xxAddressSpace>::make(allocator, allocator, coherent_walk);
  if (!bank_ || !space_) [[unlikely]] return fail("out of memory");
  if (space_->initialize() != SpaceStatus::Ok) [[unlikely]] return fail("out of memory for the GPU page tables");
  const SpaceStatus s = space_->attach(*bank_);
  if (s != SpaceStatus::Ok) [[unlikely]] return fail(space_status_name(s));
  return true;
}

void AdrenoA5xxInstance::tear_down() {
#if defined(ADRENO_A5XX_GRAPHICS_DEVICE)
  graphics_ = UniquePointer<AdrenoA5xxGraphicsDevice>();   // (its memory is the GPU's and its jobs ended in their submits: it goes first)
#endif
  params_ = UniquePointer<AdrenoA5xxParams>();
  device_ = UniquePointer<AdrenoA5xxDevice>();   // stops the device: its buffers are unmapped through the space (TLB flushed through the bank)
  if (space_) space_->detach();
  space_ = UniquePointer<AdrenoA5xxAddressSpace>();
  bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>();
  global1_window_ = UniquePointer<driver::RegisterWindow>();
  bank_window_ = UniquePointer<driver::RegisterWindow>();
  if (description_.smmu) (void)smmu_power(false);
  gpu_ = nullptr;
}

bool AdrenoA5xxInstance::bring_up() {
  if (node_error_ != NodeError::None) [[unlikely]] return fail(node_error_name(node_error_));
  const ChipInfo& chip = *description_.chip;
  gpu_ = driver::driver_register_space(services_, description_.registers->base, description_.registers->bytes, gpu_storage_);
  if (!gpu_) [[unlikely]] return fail("GPU registers could not be mapped");
  if (!smmu_power(true)) [[unlikely]] return fail("SMMU: power domain or clock failed");
  if (!attach_smmu()) [[unlikely]] return false;
  // 7 probe step 3. The OPP table's points cannot be read (status file): the fast rate is the rate the firmware left on the core clock, read once
  // (later starts would read the 27 MHz parking rate).
  if (fast_.hz == 0) fast_.hz = services_.resources->clock_rate(node_, StringView(kCoreClock));
  if (fast_.hz == 0 || fast_.hz == kParkingRateHz) [[unlikely]] {
    fast_.hz = 0;
    return fail("no GPU frequency: the OPP table is not readable and the core clock rate is unknown");
  }
  A5xxDeviceConfig config;
  config.chip = &chip;
  config.highest_bank_bit = description_.highest_bank_bit;
  config.fast = fast_;
  config.gpu = gpu_;
  config.resources = services_.resources;
  config.device = &node_;
  config.firmware = services_.firmware;
  config.time = services_.time;
  config.allocator = services_.allocator;
  config.map = space_.get();
  config.interrupts = description_.interrupt ? services_.interrupts : nullptr;
  config.interrupt = description_.interrupt ? description_.interrupt->number : 0;
  config.secure = nullptr;   // no PAS implementation in this OS yet (integration request)
  config.zap.present = description_.zap_expected;
  device_ = AdrenoA5xxDevice::create(config);
  if (!device_) [[unlikely]] return fail("out of memory");
  const DeviceStatus s = device_->start();
  if (s != DeviceStatus::Ok) [[unlikely]] {
    FixedString<160> why;
    if (s == DeviceStatus::Firmware && device_->firmware().missing()) {
      (void)why.append("no firmware: qcom/");
      (void)why.append(device_->firmware().missing());
    } else if (s == DeviceStatus::ZapRetry) {
      (void)why.append("zap shader: secure monitor not ready (no PAS service)");
    } else {
      (void)why.append(device_->status_text());
    }
    return fail(why.c_str());
  }
  params_ = UniquePointer<AdrenoA5xxParams>::make(*services_.allocator, *device_,
                                                  a5xx_device_info(chip, description_.chip_id, description_.highest_bank_bit, description_.soc_hbb, fast_.hz,
                                                                   device_->ring_count()));
  if (!params_) [[unlikely]] return fail("out of memory");
#if defined(ADRENO_A5XX_GRAPHICS_DEVICE)
  // The 3D device: a start without it still offers the rest (graphics_device() then gives null).
  GdConfig gd;
  gd.allocator = services_.allocator;
  gd.device = device_.get();
  gd.map = space_.get();
  gd.chip = &chip;
  gd.highest_bank_bit = description_.highest_bank_bit;
  graphics_ = UniquePointer<AdrenoA5xxGraphicsDevice>::make(*services_.allocator, gd);
  if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<AdrenoA5xxGraphicsDevice>();
#endif
  status_.clear();
  (void)status_.append("running: chip ");
  append_hex(status_, description_.chip_id);
  (void)status_.append(", ");
  (void)status_.append_uint(device_->ring_count());
  (void)status_.append(device_->ring_count() == 1 ? " ring, " : " rings, ");
  (void)status_.append(device_->interrupt_attached() ? "interrupts" : "polled");
  (void)status_.append(", core clock as the firmware left it");
  return true;
}

bool AdrenoA5xxInstance::start() {
  if (started_) return true;
  if (!bring_up()) [[unlikely]] return false;
  started_ = true;
  return true;
}

void AdrenoA5xxInstance::stop() {
  if (!started_) return;
  started_ = false;
  tear_down();
  (void)status_.assign("stopped");
}

bool AdrenoA5xxInstance::suspend() {
  if (!started_) return true;
  if (device_->suspend() != DeviceStatus::Ok) [[unlikely]] {
    (void)status_.assign("running: work did not drain for suspend");
    return false;
  }
  space_->detach();
  (void)smmu_power(false);
  (void)status_.assign("suspended");
  return true;
}

bool AdrenoA5xxInstance::resume() {
  if (!started_) return true;
  // The SMMU may have lost the bank with its power: programmed again before the GPU runs.
  if (!smmu_power(true)) [[unlikely]] {
    (void)status_.assign("resume: SMMU power domain or clock failed");
    return false;
  }
  const SpaceStatus attached = space_->attach(*bank_);
  if (attached != SpaceStatus::Ok) [[unlikely]] {
    (void)status_.assign("resume: ");
    (void)status_.append(space_status_name(attached));
    return false;
  }
  if (device_->resume() != DeviceStatus::Ok) [[unlikely]] {
    (void)status_.assign("resume: ");
    (void)status_.append(device_->status_text());
    return false;
  }
  (void)status_.assign("running: resumed");
  return true;
}

// --- registration ---

namespace {

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || !services.platform || !services.resources) [[unlikely]]
    return UniquePointer<driver::IDriverInstance>();
  GpuNodeDescription description;
  const NodeError error = describe_gpu_node(*services.platform, *context.platform_device, &description);
  // Another generation's GPU goes to the next unit with the compatible; an unknown A5xx is not probed (1).
  if (error == NodeError::NotA5xx || error == NodeError::UnknownChip) return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<AdrenoA5xxInstance>(*services.allocator, context, description, error);
}

}  // namespace

void register_adreno_a5xx(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "adreno-a5xx";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, 1);
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::adreno_a5xx
