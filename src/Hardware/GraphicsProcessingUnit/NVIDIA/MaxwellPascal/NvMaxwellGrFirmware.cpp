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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrFirmware.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_maxwell {
namespace {

using F = NvMaxwellGrListFile;

bool builtin_lists(const NvMaxwellChip& chip) { return chip.gr == NvMaxwellGr::Gm107; }

bool register_ok(uint32_t address) { return (address & 3u) == 0 && address < kGrListBar0Bytes; }

}  // namespace

const char* nvmaxwell_gr_list_file_name(NvMaxwellGrListFile file) {
  switch (file) {
    case F::SwNonctx: return "gr/sw_nonctx.bin";
    case F::SwCtx: return "gr/sw_ctx.bin";
    case F::SwBundleInit: return "gr/sw_bundle_init.bin";
    case F::SwMethodInit: return "gr/sw_method_init.bin";
  }
  return "";
}

NvMaxwellStatus nvmaxwell_gr_list_path(const NvMaxwellChip& chip, NvMaxwellGrListFile file, FixedString<64>* out) {
  if (!out || chip.name == nullptr || chip.name[0] == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (builtin_lists(chip)) return NvMaxwellStatus::Unsupported;
  out->clear();
  bool ok = out->append(StringView("nvidia/"));
  for (const char* c = chip.name; ok && *c != 0; ++c) {
    const char lower = static_cast<char>(*c | ((*c >= 'A' && *c <= 'Z') ? 0x20 : 0));
    ok = out->push_back(lower);
  }
  ok = ok && out->push_back('/') && out->append(StringView(nvmaxwell_gr_list_file_name(file)));
  if (!ok) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_parse_gr_list(NvMaxwellGrListFile file, ConstByteView bytes, List<NvMaxwellGrListEntry>& out,
                                        NvMaxwellGrListParse* info) {
  out.clear();
  const uint32_t record = nvmaxwell_gr_list_record_bytes(file);
  if (bytes.empty() || bytes.size() % record != 0 || bytes.size() / record > kGrListMaxEntries) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  const uint64_t count = bytes.size() / record;
  if (!out.reserve(count)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  NvMaxwellGrListParse parse;
  parse.records = static_cast<uint32_t>(count);
  ByteReader reader(bytes);
  uint32_t last_class = 0;
  for (uint64_t i = 0; i < count; ++i) {
    NvMaxwellGrListEntry entry{};
    const uint32_t address = reader.le32();
    if (file == F::SwCtx) parse.nonzero_index += reader.le32() != 0;   // 8.1: not used by any driver; ignored
    entry.value = reader.le32();
    entry.count = 1;
    entry.stride = 4;
    entry.klass = 0;
    bool valid = true;
    switch (file) {
      case F::SwNonctx:
      case F::SwCtx:
        valid = register_ok(address);
        entry.address = address;
        break;
      case F::SwBundleInit:
        entry.address = address;
        break;
      case F::SwMethodInit: {
        const uint32_t klass = address & 0xffffu;
        const uint32_t index = address >> 16;
        valid = klass != 0 && index <= kGrListMaxMethodIndex;
        entry.klass = static_cast<uint16_t>(klass);
        entry.address = index << 2;   // 8.1: byte offset = index << 2
        parse.classes += klass != last_class;
        last_class = klass;
        break;
      }
    }
    if (!valid) [[unlikely]] {
      out.clear();
      return NvMaxwellStatus::BadFirmware;
    }
    if (!out.push_back(entry)) [[unlikely]] {   // (room was reserved above)
      out.clear();
      return NvMaxwellStatus::OutOfMemory;
    }
  }
  if (!reader.ok()) [[unlikely]] {   // (the size was checked; a reader failure would be a bug)
    out.clear();
    return NvMaxwellStatus::BadFirmware;
  }
  if (info) *info = parse;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_load_gr_lists(const NvMaxwellChip& chip, driver::IFirmwareSource* source, allocators::IAllocator& allocator,
                                        NvMaxwellGrFirmwareLists& out) {
  out.nonctx.clear();
  out.ctx.clear();
  out.bundles.clear();
  out.methods.clear();
  out.method_classes = 0;
  out.ctx_nonzero_index = 0;
  if (builtin_lists(chip)) return NvMaxwellStatus::Unsupported;
  if (!source) [[unlikely]] return NvMaxwellStatus::NoFirmware;
  struct Item {
    F file;
    List<NvMaxwellGrListEntry>* list;
  };
  const Item items[] = {{F::SwNonctx, &out.nonctx}, {F::SwCtx, &out.ctx}, {F::SwBundleInit, &out.bundles}, {F::SwMethodInit, &out.methods}};
  NvMaxwellStatus status = NvMaxwellStatus::Ok;
  for (const Item& item : items) {
    FixedString<64> path;
    status = nvmaxwell_gr_list_path(chip, item.file, &path);
    if (status != NvMaxwellStatus::Ok) [[unlikely]] break;
    ByteBuffer bytes(allocator);
    if (!source->read(path.view(), bytes)) [[unlikely]] {
      status = NvMaxwellStatus::NoFirmware;
      break;
    }
    NvMaxwellGrListParse parse;
    status = nvmaxwell_parse_gr_list(item.file, bytes.view(), *item.list, &parse);
    if (status != NvMaxwellStatus::Ok) [[unlikely]] break;
    if (item.file == F::SwMethodInit) out.method_classes = parse.classes;
    if (item.file == F::SwCtx) out.ctx_nonzero_index = parse.nonzero_index;
  }
  if (status != NvMaxwellStatus::Ok) [[unlikely]] {
    out.nonctx.clear();
    out.ctx.clear();
    out.bundles.clear();
    out.methods.clear();
    out.method_classes = 0;
    out.ctx_nonzero_index = 0;
  }
  return status;
}

bool nvmaxwell_gr_list_valid(ArrayView<const NvMaxwellGrListEntry> list) {
  for (const NvMaxwellGrListEntry& entry : list) {
    if (entry.count == 0 || (entry.address & 3u) != 0 || (entry.count > 1 && (entry.stride & 3u) != 0)) [[unlikely]] return false;
    const uint64_t last = uint64_t{entry.address} + uint64_t{entry.count - 1u} * entry.stride;
    if (last >= kGrListBar0Bytes) [[unlikely]] return false;
  }
  return true;
}

NvMaxwellStatus nvmaxwell_gr_write_list(driver::IRegisterSpace& bar0, ArrayView<const NvMaxwellGrListEntry> list) {
  if (!nvmaxwell_gr_list_valid(list)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  for (const NvMaxwellGrListEntry& entry : list) {
    for (uint32_t i = 0; i < entry.count; ++i) bar0.write32(entry.address + i * uint32_t{entry.stride}, entry.value);
  }
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
