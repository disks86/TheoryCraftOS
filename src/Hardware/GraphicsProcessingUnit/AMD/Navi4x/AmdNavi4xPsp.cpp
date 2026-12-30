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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xPsp.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint64_t kPage = kGpuPageBytes;
constexpr uint64_t kMapChunk = 64;

uint32_t fw_index(amd_fw::Ip ip) { return static_cast<uint32_t>(ip); }

void copy_block(FwSegments& out, amd_fw::Ip ip, const SegmentBases& bases, reg::Block block) {
  const uint32_t b = static_cast<uint32_t>(block), i = fw_index(ip);
  const uint8_t count = bases.count[b] < kMaxSegments ? bases.count[b] : static_cast<uint8_t>(kMaxSegments);
  for (uint32_t s = 0; s < count; ++s) out.base[i][s] = bases.base[b][s];
  out.count[i] = count;
}

amd_fw::IpVersion fw_version(IpVersion v) { return amd_fw::IpVersion{v.major, v.minor, v.revision}; }

bool supported_mp0(IpVersion mp0) {
  return mp0.major == 14 && mp0.minor == 0 && (mp0.revision == 2 || mp0.revision == 3 || mp0.revision == 5);
}

}  // namespace

// --- the firmware device -------------------------------------------------------------------------------------------------------------------

FwSegments fw_segments(const SegmentBases& bases) {
  FwSegments out;
  copy_block(out, amd_fw::Ip::Mp0, bases, reg::Block::kMp0);
  copy_block(out, amd_fw::Ip::Mp1, bases, reg::Block::kMp1);
  copy_block(out, amd_fw::Ip::Smuio, bases, reg::Block::kSmuio);
  copy_block(out, amd_fw::Ip::Gc, bases, reg::Block::kGc);
  copy_block(out, amd_fw::Ip::Nbio, bases, reg::Block::kNbio);
  return out;
}

void fw_segments_add_discovery(FwSegments& segments, const amd_core::DiscoveryTable& table) {
  struct Pair {
    amd_fw::Ip fw;
    amd_core::Ip core;
  };
  constexpr Pair kPairs[] = {{amd_fw::Ip::Thm, amd_core::Ip::kThm}, {amd_fw::Ip::Pwr, amd_core::Ip::kPwr}};
  for (const Pair& pair : kPairs) {
    const amd_core::IpEntry* entry = table.find(pair.core, 0);
    if (!entry) continue;   // not every table lists THM / PWR
    const uint32_t i = fw_index(pair.fw);
    const uint8_t count = entry->base_count < kMaxSegments ? entry->base_count : static_cast<uint8_t>(kMaxSegments);
    for (uint32_t s = 0; s < count; ++s) segments.base[i][s] = entry->base[s];
    segments.count[i] = count;
  }
}

AmdNavi4xFwDevice::~AmdNavi4xFwDevice() {
  kernel::ScopedMutex guard(lock_);
  for (Slot& slot : slots_) free_slot(slot);
}

bool AmdNavi4xFwDevice::segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const {
  const uint32_t i = fw_index(ip);
  if (i >= kFwIpCount || instance != 0 || segment >= segments_.count[i]) [[unlikely]] return false;
  *dword_base = segments_.base[i][segment];
  return true;
}

uint32_t AmdNavi4xFwDevice::smn_read32(uint32_t address) { return mmio_.smn_read32(address); }

void AmdNavi4xFwDevice::smn_write32(uint32_t address, uint32_t value) { mmio_.smn_write32(address, value); }

void AmdNavi4xFwDevice::hdp_flush() {
  {
    kernel::ScopedMutex guard(lock_);
    for (const Slot& slot : slots_) {
      if (slot.live) slot.memory.clean();
    }
  }
  amd_navi4x::hdp_flush(mmio_, hdp_);
}

void AmdNavi4xFwDevice::hdp_invalidate() {
  kernel::ScopedMutex guard(lock_);
  for (const Slot& slot : slots_) {
    if (slot.live) slot.memory.invalidate();
  }
}

