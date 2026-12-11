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

// An XPS document as an Open Packaging Conventions package (ECMA-376 Part 2, ECMA-388 chapter 10): a ZIP archive (media::ZipReader)
// whose parts are named by URIs, typed by [Content_Types].xml and linked by relationship parts (_rels/.rels and <dir>/_rels/<name>.rels).
//
// open() finds the start part (the package relationship of type fixedrepresentation, Microsoft XPS or OpenXPS), reads the
// FixedDocumentSequence, each FixedDocument it references and the PageContent entries of each, and the PrintTicket relationships of the
// sequence (the job), each document and each page. Parts may be stored whole or interleaved as pieces ("<part>/[0].piece" ...
// "<part>/[n].last.piece"); part names compare without regard to ASCII case and with %XX escapes decoded, as OPC says. A DiscardControl
// part only matters to a consumer that streams the package, and digital signatures and core properties do not change what is drawn: they
// are not read.
//
// The archive is untrusted: every part is bounded (kMaxPartBytes), the number of documents and pages is limited, and a missing or damaged
// part, a page without a FixedPage, or a loop in the references is an error rather than a guess.
#pragma once
#include "Document/Xps/XpsTypes.hpp"
#include "Media/Zip.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace document::xps {

struct Relationship {
  explicit Relationship(allocators::IAllocator& a) : id(a), type(a), target(a) {}
  Relationship(Relationship&&) = default;
  Relationship& operator=(Relationship&&) = default;
  String id, type;
  String target;           // an absolute part name for an internal target (fragment removed), the URI as written for an external one
  bool external = false;
};

struct PageInfo {
  explicit PageInfo(allocators::IAllocator& a) : part(a), ticket(a) {}
  PageInfo(PageInfo&&) = default;
  PageInfo& operator=(PageInfo&&) = default;
  String part;             // the FixedPage
  String ticket;           // its PrintTicket part, or empty
  double width = 0, height = 0;   // PageContent's hints (1/96 inch), 0 when not given: the FixedPage has the real size
  uint32_t document = 0;
};

struct DocumentInfo {
  explicit DocumentInfo(allocators::IAllocator& a) : part(a), ticket(a) {}
  DocumentInfo(DocumentInfo&&) = default;
  DocumentInfo& operator=(DocumentInfo&&) = default;
  String part, ticket;
  uint32_t first_page = 0, page_count = 0;
};

// Resolves `reference` (an absolute or relative URI as written in `base_part`) to an absolute part name: "../a/b.png" against
// "/Documents/1/Pages/1.fpage" is "/Documents/1/a/b.png". A fragment (#...) goes to `fragment` (may be null). False for an external URI
// (one with a scheme), an empty one, or one that climbs above the root.
[[nodiscard]] bool resolve_part_uri(StringView base_part, StringView reference, String* out, String* fragment = nullptr);
// The form two part names are compared in: '/' first, %XX decoded, ASCII lower case.
[[nodiscard]] bool normalize_part_name(StringView name, String* out);

class Package {
 public:
  explicit Package(allocators::IAllocator& allocator);
  Package(const Package&) = delete;
  Package& operator=(const Package&) = delete;

  // Reads the package's structure. `zip` must stay valid while the package is used.
  [[nodiscard]] Status open(ConstByteView zip);

  bool oxps() const { return oxps_; }   // the start part was linked with the OpenXPS relationship type
  StringView sequence() const { return sequence_.view(); }
  StringView job_ticket() const { return job_ticket_.view(); }
  ArrayView<const DocumentInfo> documents() const { return documents_.view(); }
  ArrayView<const PageInfo> pages() const { return pages_.view(); }

  bool has_part(StringView part) const;
  // Appends the part's bytes (pieces joined) to `out`.
  [[nodiscard]] Status read_part(StringView part, ByteBuffer* out) const;
  // The part's content type ([Content_Types].xml: its Override, else the Default of its extension); empty if it has none.
  [[nodiscard]] bool content_type(StringView part, String* out) const;
  // The relationships whose source is `part` ("/" for the package's own).
  [[nodiscard]] Status relationships(StringView part, List<Relationship>* out) const;
  // The target of the first relationship of `part` with either type, resolved; false if there is none.
  [[nodiscard]] bool related_part(StringView part, StringView type, StringView type_oxps, String* out) const;

 private:
  struct Part {
    explicit Part(allocators::IAllocator& a) : key(a) {}
    Part(Part&&) = default;
    Part& operator=(Part&&) = default;
    String key;               // normalized name
    uint32_t entry = 0;       // the ZIP entry, or the first piece's
    uint32_t pieces = 0;      // 0: stored whole; else how many pieces (entries piece_entries_[entry .. entry + pieces))
  };
  struct ContentType {
    explicit ContentType(allocators::IAllocator& a) : key(a), type(a) {}
    ContentType(ContentType&&) = default;
    ContentType& operator=(ContentType&&) = default;
    String key, type;         // key: a normalized part name, or an extension in lower case
  };

  [[nodiscard]] Status index_parts();
  [[nodiscard]] Status read_content_types();
  [[nodiscard]] Status read_sequence();
  [[nodiscard]] Status read_document(StringView part, uint32_t index);
  const Part* find(StringView part) const;
  [[nodiscard]] Status read_xml_part(StringView part, ByteBuffer* out) const;

  allocators::IAllocator& allocator_;
  ConstByteView data_;
  media::MemoryZipSource source_;
  media::ZipReader zip_;
  List<Part> parts_;          // sorted by key
  List<uint32_t> piece_entries_;
  List<ContentType> overrides_, defaults_;
  String sequence_, job_ticket_;
  List<DocumentInfo> documents_;
  List<PageInfo> pages_;
  bool oxps_ = false;
};

}  // namespace document::xps
