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

#include "Document/Xps/XpsPackage.hpp"
#include "Document/Xps/XpsXml.hpp"

namespace document::xps {

namespace {

int hex_digit(char c) {
  if (uint32_t(c - '0') < 10) return c - '0';
  const char l = static_cast<char>(c | 0x20);
  if (uint32_t(l - 'a') < 6) return l - 'a' + 10;
  return -1;
}

char lower(char c) { return uint32_t(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }

bool has_scheme(StringView uri) {
  // scheme ":" before any '/', '?' or '#'
  for (uint64_t i = 0; i < uri.size(); ++i) {
    const char c = uri[i];
    if (c == ':') return i > 0;
    if (c == '/' || c == '?' || c == '#') return false;
  }
  return false;
}

// The [n] and whether it is the last of a piece name's final segment ("[3].piece", "[4].last.piece"), lower case.
bool piece_of(StringView segment, uint32_t* index, bool* last) {
  if (segment.size() < 9 || segment[0] != '[') return false;
  uint64_t i = 1;
  uint64_t value = 0;
  while (i < segment.size() && uint32_t(segment[i] - '0') < 10) {
    value = value * 10 + static_cast<uint64_t>(segment[i] - '0');
    if (value > 0xFFFFFF) return false;
    ++i;
  }
  if (i == 1 || i >= segment.size() || segment[i] != ']') return false;
  const StringView rest = segment.substr(i + 1);
  if (rest.equals(".piece")) *last = false;
  else if (rest.equals(".last.piece")) *last = true;
  else return false;
  *index = static_cast<uint32_t>(value);
  return true;
}

bool is_type(StringView type, StringView a, StringView b) { return type.equals(a) || type.equals(b); }

}  // namespace

bool normalize_part_name(StringView name, String* out) {
  out->clear();
  if (!name.starts_with('/') && !out->push_back('/')) [[unlikely]] return false;
  for (uint64_t i = 0; i < name.size(); ++i) {
    char c = name[i];
    if (c == '%' && i + 2 < name.size() && hex_digit(name[i + 1]) >= 0 && hex_digit(name[i + 2]) >= 0) {
      c = static_cast<char>(hex_digit(name[i + 1]) * 16 + hex_digit(name[i + 2]));
      i += 2;
    }
    if (c == '\\') c = '/';
    if (!out->push_back(lower(c))) [[unlikely]] return false;
  }
  return true;
}

bool resolve_part_uri(StringView base, StringView reference, String* out, String* fragment) {
  reference = reference.trimmed();
  if (fragment) fragment->clear();
  const uint64_t hash = reference.find('#');
  if (hash != StringView::npos) {
    if (fragment && !fragment->assign(reference.substr(hash + 1))) [[unlikely]] return false;
    reference = reference.first(hash);
  }
  const uint64_t query = reference.find('?');
  if (query != StringView::npos) reference = reference.first(query);
  if (reference.empty() || has_scheme(reference)) return false;
  String joined(out->allocator());
  if (reference.starts_with('/')) {
    if (!joined.assign(reference)) [[unlikely]] return false;
  } else {
    const uint64_t slash = base.rfind('/');
    const StringView dir = slash == StringView::npos ? StringView("/") : base.first(slash + 1);
    if (!joined.assign(dir.starts_with('/') ? StringView() : StringView("/")) || !joined.append(dir) || !joined.append(reference)) [[unlikely]] return false;
  }
  // Remove "." and ".." segments: a stack of the segments kept.
  StringView rest, segment;
  List<StringView> stack(out->allocator());
  rest = joined.view().substr(1);
  while (rest.next_token('/', &segment)) {
    if (segment.empty() || segment.equals(".")) continue;
    if (segment.equals("..")) {
      if (stack.count() == 0) return false;
      stack.remove_at(stack.count() - 1);
      continue;
    }
    if (!stack.push_back(segment)) [[unlikely]] return false;
  }
  out->clear();
  for (const StringView& s : stack)
    if (!out->push_back('/') || !out->append(s)) [[unlikely]] return false;
  if (stack.count() == 0) return false;
  return true;
}

Package::Package(allocators::IAllocator& allocator)
    : allocator_(allocator),
      source_(ConstByteView()),
      zip_(allocator, source_),
      parts_(allocator),
      piece_entries_(allocator),
      overrides_(allocator),
      defaults_(allocator),
      sequence_(allocator),
      job_ticket_(allocator),
      documents_(allocator),
      pages_(allocator) {}

const Package::Part* Package::find(StringView part) const {
  String key(allocator_);
  if (!normalize_part_name(part, &key)) [[unlikely]] return nullptr;
  uint64_t lo = 0, hi = parts_.count();
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    const int c = parts_[mid].key.view().compare(key.view());
    if (c == 0) return &parts_[mid];
    if (c < 0) lo = mid + 1;
    else hi = mid;
  }
  return nullptr;
}

bool Package::has_part(StringView part) const { return find(part) != nullptr; }

Status Package::index_parts() {
  const ArrayView<const media::ZipEntry> entries = zip_.entries();
  struct Piece {
    uint32_t part, index, entry;
    bool last;
  };
  List<Piece> pieces(allocator_);
  String key(allocator_);
  for (uint64_t e = 0; e < entries.size(); ++e) {
    const media::ZipEntry& entry = entries[e];
    if (entry.directory()) continue;
    if (!normalize_part_name(entry.name.view(), &key)) [[unlikely]] return Status::OutOfMemory;
    const uint64_t slash = key.view().rfind('/');
    uint32_t index = 0;
    bool last = false;
    const bool is_piece = slash != StringView::npos && slash > 0 && piece_of(key.view().substr(slash + 1), &index, &last);
    const StringView name = is_piece ? key.view().first(slash) : key.view();
    // The part (pieces of one part share it).
    uint32_t part = 0xFFFFFFFFu;
    for (uint64_t p = parts_.count(); p > 0 && is_piece; --p) {
      if (parts_[p - 1].pieces && parts_[p - 1].key.view().equals(name)) {
        part = static_cast<uint32_t>(p - 1);
        break;
      }
    }
    if (part == 0xFFFFFFFFu) {
      Part fresh(allocator_);
      if (!fresh.key.assign(name)) [[unlikely]] return Status::OutOfMemory;
      fresh.entry = static_cast<uint32_t>(e);
      fresh.pieces = is_piece ? 1 : 0;
      if (!parts_.push_back(static_cast<Part&&>(fresh))) [[unlikely]] return Status::OutOfMemory;
      part = static_cast<uint32_t>(parts_.count() - 1);
    }
    if (is_piece && !pieces.push_back(Piece{part, index, static_cast<uint32_t>(e), last})) [[unlikely]] return Status::OutOfMemory;
  }
  // Each pieced part: pieces 0..n, each once, the last one marked last.
  for (uint64_t p = 0; p < parts_.count(); ++p) {
    Part& part = parts_[p];
    if (!part.pieces) continue;
    uint32_t count = 0;
    for (const Piece& piece : pieces) count += piece.part == p;
    const uint64_t first = piece_entries_.count();
    for (uint32_t i = 0; i < count; ++i) {
      bool found = false;
      for (const Piece& piece : pieces) {
        if (piece.part != p || piece.index != i) continue;
        if (found || piece.last != (i + 1 == count)) [[unlikely]] return Status::Damaged;
        if (!piece_entries_.push_back(piece.entry)) [[unlikely]] return Status::OutOfMemory;
        found = true;
      }
      if (!found) [[unlikely]] return Status::Damaged;
    }
    part.entry = static_cast<uint32_t>(first);
    part.pieces = count;
  }
  // Sort by key (heap sort: no recursion, no extra memory) and refuse two parts of one name.
  auto less = [&](uint64_t a, uint64_t b) { return parts_[a].key.view().compare(parts_[b].key.view()) < 0; };
  auto swap = [&](uint64_t a, uint64_t b) {
    Part t(static_cast<Part&&>(parts_[a]));
    parts_[a] = static_cast<Part&&>(parts_[b]);
    parts_[b] = static_cast<Part&&>(t);
  };
  const uint64_t n = parts_.count();
  auto sift = [&](uint64_t root, uint64_t end) {
    for (;;) {
      uint64_t child = 2 * root + 1;
      if (child >= end) return;
      if (child + 1 < end && less(child, child + 1)) ++child;
      if (!less(root, child)) return;
      swap(root, child);
      root = child;
    }
  };
  for (uint64_t i = n / 2; i > 0; --i) sift(i - 1, n);
  for (uint64_t end = n; end > 1; --end) {
    swap(0, end - 1);
    sift(0, end - 1);
  }
  for (uint64_t i = 1; i < n; ++i)
    if (parts_[i - 1].key.view().equals(parts_[i].key.view())) [[unlikely]] return Status::Damaged;
  return Status::Ok;
}

Status Package::read_part(StringView name, ByteBuffer* out) const {
  const Part* part = find(name);
  if (!part) [[unlikely]] return Status::Damaged;
  const ArrayView<const media::ZipEntry> entries = zip_.entries();
  media::ZipReader& zip = const_cast<media::ZipReader&>(zip_);   // (extracting reads the source: no state of the reader changes)
  const uint64_t start = out->size();
  const uint32_t count = part->pieces ? part->pieces : 1;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t e = part->entry;
    if (part->pieces) {
      uint32_t idx = 0;
      if (!piece_entries_.view().try_get(uint64_t{part->entry} + i, &idx)) [[unlikely]] return Status::Damaged;
      e = idx;
    }
    if (e >= entries.size()) [[unlikely]] return Status::Damaged;
    const uint64_t used = out->size() - start;
    if (used > kMaxPartBytes) [[unlikely]] return Status::TooLarge;
    if (entries[e].size > kMaxPartBytes - used) [[unlikely]] {
      out->truncate(start);
      return Status::TooLarge;
    }
    if (!zip.extract(entries[e], kMaxPartBytes - used, out)) [[unlikely]] {
      out->truncate(start);
      return Status::Damaged;
    }
  }
  return Status::Ok;
}

