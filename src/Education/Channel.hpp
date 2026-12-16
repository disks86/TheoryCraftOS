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

// A channel of Kolibri's content library (Khan Academy, PhET, ...): a tree of topics and the things to learn from, as its index file says, an SQLite database that
// Kolibri Studio makes. The index is read once, into tables in memory, and never changed. What it says is checked like anything from outside: the tree has no
// circles whatever its rows claim, and a file is known by its MD5, never by a path of the index's.
#pragma once
#include <stdint.h>
#include "Database/Sqlite/SqliteConnection.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hashing.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace education {

// 32 hexadecimal digits: the number of a channel, of something in it, or the MD5 of a file.
struct Id {
  uint64_t high = 0, low = 0;
  constexpr bool operator==(const Id& other) const { return high == other.high && low == other.low; }
  constexpr bool empty() const { return (high | low) == 0; }
};
struct IdHash {
  constexpr uint64_t operator()(const Id& id) const { return mix_hash(id.high ^ (id.low << 1) ^ (id.low >> 63)); }
};
// False if the text is anything else than 32 hexadecimal digits (with or without the dashes of a UUID).
[[nodiscard]] bool parse_id(StringView text, Id* out);
[[nodiscard]] bool append_id(const Id& id, String* out);

// What there is to learn from.
enum class Kind : uint8_t { Topic, Video, Audio, Document, Exercise, App, Slideshow, H5p, Other };
// For a list: "Video", "Exercise", ...
StringView kind_name(Kind kind);
// Whether this system can show it. (H5P needs a library of its own that is not part of this one.)
constexpr bool can_show(Kind kind) { return kind != Kind::Topic && kind != Kind::H5p && kind != Kind::Other; }

enum class FileType : uint8_t { Mp4, Webm, Mp3, Pdf, Epub, Zip, Perseus, Vtt, Png, Jpg, Gif, Json };
StringView file_ending(FileType type);      // "mp4"
StringView file_mime(FileType type);
[[nodiscard]] bool parse_ending(StringView ending, FileType* out);

struct ContentFile {
  enum class Role : uint8_t { Main, Smaller, Subtitles, Slide, SlideList };      // Smaller: a video in a lower resolution, to be had instead of the main one
  Id md5;                        // also its name
  uint64_t bytes = 0;
  FileType type = FileType::Mp4;
  Role role = Role::Main;
  uint16_t language = 0;         // Channel::language(); 0: not said
};

// What an exercise asks for: `right` of the last `of` answers right.
struct Mastery {
  uint16_t right = 0, of = 0;    // 0: not said
  bool operator==(const Mastery&) const = default;
};

inline constexpr uint32_t kNoNode = 0xFFFFFFFFu;

struct Node {
  struct Text { uint32_t start = 0, size = 0; };
  Id id, content;                // `content` is the same in every place the same thing is in, also in other channels: progress is kept by it
  uint32_t parent = kNoNode, child = kNoNode, next = kNoNode;
  uint32_t end = 0;              // the nodes under this one are those behind it, up to here
  uint32_t first_file = 0;
  uint16_t file_count = 0;
  uint16_t language = 0;
  Kind kind = Kind::Other;
  bool for_teachers = false, random = true;
  Mastery mastery;
  uint32_t questions = 0;
  uint32_t seconds = 0;          // how long a video or a recording is; 0: not known
  Text title, description, author, license;
};

class Channel {
 public:
  static constexpr uint32_t kMaxNodes = 1u << 20, kMaxFiles = 1u << 22;
  static constexpr uint64_t kMaxText = 256u << 20;
  enum class Result : uint8_t { Ok, NotAChannel, Damaged, OutOfMemory };

  explicit Channel(allocators::IAllocator& a) : allocator_(a), name_(a), description_(a), author_(a), text_(a), nodes_(a), files_(a), languages_(a), by_id_(a) {}
  Channel(const Channel&) = delete;
  Channel& operator=(const Channel&) = delete;
  // Reads the index at `path`.
  [[nodiscard]] static Result open(allocators::IAllocator& allocator, database::sqlite::FileRegistry& registry, filesystem::IFileSystem& files, StringView path, SharedPointer<Channel>* out);

  const Id& id() const { return id_; }
  StringView name() const { return name_; }
  StringView description() const { return description_; }
  StringView author() const { return author_; }
  uint32_t version() const { return version_; }
  StringView language() const { return language(nodes_[0].language); }      // of the whole; "" if it does not say
  StringView language(uint16_t index) const { return index < languages_.count() ? languages_[index].view() : StringView(); }

  // The topics and things, each behind the one it is in; number 0 is the whole channel.
  ArrayView<const Node> nodes() const { return nodes_.view(); }
  const Node& node(uint32_t index) const { return nodes_[index]; }
  StringView text(const Node::Text& t) const { return text_.view().substr(t.start, t.size); }
  StringView title(uint32_t index) const { return text(nodes_[index].title); }
  ArrayView<const ContentFile> files(const Node& node) const { return files_.view().subview(node.first_file, node.file_count); }
  ArrayView<const ContentFile> files() const { return files_.view(); }
  // The node of that number; kNoNode if there is none.
  uint32_t find(const Id& id) const {
    const uint32_t* at = by_id_.find(id);
    return at ? *at : kNoNode;
  }

 private:
  using Rows = UniquePointer<database::IResultSet>;
  Result read(database::sqlite::SqliteConnection& connection);
  Result read_nodes(database::sqlite::SqliteConnection& connection);
  Result read_files(database::sqlite::SqliteConnection& connection);
  Result read_assessments(database::sqlite::SqliteConnection& connection);
  // SELECT of the columns named (separated by blanks) in this order; one the table does not have is NULL.
  Result select(database::sqlite::SqliteConnection& connection, StringView table, StringView columns, StringView rest, Rows* out);
  bool keep(StringView text, Node::Text* out);
  bool language_of(StringView code, uint16_t* out);

  allocators::IAllocator& allocator_;
  Id id_;
  String name_, description_, author_;
  uint32_t version_ = 0;
  String text_;                  // all titles and descriptions, one after the other
  List<Node> nodes_;
  List<ContentFile> files_;      // in the order of their nodes
  List<String> languages_;       // number 0 is ""
  Dictionary<Id, uint32_t, IdHash> by_id_;
};

// Reads {"type": "m_of_n", "m": 3, "n": 5} and Kolibri's other ways to say it.
[[nodiscard]] Mastery parse_mastery(allocators::IAllocator& allocator, StringView json, uint32_t questions);

}  // namespace education
