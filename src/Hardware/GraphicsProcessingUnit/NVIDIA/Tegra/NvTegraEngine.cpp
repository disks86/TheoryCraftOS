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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngineRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace r = engine_reg;
namespace E = uapi_err;
using driver::ResourceStatus;

constexpr NvTegraEngineMatch kMatches[] = {
    {"nvidia,tegra20-gr2d", NvTegraEngineKind::Gr2d},    {"nvidia,tegra30-gr2d", NvTegraEngineKind::Gr2d},
    {"nvidia,tegra114-gr2d", NvTegraEngineKind::Gr2d},   {"nvidia,tegra20-gr3d", NvTegraEngineKind::Gr3d},
    {"nvidia,tegra30-gr3d", NvTegraEngineKind::Gr3d},    {"nvidia,tegra114-gr3d", NvTegraEngineKind::Gr3d},
    {"nvidia,tegra124-vic", NvTegraEngineKind::Vic},     {"nvidia,tegra210-vic", NvTegraEngineKind::Vic},
    {"nvidia,tegra186-vic", NvTegraEngineKind::Vic},     {"nvidia,tegra194-vic", NvTegraEngineKind::Vic},
    {"nvidia,tegra234-vic", NvTegraEngineKind::Vic},     {"nvidia,tegra264-vic", NvTegraEngineKind::Vic},
    {"nvidia,tegra210-nvdec", NvTegraEngineKind::NvDec}, {"nvidia,tegra186-nvdec", NvTegraEngineKind::NvDec},
    {"nvidia,tegra194-nvdec", NvTegraEngineKind::NvDec}, {"nvidia,tegra234-nvdec", NvTegraEngineKind::NvDec},
    {"nvidia,tegra210-nvjpg", NvTegraEngineKind::NvJpg}, {"nvidia,tegra234-nvjpg", NvTegraEngineKind::NvJpg},
    {"nvidia,tegra210-nvenc", NvTegraEngineKind::NvEnc}, {"nvidia,tegra186-nvenc", NvTegraEngineKind::NvEnc},
    {"nvidia,tegra194-nvenc", NvTegraEngineKind::NvEnc}, {"nvidia,tegra234-nvenc", NvTegraEngineKind::NvEnc},
    {"nvidia,tegra234-ofa", NvTegraEngineKind::Ofa},
};

struct FirmwareEntry {
  NvTegraEngineKind kind;
  NvTegraSoc soc;
  const char* name;
};
// 8.1 and 13.
constexpr FirmwareEntry kFirmware[] = {
    {NvTegraEngineKind::Vic, NvTegraSoc::Tegra124, "nvidia/tegra124/vic03_ucode.bin"},
    {NvTegraEngineKind::Vic, NvTegraSoc::Tegra132, "nvidia/tegra124/vic03_ucode.bin"},
    {NvTegraEngineKind::Vic, NvTegraSoc::Tegra210, "nvidia/tegra210/vic04_ucode.bin"},
    {NvTegraEngineKind::Vic, NvTegraSoc::Tegra186, "nvidia/tegra186/vic04_ucode.bin"},
    {NvTegraEngineKind::Vic, NvTegraSoc::Tegra194, "nvidia/tegra194/vic.bin"},
    {NvTegraEngineKind::Vic, NvTegraSoc::Tegra234, "nvidia/tegra234/vic.bin"},
    {NvTegraEngineKind::Vic, NvTegraSoc::Tegra264, "nvidia/tegra264/vic.bin"},
    {NvTegraEngineKind::NvDec, NvTegraSoc::Tegra210, "nvidia/tegra210/nvdec.bin"},
    {NvTegraEngineKind::NvDec, NvTegraSoc::Tegra186, "nvidia/tegra186/nvdec.bin"},
    {NvTegraEngineKind::NvDec, NvTegraSoc::Tegra194, "nvidia/tegra194/nvdec.bin"},
    {NvTegraEngineKind::NvJpg, NvTegraSoc::Tegra210, "nvidia/tegra210/nvjpg.bin"},
    {NvTegraEngineKind::NvJpg, NvTegraSoc::Tegra234, "nvidia/tegra234/nvjpg.bin"},
    {NvTegraEngineKind::NvJpg1, NvTegraSoc::Tegra234, "nvidia/tegra234/nvjpg.bin"},
    {NvTegraEngineKind::NvEnc, NvTegraSoc::Tegra210, "nvidia/tegra210/nvenc.bin"},
    {NvTegraEngineKind::NvEnc, NvTegraSoc::Tegra186, "nvidia/tegra186/nvenc.bin"},
    {NvTegraEngineKind::NvEnc, NvTegraSoc::Tegra194, "nvidia/tegra194/nvenc.bin"},
    {NvTegraEngineKind::NvEnc, NvTegraSoc::Tegra234, "nvidia/tegra234/nvenc.bin"},
    {NvTegraEngineKind::Ofa, NvTegraSoc::Tegra234, "nvidia/tegra234/ofa.bin"},
};
constexpr const char kVic264Descriptor[] = "nvidia/tegra264/vic.bin.desc";

