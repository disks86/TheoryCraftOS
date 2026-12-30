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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

constexpr uint64_t kBlock = 4096;

VolcanicFirmwareError from_loader(FirmwareError e) {
  switch (e) {
    case FirmwareError::None: return VolcanicFirmwareError::None;
    case FirmwareError::AddressOutside: return VolcanicFirmwareError::AddressOutside;
    case FirmwareError::ObjectTooSmall: return VolcanicFirmwareError::ObjectTooSmall;
    case FirmwareError::BadLayout: return VolcanicFirmwareError::BadLayout;
    default: return VolcanicFirmwareError::BadImage;
  }
}

// The Volcanic layout and its five objects as a load target.
class VolcanicTarget final : public FirmwareImageTarget {
 public:
  VolcanicTarget(const PvrRogueVolcanicFirmwareFile& file, const VolcanicFirmwareObjects& objects) : file_(file), objects_(objects) {}
  FirmwareError resolve(uint32_t address, uint64_t bytes, ByteView* out) const override {
    VSectionType type;
    uint64_t offset;
    if (!file_.locate(address, bytes, &type, &offset)) [[unlikely]] return FirmwareError::AddressOutside;
    if (!objects_.of(type).try_subview(offset, bytes, out)) [[unlikely]] return FirmwareError::ObjectTooSmall;
    return FirmwareError::None;
  }

 private:
  const PvrRogueVolcanicFirmwareFile& file_;
  const VolcanicFirmwareObjects& objects_;
};

}  // namespace

const char* volcanic_firmware_error_name(VolcanicFirmwareError error) {
  switch (error) {
    case VolcanicFirmwareError::None: return "ok";
    case VolcanicFirmwareError::BadSize: return "firmware not larger than 4 KiB";
    case VolcanicFirmwareError::BadHeader: return "bad firmware header";
    case VolcanicFirmwareError::DdkVersion: return "firmware of another DDK version";
    case VolcanicFirmwareError::DdkBuild: return "firmware of another DDK build";
    case VolcanicFirmwareError::BuildOptions: return "firmware built with other options";
    case VolcanicFirmwareError::DriverCount: return "firmware built for another number of drivers";
    case VolcanicFirmwareError::WrongBvnc: return "firmware built for another core";
    case VolcanicFirmwareError::NoProcessor: return "no META or RISC-V firmware processor";
    case VolcanicFirmwareError::BadLayout: return "bad firmware layout table";
    case VolcanicFirmwareError::NoPrivateData: return "no private-data layout entry";
    case VolcanicFirmwareError::NoCode: return "no code layout entry";
    case VolcanicFirmwareError::ObjectTooLarge: return "firmware object larger than its heap";
    case VolcanicFirmwareError::BadImage: return "bad firmware processor image";
    case VolcanicFirmwareError::AddressOutside: return "firmware load outside the layout";
    case VolcanicFirmwareError::ObjectTooSmall: return "firmware object too small";
  }
  return "?";
}

