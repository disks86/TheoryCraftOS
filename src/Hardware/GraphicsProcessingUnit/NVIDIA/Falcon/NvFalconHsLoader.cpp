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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconHsLoader.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStructures.hpp"

namespace hardware::nv_falcon {
namespace {

constexpr uint64_t round_up_256(uint64_t value) { return (value + (kBlockBytes - 1)) & ~uint64_t{kBlockBytes - 1}; }

// Little-endian stores into a descriptor buffer whose size was checked by the caller.
void put32(ByteView out, uint32_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) out[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}
void put64(ByteView out, uint32_t offset, uint64_t value) {
  put32(out, offset, static_cast<uint32_t>(value));
  put32(out, offset + 4, static_cast<uint32_t>(value >> 32));
}

[[nodiscard]] NvFalconStatus ensure_probed(NvFalcon& falcon) { return falcon.probed() ? NvFalconStatus::Ok : falcon.probe(); }

}  // namespace

NvFalconBlDescKind nv_falcon_bl_desc_kind(const NvFalconChip& chip) {
  if (chip.chipset == 0x12b || chip.chipset == 0x13b) return NvFalconBlDescKind::Original;   // GM20B, GP10B
  if (chip.chipset >= 0x138) return NvFalconBlDescKind::V2;                                  // GP108, GV100, TU1xx
  return NvFalconBlDescKind::V1;                                                             // GM200..GP107
}

uint32_t nv_falcon_bl_desc_size(NvFalconBlDescKind kind) {
  switch (kind) {
    case NvFalconBlDescKind::Original: return layout::FlcnBlDmemDesc::kSize;
    case NvFalconBlDescKind::V1: return layout::FlcnBlDmemDescV1::kSize;
    case NvFalconBlDescKind::V2: return layout::FlcnBlDmemDescV2::kSize;
  }
  return 0;
}

uint32_t nv_falcon_encode_bl_desc(NvFalconBlDescKind kind, const NvFalconBlDesc& desc, ByteView out) {
  const uint32_t size = nv_falcon_bl_desc_size(kind);
  if (size == 0 || out.size() < size) [[unlikely]] return 0;
  ByteView target = out.first(size);
  target.fill(0);
  switch (kind) {
    case NvFalconBlDescKind::Original: {
      namespace D = layout::FlcnBlDmemDesc;
      // The bases hold address >> 8 (bits 39:8) with bits 63:40 in the *_dma_base1 words: the addresses must be 256-byte aligned.
      if (((desc.code_dma_base | desc.data_dma_base) & (kBlockBytes - 1)) != 0) [[unlikely]] return 0;
      put32(target, D::kCtxDma, desc.ctx_dma);
      put32(target, D::kCodeDmaBase, static_cast<uint32_t>(desc.code_dma_base >> 8));
      put32(target, D::kNonSecCodeOff, desc.non_sec_code_off);
      put32(target, D::kNonSecCodeSize, desc.non_sec_code_size);
      put32(target, D::kSecCodeOff, desc.sec_code_off);
      put32(target, D::kSecCodeSize, desc.sec_code_size);
      put32(target, D::kCodeEntryPoint, desc.code_entry_point);
      put32(target, D::kDataDmaBase, static_cast<uint32_t>(desc.data_dma_base >> 8));
      put32(target, D::kDataSize, desc.data_size);
      put32(target, D::kCodeDmaBase1, static_cast<uint32_t>(desc.code_dma_base >> 40));
      put32(target, D::kDataDmaBase1, static_cast<uint32_t>(desc.data_dma_base >> 40));
      return size;
    }
    case NvFalconBlDescKind::V1:
    case NvFalconBlDescKind::V2: {
      // v1 and v2 share every offset up to data_size (Falcon.Structures.md); v2 appends argc and argv.
      namespace D = layout::FlcnBlDmemDescV2;
      static_assert(D::kCtxDma == layout::FlcnBlDmemDescV1::kCtxDma && D::kDataSize == layout::FlcnBlDmemDescV1::kDataSize &&
                        D::kCodeDmaBase == layout::FlcnBlDmemDescV1::kCodeDmaBase && D::kDataDmaBase == layout::FlcnBlDmemDescV1::kDataDmaBase,
                    "v1 is a prefix of v2");
      put32(target, D::kCtxDma, desc.ctx_dma);
      put64(target, D::kCodeDmaBase, desc.code_dma_base);
      put32(target, D::kNonSecCodeOff, desc.non_sec_code_off);
      put32(target, D::kNonSecCodeSize, desc.non_sec_code_size);
      put32(target, D::kSecCodeOff, desc.sec_code_off);
      put32(target, D::kSecCodeSize, desc.sec_code_size);
      put32(target, D::kCodeEntryPoint, desc.code_entry_point);
      put64(target, D::kDataDmaBase, desc.data_dma_base);
      put32(target, D::kDataSize, desc.data_size);
      if (kind == NvFalconBlDescKind::V2) {
        put32(target, D::kArgc, desc.argc);
        put32(target, D::kArgv, desc.argv);
      }
      return size;
    }
  }
  return 0;
}

// --- 7.3

NvFalconStatus nv_falcon_run_hs_v1(NvFalcon& falcon, const NvFalconHsV1Run& run, NvFalconBootResult* result) {
  const NvFalconHsImage* image = run.image;
  if (!image || image->version != 1 || run.image_bytes.size() < image->image.size()) [[unlikely]] return NvFalconStatus::BadArgument;
  if (run.force_debug_signature && run.force_production_signature) [[unlikely]] return NvFalconStatus::BadArgument;
  if (run.bootloader && run.bootloader->code.empty()) [[unlikely]] return NvFalconStatus::BadImage;

  // 1. Reset.
  NvFalconStatus status = ensure_probed(falcon);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = falcon.reset();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  // 2. Patch the signature the debug-mode bit selects (8.3).
  const bool debug = run.force_debug_signature || (!run.force_production_signature && falcon.debug_mode());
  ConstByteView signature;
  status = nv_falcon_hs_signature(*image, debug, 0, &signature);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = nv_falcon_patch_signature(run.image_bytes, image->patch_location, signature);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  driver::dma_clean(run.image_bytes);   // the bootloader reads the patched copy from memory

  // 3. The bootloader's path to the image: the ACR instance block, or physical DMA through its DMA index.
  if (run.bind) {
    status = falcon.bind_instance(run.instance_target, run.instance_address);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  } else {
    falcon.enable_physical_dma(run.ctx_dma, run.physical_target);
  }

  NvFalconBoot boot = run.boot;
  if (run.bootloader) {
    // 4. The bootloader at the top of IMEM, tagged start_tag; its descriptor at DMEM 0.
    const NvFalconHsBootloader& bl = *run.bootloader;
    const uint64_t padded = round_up_256(bl.code.size());
    const uint32_t imem_bytes = falcon.capabilities().imem_bytes;
    if (padded > imem_bytes) [[unlikely]] return NvFalconStatus::OutOfRange;
    if (bl.start_tag > 0xffffu) [[unlikely]] return NvFalconStatus::BadImage;
    status = falcon.imem_write(static_cast<uint32_t>(imem_bytes - padded), bl.code, bl.start_tag, false);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;

    if (run.image_address > UINT64_MAX - image->data.offset) [[unlikely]] return NvFalconStatus::BadArgument;
    NvFalconBlDesc desc;
    desc.ctx_dma = run.ctx_dma;
    desc.code_dma_base = run.image_address;
    desc.non_sec_code_off = image->non_secure.offset;
    desc.non_sec_code_size = image->non_secure.size;
    desc.sec_code_off = image->secure.offset;
    desc.sec_code_size = image->secure.size;
    desc.code_entry_point = 0;
    desc.data_dma_base = run.image_address + image->data.offset;
    desc.data_size = image->data.size;
    uint8_t buffer[layout::FlcnBlDmemDescV2::kSize];
    const uint32_t size = nv_falcon_encode_bl_desc(run.desc_kind, desc, ByteView(buffer, sizeof(buffer)));
    if (size == 0) [[unlikely]] return NvFalconStatus::BadArgument;   // an Original descriptor needs 256-byte aligned addresses
    status = falcon.dmem_write(0, ConstByteView(buffer, size));
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    boot.boot_vector = bl.start_tag << 8;
  } else {
    // 5. Direct PIO: non-secure code at its own offset, secure code at ALIGN(apps[0], 256) with the secure bit, data at DMEM 0.
    const ConstByteView bytes = run.image_bytes;
    ConstByteView non_secure, secure, data;
    if (!bytes.try_subview(image->non_secure.offset, image->non_secure.size, &non_secure) ||
        !bytes.try_subview(image->secure.offset, image->secure.size, &secure) ||
        !bytes.try_subview(image->data.offset, image->data.size, &data)) [[unlikely]] {
      return NvFalconStatus::BadImage;
    }
    if ((image->non_secure.offset & (kBlockBytes - 1)) != 0) [[unlikely]] return NvFalconStatus::BadImage;
    status = falcon.imem_write(image->non_secure.offset, non_secure, image->non_secure.offset >> 8, false);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    status = falcon.imem_write(image->secure_imem_offset, secure, image->secure_imem_offset >> 8, true);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    status = falcon.dmem_write(0, data);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    boot.boot_vector = image->non_secure.offset;
  }

  // 6. Boot and wait.
  return falcon.boot(boot, result);
}

// --- 7.4

NvFalconStatus nv_falcon_run_hs_v2(NvFalcon& falcon, const NvFalconHsV2Run& run, NvFalconBootResult* result) {
  const NvFalconHsImage* image = run.image;
  if (!image || image->version != 2) [[unlikely]] return NvFalconStatus::BadArgument;
  if (run.image_bytes.size() < round_up_256(image->image.size())) [[unlikely]] return NvFalconStatus::BadArgument;
  if (falcon.config().falcon2 == 0) [[unlikely]] return NvFalconStatus::Unsupported;   // the boot ROM parameters live in PFALCON2
  // FBOFFS doubles as the IMEM tag and the transfers move whole 256-byte chunks from 256-byte aligned bases (6).
  if (((image->secure.offset | image->data.offset) & (kBlockBytes - 1)) != 0) [[unlikely]] return NvFalconStatus::BadImage;

  // 1. Reset.
  NvFalconStatus status = ensure_probed(falcon);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = falcon.reset();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  // 2. The signature the fuse version selects, into the data at the patch location.
  uint32_t fuse = run.fuse_version;
  if (!run.fuse_version_known) {
    status = nv_falcon_read_fuse_version(falcon.bar0(), image->engine_id, image->ucode_id, &fuse);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  uint32_t index = 0;
  status = nv_falcon_select_hs_v2_signature(image->fuse_version, fuse, image->signature_count, &index);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  ConstByteView signature;
  status = nv_falcon_hs_signature(*image, false, index, &signature);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = nv_falcon_patch_signature(run.image_bytes, image->patch_location, signature);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  driver::dma_clean(run.image_bytes);

  // 3. Physical DMA: the secure code (app 0) into IMEM 0 with the secure bit and FBOFFS from its image offset, the data into DMEM 0.
  falcon.enable_physical_dma(0, run.target);
  NvFalconDmaLoad code;
  code.source = run.image_bytes;
  code.source_offset = image->secure.offset;
  code.bytes = image->secure.size;
  code.falcon_address = 0;
  code.tag = image->secure.offset;
  code.imem = true;
  code.secure = true;
  status = falcon.dma_load(code);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  NvFalconDmaLoad data;
  data.source = run.image_bytes;
  data.source_offset = image->data.offset;
  data.bytes = image->data.size;
  data.falcon_address = 0;
  data.tag = image->data.offset;
  status = falcon.dma_load(data);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  // 4. The boot ROM parameters.
  falcon.write2(reg::kP2BromParaaddr, image->signature_dmem_offset);
  falcon.write2(reg::kP2BromEngidmask, image->engine_id);
  falcon.write2(reg::kP2BromCurrUcodeId, image->ucode_id);
  falcon.write2(reg::kP2BromModSel, 1);   // RSA-3K

  // 5. Boot at app 0's image offset; the boot ROM checks the signature first and halts with an error in MAILBOX0 if it does not match.
  NvFalconBoot boot = run.boot;
  boot.boot_vector = image->secure.offset;
  return falcon.boot(boot, result);
}

}  // namespace hardware::nv_falcon
