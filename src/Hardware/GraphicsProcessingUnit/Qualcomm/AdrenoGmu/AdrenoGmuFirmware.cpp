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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_gmu {
namespace {

constexpr uint32_t kKiB = 1024, kMiB = 1024 * 1024;

struct SqeIdName {
  uint32_t id;
  const char* name;
};
constexpr SqeIdName kSqeIds[] = {
    {0x6ee, "a630_sqe.fw"}, {0x6dd, "a650_sqe.fw"}, {0x6dc, "a660_sqe.fw"}, {0x7aa, "a702_sqe.fw"}, {0x730, "a730_sqe.fw"},
    {0x740, "a740_sqe.fw"}, {0x512, "gen70500 (X185)"}, {0x310, "gen71500"}, {0x200, "gen71700 (A722)"}, {0x520, "A750 (gen70900)"},
    {0x500, "gen80000 (A830)"}, {0x700, "gen80100 (X285)"}, {0x510, "gen80200 (A840)"}, {0x5ff, "A530 (A5xx PFP/PM4 style)"},
};

bool a630_image_new_enough(uint32_t v, uint32_t p) { return ((v & 0xf) == 0xa && (p & 0xf) >= 1) || (v & 0xfff) >= 0x190; }

}  // namespace

bool read_firmware(driver::IFirmwareSource& source, StringView name, ByteBuffer& out, uint32_t* used) {
  FixedString<128> qualified;
  if (!qualified.assign("qcom/") || !qualified.append(name)) [[unlikely]] return false;
  const StringView names[2] = {qualified.view(), name};
  return source.read_first(ArrayView<const StringView>(names), out, used);
}

// --------------------------------------------------------------------------------------------------------------------------------- SQE

SqeStatus parse_sqe(ConstByteView file, SqeImage* out) {
  if (file.size() < 16) [[unlikely]] return SqeStatus::Truncated;
  if ((file.size() & 3) != 0) [[unlikely]] return SqeStatus::NotWords;
  ByteReader reader(file);
  (void)reader.le32();   // word 0: never uploaded
  SqeImage image;
  image.version_word = reader.le32();
  image.table_word = reader.le32();
  image.patch_word = reader.le32();
  if (!reader.ok()) [[unlikely]] return SqeStatus::Truncated;
  image.firmware_id = (image.version_word >> 12) & 0xfff;
  image.version = image.version_word & 0xfff;
  image.upload = file.subview(4);
  *out = image;
  return SqeStatus::Ok;
}

SqeStatus check_sqe_version(const ChipInfo& chip, const SqeImage& image) {
  if (generation(chip) != Generation::A6xx || chip.chip == Chip::A702) return SqeStatus::Ok;   // A7xx, A702, A8xx: always
  const StringView name(chip.sqe_firmware);
  if (name.equals("a630_sqe.fw")) return a630_image_new_enough(image.version_word, image.patch_word) ? SqeStatus::Ok : SqeStatus::TooOld;
  if (name.equals("a650_sqe.fw")) return (image.version_word & 0xfff) >= 0x095 ? SqeStatus::Ok : SqeStatus::TooOld;
  if (name.equals("a660_sqe.fw")) return SqeStatus::Ok;
  return SqeStatus::NotForChip;
}

bool sqe_supports_where_am_i(const SqeImage& image) { return a630_image_new_enough(image.version_word, image.patch_word); }

const char* sqe_firmware_id_name(uint32_t firmware_id) {
  for (const SqeIdName& entry : kSqeIds) {
    if (entry.id == firmware_id) return entry.name;
  }
  return nullptr;
}

// --------------------------------------------------------------------------------------------------------------------------------- GMU

bool GmuLayout::add_buffer(uint32_t address, uint32_t bytes) {
  if (buffer_count >= kMaxBuffers || bytes == 0 || address > UINT32_MAX - (bytes - 1)) [[unlikely]] return false;
  buffers[buffer_count++] = GmuAddressRange{address, bytes};
  return true;
}

GmuLayout gmu_layout(const ChipInfo& chip) {
  GmuLayout layout;
  layout.itcm = GmuAddressRange{kItcmGmuAddress, kTcmBytes};
  layout.dtcm = GmuAddressRange{dtcm_gmu_address(chip), kTcmBytes};
  const auto window = [&](uint32_t address, uint32_t bytes, bool needs_memory) {
    layout.windows[layout.window_count] = GmuAddressRange{address, bytes};
    layout.window_needs_memory[layout.window_count] = needs_memory;
    ++layout.window_count;
  };
  const bool early = generation(chip) == Generation::A6xx && !is_a650_family(chip);
  window(0, 16 * kKiB, false);   // ITCM
  if (early) {
    window(0x4000, 256 * kKiB - 16 * kKiB, true);       // ICACHE
    window(0x40000, 16 * kKiB, false);                  // DTCM
    window(0x44000, 256 * kKiB - 16 * kKiB, true);      // DCACHE
  } else {
    window(0x4000, 16 * kMiB - 16 * kKiB, true);        // CACHE
    window(0x10004000, 16 * kKiB, false);               // DTCM
  }
  window(0x60000000, 512 * kMiB, true);                 // non-cached kernel
  if (generation(chip) != Generation::A6xx) window(0xc0000000u, 512 * kMiB, true);   // non-cached kernel, extended (gen7, gen8)
  return layout;
}

bool AdrenoGmuImage::read_block(ByteReader& reader, GmuBlock* block) {
  block->address = reader.le32();
  block->bytes = reader.le32();
  block->type = reader.le32();
  block->value = reader.le32();
  if (!reader.ok()) [[unlikely]] return false;
  block->payload = reader.take(block->bytes);
  return reader.ok();
}

bool AdrenoGmuImage::place(const GmuLayout& layout, GmuBlock* block) {
  if (layout.itcm.contains(block->address, block->bytes)) {
    if ((block->bytes & 3) != 0 || (block->address & 3) != 0) [[unlikely]] return false;
    block->target = GmuBlock::Target::Itcm;
    block->offset = block->address - layout.itcm.address;
    return true;
  }
  if (layout.dtcm.contains(block->address, block->bytes)) {
    if ((block->bytes & 3) != 0 || (block->address & 3) != 0) [[unlikely]] return false;
    block->target = GmuBlock::Target::Dtcm;
    block->offset = block->address - layout.dtcm.address;
    return true;
  }
  for (uint32_t i = 0; i < layout.buffer_count; ++i) {
    if (!layout.buffers[i].contains(block->address, block->bytes)) continue;
    block->target = GmuBlock::Target::Buffer;
    block->buffer = i;
    block->offset = block->address - layout.buffers[i].address;
    return true;
  }
  return false;
}

GmuImageStatus AdrenoGmuImage::parse_raw(ConstByteView file) {
  *this = AdrenoGmuImage();
  file_ = file;
  raw_ = true;
  if (file.empty()) [[unlikely]] return fail(GmuImageStatus::Empty);
  if (file.size() > kMaxRawBytes) [[unlikely]] return fail(GmuImageStatus::TooLarge);
  if ((file.size() & 3) != 0) [[unlikely]] return fail(GmuImageStatus::NotWords);
  loadable_ = 1;
  status_ = GmuImageStatus::Ok;
  return status_;
}

GmuImageStatus AdrenoGmuImage::parse_blocks(ConstByteView file, const GmuLayout& layout) {
  *this = AdrenoGmuImage();
  file_ = file;
  if (file.empty()) [[unlikely]] return fail(GmuImageStatus::Empty);
  ByteReader reader(file);
  while (!reader.at_end()) {
    GmuBlock block;
    if (!read_block(reader, &block)) [[unlikely]] return fail(GmuImageStatus::Truncated);
    if (block.bytes != 0) {
      ++loadable_;
      if (block.type == kCommonCaps && common_caps_.empty()) common_caps_ = block.payload;
      if (block.type == kPlatformCaps && platform_caps_.empty()) platform_caps_ = block.payload;
      continue;   // placed below, once every memory request is known
    }
    switch (block.type) {
      case kPrealloc:
      case kPreallocPersist: {
        const uint32_t bytes = block.value;
        // The request must lie inside one window of the chip.
        bool inside = false, needs_memory = false;
        for (uint32_t i = 0; i < layout.window_count; ++i) {
          if (bytes != 0 && layout.windows[i].contains(block.address, bytes)) {
            inside = true;
            needs_memory = layout.window_needs_memory[i];
            break;
          }
        }
        if (!inside) [[unlikely]] return fail(GmuImageStatus::RequestOutside);
        bool covered = !needs_memory;
        for (uint32_t i = 0; i < layout.buffer_count && !covered; ++i) covered = layout.buffers[i].contains(block.address, bytes);
        for (uint32_t i = 0; i < request_count_ && !covered; ++i) covered = GmuAddressRange{requests_[i].address, requests_[i].bytes}.contains(block.address, bytes);
        if (covered) break;
        if (request_count_ == kMaxRequests) [[unlikely]] return fail(GmuImageStatus::TooManyRequests);
        requests_[request_count_++] = Request{block.address, bytes};
        break;
      }
      case kCoreVersion:
      case kCoreDeviceVersion:
      case kPowerVersion:
      case kPowerDeviceVersion:
      case kHfiVersion: {
        const uint32_t index = block.type - kCoreVersion;
        versions_.value[index] = block.value;
        versions_.present |= static_cast<uint8_t>(1u << index);
        break;
      }
      default:
        break;   // type 0 (DATA) and types no source names: no action
    }
  }
  if (loadable_ == 0) [[unlikely]] return fail(GmuImageStatus::Empty);
  status_ = GmuImageStatus::Ok;
  return revalidate(layout);
}

GmuImageStatus AdrenoGmuImage::revalidate(const GmuLayout& layout) {
  if (raw_) return status_;
  if (status_ != GmuImageStatus::Ok && status_ != GmuImageStatus::Unplaced && status_ != GmuImageStatus::NotWords) [[unlikely]] return status_;
  // A block that lands nowhere is Unplaced until the requested memory is added; with every request satisfied it is an image error.
  ByteReader reader(file_);
  while (!reader.at_end()) {
    GmuBlock block;
    if (!read_block(reader, &block)) [[unlikely]] return fail(GmuImageStatus::Truncated);
    if (block.bytes == 0) continue;
    if (!place(layout, &block)) [[unlikely]] {
      const bool tcm = layout.itcm.contains(block.address, block.bytes) || layout.dtcm.contains(block.address, block.bytes);
      return fail(tcm ? GmuImageStatus::NotWords : GmuImageStatus::Unplaced);
    }
  }
  status_ = GmuImageStatus::Ok;
  return status_;
}

bool gmu_capability(ConstByteView blob, uint32_t n) {
  uint8_t byte = 0;
  if (!blob.try_get(n / 8, &byte)) return false;
  return (byte >> (n % 8)) & 1;
}

GmuBootHandshake gmu_boot_handshake(const ChipInfo& chip, uint32_t core_version) {
  if (generation(chip) != Generation::A8xx && core_version <= 0x20010004u) return GmuBootHandshake{0xffffffffu, 0xbabefaceu};
  return GmuBootHandshake{0x1ffu, 0x100u};
}

}  // namespace hardware::adreno_gmu
