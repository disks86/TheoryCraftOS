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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"

namespace hardware::nv_turing {

namespace {

namespace fa = nv_falcon;
namespace mf = nv_memfifo;
using S = fa::NvFalconStatus;
using A = mf::NvMemFifoAperture;
using R = NvTuringFirmwareRole;

constexpr uint64_t kPage = 4096;
constexpr uint64_t kDmaUnit = 256;                     // HS loads move 256-byte blocks (Falcon.md 7.3, 7.4)
// The ACR address space (Falcon.md 8.6 gives no addresses): each HS copy at its own 16 MiB slot from 16 MiB on, so VA 0 stays unmapped.
constexpr uint64_t kAcrVaBase = 0x1000000;
constexpr uint64_t kAcrVaSlot = 0x1000000;
constexpr uint64_t kAcrVaBytes = uint64_t{1} << 32;
// 7.3: the boot loader entries of the GA10x FECS and GPCCS LS images.
constexpr uint32_t kGa10xFecsBlEntry = 0x7e00;
constexpr uint32_t kGa10xGpccsBlEntry = 0x3400;
// Falcon.Structures.md: nvfw_ls_desc (v0) is 652 bytes, _v1 656.
constexpr uint64_t kLsDescV1Bytes = 656;

constexpr uint64_t round_up(uint64_t value, uint64_t unit) { return (value + unit - 1) & ~(unit - 1); }

S from_gr(NvTuringGrStatus status) {
  switch (status) {
    case NvTuringGrStatus::Ok: return S::Ok;
    case NvTuringGrStatus::Dead: return S::DeviceLost;
    case NvTuringGrStatus::Timeout: return S::Timeout;
    case NvTuringGrStatus::Unsupported: return S::Unsupported;
    default: return S::BadArgument;
  }
}

S from_mem(NvTuringMemStatus status) {
  switch (status) {
    case NvTuringMemStatus::Ok: return S::Ok;
    case NvTuringMemStatus::OutOfMemory: return S::OutOfMemory;
    case NvTuringMemStatus::Dead: return S::DeviceLost;
    case NvTuringMemStatus::Timeout: return S::Timeout;
    case NvTuringMemStatus::Unsupported: return S::Unsupported;
    default: return S::BadArgument;
  }
}

// The section 8 role of each file of the chain; an entry the chip's list lacks is not read (GA10x: no acr/bl.bin, no unload_bl.bin, no
// separate inst/data files; Turing: no hs_bl_sig.bin).
constexpr R kRoles[] = {
    R::Sec2Desc, R::Sec2Image, R::Sec2Sig, R::Sec2HsBootloaderSig, R::AcrBootloader, R::AcrAhesasc, R::AcrAsb, R::AcrUnloadBootloader,
    R::AcrUnload, R::FecsBootloader, R::FecsInst, R::FecsData, R::FecsSig, R::GpccsBootloader, R::GpccsInst, R::GpccsData, R::GpccsSig,
};

}  // namespace

const char* nv_turing_acr_step_name(NvTuringAcrStep step) {
  switch (step) {
    case NvTuringAcrStep::None: return "not started";
    case NvTuringAcrStep::Files: return "ACR firmware files";
    case NvTuringAcrStep::LsImages: return "LS images";
    case NvTuringAcrStep::Wpr: return "WPR image";
    case NvTuringAcrStep::HsImages: return "HS ACR images";
    case NvTuringAcrStep::AcrSpace: return "ACR address space";
    case NvTuringAcrStep::HsLoad: return "HS ACR load";
    case NvTuringAcrStep::Sec2: return "SEC2 RTOS";
    case NvTuringAcrStep::CtxswReset: return "FECS/GPCCS reset";
    case NvTuringAcrStep::BootstrapFecs: return "FECS bootstrap";
    case NvTuringAcrStep::BootstrapGpccs: return "GPCCS bootstrap";
    case NvTuringAcrStep::StartCtxsw: return "FECS/GPCCS start";
    case NvTuringAcrStep::Done: return "done";
  }
  return "?";
}

NvTuringAcr::NvTuringAcr(allocators::IAllocator& allocator)
    : allocator_(allocator),
      files_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator)},
      fecs_image_(allocator),
      gpccs_image_(allocator) {}

NvTuringAcrResult NvTuringAcr::fail(NvTuringAcrStep step, S status) {
  NvTuringAcrResult result;
  result.step = step;
  result.status = status == S::Ok ? S::FirmwareError : status;
  (void)result.missing.assign(missing_.view());
  (void)stop();
  return result;
}