int resource_errno(ResourceStatus status) { return status == ResourceStatus::Timeout ? E::kEtimedout : E::kEio; }

int falcon_errno(NvTegraFalconStatus status) {
  switch (status) {
    case NvTegraFalconStatus::Ok: return 0;
    case NvTegraFalconStatus::BadArgument: return E::kEinval;
    case NvTegraFalconStatus::DeviceLost: return E::kEio;
    case NvTegraFalconStatus::ScrubTimeout:
    case NvTegraFalconStatus::DmaTimeout:
    case NvTegraFalconStatus::IdleTimeout:
    case NvTegraFalconStatus::ReadyTimeout:
    case NvTegraFalconStatus::BootRomFailed: return E::kEtimedout;
  }
  return E::kEio;
}

// The TRANSCFG offset of an engine (5.8); its activity-monitor registers follow it.
uint32_t transcfg_offset(NvTegraEngineKind kind, NvTegraSoc soc) {
  switch (kind) {
    case NvTegraEngineKind::Vic: return soc == NvTegraSoc::Tegra264 ? r::kTranscfgVicTegra264 : r::kTranscfgVic;
    case NvTegraEngineKind::NvDec: return r::kTranscfgNvdec;
    case NvTegraEngineKind::NvEnc: return r::kTranscfgNvenc;
    case NvTegraEngineKind::NvJpg:
    case NvTegraEngineKind::NvJpg1: return r::kTranscfgNvjpg;
    case NvTegraEngineKind::Ofa: return r::kTranscfgOfa;
    case NvTegraEngineKind::Gr2d:
    case NvTegraEngineKind::Gr3d: return 0;
  }
  return 0;
}

bool add_offset(uint64_t base, uint64_t offset, uint64_t* out) { return !__builtin_add_overflow(base, offset, out); }

}  // namespace

const char* engine_kind_name(NvTegraEngineKind kind) {
  static constexpr const char* kNames[] = {"gr2d", "gr3d", "vic", "nvdec", "nvjpg", "nvenc", "ofa", "nvjpg1"};
  const uint32_t index = static_cast<uint32_t>(kind);
  return index < 8 ? kNames[index] : "?";
}

ArrayView<const NvTegraEngineMatch> engine_matches() { return ArrayView<const NvTegraEngineMatch>(kMatches); }

const NvTegraEngineMatch* engine_for_device(const driver::PlatformDevice& device) {
  for (uint32_t i = 0; i < device.compatible_count; ++i) {
    for (const NvTegraEngineMatch& match : kMatches) {
      if (device.compatible[i].equals(StringView(match.compatible))) return &match;
    }
  }
  return nullptr;
}

uint32_t engine_class(NvTegraEngineKind kind) {
  switch (kind) {
    case NvTegraEngineKind::Gr2d: return host1x_class::kGr2d;
    case NvTegraEngineKind::Gr3d: return host1x_class::kGr3d;
    case NvTegraEngineKind::Vic: return host1x_class::kVic;
    case NvTegraEngineKind::NvDec: return host1x_class::kNvDec;
    case NvTegraEngineKind::NvJpg: return host1x_class::kNvJpg;
    case NvTegraEngineKind::NvEnc: return host1x_class::kNvEnc;
    case NvTegraEngineKind::Ofa: return host1x_class::kOfa;
    case NvTegraEngineKind::NvJpg1: return host1x_class::kNvJpg1;
  }
  return 0;
}

