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

#include "Hardware/Driver/Fdt.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::driver {

namespace {
constexpr uint32_t kBeginNode = 1, kEndNode = 2, kProp = 3, kNop = 4, kEnd = 9;
constexpr uint32_t kReserveEntryBytes = 16;

uint32_t be32_of(ConstByteView four) {
  return (uint32_t{four[0]} << 24) | (uint32_t{four[1]} << 16) | (uint32_t{four[2]} << 8) | uint32_t{four[3]};
}
}  // namespace

bool FdtReader::measure(ConstByteView header, uint32_t* total_bytes) {
  ByteReader in(header);
  const uint32_t magic = in.be32(), total = in.be32();
  in.skip(12);
  const uint32_t version = in.be32(), last_compatible = in.be32();
  if (!in.ok() || header.size() < kHeaderBytes) [[unlikely]] return false;
  if (magic != kMagic || total < kHeaderBytes || version < 16 || last_compatible < 16 || last_compatible > 17) [[unlikely]] return false;
  *total_bytes = total;
  return true;
}

bool FdtReader::open(ConstByteView blob) {
  *this = FdtReader();
  uint32_t total = 0;
  if (!measure(blob, &total) || total > blob.size()) [[unlikely]] return false;
  ByteReader in(blob.first(total));
  in.skip(8);
  const uint32_t struct_offset = in.be32(), strings_offset = in.be32(), reserve_offset = in.be32();
  const uint32_t version = in.be32();
  in.skip(4);
  const uint32_t boot_cpu = in.be32(), strings_bytes = in.be32(), struct_bytes_v17 = in.be32();
  if (!in.ok()) [[unlikely]] return false;
  if (struct_offset < kHeaderBytes || struct_offset > total || (struct_offset & 3) != 0) [[unlikely]] return false;
  if (strings_offset < kHeaderBytes || strings_offset > total || strings_bytes > total - strings_offset) [[unlikely]] return false;
  if (reserve_offset < kHeaderBytes || reserve_offset > total || (reserve_offset & 7) != 0) [[unlikely]] return false;
  // Version 16 has no size of the structure block: it ends where the strings begin, if they come after it, else with the blob.
  const uint32_t struct_bytes = version >= 17 ? struct_bytes_v17 : (strings_offset > struct_offset ? strings_offset : total) - struct_offset;
  if (struct_bytes > total - struct_offset || (struct_bytes & 3) != 0 || struct_bytes < 12) [[unlikely]] return false;

  blob_ = blob.first(total);
  struct_begin_ = struct_offset;
  struct_end_ = struct_offset + struct_bytes;
  strings_begin_ = strings_offset;
  strings_end_ = strings_offset + strings_bytes;
  version_ = version;
  boot_cpu_ = boot_cpu;

  // The reservation block ends with an entry of two zeros, which must be there.
  reserve_begin_ = reserve_offset;
  bool ended = false;
  for (uint64_t at = reserve_offset; uint64_t{total} - at >= kReserveEntryBytes; at += kReserveEntryBytes) {
    uint32_t words[4] = {};
    if (!be32_at(at, &words[0]) || !be32_at(at + 4, &words[1]) || !be32_at(at + 8, &words[2]) || !be32_at(at + 12, &words[3])) [[unlikely]] break;
    if ((words[0] | words[1] | words[2] | words[3]) == 0) {
      ended = true;
      break;
    }
    ++reserve_count_;
  }
  if (!ended || !check_structure()) [[unlikely]] {
    *this = FdtReader();
    return false;
  }
  return true;
}

bool FdtReader::be32_at(uint64_t offset, uint32_t* out) const {
  ConstByteView four;
  if (!blob_.try_subview(offset, 4, &four)) [[unlikely]] return false;
  *out = be32_of(four);
  return true;
}