S NvTuringAcr::read_files() {
  NvTuringFirmwareList list;
  if (nv_turing_firmware_files(chip_, NvTuringFirmwarePath::NonGsp, nv_gsp::NvGspVersion::R570, &list) != NvTuringFirmwareStatus::Ok) [[unlikely]] {
    return S::Unsupported;
  }
  static_assert(sizeof(kRoles) / sizeof(kRoles[0]) == kFiles, "one role per file");
  for (uint32_t i = 0; i < kFiles; ++i) {
    files_[i].clear();
    const NvTuringFirmwareFile* file = list.find(kRoles[i]);
    if (file == nullptr) continue;   // not one of this chip's files
    if (!firmware_->read(file->name.view(), files_[i])) [[unlikely]] {
      (void)missing_.assign(file->name.view());
      return S::NoFirmware;
    }
  }
  return S::Ok;
}

S NvTuringAcr::build_sec2(fa::NvFalconLsImage* out) {
  fa::NvFalconLsImage ls;
  ls.falcon_id = fa::kLsfSec2;
  const ConstByteView desc = files_[Sec2Desc].view();
  const uint8_t version = fchip_.ga102_or_later ? 2 : desc.size() >= kLsDescV1Bytes ? 1 : 0;
  if (const S s = fa::nv_falcon_parse_ls_desc(desc, version, files_[Sec2Image].size(), &ls.desc); s != S::Ok) [[unlikely]] return s;
  if (const S s = fa::nv_falcon_parse_lsf_signature(files_[Sec2Sig].view(), &ls.signature); s != S::Ok) [[unlikely]] return s;
  if (ls.signature.falcon_id != fa::kLsfSec2) [[unlikely]] return S::BadImage;
  if (const S s = fa::nv_falcon_ls_loader(fchip_, fa::kLsfSec2, 0, &ls.loader); s != S::Ok) [[unlikely]] return s;
  ls.flags = fa::nv_falcon_lsb_flags(fchip_, fa::kLsfSec2);
  ls.image = files_[Sec2Image].view();
  if (ls.desc.secure_bootloader != 0) {
    // GA10x SEC2 (Falcon.md 8.5): hs_fmc_params from hs_bl_sig.bin, the PKC signature for the fuse of its engine and ucode.
    fa::NvFalconHsblSignature hsbl;
    if (const S s = fa::nv_falcon_parse_hsbl_signature(files_[Sec2HsblSig].view(), &hsbl); s != S::Ok) [[unlikely]] return s;
    uint32_t fuse = 0;
    if (const S s = fa::nv_falcon_read_fuse_version(*bar0_, hsbl.engine_id, hsbl.ucode_id, &fuse); s != S::Ok) [[unlikely]] return s;
    if (const S s = fa::nv_falcon_select_hsbl_signature(hsbl, fuse, &ls.pkc_signature); s != S::Ok) [[unlikely]] return s;
    ls.engid_mask = hsbl.engine_id;
    ls.ucode_id = hsbl.ucode_id;
    ls.fuse_version = hsbl.fuse_version;
  }
  *out = ls;
  return S::Ok;
}

