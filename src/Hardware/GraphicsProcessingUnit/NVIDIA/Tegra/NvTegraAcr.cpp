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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraAcr.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace E = uapi_err;
namespace nf = nv_falcon;
using nf::NvFalconStatus;

namespace {

constexpr nf::NvFalconFirmwareFile kFalconFiles[kAcrFileCount] = {
    nf::NvFalconFirmwareFile::AcrBootloader,   nf::NvFalconFirmwareFile::AcrLoad,   nf::NvFalconFirmwareFile::PmuDesc,
    nf::NvFalconFirmwareFile::PmuImage,        nf::NvFalconFirmwareFile::PmuSig,    nf::NvFalconFirmwareFile::FecsBootloader,
    nf::NvFalconFirmwareFile::FecsInst,        nf::NvFalconFirmwareFile::FecsData,  nf::NvFalconFirmwareFile::FecsSig,
    nf::NvFalconFirmwareFile::GpccsBootloader, nf::NvFalconFirmwareFile::GpccsInst, nf::NvFalconFirmwareFile::GpccsData,
    nf::NvFalconFirmwareFile::GpccsSig,
};
constexpr uint32_t kGm20bFiles = 9;   // GM20B: no GPCCS files (its GPCCS is not ACR-managed)

constexpr uint32_t file_index(NvTegraAcrFile file) { return static_cast<uint32_t>(file); }

uint32_t chipset_of(NvTegraGpuChip chip) {
  switch (chip) {
    case NvTegraGpuChip::Gk20a: return 0xea;
    case NvTegraGpuChip::Gm20b: return 0x12b;
    case NvTegraGpuChip::Gp10b: return 0x13b;
    default: return 0;
  }
}

}  // namespace

nf::NvFalconChip NvTegraAcrBoot::falcon_chip(NvTegraGpuChip chip) {
  nf::NvFalconChip out;
  if (!nf::nv_falcon_chip(chipset_of(chip), &out)) [[unlikely]] return nf::NvFalconChip{};
  return out;
}

NvTegraAcrBoot::NvTegraAcrBoot(allocators::IAllocator& allocator, nf::NvFalcon& pmu, NvTegraGpuChip chip)
    : pmu_(pmu),
      chip_(chip),
      falcon_chip_(falcon_chip(chip)),
      rtos_(pmu, falcon_chip_),
      files_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator)},
      fecs_image_(allocator),
      gpccs_image_(allocator) {}

bool NvTegraAcrBoot::initialize(INvTegraAcrMemory* memory) {
  kernel::ScopedMutex guard(mutex_);
  if (initialized_ || !memory) [[unlikely]] return false;
  if (chip_ != NvTegraGpuChip::Gm20b && chip_ != NvTegraGpuChip::Gp10b) [[unlikely]] return false;
  if (pmu_.config().engine != nf::NvFalconEngine::Pmu) [[unlikely]] return false;
  if (nf::nv_falcon_acr_chip(falcon_chip_, &acr_) != NvFalconStatus::Ok || !acr_.tegra) [[unlikely]] return false;
  if (rtos_.configure() != NvFalconStatus::Ok) [[unlikely]] return false;
  memory_ = memory;
  __atomic_store_n(&initialized_, true, __ATOMIC_RELEASE);   // read by pmu_interrupt without the mutex
  return true;
}

uint32_t NvTegraAcrBoot::managed_falcons() const {
  uint32_t mask = (1u << nf::kLsfPmu) | (1u << nf::kLsfFecs);
  if (gp10b()) mask |= 1u << nf::kLsfGpccs;
  return mask;
}

ConstByteView NvTegraAcrBoot::file(NvTegraAcrFile which) const {
  if (which >= NvTegraAcrFile::Count) [[unlikely]] return {};
  return files_[file_index(which)].view();
}

