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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_turing {

namespace {

using S = NvTuringFirmwareStatus;
using R = NvTuringFirmwareRole;
using F = NvTuringFamily;

constexpr uint32_t kBar0Bytes = 0x1000000;      // registers lie in BAR0's 16 MiB (4.1)
constexpr uint32_t kMethodIndexLimit = 0x1000;  // the method-default port's 12-bit index field

// One file of a role under nvidia/<chip>/.
struct FileSpec {
  R role;
  const char* path;   // relative to nvidia/<chip>/, without the version suffix
  bool versioned;     // "-<version>.bin" follows the path (GSP-RM files), else ".bin"
  bool optional;
};

constexpr FileSpec kBooterSet[] = {
    {R::GspBooterLoad, "gsp/booter_load", true, false},
    {R::GspBooterUnload, "gsp/booter_unload", true, false},
    {R::GspBootloader, "gsp/bootloader", true, false},
    {R::GspImage, "gsp/gsp", true, false},
};
constexpr FileSpec kFmcSet[] = {
    {R::GspFmc, "gsp/fmc", true, false},
    {R::GspBootloader, "gsp/bootloader", true, false},
    {R::GspImage, "gsp/gsp", true, false},
};
// TU10x, TU11x without GSP-RM (8): secure boot, graphics, scrubber (the scrubber is added separately: not on TU117).
constexpr FileSpec kTuringNonGsp[] = {
    {R::Sec2Desc, "sec2/desc", false, false},
    {R::Sec2Image, "sec2/image", false, false},
    {R::Sec2Sig, "sec2/sig", false, false},
    {R::AcrBootloader, "acr/bl", false, false},
    {R::AcrAhesasc, "acr/ucode_ahesasc", false, false},
    {R::AcrAsb, "acr/ucode_asb", false, false},
    {R::AcrUnloadBootloader, "acr/unload_bl", false, false},
    {R::AcrUnload, "acr/ucode_unload", false, false},
    {R::FecsBootloader, "gr/fecs_bl", false, false},
    {R::FecsInst, "gr/fecs_inst", false, false},
    {R::FecsData, "gr/fecs_data", false, false},
    {R::FecsSig, "gr/fecs_sig", false, false},
    {R::GpccsBootloader, "gr/gpccs_bl", false, false},
    {R::GpccsInst, "gr/gpccs_inst", false, false},
    {R::GpccsData, "gr/gpccs_data", false, false},
    {R::GpccsSig, "gr/gpccs_sig", false, false},
    {R::SwCtx, "gr/sw_ctx", false, false},
    {R::SwNonctx, "gr/sw_nonctx", false, false},
    {R::SwBundleInit, "gr/sw_bundle_init", false, false},
    {R::SwMethodInit, "gr/sw_method_init", false, false},
    {R::SwVeidBundleInit, "gr/sw_veid_bundle_init", false, false},
};
// GA102 to GA107 without GSP-RM (8).
constexpr FileSpec kGa10xNonGsp[] = {
    {R::Sec2Desc, "sec2/desc", false, false},
    {R::Sec2Image, "sec2/image", false, false},
    {R::Sec2Sig, "sec2/sig", false, false},
    {R::Sec2HsBootloaderSig, "sec2/hs_bl_sig", false, false},
    {R::AcrAhesasc, "acr/ucode_ahesasc", false, false},
    {R::AcrAsb, "acr/ucode_asb", false, false},
    {R::AcrUnload, "acr/ucode_unload", false, false},
    {R::FecsBootloader, "gr/fecs_bl", false, false},
    {R::FecsSig, "gr/fecs_sig", false, false},
    {R::GpccsBootloader, "gr/gpccs_bl", false, false},
    {R::GpccsSig, "gr/gpccs_sig", false, false},
    {R::NetImage, "gr/NET_img", false, false},
};
constexpr FileSpec kScrubber = {R::Scrubber, "nvdec/scrubber", false, true};

// "nvidia/<chip in lower case>/" into `out`.
bool chip_prefix(const NvTuringChip& chip, FixedString<64>* out) {
  out->clear();
  if (!out->append("nvidia/")) [[unlikely]] return false;
  for (const char* p = chip.name; *p != '\0'; ++p) {
    const char c = *p;
    const char lower = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    if (!out->push_back(lower)) [[unlikely]] return false;
  }
  return out->push_back('/');
}

bool add(NvTuringFirmwareList* list, const NvTuringChip& chip, const FileSpec& spec, StringView version) {
  if (list->count >= NvTuringFirmwareList::kMaxFiles) [[unlikely]] return false;
  NvTuringFirmwareFile& file = list->files[list->count];
  if (!chip_prefix(chip, &file.name) || !file.name.append(spec.path)) [[unlikely]] return false;
  if (spec.versioned && (!file.name.push_back('-') || !file.name.append(version))) [[unlikely]] return false;
  if (!file.name.append(".bin")) [[unlikely]] return false;
  file.role = spec.role;
  file.optional = spec.optional;
  ++list->count;
  return true;
}

template <uint64_t N>
bool add_all(NvTuringFirmwareList* list, const NvTuringChip& chip, const FileSpec (&specs)[N], StringView version) {
  for (const FileSpec& spec : specs) {
    if (!add(list, chip, spec, version)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

const char* nv_turing_firmware_status_name(NvTuringFirmwareStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Missing: return "missing";
    case S::BadImage: return "malformed";
    case S::Unsupported: return "not for this chip";
    case S::OutOfMemory: return "out of memory";
  }
  return "?";
}

const char* nv_turing_firmware_role_name(NvTuringFirmwareRole role) {
  switch (role) {
    case R::GspBooterLoad: return "booter_load";
    case R::GspBooterUnload: return "booter_unload";
    case R::GspBootloader: return "bootloader";
    case R::GspImage: return "gsp";
    case R::GspFmc: return "fmc";
    case R::Sec2Desc: return "sec2 desc";
    case R::Sec2Image: return "sec2 image";
    case R::Sec2Sig: return "sec2 sig";
    case R::Sec2HsBootloaderSig: return "sec2 hs_bl_sig";
    case R::AcrBootloader: return "acr bl";
    case R::AcrAhesasc: return "acr ucode_ahesasc";
    case R::AcrAsb: return "acr ucode_asb";
    case R::AcrUnloadBootloader: return "acr unload_bl";
    case R::AcrUnload: return "acr ucode_unload";
    case R::FecsBootloader: return "fecs_bl";
    case R::FecsInst: return "fecs_inst";
    case R::FecsData: return "fecs_data";
    case R::FecsSig: return "fecs_sig";
    case R::GpccsBootloader: return "gpccs_bl";
    case R::GpccsInst: return "gpccs_inst";
    case R::GpccsData: return "gpccs_data";
    case R::GpccsSig: return "gpccs_sig";
    case R::SwCtx: return "sw_ctx";
    case R::SwNonctx: return "sw_nonctx";
    case R::SwBundleInit: return "sw_bundle_init";
    case R::SwMethodInit: return "sw_method_init";
    case R::SwVeidBundleInit: return "sw_veid_bundle_init";
    case R::NetImage: return "NET_img";
    case R::Scrubber: return "scrubber";
  }
  return "?";
}

const NvTuringFirmwareFile* NvTuringFirmwareList::find(NvTuringFirmwareRole role) const {
  for (uint32_t i = 0; i < count && i < kMaxFiles; ++i) {
    if (files[i].role == role) return &files[i];
  }
  return nullptr;
}

StringView nv_turing_gsp_version_name(nv_gsp::NvGspVersion version) {
  return version == nv_gsp::NvGspVersion::R535 ? StringView("535.113.01") : StringView("570.144");
}

NvTuringFirmwareStatus nv_turing_firmware_files(const NvTuringChip& chip, NvTuringFirmwarePath path, nv_gsp::NvGspVersion version,
                                                NvTuringFirmwareList* out) {
  if (out == nullptr) [[unlikely]] return S::Unsupported;
  out->count = 0;
  const StringView v = nv_turing_gsp_version_name(version);
  if (path == NvTuringFirmwarePath::Gsp) {
    if (chip.fsp_boot) {
      if (version != nv_gsp::NvGspVersion::R570) [[unlikely]] return S::Unsupported;   // 8: Hopper and Blackwell have 570.144 only
      return add_all(out, chip, kFmcSet, v) ? S::Ok : S::OutOfMemory;
    }
    return add_all(out, chip, kBooterSet, v) ? S::Ok : S::OutOfMemory;
  }
  if (!chip.non_gsp_path) [[unlikely]] return S::Unsupported;
  const bool ga10x = chip.family == F::Ga10x;
  if (!(ga10x ? add_all(out, chip, kGa10xNonGsp, v) : add_all(out, chip, kTuringNonGsp, v))) [[unlikely]] return S::OutOfMemory;
  // 8: the scrubber exists for TU102, TU104, TU106, TU116 and every GA10x; not for TU117.
  if (chip.chipset != 0x167 && !add(out, chip, kScrubber, v)) [[unlikely]] return S::OutOfMemory;
  return S::Ok;
}

// ---- register lists ----

uint32_t nv_turing_list_entry_bytes(NvTuringListLayout layout) {
  return layout == NvTuringListLayout::AddressValue ? 8u : 12u;
}

NvTuringFirmwareStatus NvTuringRegisterList::parse(ConstByteView bytes, NvTuringListLayout layout, NvTuringListUse use, NvTuringRegisterList* out) {
  if (out == nullptr) [[unlikely]] return S::BadImage;
  *out = NvTuringRegisterList{};
  const uint32_t entry = nv_turing_list_entry_bytes(layout);
  if (bytes.size() % entry != 0 || bytes.size() / entry > UINT32_MAX) [[unlikely]] return S::BadImage;
  NvTuringRegisterList list;
  list.bytes_ = bytes;
  list.layout_ = layout;
  list.use_ = use;
  list.count_ = static_cast<uint32_t>(bytes.size() / entry);
  for (uint32_t i = 0; i < list.count_; ++i) {
    const NvTuringListEntry e = list.at(i);
    switch (use) {
      case NvTuringListUse::Registers:
        if ((e.address & 3) != 0 || e.address >= kBar0Bytes) [[unlikely]] return S::BadImage;
        break;
      case NvTuringListUse::Methods:
        if ((e.address & 0xffff) == 0 || (e.address >> 16) >= kMethodIndexLimit) [[unlikely]] return S::BadImage;
        break;
      case NvTuringListUse::Bundles:
        break;
    }
  }
  *out = list;
  return S::Ok;
}

NvTuringListEntry NvTuringRegisterList::at(uint32_t i) const {
  NvTuringListEntry e;
  if (i >= count_) [[unlikely]] return e;
  const uint32_t entry = nv_turing_list_entry_bytes(layout_);
  ByteReader reader(bytes_.subview(uint64_t{i} * entry, entry));
  e.address = reader.le32();
  switch (layout_) {
    case NvTuringListLayout::AddressValue: e.value = reader.le32(); break;
    case NvTuringListLayout::AddressIndexValue:
      e.index = reader.le32();
      e.value = reader.le32();
      break;
    case NvTuringListLayout::AddressValue64: {
      const uint64_t hi = reader.le32();
      const uint64_t lo = reader.le32();
      e.value = (hi << 32) | lo;
      break;
    }
  }
  return e;
}

// ---- NET_img.bin ----

NvTuringFirmwareStatus NvTuringNetImage::parse(ConstByteView file) {
  count_ = 0;
  version_ = 0;
  ByteReader header(file);
  const uint32_t version = header.le32();
  const uint32_t count = header.le32();
  if (!header.ok() || count > kMaxRegions) [[unlikely]] return S::BadImage;
  Region regions[kMaxRegions] = {};
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t id = header.le32();
    const uint32_t size = header.le32();
    const uint32_t offset = header.le32();
    if (!header.ok()) [[unlikely]] return S::BadImage;
    ConstByteView bytes;
    if (!driver::firmware_slice(file, offset, size, &bytes)) [[unlikely]] return S::BadImage;
    for (uint32_t j = 0; j < i; ++j) {
      if (regions[j].id == id) [[unlikely]] return S::BadImage;
    }
    regions[i] = Region{id, bytes};
  }
  for (uint32_t i = 0; i < count; ++i) regions_[i] = regions[i];
  count_ = count;
  version_ = version;
  return S::Ok;
}

bool NvTuringNetImage::region(uint32_t id, ConstByteView* out) const {
  for (uint32_t i = 0; i < count_; ++i) {
    if (regions_[i].id == id) {
      *out = regions_[i].bytes;
      return true;
    }
  }
  return false;
}

// ---- the graphics set ----

NvTuringGrFirmware::NvTuringGrFirmware(allocators::IAllocator& allocator)
    : files_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator)} {}

void NvTuringGrFirmware::release() {
  for (ByteBuffer& file : files_) file.clear();
  for (NvTuringRegisterList& list : nonctx_) list = NvTuringRegisterList{};
  nonctx_count_ = 0;
  ctx_ = bundles_ = methods_ = veid_ = bundles64_ = NvTuringRegisterList{};
  fecs_code_ = fecs_data_ = gpccs_code_ = gpccs_data_ = ConstByteView();
  loaded_ = false;
}

NvTuringFirmwareStatus NvTuringGrFirmware::parse_turing(uint32_t* failed) {
  using L = NvTuringListLayout;
  using U = NvTuringListUse;
  struct ListFile {
    L layout;
    U use;
    NvTuringRegisterList* out;
  };
  const ListFile lists[5] = {
      {L::AddressValue, U::Registers, &nonctx_[0]},   // sw_nonctx
      {L::AddressIndexValue, U::Registers, &ctx_},    // sw_ctx
      {L::AddressValue, U::Bundles, &bundles_},       // sw_bundle_init
      {L::AddressValue, U::Methods, &methods_},       // sw_method_init
      {L::AddressValue, U::Bundles, &veid_},          // sw_veid_bundle_init
  };
  for (uint32_t i = 0; i < 5; ++i) {
    const NvTuringFirmwareStatus s = NvTuringRegisterList::parse(files_[i].view(), lists[i].layout, lists[i].use, lists[i].out);
    if (s != S::Ok) [[unlikely]] {
      if (failed) *failed = i;
      return s;
    }
  }
  nonctx_count_ = 1;
  return S::Ok;
}

NvTuringFirmwareStatus NvTuringGrFirmware::parse_net_image() {
  using L = NvTuringListLayout;
  using U = NvTuringListUse;
  NvTuringNetImage image;
  const NvTuringFirmwareStatus header = image.parse(files_[0].view());
  if (header != S::Ok) [[unlikely]] return header;
  ConstByteView region;
  // FECS and GPCCS images (regions 0 to 3).
  if (!image.region(kNvTuringNetFecsData, &fecs_data_) || !image.region(kNvTuringNetFecsCode, &fecs_code_) ||
      !image.region(kNvTuringNetGpccsData, &gpccs_data_) || !image.region(kNvTuringNetGpccsCode, &gpccs_code_)) [[unlikely]] {
    return S::BadImage;
  }
  struct ListRegion {
    uint32_t id;
    L layout;
    U use;
    NvTuringRegisterList* out;
  };
  const ListRegion lists[] = {
      {kNvTuringNetBundleInit, L::AddressValue, U::Bundles, &bundles_},
      {kNvTuringNetCtx, L::AddressIndexValue, U::Registers, &ctx_},
      {kNvTuringNetMethodInit, L::AddressValue, U::Methods, &methods_},
      {kNvTuringNetVeidBundleInit, L::AddressValue, U::Bundles, &veid_},
      {kNvTuringNetBundle64, L::AddressValue64, U::Bundles, &bundles64_},
      {kNvTuringNetNonCtxFirst + 0, L::AddressValue, U::Registers, &nonctx_[0]},
      {kNvTuringNetNonCtxFirst + 1, L::AddressValue, U::Registers, &nonctx_[1]},
      {kNvTuringNetNonCtxFirst + 2, L::AddressValue, U::Registers, &nonctx_[2]},
      {kNvTuringNetNonCtxFirst + 3, L::AddressValue, U::Registers, &nonctx_[3]},
  };
  for (const ListRegion& list : lists) {
    if (!image.region(list.id, &region)) [[unlikely]] return S::BadImage;
    const NvTuringFirmwareStatus s = NvTuringRegisterList::parse(region, list.layout, list.use, list.out);
    if (s != S::Ok) [[unlikely]] return s;
  }
  nonctx_count_ = 4;
  return S::Ok;
}

NvTuringFirmwareStatus NvTuringGrFirmware::load_turing(ConstByteView nonctx, ConstByteView ctx, ConstByteView bundle, ConstByteView method,
                                                       ConstByteView veid) {
  release();
  const ConstByteView parts[5] = {nonctx, ctx, bundle, method, veid};
  for (uint32_t i = 0; i < 5; ++i) {
    if (!files_[i].append(parts[i])) [[unlikely]] {
      release();
      return S::OutOfMemory;
    }
  }
  const NvTuringFirmwareStatus s = parse_turing(nullptr);
  if (s != S::Ok) [[unlikely]] {
    release();
    return s;
  }
  loaded_ = true;
  return S::Ok;
}

NvTuringFirmwareStatus NvTuringGrFirmware::load_net_image(ConstByteView net_image) {
  release();
  if (!files_[0].append(net_image)) [[unlikely]] {
    release();
    return S::OutOfMemory;
  }
  const NvTuringFirmwareStatus s = parse_net_image();
  if (s != S::Ok) [[unlikely]] {
    release();
    return s;
  }
  loaded_ = true;
  return S::Ok;
}

NvTuringFirmwareStatus NvTuringGrFirmware::load(driver::IFirmwareSource& source, const NvTuringChip& chip, FixedString<64>* missing) {
  release();
  if (missing) missing->clear();
  NvTuringFirmwareList list;
  const NvTuringFirmwareStatus names = nv_turing_firmware_files(chip, NvTuringFirmwarePath::NonGsp, nv_gsp::NvGspVersion::R570, &list);
  if (names != S::Ok) [[unlikely]] return names;
  const bool ga10x = chip.family == F::Ga10x;
  const R turing_roles[5] = {R::SwNonctx, R::SwCtx, R::SwBundleInit, R::SwMethodInit, R::SwVeidBundleInit};
  const uint32_t files = ga10x ? 1 : 5;
  const NvTuringFirmwareFile* used[5] = {};
  for (uint32_t i = 0; i < files; ++i) {
    used[i] = list.find(ga10x ? R::NetImage : turing_roles[i]);
    if (used[i] == nullptr) [[unlikely]] return S::Unsupported;
    if (!source.read(used[i]->name.view(), files_[i])) [[unlikely]] {
      if (missing) (void)missing->assign(used[i]->name.view());
      release();
      return S::Missing;
    }
  }
  uint32_t failed = 0;
  const NvTuringFirmwareStatus s = ga10x ? parse_net_image() : parse_turing(&failed);
  if (s != S::Ok) [[unlikely]] {
    if (missing && failed < files) (void)missing->assign(used[failed]->name.view());
    release();
    return s;
  }
  loaded_ = true;
  return S::Ok;
}

}  // namespace hardware::nv_turing