S NvTuringAcr::build_gr(bool fecs, GrImage& out) {
  ConstByteView code, inst, data;
  uint32_t start_tag = 0;
  const File bl = fecs ? FecsBl : GpccsBl;
  if (chip_.family == NvTuringFamily::Ga10x) {
    // 7.3: the code and data in NET_img.bin regions 0 to 3, the bootloader in gr/*_bl.bin at the fixed entry.
    if (gr_ == nullptr || !gr_->loaded()) [[unlikely]] return S::BadArgument;
    if (const S s = fa::nv_falcon_parse_net_bootloader(files_[bl].view(), &code); s != S::Ok) [[unlikely]] return s;
    start_tag = (fecs ? kGa10xFecsBlEntry : kGa10xGpccsBlEntry) >> 8;
    inst = fecs ? gr_->fecs_code() : gr_->gpccs_code();
    data = fecs ? gr_->fecs_data() : gr_->gpccs_data();
  } else {
    fa::NvFalconHsBootloader loader;
    if (const S s = fa::nv_falcon_parse_hs_bootloader(files_[bl].view(), &loader); s != S::Ok) [[unlikely]] return s;
    code = loader.code;
    start_tag = loader.start_tag;
    inst = files_[fecs ? FecsInst : GpccsInst].view();
    data = files_[fecs ? FecsData : GpccsData].view();
  }
  if (code.empty() || inst.empty() || code.size() > UINT32_MAX || inst.size() > UINT32_MAX || data.size() > UINT32_MAX) [[unlikely]] {
    return S::BadImage;
  }
  fa::NvFalconLsSplitLayout layout;
  if (const S s = fa::nv_falcon_ls_split_layout(uint32_t(code.size()), start_tag, uint32_t(inst.size()), uint32_t(data.size()), &layout);
      s != S::Ok) [[unlikely]] {
    return s;
  }
  out.assembled.clear();
  if (!out.assembled.put_zeros(layout.total_size)) [[unlikely]] return S::OutOfMemory;
  ByteView image = out.assembled.writable_view();
  ByteView part;
  if (!image.try_subview(layout.bootloader_offset, code.size(), &part) || !part.copy_from(code) ||
      !image.try_subview(layout.inst_offset, inst.size(), &part) || !part.copy_from(inst) ||
      (!data.empty() && (!image.try_subview(layout.data_offset, data.size(), &part) || !part.copy_from(data)))) [[unlikely]] {
    return S::BadImage;
  }
  fa::NvFalconLsImage ls;
  ls.falcon_id = fecs ? fa::kLsfFecs : fa::kLsfGpccs;
  ls.desc = layout.desc;
  ls.image = out.assembled.view();
  if (const S s = fa::nv_falcon_parse_lsf_signature(files_[fecs ? FecsSig : GpccsSig].view(), &ls.signature); s != S::Ok) [[unlikely]] return s;
  if (ls.signature.falcon_id != ls.falcon_id) [[unlikely]] return S::BadImage;
  if (const S s = fa::nv_falcon_ls_loader(fchip_, ls.falcon_id, 0, &ls.loader); s != S::Ok) [[unlikely]] return s;
  ls.flags = fa::nv_falcon_lsb_flags(fchip_, ls.falcon_id);   // GPCCS FORCE_PRIV_LOAD (7.3)
  out.ls = ls;
  return S::Ok;
}

S NvTuringAcr::build_wpr() {
  if (const S s = wpr_.begin(fchip_); s != S::Ok) [[unlikely]] return s;
  // The order the engines load their firmware (Falcon.md 8.5: the HS ACR takes any order): the RTOS first, then GR.
  if (const S s = wpr_.add(sec2_ls_); s != S::Ok) [[unlikely]] return s;
  if (const S s = wpr_.add(fecs_image_.ls); s != S::Ok) [[unlikely]] return s;
  if (const S s = wpr_.add(gpccs_image_.ls); s != S::Ok) [[unlikely]] return s;
  uint32_t blob = 0;
  if (const S s = wpr_.layout(&blob); s != S::Ok) [[unlikely]] return s;
  fa::NvFalconWprAllocation allocation;
  if (const S s = fa::nv_falcon_wpr_allocation(acr_, blob, &allocation); s != S::Ok) [[unlikely]] return s;
  if (!allocation.video_memory) [[unlikely]] return S::Unsupported;   // a discrete GPU's WPR is in VRAM (8.4)
  const uint64_t align = allocation.alignment < kPage ? kPage : allocation.alignment;
  const Optional<NvTuringVramObject> memory = instmem_->allocate(allocation.bytes, align, false);
  if (!memory.has_value()) [[unlikely]] return S::OutOfMemory;
  wpr_memory_ = memory.value();
  if (const S s = fa::nv_falcon_acr_region(acr_, allocation, wpr_memory_.address, blob, &region_); s != S::Ok) [[unlikely]] return s;
  // The blob with its descriptors patched for the WPR start, written at the start of the allocation (the shadow copy the HS ACR copies
  // into the protected half).
  ByteBuffer image(allocator_);
  if (!image.put_zeros(round_up(blob, 4))) [[unlikely]] return S::OutOfMemory;
  if (const S s = wpr_.write(image.writable_view(), region_.wpr_start); s != S::Ok) [[unlikely]] return s;
  if (const S s = from_mem(instmem_->write_words(wpr_memory_.address, image.view())); s != S::Ok) [[unlikely]] return s;
  state_.allocation = wpr_memory_.address;
  state_.allocation_bytes = wpr_memory_.bytes;
  state_.blob_bytes = blob;
  return S::Ok;
}

