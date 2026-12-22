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

// A reader of the flattened device tree (devicetree specification 0.4, chapter 5) the firmware of an ARM or RISC-V machine hands over: the nodes, their properties,
// and the standard meanings a driver needs (reg translated to CPU addresses, interrupts decoded, phandles followed). The blob is untrusted input: open() checks the
// header and walks the whole structure block once, and every accessor checks what it reads against the blob again, so a damaged tree fails instead of being
// read past its end. Nothing is allocated and nothing is copied: views point into the blob, which must stay where it is while the reader is used.
//
// Not synchronized, and it needs no lock: after open() everything is const, so any number of threads may read one tree.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::driver {

// A node: the offset of its begin token in the blob (never 0: the header is there).
struct FdtNode {
  uint32_t offset = 0;
  bool valid() const { return offset != 0; }
  bool operator==(const FdtNode& other) const { return offset == other.offset; }
};

// One interrupt of a node, decoded.
struct FdtInterrupt {
  uint32_t number = 0;        // GIC INTID (SPI n = n + 32, PPI n = n + 16), or the PLIC/APLIC source
  bool level = true;
  bool active_high = true;
  uint32_t controller = 0;    // the interrupt controller's phandle (0 when the controller has none)
  uint32_t cells[4] = {};     // the specifier as stored
  uint8_t cell_count = 0;
};

class FdtReader {
 public:
  static constexpr uint32_t kMagic = 0xD00DFEED;
  static constexpr uint32_t kHeaderBytes = 40;
  static constexpr uint32_t kMaxDepth = 32;        // nodes nested deeper than this make open() fail
  static constexpr uint32_t kMaxAddressCells = 2;  // what reg() and translate() handle (a PCI bus's three-cell addresses are not translated)

  // How long the blob that starts with these bytes says it is (the header's totalsize), for a caller that has only an address. False if the first
  // kHeaderBytes are not a device tree header.
  [[nodiscard]] static bool measure(ConstByteView header, uint32_t* total_bytes);

  // Checks the header, the memory reservation block and every token of the structure block. False (and valid() stays false) if anything is out of place.
  // `blob` may be longer than the tree.
  [[nodiscard]] bool open(ConstByteView blob);
  bool valid() const { return root_ != 0; }
  uint32_t total_bytes() const { return static_cast<uint32_t>(blob_.size()); }
  uint32_t version() const { return version_; }
  uint32_t boot_cpu() const { return boot_cpu_; }
  uint32_t node_count() const { return node_count_; }

  // --- The tree.
  FdtNode root() const { return FdtNode{root_}; }
  FdtNode first_child(FdtNode node) const;
  FdtNode next_sibling(FdtNode node) const;
  // The parent (invalid for the root). Walks from the root: O(size of the tree).
  FdtNode parent(FdtNode node) const;
  // Depth-first walk without recursion: start with an invalid `node`; each call moves to the next node in tree order and says how deep it is (root 0).
  // False after the last node.
  [[nodiscard]] bool next_node(FdtNode* node, uint32_t* depth) const;
  // The node's name with its unit address ("npu@fdab0000"); empty for the root.
  StringView name(FdtNode node) const;
  // The node at a path from the root ("/soc/npu@fdab0000"); a component without '@' also matches a node with a unit address if no exact match exists.
  FdtNode find_path(StringView path) const;

  // --- Properties.
  [[nodiscard]] bool property(FdtNode node, StringView name, ConstByteView* value) const;
  bool has_property(FdtNode node, StringView name) const { ConstByteView v; return property(node, name, &v); }
  // The `index`th property of the node, in the order stored. False past the last.
  [[nodiscard]] bool property_at(FdtNode node, uint32_t index, StringView* name, ConstByteView* value) const;
  // A property that is exactly one cell / one or two cells.
  [[nodiscard]] bool read_u32(FdtNode node, StringView name, uint32_t* out) const;
  [[nodiscard]] bool read_u64(FdtNode node, StringView name, uint64_t* out) const;
  // A property that is one zero-terminated string.
  [[nodiscard]] bool read_string(FdtNode node, StringView name, StringView* out) const;