// The zero-terminated string at `offset` of `area` (the terminator must lie in the area).
bool FdtReader::string_from(ConstByteView area, uint64_t offset, StringView* out) const {
  if (offset >= area.size()) [[unlikely]] return false;
  const ConstByteView from = area.subview(offset);
  uint64_t length = 0;
  while (length < from.size() && from[length] != 0) ++length;
  if (length == from.size()) [[unlikely]] return false;
  *out = StringView(from.first(length));
  return true;
}

bool FdtReader::token(uint32_t at, Token* out) const {
  if (at < struct_begin_ || (at & 3) != 0 || at > struct_end_ || struct_end_ - at < 4) [[unlikely]] return false;
  uint32_t kind = 0;
  if (!be32_at(at, &kind)) [[unlikely]] return false;
  out->kind = kind;
  out->name = StringView();
  out->value = ConstByteView();
  const uint64_t end = struct_end_;
  if (kind == kBeginNode) {
    ConstByteView area;
    if (!blob_.try_subview(uint64_t{at} + 4, end - (uint64_t{at} + 4), &area) || !string_from(area, 0, &out->name)) [[unlikely]] return false;
    const uint64_t next = (uint64_t{at} + 4 + out->name.size() + 1 + 3) & ~uint64_t{3};
    if (next > end) [[unlikely]] return false;
    out->next = static_cast<uint32_t>(next);
    return true;
  }
  if (kind == kProp) {
    uint32_t length = 0, name_offset = 0;
    if (end - at < 12 || !be32_at(uint64_t{at} + 4, &length) || !be32_at(uint64_t{at} + 8, &name_offset)) [[unlikely]] return false;
    const uint64_t value_at = uint64_t{at} + 12;
    if (length > end - value_at) [[unlikely]] return false;
    const uint64_t next = (value_at + length + 3) & ~uint64_t{3};
    if (next > end) [[unlikely]] return false;
    ConstByteView strings;
    if (!blob_.try_subview(strings_begin_, strings_end_ - strings_begin_, &strings) || !string_from(strings, name_offset, &out->name)) [[unlikely]] return false;
    if (!blob_.try_subview(value_at, length, &out->value)) [[unlikely]] return false;
    out->next = static_cast<uint32_t>(next);
    return true;
  }
  if (kind == kEndNode || kind == kNop || kind == kEnd) {
    out->next = at + 4;
    return true;
  }
  return false;
}

// One pass over the whole structure block: every token well formed, properties before children, nodes balanced and not too deep, one root, an end token.
bool FdtReader::check_structure() {
  bool had_child[kMaxDepth + 1] = {};
  uint32_t depth = 0, nodes = 0, root = 0;
  uint32_t at = struct_begin_;
  for (;;) {
    Token t;
    if (!token(at, &t)) [[unlikely]] return false;
    if (t.kind == kBeginNode) {
      if (root == 0) {
        root = at;
      } else {
        if (depth == 0 || depth > kMaxDepth) [[unlikely]] return false;   // a second root, or too deep
        had_child[depth - 1] = true;
      }
      if (depth > kMaxDepth) [[unlikely]] return false;
      had_child[depth] = false;
      ++depth;
      ++nodes;
    } else if (t.kind == kProp) {
      if (depth == 0 || had_child[depth - 1]) [[unlikely]] return false;
    } else if (t.kind == kEndNode) {
      if (depth == 0) [[unlikely]] return false;
      --depth;
    } else if (t.kind == kEnd) {
      if (depth != 0 || root == 0) [[unlikely]] return false;
      break;
    }
    at = t.next;
  }
  root_ = root;
  node_count_ = nodes;
  return true;
}

bool FdtReader::skip_properties(uint32_t node, uint32_t* at) const {
  Token t;
  if (!valid() || !token(node, &t) || t.kind != kBeginNode) [[unlikely]] return false;
  uint32_t here = t.next;
  for (;;) {
    if (!token(here, &t)) [[unlikely]] return false;
    if (t.kind != kProp && t.kind != kNop) break;
    here = t.next;
  }
  *at = here;
  return true;
}