Status Package::read_xml_part(StringView part, ByteBuffer* out) const {
  out->clear();
  return read_part(part, out);
}

bool Package::content_type(StringView part, String* out) const {
  out->clear();
  String key(allocator_);
  if (!normalize_part_name(part, &key)) [[unlikely]] return false;
  for (const ContentType& c : overrides_)
    if (c.key.view().equals(key.view())) return out->assign(c.type.view());
  const uint64_t dot = key.view().rfind('.'), slash = key.view().rfind('/');
  if (dot == StringView::npos || (slash != StringView::npos && dot < slash)) return true;
  const StringView ext = key.view().substr(dot + 1);
  for (const ContentType& c : defaults_)
    if (c.key.view().equals(ext)) return out->assign(c.type.view());
  return true;
}

Status Package::read_content_types() {
  ByteBuffer bytes(allocator_);
  if (!has_part("/[Content_Types].xml")) [[unlikely]] return Status::NotXps;
  Status s = read_xml_part("/[Content_Types].xml", &bytes);
  if (s != Status::Ok) [[unlikely]] return s;
  XmlTree tree(allocator_);
  s = tree.parse(StringView(bytes.view()));
  if (s != Status::Ok) [[unlikely]] return s;
  if (!tree.is(tree.root(), "Types")) [[unlikely]] return Status::NotXps;
  for (uint32_t c = tree.first_child(tree.root()); c != XmlTree::kNone; c = tree.next_sibling(c)) {
    StringView type, key;
    if (!tree.attribute(c, "ContentType", &type)) continue;
    ContentType entry(allocator_);
    if (!entry.type.assign(type.trimmed())) [[unlikely]] return Status::OutOfMemory;
    if (tree.is(c, "Default") && tree.attribute(c, "Extension", &key)) {
      for (const char ch : key.trimmed())
        if (!entry.key.push_back(lower(ch))) [[unlikely]] return Status::OutOfMemory;
      if (!defaults_.push_back(static_cast<ContentType&&>(entry))) [[unlikely]] return Status::OutOfMemory;
    } else if (tree.is(c, "Override") && tree.attribute(c, "PartName", &key)) {
      if (!normalize_part_name(key.trimmed(), &entry.key)) [[unlikely]] return Status::OutOfMemory;
      if (!overrides_.push_back(static_cast<ContentType&&>(entry))) [[unlikely]] return Status::OutOfMemory;
    }
  }
  return Status::Ok;
}

