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

// An XML part of an XPS package as a tree: the elements with their namespaces resolved, their attributes (references decoded) and their
// text. Built on presentation::xml::Reader (bounds checked, allocation free); the tree's own memory is allocator backed. A document that
// is cut short (an element left open at the end), has no root, or has more than kMaxXmlNodes elements is refused.
//
// With markup compatibility (ECMA-376 Part 3) on, the tree is what a consumer that understands the `understood` namespaces sees:
// mc:AlternateContent is replaced by the content of its first mc:Choice whose Requires prefixes are all understood (else its
// mc:Fallback), elements of a namespace mc:Ignorable names are dropped, and an element of a namespace that is neither understood nor
// ignorable makes the part Damaged (the rule of MCE section 10.1). Attributes of namespaces that are not understood are kept: the
// renderer only reads the ones it knows.
#pragma once
#include "Document/Xps/XpsTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace document::xps {

class XmlTree {
 public:
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  static constexpr uint32_t kNoNamespace = 0;   // namespace index of an unprefixed attribute

  explicit XmlTree(allocators::IAllocator& allocator)
      : allocator_(allocator), nodes_(allocator), attributes_(allocator), namespaces_(allocator), arena_(allocator) {}
  XmlTree(const XmlTree&) = delete;
  XmlTree& operator=(const XmlTree&) = delete;

  // Builds the tree of `document` (which must outlive the tree: names point into it). `understood` (with `markup_compatibility`) are
  // the namespaces whose elements are kept.
  [[nodiscard]] Status parse(StringView document, bool markup_compatibility = false, ArrayView<const StringView> understood = {});

  uint32_t root() const { return nodes_.count() ? 0 : kNone; }
  uint32_t node_count() const { return static_cast<uint32_t>(nodes_.count()); }
  StringView local(uint32_t node) const { return node < nodes_.count() ? nodes_[node].local : StringView(); }
  StringView namespace_of(uint32_t node) const { return node < nodes_.count() ? ns(nodes_[node].ns) : StringView(); }
  bool is(uint32_t node, StringView local_name) const { return local(node).equals(local_name); }
  uint32_t parent(uint32_t node) const { return node < nodes_.count() ? nodes_[node].parent : kNone; }
  uint32_t first_child(uint32_t node) const { return node < nodes_.count() ? nodes_[node].first_child : kNone; }
  uint32_t next_sibling(uint32_t node) const { return node < nodes_.count() ? nodes_[node].next_sibling : kNone; }
  // The first child element of that local name, or kNone.
  uint32_t child(uint32_t node, StringView local_name) const;
  // The character data directly inside the element, references resolved.
  StringView text(uint32_t node) const;

  // The value of the attribute of that local name and no namespace (XPS attributes are unprefixed), or of the given namespace.
  bool attribute(uint32_t node, StringView local_name, StringView* value) const;
  bool attribute_ns(uint32_t node, StringView namespace_uri, StringView local_name, StringView* value) const;
  bool has_attribute(uint32_t node, StringView local_name) const {
    StringView v;
    return attribute(node, local_name, &v);
  }
  // The namespace a prefix stands for at `node` (the default namespace for an empty prefix); false if it is not declared there.
  bool resolve_prefix(uint32_t node, StringView prefix, StringView* uri) const;
  // A QName value ("psk:ISOA4") split into its namespace and local name.
  bool resolve_qname(uint32_t node, StringView qname, StringView* uri, StringView* local_name) const;

 private:
  struct Node {
    StringView local;
    uint32_t ns = 0;
    uint32_t parent = kNone, first_child = kNone, last_child = kNone, next_sibling = kNone;
    uint32_t first_attribute = 0, attribute_count = 0;
    uint64_t text_offset = 0, text_size = 0;
  };
  struct Attribute {
    StringView prefix, local;
    uint32_t ns = 0;
    uint64_t value_offset = 0, value_size = 0;
  };
  StringView ns(uint32_t index) const { return index < namespaces_.count() ? namespaces_[index] : StringView(); }
  StringView arena(uint64_t offset, uint64_t size) const;
  [[nodiscard]] bool intern(StringView uri, uint32_t* index);

  allocators::IAllocator& allocator_;
  List<Node> nodes_;
  List<Attribute> attributes_;
  List<StringView> namespaces_;   // [0] is no namespace
  String arena_;                  // decoded attribute values and texts
};

}  // namespace document::xps