bool FdtReader::skip_node(uint32_t node, uint32_t* after) const {
  Token t;
  if (!valid() || !token(node, &t) || t.kind != kBeginNode) [[unlikely]] return false;
  uint32_t depth = 1, here = t.next;
  while (depth != 0) {
    if (!token(here, &t) || t.kind == kEnd) [[unlikely]] return false;
    depth += t.kind == kBeginNode;
    depth -= t.kind == kEndNode;
    here = t.next;
  }
  *after = here;
  return true;
}

FdtNode FdtReader::first_child(FdtNode node) const {
  uint32_t at = 0;
  Token t;
  if (!skip_properties(node.offset, &at) || !token(at, &t) || t.kind != kBeginNode) return FdtNode{};
  return FdtNode{at};
}

FdtNode FdtReader::next_sibling(FdtNode node) const {
  uint32_t at = 0;
  if (!skip_node(node.offset, &at)) return FdtNode{};
  for (;;) {
    Token t;
    if (!token(at, &t)) [[unlikely]] return FdtNode{};
    if (t.kind == kBeginNode) return FdtNode{at};
    if (t.kind != kNop) return FdtNode{};
    at = t.next;
  }
}

bool FdtReader::next_node(FdtNode* node, uint32_t* depth) const {
  if (!valid()) [[unlikely]] return false;
  if (!node->valid()) {
    *node = root();
    *depth = 0;
    return true;
  }
  uint32_t at = 0, level = *depth;
  if (!skip_properties(node->offset, &at)) [[unlikely]] return false;
  for (;;) {
    Token t;
    if (!token(at, &t) || t.kind == kEnd) return false;
    if (t.kind == kBeginNode) {
      *node = FdtNode{at};
      *depth = level + 1;
      return true;
    }
    if (t.kind == kEndNode) {
      if (level == 0) return false;   // the root's end
      --level;
    }
    at = t.next;
  }
}

bool FdtReader::path_to(FdtNode node, FdtNode (&chain)[kMaxDepth + 1], uint32_t* count) const {
  FdtNode at;
  uint32_t depth = 0;
  while (next_node(&at, &depth)) {
    if (depth > kMaxDepth) [[unlikely]] return false;
    chain[depth] = at;
    if (at == node) {
      *count = depth + 1;
      return true;
    }
  }
  return false;
}

FdtNode FdtReader::parent(FdtNode node) const {
  FdtNode chain[kMaxDepth + 1];
  uint32_t count = 0;
  if (!path_to(node, chain, &count) || count < 2) return FdtNode{};
  return chain[count - 2];
}

StringView FdtReader::name(FdtNode node) const {
  Token t;
  if (!valid() || !token(node.offset, &t) || t.kind != kBeginNode) return StringView();
  return t.name;
}

FdtNode FdtReader::find_path(StringView path) const {
  if (!valid() || !path.starts_with('/')) return FdtNode{};
  FdtNode at = root();
  StringView rest = path.without_prefix(1), component;
  while (at.valid() && rest.next_token('/', &component)) {
    if (component.empty()) continue;
    FdtNode exact, by_base;
    for (FdtNode child = first_child(at); child.valid(); child = next_sibling(child)) {
      const StringView child_name = name(child);
      if (child_name.equals(component)) {
        exact = child;
        break;
      }
      const uint64_t unit = child_name.find('@');
      if (!by_base.valid() && unit != StringView::npos && child_name.first(unit).equals(component)) by_base = child;
    }
    at = exact.valid() ? exact : by_base;
  }
  return at;
}

bool FdtReader::property(FdtNode node, StringView wanted, ConstByteView* value) const {
  Token t;
  if (!valid() || !token(node.offset, &t) || t.kind != kBeginNode) [[unlikely]] return false;
  uint32_t at = t.next;
  for (;;) {
    if (!token(at, &t)) [[unlikely]] return false;
    if (t.kind == kProp) {
      if (t.name.equals(wanted)) {
        *value = t.value;
        return true;
      }
    } else if (t.kind != kNop) {
      return false;
    }
    at = t.next;
  }
}