bool AmdNavi4xFwDevice::allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  *out = amd_fw::GpuBuffer();
  if (placement == amd_fw::Placement::Vram) [[unlikely]] return false;   // no CPU view of video memory (header)
  if (alignment < kPage) alignment = kPage;
  if (bytes == 0 || (alignment & (alignment - 1)) != 0 || bytes > gart_.pages() * kPage) [[unlikely]] return false;
  const uint64_t pages = (bytes + kPage - 1) / kPage;
  const uint64_t slack = alignment / kPage - 1;
  if (slack > gart_.pages() - pages) [[unlikely]] return false;

  kernel::ScopedMutex guard(lock_);
  Slot* slot = nullptr;
  uint64_t index = 0;
  for (; index < kMaxBuffers; ++index) {
    if (!slots_[index].live) {
      slot = &slots_[index];
      break;
    }
  }
  if (!slot) [[unlikely]] return false;
  if (!slot->memory.allocate(allocator_, pages * kPage, kPage)) [[unlikely]] return false;
  const Optional<uint64_t> first = gart_.allocate(pages + slack);
  if (!first.has_value()) [[unlikely]] {
    slot->memory.release();
    return false;
  }
  // The first page whose GPU address is a multiple of `alignment`, inside the run (the slack covers the distance).
  const uint64_t start = gart_.gpu_address(first.value());
  const uint64_t aligned = (start + alignment - 1) & ~(alignment - 1);
  const uint64_t mapped = first.value() + (aligned - start) / kPage;
  for (uint64_t done = 0; done < pages;) {
    uint64_t bus[kMapChunk] = {};
    const uint64_t count = pages - done < kMapChunk ? pages - done : kMapChunk;
    for (uint64_t i = 0; i < count; ++i) bus[i] = slot->memory.bus() + (done + i) * kPage;
    if (gart_.map(mapped + done, ArrayView<const uint64_t>(bus, count)) != MemoryStatus::kOk) [[unlikely]] {
      if (done != 0) (void)gart_.unmap(mapped, done);
      (void)gart_.release(first.value());
      slot->memory.release();
      return false;
    }
    done += count;
  }
  slot->first_page = first.value();
  slot->mapped_page = mapped;
  slot->pages = pages;
  slot->live = true;
  out->cpu = slot->memory.view().first(bytes);
  out->gpu_address = aligned;
  out->vram_physical = 0;
  out->in_vram = false;
  out->cookie = index + 1;
  return true;
}

void AmdNavi4xFwDevice::free_slot(Slot& slot) {
  if (!slot.live) return;
  (void)gart_.unmap(slot.mapped_page, slot.pages);
  (void)gart_.release(slot.first_page);
  slot.memory.release();
  slot = Slot();
}

void AmdNavi4xFwDevice::release(amd_fw::GpuBuffer& buffer) {
  if (!buffer.valid()) return;
  kernel::ScopedMutex guard(lock_);
  if (buffer.cookie >= 1 && buffer.cookie <= kMaxBuffers) free_slot(slots_[buffer.cookie - 1]);
  buffer = amd_fw::GpuBuffer();
}

uint32_t AmdNavi4xFwDevice::live_buffers() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  for (const Slot& slot : slots_) n += slot.live;
  return n;
}

// --- the firmware buffer -------------------------------------------------------------------------------------------------------------------

const char* psp_plan_error_name(PspPlanError error) {
  switch (error) {
    case PspPlanError::kNone: return "none";
    case PspPlanError::kMissingImage: return "missing image";
    case PspPlanError::kTooMany: return "too many images";
    case PspPlanError::kLayout: return "layout overflow";
    case PspPlanError::kBufferTooSmall: return "buffer too small";
  }
  return "unknown";
}

const PspPlanImage* PspPlan::find(UcodeId id) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (images[i].id == id) return &images[i];
  }
  return nullptr;
}

namespace {

class PlanBuilder {
 public:
  explicit PlanBuilder(PspPlan& plan) : plan_(plan) {}
  // A required part: empty is kMissingImage.
  void need(UcodeId id, ConstByteView bytes) {
    if (bytes.empty()) [[unlikely]] {
      fail(PspPlanError::kMissingImage);
      return;
    }
    add(id, bytes);
  }
  // An optional part: left out when empty.
  void maybe(UcodeId id, ConstByteView bytes) {
    if (!bytes.empty()) add(id, bytes);
  }
  void add(UcodeId id, ConstByteView bytes) {
    if (error_ != PspPlanError::kNone) return;
    if (plan_.count >= kMaxPspImages || plan_.find(id) != nullptr || bytes.size() > UINT32_MAX) [[unlikely]] {
      fail(PspPlanError::kTooMany);
      return;
    }
    amd_fw::FirmwareBufferLayout::Placement placement;
    if (layout_.add(static_cast<uint32_t>(bytes.size()), &placement) != amd_fw::LayoutError::None) [[unlikely]] {
      fail(PspPlanError::kLayout);
      return;
    }
    plan_.images[plan_.count] = PspPlanImage{id, bytes};
    plan_.placement[plan_.count] = placement;
    ++plan_.count;
  }
  PspPlanError finish() {
    plan_.buffer_bytes = layout_.total_bytes();
    return error_;
  }

