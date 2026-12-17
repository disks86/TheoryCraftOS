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

#include "Knowledge/ArchivePages.hpp"
#include "Browser/WebUrl.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

namespace {

constexpr StringView kScheme = "https://", kDomain = ".zim.internal", kPictureMark = "view-";
constexpr uint32_t kHostDigits = 32;

constexpr bool is_alphanumeric(char c) { return static_cast<uint8_t>(c - '0') < 10 || static_cast<uint8_t>((c | 0x20) - 'a') < 26; }

bool append_encoded(StringView path, String* out) {
  constexpr StringView kDigits = "0123456789ABCDEF", kPlain = "-._~/!$&'()*+,;=:@";
  for (const char c : path) {
    const uint8_t b = static_cast<uint8_t>(c);
    const bool plain = is_alphanumeric(c) || kPlain.contains(c);
    if (!(plain ? out->push_back(c) : out->push_back('%') && out->push_back(kDigits[b >> 4]) && out->push_back(kDigits[b & 15]))) [[unlikely]] return false;
  }
  return true;
}

// The type without its parameters, in small letters as archives write them ("text/html").
StringView bare_type(StringView type) {
  const uint64_t end = type.find(';');
  return (end == StringView::npos ? type : type.first(end)).trimmed();
}

bool is_page_type(StringView type) {
  const StringView t = bare_type(type);
  return t.empty() || t == "text/html" || t == "application/xhtml+xml" || t == "text/plain" || t == "application/json" || t == "text/xml" || t == "application/xml" || t == "text/markdown";
}

// Pages made here: short, in the reader's colours.
bool message_page(StringView title, StringView text, browser::NetResponse* r) {
  String page(r->allocator);
  return page.assign("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>") && append_escaped(title, &page) && page.append("</title></head><body><h1>") && append_escaped(title, &page) && page.append("</h1><p>") &&
         append_escaped(text, &page) && page.append("</p></body></html>") && r->headers.assign("Content-Type: text/html; charset=utf-8\r\n") && r->body.append(page.view().bytes());
}

bool answer(uint32_t status, StringView reason, browser::NetResponse* r) {
  r->status = status;
  r->body.clear();
  return r->reason.assign(reason);
}

// The content of an entry, read from the archive when it is asked for. It keeps the library open.
class EntryByteSource final : public media::IByteSource {
 public:
  EntryByteSource(SharedPointer<Book> book, const ZimRange& place) : book_(util::move(book)), place_(place) {}
  uint64_t size() const override { return place_.length; }
  uint64_t read(uint64_t offset, ByteView out) override {
    if (offset >= place_.length) return 0;
    const ByteView wanted = out.at_most(place_.length - offset);
    return book_->archive().read_file(place_.offset + offset, wanted) ? wanted.size() : 0;
  }

 private:
  SharedPointer<Book> book_;
  ZimRange place_;
};

}  // namespace

bool append_escaped(StringView text, String* out) {
  for (const char c : text) {
    const StringView escaped = c == '<' ? StringView("&lt;") : c == '>' ? StringView("&gt;") : c == '&' ? StringView("&amp;") : c == '"' ? StringView("&quot;") : StringView(&c, 1);
    if (!out->append(escaped)) [[unlikely]] return false;
  }
  return true;
}

bool entry_address(Book& book, const ZimEntry& entry, String* out) {
  if (!out->assign(kScheme) || !out->append(book.host()) || !out->append(kDomain) || !out->push_back('/')) [[unlikely]] return false;
  if (!book.archive().header().one_namespace() && (!out->push_back(entry.space) || !out->push_back('/'))) [[unlikely]] return false;
  return append_encoded(entry.path, out);
}

bool picture_address(StringView address, String* out) {
  return address.starts_with(kScheme) && out->assign(kScheme) && out->append(kPictureMark) && out->append(address.without_prefix(kScheme.size()));
}

