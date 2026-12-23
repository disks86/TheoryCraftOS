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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNetwork.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMetadataFb.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::qcom_aic {

const char* network_status_name(NetworkStatus status) {
  switch (status) {
    case NetworkStatus::Ok:
      return "ok";
    case NetworkStatus::Truncated:
      return "truncated";
    case NetworkStatus::BadMagic:
      return "bad magic";
    case NetworkStatus::BadVersion:
      return "unsupported version";
    case NetworkStatus::BadLayout:
      return "bad layout";
    case NetworkStatus::NotFound:
      return "not found";
    case NetworkStatus::Unsupported:
      return "not expressible as DBC requests";
    case NetworkStatus::NoMemory:
      return "out of memory";
  }
  return "?";
}

namespace {

// The bytes [offset, offset + count * unit) of `data`, false when they do not lie inside it (checked without wrapping).
bool range(ConstByteView data, uint64_t offset, uint64_t count, uint64_t unit, ConstByteView* out) {
  if (unit != 0 && count > (~uint64_t{0}) / unit) [[unlikely]] return false;
  const uint64_t bytes = count * unit;
  if (offset > data.size() || bytes > data.size() - offset) [[unlikely]] return false;
  *out = data.subview(offset, bytes);
  return true;
}

uint16_t le16_at(ConstByteView v, uint64_t at) { return static_cast<uint16_t>(v[at] | (v[at + 1] << 8)); }
uint32_t le32_at(ConstByteView v, uint64_t at) { return uint32_t{le16_at(v, at)} | (uint32_t{le16_at(v, at + 2)} << 16); }
uint64_t le64_at(ConstByteView v, uint64_t at) { return uint64_t{le32_at(v, at)} | (uint64_t{le32_at(v, at + 4)} << 32); }

// The one place bytes become characters: a StringView over the same bytes (uint8_t and char have the same size and alignment, and the view
// does not outlive the input it was made from).
StringView chars_of(ConstByteView bytes) { return StringView(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }

// A NUL-terminated string starting at `offset` of `data`; false when it has no NUL inside `data`.
bool c_string(ConstByteView data, uint64_t offset, StringView* out) {
  if (offset >= data.size()) [[unlikely]] return false;
  for (uint64_t end = offset; end < data.size(); ++end) {
    if (data[end] == 0) {
      *out = chars_of(data.subview(offset, end - offset));
      return true;
    }
  }
  return false;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------- QPC

const QpcSegment* QpcContainer::find(StringView name) const {
  for (const QpcSegment& segment : segments)
    if (segment.name.equals(name)) return &segment;
  return nullptr;
}

NetworkStatus parse_qpc(ConstByteView file, QpcContainer& out) {
  out.segments.clear();
  if (file.size() < kQpcHeaderBytes) [[unlikely]] return NetworkStatus::Truncated;
  if (le32_at(file, 0) != kQpcMagic) [[unlikely]] return NetworkStatus::BadMagic;
  out.major = file[4];
  out.minor = file[5];
  if (out.major != kQpcMajor) [[unlikely]] return NetworkStatus::BadVersion;
  const uint16_t compression = le16_at(file, 6);
  if (compression > static_cast<uint16_t>(QpcCompression::SlowPath)) [[unlikely]] return NetworkStatus::BadLayout;
  out.compression = static_cast<QpcCompression>(compression);
  const uint64_t size = le64_at(file, 8), base = le64_at(file, 16), count = le64_at(file, 24), images = le64_at(file, 32);
  if (size > file.size()) [[unlikely]] return NetworkStatus::Truncated;
  if (size < kQpcHeaderBytes) [[unlikely]] return NetworkStatus::BadLayout;
  // A file holds offsets (Metadata 5); a container that records a load address holds pointers this reader cannot resolve.
  if (base != 0 || (images & 7) != 0) [[unlikely]] return NetworkStatus::BadLayout;
  const ConstByteView container = file.first(size);
  ConstByteView records;
  if (!range(container, images, count, kQpcSegmentBytes, &records)) [[unlikely]] return NetworkStatus::Truncated;
  if (!out.segments.reserve(count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t at = i * kQpcSegmentBytes;
    QpcSegment segment;
    const uint64_t bytes = le64_at(records, at), name = le64_at(records, at + 16), start = le64_at(records, at + 24);
    segment.offset = le64_at(records, at + 8);
    if (!c_string(container, name, &segment.name)) [[unlikely]] return NetworkStatus::Truncated;
    if (!range(container, start, bytes, 1, &segment.data)) [[unlikely]] return NetworkStatus::Truncated;
    if (segment.offset > bytes) [[unlikely]] return NetworkStatus::BadLayout;   // the static part of constants.bin lies inside it
    if (!out.segments.push_back(segment)) [[unlikely]] return NetworkStatus::NoMemory;
  }
  return NetworkStatus::Ok;
}

NetworkStatus qpc_crc(const QpcContainer& qpc, StringView name, uint32_t* crc) {
  const QpcSegment* segment = qpc.find(name);
  if (!segment) return NetworkStatus::NotFound;
  if (segment->data.size() != 4) [[unlikely]] return NetworkStatus::BadLayout;
  *crc = le32_at(segment->data, 0);
  return NetworkStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------- ELF

NetworkStatus elf_section(ConstByteView elf, StringView name, ConstByteView* out) {
  // The ELF header (System V ABI): identification, then the section header table's offset, entry size, count and the name table's index.
  constexpr uint32_t kShtNobits = 8;
  constexpr uint16_t kShnXindex = 0xffff;
  if (elf.size() < 16) [[unlikely]] return NetworkStatus::Truncated;
  if (elf[0] != 0x7f || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') [[unlikely]] return NetworkStatus::BadMagic;
  const uint8_t elf_class = elf[4];
  if ((elf_class != 1 && elf_class != 2) || elf[5] != 1) [[unlikely]] return NetworkStatus::BadVersion;   // ELF32/ELF64, little-endian
  const bool wide = elf_class == 2;
  const uint64_t header_bytes = wide ? 64 : 52;
  if (elf.size() < header_bytes) [[unlikely]] return NetworkStatus::Truncated;
  const uint64_t shoff = wide ? le64_at(elf, 0x28) : le32_at(elf, 0x20);
  const uint16_t shentsize = le16_at(elf, wide ? 0x3a : 0x2e);
  uint64_t shnum = le16_at(elf, wide ? 0x3c : 0x30);
  uint32_t shstrndx = le16_at(elf, wide ? 0x3e : 0x32);
  const uint64_t entry = wide ? 64 : 40;
  if (shoff == 0) return NetworkStatus::NotFound;   // no section headers at all
  if (shentsize < entry) [[unlikely]] return NetworkStatus::BadLayout;
  // Section header fields: name, type, then offset and size (and link for the extended counts).
  struct Fields {
    uint32_t name, type, link;
    uint64_t offset, size;
  };
  auto section = [&](uint64_t index, Fields* f) {
    ConstByteView h;
    if (index > (~uint64_t{0} - shoff) / shentsize || !range(elf, shoff + index * shentsize, 1, entry, &h)) return false;
    f->name = le32_at(h, 0);
    f->type = le32_at(h, 4);
    f->offset = wide ? le64_at(h, 24) : le32_at(h, 16);
    f->size = wide ? le64_at(h, 32) : le32_at(h, 20);
    f->link = le32_at(h, wide ? 40 : 24);
    return true;
  };
  Fields first{};
  if (!section(0, &first)) [[unlikely]] return NetworkStatus::Truncated;
  if (shnum == 0) shnum = first.size;                   // more than 0xff00 sections: the count is in section 0
  if (shstrndx == kShnXindex) shstrndx = first.link;    // and so is the name table's index
  if (shstrndx >= shnum) [[unlikely]] return NetworkStatus::BadLayout;
  Fields names{};
  if (!section(shstrndx, &names)) [[unlikely]] return NetworkStatus::Truncated;
  ConstByteView table;
  if (names.type == kShtNobits || !range(elf, names.offset, names.size, 1, &table)) [[unlikely]] return NetworkStatus::Truncated;
  for (uint64_t i = 1; i < shnum; ++i) {
    Fields f{};
    if (!section(i, &f)) [[unlikely]] return NetworkStatus::Truncated;
    StringView this_name;
    if (!c_string(table, f.name, &this_name)) [[unlikely]] return NetworkStatus::BadLayout;
    if (!this_name.equals(name)) continue;
    if (f.type == kShtNobits) return NetworkStatus::NotFound;
    if (!range(elf, f.offset, f.size, 1, out)) [[unlikely]] return NetworkStatus::Truncated;
    return NetworkStatus::Ok;
  }
  return NetworkStatus::NotFound;
}

// -------------------------------------------------------------------------------------------------------------------------------- metadata

namespace {

NetworkStatus parse_semaphore(ConstByteView v, MdSemaphore* s) {
  s->number = le16_at(v, 0);
  s->value = le16_at(v, 2);
  if (v[4] > static_cast<uint8_t>(MdSemaphoreOp::P) || v[5] > static_cast<uint8_t>(MdSync::Pre)) [[unlikely]] return NetworkStatus::BadLayout;
  s->op = static_cast<MdSemaphoreOp>(v[4]);
  s->sync = static_cast<MdSync>(v[5]);
  s->in_fence = v[6];
  s->out_fence = v[7];
  return NetworkStatus::Ok;
}

NetworkStatus parse_dma_request(ConstByteView section, ConstByteView v, MdDmaRequest* r) {
  const uint64_t semaphores = le64_at(v, 0), doorbells = le64_at(v, 8);
  r->host_offset = le64_at(v, 16);
  r->dev_offset = le64_at(v, 24);
  r->size = le32_at(v, 32);
  r->num = le16_at(v, 36);
  r->mc_id = le16_at(v, 38);
  r->semaphore_count = v[40];
  r->doorbell_count = v[41];
  if (v[42] > static_cast<uint8_t>(MdAddressSpace::Ddr) || v[43] > static_cast<uint8_t>(MdDirection::Out)) [[unlikely]] return NetworkStatus::BadLayout;
  r->space = static_cast<MdAddressSpace>(v[42]);
  r->direction = static_cast<MdDirection>(v[43]);
  r->port_id = le16_at(v, 44);
  ConstByteView ops;
  if (!range(section, semaphores, r->semaphore_count, kSemaphoreOpBytes, &ops)) [[unlikely]] return NetworkStatus::Truncated;
  const uint32_t kept = r->semaphore_count < 4 ? r->semaphore_count : 4;
  for (uint32_t i = 0; i < r->semaphore_count; ++i) {
    MdSemaphore s;
    const NetworkStatus status = parse_semaphore(ops.subview(i * kSemaphoreOpBytes, kSemaphoreOpBytes), &s);
    if (status != NetworkStatus::Ok) [[unlikely]] return status;
    if (i < kept) r->semaphores[i] = s;
  }
  ConstByteView bells;
  if (!range(section, doorbells, r->doorbell_count, kDoorbellOpBytes, &bells)) [[unlikely]] return NetworkStatus::Truncated;
  for (uint32_t i = 0; i < r->doorbell_count; ++i) {
    const ConstByteView d = bells.subview(i * kDoorbellOpBytes, kDoorbellOpBytes);
    if (d[14] > static_cast<uint8_t>(MdDoorbellSize::Bits32)) [[unlikely]] return NetworkStatus::BadLayout;
    if (i == 0) r->doorbell = MdDoorbell{le64_at(d, 0), le32_at(d, 8), le16_at(d, 12), static_cast<MdDoorbellSize>(d[14])};
  }
  return NetworkStatus::Ok;
}

}  // namespace

namespace {

// Everything of `out` back to its empty state, so that a failed parse never leaves the values of an earlier one.
void reset_metadata(NetworkMetadata& out) {
  out.dma_requests.clear();
  out.nsp_multicast.clear();
  out.nsp_multicast_counts.clear();
  out.host_multicast.clear();
  out.threads.clear();
  out.constant_mappings.clear();
  out.major = out.minor = 0;
  out.network_name = StringView();
  out.l2tcm_init = ConstByteView();
  out.semaphore_init = ConstByteView();
  out.l2tcm_init_size = 0;
  out.raw_struct_version_length = 0;
  out.required_fields = 0;
  out.static_shared_ddr = out.dynamic_shared_ddr = out.static_constants = out.dynamic_constants = out.exit_doorbell_offset = out.network_heap = 0;
  out.l2_cached_ddr = out.vtcm = out.l2tcm = 0;
  out.exec_context_major = out.nsps = out.semaphores = 0;
  out.hw_major = out.hw_minor = 0;
  out.static_shared_ddr_ecc = out.dynamic_shared_ddr_ecc = out.static_constants_ecc = out.dynamic_constants_ecc = false;
  out.single_vtcm_page = out.hvx_fp = out.hmx_fp = false;
}

}  // namespace

NetworkStatus parse_metadata(ConstByteView section, NetworkMetadata& out) {
  reset_metadata(out);
  if (section.size() < kMetadataBytes) [[unlikely]] return NetworkStatus::Truncated;
  const ConstByteView h = section.first(kMetadataBytes);
  out.major = le16_at(h, 0);
  out.minor = le16_at(h, 2);
  if (out.major != kMetadataMajor) [[unlikely]] return NetworkStatus::BadVersion;
  const uint64_t name = le64_at(h, 8), semaphore_init = le64_at(h, 16), l2tcm_init = le64_at(h, 24), dma = le64_at(h, 32), nsp_tables = le64_at(h, 40),
                 host_table = le64_at(h, 48), threads = le64_at(h, 56), constants = le64_at(h, 64);
  out.static_shared_ddr = le64_at(h, 72);
  out.dynamic_shared_ddr = le64_at(h, 80);
  out.static_constants = le64_at(h, 88);
  out.dynamic_constants = le64_at(h, 96);
  out.exit_doorbell_offset = le64_at(h, 104);
  out.l2_cached_ddr = le32_at(h, 112);
  const uint32_t l2tcm_init_size = le32_at(h, 116);
  out.exec_context_major = le16_at(h, 120);
  out.nsps = le16_at(h, 122);
  out.semaphores = le16_at(h, 124);
  const uint16_t dma_count = le16_at(h, 126), thread_count = le16_at(h, 128), constant_count = le16_at(h, 130);
  out.hw_major = h[132];
  out.hw_minor = h[133];
  out.static_shared_ddr_ecc = h[134] != 0;
  out.dynamic_shared_ddr_ecc = h[135] != 0;
  out.static_constants_ecc = h[136] != 0;
  out.dynamic_constants_ecc = h[137] != 0;
  out.single_vtcm_page = h[138] != 0;
  out.hvx_fp = h[139] != 0;
  out.hmx_fp = h[140] != 0;
  out.vtcm = le32_at(h, 144);
  out.l2tcm = le32_at(h, 148);
  out.network_heap = le64_at(h, 152);
  if (!c_string(section, name, &out.network_name)) [[unlikely]] return NetworkStatus::Truncated;
  if (l2tcm_init_size > out.l2tcm) [[unlikely]] return NetworkStatus::BadLayout;
  out.l2tcm_init_size = l2tcm_init_size;
  if (semaphore_init != 0 && !range(section, semaphore_init, out.semaphores, 4, &out.semaphore_init)) [[unlikely]] return NetworkStatus::Truncated;
  if (l2tcm_init_size == 0) {
    out.l2tcm_init = ConstByteView();
  } else if (!range(section, l2tcm_init, l2tcm_init_size, 1, &out.l2tcm_init)) [[unlikely]] {
    return NetworkStatus::Truncated;
  }
  // The DMA list of one inference.
  ConstByteView v;
  if (!range(section, dma, dma_count, kDmaRequestBytes, &v)) [[unlikely]] return NetworkStatus::Truncated;
  if (!out.dma_requests.reserve(dma_count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint32_t i = 0; i < dma_count; ++i) {
    MdDmaRequest r;
    const NetworkStatus status = parse_dma_request(section, v.subview(i * kDmaRequestBytes, kDmaRequestBytes), &r);
    if (status != NetworkStatus::Ok) [[unlikely]] return status;
    if (!out.dma_requests.push_back(r)) [[unlikely]] return NetworkStatus::NoMemory;
  }
  // One NSP multicast table per NSP (the unit's reading: the record has no count of its own), then the host's one table.
  if (out.nsps != 0) {
    if (!range(section, nsp_tables, out.nsps, kNspMulticastTableBytes, &v)) [[unlikely]] return NetworkStatus::Truncated;
    if (!out.nsp_multicast_counts.reserve(out.nsps)) [[unlikely]] return NetworkStatus::NoMemory;
    for (uint32_t n = 0; n < out.nsps; ++n) {
      const ConstByteView table = v.subview(n * kNspMulticastTableBytes, kNspMulticastTableBytes);
      const uint16_t entries = le16_at(table, 8);
      ConstByteView e;
      if (!range(section, le64_at(table, 0), entries, kNspMulticastEntryBytes, &e)) [[unlikely]] return NetworkStatus::Truncated;
      if (!out.nsp_multicast_counts.push_back(entries)) [[unlikely]] return NetworkStatus::NoMemory;
      for (uint32_t i = 0; i < entries; ++i) {
        const ConstByteView x = e.subview(i * kNspMulticastEntryBytes, kNspMulticastEntryBytes);
        if (x[16] > static_cast<uint8_t>(MdMulticastSpace::Vtcm)) [[unlikely]] return NetworkStatus::BadLayout;
        const MdMulticastEntry entry{le64_at(x, 0), le32_at(x, 8), le32_at(x, 12), static_cast<MdMulticastSpace>(x[16]), x[17]};
        if (!out.nsp_multicast.push_back(entry)) [[unlikely]] return NetworkStatus::NoMemory;
      }
    }
  }
  if (host_table != 0) {
    if (!range(section, host_table, 1, kHostMulticastTableBytes, &v)) [[unlikely]] return NetworkStatus::Truncated;
    const uint16_t entries = le16_at(v, 8);
    ConstByteView e;
    if (!range(section, le64_at(v, 0), entries, kHostMulticastEntryBytes, &e)) [[unlikely]] return NetworkStatus::Truncated;
    if (!out.host_multicast.reserve(entries)) [[unlikely]] return NetworkStatus::NoMemory;
    for (uint32_t i = 0; i < entries; ++i) {
      const MdHostMulticastEntry entry{le32_at(e, i * 8), le32_at(e, i * 8 + 4)};
      if (!out.host_multicast.push_back(entry)) [[unlikely]] return NetworkStatus::NoMemory;
    }
  }
  if (!range(section, threads, thread_count, kThreadDescriptorBytes, &v)) [[unlikely]] return NetworkStatus::Truncated;
  if (!out.threads.reserve(thread_count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint32_t i = 0; i < thread_count; ++i) {
    const MdThread thread{le64_at(v, i * 16), v[i * 16 + 8]};
    if ((thread.type_mask & ~(kMdThreadHmx | kMdThreadHvx)) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    if (!out.threads.push_back(thread)) [[unlikely]] return NetworkStatus::NoMemory;
  }
  if (!range(section, constants, constant_count, kConstantMappingBytes, &v)) [[unlikely]] return NetworkStatus::Truncated;
  if (!out.constant_mappings.reserve(constant_count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint32_t i = 0; i < constant_count; ++i) {
    const MdConstantMapping mapping{le64_at(v, i * 16), le32_at(v, i * 16 + 8), le32_at(v, i * 16 + 12)};
    if (!out.constant_mappings.push_back(mapping)) [[unlikely]] return NetworkStatus::NoMemory;
  }
  return NetworkStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------- metadata_fb (4)

namespace {

// A FlatBuffers buffer read with the verifier's rules (see parse_metadata_fb). Positions are byte offsets from the start of the buffer; every
// read goes through the bounds-checked view accessors after the range was checked here.
class FlatReader {
 public:
  struct Table {
    uint64_t at = 0, vtable = 0;
    uint16_t vtable_bytes = 0, table_bytes = 0;
  };
  struct Vector {
    uint64_t data = 0;   // the first element
    uint32_t count = 0;
  };

  explicit FlatReader(ConstByteView buffer) : b_(buffer), budget_(buffer.size() / 4 + 1) {}

  ConstByteView bytes() const { return b_; }

  // The root table: the offset at the start of the buffer.
  [[nodiscard]] NetworkStatus root(Table* out) { return table_at(0, out); }

  // The table that the offset stored at `position` points to.
  [[nodiscard]] NetworkStatus table_at(uint64_t position, Table* out) {
    uint64_t at = 0;
    NetworkStatus status = follow(position, &at);
    if (status != NetworkStatus::Ok) [[unlikely]] return status;
    if ((at & 3) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    if (at > b_.size() || b_.size() - at < 4) [[unlikely]] return NetworkStatus::Truncated;
    if (budget_ == 0) [[unlikely]] return NetworkStatus::BadLayout;
    --budget_;
    // soffset_t: the vtable lies at the table's position minus this signed value (before or after the table).
    const int64_t back = static_cast<int32_t>(le32_at(b_, at));
    const int64_t vtable = static_cast<int64_t>(at) - back;
    if (vtable < 0 || static_cast<uint64_t>(vtable) > b_.size() || b_.size() - static_cast<uint64_t>(vtable) < 4) [[unlikely]]
      return NetworkStatus::Truncated;
    if ((vtable & 1) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    Table t;
    t.at = at;
    t.vtable = static_cast<uint64_t>(vtable);
    t.vtable_bytes = le16_at(b_, t.vtable);
    t.table_bytes = le16_at(b_, t.vtable + 2);
    if (t.vtable_bytes < 4 || (t.vtable_bytes & 1) != 0 || t.table_bytes < 4) [[unlikely]] return NetworkStatus::BadLayout;
    if (b_.size() - t.vtable < t.vtable_bytes || b_.size() - t.at < t.table_bytes) [[unlikely]] return NetworkStatus::Truncated;
    *out = t;
    return NetworkStatus::Ok;
  }

  // The position of field `id` of `table` (`bytes` wide), or 0 when the field is absent (a vtable too short for it, or a zero slot).
  [[nodiscard]] NetworkStatus slot(const Table& table, uint16_t id, uint8_t bytes, uint64_t* position) const {
    *position = 0;
    const uint32_t entry = 4 + 2 * uint32_t{id};
    if (entry + 2 > table.vtable_bytes) return NetworkStatus::Ok;   // written by an older schema: the field is missing
    const uint16_t offset = le16_at(b_, table.vtable + entry);
    if (offset == 0) return NetworkStatus::Ok;
    if (offset < 4 || uint32_t{offset} + bytes > table.table_bytes) [[unlikely]] return NetworkStatus::BadLayout;
    const uint64_t at = table.at + offset;
    if ((at & (bytes - 1)) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    *position = at;
    return NetworkStatus::Ok;
  }

  // A scalar field, 0 when absent.
  [[nodiscard]] NetworkStatus scalar(const Table& table, uint16_t id, uint8_t bytes, uint64_t* value) const {
    uint64_t at = 0;
    *value = 0;
    const NetworkStatus status = slot(table, id, bytes, &at);
    if (status != NetworkStatus::Ok || at == 0) return status;
    uint64_t v = 0;
    for (uint8_t i = 0; i < bytes; ++i) v |= uint64_t{b_[at + i]} << (8 * i);
    *value = v;
    return NetworkStatus::Ok;
  }

  // A vector field of `unit`-byte elements (4 for offsets to tables or strings); `present` false and an empty vector when absent.
  [[nodiscard]] NetworkStatus vector(const Table& table, uint16_t id, uint64_t unit, bool* present, Vector* out) {
    uint64_t at = 0;
    *present = false;
    *out = Vector{};
    NetworkStatus status = slot(table, id, 4, &at);
    if (status != NetworkStatus::Ok || at == 0) return status;
    uint64_t start = 0;
    status = follow(at, &start);
    if (status != NetworkStatus::Ok) [[unlikely]] return status;
    if ((start & 3) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    if (start > b_.size() || b_.size() - start < 4) [[unlikely]] return NetworkStatus::Truncated;
    const uint32_t count = le32_at(b_, start);
    ConstByteView elements;
    if (!range(b_, start + 4, count, unit, &elements)) [[unlikely]] return NetworkStatus::Truncated;
    if (unit > 4 && ((start + 4) & (unit - 1)) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    *present = true;
    *out = Vector{start + 4, count};
    return NetworkStatus::Ok;
  }

  // A table field; `present` false when absent.
  [[nodiscard]] NetworkStatus table_field(const Table& table, uint16_t id, bool* present, Table* out) {
    uint64_t at = 0;
    *present = false;
    const NetworkStatus status = slot(table, id, 4, &at);
    if (status != NetworkStatus::Ok || at == 0) return status;
    *present = true;
    return table_at(at, out);
  }

  // The string that the offset stored at `position` points to (without its NUL).
  [[nodiscard]] NetworkStatus string_at(uint64_t position, StringView* out) const {
    uint64_t start = 0;
    const NetworkStatus status = follow(position, &start);
    if (status != NetworkStatus::Ok) [[unlikely]] return status;
    if ((start & 3) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    if (start > b_.size() || b_.size() - start < 4) [[unlikely]] return NetworkStatus::Truncated;
    const uint32_t length = le32_at(b_, start);
    ConstByteView text;
    if (!range(b_, start + 4, uint64_t{length} + 1, 1, &text)) [[unlikely]] return NetworkStatus::Truncated;
    if (text[length] != 0) [[unlikely]] return NetworkStatus::BadLayout;
    *out = chars_of(text.first(length));
    return NetworkStatus::Ok;
  }

  // A string field; an empty view when absent.
  [[nodiscard]] NetworkStatus string_field(const Table& table, uint16_t id, StringView* out) const {
    uint64_t at = 0;
    *out = StringView();
    const NetworkStatus status = slot(table, id, 4, &at);
    if (status != NetworkStatus::Ok || at == 0) return status;
    return string_at(at, out);
  }

  // Element `index` of a vector of tables.
  [[nodiscard]] NetworkStatus element(const Vector& vector, uint32_t index, Table* out) { return table_at(vector.data + 4 * uint64_t{index}, out); }

 private:
  // A uoffset_t at `position`: the target is position + the value. Zero (pointing at itself) and values of 2^31 and above are refused.
  [[nodiscard]] NetworkStatus follow(uint64_t position, uint64_t* target) const {
    if ((position & 3) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    if (position > b_.size() || b_.size() - position < 4) [[unlikely]] return NetworkStatus::Truncated;
    const uint32_t offset = le32_at(b_, position);
    if (offset == 0 || offset >= 0x80000000u) [[unlikely]] return NetworkStatus::BadLayout;
    if (offset > b_.size() - position) [[unlikely]] return NetworkStatus::Truncated;
    *target = position + offset;
    return NetworkStatus::Ok;
  }

  ConstByteView b_;
  uint64_t budget_;   // tables still allowed to be visited
};

// One status check per read: the reads below stop at the first failure.
#define QCOM_AIC_FB_TRY(expression)                                     \
  do {                                                                  \
    const NetworkStatus qcom_aic_fb_status = (expression);              \
    if (qcom_aic_fb_status != NetworkStatus::Ok) [[unlikely]] return qcom_aic_fb_status; \
  } while (0)

bool known_field(StringView name) {
  for (const char* known : mdfb::kKnownFields)
    if (name.equals(known)) return true;
  return false;
}

NetworkStatus fb_semaphore(FlatReader& r, const FlatReader::Table& t, MdSemaphore* s) {
  using F = mdfb::AICMDSemaphoreOp;
  uint64_t number = 0, value = 0, op = 0, sync = 0, in = 0, out = 0;
  QCOM_AIC_FB_TRY(r.scalar(t, F::kSemNum, F::kSemNumBytes, &number));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kSemValue, F::kSemValueBytes, &value));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kSemOp, F::kSemOpBytes, &op));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kPreOrPost, F::kPreOrPostBytes, &sync));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kInSyncFence, F::kInSyncFenceBytes, &in));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kOutSyncFence, F::kOutSyncFenceBytes, &out));
  if (op > static_cast<uint8_t>(MdSemaphoreOp::P) || sync > static_cast<uint8_t>(MdSync::Pre)) [[unlikely]] return NetworkStatus::BadLayout;
  s->number = static_cast<uint16_t>(number);
  s->value = static_cast<uint16_t>(value);
  s->op = static_cast<MdSemaphoreOp>(op);
  s->sync = static_cast<MdSync>(sync);
  s->in_fence = static_cast<uint8_t>(in);
  s->out_fence = static_cast<uint8_t>(out);
  return NetworkStatus::Ok;
}

NetworkStatus fb_doorbell(FlatReader& r, const FlatReader::Table& t, MdDoorbell* d) {
  using F = mdfb::AICMDDoorbellOp;
  uint64_t offset = 0, data = 0, mc = 0, size = 0;
  QCOM_AIC_FB_TRY(r.scalar(t, F::kOffset, F::kOffsetBytes, &offset));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kData, F::kDataBytes, &data));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kMcId, F::kMcIdBytes, &mc));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kSize, F::kSizeBytes, &size));
  if (size > static_cast<uint8_t>(MdDoorbellSize::Bits32)) [[unlikely]] return NetworkStatus::BadLayout;
  *d = MdDoorbell{offset, static_cast<uint32_t>(data), static_cast<uint16_t>(mc), static_cast<MdDoorbellSize>(size)};
  return NetworkStatus::Ok;
}

NetworkStatus fb_dma_request(FlatReader& r, const FlatReader::Table& t, MdDmaRequest* q) {
  using F = mdfb::AICMDDMARequest;
  uint64_t host = 0, dev = 0, size = 0, num = 0, mc = 0, space = 0, inout = 0, port = 0;
  QCOM_AIC_FB_TRY(r.scalar(t, F::kHostOffset, F::kHostOffsetBytes, &host));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kDevOffset, F::kDevOffsetBytes, &dev));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kSize, F::kSizeBytes, &size));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kNum, F::kNumBytes, &num));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kMcId, F::kMcIdBytes, &mc));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kDevAddrSpace, F::kDevAddrSpaceBytes, &space));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kInOut, F::kInOutBytes, &inout));
  QCOM_AIC_FB_TRY(r.scalar(t, F::kPortId, F::kPortIdBytes, &port));
  if (space > static_cast<uint8_t>(MdAddressSpace::Ddr) || inout > static_cast<uint8_t>(MdDirection::Out)) [[unlikely]] return NetworkStatus::BadLayout;
  q->host_offset = host;
  q->dev_offset = dev;
  q->size = static_cast<uint32_t>(size);
  q->num = static_cast<uint16_t>(num);
  q->mc_id = static_cast<uint16_t>(mc);
  q->space = static_cast<MdAddressSpace>(space);
  q->direction = static_cast<MdDirection>(inout);
  q->port_id = static_cast<uint16_t>(port);
  bool present = false;
  FlatReader::Vector v;
  QCOM_AIC_FB_TRY(r.vector(t, F::kSemaphoreOps, 4, &present, &v));
  if (v.count > 0xff) [[unlikely]] return NetworkStatus::Unsupported;   // numSemaphoreOps is a byte in the raw record
  q->semaphore_count = static_cast<uint8_t>(v.count);
  for (uint32_t i = 0; i < v.count; ++i) {
    FlatReader::Table e;
    MdSemaphore s;
    QCOM_AIC_FB_TRY(r.element(v, i, &e));
    QCOM_AIC_FB_TRY(fb_semaphore(r, e, &s));
    if (i < 4) q->semaphores[i] = s;   // the first four (more: Unsupported when slices are built)
  }
  QCOM_AIC_FB_TRY(r.vector(t, F::kDoorbellOps, 4, &present, &v));
  if (v.count > 0xff) [[unlikely]] return NetworkStatus::Unsupported;
  q->doorbell_count = static_cast<uint8_t>(v.count);
  for (uint32_t i = 0; i < v.count; ++i) {
    FlatReader::Table e;
    MdDoorbell d;
    QCOM_AIC_FB_TRY(r.element(v, i, &e));
    QCOM_AIC_FB_TRY(fb_doorbell(r, e, &d));
    if (i == 0) q->doorbell = d;
  }
  return NetworkStatus::Ok;
}