 private:
  void fail(PspPlanError error) {
    if (error_ == PspPlanError::kNone) error_ = error;
  }
  PspPlan& plan_;
  amd_fw::FirmwareBufferLayout layout_;
  PspPlanError error_ = PspPlanError::kNone;
};

}  // namespace

PspPlanError plan_psp_images(const Gc12Firmware& f, ArrayView<const PspPlanImage> extra, PspPlan* out) {
  PspPlan plan;
  PlanBuilder b(plan);
  // Every image in driver microcode-ID order is the loader's business; the buffer order is free. SDMA first, then the graphics core.
  b.need(UcodeId::SdmaRs64, f.sdma.code);
  b.need(UcodeId::CpRs64Pfp, f.pfp.code);
  b.need(UcodeId::CpRs64Me, f.me.code);
  b.need(UcodeId::CpRs64Mec, f.mec.code);
  b.need(UcodeId::CpRs64PfpP0Stack, f.pfp.data);
  b.need(UcodeId::CpRs64PfpP1Stack, f.pfp.data);
  b.need(UcodeId::CpRs64MeP0Stack, f.me.data);
  b.need(UcodeId::CpRs64MeP1Stack, f.me.data);
  constexpr UcodeId kMecStacks[kMecPspStacks] = {UcodeId::CpRs64MecP0Stack, UcodeId::CpRs64MecP1Stack, UcodeId::CpRs64MecP2Stack,
                                                 UcodeId::CpRs64MecP3Stack};
  for (UcodeId id : kMecStacks) b.need(id, f.mec.data);
  b.need(UcodeId::CpMes, f.mes[0].code);
  b.need(UcodeId::CpMesData, f.mes[0].data);
  b.need(UcodeId::CpMes1, f.mes[1].code);
  b.need(UcodeId::CpMes1Data, f.mes[1].data);
  b.need(UcodeId::ImuI, f.imu.iram);
  b.need(UcodeId::ImuD, f.imu.dram);
  b.maybe(UcodeId::RlcRestoreListCntl, f.rlc.save_restore_cntl.bytes);
  b.maybe(UcodeId::RlcRestoreListGpmMem, f.rlc.save_restore_gpm.bytes);
  b.maybe(UcodeId::RlcRestoreListSrmMem, f.rlc.save_restore_srm.bytes);
  b.maybe(UcodeId::RlcIram, f.rlc.iram);
  b.maybe(UcodeId::RlcDram, f.rlc.dram);
  b.need(UcodeId::RlcG, f.rlc.code);
  b.need(UcodeId::Smc, f.smu);
  for (const PspPlanImage& image : extra) b.need(image.id, image.bytes);
  const PspPlanError error = b.finish();
  if (error != PspPlanError::kNone) [[unlikely]] return error;
  *out = plan;
  return PspPlanError::kNone;
}

PspPlanError fill_psp_buffer(const PspPlan& plan, ByteView buffer, uint64_t gpu_address, ArrayView<amd_fw::PspUcode> out) {
  if (buffer.size() < plan.buffer_bytes || out.size() < plan.count || plan.count > kMaxPspImages) [[unlikely]] {
    return PspPlanError::kBufferTooSmall;
  }
  buffer.first(plan.buffer_bytes).fill(0);
  for (uint32_t i = 0; i < plan.count; ++i) {
    const PspPlanImage& image = plan.images[i];
    const amd_fw::FirmwareBufferLayout::Placement& at = plan.placement[i];
    ByteView target;
    if (at.bytes != image.bytes.size() || !buffer.try_subview(Slice(at.offset, at.bytes), &target)) [[unlikely]] {
      return PspPlanError::kBufferTooSmall;
    }
    (void)target.copy_from(image.bytes);
    out[i] = amd_fw::PspUcode{image.id, gpu_address + at.offset, at.bytes};
  }
  return PspPlanError::kNone;
}