bool parse_address(StringView address, ArchiveAddress* out) {
  allocators::IAllocator& a = out->host.allocator();
  browser::WebUrl url(a);
  if (!browser::WebUrl::parse(a, address, nullptr, &url) || url.scheme != "https" || !url.host.view().ends_with(kDomain)) return false;
  StringView host = url.host.view().without_suffix(kDomain.size());
  out->picture = host.starts_with(kPictureMark);
  if (out->picture) host = host.without_prefix(kPictureMark.size());
  if (host.size() != kHostDigits) return false;
  for (const char c : host)
    if (!is_alphanumeric(c)) return false;
  const StringView path = url.path.view().starts_with('/') ? url.path.view().without_prefix(1) : url.path.view();
  return out->host.assign(host) && browser::WebUrl::percent_decode(path, &out->path) && browser::WebUrl::percent_decode(url.has_query ? url.query.view() : StringView(), &out->query) &&
         out->fragment.assign(url.has_fragment ? url.fragment.view() : StringView());
}

ZimResult find_entry(Book& book, const ArchiveAddress& address, bool resolved, ZimEntry* out) {
  ZimArchive& archive = book.archive();
  StringView path = address.path;
  ZimResult r = ZimResult::Missing;
  if (path.empty()) {
    r = archive.main_page(out);
  } else {
    char space = 'C';
    if (!archive.header().one_namespace()) {
      // "A/Aspirin", and for links that leave the letter out, the articles
      const bool named = path.size() > 2 && path[1] == '/';
      space = named ? path[0] : 'A';
      if (named) path = path.without_prefix(2);
    }
    // (an address with a question is a page of its own in an archive of a web site)
    if (!address.query.empty()) {
      String with_query(book.archive().allocator());
      if (!with_query.assign(path) || !with_query.push_back('?') || !with_query.append(address.query)) [[unlikely]] return ZimResult::OutOfMemory;
      r = archive.find(space, with_query, out);
    }
    if (r == ZimResult::Missing) r = archive.find(space, path, out);
  }
  return r == ZimResult::Ok && resolved ? archive.resolve(out) : r;
}

PageKind classify(IBookShelf& shelf, allocators::IAllocator& allocator, StringView address, SharedPointer<Book>* book, ZimEntry* entry) {
  ArchiveAddress parts(allocator);
  if (!parse_address(address, &parts)) return PageKind::Foreign;
  *book = shelf.book_by_host(parts.host);
  if (!*book || find_entry(**book, parts, /*resolved=*/true, entry) != ZimResult::Ok) return PageKind::Missing;
  const StringView type = (*book)->archive().mime_type(*entry);
  if (parts.picture || is_page_type(type)) return PageKind::Page;
  return type.starts_with("image/") ? PageKind::Picture : PageKind::Document;
}

bool ArchivePages::is_allowed(const browser::NetRequest& request, const ArchiveAddress& address) const {
  if (request.initiator.empty()) return true;
  ArchiveAddress page(allocator_);
  return parse_address(request.initiator, &page) && page.host == address.host;
}

UniquePointer<media::IByteSource> ArchivePages::open_source(const browser::NetRequest& request) {
  UniquePointer<media::IByteSource> none;
  ArchiveAddress address(allocator_);
  if (!parse_address(request.url, &address) || address.picture || !is_allowed(request, address)) return none;
  SharedPointer<Book> book = shelf_.book_by_host(address.host);
  if (!book) return none;
  ZimEntry entry(allocator_);
  ZimRange place;
  // (What is compressed in the archive is small, and fetched whole.)
  if (find_entry(*book, address, /*resolved=*/true, &entry) != ZimResult::Ok || book->archive().place_of(entry, &place) != ZimResult::Ok) return none;
  return UniquePointer<EntryByteSource>::make(allocator_, util::move(book), place);
}