VolcanicFirmwareError PvrRogueVolcanicFirmwareFile::open(ConstByteView image, const Bvnc& hardware, FirmwareProcessor processor,
                                                         const VolcanicDriverBuild& build) {
  *this = PvrRogueVolcanicFirmwareFile();
  if (image.size() <= kBlock) [[unlikely]] return VolcanicFirmwareError::BadSize;
  if (processor != FirmwareProcessor::Meta && processor != FirmwareProcessor::RiscV) [[unlikely]] return VolcanicFirmwareError::NoProcessor;
  const uint64_t last_block = image.size() - kBlock;
  const ConstByteView block = image.subview(last_block);
  ByteReader in(block);
  VolcanicFirmwareHeader h;
  h.info_version = in.le32();
  h.header_len = in.le32();
  h.layout_entry_num = in.le32();
  h.layout_entry_size = in.le32();
  h.bvnc = in.le64();
  h.fw_page_size = in.le32();
  h.flags = in.le32();
  h.ddk_major = in.le16();
  h.ddk_minor = in.le16();
  h.ddk_build = in.le32();
  h.device_info_size = in.le32();
  if (!in.ok() || h.info_version == 0 || h.header_len < kVolcanicHeaderBytes || h.header_len > kBlock) [[unlikely]] return VolcanicFirmwareError::BadHeader;
  uint32_t warnings = 0;
  if (h.info_version > kVolcanicInfoVersion || h.header_len > kVolcanicHeaderBytes) warnings |= vfw_warning::kNewerHeader;
  // Version 1 has no DDK version pair to check: the firmware cannot be shown to share the driver's structure layouts.
  if (h.info_version < 2) [[unlikely]] return VolcanicFirmwareError::DdkVersion;

  // Compatibility (RGXDevInitCompatCheck): build options both ways, the driver count, the DDK version and build, the BVNC.
  if (((h.flags ^ build.options) & vopt::kStrict) != 0) [[unlikely]] return VolcanicFirmwareError::BuildOptions;
  if (build.virtualisation_host && (h.flags & vopt::kNumDriversSupportedCheck) != 0 &&
      ((h.flags & vopt::kNumDriversMask) >> vopt::kNumDriversShift) + 1 != build.num_drivers) [[unlikely]] {
    return VolcanicFirmwareError::DriverCount;
  }
  const bool open_source = (h.flags & vopt::kOpenSource) != 0;
  const uint32_t want = open_source ? (uint32_t{build.open_source_major} << 16 | build.open_source_minor) : (uint32_t{build.ddk_major} << 16 | build.ddk_minor);
  if ((uint32_t{h.ddk_major} << 16 | h.ddk_minor) != want) [[unlikely]] return VolcanicFirmwareError::DdkVersion;
  if (h.ddk_build != build.ddk_build) {
    if (build.strict_build) [[unlikely]] return VolcanicFirmwareError::DdkBuild;
    warnings |= vfw_warning::kDdkBuild;
  }
  if (h.bvnc != hardware.packed()) [[unlikely]] return VolcanicFirmwareError::WrongBvnc;

  // The layout table at header_len, with the header's stride; size and count are only warned about (rgxfwimageutils.c).
  if (h.layout_entry_size != kVolcanicLayoutEntryBytes) warnings |= vfw_warning::kEntrySize;
  if (h.layout_entry_size < kVolcanicLayoutEntryBytes) [[unlikely]] return VolcanicFirmwareError::BadHeader;
  if (h.layout_entry_num > kVolcanicMaxLayoutEntries) warnings |= vfw_warning::kEntryCount;
  const uint64_t table_bytes = uint64_t{h.layout_entry_num} * h.layout_entry_size;
  if (table_bytes > kBlock - h.header_len) [[unlikely]] return VolcanicFirmwareError::BadHeader;
  for (uint32_t i = 0; i < h.layout_entry_num; ++i) {
    ByteReader e(block);
    if (!e.seek(h.header_len + uint64_t{i} * h.layout_entry_size)) [[unlikely]] return VolcanicFirmwareError::BadHeader;
    LayoutEntry entry;
    entry.id = e.le32();
    entry.type = e.le32();
    entry.base_addr = e.le32();
    entry.max_size = e.le32();
    entry.alloc_size = e.le32();
    entry.alloc_offset = e.le32();
    if (!e.ok()) [[unlikely]] return VolcanicFirmwareError::BadHeader;
    if (entry.alloc_size == 0) continue;   // skipped, as the DDK does
    if (entry_count_ == kVolcanicMaxLayoutEntries) {
      warnings |= vfw_warning::kEntryCount;
      continue;
    }
    if (entry.id >= kVSectionIdCount || entry.type >= kVSectionTypeCount || entry.alloc_size > UINT32_MAX - entry.base_addr) [[unlikely]] {
      return VolcanicFirmwareError::BadLayout;
    }
    layout_[entry_count_++] = entry;
  }
  for (const LayoutEntry& e : layout()) object_sizes_[e.type] += e.alloc_size;
  object_sizes_[0] = 0;
  for (const LayoutEntry& e : layout()) {
    if (e.type == 0) continue;
    if (e.alloc_offset > object_sizes_[e.type] || e.alloc_size > object_sizes_[e.type] - e.alloc_offset) [[unlikely]] return VolcanicFirmwareError::BadLayout;
  }
  if (h.device_info_size > last_block) [[unlikely]] return VolcanicFirmwareError::BadHeader;
  header_ = h;
  warnings_ = warnings;
  processor_ = processor;
  if (!private_data()) [[unlikely]] return VolcanicFirmwareError::NoPrivateData;
  if (object_sizes_[static_cast<uint32_t>(VSectionType::Code)] == 0) [[unlikely]] return VolcanicFirmwareError::NoCode;
  const uint64_t info_start = last_block - h.device_info_size;
  device_info_ = image.subview(info_start, h.device_info_size);
  processor_image_ = image.first(info_start);
  return VolcanicFirmwareError::None;
}

const LayoutEntry* PvrRogueVolcanicFirmwareFile::entry(VSectionId id) const {
  for (const LayoutEntry& e : layout())
    if (e.id == static_cast<uint32_t>(id)) return &e;
  return nullptr;
}

const LayoutEntry* PvrRogueVolcanicFirmwareFile::private_data() const {
  return entry(processor_ == FirmwareProcessor::Meta ? VSectionId::MetaPrivateData : VSectionId::RiscvPrivateData);
}

bool PvrRogueVolcanicFirmwareFile::locate(uint32_t address, uint64_t bytes, VSectionType* type, uint64_t* offset) const {
  if (bytes > uint64_t{UINT32_MAX} + 1 - address) [[unlikely]] return false;
  for (const LayoutEntry& e : layout()) {
    if (e.type == 0 || address < e.base_addr) continue;
    const uint64_t into = address - e.base_addr;
    if (into > e.alloc_size || bytes > e.alloc_size - into) continue;
    if (into == e.alloc_size && bytes != 0) continue;
    *type = static_cast<VSectionType>(e.type);
    *offset = e.alloc_offset + into;
    return true;
  }
  return false;
}

