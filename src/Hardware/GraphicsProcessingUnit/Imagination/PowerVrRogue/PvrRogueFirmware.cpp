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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

constexpr uint32_t kInfoVersion = 3;
constexpr uint32_t kHeaderLength = 48;
constexpr uint32_t kLayoutEntrySize = 24;

// META addresses (section 5 and 8).
constexpr uint32_t kMetaGlobalRangeBit = 0x80000000u;
constexpr uint32_t kMetaCorememCode = 0x80000000u;
constexpr uint32_t kMetaCorememData = 0x82000000u;
constexpr uint32_t kMetaSyscJtagThread = 0x04830030u, kMetaPrivEn = 0x4;
constexpr uint32_t kMetaMmcuSegmentBase = 0x04850000u;   // + n * 0x10 + {0 BASE, 4 LIMIT, 8 OUTA0, 0xC OUTA1}
constexpr uint32_t kMetaMmcuLocalEbctrl = 0x04830600u, kMetaEbctrlValue = (3u << 14) | (3u << 6);
constexpr uint32_t kMetaSyscDcpart = 0x04830200u, kMetaSyscIcpart = 0x04830220u;   // + 8n
constexpr uint32_t kMetaCachedWriteEnable = 1u << 31, kMetaLocalAddrFullCache = 0xF;
constexpr uint32_t kMetaMmcuDcacheCtrl = 0x04830018u, kMetaMmcuIcacheCtrl = 0x04830020u, kMetaCacheHitsEnable = 1;
constexpr uint32_t kMetaLastRegister = 0x040000C0u;

// LDR (section 8, "META LDR stream").
constexpr uint32_t kLdrEnd = 0xFFFFFFFFu;
constexpr uint16_t kLdrComment = 0x10;
enum : uint16_t { kLdrLoadMem = 0, kLdrLoadCore = 1, kLdrLoadMmReg = 2, kLdrStartThreads = 3, kLdrZeroMem = 4, kLdrConfig = 5 };
constexpr uint32_t kLdrConfigWrite = 2;
constexpr uint64_t kLevel1Bytes = 24;

bool in_range(uint32_t address, uint32_t base, uint32_t bytes) { return address >= base && address - base < bytes; }

// The level-2 block at `offset` of the LDR stream: its data bytes (length - 6 of them, from offset 4).
bool level2_data(ConstByteView image, uint32_t offset, ConstByteView* data) {
  ByteReader in(image);
  if (!in.seek(offset)) [[unlikely]] return false;
  (void)in.le16();                       // tag
  const uint16_t length = in.le16();
  if (!in.ok() || length < 6) [[unlikely]] return false;
  *data = in.take(length - 6u);
  return in.ok();
}

void put_pair(ByteWriter& out, uint32_t reg, uint32_t value) {
  out.le32(reg);
  out.le32(value);
}

}  // namespace

const char* firmware_error_name(FirmwareError error) {
  switch (error) {
    case FirmwareError::None: return "ok";
    case FirmwareError::BadSize: return "firmware size not a multiple of 4 KiB";
    case FirmwareError::BadHeader: return "bad firmware header";
    case FirmwareError::WrongBvnc: return "firmware built for another core";
    case FirmwareError::NotOpenSource: return "firmware not open-source build";
    case FirmwareError::BadVersion: return "unsupported firmware major version";
    case FirmwareError::BadDeviceInfo: return "bad device information block";
    case FirmwareError::NoProcessor: return "no firmware processor";
    case FirmwareError::BadLayout: return "bad firmware layout table";
    case FirmwareError::NoPrivateData: return "no private-data layout entry";
    case FirmwareError::BadImage: return "bad firmware processor image";
    case FirmwareError::AddressOutside: return "firmware load outside the layout";
    case FirmwareError::ObjectTooSmall: return "firmware object too small";
  }
  return "?";
}