  // Big-endian cell `index` of a property value. False past the end.
  [[nodiscard]] static bool cell(ConstByteView value, uint64_t index, uint32_t* out);
  // `count` (0, 1 or 2) cells from `index` as one number.
  [[nodiscard]] static bool cells(ConstByteView value, uint64_t index, uint32_t count, uint64_t* out);
  // A string list ("compatible", "clock-names"): how many strings (0 if the value is empty or does not end with a zero), and string `index`.
  static uint32_t string_count(ConstByteView value);
  [[nodiscard]] static bool string_at(ConstByteView value, uint32_t index, StringView* out);

  // --- Standard properties.
  // The node's phandle ("phandle", else "linux,phandle"), 0 if it has none.
  uint32_t phandle(FdtNode node) const;
  FdtNode by_phandle(uint32_t phandle) const;
  // #address-cells / #size-cells of this node, for its children's reg (defaults 2 and 1).
  uint32_t address_cells(FdtNode node) const;
  uint32_t size_cells(FdtNode node) const;
  // status is absent, "okay" or "ok".
  bool enabled(FdtNode node) const;
  bool is_compatible(FdtNode node, StringView wanted) const;
  // The first node after `after` in tree order (from the start when invalid) that is compatible with `wanted`.
  FdtNode find_compatible(StringView wanted, FdtNode after = FdtNode{}) const;

  // --- Registers.
  uint32_t reg_count(FdtNode node) const;
  // Entry `index` of reg, the address translated through every parent's ranges to a CPU physical address. False if there is no such entry, a parent
  // has no ranges property (its children are not memory mapped), no range covers the address, or an address has more than kMaxAddressCells cells.
  [[nodiscard]] bool reg(FdtNode node, uint32_t index, uint64_t* address, uint64_t* bytes) const;
  // Entry `index` of reg as stored, in the parent bus's address space.
  [[nodiscard]] bool reg_raw(FdtNode node, uint32_t index, uint64_t* address, uint64_t* bytes) const;
  // An address in the address space `node`'s reg is written in, as the CPU sees it.
  [[nodiscard]] bool translate(FdtNode node, uint64_t bus_address, uint64_t* cpu_address) const;

  // --- Interrupts ("interrupts-extended", else "interrupts" with the interrupt parent found by "interrupt-parent" on the node or an ancestor, else the
  // tree parent). Specifiers of 1 cell (source), 2 cells (source, type) and 3 or 4 cells (ARM GIC: 0 SPI / 1 PPI, number, flags) are decoded. An
  // interrupt parent that is an interrupt nexus ("interrupt-map") is not followed: such a node's interrupts are not decodable here.
  uint32_t interrupt_count(FdtNode node) const;
  [[nodiscard]] bool interrupt(FdtNode node, uint32_t index, FdtInterrupt* out) const;
  FdtNode interrupt_parent(FdtNode node) const;

  // --- The memory reservation block. False past the last entry.
  [[nodiscard]] bool reservation(uint32_t index, uint64_t* address, uint64_t* bytes) const;

 private:
  struct Token {
    uint32_t kind = 0;
    uint32_t next = 0;       // offset of the token after this one
    StringView name;         // node or property name
    ConstByteView value;     // property value
  };
  [[nodiscard]] bool be32_at(uint64_t offset, uint32_t* out) const;
  [[nodiscard]] bool token(uint32_t at, Token* out) const;
  [[nodiscard]] bool string_from(ConstByteView area, uint64_t offset, StringView* out) const;
  // The offset after the node's last property (its first child's begin token, or its end token).
  [[nodiscard]] bool skip_properties(uint32_t node, uint32_t* at) const;
  // The offset after the node's end token.
  [[nodiscard]] bool skip_node(uint32_t node, uint32_t* after) const;
  // The nodes from the root to `node` (inclusive); false if `node` is not a node of the tree.
  [[nodiscard]] bool path_to(FdtNode node, FdtNode (&chain)[kMaxDepth + 1], uint32_t* count) const;
  [[nodiscard]] bool check_structure();
  [[nodiscard]] bool interrupt_source(FdtNode node, ConstByteView* value, bool* extended, FdtNode* controller) const;
  [[nodiscard]] static bool decode_interrupt(FdtInterrupt* out);

  ConstByteView blob_;
  uint32_t struct_begin_ = 0, struct_end_ = 0;
  uint32_t strings_begin_ = 0, strings_end_ = 0;
  uint32_t reserve_begin_ = 0;
  uint32_t reserve_count_ = 0;
  uint32_t version_ = 0, boot_cpu_ = 0;
  uint32_t root_ = 0;
  uint32_t node_count_ = 0;
};

}  // namespace hardware::driver