Optional<NvTegraEngineKind> engine_kind_for_class(NvTegraEngineKind kind, uint32_t host1x_class) {
  if (host1x_class == 0 || host1x_class == engine_class(kind)) return kind;
  if (kind == NvTegraEngineKind::NvJpg && host1x_class == host1x_class::kNvJpg1) return NvTegraEngineKind::NvJpg1;
  return Optional<NvTegraEngineKind>();
}

const char* engine_firmware(NvTegraEngineKind kind, NvTegraSoc soc) {
  for (const FirmwareEntry& entry : kFirmware) {
    if (entry.kind == kind && entry.soc == soc) return entry.name;
  }
  return nullptr;
}

// ------------------------------------------------------------------------------------------------------------------------------------- the engine

NvTegraEngine::~NvTegraEngine() {
  kernel::ScopedMutex guard(mutex_);
  if (powered_) power_down();
  firmware_mapping_.reset();
  if (attached_) {
    const driver::PlatformReference* iommu = config_.device->reference(driver::PlatformReferenceKind::Iommu, StringView());
    if (iommu) config_.shared->detach(*iommu);
    attached_ = false;
  }
}

bool NvTegraEngine::falcon_engine() const { return config_.kind != NvTegraEngineKind::Gr2d && config_.kind != NvTegraEngineKind::Gr3d; }

bool NvTegraEngine::riscv() const { return config_.kind == NvTegraEngineKind::Vic && config_.soc->soc == NvTegraSoc::Tegra264; }

bool NvTegraEngine::initialize(const Config& config) {
  if (!config.device || !config.soc || !config.time || !config.allocator) [[unlikely]] return false;
  if (!engine_version(config.soc->soc, engine_class(config.kind)).has_value()) [[unlikely]] return false;   // not an engine of this SoC (1.1, 13)
  config_ = config;
  if (falcon_engine() && !config.registers) [[unlikely]] return false;
  if (!config.soc->wide()) config_.stream_id = kStreamIdBypass;   // stream IDs exist from Tegra186 (HW06) on
  // 9.1: the engine joins the shared domain through its `iommus` master. One that has none, or sits behind another IOMMU, stays outside and sees bus
  // addresses (as without an IOMMU).
  const driver::PlatformReference* iommu = config.device->reference(driver::PlatformReferenceKind::Iommu, StringView());
  attached_ = config.shared && config.shared->ready() && iommu && config.shared->attach(*iommu);
  if (!attached_) config_.shared = nullptr;
  initialized_ = true;
  (void)status_.assign("off");
  return true;
}

NvTegraEngineClient NvTegraEngine::client() {
  NvTegraEngineClient client;
  client.host1x_class = host1x_class();
  client.version = engine_version(config_.soc->soc, client.host1x_class).value_or(0);
  client.classes[0] = client.host1x_class;
  if (config_.kind == NvTegraEngineKind::Gr2d) client.classes[1] = host1x_class::kGr2dSb;
  client.stream_id_offset = r::kThiStreamId0;
  client.fallback_stream_id = config_.stream_id;
  client.syncpoint_base = !falcon_engine();   // gr2d and gr3d request their syncpoint with a base; the Falcon engines do not
  client.shared_domain = attached_;
  client.engine = this;
  return client;
}

bool NvTegraEngine::context_isolation() const {
  if (config_.kind != NvTegraEngineKind::Vic || !config_.soc->wide()) return false;
  return riscv() || (firmware_loaded() && image_.new_vic_firmware);
}

void NvTegraEngine::fail(const char* step, StringView detail) {
  status_.clear();
  (void)status_.append(engine_kind_name(config_.kind));
  (void)status_.append(": ");
  (void)status_.append(step);
  if (!detail.empty()) {
    (void)status_.append(" ");
    (void)status_.append(detail);
  }
}

int NvTegraEngine::get() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_ || sleeping_) [[unlikely]] return initialized_ ? E::kEbusy : E::kEnodev;
  if (!powered_) {
    const int error = power_up();
    if (error != 0) [[unlikely]] return error;
  }
  __atomic_store_n(&users_, users_ + 1, __ATOMIC_RELEASE);
  return 0;
}

void NvTegraEngine::put() {
  kernel::ScopedMutex guard(mutex_);
  if (users_ == 0) [[unlikely]] return;
  __atomic_store_n(&users_, users_ - 1, __ATOMIC_RELEASE);
  if (users_ == 0 && powered_) power_down();
}