// --- 14.0.5 TOC ----------------------------------------------------------------------------------------------------------------------------

amd_fw::HeaderError parse_psp_toc_file(ConstByteView file, amd_fw::PspContainer* out) {
  amd_fw::PspContainer container;
  ConstByteView payload;
  const amd_fw::HeaderError error = amd_fw::parse_common(file, &container.header, &payload);
  if (error != amd_fw::HeaderError::None) [[unlikely]] return error;
  if (container.header.header_major != 1) [[unlikely]] return amd_fw::HeaderError::BadVersion;
  if (payload.empty()) [[unlikely]] return amd_fw::HeaderError::BadOffset;
  container.images[static_cast<uint32_t>(amd_fw::PspImage::Toc)] = amd_fw::FirmwareImage{payload, container.header.ucode_version};
  // The word after the common header (where a v1 container keeps its feature version) is the TOC's feature version (section 17
  // FW_VERSION; status file).
  ByteReader feature(file);
  if (feature.seek(amd_fw::kCommonHeaderBytes)) container.feature_version = feature.le32();
  if (!feature.ok()) [[unlikely]] return amd_fw::HeaderError::Truncated;
  *out = container;
  return amd_fw::HeaderError::None;
}

PspVersions psp_versions(const amd_fw::PspContainer& container, const amd_fw::TaContainer* ta) {
  PspVersions v;
  const uint32_t sos = container.image(amd_fw::PspImage::Sos).version, toc = container.image(amd_fw::PspImage::Toc).version;
  if (container.header.header_major == 1) {
    // v1 (and the 14.0.5 TOC file): the header's microcode version, the feature word after the header.
    v.sos = container.image(amd_fw::PspImage::Sos).present() ? container.header.ucode_version : 0;
    v.sos_feature = container.image(amd_fw::PspImage::Sos).present() ? container.feature_version : 0;
    v.toc = container.image(amd_fw::PspImage::Toc).present() ? container.header.ucode_version : 0;
    v.toc_feature = container.image(amd_fw::PspImage::Toc).present() ? container.feature_version : 0;
  } else {
    // v2: each descriptor's firmware version is both.
    v.sos = v.sos_feature = sos;
    v.toc = v.toc_feature = toc;
  }
  if (ta) {
    for (uint32_t i = 0; i < amd_fw::kTaImageCount; ++i) v.ta[i] = ta->images[i].version;
  }
  return v;
}

// --- the files -----------------------------------------------------------------------------------------------------------------------------

bool PspFileSet::read(driver::IFirmwareSource& source, const FirmwareTarget& target, bool unified_mes, Image* missing) {
  const bool v5 = target.mp0.major == 14 && target.mp0.minor == 0 && target.mp0.revision == 5;
  unified_ = unified_mes;
  has_sos_ = !v5;
  has_toc_ = v5;
  struct Wanted {
    Image image;
    ByteBuffer* into;
    bool required;
  };
  const Wanted wanted[] = {
      {v5 ? Image::kPspToc : Image::kPspSos, v5 ? &toc_ : &sos_, true},
      {Image::kPfp, &pfp_, true}, {Image::kMe, &me_, true}, {Image::kMec, &mec_, true},
      {Image::kRlc, &rlc_, true}, {Image::kImu, &imu_, true}, {Image::kSdma, &sdma_, true},
      {unified_mes ? Image::kUniMes : Image::kMes, &mes_, true}, {Image::kMes1, &mes1_, !unified_mes},
      {Image::kSmu, &smu_, true}, {Image::kPspTa, &ta_, false},
  };
  for (const Wanted& w : wanted) {
    if (w.image == Image::kMes1 && unified_mes) continue;
    FirmwareName name;
    const bool named = firmware_name(target, w.image, &name);
    const bool found = named && source.read(name.view(), *w.into);
    if (w.image == Image::kPspTa) {
      has_ta_ = found;
      continue;
    }
    if (!found) [[unlikely]] {
      if (missing) *missing = w.image;
      return false;
    }
  }
  return true;
}

PspFiles PspFileSet::views() const {
  PspFiles f;
  if (has_sos_) f.sos = sos_.view();
  if (has_toc_) f.toc = toc_.view();
  if (has_ta_) f.ta = ta_.view();
  f.pfp = pfp_.view();
  f.me = me_.view();
  f.mec = mec_.view();
  f.rlc = rlc_.view();
  f.imu = imu_.view();
  f.sdma = sdma_.view();
  f.mes = mes_.view();
  if (!unified_) f.mes1 = mes1_.view();
  f.smu = smu_.view();
  return f;
}