FirmwareError PvrRogueFirmwareFile::open(ConstByteView image, const Bvnc& hardware) {
  *this = PvrRogueFirmwareFile();
  if (image.size() < kFirmwareBlock || image.size() % kFirmwareBlock != 0) [[unlikely]] return FirmwareError::BadSize;
  const uint64_t last_block = image.size() - kFirmwareBlock;
  ByteReader in(image.subview(last_block));
  FirmwareHeader h;
  h.info_version = in.le32();
  h.header_len = in.le32();
  h.layout_entry_num = in.le32();
  h.layout_entry_size = in.le32();
  h.bvnc = in.le64();
  h.fw_page_size = in.le32();
  h.flags = in.le32();
  h.version_major = in.le16();
  h.version_minor = in.le16();
  h.version_build = in.le32();
  h.device_info_size = in.le32();
  (void)in.le32();   // padding
  if (!in.ok()) [[unlikely]] return FirmwareError::BadHeader;
  if (h.info_version != kInfoVersion || h.header_len != kHeaderLength || h.layout_entry_size != kLayoutEntrySize || h.layout_entry_num > kMaxLayoutEntries)
      [[unlikely]] {
    return FirmwareError::BadHeader;
  }
  if (h.bvnc != hardware.packed()) [[unlikely]] return FirmwareError::WrongBvnc;
  if ((h.flags & kFirmwareFlagOpenSource) == 0) [[unlikely]] return FirmwareError::NotOpenSource;
  if (h.version_major != 1) [[unlikely]] return FirmwareError::BadVersion;

  // The layout table at header_len in the same block.
  if (!in.seek(h.header_len)) [[unlikely]] return FirmwareError::BadHeader;
  for (uint32_t i = 0; i < h.layout_entry_num; ++i) {
    LayoutEntry& e = layout_[i];
    e.id = in.le32();
    e.type = in.le32();
    e.base_addr = in.le32();
    e.max_size = in.le32();
    e.alloc_size = in.le32();
    e.alloc_offset = in.le32();
  }
  if (!in.ok()) [[unlikely]] return FirmwareError::BadHeader;
  header_ = h;

  for (uint32_t i = 0; i < h.layout_entry_num; ++i) {
    const LayoutEntry& e = layout_[i];
    // base_addr < base_addr + alloc_size in 32-bit addresses: not empty, no wrap.
    if (e.type >= kSectionTypeCount || e.id >= kSectionIdCount || e.alloc_size == 0 || e.alloc_size > UINT32_MAX - e.base_addr) [[unlikely]] {
      return FirmwareError::BadLayout;
    }
    object_sizes_[e.type] += e.alloc_size;
  }
  object_sizes_[0] = 0;   // entries of type "none" get no object
  // Every entry must lie inside its object, or a load into it would leave the allocation.
  for (uint32_t i = 0; i < h.layout_entry_num; ++i) {
    const LayoutEntry& e = layout_[i];
    if (e.type == 0) continue;
    if (e.alloc_offset > object_sizes_[e.type] || e.alloc_size > object_sizes_[e.type] - e.alloc_offset) [[unlikely]] return FirmwareError::BadLayout;
  }

  // The device-information block right before the last block.
  if (h.device_info_size > last_block) [[unlikely]] return FirmwareError::BadDeviceInfo;
  const uint64_t info_start = last_block - h.device_info_size;
  if (parse_device_info(image.subview(info_start, h.device_info_size), device_info_) != DeviceInfoError::None) [[unlikely]] {
    return FirmwareError::BadDeviceInfo;
  }
  processor_ = device_info_.processor();
  if (processor_ == FirmwareProcessor::None) [[unlikely]] return FirmwareError::NoProcessor;
  const SectionId private_data = processor_ == FirmwareProcessor::Meta   ? SectionId::MetaPrivateData
                                 : processor_ == FirmwareProcessor::Mips ? SectionId::MipsPrivateData
                                                                         : SectionId::RiscvPrivateData;
  if (!entry(private_data)) [[unlikely]] return FirmwareError::NoPrivateData;
  image_ = image;
  processor_image_ = image.first(info_start);
  return FirmwareError::None;
}

const LayoutEntry* PvrRogueFirmwareFile::entry(SectionId id) const {
  for (const LayoutEntry& e : layout())
    if (e.id == static_cast<uint32_t>(id)) return &e;
  return nullptr;
}

const LayoutEntry* PvrRogueFirmwareFile::first_of_type(SectionType type) const {
  for (const LayoutEntry& e : layout())
    if (e.type == static_cast<uint32_t>(type)) return &e;
  return nullptr;
}

bool PvrRogueFirmwareFile::locate(uint32_t address, uint64_t bytes, SectionType* type, uint64_t* offset) const {
  if (bytes > uint64_t{UINT32_MAX} + 1 - address) [[unlikely]] return false;   // wraps the 32-bit address space
  for (const LayoutEntry& e : layout()) {
    if (e.type == 0 || address < e.base_addr) continue;
    const uint64_t into = address - e.base_addr;
    if (into >= e.alloc_size) continue;
    if (bytes > e.alloc_size - into) [[unlikely]] return false;   // crosses the end of the entry
    *type = static_cast<SectionType>(e.type);
    *offset = e.alloc_offset + into;
    return true;
  }
  return false;
}