NetworkStatus fb_nsp_tables(FlatReader& r, const FlatReader::Table& root, NetworkMetadata& out) {
  using F = mdfb::AICMDNSPMulticastEntryTable;
  using E = mdfb::AICMDNSPMulticastEntry;
  bool present = false;
  FlatReader::Vector tables;
  QCOM_AIC_FB_TRY(r.vector(root, mdfb::Metadata::kNspMulticastTables, 4, &present, &tables));
  if (!out.nsp_multicast_counts.reserve(tables.count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint32_t n = 0; n < tables.count; ++n) {
    FlatReader::Table table;
    FlatReader::Vector entries;
    QCOM_AIC_FB_TRY(r.element(tables, n, &table));
    QCOM_AIC_FB_TRY(r.vector(table, F::kMulticastEntries, 4, &present, &entries));
    if (entries.count > 0xffff) [[unlikely]] return NetworkStatus::Unsupported;   // numMulticastEntries is 16 bits in the raw record
    if (!out.nsp_multicast_counts.push_back(static_cast<uint16_t>(entries.count))) [[unlikely]] return NetworkStatus::NoMemory;
    for (uint32_t i = 0; i < entries.count; ++i) {
      FlatReader::Table e;
      uint64_t base = 0, mask = 0, size = 0, space = 0, dynamic = 0;
      QCOM_AIC_FB_TRY(r.element(entries, i, &e));
      QCOM_AIC_FB_TRY(r.scalar(e, E::kBaseAddrOffset, E::kBaseAddrOffsetBytes, &base));
      QCOM_AIC_FB_TRY(r.scalar(e, E::kMask, E::kMaskBytes, &mask));
      QCOM_AIC_FB_TRY(r.scalar(e, E::kSize, E::kSizeBytes, &size));
      QCOM_AIC_FB_TRY(r.scalar(e, E::kAddrSpace, E::kAddrSpaceBytes, &space));
      QCOM_AIC_FB_TRY(r.scalar(e, E::kDynamic, E::kDynamicBytes, &dynamic));
      if (space > static_cast<uint8_t>(MdMulticastSpace::Vtcm)) [[unlikely]] return NetworkStatus::BadLayout;
      const MdMulticastEntry entry{base, static_cast<uint32_t>(mask), static_cast<uint32_t>(size), static_cast<MdMulticastSpace>(space),
                                   static_cast<uint8_t>(dynamic)};
      if (!out.nsp_multicast.push_back(entry)) [[unlikely]] return NetworkStatus::NoMemory;
    }
  }
  return NetworkStatus::Ok;
}

NetworkStatus fb_host_table(FlatReader& r, const FlatReader::Table& root, NetworkMetadata& out) {
  using E = mdfb::AICMDHostMulticastEntry;
  bool present = false;
  FlatReader::Table table;
  QCOM_AIC_FB_TRY(r.table_field(root, mdfb::Metadata::kHostMulticastTable, &present, &table));
  if (!present) return NetworkStatus::Ok;   // no host multicast entries
  FlatReader::Vector entries;
  QCOM_AIC_FB_TRY(r.vector(table, mdfb::AICMDHostMulticastEntryTable::kMulticastEntries, 4, &present, &entries));
  if (entries.count > 0xffff) [[unlikely]] return NetworkStatus::Unsupported;
  if (!out.host_multicast.reserve(entries.count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint32_t i = 0; i < entries.count; ++i) {
    FlatReader::Table e;
    uint64_t mask = 0, size = 0;
    QCOM_AIC_FB_TRY(r.element(entries, i, &e));
    QCOM_AIC_FB_TRY(r.scalar(e, E::kMask, E::kMaskBytes, &mask));
    QCOM_AIC_FB_TRY(r.scalar(e, E::kSize, E::kSizeBytes, &size));
    if (!out.host_multicast.push_back(MdHostMulticastEntry{static_cast<uint32_t>(mask), static_cast<uint32_t>(size)})) [[unlikely]]
      return NetworkStatus::NoMemory;
  }
  return NetworkStatus::Ok;
}

NetworkStatus fb_threads_and_constants(FlatReader& r, const FlatReader::Table& root, NetworkMetadata& out) {
  using T = mdfb::AICMDThreadDescriptor;
  using C = mdfb::AICMDConstantMapping;
  bool present = false;
  FlatReader::Vector v;
  QCOM_AIC_FB_TRY(r.vector(root, mdfb::Metadata::kThreadDescriptors, 4, &present, &v));
  if (v.count > 0xffff) [[unlikely]] return NetworkStatus::Unsupported;   // numThreadDescriptors
  if (!out.threads.reserve(v.count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint32_t i = 0; i < v.count; ++i) {
    FlatReader::Table e;
    uint64_t entry = 0, type = 0;
    QCOM_AIC_FB_TRY(r.element(v, i, &e));
    QCOM_AIC_FB_TRY(r.scalar(e, T::kEntryPoint, T::kEntryPointBytes, &entry));
    QCOM_AIC_FB_TRY(r.scalar(e, T::kTypeMask, T::kTypeMaskBytes, &type));
    if ((type & ~uint64_t{kMdThreadHmx | kMdThreadHvx}) != 0) [[unlikely]] return NetworkStatus::BadLayout;
    if (!out.threads.push_back(MdThread{entry, static_cast<uint8_t>(type)})) [[unlikely]] return NetworkStatus::NoMemory;
  }
  QCOM_AIC_FB_TRY(r.vector(root, mdfb::Metadata::kConstantMappings, 4, &present, &v));
  if (v.count > 0xffff) [[unlikely]] return NetworkStatus::Unsupported;   // numConstantMappings
  if (!out.constant_mappings.reserve(v.count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint32_t i = 0; i < v.count; ++i) {
    FlatReader::Table e;
    uint64_t base = 0, mask = 0, size = 0;
    QCOM_AIC_FB_TRY(r.element(v, i, &e));
    QCOM_AIC_FB_TRY(r.scalar(e, C::kConstantDataBaseOffset, C::kConstantDataBaseOffsetBytes, &base));
    QCOM_AIC_FB_TRY(r.scalar(e, C::kCoreMask, C::kCoreMaskBytes, &mask));
    QCOM_AIC_FB_TRY(r.scalar(e, C::kSize, C::kSizeBytes, &size));
    if (!out.constant_mappings.push_back(MdConstantMapping{base, static_cast<uint32_t>(mask), static_cast<uint32_t>(size)})) [[unlikely]]
      return NetworkStatus::NoMemory;
  }
  return NetworkStatus::Ok;
}

// The scalars of the root table.
NetworkStatus fb_scalars(FlatReader& r, const FlatReader::Table& t, NetworkMetadata& out) {
  using M = mdfb::Metadata;
  uint64_t v = 0;
  QCOM_AIC_FB_TRY(r.scalar(t, M::kVersionMajor, M::kVersionMajorBytes, &v));
  out.major = static_cast<uint16_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kVersionMinor, M::kVersionMinorBytes, &v));
  out.minor = static_cast<uint16_t>(v);
  if (out.major != kMetadataMajor) [[unlikely]] return NetworkStatus::BadVersion;
  QCOM_AIC_FB_TRY(r.scalar(t, M::kStaticSharedDDRSize, M::kStaticSharedDDRSizeBytes, &out.static_shared_ddr));
  QCOM_AIC_FB_TRY(r.scalar(t, M::kDynamicSharedDDRSize, M::kDynamicSharedDDRSizeBytes, &out.dynamic_shared_ddr));
  QCOM_AIC_FB_TRY(r.scalar(t, M::kStaticConstantsSize, M::kStaticConstantsSizeBytes, &out.static_constants));
  QCOM_AIC_FB_TRY(r.scalar(t, M::kDynamicConstantsSize, M::kDynamicConstantsSizeBytes, &out.dynamic_constants));
  QCOM_AIC_FB_TRY(r.scalar(t, M::kExitDoorbellOffset, M::kExitDoorbellOffsetBytes, &out.exit_doorbell_offset));
  QCOM_AIC_FB_TRY(r.scalar(t, M::kNetworkHeapSize, M::kNetworkHeapSizeBytes, &out.network_heap));
  QCOM_AIC_FB_TRY(r.scalar(t, M::kRawStructVersionLength, M::kRawStructVersionLengthBytes, &out.raw_struct_version_length));
  QCOM_AIC_FB_TRY(r.scalar(t, M::kL2CachedDDRSize, M::kL2CachedDDRSizeBytes, &v));
  out.l2_cached_ddr = static_cast<uint32_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kL2TCMInitSize, M::kL2TCMInitSizeBytes, &v));
  out.l2tcm_init_size = static_cast<uint32_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kVTCMSize, M::kVTCMSizeBytes, &v));
  out.vtcm = static_cast<uint32_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kL2TCMSize, M::kL2TCMSizeBytes, &v));
  out.l2tcm = static_cast<uint32_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kExecContextMajorVersion, M::kExecContextMajorVersionBytes, &v));
  out.exec_context_major = static_cast<uint16_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kNumNSPs, M::kNumNSPsBytes, &v));
  out.nsps = static_cast<uint16_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kNumSemaphores, M::kNumSemaphoresBytes, &v));
  out.semaphores = static_cast<uint16_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kHwVersionMajor, M::kHwVersionMajorBytes, &v));
  out.hw_major = static_cast<uint8_t>(v);
  QCOM_AIC_FB_TRY(r.scalar(t, M::kHwVersionMinor, M::kHwVersionMinorBytes, &v));
  out.hw_minor = static_cast<uint8_t>(v);
  // The flags: any nonzero byte is set, as in the raw record.
  struct Flag {
    uint16_t id;
    uint8_t bytes;
    bool* to;
  };
  const Flag flags[] = {
      {M::kStaticSharedDDRECCEnabled, M::kStaticSharedDDRECCEnabledBytes, &out.static_shared_ddr_ecc},
      {M::kDynamicSharedDDRECCEnabled, M::kDynamicSharedDDRECCEnabledBytes, &out.dynamic_shared_ddr_ecc},
      {M::kStaticConstantsECCEnabled, M::kStaticConstantsECCEnabledBytes, &out.static_constants_ecc},
      {M::kDynamicConstantsECCEnabled, M::kDynamicConstantsECCEnabledBytes, &out.dynamic_constants_ecc},
      {M::kSingleVTCMPage, M::kSingleVTCMPageBytes, &out.single_vtcm_page},
      {M::kHasHvxFP, M::kHasHvxFPBytes, &out.hvx_fp},
      {M::kHasHmxFP, M::kHasHmxFPBytes, &out.hmx_fp},
  };
  for (const Flag& flag : flags) {
    QCOM_AIC_FB_TRY(r.scalar(t, flag.id, flag.bytes, &v));
    *flag.to = v != 0;
  }
  return NetworkStatus::Ok;
}

