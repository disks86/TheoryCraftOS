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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xAutoload.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr uint32_t kOffsetField = 0x01FFFFFFu;   // dword 0 [24:0]
constexpr uint64_t kMax32 = 0xFFFFFFFFull;

// The identifiers fill_autoload_buffer() writes.
constexpr uint8_t kFilledIds[] = {autoload_id::kRlcGUcode, autoload_id::kRlcToc, autoload_id::kSdma0Ucode, autoload_id::kSdma0Jt,
                                  autoload_id::kSdma1Ucode, autoload_id::kSdma1Jt, autoload_id::kCpCe, autoload_id::kCpPfp,
                                  autoload_id::kCpMe, autoload_id::kCpMec};

constexpr bool cp_image(uint32_t id) { return id >= autoload_id::kCpCe && id <= autoload_id::kCpMes; }

// One image into its entry: truncated to the entry's size, zero-filled up to it.
void place(const TocEntry& e, ConstByteView image, ByteView buffer) {
  ByteView target = buffer.subview(e.offset_bytes, e.size_bytes);   // checked by the caller
  const uint64_t copy = image.size() < target.size() ? image.size() : target.size();
  (void)target.first(copy).copy_from(image.first(copy));
  target.subview(copy).fill(0);
}

}  // namespace

AutoloadStatus parse_rlc_toc(ConstByteView sos, RlcToc* out) {
  ByteReader header(sos);
  const uint32_t size_bytes = header.le32();
  (void)header.le32();   // header_size_bytes
  const uint16_t major = header.le16();
  const uint16_t minor = header.le16();
  (void)header.skip(12);   // ip version, ucode_version, ucode_size_bytes
  const uint32_t array_offset = header.le32();
  (void)header.skip(kSosTocDescriptor - 28);
  const uint32_t toc_version = header.le32();
  const uint32_t toc_offset = header.le32();
  const uint32_t toc_size = header.le32();
  if (!header.ok()) [[unlikely]] return AutoloadStatus::kTruncated;
  if (size_bytes != sos.size() || major != 1 || minor < 1) [[unlikely]] return AutoloadStatus::kBadHeader;
  const uint64_t start = uint64_t{array_offset} + toc_offset;
  ConstByteView region;
  if (!sos.try_subview(start, toc_size, &region)) [[unlikely]] return AutoloadStatus::kBadToc;
  return parse_rlc_toc_region(region, toc_version, out);
}

AutoloadStatus parse_rlc_toc_region(ConstByteView region, uint32_t version, RlcToc* out) {
  if (region.size() <= kTocHeaderBytes || region.size() > kMax32) [[unlikely]] return AutoloadStatus::kBadToc;
  RlcToc toc;
  toc.region = region;
  toc.version = version;
  ByteReader reader(region.subview(kTocHeaderBytes));
  while (!reader.at_end()) {
    const uint32_t position = static_cast<uint32_t>(kTocHeaderBytes + reader.position());
    if (reader.remaining() < kTocEntryBytes) [[unlikely]] return AutoloadStatus::kTruncated;
    const uint32_t d0 = reader.le32();
    const uint32_t d1 = reader.le32();
    (void)reader.skip(8);   // the indirect address and data registers: the RLC's, not the driver's
    const uint32_t id = d0 >> 25;
    if (id == 0 || id >= autoload_id::kCount) break;
    TocEntry& e = toc.entries[id];
    if (e.present) [[unlikely]] return AutoloadStatus::kDuplicate;
    e.present = true;
    e.position = position;
    e.offset_field = d0 & kOffsetField;
    e.written_field = e.offset_field;
    if (cp_image(id)) {
      // The reference rewrites the field to align(offset * 4, 4096) and then multiplies by 4 again.
      const uint64_t rewritten = (uint64_t{e.offset_field} * 4 + kAutoloadAlignment - 1) & ~uint64_t{kAutoloadAlignment - 1};
      if (rewritten > kOffsetField) [[unlikely]] return AutoloadStatus::kBadOffset;
      e.written_field = static_cast<uint32_t>(rewritten);
    }
    e.offset_bytes = e.written_field * 4;   // at most 0x7FFFFFC
    e.size_bytes = (d1 >> 14) * 4;          // at most 0xFFFFC
    e.flags = d1 & 0x3FFFu;
    ++toc.entry_count;
  }
  *out = toc;
  return AutoloadStatus::kOk;
}

AutoloadStatus autoload_buffer_bytes(const RlcToc& toc, uint32_t* bytes) {
  uint64_t sum = 0;
  for (const TocEntry& e : toc.entries) sum += e.present ? e.size_bytes : 0;   // at most 37 * 1 MiB
  const TocEntry& last = toc.entry(autoload_id::kRlcSppCamExt);
  uint64_t end = last.present ? uint64_t{last.offset_bytes} + last.size_bytes : 0;
  // Beyond 7.6 step 2: the entries the driver fills must lie inside too. On the Navi 14 TOC the rule alone gives 0x1A7000 bytes while
  // the rewritten CP_MEC entry ends at 0x442000.
  for (const uint8_t id : kFilledIds) {
    const TocEntry& e = toc.entry(id);
    const uint64_t e_end = e.present ? uint64_t{e.offset_bytes} + e.size_bytes : 0;
    end = e_end > end ? e_end : end;
  }
  uint64_t total = sum > end ? sum : end;
  total = (total + kAutoloadAlignment - 1) & ~uint64_t{kAutoloadAlignment - 1};
  if (total == 0 || total > kMax32) [[unlikely]] return AutoloadStatus::kOverflow;
  *bytes = static_cast<uint32_t>(total);
  return AutoloadStatus::kOk;
}