bool FdtReader::property_at(FdtNode node, uint32_t index, StringView* name_out, ConstByteView* value) const {
  Token t;
  if (!valid() || !token(node.offset, &t) || t.kind != kBeginNode) [[unlikely]] return false;
  uint32_t at = t.next;
  for (;;) {
    if (!token(at, &t)) [[unlikely]] return false;
    if (t.kind == kProp) {
      if (index-- == 0) {
        *name_out = t.name;
        *value = t.value;
        return true;
      }
    } else if (t.kind != kNop) {
      return false;
    }
    at = t.next;
  }
}

bool FdtReader::cell(ConstByteView value, uint64_t index, uint32_t* out) {
  ConstByteView four;
  if (index >= value.size() / 4 || !value.try_subview(index * 4, 4, &four)) return false;
  *out = be32_of(four);
  return true;
}

bool FdtReader::cells(ConstByteView value, uint64_t index, uint32_t count, uint64_t* out) {
  const uint64_t have = value.size() / 4;
  if (count > 2 || index > have || count > have - index) return false;
  uint64_t result = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t one = 0;
    if (!cell(value, index + i, &one)) [[unlikely]] return false;
    result = (result << 32) | one;
  }
  *out = result;
  return true;
}

uint32_t FdtReader::string_count(ConstByteView value) {
  if (value.empty() || value.back() != 0) return 0;
  uint32_t count = 0;
  for (const uint8_t byte : value) count += byte == 0;
  return count;
}

bool FdtReader::string_at(ConstByteView value, uint32_t index, StringView* out) {
  if (value.empty() || value.back() != 0) return false;
  uint64_t start = 0;
  for (uint64_t i = 0; i < value.size(); ++i) {
    if (value[i] != 0) continue;
    if (index-- == 0) {
      *out = StringView(value.subview(start, i - start));
      return true;
    }
    start = i + 1;
  }
  return false;
}

bool FdtReader::read_u32(FdtNode node, StringView wanted, uint32_t* out) const {
  ConstByteView value;
  return property(node, wanted, &value) && value.size() == 4 && cell(value, 0, out);
}

bool FdtReader::read_u64(FdtNode node, StringView wanted, uint64_t* out) const {
  ConstByteView value;
  if (!property(node, wanted, &value) || (value.size() != 4 && value.size() != 8)) return false;
  return cells(value, 0, static_cast<uint32_t>(value.size() / 4), out);
}

bool FdtReader::read_string(FdtNode node, StringView wanted, StringView* out) const {
  ConstByteView value;
  return property(node, wanted, &value) && string_count(value) == 1 && string_at(value, 0, out);
}

uint32_t FdtReader::phandle(FdtNode node) const {
  uint32_t value = 0;
  if (read_u32(node, "phandle", &value) || read_u32(node, "linux,phandle", &value)) return value;
  return 0;
}

FdtNode FdtReader::by_phandle(uint32_t wanted) const {
  if (wanted == 0 || wanted == UINT32_MAX) return FdtNode{};
  FdtNode at;
  uint32_t depth = 0;
  while (next_node(&at, &depth))
    if (phandle(at) == wanted) return at;
  return FdtNode{};
}

uint32_t FdtReader::address_cells(FdtNode node) const {
  uint32_t value = 0;
  return read_u32(node, "#address-cells", &value) ? value : 2;
}

uint32_t FdtReader::size_cells(FdtNode node) const {
  uint32_t value = 0;
  return read_u32(node, "#size-cells", &value) ? value : 1;
}

bool FdtReader::enabled(FdtNode node) const {
  ConstByteView value;
  if (!property(node, "status", &value)) return true;
  StringView status;
  return string_at(value, 0, &status) && (status.equals("okay") || status.equals("ok"));
}