NetworkStatus parse_metadata_fb_into(ConstByteView section, NetworkMetadata& out) {
  using M = mdfb::Metadata;
  FlatReader r(section);
  FlatReader::Table root;
  QCOM_AIC_FB_TRY(r.root(&root));
  QCOM_AIC_FB_TRY(fb_scalars(r, root, out));
  // The runtime's compatibility check: every field the writer marked as required must be one this reader knows.
  bool present = false;
  FlatReader::Vector v;
  QCOM_AIC_FB_TRY(r.vector(root, M::kRequiredFields, 4, &present, &v));
  for (uint32_t i = 0; i < v.count; ++i) {
    StringView name;
    QCOM_AIC_FB_TRY(r.string_at(v.data + 4 * uint64_t{i}, &name));
    if (!known_field(name)) [[unlikely]] return NetworkStatus::Unsupported;
  }
  out.required_fields = v.count;
  QCOM_AIC_FB_TRY(r.string_field(root, M::kNetworkName, &out.network_name));
  if (out.l2tcm_init_size > out.l2tcm) [[unlikely]] return NetworkStatus::BadLayout;
  QCOM_AIC_FB_TRY(r.vector(root, M::kL2TCMInitState, 1, &present, &v));
  if (v.count > out.l2tcm_init_size) [[unlikely]] return NetworkStatus::BadLayout;   // the runtime's buffer holds L2TCMInitSize bytes
  out.l2tcm_init = v.count == 0 ? ConstByteView() : r.bytes().subview(v.data, v.count);
  QCOM_AIC_FB_TRY(r.vector(root, M::kSemaphoreInitState, 4, &present, &v));
  out.semaphore_init = v.count == 0 ? ConstByteView() : r.bytes().subview(v.data, uint64_t{v.count} * 4);
  QCOM_AIC_FB_TRY(r.vector(root, M::kDmaRequests, 4, &present, &v));
  if (v.count > 0xffff) [[unlikely]] return NetworkStatus::Unsupported;   // numDMARequests
  if (!out.dma_requests.reserve(v.count)) [[unlikely]] return NetworkStatus::NoMemory;
  for (uint32_t i = 0; i < v.count; ++i) {
    FlatReader::Table e;
    MdDmaRequest request;
    QCOM_AIC_FB_TRY(r.element(v, i, &e));
    QCOM_AIC_FB_TRY(fb_dma_request(r, e, &request));
    if (!out.dma_requests.push_back(request)) [[unlikely]] return NetworkStatus::NoMemory;
  }
  QCOM_AIC_FB_TRY(fb_nsp_tables(r, root, out));
  QCOM_AIC_FB_TRY(fb_host_table(r, root, out));
  return fb_threads_and_constants(r, root, out);
}