VolcanicFirmwareError volcanic_place_objects(const PvrRogueVolcanicFirmwareFile& file, VolcanicObjectPlacement* out) {
  *out = VolcanicObjectPlacement{};
  const uint64_t code = file.object_size(VSectionType::Code), data = file.object_size(VSectionType::Data), rodata = file.object_size(VSectionType::RoData);
  const uint64_t cc = file.object_size(VSectionType::CorememCode), cd = file.object_size(VSectionType::CorememData);
  if (code > vfwheap::kCodeSize || data > vfwheap::kPrivateDataSize || rodata > vfwheap::kRodataSize) [[unlikely]] return VolcanicFirmwareError::ObjectTooLarge;
  if (cc > vfwheap::kMainSize || cd > vfwheap::kMainSize - cc) [[unlikely]] return VolcanicFirmwareError::ObjectTooLarge;
  out->code = code != 0 ? vfwheap::kCodeBase : 0;
  out->data = data != 0 ? vfwheap::kPrivateDataBase : 0;
  out->rodata = rodata != 0 ? vfwheap::kRodataBase : 0;
  out->coremem_code_bytes = cc;
  out->coremem_data_bytes = cd;
  return VolcanicFirmwareError::None;
}

ByteView VolcanicFirmwareObjects::of(VSectionType type) const {
  switch (type) {
    case VSectionType::Code: return code;
    case VSectionType::Data: return data;
    case VSectionType::RoData: return rodata;
    case VSectionType::CorememCode: return coremem_code;
    case VSectionType::CorememData: return coremem_data;
    case VSectionType::None: break;
  }
  return ByteView();
}

VolcanicFirmwareError load_volcanic_image(const PvrRogueVolcanicFirmwareFile& file, const VolcanicFirmwareObjects& objects, const MetaBootInputs& meta,
                                          uint32_t* config_write_count) {
  const VolcanicTarget target(file, objects);
  if (file.processor() == FirmwareProcessor::RiscV) return from_loader(load_elf_stream(file.processor_image(), target));
  if (file.processor() != FirmwareProcessor::Meta) [[unlikely]] return VolcanicFirmwareError::NoProcessor;
  const LayoutEntry* data_entry = file.private_data();
  if (!data_entry || data_entry->type != static_cast<uint32_t>(VSectionType::Data)) [[unlikely]] return VolcanicFirmwareError::NoPrivateData;
  MetaRegisterWrite config[kMetaMaxConfigWrites];
  uint32_t count = 0;
  FirmwareError e = run_meta_ldr(file.processor_image(), meta.coremem_bytes, target, ArrayView<MetaRegisterWrite>(config), &count);
  if (e != FirmwareError::None) [[unlikely]] return from_loader(e);
  e = write_meta_boot_config(objects.code, *data_entry, meta, ArrayView<const MetaRegisterWrite>(config, count));
  if (e != FirmwareError::None) [[unlikely]] return from_loader(e);
  if (config_write_count) *config_write_count = count;
  return VolcanicFirmwareError::None;
}

VolcanicFirmwareError write_volcanic_riscv_boot_data(const PvrRogueVolcanicFirmwareFile& file, const VolcanicFirmwareObjects& objects,
                                                     const VolcanicRiscvBootInputs& inputs) {
  if (file.processor() != FirmwareProcessor::RiscV) [[unlikely]] return VolcanicFirmwareError::NoProcessor;
  const LayoutEntry* entry = file.private_data();
  if (!entry) [[unlikely]] return VolcanicFirmwareError::NoPrivateData;
  const uint32_t bytes = inputs.trusted_premap_layout ? kVolcanicRiscvBootDataTrustedBytes : kVolcanicRiscvBootDataBytes;
  ByteView space;
  const FirmwareError e = VolcanicTarget(file, objects).resolve(entry->base_addr, bytes, &space);   // RGXRISCVFW_BOOTLDR_CONF_OFFSET 0
  if (e != FirmwareError::None) [[unlikely]] return from_loader(e);
  ByteWriter addresses(space.first(16));
  addresses.le64(inputs.coremem_code_gpu_address);
  addresses.le64(inputs.coremem_data_gpu_address);
  // The 40-byte shape has two unused words at 0x10 (not written); the sizes and flags follow them.
  ByteWriter sizes(space.subview(inputs.trusted_premap_layout ? 0x18 : 0x10, 12));
  sizes.le32(inputs.coremem_code_size);
  sizes.le32(inputs.coremem_data_size);
  sizes.le32(0);   // flags (bit 0 POWER_LOSS not set)
  return addresses.ok() && sizes.ok() ? VolcanicFirmwareError::None : VolcanicFirmwareError::ObjectTooSmall;
}

}  // namespace hardware::pvr_rogue
