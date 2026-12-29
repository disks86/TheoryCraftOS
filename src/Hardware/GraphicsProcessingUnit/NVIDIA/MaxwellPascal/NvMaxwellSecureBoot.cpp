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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellSecureBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmwareNames.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFalconStatus.hpp"

namespace hardware::nv_maxwell {

namespace {

using nv_falcon::NvFalconFirmwareFile;
using nv_falcon::NvFalconStatus;

constexpr uint32_t bit(uint32_t lsf_id) { return 1u << lsf_id; }

// wpr_header / wpr_header_v1 (Firmware companion): falcon_id at 0x00, lazy_bootstrap at 0x0c; 20 and 24 bytes.
constexpr uint32_t kWprHeaderFalconId = 0x00, kWprHeaderLazyBootstrap = 0x0c;
constexpr uint32_t kWprHeaderBytesV0 = 20, kWprHeaderBytesV1 = 24;

// The falcon interrupt bits of the RTOS (8.8): SWGEN0 (a message) and HALT.
constexpr uint32_t kIrqSwgen0 = 0x40, kIrqHalt = 0x10;

uint32_t le32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | (uint32_t{bytes[at + 1]} << 8) | (uint32_t{bytes[at + 2]} << 16) | (uint32_t{bytes[at + 3]} << 24);
}
void put32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

}  // namespace

uint32_t nvmaxwell_acr_falcons(const NvMaxwellChip& chip) {
  using nv_falcon::kLsfFecs, nv_falcon::kLsfGpccs, nv_falcon::kLsfPmu, nv_falcon::kLsfSec2;
  switch (chip.acr) {
    case NvMaxwellAcr::Gm200: return bit(kLsfFecs) | bit(kLsfGpccs);
    case NvMaxwellAcr::Gm20b: return bit(kLsfPmu) | bit(kLsfFecs);
    case NvMaxwellAcr::Gp10b: return bit(kLsfPmu) | bit(kLsfFecs) | bit(kLsfGpccs);
    case NvMaxwellAcr::Gp102:
    case NvMaxwellAcr::Gp108: return bit(kLsfSec2) | bit(kLsfFecs) | bit(kLsfGpccs);
    case NvMaxwellAcr::None: return 0;
  }
  return 0;
}

NvMaxwellRtos nvmaxwell_acr_rtos(const NvMaxwellChip& chip) {
  switch (chip.acr) {
    case NvMaxwellAcr::Gm20b:
    case NvMaxwellAcr::Gp10b: return NvMaxwellRtos::Pmu;
    case NvMaxwellAcr::Gp102:
    case NvMaxwellAcr::Gp108: return NvMaxwellRtos::Sec2;
    case NvMaxwellAcr::Gm200:
    case NvMaxwellAcr::None: return NvMaxwellRtos::None;
  }
  return NvMaxwellRtos::None;
}

NvMaxwellSecureBoot::NvMaxwellSecureBoot(allocators::IAllocator& allocator)
    : allocator_(allocator), fecs_(allocator), gpccs_(allocator), rtos_image_(allocator), load_(allocator), unload_(allocator), blob_(allocator) {}

NvMaxwellStatus NvMaxwellSecureBoot::falcon_status(NvFalconStatus status) {
  report_.falcon = status;
  return nvmaxwell_from_falcon(status);
}

NvMaxwellStatus NvMaxwellSecureBoot::read(NvFalconFirmwareFile file, ByteBuffer& out, uint32_t* variant) {
  out.clear();
  const NvFalconStatus status = nv_falcon::nv_falcon_read_firmware(firmware_, falcon_chip_, file, out, variant);
  if (status == NvFalconStatus::NoFirmware) [[unlikely]] {
    nv_falcon::NvFalconFirmwareNames names;
    if (nv_falcon::nv_falcon_firmware_names(falcon_chip_, file, &names) == NvFalconStatus::Ok && names.count > 0) {
      (void)missing_.assign(names.names[names.count - 1]);
    }
  }
  if (status != NvFalconStatus::Ok) [[unlikely]] return falcon_status(status);
  if (out.size() == 0) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  return NvMaxwellStatus::Ok;
}