bool FdtReader::is_compatible(FdtNode node, StringView wanted) const {
  ConstByteView value;
  if (!property(node, "compatible", &value)) return false;
  StringView one;
  for (uint32_t i = 0; string_at(value, i, &one); ++i)
    if (one.equals(wanted)) return true;
  return false;
}

FdtNode FdtReader::find_compatible(StringView wanted, FdtNode after) const {
  FdtNode at;
  uint32_t depth = 0;
  bool passed = !after.valid();
  while (next_node(&at, &depth)) {
    if (passed && is_compatible(at, wanted)) return at;
    passed = passed || at == after;
  }
  return FdtNode{};
}

uint32_t FdtReader::reg_count(FdtNode node) const {
  const FdtNode bus = parent(node);
  ConstByteView value;
  if (!bus.valid() || !property(node, "reg", &value)) return 0;
  const uint64_t entry = uint64_t{address_cells(bus)} + size_cells(bus);
  return entry == 0 || entry > 16 ? 0 : static_cast<uint32_t>(value.size() / 4 / entry);
}

bool FdtReader::reg_raw(FdtNode node, uint32_t index, uint64_t* address, uint64_t* bytes) const {
  const FdtNode bus = parent(node);
  ConstByteView value;
  if (!bus.valid() || !property(node, "reg", &value)) return false;
  const uint32_t address_count = address_cells(bus), size_count = size_cells(bus);
  if (address_count == 0 || address_count > kMaxAddressCells || size_count > 2) [[unlikely]] return false;
  const uint64_t entry = uint64_t{address_count} + size_count;
  return cells(value, index * entry, address_count, address) && cells(value, index * entry + address_count, size_count, bytes);
}

bool FdtReader::translate(FdtNode node, uint64_t bus_address, uint64_t* cpu_address) const {
  FdtNode chain[kMaxDepth + 1];
  uint32_t count = 0;
  if (!path_to(node, chain, &count) || count < 2) [[unlikely]] return false;
  uint64_t address = bus_address;
  // chain[count - 2] is the bus the address is in; each bus below the root maps it into its parent's space.
  for (uint32_t i = count - 2; i >= 1; --i) {
    const FdtNode bus = chain[i], above = chain[i - 1];
    ConstByteView ranges;
    if (!property(bus, "ranges", &ranges)) return false;
    if (ranges.empty()) continue;   // identity
    const uint32_t child_cells = address_cells(bus), parent_cells = address_cells(above), size_count = size_cells(bus);
    if (child_cells == 0 || child_cells > kMaxAddressCells || parent_cells == 0 || parent_cells > kMaxAddressCells || size_count == 0 || size_count > 2) [[unlikely]] return false;
    const uint64_t entry = uint64_t{child_cells} + parent_cells + size_count;
    bool found = false;
    for (uint64_t at = 0; !found; at += entry) {
      uint64_t child_base = 0, parent_base = 0, length = 0;
      if (!cells(ranges, at, child_cells, &child_base) || !cells(ranges, at + child_cells, parent_cells, &parent_base) ||
          !cells(ranges, at + child_cells + parent_cells, size_count, &length))
        break;
      if (address >= child_base && address - child_base < length) {
        address = parent_base + (address - child_base);
        found = true;
      }
    }
    if (!found) return false;
  }
  *cpu_address = address;
  return true;
}

bool FdtReader::reg(FdtNode node, uint32_t index, uint64_t* address, uint64_t* bytes) const {
  uint64_t raw = 0;
  return reg_raw(node, index, &raw, bytes) && translate(node, raw, address);
}

FdtNode FdtReader::interrupt_parent(FdtNode node) const {
  FdtNode chain[kMaxDepth + 1];
  uint32_t count = 0;
  if (!path_to(node, chain, &count)) [[unlikely]] return FdtNode{};
  for (uint32_t i = count; i-- > 0;) {
    uint32_t handle = 0;
    if (read_u32(chain[i], "interrupt-parent", &handle)) return by_phandle(handle);
  }
  return count >= 2 ? chain[count - 2] : FdtNode{};
}