void NvTegraEngine::suspend() {
  kernel::ScopedMutex guard(mutex_);
  sleeping_ = true;
  if (powered_) power_down();
}

bool NvTegraEngine::resume() {
  kernel::ScopedMutex guard(mutex_);
  sleeping_ = false;
  if (users_ == 0 || powered_) return true;
  return power_up() == 0;
}

// --- resources

int NvTegraEngine::resource_error(const char* step, StringView name, ResourceStatus status) {
  FixedString<48> detail;
  (void)detail.append(name.empty() ? StringView("(first)") : name);
  (void)detail.append(": ");
  (void)detail.append(driver::resource_status_name(status));
  fail(step, detail.view());
  return resource_errno(status);
}

// Notes a step to undo. The undo list holds every resource a node of 4.3 has with room to spare; a node that lists more is refused.
int NvTegraEngine::remember(Undo::Kind kind, StringView name) {
  if (undo_count_ >= kMaxUndo) [[unlikely]] {
    fail("too many clocks, resets or power domains");
    return E::kEinval;
  }
  Undo& undo = undo_[undo_count_++];
  undo.kind = kind;
  (void)undo.name.assign(name);
  return 0;
}

int NvTegraEngine::clock_on(StringView name) {
  const ResourceStatus status = config_.resources->clock_enable(*config_.device, name);
  if (status == ResourceStatus::Unsupported) {   // the firmware's clock: left as it set it
    left_to_firmware_ = true;
    return 0;
  }
  if (status != ResourceStatus::Ok) [[unlikely]] return resource_error("clock", name, status);
  return remember(Undo::Kind::ClockOff, name);
}

int NvTegraEngine::domain_on(StringView name) {
  const ResourceStatus status = config_.resources->power_on(*config_.device, name);
  if (status == ResourceStatus::Unsupported) {
    left_to_firmware_ = true;
    return 0;
  }
  if (status != ResourceStatus::Ok) [[unlikely]] return resource_error("power domain", name, status);
  return remember(Undo::Kind::PowerOff, name);
}

int NvTegraEngine::release(StringView name) {
  const ResourceStatus status = config_.resources->reset_release(*config_.device, name);
  if (status == ResourceStatus::Unsupported) {
    left_to_firmware_ = true;
    return 0;
  }
  if (status != ResourceStatus::Ok) [[unlikely]] return resource_error("reset", name, status);
  // gr2d: only the MC client reset is asserted again (16, gr2d reset hang): "2d" is never put back.
  if (config_.kind == NvTegraEngineKind::Gr2d && name.equals(StringView("2d"))) return 0;
  return remember(Undo::Kind::ResetAssert, name);
}

int NvTegraEngine::node_clocks_on() {
  uint32_t enabled = 0;
  for (uint32_t i = 0; i < config_.device->reference_count; ++i) {
    const driver::PlatformReference& reference = config_.device->references[i];
    if (reference.kind != driver::PlatformReferenceKind::Clock) continue;
    // An unnamed clock can only be named as "the first" (an empty name): later unnamed clocks are out of reach (status file).
    if (reference.name.empty() && enabled != 0) continue;
    const int error = clock_on(reference.name.view());
    if (error != 0) [[unlikely]] return error;
    ++enabled;
  }
  if (enabled == 0) [[unlikely]] {
    fail("clock", "not described");
    return E::kEnodev;
  }
  return 0;
}

// Undoes the power-up in reverse, with the waits 7.4, 7.5 and 15.1 give between the resets and the clocks. False when a step failed (with `report`,
// the status then names it).
bool NvTegraEngine::unwind(bool report) {
  bool ok = true;
  bool reset_done = false;
  const uint64_t wait_us = config_.kind == NvTegraEngineKind::Gr3d ? 10 : config_.kind == NvTegraEngineKind::Vic ? 2000 : 0;
  while (undo_count_ != 0) {
    const Undo& undo = undo_[--undo_count_];
    ResourceStatus status = ResourceStatus::Ok;
    switch (undo.kind) {
      case Undo::Kind::ResetAssert:
        status = config_.resources->reset_assert(*config_.device, undo.name.view());
        reset_done = true;
        break;
      case Undo::Kind::ClockOff:
        if (reset_done && wait_us) config_.time->delay_us(wait_us);
        reset_done = false;
        status = config_.resources->clock_disable(*config_.device, undo.name.view());
        break;
      case Undo::Kind::PowerOff: status = config_.resources->power_off(*config_.device, undo.name.view()); break;
    }
    if (status != ResourceStatus::Ok && status != ResourceStatus::Unsupported) [[unlikely]] {
      ok = false;
      if (report) (void)resource_error("power-down", undo.name.view(), status);
    }
  }
  return ok;
}

