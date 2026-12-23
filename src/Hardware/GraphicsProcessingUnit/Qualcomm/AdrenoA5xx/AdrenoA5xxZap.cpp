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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxZap.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a5xx {

namespace {

constexpr uint8_t kElfMagic[4] = {0x7f, 'E', 'L', 'F'};
constexpr uint8_t kElfClass32 = 1, kElfDataLittle = 1;

uint32_t le32_at(ConstByteView v, uint64_t at) {
  ByteReader r(v.subview(at, 4));
  return r.le32();
}
uint16_t le16_at(ConstByteView v, uint64_t at) {
  ByteReader r(v.subview(at, 2));
  return r.le16();
}

// `<name without .mdt>.bNN`; false when `mdt_name` does not end in ".mdt" (an image that is not split) or the name does not fit.
bool segment_file_name(StringView mdt_name, uint32_t index, FixedString<AdrenoA5xxZapShader::kNameCapacity>* out) {
  if (!mdt_name.ends_with(StringView(".mdt"))) return false;
  out->clear();
  if (!out->append(mdt_name.first(mdt_name.size() - 4)) || !out->append(StringView(".b"))) [[unlikely]] return false;
  if (index < 10 && !out->push_back('0')) [[unlikely]] return false;
  return out->append_uint(index);
}

}  // namespace

const char* mdt_error_name(MdtError error) {
  switch (error) {
    case MdtError::None: return "ok";
    case MdtError::Truncated: return "truncated";
    case MdtError::NotElf32: return "not a 32-bit little-endian ELF image";
    case MdtError::BadSegment: return "bad segment";
    case MdtError::NoSegments: return "no loadable segment";
    case MdtError::TooMany: return "too many segments";
  }
  return "unknown";
}

const char* zap_error_name(ZapError error) {
  switch (error) {
    case ZapError::None: return "ok";
    case ZapError::NotPresent: return "no zap shader";
    case ZapError::PasUnavailable: return "secure monitor not ready";
    case ZapError::NoRegion: return "zap-shader memory-region unavailable";
    case ZapError::NoImageName: return "no zap-shader image for this chip";
    case ZapError::NoSuchFile: return "zap-shader image missing";
    case ZapError::BadImage: return "zap-shader image malformed";
    case ZapError::TooLarge: return "zap-shader image does not fit its region";
    case ZapError::OutOfMemory: return "out of memory";
    case ZapError::PasFailed: return "zap-shader authentication failed";
    case ZapError::NotSupported: return "zap shader not supported by the secure world";
    case ZapError::ResumeFailed: return "zap-shader resume failed";
  }
  return "unknown";
}

MdtError parse_mdt(ConstByteView image, MdtLayout* out) {
  *out = MdtLayout{};
  if (image.size() < kElf32HeaderBytes) [[unlikely]] return MdtError::Truncated;
  if (!image.first(4).equals(ConstByteView(kElfMagic, 4)) || image[4] != kElfClass32 || image[5] != kElfDataLittle) [[unlikely]]
    return MdtError::NotElf32;
  const uint32_t phoff = le32_at(image, 0x1c);
  const uint16_t ehsize = le16_at(image, 0x28), phentsize = le16_at(image, 0x2a), phnum = le16_at(image, 0x2c);
  if (ehsize != kElf32HeaderBytes || phentsize != kElf32PhdrBytes || phnum == 0 || phoff < kElf32HeaderBytes) [[unlikely]] return MdtError::NotElf32;
  const uint64_t headers_end = uint64_t{phoff} + uint64_t{phnum} * kElf32PhdrBytes;   // no wrap: 32 + 16 bits
  if (headers_end > image.size()) [[unlikely]] return MdtError::Truncated;
  out->phnum = phnum;
  out->headers_bytes = static_cast<uint32_t>(headers_end);
  uint64_t lowest = ~uint64_t{0}, highest = 0;
  for (uint32_t i = 0; i < phnum; ++i) {
    ByteReader r(image.subview(uint64_t{phoff} + uint64_t{i} * kElf32PhdrBytes, kElf32PhdrBytes));
    const uint32_t type = r.le32(), offset = r.le32();
    (void)r.le32();   // p_vaddr
    const uint32_t paddr = r.le32(), filesz = r.le32(), memsz = r.le32(), flags = r.le32();
    MdtSegment s;
    s.index = i;
    s.physical = paddr;
    s.file_offset = offset;
    s.file_bytes = filesz;
    s.memory_bytes = memsz;
    if ((flags & kMdtTypeMask) == kMdtTypeHash) {
      if (!out->has_hash) {
        out->has_hash = true;
        out->hash = s;
      }
      continue;
    }
    if (type != kPtLoad || memsz == 0) continue;
    if (filesz > memsz) [[unlikely]] return MdtError::BadSegment;
    if (out->count == kMdtMaxSegments) [[unlikely]] return MdtError::TooMany;
    out->segments[out->count++] = s;
    const uint64_t end = uint64_t{paddr} + memsz;   // at most 2^33: no wrap
    lowest = paddr < lowest ? paddr : lowest;
    highest = end > highest ? end : highest;
    out->relocatable |= (flags & kMdtRelocatable) != 0;
  }
  if (out->count == 0) [[unlikely]] return MdtError::NoSegments;
  out->min_address = lowest;
  out->max_address = highest;
  return MdtError::None;
}

void AdrenoA5xxZapShader::set_missing(StringView name) {
  missing_.clear();
  (void)missing_.append(name.first(name.size() < missing_.capacity() ? name.size() : missing_.capacity()));
}

adreno_cs::ZapResult AdrenoA5xxZapShader::fail(ZapError error) {
  error_ = error;
  return adreno_cs::ZapResult::Failed;
}

bool AdrenoA5xxZapShader::segment_data(driver::IFirmwareSource& firmware, StringView mdt_name, ConstByteView mdt, const MdtSegment& segment,
                                       ByteBuffer& scratch, ConstByteView* out, ZapError* error) {
  *out = ConstByteView();
  if (segment.file_bytes == 0) return true;
  FixedString<kNameCapacity> name;
  if (segment_file_name(mdt_name, segment.index, &name)) {
    // The split file holds the segment from its start.
    if (firmware.read(name.view(), scratch)) {
      if (scratch.size() < segment.file_bytes) [[unlikely]] {
        *error = ZapError::BadImage;
        return false;
      }
      *out = scratch.view().first(segment.file_bytes);
      return true;
    }
  }
  // Not split (or no split file): the segment inside the image itself.
  if (driver::firmware_slice(mdt, segment.file_offset, segment.file_bytes, out)) return true;
  if (name.empty()) [[unlikely]] {
    *error = ZapError::BadImage;
    return false;
  }
  set_missing(name.view());
  *error = ZapError::NoSuchFile;
  return false;
}

ZapError AdrenoA5xxZapShader::load(const ZapNode& node, const ChipInfo& chip, driver::IFirmwareSource& firmware, IAdrenoA5xxSecureWorld& secure,
                                   allocators::IAllocator& allocator) {
  // 3: the image name: firmware-name exactly, else the chip's table name under qcom/ first.
  FixedString<kNameCapacity> names[2];
  uint32_t name_count = 0;
  if (!node.firmware_name.empty()) {
    if (!names[0].assign(node.firmware_name)) [[unlikely]] return ZapError::NoSuchFile;
    name_count = 1;
  } else {
    if (chip.zap_image == nullptr) return ZapError::NoImageName;
    if (!names[0].assign(StringView("qcom/")) || !names[0].append(StringView(chip.zap_image)) || !names[1].assign(StringView(chip.zap_image)))
        [[unlikely]]
      return ZapError::NoSuchFile;
    name_count = 2;
  }
  const StringView lookups[2] = {names[0].view(), names[1].view()};
  ByteBuffer mdt(allocator);
  uint32_t used = 0;
  if (!firmware.read_first(ArrayView<const StringView>(lookups, name_count), mdt, &used)) {
    set_missing(lookups[0]);
    return ZapError::NoSuchFile;
  }
  const StringView mdt_name = lookups[used];
  // 4: parse, and the load size against the region.
  MdtLayout layout;
  if (parse_mdt(mdt.view(), &layout) != MdtError::None) [[unlikely]] return ZapError::BadImage;
  if (layout.load_bytes() > node.region.size()) [[unlikely]] return ZapError::TooLarge;
  uint64_t base = layout.min_address;   // relocatable: the lowest segment goes to the region's start
  if (!layout.relocatable) {
    // Fixed addresses: the whole range must lie inside the region.
    if (layout.min_address < node.region_physical || layout.max_address - node.region_physical > node.region.size()) [[unlikely]]
      return ZapError::TooLarge;
    base = node.region_physical;
  }
  // The metadata: headers, then the hash segment.
  ByteBuffer metadata(allocator), scratch(allocator);
  if (!metadata.append(mdt.view().first(layout.headers_bytes))) [[unlikely]] return ZapError::OutOfMemory;
  if (layout.has_hash) {
    ConstByteView hash;
    ZapError error = ZapError::None;
    if (!segment_data(firmware, mdt_name, mdt.view(), layout.hash, scratch, &hash, &error)) [[unlikely]] return error;
    if (!metadata.append(hash)) [[unlikely]] return ZapError::OutOfMemory;
  }
  switch (secure.init_image(kGpuPasId, metadata.view())) {
    case PasStatus::Ok: break;
    case PasStatus::NotSupported: [[unlikely]] return ZapError::NotSupported;
    case PasStatus::Failed: [[unlikely]] return ZapError::PasFailed;
  }
  const uint64_t load_physical = layout.relocatable ? node.region_physical : layout.min_address;
  switch (secure.mem_setup(kGpuPasId, load_physical, layout.load_bytes())) {
    case PasStatus::Ok: break;
    case PasStatus::NotSupported: [[unlikely]] return ZapError::NotSupported;
    case PasStatus::Failed: [[unlikely]] return ZapError::PasFailed;
  }
  // 5: the segments to their addresses inside the region; the part of a segment beyond its file bytes is zero.
  for (uint32_t i = 0; i < layout.count; ++i) {
    const MdtSegment& s = layout.segments[i];
    const uint64_t at = s.physical - base;   // inside [0, load size] by the checks above
    ConstByteView data;
    ZapError error = ZapError::None;
    if (!segment_data(firmware, mdt_name, mdt.view(), s, scratch, &data, &error)) [[unlikely]] return error;
    ByteView target;
    if (!node.region.try_subview(at, s.memory_bytes, &target)) [[unlikely]] return ZapError::TooLarge;
    (void)target.copy_from(data);   // fits: file bytes <= memory bytes
    target.subview(data.size()).fill(0);
    driver::dma_clean(target);
  }
  // 6.
  switch (secure.auth_and_reset(kGpuPasId)) {
    case PasStatus::Ok: return ZapError::None;
    case PasStatus::NotSupported: return ZapError::NotSupported;
    case PasStatus::Failed: [[unlikely]] return ZapError::PasFailed;
  }
  return ZapError::PasFailed;
}

adreno_cs::ZapResult AdrenoA5xxZapShader::prepare(const ZapNode& node, const ChipInfo& chip, driver::IFirmwareSource* firmware,
                                                  IAdrenoA5xxSecureWorld* secure, allocators::IAllocator& allocator) {
  missing_.clear();
  error_ = ZapError::None;
  if (not_present_) {
    error_ = ZapError::NotPresent;
    return adreno_cs::ZapResult::NoNode;
  }
  if (unavailable_) [[unlikely]] return fail(ZapError::NoRegion);
  // Later inits: the image is still in place.
  if (loaded_) {
    if (chip.has(quirk::kCpzRetention)) return adreno_cs::ZapResult::Loaded;
    if (!secure || secure->set_remote_state(kRemoteStateResume, kGpuPasId) != PasStatus::Ok) [[unlikely]] return fail(ZapError::ResumeFailed);
    return adreno_cs::ZapResult::Loaded;
  }
  // 1.
  if (!node.present) {
    not_present_ = true;
    error_ = ZapError::NotPresent;
    return adreno_cs::ZapResult::NoNode;
  }
  // 2.
  if (!secure || !secure->pas_available()) {
    error_ = ZapError::PasUnavailable;
    return adreno_cs::ZapResult::PasUnavailable;
  }
  // 3 (the region).
  if (!node.region_resolved || node.region.empty()) [[unlikely]] {
    unavailable_ = true;
    return fail(ZapError::NoRegion);
  }
  if (!firmware) [[unlikely]] return fail(ZapError::NoSuchFile);
  const ZapError error = load(node, chip, *firmware, *secure, allocator);
  if (error == ZapError::None) {
    loaded_ = true;
    return adreno_cs::ZapResult::Loaded;
  }
  // "Not supported": this platform does not use zap shaders. This init fails (as in Linux); later ones take the "not present" path.
  if (error == ZapError::NotSupported) not_present_ = true;
  return fail(error);
}

}  // namespace hardware::adreno_a5xx