// An LS split image (Falcon.md 8.2): [bootloader code][inst][data], each 256-aligned, with the descriptor values the LSB header needs.
int NvTegraAcrBoot::build_split(NvTegraAcrFile first, uint32_t falcon_id, ByteBuffer& image, nf::NvFalconLsImage* out) {
  const uint32_t base = file_index(first);
  nf::NvFalconHsBootloader bl;
  if (nf::nv_falcon_parse_hs_bootloader(files_[base].view(), &bl) != NvFalconStatus::Ok) [[unlikely]] {
    missing_ = first;
    return E::kEinval;
  }
  const ConstByteView inst = files_[base + 1].view(), data = files_[base + 2].view();
  if (inst.size() > UINT32_MAX || data.size() > UINT32_MAX || bl.code.size() > UINT32_MAX) [[unlikely]] return E::kEinval;
  nf::NvFalconLsSplitLayout layout;
  if (nf::nv_falcon_ls_split_layout(static_cast<uint32_t>(bl.code.size()), bl.start_tag, static_cast<uint32_t>(inst.size()),
                                    static_cast<uint32_t>(data.size()), &layout) != NvFalconStatus::Ok) [[unlikely]] {
    missing_ = static_cast<NvTegraAcrFile>(base + 1);
    return E::kEinval;
  }
  image.clear();
  if (!image.put_zeros(layout.total_size)) [[unlikely]] return E::kEnomem;
  const ByteView out_image = image.writable_view();
  if (!out_image.subview(layout.bootloader_offset, bl.code.size()).copy_from(bl.code) ||
      !out_image.subview(layout.inst_offset, inst.size()).copy_from(inst) || !out_image.subview(layout.data_offset, data.size()).copy_from(data))
      [[unlikely]] {
    image.clear();
    return E::kEinval;
  }
  nf::NvFalconLsImage ls;
  ls.falcon_id = falcon_id;
  if (nf::nv_falcon_ls_loader(falcon_chip_, falcon_id, 0, &ls.loader) != NvFalconStatus::Ok) [[unlikely]] return E::kEinval;
  if (nf::nv_falcon_parse_lsf_signature(files_[base + 3].view(), &ls.signature) != NvFalconStatus::Ok) [[unlikely]] {
    missing_ = static_cast<NvTegraAcrFile>(base + 3);
    return E::kEinval;
  }
  ls.desc = layout.desc;
  ls.image = image.view();
  ls.flags = nf::nv_falcon_lsb_flags(falcon_chip_, falcon_id);
  *out = ls;
  return 0;
}

int NvTegraAcrBoot::load_firmware(driver::IFirmwareSource& source) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  if (booted_) [[unlikely]] return E::kEbusy;
  loaded_ = false;
  ls_count_ = 0;
  const uint32_t count = gp10b() ? kAcrFileCount : kGm20bFiles;
  for (uint32_t i = 0; i < kAcrFileCount; ++i) files_[i].clear();
  for (uint32_t i = 0; i < count; ++i) {
    const NvFalconStatus status = nf::nv_falcon_read_firmware(&source, falcon_chip_, kFalconFiles[i], files_[i]);
    if (status != NvFalconStatus::Ok) [[unlikely]] {
      missing_ = static_cast<NvTegraAcrFile>(i);
      for (uint32_t j = 0; j < kAcrFileCount; ++j) files_[j].clear();
      return status == NvFalconStatus::NoFirmware ? E::kEnoent : nv_tegra_falcon_errno(status);
    }
  }
  int error = 0;
  // The HS ACR and its bootloader (Falcon.md 8.3).
  if (nf::nv_falcon_parse_hs_v1(file(NvTegraAcrFile::AcrLoad), &hs_) != NvFalconStatus::Ok) [[unlikely]] {
    missing_ = NvTegraAcrFile::AcrLoad;
    error = E::kEinval;
  } else if (nf::nv_falcon_parse_hs_bootloader(file(NvTegraAcrFile::AcrBootloader), &hs_bootloader_) != NvFalconStatus::Ok) [[unlikely]] {
    missing_ = NvTegraAcrFile::AcrBootloader;
    error = E::kEinval;
  }
  // The PMU's LS image (desc.bin v0 + image.bin + sig.bin).
  if (error == 0) {
    nf::NvFalconLsImage& pmu = ls_[0];
    pmu = nf::NvFalconLsImage();
    pmu.falcon_id = nf::kLsfPmu;
    const ConstByteView image = file(NvTegraAcrFile::PmuImage);
    if (nf::nv_falcon_parse_ls_desc(file(NvTegraAcrFile::PmuDesc), 0, image.size(), &pmu.desc) != NvFalconStatus::Ok) [[unlikely]] {
      missing_ = NvTegraAcrFile::PmuDesc;
      error = E::kEinval;
    } else if (nf::nv_falcon_parse_lsf_signature(file(NvTegraAcrFile::PmuSig), &pmu.signature) != NvFalconStatus::Ok) [[unlikely]] {
      missing_ = NvTegraAcrFile::PmuSig;
      error = E::kEinval;
    } else if (nf::nv_falcon_ls_loader(falcon_chip_, nf::kLsfPmu, 0, &pmu.loader) != NvFalconStatus::Ok) [[unlikely]] {
      error = E::kEinval;
    } else {
      pmu.image = image;
      pmu.flags = nf::nv_falcon_lsb_flags(falcon_chip_, nf::kLsfPmu);
    }
  }
  if (error == 0) error = build_split(NvTegraAcrFile::FecsBootloader, nf::kLsfFecs, fecs_image_, &ls_[1]);
  if (error == 0 && gp10b()) error = build_split(NvTegraAcrFile::GpccsBootloader, nf::kLsfGpccs, gpccs_image_, &ls_[2]);
  if (error != 0) [[unlikely]] {
    for (uint32_t j = 0; j < kAcrFileCount; ++j) files_[j].clear();
    fecs_image_.clear();
    gpccs_image_.clear();
    return error;
  }
  ls_count_ = gp10b() ? 3 : 2;
  loaded_ = true;
  return 0;
}

