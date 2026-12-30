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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGrNetlist.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace E = uapi_err;

namespace {

constexpr const char* kFileNames[kGrFileCount] = {"sw_nonctx.bin", "sw_ctx.bin", "sw_bundle_init.bin", "sw_method_init.bin",
                                                  "fecs_inst.bin", "fecs_data.bin", "gpccs_inst.bin", "gpccs_data.bin"};
constexpr NvTegraGrListKind kListKinds[4] = {NvTegraGrListKind::Registers, NvTegraGrListKind::Context, NvTegraGrListKind::Bundles,
                                             NvTegraGrListKind::Methods};

uint32_t load_le32(ConstByteView bytes, uint64_t offset) {
  ConstByteView w;
  if (!bytes.try_subview(offset, 4, &w)) [[unlikely]] return 0;
  return uint32_t{w[0]} | (uint32_t{w[1]} << 8) | (uint32_t{w[2]} << 16) | (uint32_t{w[3]} << 24);
}

bool register_ok(uint32_t address) { return (address & 3u) == 0 && address < kGrRegisterLimit; }

}  // namespace

uint32_t NvTegraGrList::word(uint64_t offset) const { return load_le32(bytes_, offset); }

int NvTegraGrList::parse(NvTegraGrListKind kind, ConstByteView file) {
  *this = NvTegraGrList();
  const uint32_t entry = kind == NvTegraGrListKind::Context ? kGrAivBytes : kGrAvBytes;
  if (file.size() > kGrNetlistFileMax || file.size() % entry != 0) [[unlikely]] return E::kEinval;
  NvTegraGrList list;
  list.kind_ = kind;
  list.bytes_ = file;
  list.entry_bytes_ = entry;
  list.count_ = static_cast<uint32_t>(file.size() / entry);
  for (uint32_t i = 0; i < list.count_; ++i) {
    const uint64_t at = uint64_t{i} * entry;
    const uint32_t address = list.word(at);
    switch (kind) {
      case NvTegraGrListKind::Registers:
      case NvTegraGrListKind::Context:
        if (!register_ok(address)) [[unlikely]] return E::kEinval;
        break;
      case NvTegraGrListKind::Bundles:
        break;
      case NvTegraGrListKind::Methods: {
        const uint32_t class_id = address & 0xffffu;
        const uint32_t index = address >> 16;   // the method byte offset >> 2
        if (class_id == 0 || index >= kGrMethodIndexLimit) [[unlikely]] return E::kEinval;
        bool known = false;
        for (uint32_t c = 0; c < list.class_count_; ++c) known |= list.classes_[c] == class_id;
        if (!known) {
          if (list.class_count_ == kGrMethodClassesMax) [[unlikely]] return E::kEinval;
          list.classes_[list.class_count_++] = class_id;
        }
        break;
      }
    }
  }
  *this = list;
  return 0;
}

NvTegraGrAv NvTegraGrList::av(uint32_t i) const {
  if (i >= count_ || kind_ == NvTegraGrListKind::Context) [[unlikely]] return {};
  const uint64_t at = uint64_t{i} * entry_bytes_;
  return {word(at), word(at + 4)};
}

NvTegraGrAiv NvTegraGrList::aiv(uint32_t i) const {
  if (i >= count_ || kind_ != NvTegraGrListKind::Context) [[unlikely]] return {};
  const uint64_t at = uint64_t{i} * entry_bytes_;
  return {word(at), word(at + 4), word(at + 8)};
}

NvTegraGrMethod NvTegraGrList::method(uint32_t i) const {
  if (i >= count_ || kind_ != NvTegraGrListKind::Methods) [[unlikely]] return {};
  const uint64_t at = uint64_t{i} * entry_bytes_;
  const uint32_t address = word(at);
  return {address & 0xffffu, (address & 0xffff0000u) >> 14, word(at + 4)};
}

bool nv_tegra_gr_file_name(NvTegraGpuChip chip, NvTegraGrFile file, FixedString<64>* out) {
  if (!out || file >= NvTegraGrFile::Count) [[unlikely]] return false;
  const char* folder = nullptr;
  switch (chip) {
    case NvTegraGpuChip::Gk20a: folder = "nvidia/gk20a/"; break;
    case NvTegraGpuChip::Gm20b: folder = "nvidia/gm20b/gr/"; break;
    case NvTegraGpuChip::Gp10b: folder = "nvidia/gp10b/gr/"; break;
    default: return false;
  }
  out->clear();
  return out->assign(folder) && out->append(kFileNames[static_cast<uint32_t>(file)]);
}

void NvTegraGrNetlist::clear() {
  for (ByteBuffer& file : files_) file.clear();
  for (NvTegraGrList& list : lists_) list = NvTegraGrList();
  loaded_ = false;
}

ConstByteView NvTegraGrNetlist::image(NvTegraGrFile file) const {
  if (!loaded_ || file < NvTegraGrFile::FecsInst || file >= NvTegraGrFile::Count) [[unlikely]] return {};
  return files_[static_cast<uint32_t>(file)].view();
}

int NvTegraGrNetlist::parse_lists() {
  for (uint32_t i = 0; i < 4; ++i) {
    if (const int error = lists_[i].parse(kListKinds[i], files_[i].view()); error != 0) [[unlikely]] {
      missing_ = static_cast<NvTegraGrFile>(i);
      return error;
    }
  }
  return 0;
}

int NvTegraGrNetlist::load(driver::IFirmwareSource& source, NvTegraGpuChip chip, uint32_t with_falcons) {
  clear();
  FixedString<64> name;
  if (!nv_tegra_gr_file_name(chip, NvTegraGrFile::SwNonctx, &name)) [[unlikely]] return E::kEnodev;
  for (uint32_t i = 0; i < kGrFileCount; ++i) {
    const auto file = static_cast<NvTegraGrFile>(i);
    if (i >= 4 && (with_falcons & falcon_bit(file)) == 0) continue;
    if (!nv_tegra_gr_file_name(chip, file, &name) || !source.read(name.view(), files_[i])) [[unlikely]] {
      missing_ = file;
      clear();
      return E::kEnoent;
    }
  }
  if (const int error = parse_lists(); error != 0) [[unlikely]] {
    const NvTegraGrFile stopped = missing_;
    clear();
    missing_ = stopped;
    return error;
  }
  loaded_ = true;
  return 0;
}

int NvTegraGrNetlist::load_from(ArrayView<const ConstByteView> files, uint32_t with_falcons) {
  clear();
  if (files.size() != kGrFileCount) [[unlikely]] return E::kEinval;
  for (uint32_t i = 0; i < kGrFileCount; ++i) {
    const auto file = static_cast<NvTegraGrFile>(i);
    if (i >= 4 && (with_falcons & falcon_bit(file)) == 0) continue;
    if ((i >= 4 && files[i].empty()) || !files_[i].append(files[i])) [[unlikely]] {
      missing_ = file;
      clear();
      return files[i].empty() ? E::kEnoent : E::kEnomem;
    }
  }
  if (const int error = parse_lists(); error != 0) [[unlikely]] {
    const NvTegraGrFile stopped = missing_;
    clear();
    missing_ = stopped;
    return error;
  }
  loaded_ = true;
  return 0;
}

}  // namespace hardware::nv_tegra