S NvTuringAcr::prepare_hs(Hs which, File image, File bootloader) {
  HsCopy& hs = hs_[which];
  const bool v2 = fchip_.ga102_or_later;
  const S parsed = v2 ? fa::nv_falcon_parse_hs_v2(files_[image].view(), &hs.image) : fa::nv_falcon_parse_hs_v1(files_[image].view(), &hs.image);
  if (parsed != S::Ok) [[unlikely]] return parsed;
  if (!v2) {
    if (const S s = fa::nv_falcon_parse_hs_bootloader(files_[bootloader].view(), &hs.bootloader); s != S::Ok) [[unlikely]] return s;
  }
  const uint64_t bytes = round_up(hs.image.image.size(), kDmaUnit);
  if (bytes == 0) [[unlikely]] return S::BadImage;
  if (!v2 && bytes > kAcrVaSlot) [[unlikely]] return S::BadImage;   // larger than its slot of the ACR space
  if (!hs.memory.allocate(allocator_, bytes, kPage, v2 ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere)) [[unlikely]] return S::OutOfMemory;
  if (!hs.memory.view().first(hs.image.image.size()).copy_from(hs.image.image)) [[unlikely]] return S::BadImage;
  hs.parsed = true;
  return S::Ok;
}

S NvTuringAcr::build_acr_space() {
  // Falcon.md 8.6: the HS bootloader DMAs the image through the ACR instance (VIRT index 1).
  acr_space_.emplace(allocator_, *instmem_);
  // The range is fixed and valid, so a refusal of the space's set-up is its root table that could not be allocated.
  const NvTuringMemStatus init = nv_turing_space_init(chip_, acr_space_.value(), 0, kAcrVaBytes);
  if (init != NvTuringMemStatus::Ok) [[unlikely]] return init == NvTuringMemStatus::Failed ? S::OutOfMemory : from_mem(init);
  for (uint32_t i = 0; i < kHsImages; ++i) {
    HsCopy& hs = hs_[i];
    if (!hs.parsed) continue;
    NvTuringMapping m;
    m.va = kAcrVaBase + kAcrVaSlot * i;
    m.bytes = round_up(hs.memory.size(), kPage);
    m.aperture = A::SystemCoherent;
    m.physical = hs.memory.bus();
    m.page_shift = 12;
    m.kind = kinds::kPitch;
    if (const S s = from_mem(nv_turing_map(chip_, NvTuringMemoryConfig{}, acr_space_.value(), m)); s != S::Ok) [[unlikely]] return s;
    hs.va = m.va;
  }
  if (const S s = from_mem(instmem_->table_error()); s != S::Ok) [[unlikely]] return s;
  const Optional<mf::NvMemFifoPdb> pdb = acr_space_.value().pdb();
  const Optional<NvTuringVramObject> block = instmem_->allocate(kPage, kPage, true);
  if (!pdb.has_value() || !block.has_value()) [[unlikely]] return S::OutOfMemory;
  acr_block_ = block.value();
  if (!mf::nvmf_bind_instance_pdb(instmem_->memfifo_chip(), acr_block_.shadow, pdb.value())) [[unlikely]] return S::BadArgument;
  if (const S s = from_mem(instmem_->write_out(acr_block_, 0, kPage)); s != S::Ok) [[unlikely]] return s;
  return from_mem(nv_turing_tlb_invalidate(chip_, *bar0_, *time_, A::Vram, pdb.value().address, NvTuringTlbReason::Map));
}

S NvTuringAcr::falcon_config(fa::NvFalconEngine engine, NvTuringEngineKind kind, fa::NvFalconConfig* out) {
  fa::NvFalconEngineSpec spec;
  const mf::NvMemFifoEngine* entry = engines_ != nullptr ? engines_->find(chip_, kind, 0) : nullptr;
  if (entry != nullptr && entry->has_reset && entry->reset < 32) spec.enable_mask = 1u << entry->reset;
  return fa::nv_falcon_config(fchip_, engine, spec, out);
}

fa::NvFalconAcrHsImage NvTuringAcr::run_of(Hs which) const {
  const HsCopy& hs = hs_[which];
  fa::NvFalconAcrHsImage run;
  run.image = &hs.image;
  if (fchip_.ga102_or_later) {
    // HS v2 (Falcon.md 7.4): the boot ROM loads the copy by physical DMA from coherent system memory.
    run.image_bytes = hs.memory.view();
    run.dma_target = fa::NvFalconDmaTarget::CoherentSystem;
    return run;
  }
  run.image_bytes = hs.memory.view().first(hs.image.image.size());
  run.bootloader = &hs.bootloader;
  run.image_address = hs.va;
  run.bind = true;
  run.instance_target = fa::NvFalconInstanceTarget::Vram;
  run.instance_address = acr_block_.address;
  return run;
}