ByteView FirmwareObjects::of(SectionType type) const {
  switch (type) {
    case SectionType::Code: return code;
    case SectionType::Data: return data;
    case SectionType::CorememCode: return coremem_code;
    case SectionType::CorememData: return coremem_data;
    case SectionType::None: break;
  }
  return ByteView();
}

namespace {

// The object bytes for [address, address + bytes), or false.
FirmwareError target(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects, uint32_t address, uint64_t bytes, ByteView* out) {
  SectionType type;
  uint64_t offset;
  if (!file.locate(address, bytes, &type, &offset)) [[unlikely]] return FirmwareError::AddressOutside;
  const ByteView object = objects.of(type);
  if (!object.try_subview(offset, bytes, out)) [[unlikely]] return FirmwareError::ObjectTooSmall;
  return FirmwareError::None;
}

// The Rogue layout table and its four objects as a load target.
class RogueTarget final : public FirmwareImageTarget {
 public:
  RogueTarget(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects) : file_(file), objects_(objects) {}
  FirmwareError resolve(uint32_t address, uint64_t bytes, ByteView* out) const override { return target(file_, objects_, address, bytes, out); }

 private:
  const PvrRogueFirmwareFile& file_;
  const FirmwareObjects& objects_;
};

}  // namespace

FirmwareError load_elf_image(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects) {
  return load_elf_stream(file.processor_image(), RogueTarget(file, objects));
}

FirmwareError load_elf_stream(ConstByteView image, const FirmwareImageTarget& load_target) {
  ByteReader in(image);
  const uint32_t magic = in.be32();
  const uint8_t elf_class = in.u8();
  const uint8_t elf_data = in.u8();
  if (!in.ok() || magic != 0x7F454C46u || elf_class != 1 || elf_data != 1) [[unlikely]] return FirmwareError::BadImage;
  if (!in.seek(28)) [[unlikely]] return FirmwareError::BadImage;
  const uint32_t phoff = in.le32();
  if (!in.seek(42)) [[unlikely]] return FirmwareError::BadImage;
  const uint16_t phentsize = in.le16();
  const uint16_t phnum = in.le16();
  if (!in.ok() || (phnum != 0 && phentsize < 32)) [[unlikely]] return FirmwareError::BadImage;
  for (uint32_t i = 0; i < phnum; ++i) {
    const uint64_t at = uint64_t{phoff} + uint64_t{i} * phentsize;
    ByteReader ph(image);
    if (!ph.seek(at)) [[unlikely]] return FirmwareError::BadImage;
    const uint32_t p_type = ph.le32();
    const uint32_t p_offset = ph.le32();
    const uint32_t p_vaddr = ph.le32();
    (void)ph.le32();   // p_paddr
    const uint32_t p_filesz = ph.le32();
    const uint32_t p_memsz = ph.le32();
    if (!ph.ok()) [[unlikely]] return FirmwareError::BadImage;
    if (p_type != 1) continue;   // PT_LOAD only
    if (p_filesz > p_memsz) [[unlikely]] return FirmwareError::BadImage;
    if (p_memsz == 0) continue;
    ConstByteView source;
    if (!image.try_subview(p_offset, p_filesz, &source)) [[unlikely]] return FirmwareError::BadImage;
    ByteView destination;
    const FirmwareError error = load_target.resolve(p_vaddr, p_memsz, &destination);
    if (error != FirmwareError::None) [[unlikely]] return error;
    destination.first(p_filesz).copy_from(source);
    destination.subview(p_filesz).fill(0);
  }
  return FirmwareError::None;
}

FirmwareError load_meta_image(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects, const MetaBootInputs& inputs, uint32_t* config_write_count) {
  const LayoutEntry* data_entry = file.first_of_type(SectionType::Data);
  if (!data_entry) [[unlikely]] return FirmwareError::BadLayout;
  MetaRegisterWrite config[kMetaMaxConfigWrites];
  uint32_t config_count = 0;
  FirmwareError error = run_meta_ldr(file.processor_image(), inputs.coremem_bytes, RogueTarget(file, objects), ArrayView<MetaRegisterWrite>(config), &config_count);
  if (error != FirmwareError::None) [[unlikely]] return error;
  error = write_meta_boot_config(objects.code, *data_entry, inputs, ArrayView<const MetaRegisterWrite>(config, config_count));
  if (error != FirmwareError::None) [[unlikely]] return error;
  if (config_write_count) *config_write_count = config_count;
  return FirmwareError::None;
}

