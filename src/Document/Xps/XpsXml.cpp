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

#include "Document/Xps/XpsXml.hpp"
#include "Presentation/Xml.hpp"

namespace document::xps {

namespace xml = presentation::xml;

const char* status_text(Status status) {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::NotXps: return "not an XPS document";
    case Status::Damaged: return "the document is damaged";
    case Status::OutOfMemory: return "out of memory";
    case Status::TooLarge: return "the document is too large";
    case Status::UnsupportedImage: return "an image is in a format that cannot be read (JPEG XR)";
    case Status::UnsupportedFont: return "a font is in a format that cannot be read (CFF outlines)";
    case Status::BadArgument: return "bad argument";
    case Status::Unprintable: return "the printer cannot print the document";
  }
  return "unknown";
}

namespace {

struct Declaration {
  StringView prefix, uri;
  uint32_t depth;
};

struct Level {
  enum Kind : uint8_t { Element, Alternate, Skip } kind = Element;
  uint32_t node = XmlTree::kNone;   // where children go
  bool chosen = false;              // Alternate: a Choice or the Fallback was taken
};

bool lookup(const List<Declaration>& decls, StringView prefix, StringView* uri) {
  for (uint64_t i = decls.count(); i > 0; --i) {
    if (decls[i - 1].prefix.equals(prefix)) {
      *uri = decls[i - 1].uri;
      return true;
    }
  }
  if (prefix.equals("xml")) {
    *uri = kNsXml;
    return true;
  }
  if (prefix.empty()) {   // no default namespace declared
    *uri = StringView();
    return true;
  }
  return false;
}

void split_qname(StringView qname, StringView* prefix, StringView* local) {
  const uint64_t colon = qname.find(':');
  if (colon == StringView::npos) {
    *prefix = StringView();
    *local = qname;
  } else {
    *prefix = qname.first(colon);
    *local = qname.substr(colon + 1);
  }
}

bool is_mc(StringView uri) { return uri.equals(kNsMc) || uri.equals(kNsMcOld); }

bool contains(ArrayView<const StringView> list, StringView uri) {
  for (const StringView& u : list)
    if (u.equals(uri)) return true;
  return false;
}

}  // namespace

StringView XmlTree::arena(uint64_t offset, uint64_t size) const {
  StringView all = arena_.view(), out;
  return all.try_substr(offset, size, &out) ? out : StringView();
}

bool XmlTree::intern(StringView uri, uint32_t* index) {
  for (uint64_t i = 0; i < namespaces_.count(); ++i) {
    if (namespaces_[i].equals(uri)) {
      *index = static_cast<uint32_t>(i);
      return true;
    }
  }
  if (!namespaces_.push_back(uri)) [[unlikely]] return false;
  *index = static_cast<uint32_t>(namespaces_.count() - 1);
  return true;
}

