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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTableLayouts.hpp"

namespace hardware::amd_fw {

using swsmu::Backend;

namespace {

static_assert(sizeof(smutables::kBackendInterface) == swsmu::kBackendCount, "one interface slot per swsmu back end");
static_assert(static_cast<uint8_t>(smutables::FieldKind::Struct) == static_cast<uint8_t>(SmuFieldKind::Struct));

const smutables::Interface* interface_of(Backend backend) {
  const uint32_t index = static_cast<uint32_t>(backend);
  if (index >= swsmu::kBackendCount) [[unlikely]] return nullptr;
  const uint8_t slot = smutables::kBackendInterface[index];
  if (slot >= smutables::kInterfaceCount) return nullptr;
  return &smutables::kInterfaces[slot];
}

ArrayView<const smutables::TableBuffer> tables_of(const smutables::Interface& i) {
  return ArrayView<const smutables::TableBuffer>(smutables::kTableBuffers, smutables::kTableBufferCount).subview(i.first_table, i.table_count);
}

const smutables::TableBuffer* find_table(Backend backend, uint8_t generic) {
  const smutables::Interface* i = interface_of(backend);
  if (!i) [[unlikely]] return nullptr;
  for (const smutables::TableBuffer& t : tables_of(*i)) {
    if (t.table == generic) return &t;
  }
  return nullptr;
}

SmuTableSize size_kind(smutables::TableSize s) {
  switch (s) {
    case smutables::TableSize::Fixed: return SmuTableSize::Fixed;
    case smutables::TableSize::Tool: return SmuTableSize::Tool;
    case smutables::TableSize::Variable: return SmuTableSize::Variable;
    case smutables::TableSize::Undocumented: return SmuTableSize::Undocumented;
  }
  return SmuTableSize::Undocumented;
}

bool is_name(const char* name, StringView wanted) { return StringView(name) == wanted; }

}  // namespace

const char* swsmu_interface_header(Backend backend) {
  const smutables::Interface* i = interface_of(backend);
  return i ? i->header : nullptr;
}

bool swsmu_table(Backend backend, swsmu::Table table, SmuTableInfo* out) {
  const uint32_t generic = static_cast<uint32_t>(table);
  if (generic >= swsmu::kTableCount) [[unlikely]] return false;
  const smutables::TableBuffer* t = find_table(backend, static_cast<uint8_t>(generic));
  if (!t) return false;
  out->bytes = t->bytes;
  out->size = size_kind(t->size);
  out->vram_only = t->vram_only;
  out->type = t->type;
  return true;
}

bool swsmu_combo_pptable(Backend backend, uint32_t* bytes) {
  const smutables::Interface* i = interface_of(backend);
  if (!i) [[unlikely]] return false;
  for (const smutables::TableBuffer& t : tables_of(*i)) {
    if (is_name(t.name, "COMBO_PPTABLE")) {
      *bytes = t.bytes;
      return true;
    }
  }
  return false;
}

IfVersionCheck check_driver_if_version(Backend backend, uint32_t firmware_version) {
  const smutables::Interface* i = interface_of(backend);
  if (!i || !i->has_driver_if_version) return IfVersionCheck::Unknown;
  return i->driver_if_version == firmware_version ? IfVersionCheck::Match : IfVersionCheck::Mismatch;
}

SmuStatus check_table_transfer(Backend backend, swsmu::Table table, uint64_t bytes, uint64_t driver_table_bytes) {
  SmuTableInfo info;
  if (!swsmu_table(backend, table, &info)) [[unlikely]] return SmuStatus::NotSupported;
  if (bytes == 0 || bytes > driver_table_bytes) [[unlikely]] return SmuStatus::InvalidArgument;
  if (info.size == SmuTableSize::Tool) [[unlikely]] return SmuStatus::NotSupported;   // the tool table is never transferred through the driver table
  if (info.size == SmuTableSize::Fixed && bytes != info.bytes) [[unlikely]] return SmuStatus::InvalidArgument;
  return SmuStatus::Ok;
}

bool driver_table_plan(Backend backend, bool apu, uint64_t runtime_bytes, DriverTablePlan* out) {
  const smutables::Interface* i = interface_of(backend);
  if (!i) [[unlikely]] return false;
  // The 13.0.6-class APU has no tool table (6.8).
  const bool no_tool = apu && (backend == Backend::Smu13_0_6 || backend == Backend::Smu13_0_12);
  DriverTablePlan plan;
  bool any_vram_only = false;
  uint64_t largest = 0;
  for (const smutables::TableBuffer& t : tables_of(*i)) {
    if (t.size == smutables::TableSize::Tool) {
      if (no_tool) continue;
      plan.has_tool_table = true;
      plan.tool_bytes = t.bytes;
      any_vram_only |= t.vram_only;
      continue;
    }
    any_vram_only |= t.vram_only;
    if (t.size == smutables::TableSize::Fixed) {
      largest = t.bytes > largest ? t.bytes : largest;
    } else {
      plan.runtime_sized = true;
    }
  }
  if (plan.runtime_sized) {
    if (runtime_bytes == 0) [[unlikely]] return false;
    largest = runtime_bytes > largest ? runtime_bytes : largest;
  }
  if (largest == 0 || largest > (uint64_t{1} << 32)) [[unlikely]] return false;
  plan.bytes = (largest + kDriverTableAlignment - 1) & ~(kDriverTableAlignment - 1);
  plan.placement = any_vram_only ? Placement::Vram : Placement::VramOrGtt;
  *out = plan;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ fields

namespace {

// One path segment: a name and up to three indices.
struct Segment {
  StringView name;
  uint64_t index[3] = {};
  uint8_t indices = 0;
};

bool parse_segment(StringView text, Segment* out) {
  uint64_t open = 0;
  while (open < text.size() && text[open] != '[') ++open;
  Segment s;
  s.name = text.first(open);
  if (s.name.empty()) [[unlikely]] return false;
  StringView rest = text.without_prefix(open);
  while (!rest.empty()) {
    if (rest[0] != '[' || s.indices == 3) [[unlikely]] return false;
    uint64_t close = 1;
    while (close < rest.size() && rest[close] != ']') ++close;
    if (close >= rest.size() || close == 1) [[unlikely]] return false;
    if (!rest.substr(1, close - 1).parse_uint(&s.index[s.indices])) [[unlikely]] return false;
    ++s.indices;
    rest = rest.without_prefix(close + 1);
  }
  *out = s;
  return true;
}

const smutables::Field* field_in(uint16_t type, StringView name) {
  if (type >= smutables::kStructCount) [[unlikely]] return nullptr;
  const smutables::Struct& st = smutables::kStructs[type];
  const ArrayView<const smutables::Field> fields =
      ArrayView<const smutables::Field>(smutables::kFields, smutables::kFieldCount).subview(st.first_field, st.field_count);
  for (const smutables::Field& f : fields) {
    if (is_name(f.name, name)) return &f;
  }
  return nullptr;
}

}  // namespace

namespace {

// A dotted path from the structure `root` (a kStructs index).
bool resolve_field(uint16_t root, StringView path, SmuField* out) {
  uint16_t type = root;
  uint64_t offset = 0;
  SmuField result;
  bool have = false;
  StringView rest = path;
  while (!rest.empty()) {
    if (have && result.kind != SmuFieldKind::Struct) [[unlikely]] return false;   // a scalar has no members
    if (have && result.elements != 1) [[unlikely]] return false;                  // index the array before descending into it
    if (have) type = result.type;
    StringView text, after;
    if (!rest.split_once('.', &text, &after)) {
      text = rest;
      after = StringView();
    } else if (after.empty()) [[unlikely]] {
      return false;
    }
    Segment segment;
    if (!parse_segment(text, &segment)) [[unlikely]] return false;
    const smutables::Field* f = field_in(type, segment.name);
    if (!f) [[unlikely]] return false;
    // The array dimensions: d0 x inner[0] x inner[1] = count.
    const uint64_t d1 = f->inner[0], d2 = f->inner[1];
    if (d1 == 0 || d2 == 0 || f->count % (d1 * d2) != 0) [[unlikely]] return false;
    const uint64_t dims[3] = {f->count / (d1 * d2), d1, d2};
    uint64_t element = 0, span = f->count;
    for (uint8_t k = 0; k < segment.indices; ++k) {
      if (segment.index[k] >= dims[k]) [[unlikely]] return false;
      span /= dims[k];
      element += segment.index[k] * span;
    }
    offset += f->offset + element * f->element_bytes;
    if (offset > UINT32_MAX) [[unlikely]] return false;
    result.offset = static_cast<uint32_t>(offset);
    result.element_bytes = f->element_bytes;
    result.elements = static_cast<uint32_t>(span);
    result.kind = static_cast<SmuFieldKind>(f->kind);
    result.bit_low = f->bit_low;
    result.bit_width = f->bit_width;
    result.type = f->type;
    have = true;
    rest = after;
  }
  if (!have) [[unlikely]] return false;
  *out = result;
  return true;
}

}  // namespace

bool swsmu_table_field(Backend backend, swsmu::Table table, StringView path, SmuField* out) {
  SmuTableInfo info;
  if (!swsmu_table(backend, table, &info) || info.type == smutables::kNoStruct) [[unlikely]] return false;
  return resolve_field(info.type, path, out);
}

namespace {

const smutables::NamedLayout* find_layout(StringView header, StringView layout) {
  for (const smutables::NamedLayout& l : ArrayView<const smutables::NamedLayout>(smutables::kNamedLayouts, smutables::kNamedLayoutCount)) {
    if (is_name(l.header, header) && is_name(l.name, layout)) return &l;
  }
  return nullptr;
}

}  // namespace

bool swsmu_layout_field(StringView header, StringView layout, StringView path, SmuField* out) {
  const smutables::NamedLayout* l = find_layout(header, layout);
  if (!l) [[unlikely]] return false;
  return resolve_field(l->type, path, out);
}

bool swsmu_layout_bytes(StringView header, StringView layout, uint32_t* bytes) {
  const smutables::NamedLayout* l = find_layout(header, layout);
  if (!l || l->type >= smutables::kStructCount) [[unlikely]] return false;
  *bytes = smutables::kStructs[l->type].bytes;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ powerplay

namespace {

static_assert(smutables::kPowerplayInterfaceCount == kPowerplayChipCount, "one interface per powerplay chip, in PowerplayChip order");

ArrayView<const smutables::PowerplayTable> powerplay_tables_of(PowerplayChip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  if (index >= smutables::kPowerplayInterfaceCount) [[unlikely]] return ArrayView<const smutables::PowerplayTable>();
  const smutables::Interface& i = smutables::kPowerplayInterfaces[index];
  return ArrayView<const smutables::PowerplayTable>(smutables::kPowerplayTables, smutables::kPowerplayTableCount)
      .subview(i.first_table, i.table_count);
}

void powerplay_info(const smutables::PowerplayTable& t, PowerplayTableInfo* out) {
  out->table = static_cast<swsmu::Table>(t.table);
  out->number = t.number;
  out->bytes = t.bytes;
  out->tool = t.tool;
  out->vram_only = t.vram_only;
  out->type = t.type;
}

}  // namespace

uint32_t powerplay_table_count(PowerplayChip chip) { return static_cast<uint32_t>(powerplay_tables_of(chip).size()); }

bool powerplay_table_at(PowerplayChip chip, uint32_t index, PowerplayTableInfo* out) {
  const ArrayView<const smutables::PowerplayTable> tables = powerplay_tables_of(chip);
  if (index >= tables.size()) [[unlikely]] return false;
  powerplay_info(tables[index], out);
  return true;
}

bool powerplay_table(PowerplayChip chip, swsmu::Table table, PowerplayTableInfo* out) {
  for (const smutables::PowerplayTable& t : powerplay_tables_of(chip)) {
    if (t.table == static_cast<uint8_t>(table)) {
      powerplay_info(t, out);
      return true;
    }
  }
  return false;
}

bool powerplay_driver_if_version(PowerplayChip chip, uint32_t* version) {
  const uint32_t index = static_cast<uint32_t>(chip);
  if (index >= smutables::kPowerplayInterfaceCount) [[unlikely]] return false;
  const smutables::Interface& i = smutables::kPowerplayInterfaces[index];
  if (!i.has_driver_if_version) return false;
  *version = i.driver_if_version;
  return true;
}

const char* powerplay_interface_header(PowerplayChip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return index < smutables::kPowerplayInterfaceCount ? smutables::kPowerplayInterfaces[index].header : nullptr;
}

bool powerplay_table_field(PowerplayChip chip, swsmu::Table table, StringView path, SmuField* out) {
  PowerplayTableInfo info;
  if (!powerplay_table(chip, table, &info) || info.type == smutables::kNoStruct) [[unlikely]] return false;
  return resolve_field(info.type, path, out);
}

namespace {

uint32_t kind_bytes(SmuFieldKind kind) {
  switch (kind) {
    case SmuFieldKind::U8: case SmuFieldKind::I8: return 1;
    case SmuFieldKind::U16: case SmuFieldKind::I16: return 2;
    case SmuFieldKind::U32: case SmuFieldKind::I32: case SmuFieldKind::F32: return 4;
    case SmuFieldKind::U64: case SmuFieldKind::I64: return 8;
    case SmuFieldKind::Struct: return 0;
  }
  return 0;
}

bool is_signed(SmuFieldKind kind) {
  return kind == SmuFieldKind::I8 || kind == SmuFieldKind::I16 || kind == SmuFieldKind::I32 || kind == SmuFieldKind::I64;
}

}  // namespace

bool read_field(ConstByteView table, const SmuField& field, int64_t* value) {
  const uint32_t bytes = kind_bytes(field.kind);
  if (bytes == 0 || bytes != field.element_bytes) [[unlikely]] return false;
  ConstByteView at;
  if (!table.try_subview(field.offset, bytes, &at)) [[unlikely]] return false;
  uint64_t raw = 0;
  for (uint32_t i = 0; i < bytes; ++i) raw |= uint64_t{at[i]} << (8 * i);
  if (field.bit_width != 0) {
    if (field.bit_low + field.bit_width > bytes * 8) [[unlikely]] return false;
    raw = (raw >> field.bit_low) & ((uint64_t{1} << field.bit_width) - 1);
    *value = static_cast<int64_t>(raw);
    return true;
  }
  if (is_signed(field.kind) && bytes < 8) {
    const uint64_t sign = uint64_t{1} << (bytes * 8 - 1);
    raw = (raw ^ sign) - sign;   // sign-extend
  }
  *value = static_cast<int64_t>(raw);
  return true;
}

bool write_field(ByteView table, const SmuField& field, int64_t value) {
  const uint32_t bytes = kind_bytes(field.kind);
  if (bytes == 0 || bytes != field.element_bytes) [[unlikely]] return false;
  ByteView at;
  if (!table.try_subview(field.offset, bytes, &at)) [[unlikely]] return false;
  uint64_t raw = 0;
  for (uint32_t i = 0; i < bytes; ++i) raw |= uint64_t{at[i]} << (8 * i);
  if (field.bit_width != 0) {
    if (field.bit_low + field.bit_width > bytes * 8) [[unlikely]] return false;
    const uint64_t mask = (uint64_t{1} << field.bit_width) - 1;
    if (value < 0 || static_cast<uint64_t>(value) > mask) [[unlikely]] return false;
    raw = (raw & ~(mask << field.bit_low)) | (static_cast<uint64_t>(value) << field.bit_low);
  } else if (bytes == 8) {
    if (!is_signed(field.kind) && value < 0) [[unlikely]] return false;
    raw = static_cast<uint64_t>(value);
  } else if (is_signed(field.kind)) {
    const int64_t limit = int64_t{1} << (bytes * 8 - 1);
    if (value < -limit || value >= limit) [[unlikely]] return false;
    raw = static_cast<uint64_t>(value) & ((uint64_t{1} << (bytes * 8)) - 1);
  } else {
    if (value < 0 || static_cast<uint64_t>(value) >> (bytes * 8)) [[unlikely]] return false;   // F32 takes its raw bits
    raw = static_cast<uint64_t>(value);
  }
  for (uint32_t i = 0; i < bytes; ++i) at[i] = static_cast<uint8_t>(raw >> (8 * i));
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ metrics

SmuStatus SmuMetricsCache::read(SwsmuMailbox& mailbox, IAmdFwDevice& device, ConstByteView driver_table, ByteView cache, bool force,
                                bool* refreshed) {
  *refreshed = false;
  const uint64_t now = time_.now_us();
  if (valid_ && !force && now - last_us_ < kIntervalUs) return SmuStatus::Ok;
  const SmuStatus status = mailbox.table_from_smu(device, driver_table, swsmu::Table::SmuMetrics, 0, cache);
  if (status != SmuStatus::Ok) [[unlikely]] {
    valid_ = false;
    return status;
  }
  valid_ = true;
  last_us_ = now;
  *refreshed = true;
  return SmuStatus::Ok;
}

}  // namespace hardware::amd_fw