bool ArchivePages::exchange(const browser::NetRequest& request, browser::NetResponse* r) {
  ArchiveAddress address(allocator_);
  r->headers.clear();
  r->redirected = r->opaque = false;
  if (!r->url.assign(request.url)) [[unlikely]] return false;
  if (!parse_address(request.url, &address)) {
    (void)r->error.assign("This is not in the library. The Knowledge Base does not use the network to show pages.");
    return false;
  }
  if (!request.method.equals("GET") && !request.method.equals("HEAD")) return answer(405, "Method Not Allowed", r) && r->headers.assign("Content-Type: text/plain\r\n");
  const SharedPointer<Book> book = shelf_.book_by_host(address.host);
  if (!is_allowed(request, address)) return answer(403, "Forbidden", r) && r->headers.assign("Content-Type: text/plain\r\n");
  if (!book) return answer(410, "Gone", r) && message_page("The library is not here any more", "It was deleted or replaced by a newer version. Choose another library or search again.", r);

  ZimArchive& archive = book->archive();
  ZimEntry entry(allocator_);
  ZimResult found = find_entry(*book, address, /*resolved=*/false, &entry);
  if (found == ZimResult::Ok && (entry.redirect || address.path.empty())) {
    // Told to the page view, so that the address it shows, and what links on the page are relative to, are those of the real page.
    found = archive.resolve(&entry);
    String target(allocator_);
    if (found == ZimResult::Ok) {
      if (!entry_address(*book, entry, &target)) [[unlikely]] return false;
      if (!address.fragment.empty() && (!target.push_back('#') || !target.append(address.fragment))) [[unlikely]] return false;
      return answer(302, "Found", r) && r->headers.assign("Location: ") && r->headers.append(target) && r->headers.append("\r\n");
    }
  }
  if (found == ZimResult::Missing)
    return answer(404, "Not Found", r) && message_page("This page is not in the library", "The makers of the library left it out, or the link has a mistake. Go back, or search for what you need.", r);
  const StringView type = archive.mime_type(entry);
  if (found == ZimResult::Ok && address.picture) {
    String page(allocator_), source(allocator_);
    if (!entry_address(*book, entry, &source)) [[unlikely]] return false;
    return answer(200, "OK", r) && page.assign("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>") && append_escaped(entry.title, &page) &&
           page.append("</title></head><body><p><img style=\"max-width:100%\" src=\"") && append_escaped(source, &page) && page.append("\" alt=\"") && append_escaped(entry.title, &page) &&
           page.append("\"></p></body></html>") && r->headers.assign("Content-Type: text/html; charset=utf-8\r\n") && r->body.append(page.view().bytes());
  }
  r->body.clear();
  if (found == ZimResult::Ok) found = archive.read(entry, kMaxBodyBytes, &r->body);
  if (found == ZimResult::TooLarge) return answer(413, "Content Too Large", r) && message_page("This is too large to be shown here", "Open the link to it to hand it to another application.", r);
  if (found != ZimResult::Ok) [[unlikely]] return answer(500, "Internal Server Error", r) && message_page("This page cannot be read", "The library's file is damaged, or the disk reported an error. Downloading the library again may help.", r);
  r->status = 200;
  if (!r->reason.assign("OK") || !r->headers.assign("Content-Type: ") || !r->headers.append(type.empty() ? StringView("text/html") : type)) [[unlikely]] return false;
  // (archives are always in UTF-8, and rarely say so)
  const bool text = type.empty() || type.starts_with("text/") || bare_type(type) == "application/javascript" || bare_type(type) == "application/json";
  if (text && !type.contains("charset") && !r->headers.append("; charset=utf-8")) [[unlikely]] return false;
  if (!r->headers.append("\r\n")) [[unlikely]] return false;
  if (request.method.equals("HEAD")) r->body.clear();
  return true;
}

bool ArchivePages::fetch(StringView address, browser::PageResult* result) {
  browser::NetResponse response(allocator_);
  browser::NetRequest request;
  String url(allocator_);
  if (!url.assign(address)) [[unlikely]] return false;
  constexpr uint32_t kMaxHops = 4;
  for (uint32_t hop = 0; hop < kMaxHops; ++hop) {
    request.url = url;
    if (!exchange(request, &response)) {
      (void)result->error.assign(response.error);
      return false;
    }
    if (response.status != 302) break;
    constexpr StringView kLocation = "Location: ";
    if (!url.assign(response.headers.view().without_prefix(kLocation.size()).trimmed())) [[unlikely]] return false;
  }
  constexpr StringView kType = "Content-Type: ";
  result->status = response.status;
  result->body.clear();
  return result->final_address.assign(url) && result->content_type.assign(response.headers.view().without_prefix(kType.size()).trimmed()) && result->body.append(response.body.view());
}

}  // namespace knowledge
