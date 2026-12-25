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

#include "Bible/Download.hpp"
#include "Bible/Library.hpp"
#include "Presentation/Xml.hpp"

namespace bible {

namespace {

constexpr uint64_t kMaxIndexBytes = 1ull << 20;
constexpr uint64_t kMaxFileListBytes = 256ull << 10;

constexpr CategoryFeed kFeeds[] = {
    {ModuleKind::Bible, "Bibles", "https://www.e-sword.net/bibles.xml"},
    {ModuleKind::Commentary, "Commentaries", "https://www.e-sword.net/commentaries.xml"},
    {ModuleKind::Dictionary, "Dictionaries", "https://www.e-sword.net/dictionaries.xml"},
    {ModuleKind::Dictionary, "Lexicons", "https://www.e-sword.net/lexicons.xml"},
    {ModuleKind::Devotions, "Devotions", "https://www.e-sword.net/devotions.xml"},
    {ModuleKind::Topics, "Topics", "https://www.e-sword.net/topics.xml"},
};

bool fail_message(String* error, StringView text) {
  (void)error->assign(text);
  return false;
}

// A number with optional thousands separators, as the feed writes sizes ("5,011,456").
bool parse_size(StringView text, uint64_t* out) {
  uint64_t value = 0;
  bool any = false;
  for (const char c : text.trimmed().chars()) {
    if (c == ',') continue;
    if (c < '0' || c > '9') return false;
    if (value > (UINT64_MAX - static_cast<uint64_t>(c - '0')) / 10) return false;
    value = value * 10 + static_cast<uint64_t>(c - '0');
    any = true;
  }
  if (!any) return false;
  *out = value;
  return true;
}

// The file name of a URL: after the last '/', before any '?' or '#'.
StringView url_file_name(StringView url) {
  const uint64_t slash = url.rfind('/');
  StringView leaf = slash == StringView::npos ? url : url.substr(slash + 1);
  const uint64_t end = leaf.find(StringView("?")) , hash = leaf.find(StringView("#"));
  uint64_t cut = leaf.size();
  if (end != StringView::npos && end < cut) cut = end;
  if (hash != StringView::npos && hash < cut) cut = hash;
  return leaf.first(cut);
}

bool assign_trimmed(String* out, StringView text) { return out->assign(text.trimmed()); }

// Moves the reader to the document's root start tag. A real feed begins with an XML declaration and blank space, which come as text events.
bool to_root(presentation::xml::Reader& reader) {
  for (;;) {
    const presentation::xml::Event event = reader.next();
    if (event == presentation::xml::Event::Start) return true;
    if (event == presentation::xml::Event::Eof) return false;
  }
}

// Resolves e-Sword's root Elements: <Bibles>, <Commentaries>, ... .
StringView root_name(ModuleKind kind) {
  switch (kind) {
    case ModuleKind::Bible: return "Bibles";
    case ModuleKind::Commentary: return "Commentaries";
    case ModuleKind::Dictionary: return "Dictionaries";
    case ModuleKind::Devotions: return "Devotions";
    case ModuleKind::Topics: return "Topics";
    case ModuleKind::None: break;
  }
  return "";
}

struct FetchContext {
  filesystem::IFile* file = nullptr;
  uint64_t at = 0;
  const String* name = nullptr;
  uint32_t index = 0, count = 0;
  uint64_t total = 0;
  IDownloadObserver* observer = nullptr;
  DownloadStatus failure = DownloadStatus::Ok;   // set by the sink: WriteFailed / NoSpace / Stopped
  filesystem::Status file_status = filesystem::Status::Ok;
};

bool fetch_sink(void* raw, ConstByteView bytes) {
  FetchContext& c = *static_cast<FetchContext*>(raw);
  if (!bytes.empty()) {
    uint64_t put = 0;
    const filesystem::Status status = c.file->write(c.at, bytes, &put);
    if (status != filesystem::Status::Ok || put != bytes.size()) {
      c.failure = status == filesystem::Status::NoSpace ? DownloadStatus::NoSpace : DownloadStatus::WriteFailed;
      c.file_status = status;
      return false;
    }
    c.at += bytes.size();
  }
  if (c.observer) {
    DownloadProgress progress;
    progress.file = c.name->view();
    progress.index = c.index;
    progress.count = c.count;
    progress.done = c.at;
    progress.total = c.total;
    if (!c.observer->on_downloaded(progress)) {
      c.failure = DownloadStatus::Stopped;
      return false;
    }
  }
  return true;
}

}  // namespace

ArrayView<const CategoryFeed> repository_feeds() { return ArrayView<const CategoryFeed>(kFeeds, sizeof(kFeeds) / sizeof(kFeeds[0])); }

bool is_readable_module(StringView name) {
  const uint64_t dot = name.rfind('.');
  if (dot == StringView::npos) return false;
  const StringView ending = name.substr(dot + 1);
  constexpr const char* kReadable[] = {"bblx", "bbli", "cmtx", "cmti", "dctx", "dcti", "lexx", "lexi", "topx", "topi", "refi", "devx", "devi", "notx", "noti"};
  for (const char* e : kReadable)
    if (ending.equals_ignore_case(StringView(e))) return true;
  return false;
}

bool repository_url(StringView path, String* out) {
  path = path.trimmed();
  if (path.empty()) return false;
  if (path.starts_with("https://") || path.starts_with("http://")) return out->assign(path);
  if (!path.starts_with('/')) return false;
  return out->assign(StringView(kRepositoryBase)) && out->append(path);
}

bool parse_index(allocators::IAllocator& allocator, ModuleKind kind, StringView xml, Offers* out) {
  const StringView expected = root_name(kind);
  if (expected.empty()) return false;
  presentation::xml::Reader reader(xml);
  if (!to_root(reader)) return false;
  const StringView root = reader.local();
  const bool right_root = kind == ModuleKind::Dictionary ? (root.equals("Dictionaries") || root.equals("Lexicons")) : root.equals(expected);
  if (!right_root) return false;
  const uint32_t root_depth = reader.depth();
  String value(allocator);
  while (reader.next_child(root_depth)) {
    if (!reader.is("Description")) continue;
    UniquePointer<Offer> offer = UniquePointer<Offer>::make(allocator, allocator);
    if (!offer) [[unlikely]] return false;
    offer->kind = kind;
    String premium(allocator), link(allocator), files(allocator), size_text(allocator);
    const uint32_t description_depth = reader.depth();
    while (reader.next_child(description_depth)) {
      const StringView name = reader.local();
      String* target = nullptr;
      if (name.equals("Title")) target = &offer->title;
      else if (name.equals("Caption")) target = &offer->caption;
      else if (name.equals("Language")) target = &offer->language;
      else if (name.equals("Comments")) target = &offer->comments;
      else if (name.equals("Version")) target = &offer->version;
      else if (name.equals("Date")) target = &offer->date;
      else if (name.equals("Premium")) target = &premium;
      else if (name.equals("Link")) target = &link;
      else if (name.equals("Files")) target = &files;
      else if (name.equals("Size")) target = &size_text;
      if (!target) continue;
      value.clear();
      if (!reader.read_text(&value)) [[unlikely]] return false;
      if (!assign_trimmed(target, value.view())) [[unlikely]] return false;
    }
    if (premium.view().equals_ignore_case("true")) continue;
    if (offer->title.empty()) continue;
    uint64_t bytes = 0;
    (void)parse_size(size_text.view(), &bytes);
    if (!link.empty()) {
      const StringView leaf = url_file_name(link.view());
      if (is_readable_module(leaf)) {
        ModuleFile file(allocator);
        if (!file.url.assign(link.view()) || !file.name.assign(leaf)) [[unlikely]] return false;
        file.bytes = bytes;
        if (!offer->files.push_back(static_cast<ModuleFile&&>(file))) [[unlikely]] return false;
        offer->bytes = bytes;
        if (!out->push_back(static_cast<UniquePointer<Offer>&&>(offer))) [[unlikely]] return false;
        continue;
      }
    }
    if (!files.empty()) {
      if (!offer->list.assign(files.view())) [[unlikely]] return false;
      if (!out->push_back(static_cast<UniquePointer<Offer>&&>(offer))) [[unlikely]] return false;
    }
    // (an offer whose only file is packed or is not a module is left out)
  }
  return true;
}

bool parse_file_list(allocators::IAllocator& allocator, StringView xml, List<ModuleFile>* out) {
  presentation::xml::Reader reader(xml);
  if (!to_root(reader) || !reader.is("Files")) return false;
  const uint32_t root_depth = reader.depth();
  String value(allocator), size_text(allocator);
  while (reader.next_child(root_depth)) {
    if (!reader.is("Description")) continue;
    String url(allocator), name(allocator);
    size_text.clear();
    const uint32_t depth = reader.depth();
    while (reader.next_child(depth)) {
      const StringView tag = reader.local();
      if (tag.equals("File")) {
        value.clear();
        if (!reader.read_text(&value)) [[unlikely]] return false;
        if (!assign_trimmed(&url, value.view())) [[unlikely]] return false;
      } else if (tag.equals("Size")) {
        value.clear();
        if (!reader.read_text(&value)) [[unlikely]] return false;
        if (!assign_trimmed(&size_text, value.view())) [[unlikely]] return false;
      }
    }
    const StringView leaf = url_file_name(url.view());
    if (url.empty() || !is_readable_module(leaf)) continue;
    ModuleFile file(allocator);
    if (!file.url.assign(url.view()) || !file.name.assign(leaf)) [[unlikely]] return false;
    (void)parse_size(size_text.view(), &file.bytes);
    if (!out->push_back(static_cast<ModuleFile&&>(file))) [[unlikely]] return false;
  }
  return true;
}

// -------------------------------------------------------------------------------------------------------------------- Downloader

DownloadStatus Downloader::catalog(bool* cancel, Offers* out, String* error) {
  out->clear();
  error->clear();
  if (cancel && *cancel) return DownloadStatus::Stopped;
  Offers listed(allocator_);
  String body(allocator_), url(allocator_);
  for (const CategoryFeed& feed : repository_feeds()) {
    if (cancel && *cancel) return DownloadStatus::Stopped;
    uint32_t status = 0;
    if (!network_.fetch(StringView(feed.url), kMaxIndexBytes, &body, &status)) {
      if (cancel && *cancel) return DownloadStatus::Stopped;
      if (!error->assign(network_.last_error()) || !error->append(" while reading the ") || !error->append(feed.name) || !error->append(" list"))
        return DownloadStatus::OutOfMemory;
      return DownloadStatus::Failed;
    }
    if (status != 200) {
      if (!error->assign("the server answered ") || !error->append_uint(status) || !error->append(" for the ") || !error->append(feed.name) || !error->append(" list"))
        return DownloadStatus::OutOfMemory;
      return DownloadStatus::Failed;
    }
    Offers parsed(allocator_);
    if (!parse_index(allocator_, feed.kind, body.view(), &parsed)) {
      if (!error->assign("the ") || !error->append(feed.name) || !error->append(" list could not be read")) return DownloadStatus::OutOfMemory;
      return DownloadStatus::Failed;
    }
    for (UniquePointer<Offer>& o : parsed.view()) {
      if (!o->list.empty()) {
        if (!repository_url(o->list.view(), &url)) continue;
        if (cancel && *cancel) return DownloadStatus::Stopped;
        if (!network_.fetch(url.view(), kMaxFileListBytes, &body, &status)) {
          if (cancel && *cancel) return DownloadStatus::Stopped;
          if (!error->assign(network_.last_error()) || !error->append(" while reading the file list of ") || !error->append(o->title.view()))
            return DownloadStatus::OutOfMemory;
          return DownloadStatus::Failed;
        }
        if (status != 200) {
          if (!error->assign("the server answered ") || !error->append_uint(status) || !error->append(" for the file list of ") || !error->append(o->title.view()))
            return DownloadStatus::OutOfMemory;
          return DownloadStatus::Failed;
        }
        List<ModuleFile> files(allocator_);
        if (!parse_file_list(allocator_, body.view(), &files)) {
          if (!error->assign("the file list of ") || !error->append(o->title.view()) || !error->append(" could not be read")) return DownloadStatus::OutOfMemory;
          return DownloadStatus::Failed;
        }
        uint64_t total = 0;
        for (ModuleFile& f : files.view()) {
          total += f.bytes;
          if (!o->files.push_back(static_cast<ModuleFile&&>(f))) [[unlikely]] return DownloadStatus::OutOfMemory;
        }
        o->bytes = total;
      }
      if (o->files.count() == 0) continue;
      bool duplicate = false;
      for (const UniquePointer<Offer>& kept : listed.view()) {
        if (kept->kind != o->kind || !kept->title.view().equals_ignore_case(o->title.view()) || kept->files.count() != o->files.count()) continue;
        bool same = true;
        for (uint64_t i = 0; i < o->files.count(); ++i)
          if (!kept->files[i].name.view().equals_ignore_case(o->files[i].name.view())) {
            same = false;
            break;
          }
        if (same) {
          duplicate = true;
          break;
        }
      }
      if (duplicate) continue;
      if (!listed.push_back(static_cast<UniquePointer<Offer>&&>(o))) [[unlikely]] return DownloadStatus::OutOfMemory;
    }
  }
  // Sort by category, then by title (without regard to case).
  for (uint64_t i = 1; i < listed.count(); ++i) {
    UniquePointer<Offer> moving = static_cast<UniquePointer<Offer>&&>(listed[i]);
    uint64_t at = i;
    while (at > 0) {
      const Offer& prev = *listed[at - 1];
      const bool after = prev.kind != moving->kind ? prev.kind > moving->kind : prev.title.view().compare(moving->title.view()) > 0;
      if (!after) break;
      listed[at] = static_cast<UniquePointer<Offer>&&>(listed[at - 1]);
      --at;
    }
    listed[at] = static_cast<UniquePointer<Offer>&&>(moving);
  }
  if (!out->swap(listed)) [[unlikely]] return DownloadStatus::OutOfMemory;
  return DownloadStatus::Ok;
}

DownloadStatus Downloader::fetch(const ModuleFile& file, StringView staged_path, uint32_t index, uint32_t count, const bool* cancel, IDownloadObserver* observer,
                                 String* error) {
  error->clear();
  if (cancel && *cancel) return DownloadStatus::Stopped;
  if (!is_readable_module(file.name.view())) {
    (void)fail_message(error, "the file is not a module this program can read");
    return DownloadStatus::Failed;
  }
  if (!make_folders(files_)) {
    (void)fail_message(error, "the modules folder could not be made");
    return DownloadStatus::WriteFailed;
  }
  UniquePointer<filesystem::IFile> out;
  if (files_.open_file(staged_path, filesystem::OpenMode::CreateTruncate, &out) != filesystem::Status::Ok || !out) {
    (void)fail_message(error, "the file could not be made in the modules folder");
    return DownloadStatus::WriteFailed;
  }
  FetchContext context;
  context.file = out.get();
  context.name = &file.name;
  context.index = index;
  context.count = count;
  context.total = file.bytes;
  context.observer = observer;
  DownloadStatus result = DownloadStatus::Ok;
  // (the download starts at the beginning: IMapNetwork::download does not truncate)
  uint64_t start = 0;
  if (!network_.download(file.url.view(), 0, 0, &start, &fetch_sink, &context, cancel)) {
    if (context.failure != DownloadStatus::Ok) {
      result = context.failure;
      if (result == DownloadStatus::WriteFailed) (void)fail_message(error, "the file could not be written");
      else if (result == DownloadStatus::NoSpace) (void)fail_message(error, "there is not enough space for the file");
    } else if (cancel && *cancel) {
      result = DownloadStatus::Stopped;
    } else {
      result = DownloadStatus::Failed;
      (void)error->assign(network_.last_error());
    }
  } else if (out->flush() != filesystem::Status::Ok) {
    result = DownloadStatus::WriteFailed;
    (void)fail_message(error, "the file could not be written");
  }
  out = UniquePointer<filesystem::IFile>();
  if (result != DownloadStatus::Ok) (void)files_.remove(staged_path);
  return result;
}

}  // namespace bible