Status Package::relationships(StringView part, List<Relationship>* out) const {
  out->clear();
  // "/a/b.xml" -> "/a/_rels/b.xml.rels"; "/" -> "/_rels/.rels"
  String rels(allocator_);
  const uint64_t slash = part.rfind('/');
  const StringView dir = slash == StringView::npos ? StringView("/") : part.first(slash + 1);
  const StringView file = slash == StringView::npos ? part : part.substr(slash + 1);
  if (!rels.assign(dir) || !rels.append("_rels/") || !rels.append(file) || !rels.append(".rels")) [[unlikely]] return Status::OutOfMemory;
  if (!has_part(rels.view())) return Status::Ok;   // no relationships
  ByteBuffer bytes(allocator_);
  Status s = read_xml_part(rels.view(), &bytes);
  if (s != Status::Ok) [[unlikely]] return s;
  XmlTree tree(allocator_);
  s = tree.parse(StringView(bytes.view()));
  if (s != Status::Ok) [[unlikely]] return s;
  if (!tree.is(tree.root(), "Relationships")) [[unlikely]] return Status::Damaged;
  const StringView base = file.empty() ? StringView("/") : part;
  for (uint32_t c = tree.first_child(tree.root()); c != XmlTree::kNone; c = tree.next_sibling(c)) {
    if (!tree.is(c, "Relationship")) continue;
    StringView target, type, id, mode;
    if (!tree.attribute(c, "Target", &target) || !tree.attribute(c, "Type", &type)) [[unlikely]] return Status::Damaged;
    Relationship r(allocator_);
    r.external = tree.attribute(c, "TargetMode", &mode) && mode.trimmed().equals("External");
    if (tree.attribute(c, "Id", &id) && !r.id.assign(id)) [[unlikely]] return Status::OutOfMemory;
    if (!r.type.assign(type.trimmed())) [[unlikely]] return Status::OutOfMemory;
    if (r.external) {
      if (!r.target.assign(target)) [[unlikely]] return Status::OutOfMemory;
    } else if (!resolve_part_uri(base, target, &r.target)) {
      continue;   // (a target that is no part name: nothing to follow)
    }
    if (!out->push_back(static_cast<Relationship&&>(r))) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

bool Package::related_part(StringView part, StringView type, StringView type_oxps, String* out) const {
  List<Relationship> rels(allocator_);
  if (relationships(part, &rels) != Status::Ok) return false;
  for (const Relationship& r : rels) {
    if (!r.external && is_type(r.type.view(), type, type_oxps) && has_part(r.target.view())) return out->assign(r.target.view());
  }
  return false;
}

Status Package::open(ConstByteView zip) {
  data_ = zip;
  source_ = media::MemoryZipSource(zip);
  if (!zip_.open()) [[unlikely]] return Status::NotXps;
  Status s = index_parts();
  if (s != Status::Ok) [[unlikely]] return s;
  s = read_content_types();
  if (s != Status::Ok) [[unlikely]] return s;
  List<Relationship> rels(allocator_);
  s = relationships("/", &rels);
  if (s != Status::Ok) [[unlikely]] return s;
  for (const Relationship& r : rels) {
    if (r.external) continue;
    const bool ms = r.type.view().equals(kRelFixedRepresentation), open = r.type.view().equals(kRelFixedRepresentationOxps);
    if (!ms && !open) continue;
    if (!sequence_.assign(r.target.view())) [[unlikely]] return Status::OutOfMemory;
    oxps_ = open;
    break;
  }
  if (sequence_.empty() || !has_part(sequence_.view())) [[unlikely]] return Status::NotXps;
  return read_sequence();
}

Status Package::read_sequence() {
  ByteBuffer bytes(allocator_);
  Status s = read_xml_part(sequence_.view(), &bytes);
  if (s != Status::Ok) [[unlikely]] return s;
  XmlTree tree(allocator_);
  s = tree.parse(StringView(bytes.view()));
  if (s != Status::Ok) [[unlikely]] return s;
  const StringView ns = tree.namespace_of(tree.root());
  if (!ns.equals(kNsXps) && !ns.equals(kNsOxps)) [[unlikely]] return Status::NotXps;
  if (!related_part(sequence_.view(), kRelPrintTicket, kRelPrintTicketOxps, &job_ticket_)) job_ticket_.clear();
  if (tree.is(tree.root(), "FixedDocument")) {   // (a start part that is a lone FixedDocument: some producers write that)
    return read_document(sequence_.view(), 0);
  }
  if (!tree.is(tree.root(), "FixedDocumentSequence")) [[unlikely]] return Status::NotXps;
  for (uint32_t c = tree.first_child(tree.root()); c != XmlTree::kNone; c = tree.next_sibling(c)) {
    if (!tree.is(c, "DocumentReference")) continue;
    StringView source;
    if (!tree.attribute(c, "Source", &source)) [[unlikely]] return Status::Damaged;
    String part(allocator_);
    if (!resolve_part_uri(sequence_.view(), source, &part)) [[unlikely]] return Status::Damaged;
    if (documents_.count() >= kMaxDocuments) [[unlikely]] return Status::TooLarge;
    s = read_document(part.view(), static_cast<uint32_t>(documents_.count()));
    if (s != Status::Ok) [[unlikely]] return s;
  }
  if (documents_.count() == 0) [[unlikely]] return Status::Damaged;
  return Status::Ok;
}

Status Package::read_document(StringView part, uint32_t index) {
  for (const DocumentInfo& d : documents_)   // the same document twice is a loop a printer would print for ever
    if (d.part.view().equals_ignore_case(part)) [[unlikely]] return Status::Damaged;
  ByteBuffer bytes(allocator_);
  Status s = read_xml_part(part, &bytes);
  if (s != Status::Ok) [[unlikely]] return s;
  XmlTree tree(allocator_);
  s = tree.parse(StringView(bytes.view()));
  if (s != Status::Ok) [[unlikely]] return s;
  if (!tree.is(tree.root(), "FixedDocument")) [[unlikely]] return Status::Damaged;
  DocumentInfo doc(allocator_);
  if (!doc.part.assign(part)) [[unlikely]] return Status::OutOfMemory;
  if (!related_part(part, kRelPrintTicket, kRelPrintTicketOxps, &doc.ticket)) doc.ticket.clear();
  doc.first_page = static_cast<uint32_t>(pages_.count());
  for (uint32_t c = tree.first_child(tree.root()); c != XmlTree::kNone; c = tree.next_sibling(c)) {
    if (!tree.is(c, "PageContent")) continue;
    StringView source, w, h;
    if (!tree.attribute(c, "Source", &source)) [[unlikely]] return Status::Damaged;
    if (pages_.count() >= kMaxPages) [[unlikely]] return Status::TooLarge;
    PageInfo page(allocator_);
    if (!resolve_part_uri(part, source, &page.part)) [[unlikely]] return Status::Damaged;
    if (!has_part(page.part.view())) [[unlikely]] return Status::Damaged;
    page.document = index;
    // Width and Height are hints; parsed by the page reader's number syntax later when needed. Simple decimal here.
    auto number = [](StringView v, double* out) {
      v = v.trimmed();
      double value = 0, scale = 0;
      bool any = false;
      for (const char ch : v) {
        if (uint32_t(ch - '0') < 10) {
          any = true;
          if (scale == 0) value = value * 10 + (ch - '0');
          else { value += (ch - '0') * scale; scale /= 10; }
        } else if (ch == '.' && scale == 0) {
          scale = 0.1;
        } else {
          return false;
        }
      }
      if (any) *out = value;
      return any;
    };
    if (tree.attribute(c, "Width", &w)) (void)number(w, &page.width);
    if (tree.attribute(c, "Height", &h)) (void)number(h, &page.height);
    if (!related_part(page.part.view(), kRelPrintTicket, kRelPrintTicketOxps, &page.ticket)) page.ticket.clear();
    if (!pages_.push_back(static_cast<PageInfo&&>(page))) [[unlikely]] return Status::OutOfMemory;
  }
  doc.page_count = static_cast<uint32_t>(pages_.count()) - doc.first_page;
  if (!documents_.push_back(static_cast<DocumentInfo&&>(doc))) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

}  // namespace document::xps