void NvTegraAcrBoot::release_memory() {
  if (have_blob_) memory_->free(blob_);
  if (have_hs_copy_) memory_->free(hs_copy_);
  have_blob_ = have_hs_copy_ = false;
  blob_ = hs_copy_ = NvTegraAcrBuffer();
  blob_bytes_ = 0;
}

void NvTegraAcrBoot::stop_pmu() {
  (void)pmu_.disable();
  rtos_.reset();
  booted_ = false;
}

// Step 2: the WPR image in memory, checked against the carve-out, its descriptors for the carve-out's start.
int NvTegraAcrBoot::build_blob() {
  nf::NvFalconWprBuilder builder;
  if (builder.begin(falcon_chip_) != NvFalconStatus::Ok) [[unlikely]] return E::kEinval;
  for (uint32_t i = 0; i < ls_count_; ++i) {
    if (const int error = nv_tegra_falcon_errno(builder.add(ls_[i])); error != 0) [[unlikely]] return error;
  }
  uint32_t size = 0;
  if (const int error = nv_tegra_falcon_errno(builder.layout(&size)); error != 0) [[unlikely]] return error;
  nf::NvFalconWprBounds carveout;
  if (const int error = nv_tegra_falcon_errno(nf::nv_falcon_acr_tegra_carveout(pmu_.bar0(), acr_, size, &carveout)); error != 0) [[unlikely]] {
    return error;
  }
  nf::NvFalconWprAllocation allocation;
  if (const int error = nv_tegra_falcon_errno(nf::nv_falcon_wpr_allocation(acr_, size, &allocation)); error != 0) [[unlikely]] return error;
  if (have_blob_ && blob_.cpu.size() < allocation.bytes) {
    memory_->free(blob_);
    have_blob_ = false;
  }
  if (!have_blob_) {
    if (const int error = memory_->allocate(allocation.bytes, allocation.alignment ? allocation.alignment : 4096, &blob_); error != 0) [[unlikely]] {
      return error;
    }
    have_blob_ = true;
  }
  if (blob_.cpu.size() < allocation.bytes) [[unlikely]] return E::kEnomem;
  blob_.cpu.fill(0);
  if (const int error = nv_tegra_falcon_errno(builder.write(blob_.cpu, carveout.start)); error != 0) [[unlikely]] return error;
  driver::dma_clean(blob_.cpu);
  blob_bytes_ = size;
  wpr_ = carveout;
  return 0;
}