// --- the load ------------------------------------------------------------------------------------------------------------------------------

const char* psp_boot_error_name(PspBootError error) {
  switch (error) {
    case PspBootError::kNone: return "none";
    case PspBootError::kVersion: return "MP0 version not 14.0.2/3/5";
    case PspBootError::kBadFile: return "bad firmware file";
    case PspBootError::kPlan: return "firmware buffer plan";
    case PspBootError::kNoMemory: return "out of memory";
    case PspBootError::kInit: return "PSP init";
    case PspBootError::kLoad: return "PSP load";
    case PspBootError::kNotReady: return "not running";
  }
  return "unknown";
}

uint8_t navi4x_psp_tas(bool display_hardware) {
  return display_hardware ? static_cast<uint8_t>(amd_fw::ta_bit(amd_fw::TaImage::Hdcp) | amd_fw::ta_bit(amd_fw::TaImage::Dtm)) : 0;
}

amd_fw::PspLoadOptions navi4x_psp_load_options(const PspStartConfig& config) {
  amd_fw::PspLoadOptions o;
  o.apu = false;
  o.in_reset = config.in_reset;
  o.resume = config.resume;
  o.runtime_pm_baco = config.runtime_pm_baco;
  o.ras_enabled = false;
  o.display_hardware = config.display_hardware;
  o.xgmi_hive = false;
  o.memory_training = config.training.enabled && config.training.vram != nullptr;   // 8.11, 8.12 (plan_memory_training)
  o.tas = navi4x_psp_tas(config.display_hardware);
  return o;
}

// Step 1 of the load (FirmwarePspSmu 8.11): asked only when navi4x_psp_load_options() set memory_training, after AmdFwPsp::init.
amd_fw::PspStatus AmdNavi4xPsp::train_memory() {
  if (!training_.vram || !psp_ || training_cache_.size() < amd_fw::kGddr6TrainingDataBytes) [[unlikely]] {
    training_status_ = amd_fw::PspStatus::BadArgument;
    training_step_ = amd_fw::TrainingStep::Arguments;
    return training_status_;
  }
  // The cache's signature is the driver's own knowledge here (a save that succeeded); the PSP-to-host header is never taken as valid.
  amd_fw::TrainingCacheState state;
  state.cache_signature_valid = cache_valid_;
  const uint32_t requested = training_resume_ ? amd_fw::kTrainShort : amd_fw::kTrainLong;
  training_ops_ = amd_fw::memory_training_operations(requested, state);
  amd_fw::AmdFwMemoryTraining training(*psp_, device_, *training_.vram);
  training_status_ = training.run(training_.area_offset, training_ops_, training_cache_.writable_view());
  training_step_ = training.failed_step();
  if (training_status_ != amd_fw::PspStatus::Ok) [[unlikely]] {
    cache_valid_ = false;   // the next training starts again from a long one
    return training_status_;
  }
  if (training_ops_ & amd_fw::kTrainSave) cache_valid_ = true;
  return amd_fw::PspStatus::Ok;
}

bool AmdNavi4xPsp::prepare_mp1_for_unload() {
  return false;   // asked only on MP0 11.0.2 / 11.0.4
}

bool AmdNavi4xPsp::ta_started(amd_fw::TaImage ta, uint32_t, const amd_fw::GpuBuffer&) {
  // HDCP and DTM have no initialisation of their own; the other TAs are not asked for (navi4x_psp_tas), so one that appears is refused.
  return ta == amd_fw::TaImage::Hdcp || ta == amd_fw::TaImage::Dtm;
}

void AmdNavi4xPsp::release_firmware() { device_.release(firmware_); }