Status XmlTree::parse(StringView document, bool mce, ArrayView<const StringView> understood) {
  nodes_.clear();
  attributes_.clear();
  namespaces_.clear();
  arena_.clear();
  if (!namespaces_.push_back(StringView())) [[unlikely]] return Status::OutOfMemory;
  xml::Reader reader(document);
  List<Declaration> decls(allocator_);
  List<Declaration> ignorable(allocator_);   // (uri in `uri`)
  List<Level> levels(allocator_);
  String decoded(allocator_);
  bool have_root = false;

  for (;;) {
    const xml::Event event = reader.next();
    if (event == xml::Event::Eof) break;
    if (event == xml::Event::Text) {
      if (levels.count() == 0) continue;
      const Level& top = levels[levels.count() - 1];
      if (top.kind != Level::Element || top.node == kNone) continue;
      Node& n = nodes_[top.node];
      decoded.clear();
      if (!reader.append_text(&decoded)) [[unlikely]] return Status::OutOfMemory;
      if (decoded.empty()) continue;
      if (n.text_size != 0 && n.text_offset + n.text_size != arena_.size()) {   // (text after a child: move what there was to the end)
        const uint64_t offset = arena_.size();
        String old(allocator_);
        if (!old.assign(arena(n.text_offset, n.text_size)) || !arena_.append(old.view())) [[unlikely]] return Status::OutOfMemory;
        n.text_offset = offset;
      }
      if (n.text_size == 0) n.text_offset = arena_.size();
      if (!arena_.append(decoded.view())) [[unlikely]] return Status::OutOfMemory;
      n.text_size += decoded.size();
      continue;
    }
    const uint32_t depth = reader.depth();
    if (event == xml::Event::End) {
      if (levels.count() == 0) [[unlikely]] return Status::Damaged;
      levels.remove_at(levels.count() - 1);
      while (decls.count() && decls[decls.count() - 1].depth >= depth) decls.remove_at(decls.count() - 1);
      while (ignorable.count() && ignorable[ignorable.count() - 1].depth >= depth) ignorable.remove_at(ignorable.count() - 1);
      continue;
    }
    // A start tag: its namespace declarations first.
    {
      uint64_t cursor = 0;
      StringView name, raw;
      while (reader.next_attribute(&cursor, &name, &raw)) {
        StringView prefix, local;
        split_qname(name, &prefix, &local);
        const bool is_default = prefix.empty() && local.equals("xmlns");
        if (!is_default && !prefix.equals("xmlns")) continue;
        if (raw.contains('&')) [[unlikely]] return Status::Damaged;   // (namespace names with references are not written by any producer)
        if (!decls.push_back(Declaration{is_default ? StringView() : local, raw, depth})) [[unlikely]] return Status::OutOfMemory;
      }
    }
    StringView prefix, local, uri;
    split_qname(reader.name(), &prefix, &local);
    if (!lookup(decls, prefix, &uri)) [[unlikely]] return Status::Damaged;   // an undeclared prefix

    if (have_root && levels.count() == 0) [[unlikely]] return Status::Damaged;   // a second root element
    Level parent_level;
    if (levels.count()) parent_level = levels[levels.count() - 1];
    Level level;
    bool keep = parent_level.kind != Level::Skip;

    if (keep && mce) {
      // mc:Ignorable on this element.
      StringView ign;
      uint64_t cursor = 0;
      StringView an, av;
      while (reader.next_attribute(&cursor, &an, &av)) {
        StringView ap, al, au;
        split_qname(an, &ap, &al);
        if (!al.equals("Ignorable") || ap.empty() || !lookup(decls, ap, &au) || !is_mc(au)) continue;
        StringView list = av, token;
        while (list.next_token(' ', &token)) {
          token = token.trimmed();
          StringView turi;
          if (token.empty()) continue;
          if (!lookup(decls, token, &turi)) [[unlikely]] return Status::Damaged;
          if (!ignorable.push_back(Declaration{token, turi, depth})) [[unlikely]] return Status::OutOfMemory;
        }
      }
      if (parent_level.kind == Level::Alternate) {
        // A Choice or the Fallback: take the first that fits, pass over the rest.
        bool take = false;
        if (is_mc(uri) && local.equals("Choice") && !parent_level.chosen) {
          StringView requires_list;
          if (!reader.attribute_local("Requires", &requires_list)) [[unlikely]] return Status::Damaged;
          take = true;
          StringView list = requires_list, token;
          while (list.next_token(' ', &token)) {
            token = token.trimmed();
            if (token.empty()) continue;
            StringView turi;
            if (!lookup(decls, token, &turi) || !contains(understood, turi)) take = false;
          }
        } else if (is_mc(uri) && local.equals("Fallback")) {
          take = !parent_level.chosen;
        } else if (!is_mc(uri)) {
          return Status::Damaged;   // only Choice and Fallback may be in AlternateContent
        }
        if (take) levels[levels.count() - 1].chosen = true;
        level.kind = take ? Level::Element : Level::Skip;
        level.node = parent_level.node;   // the chosen content goes where the AlternateContent was
        if (!levels.push_back(level)) [[unlikely]] return Status::OutOfMemory;
        continue;
      }
      if (is_mc(uri)) {
        if (!local.equals("AlternateContent")) [[unlikely]] return Status::Damaged;
        level.kind = Level::Alternate;
        level.node = parent_level.node;
        if (!levels.push_back(level)) [[unlikely]] return Status::OutOfMemory;
        continue;
      }
      if (!contains(understood, uri)) {
        bool ign_ns = false;
        for (const Declaration& d : ignorable) ign_ns |= d.uri.equals(uri);
        if (!ign_ns) [[unlikely]] return Status::Damaged;
        keep = false;
      }
    }
    if (!keep) {
      level.kind = Level::Skip;
      if (!levels.push_back(level)) [[unlikely]] return Status::OutOfMemory;
      continue;
    }
    if (nodes_.count() >= kMaxXmlNodes) [[unlikely]] return Status::TooLarge;
    Node node;
    node.local = local;
    if (!intern(uri, &node.ns)) [[unlikely]] return Status::OutOfMemory;
    node.parent = levels.count() ? parent_level.node : kNone;
    node.first_attribute = static_cast<uint32_t>(attributes_.count());
    uint64_t cursor = 0;
    StringView an, av;
    while (reader.next_attribute(&cursor, &an, &av)) {
      Attribute a;
      split_qname(an, &a.prefix, &a.local);
      StringView auri;
      if (!a.prefix.empty() && !a.prefix.equals("xmlns")) {
        if (!lookup(decls, a.prefix, &auri)) [[unlikely]] return Status::Damaged;
        if (!intern(auri, &a.ns)) [[unlikely]] return Status::OutOfMemory;
      }
      a.value_offset = arena_.size();
      if (!xml::append_decoded(&arena_, av)) [[unlikely]] return Status::OutOfMemory;
      a.value_size = arena_.size() - a.value_offset;
      if (attributes_.count() >= 0xFFFFFFF0u || !attributes_.push_back(a)) [[unlikely]] return Status::OutOfMemory;
      ++node.attribute_count;
    }
    const uint32_t index = static_cast<uint32_t>(nodes_.count());
    if (!nodes_.push_back(node)) [[unlikely]] return Status::OutOfMemory;
    if (node.parent != kNone) {
      Node& p = nodes_[node.parent];
      if (p.last_child == kNone) p.first_child = index;
      else nodes_[p.last_child].next_sibling = index;
      p.last_child = index;
    }
    have_root = true;
    level.kind = Level::Element;
    level.node = index;
    if (!levels.push_back(level)) [[unlikely]] return Status::OutOfMemory;
  }
  if (reader.too_deep()) [[unlikely]] return Status::TooLarge;
  if (!have_root || levels.count() != 0) [[unlikely]] return Status::Damaged;
  return Status::Ok;
}