AutoloadStatus fill_autoload_buffer(const RlcToc& toc, const AutoloadImages& images, ByteView buffer) {
  using namespace autoload_id;
  if (images.mec_jt_dwords > images.mec.size() / 4) [[unlikely]] return AutoloadStatus::kBadImage;
  const ConstByteView mec = images.mec.first(images.mec.size() - uint64_t{images.mec_jt_dwords} * 4);
  struct Source {
    uint8_t id;
    ConstByteView bytes;
  };
  const Source sources[] = {{kSdma0Ucode, images.sdma0}, {kSdma0Jt, images.sdma0_jt}, {kSdma1Ucode, images.sdma1}, {kSdma1Jt, images.sdma1_jt},
                            {kCpPfp, images.pfp},        {kCpCe, images.ce},         {kCpMe, images.me},         {kRlcGUcode, images.rlc_g},
                            {kCpMec, mec}};
  // Every check before the first byte is written.
  if (!toc.entry(kRlcToc).present || !toc.entry(kRlcGUcode).present) [[unlikely]] return AutoloadStatus::kMissingEntry;
  const auto inside = [&buffer](const TocEntry& e) { return uint64_t{e.offset_bytes} + e.size_bytes <= buffer.size(); };
  if (!inside(toc.entry(kRlcToc))) [[unlikely]] return AutoloadStatus::kBufferTooSmall;
  for (const Source& s : sources) {
    if (s.bytes.empty()) continue;
    const TocEntry& e = toc.entry(s.id);
    if (!e.present) [[unlikely]] return AutoloadStatus::kMissingEntry;
    if (!inside(e)) [[unlikely]] return AutoloadStatus::kBufferTooSmall;
  }
  // The TOC copy: the region as read, with the rewritten offset fields of the CP entries, truncated to the RLC_TOC entry.
  const TocEntry& toc_entry = toc.entry(kRlcToc);
  place(toc_entry, toc.region, buffer);
  ByteView copy = buffer.subview(toc_entry.offset_bytes, toc_entry.size_bytes);
  for (uint32_t id = kCpCe; id <= kCpMes; ++id) {
    const TocEntry& e = toc.entries[id];
    if (!e.present || uint64_t{e.position} + 4 > copy.size()) continue;   // an entry beyond the truncated copy
    ByteWriter w(copy.subview(e.position, 4));
    const uint32_t d0 = (uint32_t{copy[e.position]} | uint32_t{copy[e.position + 1]} << 8 | uint32_t{copy[e.position + 2]} << 16 |
                         uint32_t{copy[e.position + 3]} << 24);
    w.le32((d0 & ~kOffsetField) | e.written_field);
  }
  for (const Source& s : sources) {
    if (!s.bytes.empty()) place(toc.entry(s.id), s.bytes, buffer);
  }
  return AutoloadStatus::kOk;
}

AutoloadStatus autoload_point_engines(AmdNavi1xGc& gc, const RlcToc& toc, uint64_t buffer_address) {
  using namespace autoload_id;
  if ((buffer_address & (kAutoloadAlignment - 1)) != 0) [[unlikely]] return AutoloadStatus::kBadImage;
  const struct {
    CpEngineId engine;
    uint8_t id;
  } order[] = {{CpEngineId::kMe, kCpMe}, {CpEngineId::kCe, kCpCe}, {CpEngineId::kPfp, kCpPfp}, {CpEngineId::kMec, kCpMec}};
  for (const auto& o : order) {
    if (!toc.entry(o.id).present) [[unlikely]] return AutoloadStatus::kMissingEntry;
  }
  for (const auto& o : order) {
    const CpEngineRegisters r = cp_engine_registers(o.engine);
    const uint64_t address = buffer_address + toc.entry(o.id).offset_bytes;
    const uint32_t invalidate = reg::gc::kCpPfpIcOpCntl_InvalidateCache.mask(), complete = reg::gc::kCpPfpIcOpCntl_InvalidateCacheComplete.mask();
    (void)gc.update(r.ic_op_cntl, invalidate, invalidate);
    if (!gc.space().poll32(r.ic_op_cntl, complete, complete, gc.time(), kCacheInvalidateTimeoutUs, 1)) [[unlikely]] {
      return AutoloadStatus::kCacheTimeout;
    }
    gc.write(r.ic_base_lo, static_cast<uint32_t>(address) & 0xFFFFF000u);
    gc.write(r.ic_base_hi, static_cast<uint32_t>(address >> 32));
  }
  return AutoloadStatus::kOk;
}

}  // namespace hardware::amd_navi1x