PspBootError AmdNavi4xPsp::start(const PspFiles& files, const PspStartConfig& config, PspBootReport* report) {
  PspBootReport r;
  auto finish = [&](PspBootError error) {
    r.error = error;
    if (report) *report = r;
    return error;
  };
  if (!supported_mp0(config.mp0)) [[unlikely]] return finish(PspBootError::kVersion);
  const bool v5 = config.mp0.revision == 5;
  auto bad = [&](Image image, amd_fw::HeaderError error) {
    r.file = image;
    r.header = error;
    return finish(PspBootError::kBadFile);
  };

  // Parse every file (views into them; nothing copied yet).
  amd_fw::PspContainer sos;
  amd_fw::HeaderError e = v5 ? parse_psp_toc_file(files.toc, &sos) : amd_fw::parse_psp_container(files.sos, amd_fw::PspContainerOptions(), &sos);
  if (e != amd_fw::HeaderError::None) [[unlikely]] return bad(v5 ? Image::kPspToc : Image::kPspSos, e);
  amd_fw::TaContainer ta;
  const bool has_ta = !files.ta.empty();
  if (has_ta) {
    e = amd_fw::parse_ta_container(files.ta, &ta);
    if (e != amd_fw::HeaderError::None) [[unlikely]] return bad(Image::kPspTa, e);
  }
  Gc12Firmware gc;
  if ((e = parse_rs64(files.pfp, &gc.pfp)) != amd_fw::HeaderError::None) [[unlikely]] return bad(Image::kPfp, e);
  if ((e = parse_rs64(files.me, &gc.me)) != amd_fw::HeaderError::None) [[unlikely]] return bad(Image::kMe, e);
  if ((e = parse_rs64(files.mec, &gc.mec)) != amd_fw::HeaderError::None) [[unlikely]] return bad(Image::kMec, e);
  if ((e = parse_rlc(files.rlc, &gc.rlc)) != amd_fw::HeaderError::None) [[unlikely]] return bad(Image::kRlc, e);
  if ((e = parse_imu(files.imu, &gc.imu)) != amd_fw::HeaderError::None) [[unlikely]] return bad(Image::kImu, e);
  if ((e = parse_sdma(files.sdma, &gc.sdma)) != amd_fw::HeaderError::None) [[unlikely]] return bad(Image::kSdma, e);
  if ((e = parse_mes(files.mes, &gc.mes[0])) != amd_fw::HeaderError::None) [[unlikely]] {
    return bad(config.unified_mes ? Image::kUniMes : Image::kMes, e);
  }
  if (config.unified_mes) {
    gc.mes[1] = gc.mes[0];   // the unified image runs on both pipes (status file)
  } else if ((e = parse_mes(files.mes1, &gc.mes[1])) != amd_fw::HeaderError::None) [[unlikely]] {
    return bad(Image::kMes1, e);
  }
  amd_fw::SmcHeader smc;
  if ((e = amd_fw::parse_smc(files.smu, &smc)) != amd_fw::HeaderError::None) [[unlikely]] return bad(Image::kSmu, e);
  gc.smu = smc.payload;
  versions_ = psp_versions(sos, has_ta ? &ta : nullptr);

  // The training cache (8.11) is made once and kept across suspend and resume.
  training_ = config.training;
  training_resume_ = config.resume;
  training_ops_ = 0;
  training_step_ = amd_fw::TrainingStep::None;
  training_status_ = amd_fw::PspStatus::Ok;
  if (config.training.enabled && training_cache_.size() == 0 && !training_cache_.put_zeros(amd_fw::kGddr6TrainingDataBytes)) [[unlikely]]
    return finish(PspBootError::kNoMemory);

  PspPlan plan;
  r.plan = plan_psp_images(gc, config.extra, &plan);
  if (r.plan != PspPlanError::kNone) [[unlikely]] return finish(PspBootError::kPlan);

  // The firmware buffer (GTT, 8.6.1), filled and flushed for the PSP.
  release_firmware();
  if (!device_.allocate(plan.buffer_bytes, kPage, amd_fw::Placement::Gtt, &firmware_)) [[unlikely]] return finish(PspBootError::kNoMemory);
  amd_fw::PspUcode ucodes[kMaxPspImages];
  r.plan = fill_psp_buffer(plan, firmware_.cpu, firmware_.gpu_address, ArrayView<amd_fw::PspUcode>(ucodes, plan.count));
  if (r.plan != PspPlanError::kNone) [[unlikely]] {
    release_firmware();
    return finish(PspBootError::kPlan);
  }
  device_.hdp_flush();

  // The PSP and its loader survive suspend (the TMR is kept); a cold start makes them anew.
  if (!psp_ || !config.resume) {
    loader_ = UniquePointer<amd_fw::AmdFwPspLoader>();
    psp_ = UniquePointer<amd_fw::AmdFwPsp>::make(allocator_, device_, time_);
    if (!psp_) [[unlikely]] {
      release_firmware();
      return finish(PspBootError::kNoMemory);
    }
    loader_ = UniquePointer<amd_fw::AmdFwPspLoader>::make(allocator_, device_, *psp_, static_cast<amd_fw::IPspLoadHooks&>(*this));
    if (!loader_) [[unlikely]] {
      psp_ = UniquePointer<amd_fw::AmdFwPsp>();
      release_firmware();
      return finish(PspBootError::kNoMemory);
    }
  }
  const amd_fw::IpVersion mp0 = fw_version(config.mp0);
  r.status = psp_->init(mp0, false);
  if (r.status != amd_fw::PspStatus::Ok) [[unlikely]] {
    loader_ = UniquePointer<amd_fw::AmdFwPspLoader>();
    psp_ = UniquePointer<amd_fw::AmdFwPsp>();
    release_firmware();
    return finish(PspBootError::kInit);
  }

  amd_fw::PspLoadInputs inputs;
  inputs.sos = &sos;
  inputs.ta = has_ta ? &ta : nullptr;
  if (has_ta) inputs.asd = ta.image(amd_fw::TaImage::Asd).bytes;
  inputs.ucodes = ArrayView<const amd_fw::PspUcode>(ucodes, plan.count);
  r.status = loader_->load(mp0, false, inputs, navi4x_psp_load_options(config), &r.load);
  last_load_ = r.load;
  r.training_operations = training_ops_;
  r.training_step = training_step_;
  r.training_status = training_status_;
  if (r.status != amd_fw::PspStatus::Ok) [[unlikely]] {
    release_firmware();   // the loader destroyed the ring; the TMR stays with the loader for a retry
    running_ = false;
    return finish(PspBootError::kLoad);
  }
  // The firmware buffer is kept until stop() (the PSP copied the images into the TMR; a later start refills it).
  running_ = true;
  start_ras_ta(has_ta ? &ta : nullptr, config.ras, r);
  return finish(PspBootError::kNone);
}