bool FdtReader::interrupt_source(FdtNode node, ConstByteView* value, bool* extended, FdtNode* controller) const {
  if (property(node, "interrupts-extended", value)) {
    *extended = true;
    *controller = FdtNode{};
    return true;
  }
  if (!property(node, "interrupts", value)) return false;
  *extended = false;
  *controller = interrupt_parent(node);
  return controller->valid();
}

uint32_t FdtReader::interrupt_count(FdtNode node) const {
  FdtInterrupt unused;
  uint32_t count = 0;
  while (count < 4096 && interrupt(node, count, &unused)) ++count;
  return count;
}

bool FdtReader::decode_interrupt(FdtInterrupt* out) {
  uint32_t type = 0;
  if (out->cell_count == 1) {
    out->number = out->cells[0];
  } else if (out->cell_count == 2) {
    out->number = out->cells[0];
    type = out->cells[1] & 0xF;
  } else if (out->cell_count == 3 || out->cell_count == 4) {
    // ARM GIC: 0 = shared peripheral interrupt (INTID 32 and up), 1 = private peripheral interrupt (INTID 16..31).
    constexpr uint32_t kBase[2] = {32, 16};
    if (out->cells[0] > 1 || out->cells[1] > 0xFFFF) [[unlikely]] return false;
    out->number = out->cells[1] + kBase[out->cells[0]];
    type = out->cells[2] & 0xF;
  } else {
    return false;
  }
  // The trigger types of the bindings: 1 rising edge, 2 falling edge, 3 both edges, 4 level high, 8 level low; 0 says nothing (level high is taken).
  switch (type) {
    case 0: case 4: out->level = true; out->active_high = true; return true;
    case 8: out->level = true; out->active_high = false; return true;
    case 1: case 3: out->level = false; out->active_high = true; return true;
    case 2: out->level = false; out->active_high = false; return true;
    default: return false;
  }
}

bool FdtReader::interrupt(FdtNode node, uint32_t index, FdtInterrupt* out) const {
  ConstByteView value;
  bool extended = false;
  FdtNode controller;
  if (!interrupt_source(node, &value, &extended, &controller)) return false;
  uint64_t at = 0;
  for (uint32_t i = 0;; ++i) {
    if (extended) {
      uint32_t handle = 0;
      if (!cell(value, at, &handle)) return false;
      controller = by_phandle(handle);
      if (!controller.valid()) [[unlikely]] return false;
      ++at;
    }
    uint32_t count = 0;
    if (!read_u32(controller, "#interrupt-cells", &count) || count == 0 || count > 4) [[unlikely]] return false;
    if (i == index) {
      // A nexus does not take interrupts itself: its map would have to be followed, which is not done here.
      if (has_property(controller, "interrupt-map") && !has_property(controller, "interrupt-controller")) [[unlikely]] return false;
      FdtInterrupt result;
      for (uint32_t c = 0; c < count; ++c)
        if (!cell(value, at + c, &result.cells[c])) return false;
      result.cell_count = static_cast<uint8_t>(count);
      result.controller = phandle(controller);
      if (!decode_interrupt(&result)) [[unlikely]] return false;
      *out = result;
      return true;
    }
    uint32_t probe = 0;
    if (!cell(value, at + count - 1, &probe)) return false;   // this entry must be whole before the next is looked at
    at += count;
  }
}

bool FdtReader::reservation(uint32_t index, uint64_t* address, uint64_t* bytes) const {
  if (!valid() || index >= reserve_count_) return false;
  const uint64_t at = uint64_t{reserve_begin_} + uint64_t{index} * kReserveEntryBytes;
  uint32_t words[4] = {};
  for (uint32_t i = 0; i < 4; ++i)
    if (!be32_at(at + i * 4, &words[i])) [[unlikely]] return false;
  *address = (uint64_t{words[0]} << 32) | words[1];
  *bytes = (uint64_t{words[2]} << 32) | words[3];
  return true;
}

}  // namespace hardware::driver