NvTuringAcrResult NvTuringAcr::start_gr() {
  // 7.3 FECS and GPCCS resets before the bootstrap (Falcon.md 8.11 "before loading or ACR bootstrapping").
  if (const S s = from_gr(nv_turing_gr_ctxsw_reset(chip_, *bar0_, *time_)); s != S::Ok) [[unlikely]] {
    NvTuringAcrResult r;
    r.step = NvTuringAcrStep::CtxswReset;
    r.status = s;
    return r;
  }
  const S fecs = fa::nv_falcon_sec2_acr_bootstrap_falcon(rtos_.value(), fa::kLsfFecs, true);
  if (fecs != S::Ok) [[unlikely]] {
    NvTuringAcrResult r;
    r.step = NvTuringAcrStep::BootstrapFecs;
    r.status = fecs;
    return r;
  }
  const S gpccs = fa::nv_falcon_sec2_acr_bootstrap_falcon(rtos_.value(), fa::kLsfGpccs, true);
  if (gpccs != S::Ok) [[unlikely]] {
    NvTuringAcrResult r;
    r.step = NvTuringAcrStep::BootstrapGpccs;
    r.status = gpccs;
    return r;
  }
  fa::NvFalconGr gr(fecs_.value(), gpccs_.value(), fchip_);
  fa::NvFalconGrSizes sizes;
  const S started = gr.start_external(fa::NvFalconGrImages{}, &sizes);   // empty images: bootstrapped by the ACR
  NvTuringAcrResult r;
  if (started != S::Ok) [[unlikely]] {
    r.step = NvTuringAcrStep::StartCtxsw;
    r.status = started;
    return r;
  }
  state_.sizes = sizes;
  r.step = NvTuringAcrStep::Done;
  return r;
}

NvTuringAcrResult NvTuringAcr::boot(const NvTuringAcrSetup& setup) {
  NvTuringAcrResult refused;
  refused.status = S::Unsupported;
  if (running_ || setup.chip == nullptr || setup.bar0 == nullptr || setup.time == nullptr || setup.instmem == nullptr ||
      setup.firmware == nullptr || !setup.instmem->ready()) [[unlikely]] {
    refused.status = running_ ? S::Unsupported : S::BadArgument;
    return refused;
  }
  chip_ = *setup.chip;
  if (chip_.gsp_only() || !chip_.graphics) [[unlikely]] return refused;
  if (!fa::nv_falcon_chip(chip_.chipset, &fchip_) || fa::nv_falcon_acr_chip(fchip_, &acr_) != S::Ok || acr_.load_steps != 2) [[unlikely]] {
    return refused;
  }
  bar0_ = setup.bar0;
  time_ = setup.time;
  instmem_ = setup.instmem;
  engines_ = setup.engines;
  firmware_ = setup.firmware;
  gr_ = setup.gr;
  missing_.clear();

  if (const S s = read_files(); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::Files, s);
  if (const S s = build_sec2(&sec2_ls_); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::LsImages, s);
  if (const S s = build_gr(true, fecs_image_); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::LsImages, s);
  if (const S s = build_gr(false, gpccs_image_); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::LsImages, s);
  if (const S s = build_wpr(); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::Wpr, s);

  // The HS images of the table (Falcon.md 8.4): AHESASC and ASB, and the unload image kept for stop().
  const bool v2 = fchip_.ga102_or_later;
  if (const S s = prepare_hs(HsAhesasc, Ahesasc, AcrBl); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::HsImages, s);
  if (const S s = prepare_hs(HsAsb, Asb, AcrBl); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::HsImages, s);
  if (const S s = prepare_hs(HsUnload, Unload, UnloadBl); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::HsImages, s);
  if (!v2) {
    if (const S s = build_acr_space(); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::AcrSpace, s);
  }

  // The falcons: SEC2 and GSP for the load, the unload falcon of the table, FECS and GPCCS.
  fa::NvFalconConfig sec2, gsp, unload, fecs, gpccs;
  if (falcon_config(fa::NvFalconEngine::Sec2, NvTuringEngineKind::Sec2, &sec2) != S::Ok ||
      falcon_config(fa::NvFalconEngine::Gsp, NvTuringEngineKind::Gsp, &gsp) != S::Ok ||
      fa::nv_falcon_config(fchip_, fa::NvFalconEngine::Fecs, fa::NvFalconEngineSpec{}, &fecs) != S::Ok ||
      fa::nv_falcon_config(fchip_, fa::NvFalconEngine::Gpccs, fa::NvFalconEngineSpec{}, &gpccs) != S::Ok) [[unlikely]] {
    return fail(NvTuringAcrStep::HsLoad, S::Unsupported);
  }
  if (acr_.unload.falcon == fa::NvFalconEngine::Sec2) {
    unload = sec2;
  } else if (fa::nv_falcon_config(fchip_, acr_.unload.falcon, fa::NvFalconEngineSpec{}, &unload) != S::Ok) [[unlikely]] {
    return fail(NvTuringAcrStep::HsLoad, S::Unsupported);
  }
  sec2_.emplace(*bar0_, *time_, sec2);
  gsp_.emplace(*bar0_, *time_, gsp);
  unload_falcon_.emplace(*bar0_, *time_, unload);
  fecs_.emplace(*bar0_, *time_, fecs);
  gpccs_.emplace(*bar0_, *time_, gpccs);

  fa::NvFalcon* falcons[2] = {&sec2_.value(), &gsp_.value()};
  const fa::NvFalconAcrHsImage images[2] = {run_of(HsAhesasc), run_of(HsAsb)};
  hs_loaded_ = true;   // from here a failure runs the unload image: the AHESASC may have protected the region already
  if (const S s = fa::nv_falcon_acr_load(fchip_, acr_, falcons, images, region_, &state_.wpr); s != S::Ok) [[unlikely]] {
    return fail(NvTuringAcrStep::HsLoad, s);
  }

  rtos_.emplace(sec2_.value(), fchip_);
  if (const S s = rtos_.value().configure(); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::Sec2, s);
  sec2_started_ = true;
  // Falcon.md 7.9 step 2: the ACR loaded SEC2 from WPR, so it is started without a reset of its own.
  if (const S s = fa::nv_falcon_sec2_rtos_start(rtos_.value(), false); s != S::Ok) [[unlikely]] return fail(NvTuringAcrStep::Sec2, s);

  const NvTuringAcrResult gr = start_gr();
  if (!gr.ok()) [[unlikely]] return fail(gr.step, gr.status);
  running_ = true;
  ++state_.boots;
  return gr;
}