const char* ras_ta_state_name(RasTaState state) {
  switch (state) {
    case RasTaState::kOff: return "off";
    case RasTaState::kNoImage: return "no RAS TA image";
    case RasTaState::kLoadFailed: return "RAS TA load failed";
    case RasTaState::kRunning: return "running";
  }
  return "unknown";
}

void AmdNavi4xPsp::start_ras_ta(const amd_fw::TaContainer* ta, const RasTaConfig& config, PspBootReport& r) {
  stop_ras_ta();
  r.ras = RasTaState::kOff;
  if (!config.enabled) return;
  const ConstByteView image = ta ? ta->image(amd_fw::TaImage::Ras).bytes : ConstByteView();
  if (image.empty()) {
    r.ras = RasTaState::kNoImage;
    return;
  }
  ras_ta_ = UniquePointer<amd_fw::AmdFwRasTa>::make(allocator_, *psp_, device_, false);
  if (!ras_ta_) [[unlikely]] {
    r.ras = RasTaState::kLoadFailed;
    r.ras_outcome.result = amd_fw::RasResult::PspFailed;
    r.ras_outcome.psp = amd_fw::PspStatus::NoMemory;
    return;
  }
  // FirmwarePspSmu 8.9: the GECC boot configuration first (Get, then Set as the policy decides; a refused Get changes nothing).
  amd_fw::GeccPolicy policy;
  policy.default_ecc_enabled = config.default_ecc_enabled;
  policy.ras_forced_on = false;
  policy.umc_ras_supported = true;   // only asked for with memory ECC (RasTaConfig::enabled)
  amd_fw::GeccAction action = amd_fw::GeccAction::None;
  if (ras_ta_->apply_gecc_policy(config.dynamic_boot_config, policy, &action) == amd_fw::PspStatus::Ok) r.gecc = action;
  // The init flags of a discrete GPU (ta_ras_init_flags): no poison mode, one partition (NPS unknown), the active UMCs, the memory type.
  amd_fw::RasInitFlags flags;
  flags.poison_mode = false;
  flags.dgpu_mode = true;
  flags.active_umc_mask = config.active_umc_mask;
  flags.vram_type = config.vram_type;
  amd_fw::RasOutcome outcome = ras_ta_->initialize(image, flags);
  if (outcome.result != amd_fw::RasResult::Ok) [[unlikely]] {
    ras_ta_ = UniquePointer<amd_fw::AmdFwRasTa>();
    r.ras = RasTaState::kLoadFailed;
    r.ras_outcome = outcome;
    return;
  }
  // The uncorrectable-error features of the covered blocks (the RAS core enables them block by block). A block the TA refuses stays off
  // and is not reported.
  uint32_t features = 0;
  outcome = ras_ta_->enable_features(amd_fw::RasTaBlock::Umc, amd_fw::RasTaErrorType::MultiUncorrectable, true);
  if (outcome.result == amd_fw::RasResult::Ok) features |= kRasFeatureUmc;
  else r.ras_outcome = outcome;
  if (config.df) {
    outcome = ras_ta_->enable_features(amd_fw::RasTaBlock::Df, amd_fw::RasTaErrorType::MultiUncorrectable, true);
    if (outcome.result == amd_fw::RasResult::Ok) features |= kRasFeatureDf;
    else r.ras_outcome = outcome;
  }
  ras_features_ = features;
  r.ras_features = features;
  r.ras = RasTaState::kRunning;
}