#undef QCOM_AIC_FB_TRY

}  // namespace

NetworkStatus parse_metadata_fb(ConstByteView section, NetworkMetadata& out) {
  reset_metadata(out);
  const NetworkStatus status = parse_metadata_fb_into(section, out);
  if (status != NetworkStatus::Ok) [[unlikely]] reset_metadata(out);
  return status;
}

NetworkStatus parse_network_metadata(ConstByteView elf, NetworkMetadata& out) {
  ConstByteView section;
  NetworkStatus status = elf_section(elf, "metadata_fb", &section);
  if (status == NetworkStatus::Ok) return parse_metadata_fb(section, out);
  if (status != NetworkStatus::NotFound) [[unlikely]] return status;
  status = elf_section(elf, "metadata", &section);
  if (status != NetworkStatus::Ok) [[unlikely]] return status;
  return parse_metadata(section, out);
}

// -------------------------------------------------------------------------------------------------------------------------------- 9.5 slices

bool dma_card_address(const MdDmaRequest& request, const NetworkBases& bases, uint64_t* address) {
  uint64_t base = bases.static_ddr_base;
  if (request.space == MdAddressSpace::Multicast) {
    if (__builtin_add_overflow(bases.mcid_base, uint64_t{request.mc_id} * kMcidWindowBytes, &base)) [[unlikely]] return false;
  }
  return !__builtin_add_overflow(base, request.dev_offset, address);
}