// 8.2 "Split images": [boot loader code, padded][inst, padded][data, padded]; the signature from *_sig.bin.
NvMaxwellStatus NvMaxwellSecureBoot::read_split(uint32_t falcon_id, LsImage& out) {
  const bool fecs = falcon_id == nv_falcon::kLsfFecs;
  ByteBuffer bootloader(allocator_), inst(allocator_), data(allocator_);
  NvMaxwellStatus status = read(fecs ? NvFalconFirmwareFile::FecsBootloader : NvFalconFirmwareFile::GpccsBootloader, bootloader);
  if (status == NvMaxwellStatus::Ok) status = read(fecs ? NvFalconFirmwareFile::FecsInst : NvFalconFirmwareFile::GpccsInst, inst);
  if (status == NvMaxwellStatus::Ok) status = read(fecs ? NvFalconFirmwareFile::FecsData : NvFalconFirmwareFile::GpccsData, data);
  if (status == NvMaxwellStatus::Ok) status = read(fecs ? NvFalconFirmwareFile::FecsSig : NvFalconFirmwareFile::GpccsSig, out.signature);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;

  nv_falcon::NvFalconHsBootloader bl;
  NvFalconStatus f = nv_falcon::nv_falcon_parse_hs_bootloader(bootloader.view(), &bl);
  if (f != NvFalconStatus::Ok) [[unlikely]] return falcon_status(f);
  if (inst.size() > UINT32_MAX || data.size() > UINT32_MAX) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  nv_falcon::NvFalconLsSplitLayout layout;
  f = nv_falcon::nv_falcon_ls_split_layout(static_cast<uint32_t>(bl.code.size()), bl.start_tag, static_cast<uint32_t>(inst.size()),
                                           static_cast<uint32_t>(data.size()), &layout);
  if (f != NvFalconStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  out.image.clear();
  if (!out.image.put_zeros(layout.total_size)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  ByteView image = out.image.writable_view();
  image.subview(layout.bootloader_offset, bl.code.size()).copy_from(bl.code);
  image.subview(layout.inst_offset, inst.size()).copy_from(inst.view());
  image.subview(layout.data_offset, data.size()).copy_from(data.view());
  out.ls.desc = layout.desc;
  return NvMaxwellStatus::Ok;
}

// 8.2 "desc.bin images": the Tegra PMU (nvfw_ls_desc) and SEC2 (nvfw_ls_desc_v1); image.bin as it is. The three files must come from the
// same set (SEC2: all `-1` or all plain).
NvMaxwellStatus NvMaxwellSecureBoot::read_desc(uint32_t falcon_id, LsImage& out) {
  const bool pmu = falcon_id == nv_falcon::kLsfPmu;
  uint32_t v_desc = 0, v_image = 0, v_sig = 0;
  NvMaxwellStatus status = read(pmu ? NvFalconFirmwareFile::PmuDesc : NvFalconFirmwareFile::Sec2Desc, out.desc, &v_desc);
  if (status == NvMaxwellStatus::Ok) status = read(pmu ? NvFalconFirmwareFile::PmuImage : NvFalconFirmwareFile::Sec2Image, out.image, &v_image);
  if (status == NvMaxwellStatus::Ok) status = read(pmu ? NvFalconFirmwareFile::PmuSig : NvFalconFirmwareFile::Sec2Sig, out.signature, &v_sig);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  if (v_desc != v_image || v_desc != v_sig) [[unlikely]] return NvMaxwellStatus::BadFirmware;   // a `-1` file beside a plain one
  if (!pmu) report_.sec2_variant = v_desc;
  const NvFalconStatus f = nv_falcon::nv_falcon_parse_ls_desc(out.desc.view(), pmu ? 0 : 1, out.image.size(), &out.ls.desc);
  if (f != NvFalconStatus::Ok) [[unlikely]] return falcon_status(f);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellSecureBoot::read_hs(NvFalconFirmwareFile bootloader, NvFalconFirmwareFile image, HsImage& out) {
  NvMaxwellStatus status = read(bootloader, out.bootloader_file);
  if (status == NvMaxwellStatus::Ok) status = read(image, out.file);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  NvFalconStatus f = nv_falcon::nv_falcon_parse_hs_bootloader(out.bootloader_file.view(), &out.bootloader);
  if (f == NvFalconStatus::Ok) f = nv_falcon::nv_falcon_parse_hs_v1(out.file.view(), &out.image);
  if (f != NvFalconStatus::Ok) [[unlikely]] return falcon_status(f);
  out.present = true;
  return NvMaxwellStatus::Ok;
}

// 8.6 step 2: the HS image copy in ACR memory, reached through the ACR instance block.
NvMaxwellStatus NvMaxwellSecureBoot::copy_hs(HsImage& hs) {
  ByteView cpu;
  uint64_t address = 0;
  NvMaxwellStatus status = memory_->allocate_hs(hs.image.image.size(), &cpu, &address);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  if (cpu.size() < hs.image.image.size()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  nv_falcon::NvFalconInstanceTarget target = nv_falcon::NvFalconInstanceTarget::Vram;
  uint64_t instance = 0;
  status = memory_->acr_instance(&target, &instance);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  if ((instance & 0xfff) != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  cpu.first(hs.image.image.size()).copy_from(hs.image.image);
  hs.run = nv_falcon::NvFalconAcrHsImage{};
  hs.run.image = &hs.image;
  hs.run.image_bytes = cpu.first(hs.image.image.size());
  hs.run.bootloader = &hs.bootloader;
  hs.run.image_address = address;
  hs.run.bind = true;
  hs.run.instance_target = target;
  hs.run.instance_address = instance;
  return NvMaxwellStatus::Ok;
}

// 8.4 step 3: lazy_bootstrap = 1 for every falcon an RTOS boots later (FECS and GPCCS under SEC2 or the Tegra PMU), 0 for the RTOS itself
// and for every falcon on the chips without an RTOS. The Falcon unit's builder writes one value per chip; this sets it per header.
NvMaxwellStatus NvMaxwellSecureBoot::fix_lazy(ByteView blob) const {
  if (rtos_kind_ == NvMaxwellRtos::None) return NvMaxwellStatus::Ok;
  const uint32_t rtos_id = rtos_kind_ == NvMaxwellRtos::Sec2 ? nv_falcon::kLsfSec2 : nv_falcon::kLsfPmu;
  const uint32_t header = acr_.format == nv_falcon::NvFalconWprFormat::V0 ? kWprHeaderBytesV0 : kWprHeaderBytesV1;
  for (uint32_t i = 0;; ++i) {
    const uint64_t h = uint64_t{i} * header;
    if (h + header > blob.size()) [[unlikely]] return NvMaxwellStatus::BadFirmware;
    const uint32_t id = le32(blob, h + kWprHeaderFalconId);
    if (id == nv_falcon::kLsfInvalid) return NvMaxwellStatus::Ok;
    put32(blob, h + kWprHeaderLazyBootstrap, id == rtos_id ? 0 : 1);
  }
}

NvMaxwellStatus NvMaxwellSecureBoot::fail_prepare(NvMaxwellStatus status) {
  release();
  return status;
}

NvMaxwellStatus NvMaxwellSecureBoot::prepare(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                             const NvMaxwellFifoInfo& engines, driver::IFirmwareSource* firmware, INvMaxwellAcrMemory& memory) {
  if (state_ != NvMaxwellAcrState::Idle) [[unlikely]] return NvMaxwellStatus::InUse;
  if (chip.acr == NvMaxwellAcr::None) [[unlikely]] return NvMaxwellStatus::Unsupported;
  report_ = NvMaxwellAcrReport{};
  missing_ = FixedString<64>();
  chip_ = chip;
  bar0_ = &bar0;
  time_ = &time;
  firmware_ = firmware;
  memory_ = &memory;
  rtos_kind_ = nvmaxwell_acr_rtos(chip);
  if (!nv_falcon::nv_falcon_chip(chip.chipset, &falcon_chip_)) [[unlikely]] return fail_prepare(NvMaxwellStatus::Unsupported);
  NvFalconStatus f = nv_falcon::nv_falcon_acr_chip(falcon_chip_, &acr_);
  if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(falcon_status(f));

  // The falcons: the PMU always (the HS load on GM200/GP100/Tegra, the HS unload on GP102+, the Tegra RTOS); SEC2 on GP102..GP108 from PTOP.
  nv_falcon::NvFalconConfig config;
  f = nv_falcon::nv_falcon_config(falcon_chip_, nv_falcon::NvFalconEngine::Pmu, nv_falcon::NvFalconEngineSpec{}, &config);
  if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(falcon_status(f));
  pmu_.emplace(bar0, time, config);
  if (rtos_kind_ == NvMaxwellRtos::Sec2) {
    const NvMaxwellEngine* sec2 = engines.find(NvMaxwellEngineKind::Sec2, 0);
    if (!sec2 || sec2->falcon_base == 0) [[unlikely]] return fail_prepare(NvMaxwellStatus::BadArgument);
    nv_falcon::NvFalconEngineSpec spec;
    spec.ptop_base = sec2->falcon_base;
    spec.enable_mask = sec2->reset_mask();
    f = nv_falcon::nv_falcon_config(falcon_chip_, nv_falcon::NvFalconEngine::Sec2, spec, &config);
    if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(falcon_status(f));
    sec2_.emplace(bar0, time, config);
  }

  // 8.1: every file, 8.2: the LS images.
  const uint32_t falcons = nvmaxwell_acr_falcons(chip);
  report_.falcons = falcons;
  NvMaxwellStatus status = read_hs(acr_.load[0].bootloader, acr_.load[0].image, load_);
  if (status == NvMaxwellStatus::Ok && acr_.has_unload) status = read_hs(acr_.unload.bootloader, acr_.unload.image, unload_);
  if (status == NvMaxwellStatus::Ok && rtos_kind_ != NvMaxwellRtos::None) {
    status = read_desc(rtos_kind_ == NvMaxwellRtos::Sec2 ? nv_falcon::kLsfSec2 : nv_falcon::kLsfPmu, rtos_image_);
  }
  if (status == NvMaxwellStatus::Ok) status = read_split(nv_falcon::kLsfFecs, fecs_);
  if (status == NvMaxwellStatus::Ok && (falcons & bit(nv_falcon::kLsfGpccs))) status = read_split(nv_falcon::kLsfGpccs, gpccs_);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return fail_prepare(status);

  // The Tegra PMU's loader_config needs the PMU's DMEM size (argv = DMEM size - sizeof(nv_pmu_args), 8.4).
  uint32_t pmu_dmem = 0;
  if (rtos_kind_ == NvMaxwellRtos::Pmu) {
    f = pmu_->probe();
    if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(falcon_status(f));
    pmu_dmem = pmu_->capabilities().dmem_bytes;
  }

  // 8.4: the WPR image, the RTOS first, then FECS and GPCCS.
  nv_falcon::NvFalconWprBuilder builder;
  f = builder.begin(falcon_chip_);
  if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(falcon_status(f));
  LsImage* images[3] = {rtos_kind_ != NvMaxwellRtos::None ? &rtos_image_ : nullptr, &fecs_,
                        (falcons & bit(nv_falcon::kLsfGpccs)) ? &gpccs_ : nullptr};
  const uint32_t ids[3] = {rtos_kind_ == NvMaxwellRtos::Sec2 ? nv_falcon::kLsfSec2 : nv_falcon::kLsfPmu, nv_falcon::kLsfFecs, nv_falcon::kLsfGpccs};
  for (uint32_t i = 0; i < 3; ++i) {
    if (!images[i]) continue;
    LsImage& ls = *images[i];
    ls.ls.falcon_id = ids[i];
    f = nv_falcon::nv_falcon_parse_lsf_signature(ls.signature.view(), &ls.ls.signature);
    if (f == NvFalconStatus::Ok) f = nv_falcon::nv_falcon_ls_loader(falcon_chip_, ids[i], report_.sec2_variant, &ls.ls.loader);
    if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(f == NvFalconStatus::Unsupported ? NvMaxwellStatus::Unsupported : NvMaxwellStatus::BadFirmware);
    ls.ls.image = ls.image.view();
    ls.ls.flags = nv_falcon::nv_falcon_lsb_flags(falcon_chip_, ids[i]);
    ls.ls.dmem_bytes = pmu_dmem;
    f = builder.add(ls.ls);
    if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(f == NvFalconStatus::BadImage ? NvMaxwellStatus::BadFirmware : falcon_status(f));
  }
  uint32_t blob_bytes = 0;
  f = builder.layout(&blob_bytes);
  if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(falcon_status(f));
  report_.blob_bytes = blob_bytes;

  // 8.5: the placement. Tegra: the carve-out first (the blob must fit; its start is the WPR start the descriptors point into).
  nv_falcon::NvFalconWprBounds carveout;
  if (acr_.tegra) {
    f = nv_falcon::nv_falcon_acr_tegra_carveout(bar0, acr_, blob_bytes, &carveout);
    if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(f == NvFalconStatus::OutOfRange ? NvMaxwellStatus::OutOfMemory : falcon_status(f));
  }
  nv_falcon::NvFalconWprAllocation allocation;
  f = nv_falcon::nv_falcon_wpr_allocation(acr_, blob_bytes, &allocation);
  if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(falcon_status(f));
  uint64_t base = 0;
  status = memory.allocate_wpr(allocation.bytes, allocation.alignment, allocation.video_memory, &base);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return fail_prepare(status);
  f = nv_falcon::nv_falcon_acr_region(acr_, allocation, base, blob_bytes, &region_);
  if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(falcon_status(f));
  if (acr_.tegra) {
    region_.wpr_start = carveout.start;
    region_.wpr_end = carveout.end;
  }
  report_.wpr_start = region_.wpr_start;
  report_.wpr_end = region_.wpr_end;
  report_.shadow_start = region_.shadow_start;
  report_.blob_base = region_.blob_base;

  // The image, its descriptors already pointing into the WPR (8.4 step 5, 8.5), and the per-falcon lazy flag.
  blob_.clear();
  if (!blob_.put_zeros(blob_bytes)) [[unlikely]] return fail_prepare(NvMaxwellStatus::OutOfMemory);
  f = builder.write(blob_.writable_view(), region_.wpr_start);
  if (f != NvFalconStatus::Ok) [[unlikely]] return fail_prepare(f == NvFalconStatus::BadImage ? NvMaxwellStatus::BadFirmware : falcon_status(f));
  status = fix_lazy(blob_.writable_view());
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return fail_prepare(status);

  // 8.6 step 2: the HS images in the ACR address space.
  status = copy_hs(load_);
  if (status == NvMaxwellStatus::Ok && unload_.present) status = copy_hs(unload_);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return fail_prepare(status);

  state_ = NvMaxwellAcrState::Prepared;
  return NvMaxwellStatus::Ok;
}

// 8.6 steps 3 and 4.
NvMaxwellStatus NvMaxwellSecureBoot::run_load() {
  // The image goes into place every time: VRAM does not survive a suspend, and the GM200 restart reloads after an unload.
  NvMaxwellStatus status = memory_->write_wpr(0, blob_.view());
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  // A fresh copy of the HS image: the previous run patched the signature and descriptor into it (the same values, but nothing is assumed
  // about what the falcon left there).
  load_.run.image_bytes.copy_from(load_.image.image);
  nv_falcon::NvFalcon* falcon = acr_.load[0].falcon == nv_falcon::NvFalconEngine::Sec2 ? sec2_.get() : pmu_.get();
  if (!falcon) [[unlikely]] return NvMaxwellStatus::BadArgument;
  nv_falcon::NvFalcon* falcons[1] = {falcon};
  nv_falcon::NvFalconWprBounds bounds;
  NvFalconStatus f = nv_falcon::nv_falcon_acr_load(falcon_chip_, acr_, falcons, &load_.run, region_, &bounds);
  ++report_.loads;
  report_.debug_signature = falcon->debug_mode();
  if (f != NvFalconStatus::Ok) [[unlikely]] return falcon_status(f);
  if (acr_.tegra && (bounds.start != region_.wpr_start || bounds.end != region_.wpr_end)) [[unlikely]] {
    return falcon_status(NvFalconStatus::FirmwareError);   // the carve-out moved under the load
  }
  report_.protection_removed = false;

  // 8.8: the RTOS.
  if (rtos_kind_ == NvMaxwellRtos::None) return NvMaxwellStatus::Ok;
  nv_falcon::NvFalconRtos& rtos = rtos_.emplace(rtos_kind_ == NvMaxwellRtos::Sec2 ? *sec2_ : *pmu_, falcon_chip_);
  f = rtos.configure();
  if (f != NvFalconStatus::Ok) [[unlikely]] return falcon_status(f);
  if (rtos_kind_ == NvMaxwellRtos::Sec2) {
    f = nv_falcon::nv_falcon_sec2_rtos_start(rtos, false);
  } else {
    f = nv_falcon::nv_falcon_pmu_rtos_start(rtos);
    if (f == NvFalconStatus::Ok) f = nv_falcon::nv_falcon_pmu_acr_init_wpr_region(rtos);
  }
  return falcon_status(f);
}

NvMaxwellStatus NvMaxwellSecureBoot::load() {
  if (state_ != NvMaxwellAcrState::Prepared && state_ != NvMaxwellAcrState::Failed) [[unlikely]] return NvMaxwellStatus::BadArgument;
  report_.gr_booted = false;
  const NvMaxwellStatus status = run_load();
  if (status != NvMaxwellStatus::Ok) [[unlikely]] {
    state_ = NvMaxwellAcrState::Failed;
    return status;
  }
  gr_fresh_ = acr_.direct_gr_boot;
  state_ = NvMaxwellAcrState::Loaded;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellSecureBoot::boot_gr() {
  if (state_ != NvMaxwellAcrState::Loaded) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvFalconStatus f = NvFalconStatus::Ok;
  switch (rtos_kind_) {
    case NvMaxwellRtos::Sec2:
      f = nv_falcon::nv_falcon_sec2_acr_bootstrap_falcon(*rtos_, nv_falcon::kLsfFecs, true);
      if (f == NvFalconStatus::Ok) f = nv_falcon::nv_falcon_sec2_acr_bootstrap_falcon(*rtos_, nv_falcon::kLsfGpccs, true);
      break;
    case NvMaxwellRtos::Pmu:
      if (chip_.acr == NvMaxwellAcr::Gp10b) {
        f = nv_falcon::nv_falcon_pmu_acr_bootstrap_falcons(*rtos_, bit(nv_falcon::kLsfFecs) | bit(nv_falcon::kLsfGpccs), 0, 0, true);
      } else {
        f = nv_falcon::nv_falcon_pmu_acr_bootstrap_falcon(*rtos_, nv_falcon::kLsfFecs, true);
      }
      break;
    case NvMaxwellRtos::None: {
      if (gr_fresh_) {
        // The HS load itself put FECS and GPCCS in place (their headers are not lazy).
        gr_fresh_ = false;
        report_.gr_booted = true;
        return NvMaxwellStatus::Ok;
      }
      // Section 16, the ACR restart: without an RTOS the only way to boot them again is unload, then load.
      NvMaxwellStatus status = run_unload();
      if (status == NvMaxwellStatus::Ok) status = run_load();
      if (status != NvMaxwellStatus::Ok) [[unlikely]] {
        state_ = NvMaxwellAcrState::Failed;
        return status;
      }
      report_.gr_booted = true;
      return NvMaxwellStatus::Ok;
    }
  }
  if (f != NvFalconStatus::Ok) [[unlikely]] return falcon_status(f);
  report_.gr_booted = true;
  return NvMaxwellStatus::Ok;
}

// 8.6 step 6, the HS half: ucode_unload on the PMU.
NvMaxwellStatus NvMaxwellSecureBoot::run_unload() {
  if (!unload_.present) return NvMaxwellStatus::Ok;   // Tegra: no unload image (8.1)
  unload_.run.image_bytes.copy_from(unload_.image.image);
  const NvFalconStatus f = nv_falcon::nv_falcon_acr_unload(falcon_chip_, acr_, *pmu_, unload_.run);
  if (f != NvFalconStatus::Ok) [[unlikely]] return falcon_status(f);
  report_.protection_removed = true;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellSecureBoot::unload() {
  if (state_ != NvMaxwellAcrState::Loaded && state_ != NvMaxwellAcrState::Failed) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellStatus first = NvMaxwellStatus::Ok;
  if (rtos_kind_ == NvMaxwellRtos::Sec2 && rtos_.has_value()) {
    const NvFalconStatus f = nv_falcon::nv_falcon_sec2_rtos_stop(*rtos_);
    if (f != NvFalconStatus::Ok) [[unlikely]] first = falcon_status(f);
  }
  rtos_.reset();
  const NvMaxwellStatus status = run_unload();
  if (first == NvMaxwellStatus::Ok) first = status;
  report_.gr_booted = false;
  gr_fresh_ = false;
  state_ = NvMaxwellAcrState::Prepared;
  return first;
}

NvMaxwellStatus NvMaxwellSecureBoot::service() {
  if (!rtos_.has_value()) return NvMaxwellStatus::Ok;
  nv_falcon::NvFalcon& falcon = rtos_->falcon();
  const uint32_t pending = falcon.interrupt_pending();
  NvMaxwellStatus result = NvMaxwellStatus::Ok;
  if (pending & kIrqSwgen0) {
    const NvFalconStatus f = rtos_->receive();
    if (f != NvFalconStatus::Ok) [[unlikely]] result = falcon_status(f);
  }
  if (pending & kIrqHalt) [[unlikely]] {
    // The RTOS stopped: nothing it was asked will be answered. The queues are forgotten; FECS / GPCCS need a new load.
    falcon.clear_interrupts(kIrqHalt);
    rtos_->reset();
    state_ = NvMaxwellAcrState::Failed;
    report_.gr_booted = false;
    result = falcon_status(NvFalconStatus::FirmwareError);
  }
  if (const uint32_t other = pending & ~(kIrqSwgen0 | kIrqHalt)) falcon.clear_interrupts(other);
  return result;
}

void NvMaxwellSecureBoot::release() {
  rtos_.reset();
  sec2_.reset();
  pmu_.reset();
  if (memory_) memory_->release();
  memory_ = nullptr;
  load_.present = unload_.present = false;
  load_.run = nv_falcon::NvFalconAcrHsImage{};
  unload_.run = nv_falcon::NvFalconAcrHsImage{};
  LsImage* images[3] = {&fecs_, &gpccs_, &rtos_image_};
  for (LsImage* image : images) {
    image->image.clear();
    image->signature.clear();
    image->desc.clear();
  }
  load_.file.clear();
  load_.bootloader_file.clear();
  unload_.file.clear();
  unload_.bootloader_file.clear();
  blob_.clear();
  region_ = nv_falcon::NvFalconAcrRegion{};
  gr_fresh_ = false;
  state_ = NvMaxwellAcrState::Idle;
}

}  // namespace hardware::nv_maxwell