uint32_t XmlTree::child(uint32_t node, StringView local_name) const {
  for (uint32_t c = first_child(node); c != kNone; c = next_sibling(c))
    if (is(c, local_name)) return c;
  return kNone;
}

StringView XmlTree::text(uint32_t node) const {
  if (node >= nodes_.count()) return StringView();
  return arena(nodes_[node].text_offset, nodes_[node].text_size);
}

bool XmlTree::attribute(uint32_t node, StringView local_name, StringView* value) const {
  if (node >= nodes_.count()) return false;
  const Node& n = nodes_[node];
  for (uint32_t i = 0; i < n.attribute_count; ++i) {
    const Attribute& a = attributes_[uint64_t{n.first_attribute} + i];
    if (a.prefix.empty() && a.local.equals(local_name)) {
      *value = arena(a.value_offset, a.value_size);
      return true;
    }
  }
  return false;
}

bool XmlTree::attribute_ns(uint32_t node, StringView namespace_uri, StringView local_name, StringView* value) const {
  if (node >= nodes_.count()) return false;
  const Node& n = nodes_[node];
  for (uint32_t i = 0; i < n.attribute_count; ++i) {
    const Attribute& a = attributes_[uint64_t{n.first_attribute} + i];
    if (!a.prefix.empty() && a.local.equals(local_name) && ns(a.ns).equals(namespace_uri)) {
      *value = arena(a.value_offset, a.value_size);
      return true;
    }
  }
  return false;
}

bool XmlTree::resolve_prefix(uint32_t node, StringView prefix, StringView* uri) const {
  for (uint32_t at = node; at != kNone && at < nodes_.count(); at = nodes_[at].parent) {
    const Node& n = nodes_[at];
    for (uint32_t i = 0; i < n.attribute_count; ++i) {
      const Attribute& a = attributes_[uint64_t{n.first_attribute} + i];
      const bool match = prefix.empty() ? (a.prefix.empty() && a.local.equals("xmlns")) : (a.prefix.equals("xmlns") && a.local.equals(prefix));
      if (match) {
        *uri = arena(a.value_offset, a.value_size);
        return true;
      }
    }
  }
  if (prefix.empty()) {
    *uri = StringView();
    return true;
  }
  return false;
}

bool XmlTree::resolve_qname(uint32_t node, StringView qname, StringView* uri, StringView* local_name) const {
  StringView prefix;
  split_qname(qname.trimmed(), &prefix, local_name);
  return resolve_prefix(node, prefix, uri);
}

}  // namespace document::xps