void AmdNavi4xPsp::stop_ras_ta() {
  if (ras_ta_ && ras_ta_->initialized() && running_) (void)ras_ta_->terminate();   // UNLOAD_TA; a refusal changes nothing here
  ras_ta_ = UniquePointer<amd_fw::AmdFwRasTa>();
  ras_features_ = 0;
}

PspBootError AmdNavi4xPsp::suspend(amd_fw::PspStatus* status) {
  if (!running_ || !loader_) [[unlikely]] return PspBootError::kNotReady;
  stop_ras_ta();   // the loader unloads only the TAs it started
  const amd_fw::PspStatus s = loader_->suspend();
  if (status) *status = s;
  running_ = false;
  return s == amd_fw::PspStatus::Ok ? PspBootError::kNone : PspBootError::kLoad;
}

// --- the video engines' loads ---------------------------------------------------------------------------------------------------------------

namespace {
// GFX_FW_TYPE of the DPG SRAM image of VCN instance `instance` (FirmwarePspSmu.Enums.md: VCN0_RAM 0x31, VCN1_RAM 0x32).
constexpr amd_fw::PspFwType kVcnRam[2] = {amd_fw::PspFwType::Vcn0Ram, amd_fw::PspFwType::Vcn1Ram};
}  // namespace

bool AmdNavi4xPsp::load_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) {
  if (instance >= 2 || bytes == 0 || address == 0) [[unlikely]] {
    video_status_ = amd_fw::PspStatus::BadArgument;
    return false;
  }
  if (!running_ || !psp_) [[unlikely]] {
    video_status_ = amd_fw::PspStatus::NoRing;
    return false;
  }
  video_status_ = psp_->load_ip_fw(address, bytes, static_cast<uint32_t>(kVcnRam[instance]));
  return video_status_ == amd_fw::PspStatus::Ok;
}

bool AmdNavi4xPsp::load_jpeg_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) {
  // JPEG 5.0.0 is one block (Navi4x.md 13.1): only instance 0 has an image type (JPEG_RAM 0x80).
  if (instance != 0 || bytes == 0 || address == 0) [[unlikely]] {
    video_status_ = amd_fw::PspStatus::BadArgument;
    return false;
  }
  if (!running_ || !psp_) [[unlikely]] {
    video_status_ = amd_fw::PspStatus::NoRing;
    return false;
  }
  video_status_ = psp_->load_ip_fw(address, bytes, static_cast<uint32_t>(amd_fw::PspFwType::JpegRam));
  return video_status_ == amd_fw::PspStatus::Ok;
}

bool AmdNavi4xPsp::set_mmhub_eco_security_level() {
  video_status_ = amd_fw::PspStatus::NotSupported;
  return false;
}

void AmdNavi4xPsp::stop() {
  stop_ras_ta();
  cache_valid_ = false;   // a start after a stop trains from the beginning
  training_ = PspStartConfig::Training();
  if (running_ && psp_) (void)psp_->ring_destroy();
  running_ = false;
  loader_ = UniquePointer<amd_fw::AmdFwPspLoader>();
  psp_ = UniquePointer<amd_fw::AmdFwPsp>();
  release_firmware();
}

}  // namespace hardware::amd_navi4x