FirmwareError run_meta_ldr(ConstByteView image, uint32_t coremem_bytes, const FirmwareImageTarget& load_target, ArrayView<MetaRegisterWrite> config,
                           uint32_t* config_count_out) {
  uint32_t config_count = 0;
  *config_count_out = 0;

  ByteReader header(image);
  header.skip(8);                        // dev_id, sl_code
  uint32_t block = header.le32();        // sl_data: the first level-1 block
  if (!header.ok()) [[unlikely]] return FirmwareError::BadImage;
  // Each block is at least 24 bytes and must lie in the file, so a stream that is not a loop has at most size / 24 blocks.
  uint64_t blocks_left = image.size() / kLevel1Bytes + 1;
  while (block != kLdrEnd) {
    if (blocks_left-- == 0) [[unlikely]] return FirmwareError::BadImage;   // the chain loops
    ByteReader in(image);
    if (!in.seek(block)) [[unlikely]] return FirmwareError::BadImage;
    const uint16_t cmd = in.le16();
    (void)in.le16();   // length
    const uint32_t next = in.le32();
    uint32_t cmd_data[4];
    for (uint32_t& word : cmd_data) word = in.le32();
    if (!in.ok()) [[unlikely]] return FirmwareError::BadImage;
    block = next;
    if (cmd & kLdrComment) continue;
    switch (cmd & 0xF) {
      case kLdrLoadMem: {
        ConstByteView bytes;
        if (!level2_data(image, cmd_data[1], &bytes)) [[unlikely]] return FirmwareError::BadImage;
        uint32_t address = cmd_data[0];
        if (!in_range(address, kMetaCorememCode, coremem_bytes) && !in_range(address, kMetaCorememData, coremem_bytes)) address &= ~kMetaGlobalRangeBit;
        ByteView destination;
        const FirmwareError error = load_target.resolve(address, bytes.size(), &destination);
        if (error != FirmwareError::None) [[unlikely]] return error;
        destination.copy_from(bytes);
        break;
      }
      case kLdrZeroMem: {
        uint32_t address = cmd_data[0];
        if (in_range(address, kMetaCorememData, coremem_bytes)) break;   // coremem data is skipped
        if (!in_range(address, kMetaCorememCode, coremem_bytes)) address &= ~kMetaGlobalRangeBit;
        ByteView destination;
        const FirmwareError error = load_target.resolve(address, cmd_data[1], &destination);
        if (error != FirmwareError::None) [[unlikely]] return error;
        destination.fill(0);
        break;
      }
      case kLdrConfig: {
        ConstByteView list;
        if (!level2_data(image, cmd_data[0], &list) || list.size() % 12 != 0) [[unlikely]] return FirmwareError::BadImage;
        ByteReader entries(list);
        while (!entries.at_end()) {
          const uint32_t type = entries.le32();
          const uint32_t reg = entries.le32();
          const uint32_t value = entries.le32();
          // Only WRITE: PAUSE, READ, MEMSET and MEMCHECK are rejected (as both reference loaders do).
          if (!entries.ok() || type != kLdrConfigWrite || config_count == config.size()) [[unlikely]] return FirmwareError::BadImage;
          config[config_count++] = {reg, value};
        }
        break;
      }
      case kLdrStartThreads: break;
      case kLdrLoadCore:
      case kLdrLoadMmReg:
      default: return FirmwareError::BadImage;
    }
  }
  *config_count_out = config_count;
  return FirmwareError::None;
}

