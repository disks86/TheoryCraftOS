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
#include "Education/Channel.hpp"
#include "Education/H5p.hpp"
#include "Ai/Value.hpp"
#include "Utility/Move.hpp"

namespace education {

using database::DbStatus;
using database::IResultSet;

namespace {

constexpr uint64_t kMaxRowsBytes = 512u << 20;
constexpr uint32_t kMaxLanguages = 1000;

struct TypeNames {
  FileType type;
  StringView ending, mime;
};
constexpr TypeNames kTypes[] = {
    {FileType::Mp4, "mp4", "video/mp4"}, {FileType::Webm, "webm", "video/webm"}, {FileType::Mp3, "mp3", "audio/mpeg"}, {FileType::Pdf, "pdf", "application/pdf"},
    {FileType::Epub, "epub", "application/epub+zip"}, {FileType::Zip, "zip", "application/zip"}, {FileType::Perseus, "perseus", "application/zip"}, {FileType::H5p, "h5p", "application/zip"}, {FileType::Vtt, "vtt", "text/vtt"},
    {FileType::Png, "png", "image/png"}, {FileType::Jpg, "jpg", "image/jpeg"}, {FileType::Gif, "gif", "image/gif"}, {FileType::Json, "json", "application/json"},
};

Kind kind_of(StringView kind) {
  constexpr struct { StringView name; Kind kind; } kKinds[] = {{"topic", Kind::Topic}, {"video", Kind::Video}, {"audio", Kind::Audio}, {"document", Kind::Document}, {"exercise", Kind::Exercise},
                                                               {"html5", Kind::App}, {"slideshow", Kind::Slideshow}, {"h5p", Kind::H5p}, {"channel", Kind::Topic}};
  for (const auto& k : kKinds)
    if (k.name == kind) return k.kind;
  return Kind::Other;
}

// Whether a file of this preset is wanted, and as what. (Thumbnails, and what this system has no use for, are not.)
bool role_of(StringView preset, FileType type, ContentFile::Role* role) {
  if (preset == "video_subtitle" || preset == "audio_subtitle") {
    *role = ContentFile::Role::Subtitles;
    return type == FileType::Vtt;
  }
  if (preset == "slideshow_image") return *role = ContentFile::Role::Slide, type == FileType::Png || type == FileType::Jpg || type == FileType::Gif;
  if (preset == "slideshow_manifest") return *role = ContentFile::Role::SlideList, type == FileType::Json;
  *role = preset == "low_res_video" ? ContentFile::Role::Smaller : ContentFile::Role::Main;
  return type != FileType::Vtt && type != FileType::Json && type != FileType::Png && type != FileType::Jpg && type != FileType::Gif;
}

uint32_t whole_number(const IResultSet& rows, uint64_t row, uint32_t column) {
  int64_t value = 0;
  return rows.get_int(row, column, &value) && value > 0 && value < int64_t{0xFFFFFFFF} ? static_cast<uint32_t>(value) : 0;
}

// A language of this channel or English, also "pt-BR" when the channel is in "pt".
bool same_language(StringView a, StringView b) {
  const auto main = [](StringView t) { return t.find('-') == StringView::npos ? t : t.first(t.find('-')); };
  return main(a).equals_ignore_case(main(b));
}

}  // namespace

bool can_show(Kind kind) { return kind != Kind::Topic && kind != Kind::Other && (kind != Kind::H5p || !h5p_core().empty()); }

bool parse_id(StringView text, Id* out) {
  uint64_t part[2] = {};
  uint32_t digits = 0;
  for (const char c : text) {
    if (c == '-') continue;
    const uint32_t small = static_cast<uint32_t>(c | 0x20);
    const uint32_t digit = static_cast<uint32_t>(c - '0') < 10 ? static_cast<uint32_t>(c - '0') : small - 'a' < 6 ? small - 'a' + 10 : 16;
    if (digit > 15 || digits == 32) return false;
    part[digits >> 4] = part[digits >> 4] << 4 | digit;
    ++digits;
  }
  *out = {part[0], part[1]};
  return digits == 32;
}

bool append_id(const Id& id, String* out) {
  for (uint32_t i = 0; i < 32; ++i)
    if (!out->push_back(StringView("0123456789abcdef")[((i < 16 ? id.high : id.low) >> (60 - 4 * (i & 15))) & 15])) [[unlikely]] return false;
  return true;
}

StringView kind_name(Kind kind) {
  switch (kind) {
    case Kind::Topic: return "Topic";
    case Kind::Video: return "Video";
    case Kind::Audio: return "Audio";
    case Kind::Document: return "Document";
    case Kind::Exercise: return "Exercise";
    case Kind::App: return "Interactive";
    case Kind::Slideshow: return "Slides";
    case Kind::H5p: return "H5P activity";
    case Kind::Other: break;
  }
  return "Other";
}

StringView file_ending(FileType type) {
  for (const TypeNames& t : kTypes)
    if (t.type == type) return t.ending;
  return "";
}
StringView file_mime(FileType type) {
  for (const TypeNames& t : kTypes)
    if (t.type == type) return t.mime;
  return "application/octet-stream";
}
bool parse_ending(StringView ending, FileType* out) {
  if (ending.equals_ignore_case("jpeg")) ending = "jpg";
  for (const TypeNames& t : kTypes)
    if (t.ending.equals_ignore_case(ending)) return *out = t.type, true;
  return false;
}

Mastery parse_mastery(allocators::IAllocator& allocator, StringView json, uint32_t questions) {
  const ai::Value v = ai::parse_json(allocator, json);
  // (the numbers are sometimes text)
  const auto number = [&v](StringView name) -> uint64_t {
    const ai::Value& n = v.get(name);
    uint64_t value = 0;
    if (n.is_text()) return n.as_text().parse_uint(&value) ? value : 0;
    const double d = n.as_number();
    return d >= 1 && d < 10000 ? static_cast<uint64_t>(d) : 0;
  };
  constexpr uint64_t kMost = 100;
  constexpr StringView kRow = "num_correct_in_a_row_";
  const StringView type = v.get("type").as_text();
  uint64_t right = number("m"), of = number("n");
  if (type == "do_all") right = of = questions;
  else if (type.starts_with(kRow)) right = of = type.without_prefix(kRow.size()).parse_uint(&right) ? right : 0;
  if (right == 0 || of == 0) right = 3, of = 5;      // (Kolibri's own choice for an exercise that does not say)
  right = right < kMost ? right : kMost;
  of = of < kMost ? of : kMost;
  return {static_cast<uint16_t>(right < of ? right : of), static_cast<uint16_t>(of)};
}

Channel::Result Channel::open(allocators::IAllocator& allocator, database::sqlite::FileRegistry& registry, filesystem::IFileSystem& files, StringView path, SharedPointer<Channel>* out) {
  SharedPointer<Channel> channel = SharedPointer<Channel>::make(allocator, allocator);
  if (!channel) [[unlikely]] return Result::OutOfMemory;
  database::sqlite::SqliteConnection connection(allocator, registry, &files, kMaxRowsBytes);
  if (connection.open(path, false) != DbStatus::Ok) return connection.last_error().status == DbStatus::OutOfMemory ? Result::OutOfMemory : Result::NotAChannel;
  const Result r = channel->read(connection);
  if (r == Result::Ok) *out = util::move(channel);
  return r;
}

Channel::Result Channel::select(database::sqlite::SqliteConnection& connection, StringView table, StringView columns, StringView rest, Rows* out) {
  const auto failed = [&connection] { return connection.last_error().status == DbStatus::OutOfMemory ? Result::OutOfMemory : Result::Damaged; };
  String sql(allocator_);
  Rows known;
  if (!sql.assign("SELECT * FROM ") || !sql.append(table) || !sql.append(" LIMIT 0")) [[unlikely]] return Result::OutOfMemory;
  if (connection.execute(sql.view(), ArrayView<const database::DbParam>(), &known) != DbStatus::Ok || !known) return failed();
  sql.clear();
  StringView name;
  while (columns.next_token(' ', &name)) {
    const bool there = known->find_column(name) >= 0;
    if (!sql.append(sql.empty() ? StringView("SELECT ") : StringView(", ")) || !sql.append(there ? name : StringView("NULL"))) [[unlikely]] return Result::OutOfMemory;
  }
  if (!sql.append(" FROM ") || !sql.append(table) || !sql.push_back(' ') || !sql.append(rest)) [[unlikely]] return Result::OutOfMemory;
  return connection.execute(sql.view(), ArrayView<const database::DbParam>(), out) == DbStatus::Ok && *out ? Result::Ok : failed();
}

bool Channel::keep(StringView text, Node::Text* out) {
  constexpr uint64_t kLongest = 8000;
  text = text.trimmed();
  if (text.size() > kLongest) {      // (not in the middle of a letter)
    uint64_t end = kLongest;
    while (end > 0 && (static_cast<uint8_t>(text[end]) & 0xC0) == 0x80) --end;
    text = text.first(end);
  }
  if (text.empty()) return true;
  if (text_.size() > kMaxText - text.size()) [[unlikely]] return false;
  *out = {static_cast<uint32_t>(text_.size()), static_cast<uint32_t>(text.size())};
  return text_.append(text);
}

bool Channel::language_of(StringView code, uint16_t* out) {
  for (uint64_t i = 0; i < languages_.count(); ++i)
    if (languages_[i] == code) return *out = static_cast<uint16_t>(i), true;
  if (languages_.count() >= kMaxLanguages) return *out = 0, true;
  String copy(allocator_);
  *out = static_cast<uint16_t>(languages_.count());
  return copy.assign(code) && languages_.push_back(util::move(copy));
}

Channel::Result Channel::read(database::sqlite::SqliteConnection& connection) {
  Rows rows;
  Result r = select(connection, "content_channelmetadata", "id name description author version", "LIMIT 1", &rows);
  if (r != Result::Ok) return r == Result::Damaged ? Result::NotAChannel : r;
  if (rows->row_count() == 0 || !parse_id(rows->text(0, 0), &id_)) return Result::NotAChannel;
  if (!name_.assign(rows->text(0, 1).trimmed()) || !description_.assign(rows->text(0, 2).trimmed()) || !author_.assign(rows->text(0, 3).trimmed()) || !languages_.push_back(String(allocator_))) [[unlikely]] return Result::OutOfMemory;
  version_ = whole_number(*rows, 0, 4);
  rows.reset();
  r = read_nodes(connection);
  if (r == Result::Ok) r = read_files(connection);
  if (r == Result::Ok) r = read_assessments(connection);
  return r;
}

Channel::Result Channel::read_nodes(database::sqlite::SqliteConnection& connection) {
  Rows rows;
  const Result r = select(connection, "content_contentnode", "id content_id parent_id kind title description lang_id duration coach_content author license_name license_owner", "ORDER BY lft", &rows);
  if (r != Result::Ok) return r;
  if (rows->row_count() > kMaxNodes) return Result::Damaged;
  const uint32_t count = static_cast<uint32_t>(rows->row_count());

  // A topic's things follow it when the rows are read in this order (lft: the tree is walked from the top, "nested sets"). It is made so here whatever the file says:
  // something whose topic is not among those that are open at that moment is put into the whole channel.
  if (!nodes_.reserve(count)) [[unlikely]] return Result::OutOfMemory;
  List<uint32_t> last_child(allocator_), open(allocator_);
  if (!by_id_.reserve(count) || !last_child.reserve(count)) [[unlikely]] return Result::OutOfMemory;
  for (uint32_t row = 0; row < count; ++row) {
    Node n;
    Id parent;
    if (!parse_id(rows->text(row, 0), &n.id) || by_id_.contains(n.id)) continue;
    const uint32_t index = static_cast<uint32_t>(nodes_.count());
    if (!parse_id(rows->text(row, 1), &n.content)) n.content = n.id;
    n.kind = index == 0 ? Kind::Topic : kind_of(rows->text(row, 3));
    n.for_teachers = whole_number(*rows, row, 8) != 0;
    n.seconds = whole_number(*rows, row, 7);
    String license(allocator_);
    if (!license.assign(rows->text(row, 10)) || (!rows->text(row, 11).empty() && (!license.append(license.empty() ? StringView() : StringView(", ")) || !license.append(rows->text(row, 11))))) [[unlikely]] return Result::OutOfMemory;
    if (!keep(rows->text(row, 4), &n.title) || !keep(rows->text(row, 5), &n.description) || !keep(rows->text(row, 9), &n.author) || !keep(license, &n.license) || !language_of(rows->text(row, 6), &n.language)) [[unlikely]] return Result::OutOfMemory;
    if (index > 0) {
      const uint32_t* said = parse_id(rows->text(row, 2), &parent) ? by_id_.find(parent) : nullptr;
      uint64_t depth = open.count();
      while (depth > 1 && !(said && open[depth - 1] == *said)) --depth;
      while (open.count() > depth) (void)open.remove_at(open.count() - 1);
      n.parent = open[depth - 1];
      Node& above = nodes_[n.parent];
      uint32_t& last = last_child[n.parent];
      if (above.child == kNoNode) above.child = index;
      else nodes_[last].next = index;
      last = index;
    }
    if (!nodes_.push_back(n) || !last_child.push_back(kNoNode) || !by_id_.put(n.id, index)) [[unlikely]] return Result::OutOfMemory;
    if (n.kind == Kind::Topic && !open.push_back(index)) [[unlikely]] return Result::OutOfMemory;
  }
  if (nodes_.empty()) return Result::NotAChannel;
  for (uint32_t i = static_cast<uint32_t>(nodes_.count()); i-- > 0;) {
    if (nodes_[i].end == 0) nodes_[i].end = i + 1;
    if (i == 0) break;
    Node& above = nodes_[nodes_[i].parent];
    if (above.end < nodes_[i].end) above.end = nodes_[i].end;
  }
  return Result::Ok;
}

Channel::Result Channel::read_files(database::sqlite::SqliteConnection& connection) {
  // (There are far more subtitles than anything else, in dozens of languages: only those in English and in the languages of the channel are read.)
  String rest(allocator_);
  if (!rest.assign("WHERE thumbnail = 0 AND (supplementary = 0 OR lang_id = 'en' OR lang_id LIKE 'en-%'")) [[unlikely]] return Result::OutOfMemory;
  for (const String& code : languages_.view()) {
    bool plain = !code.empty();
    for (const char c : code.view()) plain = plain && (static_cast<uint8_t>((c | 0x20) - 'a') < 26 || static_cast<uint8_t>(c - '0') < 10 || c == '-');
    if (plain && (!rest.append(" OR lang_id = '") || !rest.append(code) || !rest.push_back('\''))) [[unlikely]] return Result::OutOfMemory;
  }
  if (!rest.push_back(')')) [[unlikely]] return Result::OutOfMemory;
  Rows rows;
  const Result r = select(connection, "content_file", "contentnode_id local_file_id extension file_size preset lang_id priority", rest, &rows);
  if (r != Result::Ok) return r;
  if (rows->row_count() > kMaxFiles) return Result::Damaged;

  struct Found {
    ContentFile file;
    uint32_t node = 0, next = kNoNode;
  };
  List<Found> found(allocator_);
  List<uint32_t> first(allocator_), last(allocator_);
  if (!found.reserve(rows->row_count())) [[unlikely]] return Result::OutOfMemory;
  for (uint64_t i = 0; i < nodes_.count(); ++i)
    if (!first.push_back(kNoNode) || !last.push_back(kNoNode)) [[unlikely]] return Result::OutOfMemory;
  for (uint64_t row = 0; row < rows->row_count(); ++row) {
    Found f;
    Id node;
    int64_t bytes = 0;
    if (!parse_id(rows->text(row, 0), &node) || !parse_id(rows->text(row, 1), &f.file.md5) || !parse_ending(rows->text(row, 2), &f.file.type) || !role_of(rows->text(row, 4), f.file.type, &f.file.role)) continue;
    const uint32_t* where = by_id_.find(node);
    if (!where || !rows->get_int(row, 3, &bytes) || bytes <= 0) continue;
    if (!language_of(rows->text(row, 5), &f.file.language)) [[unlikely]] return Result::OutOfMemory;
    f.file.bytes = static_cast<uint64_t>(bytes);
    f.node = *where;
    const uint32_t index = static_cast<uint32_t>(found.count());
    if (first[f.node] == kNoNode) first[f.node] = index;
    else found[last[f.node]].next = index;
    last[f.node] = index;
    if (!found.push_back(f)) [[unlikely]] return Result::OutOfMemory;
  }
  if (!files_.reserve(found.count())) [[unlikely]] return Result::OutOfMemory;
  for (uint32_t n = 0; n < nodes_.count(); ++n) {
    Node& node = nodes_[n];
    node.first_file = static_cast<uint32_t>(files_.count());
    constexpr uint16_t kMost = 5000;
    for (uint32_t f = first[n]; f != kNoNode && node.file_count < kMost; f = found[f].next) {
      const ContentFile& file = found[f].file;
      const StringView spoken = language(node.language), said = language(file.language);
      if (file.role == ContentFile::Role::Subtitles && !same_language(said, "en") && !same_language(said, spoken)) continue;
      if (!files_.push_back(file)) [[unlikely]] return Result::OutOfMemory;
      ++node.file_count;
    }
  }
  return Result::Ok;
}

Channel::Result Channel::read_assessments(database::sqlite::SqliteConnection& connection) {
  Rows rows;
  const Result r = select(connection, "content_assessmentmetadata", "contentnode_id number_of_assessments mastery_model randomize", "", &rows);
  if (r != Result::Ok) return r;
  for (Node& n : nodes_)
    if (n.kind == Kind::Exercise) n.mastery = {3, 5};
  for (uint64_t row = 0; row < rows->row_count(); ++row) {
    Id id;
    const uint32_t where = parse_id(rows->text(row, 0), &id) ? find(id) : kNoNode;
    if (where == kNoNode || nodes_[where].kind != Kind::Exercise) continue;
    Node& n = nodes_[where];
    n.questions = whole_number(*rows, row, 1);
    n.mastery = parse_mastery(allocator_, rows->text(row, 2), n.questions);
    bool random = true;
    n.random = !rows->get_bool(row, 3, &random) || random;
  }
  return Result::Ok;
}

}  // namespace education
