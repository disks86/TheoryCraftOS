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

#include "Document/Xps/XpsPrintTicket.hpp"
#include "Document/Xps/XpsXml.hpp"

namespace document::xps {

namespace {

struct Ticket {
  const XmlTree& tree;
  uint32_t root;

  // A psk: keyword in the QName value of `node`'s attribute `name`.
  bool keyword(uint32_t node, StringView attribute, StringView* local) const {
    StringView value, uri;
    if (!tree.attribute(node, attribute, &value)) return false;
    return tree.resolve_qname(node, value, &uri, local) && uri.equals(kNsPrintSchemaKeywords);
  }
  // The integer of a Value element, or of the ParameterInit a ParameterRef names.
  bool value_of(uint32_t holder, int64_t* out) const {
    for (uint32_t c = tree.first_child(holder); c != XmlTree::kNone; c = tree.next_sibling(c)) {
      if (tree.is(c, "Value")) return integer(tree.text(c), out);
      if (tree.is(c, "ParameterRef")) {
        StringView ref;
        if (!keyword(c, "name", &ref)) return false;
        return parameter(ref, out);
      }
    }
    return false;
  }
  bool parameter(StringView name, int64_t* out) const {
    for (uint32_t c = tree.first_child(root); c != XmlTree::kNone; c = tree.next_sibling(c)) {
      StringView n;
      if (tree.is(c, "ParameterInit") && keyword(c, "name", &n) && n.equals(name)) return value_of(c, out);
    }
    return false;
  }
  static bool integer(StringView text, int64_t* out) {
    text = text.trimmed();
    bool neg = text.starts_with('-');
    if (neg || text.starts_with('+')) text = text.substr(1);
    if (text.empty() || text.size() > 12) return false;
    int64_t v = 0;
    for (const char c : text) {
      if (uint32_t(c - '0') >= 10) return false;
      v = v * 10 + (c - '0');
    }
    *out = neg ? -v : v;
    return true;
  }
  // The scored property `name` of an option.
  bool scored(uint32_t option, StringView name, int64_t* out) const {
    for (uint32_t c = tree.first_child(option); c != XmlTree::kNone; c = tree.next_sibling(c)) {
      StringView n;
      if (tree.is(c, "ScoredProperty") && keyword(c, "name", &n) && n.equals(name)) return value_of(c, out);
    }
    return false;
  }
};

TicketPaper paper_of(StringView k) {
  struct Entry {
    StringView name;
    TicketPaper paper;
  };
  static const Entry kNames[] = {
      {"ISOA4", TicketPaper::A4}, {"NorthAmericaLetter", TicketPaper::Letter}, {"NorthAmericaLegal", TicketPaper::Legal},
      {"NorthAmericaExecutive", TicketPaper::Executive}, {"ISOA5", TicketPaper::A5}, {"JISB5", TicketPaper::B5}, {"ISOA6", TicketPaper::A6},
      {"NorthAmericaMonarchEnvelope", TicketPaper::Monarch},
  };
  for (const Entry& e : kNames)
    if (e.name.equals(k)) return e.paper;
  return TicketPaper::Other;
}

// A paper of these dimensions (within 1 mm, either way round).
TicketPaper paper_of_size(uint32_t w_um, uint32_t h_um) {
  struct Size {
    uint32_t w, h;
    TicketPaper paper;
  };
  static const Size kSizes[] = {{210000, 297000, TicketPaper::A4}, {215900, 279400, TicketPaper::Letter}, {215900, 355600, TicketPaper::Legal},
                                {184150, 266700, TicketPaper::Executive}, {148000, 210000, TicketPaper::A5}, {182000, 257000, TicketPaper::B5},
                                {105000, 148000, TicketPaper::A6}, {98425, 190500, TicketPaper::Monarch}};
  auto near = [](uint32_t a, uint32_t b) { return (a > b ? a - b : b - a) <= 1000; };
  for (const Size& s : kSizes)
    if ((near(w_um, s.w) && near(h_um, s.h)) || (near(w_um, s.h) && near(h_um, s.w))) return s.paper;
  return TicketPaper::Other;
}

}  // namespace

Status read_print_ticket(allocators::IAllocator& allocator, ConstByteView xml, PrintTicket* out) {
  XmlTree tree(allocator);
  const Status s = tree.parse(StringView(xml));
  if (s != Status::Ok) [[unlikely]] return s;
  const uint32_t root = tree.root();
  if (!tree.is(root, "PrintTicket") || !tree.namespace_of(root).equals(kNsPrintSchemaFramework)) [[unlikely]] return Status::Damaged;
  const Ticket t{tree, root};
  // Features (and the features inside them), each with its selected option.
  for (uint32_t node = 0; node < tree.node_count(); ++node) {
    StringView feature;
    if (tree.is(node, "ParameterInit")) {
      StringView name;
      int64_t v = 0;
      if (!t.keyword(node, "name", &name) || !t.value_of(node, &v)) continue;
      const bool copies = name.equals("JobCopiesAllDocuments") || name.equals("DocumentCopiesAllPages") || name.equals("PageCopies");
      if (copies && v >= 1 && v <= 9999) {
        // The job's count wins over the others; the others only when it is not given.
        if (name.equals("JobCopiesAllDocuments") || out->copies == 0) out->copies = static_cast<uint32_t>(v);
      }
      continue;
    }
    if (!tree.is(node, "Feature") || !t.keyword(node, "name", &feature)) continue;
    const uint32_t option = tree.child(node, "Option");
    if (option == XmlTree::kNone) continue;
    StringView choice;
    const bool named = t.keyword(option, "name", &choice);
    if (feature.equals("PageMediaSize")) {
      int64_t w = 0, h = 0;
      const bool sized = t.scored(option, "MediaSizeWidth", &w) && t.scored(option, "MediaSizeHeight", &h) && w > 0 && h > 0 && w < 10000000 && h < 10000000;
      if (sized) {
        out->media_width_um = static_cast<uint32_t>(w);
        out->media_height_um = static_cast<uint32_t>(h);
      }
      TicketPaper p = named ? paper_of(choice) : TicketPaper::Other;
      if (p == TicketPaper::Other && sized) p = paper_of_size(out->media_width_um, out->media_height_um);
      out->paper = p;
    } else if (feature.equals("PageOrientation") && named) {
      if (choice.equals("Portrait")) out->orientation = TicketOrientation::Portrait;
      else if (choice.equals("Landscape")) out->orientation = TicketOrientation::Landscape;
      else if (choice.equals("ReversePortrait")) out->orientation = TicketOrientation::ReversePortrait;
      else if (choice.equals("ReverseLandscape")) out->orientation = TicketOrientation::ReverseLandscape;
    } else if ((feature.equals("JobDuplexAllDocumentsContiguously") || feature.equals("DocumentDuplex")) && named) {
      if (choice.equals("OneSided")) out->duplex = TicketDuplex::OneSided;
      else if (choice.equals("TwoSidedLongEdge")) out->duplex = TicketDuplex::LongEdge;
      else if (choice.equals("TwoSidedShortEdge")) out->duplex = TicketDuplex::ShortEdge;
    } else if (feature.equals("PageOutputColor") && named) {
      if (choice.equals("Color")) out->color = TicketColor::Color;
      else if (choice.equals("Grayscale")) out->color = TicketColor::Grayscale;
      else if (choice.equals("Monochrome")) out->color = TicketColor::Monochrome;
    } else if (feature.equals("PageResolution")) {
      int64_t x = 0, y = 0;
      if (t.scored(option, "ResolutionX", &x) && x > 0 && x <= 9600) out->dpi_x = static_cast<uint32_t>(x);
      if (t.scored(option, "ResolutionY", &y) && y > 0 && y <= 9600) out->dpi_y = static_cast<uint32_t>(y);
    } else if ((feature.equals("JobInputBin") || feature.equals("DocumentInputBin") || feature.equals("PageInputBin")) && named) {
      if (choice.equals("AutoSelect")) out->bin = TicketBin::Auto;
      else if (choice.equals("Manual")) out->bin = TicketBin::Manual;
      else if (choice.equals("Cassette") || choice.equals("Upper")) out->bin = TicketBin::Tray1;
      else if (choice.equals("Lower")) out->bin = TicketBin::Tray2;
    } else if ((feature.equals("JobInputBin") || feature.equals("DocumentInputBin") || feature.equals("PageInputBin")) && !named) {
      // The driver's own name for the second tray.
      StringView value, uri, local;
      if (tree.attribute(option, "name", &value) && tree.resolve_qname(option, value, &uri, &local) && uri.equals(kNsDriverKeywords) && local.equals("Tray2"))
        out->bin = TicketBin::Tray2;
    } else if (feature.equals("PageOutputQuality") && named) {
      out->draft_set = true;
      out->draft = choice.equals("Draft");
    }
  }
  return Status::Ok;
}

}  // namespace document::xps