int NvTegraAcrBoot::bootstrap_locked() {
  NvFalconStatus status;
  if (gp10b()) {
    status = nf::nv_falcon_pmu_acr_bootstrap_falcons(rtos_, (1u << nf::kLsfFecs) | (1u << nf::kLsfGpccs), 0, 0, true);
  } else {
    status = nf::nv_falcon_pmu_acr_bootstrap_falcon(rtos_, nf::kLsfFecs, true);
  }
  return nv_tegra_falcon_errno(status);
}

int NvTegraAcrBoot::boot() {
  kernel::ScopedMutex guard(mutex_);
  if (!loaded_) [[unlikely]] return E::kEperm;
  stop_pmu();
  // The PMU's DMEM size goes into its loader configuration: probe it out of reset.
  int error = nv_tegra_falcon_errno(pmu_.reset());
  if (error == 0) error = nv_tegra_falcon_errno(pmu_.probe());
  if (error != 0) [[unlikely]] {
    stop_pmu();
    return error;
  }
  ls_[0].dmem_bytes = pmu_.capabilities().dmem_bytes;
  error = build_blob();
  // Step 3: the HS image copied into device memory for the bootloader's DMA, then the run.
  if (error == 0 && !have_hs_copy_) {
    error = memory_->allocate(hs_.image.size(), 256, &hs_copy_);
    if (error == 0) have_hs_copy_ = true;
  }
  if (error == 0 && hs_copy_.cpu.size() < hs_.image.size()) [[unlikely]] error = E::kEnomem;
  nf::NvFalconWprBounds bounds;
  if (error == 0) {
    (void)hs_copy_.cpu.first(hs_.image.size()).copy_from(hs_.image);
    nf::NvFalconWprAllocation allocation;
    nf::NvFalconAcrRegion region;
    error = nv_tegra_falcon_errno(nf::nv_falcon_wpr_allocation(acr_, blob_bytes_, &allocation));
    if (error == 0) error = nv_tegra_falcon_errno(nf::nv_falcon_acr_region(acr_, allocation, blob_.gpu_address, blob_bytes_, &region));
    nf::NvFalconAcrHsImage run;
    run.image = &hs_;
    run.image_bytes = hs_copy_.cpu.first(hs_.image.size());
    run.bootloader = &hs_bootloader_;
    run.image_address = hs_copy_.gpu_address;
    run.bind = true;   // 8.6: the bootloader DMAs through the ACR instance (index 1, VIRT)
    run.instance_target = nf::NvFalconInstanceTarget::NonCoherentSystem;
    run.instance_address = memory_->instance_address();
    run.dma_target = nf::NvFalconDmaTarget::NonCoherentSystem;
    nf::NvFalcon* falcons[1] = {&pmu_};
    if (error == 0) error = nv_tegra_falcon_errno(nf::nv_falcon_acr_load(falcon_chip_, acr_, falcons, &run, region, &bounds));
  }
  // The memory controller must now protect the carve-out the blob was written for.
  if (error == 0 && (bounds.start != wpr_.start || bounds.end != wpr_.end)) [[unlikely]] error = E::kEio;
  // Step 4: the LS RTOS.
  if (error == 0) error = nv_tegra_falcon_errno(nf::nv_falcon_pmu_rtos_start(rtos_));
  if (error == 0) error = nv_tegra_falcon_errno(nf::nv_falcon_pmu_acr_init_wpr_region(rtos_));
  if (error == 0) error = bootstrap_locked();
  if (error != 0) [[unlikely]] {
    stop_pmu();
    return error;
  }
  booted_ = true;
  return 0;
}

int NvTegraAcrBoot::bootstrap_gr() {
  kernel::ScopedMutex guard(mutex_);
  if (!booted_) [[unlikely]] return E::kEperm;
  return bootstrap_locked();
}

int NvTegraAcrBoot::pmu_interrupt() {
  // Not under the mutex: a sender waiting for a reply holds it, and this is what drains the queue (NvFalconRtos has its own lock).
  if (!__atomic_load_n(&initialized_, __ATOMIC_ACQUIRE)) [[unlikely]] return E::kEperm;
  return nv_tegra_falcon_errno(rtos_.receive());
}

void NvTegraAcrBoot::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) return;
  if (booted_) stop_pmu();
  rtos_.reset();
  release_memory();
}

}  // namespace hardware::nv_tegra
