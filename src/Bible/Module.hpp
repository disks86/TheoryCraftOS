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

// An e-Sword module: a Bible, a commentary, a dictionary or lexicon, a topic file or a devotional, each an SQLite database. Opening one
// finds out what it is and how it is laid out, from the tables and columns it really has (the names differ between the versions of e-Sword
// and between the programs that make modules); the readers below then ask it for what a page shows. See docs/Bible.md for the layouts.
//
// A module is only read, never written. One that its publisher locked is reported as such and left alone. Everything in a module is
// untrusted: numbers are checked, texts are limited, and what makes no sense is passed over.
//
// A Module belongs to one thread at a time. (A search on another thread opens the same file as a Module of its own.)
#pragma once
#include <stdint.h>

#include "Bible/BookNames.hpp"
#include "Bible/Markup.hpp"
#include "Database/Sqlite/SqliteConnection.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "ObjectContainer/List.hpp"

namespace bible {

enum class ModuleKind : uint8_t { None, Bible, Commentary, Dictionary, Topics, Devotions };
const char* module_kind_name(ModuleKind kind);

enum class ModuleStatus : uint8_t {
  Ok,
  NotFound,       // no file there, or it cannot be read
  NotAModule,     // a database without the tables of any kind of module
  Locked,         // the publisher encrypted it
  Compressed,     // a .refx file: packed in a way only e-Sword knows
  OldFormat,      // a Microsoft Access file, as e-Sword used before version 9
  Damaged,        // not a database, or one that does not read
  Unsupported,    // a SWORD module whose driver, compression, versification or markup this program does not read yet
  OutOfMemory,
};
// A sentence for the user.
const char* module_status_text(ModuleStatus status);

// Whether a file's name has the ending of a kind of module this program can open (or can explain why not).
bool is_module_name(StringView name);

// The module's Details: what it says about itself.
struct ModuleDetails {
  explicit ModuleDetails(allocators::IAllocator& allocator) : title(allocator), abbreviation(allocator), information(allocator) {}
  String title;            // never empty: the file's name where the module gives none
  String abbreviation;     // likewise
  String information;      // in the module's markup; often empty
  bool right_to_left = false;
  bool strongs = false;
};

struct VerseText {
  explicit VerseText(allocators::IAllocator& allocator) : text(allocator) {}
  uint16_t verse = 0;
  String text;             // in the module's markup
};

struct Comment {
  explicit Comment(allocators::IAllocator& allocator) : text(allocator) {}
  Reference reference;     // verse 0: of the chapter; chapter 0: of the book
  String text;
};

class SwordModule;

class Module {
 public:
  static constexpr uint32_t kMaxTopics = 500;             // the most topics() gives at once
  static constexpr uint64_t kMaxResultBytes = 64ull << 20;

  Module(allocators::IAllocator& allocator, database::sqlite::FileRegistry& registry, filesystem::IFileSystem& files)
      : allocator_(allocator), files_(files), connection_(allocator, registry, &files, kMaxResultBytes), path_(allocator), details_(allocator), tables_(allocator), chapters_(allocator),
        verses_sql_(allocator), notes_sql_(allocator), content_(allocator) {}
  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;
  ~Module();

  [[nodiscard]] ModuleStatus open(StringView path);

  StringView path() const { return path_.view(); }
  ModuleKind kind() const { return kind_; }
  MarkupKind markup() const { return markup_; }
  const ModuleDetails& details() const { return details_; }

  // The readers return false if the database failed or memory ran out; finding nothing is success with an empty answer.

  // --- A Bible
  // How many chapters of a book it has (0: it has not got the book). load_contents() first: it walks the index of the verses once.
  [[nodiscard]] bool load_contents();
  uint16_t chapter_count(uint32_t book) const { return book >= 1 && book <= chapters_.count() ? chapters_[book - 1] : 0; }
  [[nodiscard]] bool chapter(uint32_t book, uint32_t chapter, List<VerseText>* out);
  // All the verses of a book, for searching: visit(chapter, verse, markup) returns false to stop.
  template <typename Visit>
  [[nodiscard]] bool for_each_verse(uint32_t book, Visit&& visit) {
    for (uint32_t c = 1; c <= chapter_count(book); ++c) {
      List<VerseText> verses(allocator_);
      if (!chapter(book, c, &verses)) [[unlikely]] return false;
      for (const VerseText& v : verses.view())
        if (!visit(static_cast<uint16_t>(c), v.verse, v.text.view())) return true;
    }
    return true;
  }
  // A note of the Bible's own, by the mark that stands in the verse.
  [[nodiscard]] bool note(uint32_t book, uint32_t chapter, StringView id, String* out);

  // --- A commentary: what it says on a verse (the comments whose passage holds it), then on its chapter, then on its book. Verse 0: only
  // the last two.
  [[nodiscard]] bool comments(const Reference& reference, List<Comment>* out);

  // --- A dictionary or a topic file
  // The headwords that begin with `prefix` (whatever the case), in order; at most kMaxTopics.
  [[nodiscard]] bool topics(StringView prefix, List<String>* out);
  // The entry of a headword: exactly that one, else one that differs in case. A Strong's number is found with and without leading zeros.
  // `*found` says whether there is one.
  [[nodiscard]] bool entry(StringView topic, String* out, bool* found);

  // --- A devotional
  [[nodiscard]] bool devotion(uint32_t month, uint32_t day, String* out);

  const database::DbError& last_error() const { return connection_.last_error(); }

 private:
  struct Table {
    explicit Table(allocators::IAllocator& allocator) : name(allocator), columns(allocator) {}
    String name;
    List<String> columns;
    // The first of the names (separated by blanks) the table has a column for; nullptr if it has none.
    const String* column(StringView names) const;
  };
  using Rows = UniquePointer<database::IResultSet>;

  [[nodiscard]] bool run(StringView sql, ArrayView<const database::DbParam> parameters, Rows* rows);
  [[nodiscard]] bool read_tables();
  const Table* table(StringView names) const;
  ModuleStatus identify(StringView leaf);
  [[nodiscard]] bool read_details(StringView leaf, bool* locked);
  [[nodiscard]] bool sample(const Table& table, const String& column, bool* readable, bool* looks_like_html);
  ModuleStatus failure() const;

  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  database::sqlite::SqliteConnection connection_;
  String path_;
  ModuleKind kind_ = ModuleKind::None;
  MarkupKind markup_ = MarkupKind::Rtf;
  ModuleDetails details_;
  List<UniquePointer<Table>> tables_;
  List<uint16_t> chapters_;      // per book, of a Bible
  String verses_sql_, notes_sql_;
  UniquePointer<SwordModule> sword_;   // a SWORD module of CrossWire, in a .zip file

  // The table of a dictionary, a topic file or a devotional, and its columns.
  struct Content {
    explicit Content(allocators::IAllocator& allocator) : table(allocator), key(allocator), day(allocator), text(allocator) {}
    String table, key, day, text;
  } content_;
};

}  // namespace bible
