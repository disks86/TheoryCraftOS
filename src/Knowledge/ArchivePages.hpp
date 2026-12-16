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

// Hands the pages of the open libraries to the browser's page view, as if each library were a web site of its own:
//
//   https://<32 hexadecimal digits of the archive>.zim.internal/<path of the entry>
//
// so that links, pictures, style sheets and scripts of an archive work as their makers wrote them. A page gets what is in its own library only: not what is in another
// one, which it could otherwise show or run, if it knew that library's number, and so learn what is on this computer. (A link to a page of another library works.)
// Nothing else can be reached through this: every other address is refused, whatever a page asks for, so reading never touches the network.
#pragma once
#include "Browser/IPageLoader.hpp"
#include "Knowledge/Book.hpp"
#include "Utility/SharedPointer.hpp"

namespace knowledge {

// Where the open libraries are found (KnowledgeService).
class IBookShelf {
 public:
  // The library whose Book::host() this is; null if it is not here (any more).
  virtual SharedPointer<Book> book_by_host(StringView host) = 0;

 protected:
  constexpr IBookShelf() = default;
  ~IBookShelf() = default;
};

// What kind of thing an address leads to, for the window to decide who shows it.
enum class PageKind : uint8_t {
  Foreign,       // not in a library: a link to the Internet, or to another program
  Missing,       // in a library, but not there
  Page,          // text the page view shows
  Picture,       // shown on a page of its own (picture_address)
  Document,      // anything else: for another application
};

// The address of an entry. `path` is the entry's, for an old archive (ZimHeader::one_namespace) with its namespace before it.
[[nodiscard]] bool entry_address(Book& book, const ZimEntry& entry, String* out);
// The address of a page that shows a picture of the archive by itself.
[[nodiscard]] bool picture_address(StringView address, String* out);

// The parts of an address of this kind. False for any other.
struct ArchiveAddress {
  explicit ArchiveAddress(allocators::IAllocator& a) : host(a), path(a), query(a), fragment(a) {}
  String host;                   // the 32 digits
  String path, query;            // decoded, without the leading slash and the question mark
  String fragment;
  bool picture = false;          // it is one of picture_address()
};
[[nodiscard]] bool parse_address(StringView address, ArchiveAddress* out);

// The entry an address leads to, redirections followed if `resolved`. Missing if there is none.
[[nodiscard]] ZimResult find_entry(Book& book, const ArchiveAddress& address, bool resolved, ZimEntry* out);
// Finds out what an address leads to. For Page, Picture and Document *book and *entry say where it is.
[[nodiscard]] PageKind classify(IBookShelf& shelf, allocators::IAllocator& allocator, StringView address, SharedPointer<Book>* book, ZimEntry* entry);

// For the page view. May be called from several threads at once.
class ArchivePages final : public browser::IPageLoader {
 public:
  static constexpr uint64_t kMaxBodyBytes = 96u << 20;      // of what is handed over whole; sounds and videos are read while they play (open_source)

  ArchivePages(IBookShelf& shelf, allocators::IAllocator& allocator) : shelf_(shelf), allocator_(allocator) {}
  bool exchange(const browser::NetRequest& request, browser::NetResponse* response) override;
  bool fetch(StringView address, browser::PageResult* result) override;
  UniquePointer<media::IByteSource> open_source(const browser::NetRequest& request) override;

 private:
  // Whether the page that asks, if one does, is of the library the address is in.
  bool is_allowed(const browser::NetRequest& request, const ArchiveAddress& address) const;

  IBookShelf& shelf_;
  allocators::IAllocator& allocator_;
};

// Text as it has to be written inside HTML, also in attributes in double quotes. Appends. False if memory ran out.
[[nodiscard]] bool append_escaped(StringView text, String* out);

}  // namespace knowledge
