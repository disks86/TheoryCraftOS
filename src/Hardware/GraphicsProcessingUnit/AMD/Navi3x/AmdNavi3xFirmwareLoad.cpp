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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi3x {

namespace gc = reg::gc;
using Id = amd_fw::RlcAutoloadIdGc11;

const char* load_error_name(LoadError error) {
  switch (error) {
    case LoadError::None: return "none";
    case LoadError::Unreachable: return "register out of reach";
    case LoadError::Timeout: return "timeout";
    case LoadError::NoPowerUp: return "SMU refused the GFX power-up";
    case LoadError::BadImage: return "bad image";
    case LoadError::BadToc: return "bad TOC";
    case LoadError::BufferTooSmall: return "buffer too small";
    case LoadError::NotApplicable: return "not applicable";
  }
  return "?";
}

namespace {

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// Writes every dword of `image` (little-endian) to `data`.
void write_dwords(AmdNavi3xGc& gc, reg::Reg data, ConstByteView image) {
  ByteReader reader(image);
  while (reader.remaining() >= 4) gc.write(data, reader.le32());
}

// address = start, the dwords, address = end (the firmware-version convention of 8.3 and 8.8).
void load_through(AmdNavi3xGc& gc, reg::Reg address, reg::Reg data, uint32_t start, ConstByteView image, uint32_t end) {
  gc.write(address, start);
  write_dwords(gc, data, image);
  gc.write(address, end);
}

// Polls one GC register for (value & mask) == expected.
[[nodiscard]] bool poll(AmdNavi3xGc& gc, driver::ITimeSource& time, reg::Reg r, uint32_t mask, uint32_t expected, uint64_t timeout_us) {
  return driver::IRegisterSpace::poll(time, timeout_us, kPollStepUs, [&] { return (gc.read(r) & mask) == expected; });
}

[[nodiscard]] LoadError finish(const AmdNavi3xGc& gc, LoadError error) {
  if (gc.faulted()) [[unlikely]] return LoadError::Unreachable;
  return error;
}

constexpr uint32_t id_bit(Id id) { return static_cast<uint32_t>(id); }

}  // namespace

// --- 8.3 ----------------------------------------------------------------------------------------------------------------------------

void imu_load(AmdNavi3xGc& gc, const ImuV1& imu) {
  const uint32_t version = imu.header.ucode_version;
  load_through(gc, gc.at<gc::GfxImuIRamAddr>(), gc.at<gc::GfxImuIRamData>(), 0, imu.iram, version);
  load_through(gc, gc.at<gc::GfxImuDRamAddr>(), gc.at<gc::GfxImuDRamData>(), 0, imu.dram, version);
}

void imu_setup(AmdNavi3xGc& gc, bool debug_mode) {
  gc.write<gc::GfxImuC2pmsgAccessCtrl0>(kImuAccessCtrl0);
  gc.write<gc::GfxImuC2pmsgAccessCtrl1>(kImuAccessCtrl1);
  if (debug_mode) {
    (void)gc.update<gc::GfxImuC2pmsg16>(1, 1);
    (void)gc.update<gc::GfxImuScratch10>(kImuDebugScratch10, kImuDebugScratch10);
  }
}

LoadError imu_start(AmdNavi3xGc& gc, driver::ITimeSource& time, IGfxImuPower* apu_power) {
  gc.set_field<gc::GfxImuCoreCtrl>(gc::GfxImuCoreCtrl::kCreset, 0);
  if (gc.faulted()) [[unlikely]] return LoadError::Unreachable;
  if (apu_power && !apu_power->enable_gfx_imu()) [[unlikely]] return LoadError::NoPowerUp;
  if (!poll(gc, time, gc.at<gc::GfxImuGfxResetCtrl>(), kImuGfxResetReleased, kImuGfxResetReleased, kUsecTimeoutUs)) [[unlikely]]
    return finish(gc, LoadError::Timeout);
  return finish(gc, LoadError::None);
}

void set_gpa_override(AmdNavi3xGc& gc) {
  gc.set_field<gc::CpcPspDebug>(gc::CpcPspDebug::kGpaOverride, 1);
  gc.set_field<gc::CpgPspDebug>(gc::CpgPspDebug::kGpaOverride, 1);
}

// --- 8.5 ----------------------------------------------------------------------------------------------------------------------------

ArrayView<const tables::RlcRamEntry> rlc_ram_table(IpVersion version) {
  switch (version.base()) {
    case ip_version(11, 0, 0): return tables::kRlcRamGc1100;
    case ip_version(11, 0, 2): return tables::kRlcRamGc1102;
    case ip_version(11, 0, 3): return tables::kRlcRamGc1103;
    default: return {};
  }
}

uint32_t rlc_ram_value(const tables::RlcRamEntry& entry, const VramRange& vram) {
  switch (entry.runtime) {
    case tables::RlcRamValue::AgpBase: return 0x00FFFFFF;
    case tables::RlcRamValue::AgpTop: return 0;
    case tables::RlcRamValue::FbLocationBase: return static_cast<uint32_t>(vram.start >> 24);
    case tables::RlcRamValue::FbLocationTop: return static_cast<uint32_t>(vram.end >> 24);
    case tables::RlcRamValue::Fixed: break;
  }
  return entry.value;
}

LoadError program_rlc_ram(AmdNavi3xGc& gc, IpVersion version, const VramRange& vram) {
  const ArrayView<const tables::RlcRamEntry> table = rlc_ram_table(version);
  if (table.empty()) [[unlikely]] return LoadError::NotApplicable;
  const reg::Reg high = gc.at<gc::GfxImuRlcRamAddrHigh>(), low = gc.at<gc::GfxImuRlcRamAddrLow>(), data = gc.at<gc::GfxImuRlcRamData>();
  gc.write<gc::GfxImuRlcRamIndex>(0x2);
  for (const tables::RlcRamEntry& entry : table) {
    gc.write(high, 0);
    gc.write(low, reg::gc_dword(entry.location) | entry.flags);
    gc.write(data, rlc_ram_value(entry, vram));
  }
  gc.write(high, 0);
  gc.write(low, 0);
  gc.write(data, 0);
  gc.set_field<gc::GfxImuRlcRamIndex>(gc::GfxImuRlcRamIndex::kRamValid, 1);
  return finish(gc, LoadError::None);
}

// --- 7.3 step 3 ---------------------------------------------------------------------------------------------------------------------

reg::Reg bootload_status_register(const AmdNavi3xGc& gc, bool apu) {
  return apu ? kApuBootloadStatus : gc.at<gc::RlcRlcsBootloadStatus>();
}

LoadError wait_bootload(AmdNavi3xGc& gc, driver::ITimeSource& time, bool apu) {
  const reg::Reg status = bootload_status_register(gc, apu), cp_stat = gc.at<gc::CpStat>();
  const uint32_t complete = static_cast<uint32_t>(gc::RlcRlcsBootloadStatus::kBootloadComplete.mask());
  const bool done = driver::IRegisterSpace::poll(time, kUsecTimeoutUs, kPollStepUs, [&] {
    const uint32_t cp = gc.read(cp_stat);
    const uint32_t boot = gc.read(status);
    return (cp == 0) & ((boot & complete) != 0);
  });
  return finish(gc, done ? LoadError::None : LoadError::Timeout);
}

// --- 8.4 ----------------------------------------------------------------------------------------------------------------------------

CpImage cp_image(const amd_fw::GfxV1& f32) { return CpImage{f32.payload, {}, 0, f32.header.ucode_version}; }
CpImage cp_image(const amd_fw::GfxV2& rs64) { return CpImage{rs64.ucode, rs64.data, rs64.start_address, rs64.header.ucode_version}; }
CpImage cp_image(const amd_fw::MesV1& mes) { return CpImage{mes.ucode, mes.data, mes.start_address, mes.header.ucode_version}; }

AutoloadImages autoload_images(CpArchitecture cp, const CpImage& pfp, const CpImage& me, const CpImage& mec, const CpImage& mes_scheduler,
                               const CpImage& mes_kiq, const RlcV2& rlc, const SdmaV2& sdma) {
  AutoloadImages images;
  images.cp = cp;
  images.pfp = pfp;
  images.me = me;
  images.mec = mec;
  images.mes_scheduler = mes_scheduler;
  images.mes_kiq = mes_kiq;
  images.rlc_g = rlc.rlc_g;
  if (rlc.minor >= 2) {
    images.rlx6_iram = rlc.iram;
    images.rlx6_dram = rlc.dram;
  }
  images.sdma_th0 = sdma.context_thread;
  images.sdma_th1 = sdma.control_thread;
  return images;
}

bool AutoloadLayout::has(Id id) const { return toc.entries[id_bit(id)].present; }
uint64_t AutoloadLayout::offset(Id id) const { return toc.entries[id_bit(id)].offset; }
uint32_t AutoloadLayout::size(Id id) const { return toc.entries[id_bit(id)].bytes; }

LoadError plan_autoload(ConstByteView toc_file, AutoloadLayout* out) {
  AutoloadLayout layout;
  if (amd_fw::parse_autoload_toc(toc_file, amd_fw::AutoloadGc::Gc11, &layout.toc) != amd_fw::LayoutError::None) [[unlikely]]
    return LoadError::BadToc;
  if (!layout.has(Id::RlcToc) || !layout.has(Id::RlcGUcode)) [[unlikely]] return LoadError::BadToc;
  uint64_t sum = 0;
  for (uint32_t id = 0; id < layout.toc.id_count; ++id) sum += layout.toc.entries[id].present ? layout.toc.entries[id].bytes : 0;
  layout.toc_file = toc_file;
  layout.bytes = layout.toc.buffer_bytes(sum);
  layout.alignment = layout.toc.buffer_alignment();
  *out = layout;
  return LoadError::None;
}

namespace {

// One image into its entry, the rest of the entry zeroed, its bit recorded. An empty image is skipped.
[[nodiscard]] LoadError copy_entry(const AutoloadLayout& layout, Id id, ConstByteView image, ByteView buffer, uint64_t* mask) {
  if (image.empty()) return LoadError::None;
  if (!layout.has(id)) [[unlikely]] return LoadError::BadToc;
  ByteView entry;
  if (!buffer.try_subview(layout.offset(id), layout.size(id), &entry)) [[unlikely]] return LoadError::BufferTooSmall;
  if (image.size() > entry.size()) [[unlikely]] return LoadError::BadImage;
  (void)entry.first(image.size()).copy_from(image);   // same size
  entry.subview(image.size()).fill(0);
  *mask |= uint64_t{1} << id_bit(id);
  return LoadError::None;
}

}  // namespace

LoadError fill_autoload(const AutoloadLayout& layout, const AutoloadImages& images, ByteView buffer, uint64_t* loaded_ids) {
  if (buffer.size() < layout.bytes) [[unlikely]] return LoadError::BufferTooSmall;
  uint64_t mask = 0;
  struct Copy {
    Id id;
    ConstByteView image;
  };
  const bool rs64 = images.cp == CpArchitecture::kRs64;
  const Copy rs64_copies[] = {
      {Id::Rs64Pfp, images.pfp.ucode},           {Id::Rs64PfpP0Stack, images.pfp.data}, {Id::Rs64PfpP1Stack, images.pfp.data},
      {Id::Rs64Me, images.me.ucode},             {Id::Rs64MeP0Stack, images.me.data},   {Id::Rs64MeP1Stack, images.me.data},
      {Id::Rs64Mec, images.mec.ucode},           {Id::Rs64MecP0Stack, images.mec.data}, {Id::Rs64MecP1Stack, images.mec.data},
      {Id::Rs64MecP2Stack, images.mec.data},     {Id::Rs64MecP3Stack, images.mec.data},
  };
  const Copy f32_copies[] = {{Id::CpPfp, images.pfp.ucode}, {Id::CpMe, images.me.ucode}, {Id::CpMec, images.mec.ucode}};
  const Copy common[] = {
      {Id::SdmaUcodeTh0, images.sdma_th0},           {Id::SdmaUcodeTh1, images.sdma_th1},
      {Id::Rs64MesP0, images.mes_scheduler.ucode},   {Id::Rs64MesP0Stack, images.mes_scheduler.data},
      {Id::Rs64MesP1, images.mes_kiq.ucode},         {Id::Rs64MesP1Stack, images.mes_kiq.data},
      {Id::RlcGUcode, images.rlc_g},                 {Id::Rlx6Ucode, images.rlx6_iram},
      {Id::Rlx6DramBoot, images.rlx6_dram},
  };
  if (images.sdma_th0.empty() || images.rlc_g.empty() || images.pfp.ucode.empty() || images.me.ucode.empty() || images.mec.ucode.empty() ||
      images.mes_scheduler.ucode.empty()) [[unlikely]]
    return LoadError::BadImage;
  if (rs64) {
    for (const Copy& c : rs64_copies) {
      const LoadError e = copy_entry(layout, c.id, c.image, buffer, &mask);
      if (e != LoadError::None) [[unlikely]] return e;
    }
  } else {
    for (const Copy& c : f32_copies) {
      const LoadError e = copy_entry(layout, c.id, c.image, buffer, &mask);
      if (e != LoadError::None) [[unlikely]] return e;
    }
  }
  for (const Copy& c : common) {
    const LoadError e = copy_entry(layout, c.id, c.image, buffer, &mask);
    if (e != LoadError::None) [[unlikely]] return e;
  }
  // The TOC itself, last: as much of the TOC file as its entry holds, then the mask (bit 0 and the TOC's own bit) in its last 8 bytes.
  mask |= 1;
  const ConstByteView toc = layout.toc_file.at_most(layout.size(Id::RlcToc));
  const LoadError e = copy_entry(layout, Id::RlcToc, toc, buffer, &mask);
  if (e != LoadError::None) [[unlikely]] return e;
  ByteView toc_entry;
  if (!buffer.try_subview(layout.offset(Id::RlcToc), layout.size(Id::RlcToc), &toc_entry)) [[unlikely]] return LoadError::BufferTooSmall;
  if (amd_fw::autoload_patch_toc(amd_fw::AutoloadGc::Gc11, toc_entry, mask) != amd_fw::LayoutError::None) [[unlikely]]
    return LoadError::BadToc;
  *loaded_ids = mask;
  return LoadError::None;
}

LoadError start_backdoor_autoload(AmdNavi3xGc& gc, driver::ITimeSource& time, const AutoloadLayout& layout, uint64_t buffer_gpu,
                                  const BackdoorStart& start) {
  if (!start.imu || (start.apu && !start.apu_power)) [[unlikely]] return LoadError::NotApplicable;
  // 7.3 step 1: the IMU RLC RAM table on the discrete chips that have one.
  if (!start.apu && !rlc_ram_table(start.gc).empty()) {
    const LoadError e = program_rlc_ram(gc, start.gc, start.vram);
    if (e != LoadError::None) [[unlikely]] return e;
  }
  // 8.4 step 4: the RLC G entry.
  const uint64_t rlc_g = buffer_gpu + layout.offset(Id::RlcGUcode);
  gc.write<gc::GfxImuRlcBootloaderAddrHi>(hi32(rlc_g));
  gc.write<gc::GfxImuRlcBootloaderAddrLo>(lo32(rlc_g));
  gc.write<gc::GfxImuRlcBootloaderSize>(layout.size(Id::RlcGUcode));
  // Step 5: the IMU (debug mode on the discrete chips, 16.5), and the GPA override.
  imu_load(gc, *start.imu);
  imu_setup(gc, !start.apu);
  const LoadError started = imu_start(gc, time, start.apu ? start.apu_power : nullptr);
  if (started != LoadError::None) [[unlikely]] return started;
  set_gpa_override(gc);
  // Step 6.
  return wait_bootload(gc, time, start.apu);
}

// --- 8.6 ----------------------------------------------------------------------------------------------------------------------------

LoadError autoload_cp_targets(const AutoloadLayout& layout, uint64_t buffer_gpu, const AutoloadImages& images, CpCacheTargets* out) {
  const bool rs64 = images.cp == CpArchitecture::kRs64;
  struct Ids {
    Id code, stack;
    const CpImage* image;
    CpCacheTarget* target;
  };
  CpCacheTargets targets;
  const Ids all[] = {
      {rs64 ? Id::Rs64Pfp : Id::CpPfp, Id::Rs64PfpP0Stack, &images.pfp, &targets.pfp},
      {rs64 ? Id::Rs64Me : Id::CpMe, Id::Rs64MeP0Stack, &images.me, &targets.me},
      {rs64 ? Id::Rs64Mec : Id::CpMec, Id::Rs64MecP0Stack, &images.mec, &targets.mec},
  };
  for (const Ids& ids : all) {
    if (!layout.has(ids.code) || (rs64 && !layout.has(ids.stack))) [[unlikely]] return LoadError::BadToc;
    ids.target->code = buffer_gpu + layout.offset(ids.code);
    ids.target->stack = rs64 ? buffer_gpu + layout.offset(ids.stack) : 0;
    ids.target->start_address = ids.image->start_address;
  }
  *out = targets;
  return LoadError::None;
}

namespace {

// The registers of one gfx engine's RS64 sequence.
struct Rs64Gfx {
  reg::Reg ic_base_lo, ic_base_hi, ic_base_cntl, ic_op_cntl, pc_start, pc_start_hi, dc_base_lo, dc_base_hi;
  driver::RegisterField pipe_reset[kMaxGfxPipes];
};

Rs64Gfx rs64_gfx(const AmdNavi3xGc& gc, CpEngine engine) {
  using M = gc::CpMeCntl;
  if (engine == CpEngine::kPfp)
    return Rs64Gfx{gc.at<gc::CpPfpIcBaseLo>(),        gc.at<gc::CpPfpIcBaseHi>(),          gc.at<gc::CpPfpIcBaseCntl>(),
                   gc.at<gc::CpPfpIcOpCntl>(),        gc.at<gc::CpPfpPrgrmCntrStart>(),    gc.at<gc::CpPfpPrgrmCntrStartHi>(),
                   gc.at<gc::CpGfxRs64DcBase0Lo>(),   gc.at<gc::CpGfxRs64DcBase0Hi>(),     {M::kPfpPipe0Reset, M::kPfpPipe1Reset}};
  return Rs64Gfx{gc.at<gc::CpMeIcBaseLo>(),        gc.at<gc::CpMeIcBaseHi>(),         gc.at<gc::CpMeIcBaseCntl>(),
                 gc.at<gc::CpMeIcOpCntl>(),        gc.at<gc::CpMePrgrmCntrStart>(),   gc.at<gc::CpMePrgrmCntrStartHi>(),
                 gc.at<gc::CpGfxRs64DcBase1Lo>(),  gc.at<gc::CpGfxRs64DcBase1Hi>(),   {M::kMePipe0Reset, M::kMePipe1Reset}};
}

// The IC_BASE_CNTL / IC_OP_CNTL bit positions are the same in the ME, PFP and CPC variants (8.6).
using IcBase = gc::CpMeIcBaseCntl;
using IcOp = gc::CpMeIcOpCntl;
constexpr uint32_t mask32(driver::RegisterField f) { return static_cast<uint32_t>(f.mask()); }

}  // namespace

LoadError setup_rs64_gfx_cache(AmdNavi3xGc& gc, driver::ITimeSource& time, CpEngine engine, const CpCacheTarget& target, uint32_t gfx_pipes) {
  if (engine == CpEngine::kMec || gfx_pipes == 0 || gfx_pipes > kMaxGfxPipes) [[unlikely]] return LoadError::NotApplicable;
  const Rs64Gfx r = rs64_gfx(gc, engine);
  // 1. The instruction cache base (writing it starts an invalidation), then VMID / CACHE_POLICY / EXE_DISABLE = 0.
  gc.write(r.ic_base_lo, lo32(target.code));
  gc.write(r.ic_base_hi, hi32(target.code));
  (void)gc.update(r.ic_base_cntl, mask32(IcBase::kVmid) | mask32(IcBase::kCachePolicy) | mask32(IcBase::kExeDisable), 0);
  // 2. Invalidation complete.
  if (!poll(gc, time, r.ic_op_cntl, mask32(IcOp::kInvalidateCacheComplete), mask32(IcOp::kInvalidateCacheComplete), kCachePollUs)) [[unlikely]]
    return finish(gc, LoadError::Timeout);
  // 3. Prime.
  (void)gc.update(r.ic_op_cntl, mask32(IcOp::kPrimeIcache), mask32(IcOp::kPrimeIcache));
  if (!poll(gc, time, r.ic_op_cntl, mask32(IcOp::kIcachePrimed), mask32(IcOp::kIcachePrimed), kCachePollUs)) [[unlikely]]
    return finish(gc, LoadError::Timeout);
  // 4. Per pipe: program counter, reset pulse, data base.
  const ProgramCounter pc = program_counter(target.start_address);
  for (uint32_t pipe = 0; pipe < gfx_pipes; ++pipe) {
    gc.select_queue(0, pipe, 0, 0);
    gc.write(r.pc_start, pc.low);
    gc.write(r.pc_start_hi, pc.high);
    const uint32_t reset = mask32(r.pipe_reset[pipe]);
    (void)gc.update<gc::CpMeCntl>(reset, reset);
    (void)gc.update<gc::CpMeCntl>(reset, 0);
    gc.write(r.dc_base_lo, lo32(target.stack));
    gc.write(r.dc_base_hi, hi32(target.stack));
  }
  gc.select_none();
  // 5. The data cache: VMID / CACHE_POLICY = 0, invalidate (not primed).
  using DcBase = gc::CpGfxRs64DcBaseCntl;
  using DcOp = gc::CpGfxRs64DcOpCntl;
  (void)gc.update<DcBase>(mask32(DcBase::kVmid) | mask32(DcBase::kCachePolicy), 0);
  (void)gc.update<DcOp>(mask32(DcOp::kInvalidateDcache), mask32(DcOp::kInvalidateDcache));
  if (!poll(gc, time, gc.at<DcOp>(), mask32(DcOp::kInvalidateDcacheComplete), mask32(DcOp::kInvalidateDcacheComplete), kCachePollUs)) [[unlikely]]
    return finish(gc, LoadError::Timeout);
  return finish(gc, LoadError::None);
}

LoadError setup_rs64_mec_cache(AmdNavi3xGc& gc, driver::ITimeSource& time, const CpCacheTarget& target) {
  // 1.
  (void)gc.update<gc::CpCpcIcBaseCntl>(mask32(IcBase::kVmid) | mask32(IcBase::kExeDisable) | mask32(IcBase::kCachePolicy), 0);
  using DcBase = gc::CpMecDcBaseCntl;
  using DcOp = gc::CpMecDcOpCntl;
  (void)gc.update<DcBase>(mask32(DcBase::kVmid) | mask32(DcBase::kCachePolicy), 0);
  // 2. Per compute pipe: data base, program counter, instruction base.
  const ProgramCounter pc = program_counter(target.start_address);
  for (uint32_t pipe = 0; pipe < kMecPipes; ++pipe) {
    gc.select_queue(1, pipe, 0, 0);
    gc.write<gc::CpMecMdbaseLo>(lo32(target.stack));
    gc.write<gc::CpMecMdbaseHi>(hi32(target.stack));
    gc.write<gc::CpMecRs64PrgrmCntrStart>(pc.low);
    gc.write<gc::CpMecRs64PrgrmCntrStartHi>(pc.high);
    gc.write<gc::CpCpcIcBaseLo>(lo32(target.code));
    gc.write<gc::CpCpcIcBaseHi>(hi32(target.code));
  }
  gc.select_none();
  // 3. The data cache.
  (void)gc.update<DcOp>(mask32(DcOp::kInvalidateDcache), mask32(DcOp::kInvalidateDcache));
  if (!poll(gc, time, gc.at<DcOp>(), mask32(DcOp::kInvalidateDcacheComplete), mask32(DcOp::kInvalidateDcacheComplete), kCachePollUs)) [[unlikely]]
    return finish(gc, LoadError::Timeout);
  // 4. The instruction cache.
  const reg::Reg op = gc.at<gc::CpCpcIcOpCntl>();
  (void)gc.update(op, mask32(IcOp::kInvalidateCache), mask32(IcOp::kInvalidateCache));
  if (!poll(gc, time, op, mask32(IcOp::kInvalidateCacheComplete), mask32(IcOp::kInvalidateCacheComplete), kCachePollUs)) [[unlikely]]
    return finish(gc, LoadError::Timeout);
  return finish(gc, LoadError::None);
}

LoadError setup_f32_cache(AmdNavi3xGc& gc, driver::ITimeSource& time, CpEngine engine, uint64_t code) {
  reg::Reg op, base_cntl, base_lo, base_hi;
  switch (engine) {
    case CpEngine::kPfp:
      op = gc.at<gc::CpPfpIcOpCntl>(), base_cntl = gc.at<gc::CpPfpIcBaseCntl>(), base_lo = gc.at<gc::CpPfpIcBaseLo>(),
      base_hi = gc.at<gc::CpPfpIcBaseHi>();
      break;
    case CpEngine::kMe:
      op = gc.at<gc::CpMeIcOpCntl>(), base_cntl = gc.at<gc::CpMeIcBaseCntl>(), base_lo = gc.at<gc::CpMeIcBaseLo>(),
      base_hi = gc.at<gc::CpMeIcBaseHi>();
      break;
    default:
      op = gc.at<gc::CpCpcIcOpCntl>(), base_cntl = gc.at<gc::CpCpcIcBaseCntl>(), base_lo = gc.at<gc::CpCpcIcBaseLo>(),
      base_hi = gc.at<gc::CpCpcIcBaseHi>();
      break;
  }
  if ((code & 0xFFF) != 0) [[unlikely]] return LoadError::BadImage;   // the image must be 4 KiB aligned
  // 1. Invalidate.
  (void)gc.update(op, mask32(IcOp::kInvalidateCache), mask32(IcOp::kInvalidateCache));
  if (!poll(gc, time, op, mask32(IcOp::kInvalidateCacheComplete), mask32(IcOp::kInvalidateCacheComplete), kCachePollUs)) [[unlikely]]
    return finish(gc, LoadError::Timeout);
  // 2. VMID, CACHE_POLICY, EXE_DISABLE = 0, ADDRESS_CLAMP = 1.
  const uint32_t fields = mask32(IcBase::kVmid) | mask32(IcBase::kCachePolicy) | mask32(IcBase::kExeDisable) | mask32(IcBase::kAddressClamp);
  (void)gc.update(base_cntl, fields, mask32(IcBase::kAddressClamp));
  // 3. The base.
  gc.write(base_lo, lo32(code) & 0xFFFFF000);
  gc.write(base_hi, hi32(code));
  return finish(gc, LoadError::None);
}

LoadError setup_cp_caches(AmdNavi3xGc& gc, driver::ITimeSource& time, CpArchitecture cp, const CpCacheTargets& targets, uint32_t gfx_pipes) {
  if (cp == CpArchitecture::kRs64) {
    LoadError e = setup_rs64_gfx_cache(gc, time, CpEngine::kMe, targets.me, gfx_pipes);
    if (e != LoadError::None) [[unlikely]] return e;
    e = setup_rs64_gfx_cache(gc, time, CpEngine::kPfp, targets.pfp, gfx_pipes);
    if (e != LoadError::None) [[unlikely]] return e;
    return setup_rs64_mec_cache(gc, time, targets.mec);
  }
  LoadError e = setup_f32_cache(gc, time, CpEngine::kMe, targets.me.code);
  if (e != LoadError::None) [[unlikely]] return e;
  e = setup_f32_cache(gc, time, CpEngine::kPfp, targets.pfp.code);
  if (e != LoadError::None) [[unlikely]] return e;
  return setup_f32_cache(gc, time, CpEngine::kMec, targets.mec.code);
}

// --- 8.7 ----------------------------------------------------------------------------------------------------------------------------

void select_rs64(AmdNavi3xGc& gc) {
  gc.set_field<gc::CpGfxCntl>(gc::CpGfxCntl::kEngineSel, 1);
  gc.set_field<gc::CpMecIsaCntl>(gc::CpMecIsaCntl::kIsaMode, 1);
}

void start_rs64(AmdNavi3xGc& gc, uint64_t pfp_start, uint64_t me_start, uint64_t mec_start) {
  using M = gc::CpMeCntl;
  struct Gfx {
    reg::Reg pc, pc_hi;
    uint64_t start;
    uint32_t resets;
  };
  const Gfx engines[2] = {
      {gc.at<gc::CpPfpPrgrmCntrStart>(), gc.at<gc::CpPfpPrgrmCntrStartHi>(), pfp_start, mask32(M::kPfpPipe0Reset) | mask32(M::kPfpPipe1Reset)},
      {gc.at<gc::CpMePrgrmCntrStart>(), gc.at<gc::CpMePrgrmCntrStartHi>(), me_start, mask32(M::kMePipe0Reset) | mask32(M::kMePipe1Reset)},
  };
  // Steps 1 to 3: the PFP, then the ME, of pipes 0 and 1; one reset pulse per engine.
  for (const Gfx& e : engines) {
    const ProgramCounter pc = program_counter(e.start);
    for (uint32_t pipe = 0; pipe < kMaxGfxPipes; ++pipe) {
      gc.select_queue(0, pipe, 0, 0);
      gc.write(e.pc, pc.low);
      gc.write(e.pc_hi, pc.high);
    }
    gc.select_none();
    (void)gc.update<M>(e.resets, e.resets);
    (void)gc.update<M>(e.resets, 0);
  }
  // Step 4: the MEC of the 4 compute pipes.
  const ProgramCounter pc = program_counter(mec_start);
  for (uint32_t pipe = 0; pipe < kMecPipes; ++pipe) {
    gc.select_queue(1, pipe, 0, 0);
    gc.write<gc::CpMecRs64PrgrmCntrStart>(pc.low);
    gc.write<gc::CpMecRs64PrgrmCntrStartHi>(pc.high);
  }
  gc.select_none();
  using R = gc::CpMecRs64Cntl;
  const uint32_t resets = mask32(R::kMecPipe0Reset) | mask32(R::kMecPipe1Reset) | mask32(R::kMecPipe2Reset) | mask32(R::kMecPipe3Reset);
  (void)gc.update<R>(resets, resets);
  (void)gc.update<R>(resets, 0);
}

void run_gfx(AmdNavi3xGc& gc, driver::ITimeSource& time, CpArchitecture cp, bool run) {
  using M = gc::CpMeCntl;
  const uint32_t halts = mask32(M::kPfpHalt) | mask32(M::kMeHalt);
  if (cp == CpArchitecture::kF32) {
    (void)gc.update<M>(halts, run ? 0 : halts);
  } else {
    const uint32_t resets = mask32(M::kPfpPipe0Reset) | mask32(M::kPfpPipe1Reset) | mask32(M::kMePipe0Reset) | mask32(M::kMePipe1Reset);
    const uint32_t stops = halts | mask32(M::kPfpPipe0Disable) | mask32(M::kPfpPipe1Disable) | mask32(M::kMePipe0Disable) |
                           mask32(M::kMePipe1Disable);
    (void)gc.update<M>(resets | stops, run ? 0 : stops);
  }
  if (run) time.delay_us(50);
}

void run_compute(AmdNavi3xGc& gc, CpArchitecture cp, bool run) {
  if (cp == CpArchitecture::kF32) {
    using C = gc::CpMecCntl;
    const uint32_t halts = mask32(C::kMecMe1Halt) | mask32(C::kMecMe2Halt);
    (void)gc.update<C>(halts, run ? 0 : halts);
    return;
  }
  using R = gc::CpMecRs64Cntl;
  const uint32_t resets = mask32(R::kMecPipe0Reset) | mask32(R::kMecPipe1Reset) | mask32(R::kMecPipe2Reset) | mask32(R::kMecPipe3Reset);
  const uint32_t actives = mask32(R::kMecPipe0Active) | mask32(R::kMecPipe1Active) | mask32(R::kMecPipe2Active) | mask32(R::kMecPipe3Active);
  const uint32_t halt = mask32(R::kMecHalt);
  (void)gc.update<R>(resets | actives | halt, run ? actives : resets | halt);
}

// --- 8.8 ----------------------------------------------------------------------------------------------------------------------------

LoadError place_image(ConstByteView image, ByteView buffer) {
  if (image.size() > buffer.size()) [[unlikely]] return LoadError::BadImage;
  (void)buffer.first(image.size()).copy_from(image);
  buffer.subview(image.size()).fill(0);
  return LoadError::None;
}

LoadError direct_load_f32(AmdNavi3xGc& gc, driver::ITimeSource& time, CpEngine engine, uint64_t code, ConstByteView jump_table,
                          uint32_t version) {
  if ((jump_table.size() & 3) != 0) [[unlikely]] return LoadError::BadImage;
  const LoadError e = setup_f32_cache(gc, time, engine, code);
  if (e != LoadError::None) [[unlikely]] return e;
  switch (engine) {
    case CpEngine::kPfp:
      load_through(gc, gc.at<gc::CpHypPfpUcodeAddr>(), gc.at<gc::CpHypPfpUcodeData>(), 0, jump_table, version);
      break;
    case CpEngine::kMe:
      load_through(gc, gc.at<gc::CpHypMeUcodeAddr>(), gc.at<gc::CpHypMeUcodeData>(), 0, jump_table, version);
      break;
    case CpEngine::kMec:
      load_through(gc, gc.at<gc::CpMecMe1UcodeAddr>(), gc.at<gc::CpMecMe1UcodeData>(), 0, jump_table, version);
      break;
  }
  return finish(gc, LoadError::None);
}

LoadError direct_load_mes(AmdNavi3xGc& gc, uint32_t pipe, uint64_t code, uint64_t data) {
  if (pipe > 1) [[unlikely]] return LoadError::NotApplicable;
  gc.select_queue(3, pipe, 0, 0);
  gc.write<gc::CpMesIcBaseLo>(lo32(code));
  gc.write<gc::CpMesIcBaseHi>(hi32(code));
  gc.write<gc::CpMesMiboundLo>(kMesInstructionBound);
  gc.write<gc::CpMesMdbaseLo>(lo32(data));
  gc.write<gc::CpMesMdbaseHi>(hi32(data));
  gc.write<gc::CpMesMdboundLo>(kMesDataBound);
  using Op = gc::CpMesIcOpCntl;
  uint32_t op = gc.read<Op>();
  op = (op & ~mask32(Op::kPrimeIcache)) | mask32(Op::kInvalidateCache);
  gc.write<Op>(op);
  gc.write<Op>(op | mask32(Op::kPrimeIcache));
  gc.select_none();
  return finish(gc, LoadError::None);
}

void direct_load_rlc(AmdNavi3xGc& gc, const RlcV2& rlc) {
  const uint32_t version = rlc.header.ucode_version;
  load_through(gc, gc.at<gc::RlcGpmUcodeAddr>(), gc.at<gc::RlcGpmUcodeData>(), kRlcGpmLoadStart, rlc.rlc_g, version);
  if (rlc.minor >= 2) {
    load_through(gc, gc.at<gc::RlcLx6IramAddr>(), gc.at<gc::RlcLx6IramData>(), 0, rlc.iram, version);
    load_through(gc, gc.at<gc::RlcLx6DramAddr>(), gc.at<gc::RlcLx6DramData>(), 0, rlc.dram, version);
    using L = gc::RlcLx6Cntl;
    (void)gc.update<L>(mask32(L::kPdebugEnable) | mask32(L::kBreset), mask32(L::kPdebugEnable));
  }
  if (rlc.minor >= 3) {
    load_through(gc, gc.at<gc::RlcPaceUcodeAddr>(), gc.at<gc::RlcPaceUcodeData>(), 0, rlc.rlcp.bytes, version);
    gc.set_field<gc::RlcGpmThreadEnable>(gc::RlcGpmThreadEnable::kThread1Enable, 1);
    load_through(gc, gc.at<gc::RlcGpuIovUcodeAddr>(), gc.at<gc::RlcGpuIovUcodeData>(), 0, rlc.rlcv.bytes, version);
    gc.set_field<gc::RlcGpuIovF32Cntl>(gc::RlcGpuIovF32Cntl::kEnable, 1);
  }
}

reg::Reg sdma_register(reg::Reg instance0, uint32_t instance) {
  const bool hyp_dec = instance0.segment == 1 && instance0.index >= 0x5880 && instance0.index <= 0x589A;
  return reg::Reg{instance0.segment, instance0.index + instance * (hyp_dec ? 0x20u : 0x600u)};
}

LoadError direct_load_sdma(AmdNavi3xGc& gc, const SdmaV2& sdma, uint32_t instances) {
  if (instances == 0 || instances > kMaxSdmaInstances) [[unlikely]] return LoadError::NotApplicable;
  if ((sdma.context_direct.size() & 3) != 0 || (sdma.control_direct.size() & 3) != 0) [[unlikely]] return LoadError::BadImage;
  using F = gc::Sdma0F32Cntl;
  for (uint32_t i = 0; i < instances; ++i) (void)gc.update(sdma_register(gc.at<F>(), i), mask32(F::kHalt), mask32(F::kHalt));
  const reg::Reg address = gc.at<gc::Sdma0BroadcastUcodeAddr>(), data = gc.at<gc::Sdma0BroadcastUcodeData>();
  gc.write(address, 0);
  write_dwords(gc, data, sdma.context_direct);
  gc.write(address, kSdmaControlThreadAddress);
  write_dwords(gc, data, sdma.control_direct);
  return finish(gc, LoadError::None);
}

}  // namespace hardware::amd_navi3x