bool doorbell_card_address(const MdDoorbell& doorbell, const NetworkBases& bases, uint64_t* address) {
  uint64_t base = 0;
  if (__builtin_add_overflow(bases.mcid_base, uint64_t{doorbell.mc_id} * kMcidWindowBytes, &base)) [[unlikely]] return false;
  return !__builtin_add_overflow(base, doorbell.offset, address);
}

NetworkStatus metadata_slices(const NetworkMetadata& metadata, const NetworkBases& bases, uint16_t buffer, MdDirection direction,
                              List<dbc::Slice>& out) {
  out.clear();
  // 11.6: the doorbell width from the metadata size code (8-bit 0, 16-bit 1, 32-bit 2) as the bit count a slice carries.
  constexpr uint32_t kDoorbellBits[] = {8, 16, 32};
  for (const MdDmaRequest& r : metadata.dma_requests) {
    if (r.num != buffer || r.direction != direction) continue;
    if (r.semaphore_count > 4 || r.doorbell_count > 1) [[unlikely]] return NetworkStatus::Unsupported;
    dbc::Slice s;
    s.offset = r.host_offset;
    s.size = r.size;
    if (!dma_card_address(r, bases, &s.dev_addr)) [[unlikely]] return NetworkStatus::BadLayout;
    if (r.doorbell_count == 1) {
      if (!doorbell_card_address(r.doorbell, bases, &s.db_addr)) [[unlikely]] return NetworkStatus::BadLayout;
      s.db_data = r.doorbell.data;
      s.db_len = kDoorbellBits[static_cast<uint8_t>(r.doorbell.size)];
    }
    for (uint32_t i = 0; i < r.semaphore_count; ++i) {
      const MdSemaphore& m = r.semaphores[i];
      if (m.number > dbc::kSemIndexMax || m.value > dbc::kSemValueMax) [[unlikely]] return NetworkStatus::BadLayout;
      dbc::Semaphore& sem = s.sem[i];
      sem.index = static_cast<uint8_t>(m.number);
      sem.value = m.value;
      sem.command = static_cast<uint8_t>(m.op);   // the metadata opcodes are the DBC's semaphore commands (10.4): NOP to P (WaitGt0)
      sem.presync = m.sync == MdSync::Pre;
      sem.flags = static_cast<uint8_t>((m.in_fence ? dbc::kSemFenceInbound : 0) | (m.out_fence ? dbc::kSemFenceOutbound : 0));
    }
    if (!out.push_back(s)) [[unlikely]] return NetworkStatus::NoMemory;
  }
  return NetworkStatus::Ok;
}

}  // namespace hardware::qcom_aic