NvTuringAcrResult NvTuringAcr::bootstrap_gr() {
  if (!running_) [[unlikely]] {
    NvTuringAcrResult r;
    r.status = S::Unsupported;
    return r;
  }
  return start_gr();
}

S NvTuringAcr::stop() {
  S first = S::Ok;
  if (sec2_started_ && rtos_.has_value()) {
    const S s = fa::nv_falcon_sec2_rtos_stop(rtos_.value());   // 7.9 step 5
    if (s != S::Ok) [[unlikely]] first = s;
  }
  sec2_started_ = false;
  if (hs_loaded_ && unload_falcon_.has_value() && hs_[HsUnload].parsed) {
    const S s = fa::nv_falcon_acr_unload(fchip_, acr_, unload_falcon_.value(), run_of(HsUnload));   // 8.4 step 4
    if (s != S::Ok && first == S::Ok) [[unlikely]] first = s;
  }
  hs_loaded_ = false;
  running_ = false;
  release();
  return first;
}

void NvTuringAcr::release() {
  rtos_.reset();
  sec2_.reset();
  gsp_.reset();
  unload_falcon_.reset();
  fecs_.reset();
  gpccs_.reset();
  acr_space_.reset();   // its tables go back to the instance memory
  if (instmem_ != nullptr) {
    if (acr_block_.valid()) (void)instmem_->release(acr_block_);
    if (wpr_memory_.valid()) (void)instmem_->release(wpr_memory_);
  }
  acr_block_ = NvTuringVramObject{};
  wpr_memory_ = NvTuringVramObject{};
  for (HsCopy& hs : hs_) {
    hs.memory.release();
    hs.parsed = false;
    hs.va = 0;
  }
  for (ByteBuffer& file : files_) file.clear();
  fecs_image_.assembled.clear();
  gpccs_image_.assembled.clear();
  region_ = fa::NvFalconAcrRegion{};
  const uint32_t boots = state_.boots;
  state_ = NvTuringAcrState{};
  state_.boots = boots;
}

}  // namespace hardware::nv_turing