int NvTegraEngine::power_up() {
  undo_count_ = 0;
  left_to_firmware_ = config_.resources == nullptr;
  int error = 0;
  driver::ITimeSource& time = *config_.time;
  const bool tegra30 = config_.soc->soc == NvTegraSoc::Tegra30;
  if (config_.resources) {
    switch (config_.kind) {
      case NvTegraEngineKind::Gr2d:   // 7.4: clock, then "mc" and "2d"
        error = node_clocks_on();
        if (error == 0) error = release("mc");
        if (error == 0) error = release("2d");
        break;
      case NvTegraEngineKind::Gr3d: {   // 7.4: the power domains, the clocks, then the resets
        for (uint32_t i = 0; i < config_.device->reference_count && error == 0; ++i) {
          const driver::PlatformReference& reference = config_.device->references[i];
          if (reference.kind == driver::PlatformReferenceKind::PowerDomain) error = domain_on(reference.name.view());
        }
        if (error == 0) error = node_clocks_on();
        if (error == 0) error = release("mc");
        if (error == 0) error = release("3d");
        if (error == 0 && tegra30) error = release("mc2");
        if (error == 0 && tegra30) error = release("3d2");
        break;
      }
      case NvTegraEngineKind::Vic:   // 7.5 step 1
        error = node_clocks_on();
        if (error == 0) time.delay_us(10);
        if (error == 0) error = release("vic");
        if (error == 0) time.delay_us(10);
        break;
      case NvTegraEngineKind::NvJpg:
      case NvTegraEngineKind::NvJpg1:
        error = node_clocks_on();
        if (error == 0) time.delay_us(20);
        break;
      case NvTegraEngineKind::NvDec:
        error = clock_on("nvdec");
        if (error == 0 && config_.soc->soc == NvTegraSoc::Tegra234) error = clock_on("fuse");
        if (error == 0 && config_.soc->soc == NvTegraSoc::Tegra234) error = clock_on("tsec_pka");
        if (error == 0) time.delay_us(10);
        break;
      case NvTegraEngineKind::NvEnc:
      case NvTegraEngineKind::Ofa:   // (as nv-oot: clock, 10-20 us)
        error = node_clocks_on();
        if (error == 0) time.delay_us(10);
        break;
    }
  } else if (config_.kind == NvTegraEngineKind::NvJpg || config_.kind == NvTegraEngineKind::NvJpg1) {
    time.delay_us(20);
  } else if (falcon_engine()) {
    time.delay_us(10);
  }
  if (error == 0 && falcon_engine()) {
    error = config_.kind == NvTegraEngineKind::NvDec && config_.soc->soc == NvTegraSoc::Tegra234 ? boot_rom() : boot();
  }
  if (error != 0) [[unlikely]] {
    if (config_.resources) (void)unwind(false);   // (the status keeps the step that failed)
    return error;
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  if (falcon_engine()) __atomic_store_n(&boots_, boots_ + 1, __ATOMIC_RELEASE);
  (void)status_.assign(left_to_firmware_ ? "running, power left to the firmware" : "running");
  return 0;
}

void NvTegraEngine::power_down() {
  const bool ok = config_.resources ? unwind(true) : true;
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  if (ok) (void)status_.assign("off");
}

// --- firmware and boot

int NvTegraEngine::load_firmware() {
  if (loaded_) return 0;
  const char* name = engine_firmware(config_.kind, config_.soc->soc);
  if (!name) [[unlikely]] {
    fail("no firmware known for this SoC");
    return E::kEnoent;
  }
  if (!config_.firmware) [[unlikely]] {
    fail("no firmware", name);
    return E::kEnoent;
  }
  ByteBuffer bytes(*config_.allocator);
  if (!config_.firmware->read(StringView(name), bytes)) [[unlikely]] {
    fail("no firmware", name);
    return E::kEnoent;
  }
  NvTegraFalconImageError parsed = NvTegraFalconImageError::None;
  NvTegraFalconImage image;
  if (riscv()) {
    ByteBuffer descriptor(*config_.allocator);
    if (!config_.firmware->read(StringView(kVic264Descriptor), descriptor)) [[unlikely]] {
      fail("no firmware", kVic264Descriptor);
      return E::kEnoent;
    }
    parsed = parse_riscv_descriptor(descriptor.view(), bytes.size(), &image);
  } else {
    parsed = parse_falcon_image(bytes.view(), config_.kind == NvTegraEngineKind::Vic, &image);
  }
  if (parsed != NvTegraFalconImageError::None) [[unlikely]] {
    fail("bad firmware", falcon_image_error_name(parsed));
    return E::kEinval;
  }
  // 7.5 "Load": the whole file in contiguous device memory the engine reaches, kept for the engine's lifetime.
  const driver::DmaZone zone = config_.soc->dma_bits <= 32 || !config_.soc->wide() ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  // In the shared domain the image is a kernel allocation, so it goes into the carveout (9.1), on an IOMMU page.
  NvTegraIovaRange* carveout = config_.shared ? &config_.shared->region(NvTegraIovaSpace::Region::Carveout) : nullptr;
  const uint64_t alignment = carveout && carveout->page_bytes() > 4096 ? carveout->page_bytes() : 4096;
  driver::DmaBuffer buffer;
  if (!buffer.allocate(*config_.allocator, image.load_bytes, alignment, zone)) [[unlikely]] {
    fail("out of memory for the firmware");
    return E::kEnomem;
  }
  buffer.view().first(bytes.size()).copy_from(bytes.view());
  buffer.clean();
  NvTegraIovaMapping mapping;
  if (carveout && !mapping.map(*carveout, buffer.bus(), buffer.size(), kIommuRead)) [[unlikely]] {
    fail("no room in the IOMMU carveout for the firmware");
    return E::kEnomem;
  }
  firmware_mapping_.reset();
  firmware_ = static_cast<driver::DmaBuffer&&>(buffer);
  firmware_mapping_ = static_cast<NvTegraIovaMapping&&>(mapping);
  image_ = image;
  __atomic_store_n(&loaded_, true, __ATOMIC_RELEASE);
  return 0;
}

int NvTegraEngine::falcon_error(const char* step, NvTegraFalconStatus status) {
  fail(step, falcon_status_name(status));
  return falcon_errno(status);
}

// 7.5 step 2: TRANSCFG and the THI stream IDs, when the SoC has stream IDs and the engine one. VIC and NVDEC (mainline) set both THI registers; the
// nv-oot engines (NVENC, OFA, NVJPG) set STREAMID0 only (5.8).
void NvTegraEngine::program_stream_ids() {
  if (!config_.soc->wide() || config_.stream_id == kStreamIdBypass) return;
  driver::IRegisterSpace& registers = *config_.registers;
  registers.write32(transcfg_offset(config_.kind, config_.soc->soc), r::kTranscfgValue);
  registers.write32(r::kThiStreamId0, config_.stream_id);
  if (config_.kind == NvTegraEngineKind::Vic || config_.kind == NvTegraEngineKind::NvDec) registers.write32(r::kThiStreamId1, config_.stream_id);
}

// After the boot: the NVDEC Tegra234 power and clock gating, then the activity-monitor mask and BORPS of nv-oot (Tegra234), 5.8.
void NvTegraEngine::post_boot() {
  if (config_.soc->soc != NvTegraSoc::Tegra234) return;
  driver::IRegisterSpace& registers = *config_.registers;
  if (config_.kind == NvTegraEngineKind::NvDec) {
    registers.write32(r::kNvdecPg1, r::kNvdecPg1Value);
    registers.write32(r::kNvdecPg, r::kNvdecPgValue);
    for (const r::RegisterValue& entry : r::kNvdecClockGating) registers.write32(entry.offset, entry.value);
    (void)registers.update32(r::kNvdecCgSlcgCtrl, r::kNvdecSlcgIdleDisable, 0);
    registers.write32(r::kNvdecRiscvCg, r::kNvdecRiscvCgValue);
    NvTegraFalcon falcon(registers, *config_.time);   // the RISC-V NVDEC's firmware owns its activity monitor: methods
    falcon.execute_method_word(r::kNvdecMethodActmonMask, r::kActmonMaskValue);
    falcon.execute_method_word(r::kNvdecMethodActmonBorps, r::kActmonBorpsActive);
    return;
  }
  const uint32_t transcfg = transcfg_offset(config_.kind, config_.soc->soc);
  registers.write32(transcfg + r::kActmonMaskFromTranscfg, r::kActmonMaskValue);
  registers.write32(transcfg + r::kActmonBorpsFromTranscfg, r::kActmonBorpsActive);
}

int NvTegraEngine::boot() {
  int error = load_firmware();
  if (error != 0) [[unlikely]] return error;
  driver::IRegisterSpace& registers = *config_.registers;
  program_stream_ids();
  if (config_.kind == NvTegraEngineKind::Vic) registers.write32(r::kVicCg, r::kVicCgValue);   // 7.5 step 3
  if (config_.kind == NvTegraEngineKind::Ofa && config_.soc->soc == NvTegraSoc::Tegra234) {
    registers.write32(r::kOfaSafetyRamInitReq, 1);
    uint32_t last = 0;
    if (!registers.poll32(r::kOfaSafetyRamInitDone, 0xFFFFFFFFu, 1, *config_.time, r::kIdleTimeoutUs, r::kPollUs, &last)) [[unlikely]] {
      return falcon_error("safety RAM", last == 0xFFFFFFFFu ? NvTegraFalconStatus::DeviceLost : NvTegraFalconStatus::IdleTimeout);
    }
  }
  NvTegraFalcon falcon(registers, *config_.time);
  NvTegraFalconStatus status = falcon.boot(image_iova(), image_, riscv());
  if (status != NvTegraFalconStatus::Ok) [[unlikely]] return falcon_error("boot", status);
  // 8.3: old VIC firmware is told where its FCE lies.
  if (image_.fce_present) {
    falcon.execute_method(r::kVicSetFceUcodeSize, image_.fce_size);
    falcon.execute_method(r::kVicSetFceUcodeOffset, static_cast<uint32_t>((image_iova() + image_.fce_data_offset) >> 8));
    status = falcon.wait_idle(false);
    if (status != NvTegraFalconStatus::Ok) [[unlikely]] return falcon_error("FCE", status);
  }
  post_boot();
  return 0;
}

// 8.4: the Tegra234 NVDEC from carveout 1, boot loader then OS, with a reset pulse between the two.
int NvTegraEngine::boot_rom() {
  uint64_t base = 0;
  if (!config_.carveouts || !config_.carveouts->carveout_base(1, &base)) [[unlikely]] {
    fail("carveout 1 unknown (memory controller)");
    return E::kEnodev;
  }
  const NvTegraBootRomOffsets& o = config_.boot_rom;
  if (o.all_zero()) [[unlikely]] {
    fail("no boot-ROM offsets");
    return E::kEinval;
  }
  NvTegraBootRomStage loader, os;
  if (!add_offset(base, o.bl_manifest, &loader.manifest) || !add_offset(base, o.bl_code, &loader.code) || !add_offset(base, o.bl_data, &loader.data) ||
      !add_offset(base, o.os_manifest, &os.manifest) || !add_offset(base, o.os_code, &os.code) || !add_offset(base, o.os_data, &os.data)) [[unlikely]] {
    fail("boot-ROM offsets overflow");
    return E::kEinval;
  }
  NvTegraFalcon falcon(*config_.registers, *config_.time);
  NvTegraFalconStatus status = falcon.boot_rom_start(loader);
  if (status != NvTegraFalconStatus::Ok) [[unlikely]] return falcon_error("boot loader", status);
  if (config_.resources) {
    ResourceStatus pulse = config_.resources->reset_assert(*config_.device, "nvdec");
    if (pulse == ResourceStatus::Ok) pulse = config_.resources->reset_release(*config_.device, "nvdec");
    if (pulse != ResourceStatus::Ok && pulse != ResourceStatus::Unsupported) [[unlikely]] return resource_error("reset", "nvdec", pulse);
  }
  status = falcon.boot_rom_start(os);
  if (status != NvTegraFalconStatus::Ok) [[unlikely]] return falcon_error("firmware", status);
  post_boot();
  return 0;
}

}  // namespace hardware::nv_tegra