FirmwareError write_meta_boot_config(ByteView code, const LayoutEntry& data_entry_ref, const MetaBootInputs& inputs, ArrayView<const MetaRegisterWrite> config) {
  const LayoutEntry* data_entry = &data_entry_ref;
  // The boot-configuration list at byte 512 of the code object, written after the stream so that no LOADMEM can overwrite it.
  ByteView list_space;
  if (!code.try_subview(kMetaBootConfigOffset, code.size() > kMetaBootConfigOffset ? code.size() - kMetaBootConfigOffset : 0, &list_space)) [[unlikely]] {
    return FirmwareError::ObjectTooSmall;
  }
  ByteWriter out(list_space);
  put_pair(out, kMetaSyscJtagThread, kMetaPrivEn);
  // Segment 1 maps the data section: MMU context 0, data master 7.
  const uint64_t segment_out = (inputs.data_gpu_address + data_entry->alloc_offset) | (uint64_t{0 & 0xF} << 44) | (uint64_t{7 & 0xF} << 40);
  const uint32_t segment = kMetaMmcuSegmentBase + 1 * 0x10;
  put_pair(out, segment + 0x0, data_entry->base_addr | 0xF00 | 0x2);
  put_pair(out, segment + 0x4, (data_entry->alloc_size > 0x1000 ? data_entry->alloc_size : 0x1000) - 1);
  put_pair(out, segment + 0x8, static_cast<uint32_t>(segment_out));
  put_pair(out, segment + 0xC, static_cast<uint32_t>(segment_out >> 32));
  for (const MetaRegisterWrite& w : config) put_pair(out, w.reg, w.value);
  put_pair(out, kMetaMmcuLocalEbctrl, kMetaEbctrlValue);
  for (uint32_t thread = 0; thread < 4; ++thread) put_pair(out, kMetaSyscDcpart + 8 * thread, kMetaCachedWriteEnable | (thread == 0 ? kMetaLocalAddrFullCache : 0));
  put_pair(out, kMetaMmcuDcacheCtrl, kMetaCacheHitsEnable);
  for (uint32_t thread = 0; thread < 4; ++thread) put_pair(out, kMetaSyscIcpart + 8 * thread, thread == 0 ? kMetaLocalAddrFullCache : 0);
  put_pair(out, kMetaMmcuIcacheCtrl, kMetaCacheHitsEnable);
  put_pair(out, kMetaLastRegister, 0);
  put_pair(out, 0, 0);   // end of the register list
  if (inputs.coremem_code_fw_address != 0 && inputs.coremem_code_size != 0) put_pair(out, inputs.coremem_code_fw_address, inputs.coremem_code_size);
  else put_pair(out, 0, 0);
  put_pair(out, 0, 0);
  if (!out.ok()) [[unlikely]] return FirmwareError::ObjectTooSmall;
  return FirmwareError::None;
}

FirmwareError write_riscv_boot_data(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects, const RiscvBootInputs& inputs) {
  const LayoutEntry* entry = file.entry(SectionId::RiscvPrivateData);
  if (!entry) [[unlikely]] return FirmwareError::NoPrivateData;
  ByteView space;
  const FirmwareError error = target(file, objects, entry->base_addr, 0x28, &space);
  if (error != FirmwareError::None) [[unlikely]] return error;
  ByteWriter out(space);
  out.le64(inputs.coremem_code_gpu_address);
  out.le64(inputs.coremem_data_gpu_address);
  out.le32(inputs.coremem_code_fw_address);
  out.le32(inputs.coremem_data_fw_address);
  out.le32(inputs.coremem_code_size);
  out.le32(inputs.coremem_data_size);
  out.le32(0);   // flags
  out.le32(0);   // reserved
  return out.ok() ? FirmwareError::None : FirmwareError::ObjectTooSmall;
}

FirmwareError write_mips_boot_data(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects, const MipsBootInputs& inputs) {
  const LayoutEntry* boot = file.entry(SectionId::MipsBootData);
  const LayoutEntry* stack = file.entry(SectionId::MipsStack);
  if (!boot || !stack || stack->type != static_cast<uint32_t>(SectionType::Data)) [[unlikely]] return FirmwareError::BadLayout;
  SectionType stack_type;
  uint64_t stack_offset;
  if (!file.locate(stack->base_addr, stack->alloc_size, &stack_type, &stack_offset)) [[unlikely]] return FirmwareError::BadLayout;
  ByteView space;
  const FirmwareError error = target(file, objects, boot->base_addr, 64, &space);
  if (error != FirmwareError::None) [[unlikely]] return error;
  ByteWriter out(space);
  out.le64(inputs.data_physical + stack_offset);
  out.le64(inputs.register_physical);
  for (uint64_t page : inputs.page_table_physical) out.le64(page);
  out.le32(12);   // pt_log2_page_size
  out.le32(4);    // pt_num_pages
  out.le32(0);
  out.le32(0);
  return out.ok() ? FirmwareError::None : FirmwareError::ObjectTooSmall;
}

}  // namespace hardware::pvr_rogue
