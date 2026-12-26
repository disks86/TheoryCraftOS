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

#include "Bible/Module.hpp"
#include "Bible/Sword.hpp"
#include "FileSystem/Path.hpp"

namespace bible {

using database::DbParam;
using database::DbStatus;

Module::~Module() = default;

namespace {

// The endings of module files, without the letter that says how the text is marked up.
struct Ending {
  const char* stem;
  ModuleKind kind;
};
constexpr Ending kEndings[] = {{"bbl", ModuleKind::Bible}, {"cmt", ModuleKind::Commentary}, {"dct", ModuleKind::Dictionary}, {"lex", ModuleKind::Dictionary},
                               {"top", ModuleKind::Topics}, {"ref", ModuleKind::Topics}, {"dev", ModuleKind::Devotions}, {"not", ModuleKind::Commentary}};

StringView ending_of(StringView name) {
  const uint64_t dot = name.rfind('.');
  return dot == StringView::npos ? StringView() : name.substr(dot + 1);
}

const Ending* find_ending(StringView name) {
  const StringView ending = ending_of(name);
  if (ending.size() != 4 && ending.size() != 3) return nullptr;
  if (ending.size() == 4 && ending[3] != 'x' && ending[3] != 'X' && ending[3] != 'i' && ending[3] != 'I') return nullptr;
  // (".top", ".not", ".ref", ".dev" and ".lex" alone are the names of too many other things)
  if (ending.size() == 3 && !ending.equals_ignore_case("bbl") && !ending.equals_ignore_case("cmt") && !ending.equals_ignore_case("dct")) return nullptr;
  for (const Ending& e : kEndings)
    if (ending.first(3).equals_ignore_case(e.stem)) return &e;
  return nullptr;
}

// Adds a name in quotes, as SQL wants one that could be anything.
bool append_name(String* sql, StringView name) {
  if (!sql->push_back('"')) [[unlikely]] return false;
  for (const char c : name.chars())
    if (!(c == '"' ? sql->append("\"\"") : sql->push_back(c))) [[unlikely]] return false;
  return sql->push_back('"');
}

// Puts a statement together: "$1" to "$9" in `pattern` stand for the names, quoted.
bool build_sql(String* sql, StringView pattern, ArrayView<const StringView> names) {
  sql->clear();
  for (uint64_t i = 0; i < pattern.size(); ++i) {
    if (pattern[i] != '$' || i + 1 == pattern.size()) {
      if (!sql->push_back(pattern[i])) [[unlikely]] return false;
      continue;
    }
    const uint64_t which = static_cast<uint64_t>(pattern[++i] - '1');
    if (!append_name(sql, names[which])) [[unlikely]] return false;
  }
  return true;
}

uint16_t small_number(const database::IResultSet& rows, uint64_t row, uint32_t column, uint16_t limit) {
  int64_t value = 0;
  return rows.get_int(row, column, &value) && value > 0 && value <= limit ? static_cast<uint16_t>(value) : 0;
}

// Yes in the ways modules write it.
bool is_yes(StringView text) { return !text.empty() && !text.equals("0") && !text.equals_ignore_case("false") && !text.equals_ignore_case("no"); }

}  // namespace

const char* module_kind_name(ModuleKind kind) {
  switch (kind) {
    case ModuleKind::Bible: return "Bible";
    case ModuleKind::Commentary: return "Commentary";
    case ModuleKind::Dictionary: return "Dictionary";
    case ModuleKind::Topics: return "Topics";
    case ModuleKind::Devotions: return "Devotional";
    case ModuleKind::None: break;
  }
  return "Unknown";
}

const char* module_status_text(ModuleStatus status) {
  switch (status) {
    case ModuleStatus::Ok: return "The module is ready.";
    case ModuleStatus::NotFound: return "The file could not be opened.";
    case ModuleStatus::NotAModule: return "This file is a database, but it does not have the tables of an e-Sword module.";
    case ModuleStatus::Locked: return "The publisher locked this module, so that only e-Sword can read it. Look for an edition that is not locked.";
    case ModuleStatus::Compressed: return "Files that end in .refx are packed in a way only e-Sword can unpack. The same book as a .topx or .refi file can be added.";
    case ModuleStatus::OldFormat: return "This module is from before e-Sword 9 (a Microsoft Access file). Convert it with e-Sword's module converter, then add the new file.";
    case ModuleStatus::Damaged: return "The file could not be read as a module. It is damaged, incomplete, or locked by its publisher.";
    case ModuleStatus::Unsupported: return "This SWORD module uses a format that is not read yet. Only Bibles with RawText or zText, ZIP compression, KJV order and OSIS text can be read.";
    case ModuleStatus::OutOfMemory: return "There is not enough memory to open the module.";
  }
  return "";
}

bool is_module_name(StringView name) { return ending_of(name).equals_ignore_case("zip") || find_ending(name) != nullptr; }

const String* Module::Table::column(StringView names) const {
  StringView name;
  while (names.next_token(' ', &name))
    for (const String& c : columns.view())
      if (c.view().equals_ignore_case(name)) return &c;
  return nullptr;
}

const Module::Table* Module::table(StringView names) const {
  StringView name;
  while (names.next_token(' ', &name))
    for (const UniquePointer<Table>& t : tables_.view())
      if (t->name.view().equals_ignore_case(name)) return t.get();
  return nullptr;
}

bool Module::run(StringView sql, ArrayView<const DbParam> parameters, Rows* rows) {
  const DbStatus status = connection_.execute(sql, parameters, rows);
  return status == DbStatus::Ok && *rows;
}

ModuleStatus Module::failure() const {
  return connection_.last_error().status == DbStatus::OutOfMemory ? ModuleStatus::OutOfMemory : ModuleStatus::Damaged;
}

bool Module::read_tables() {
  Rows rows;
  if (!run("SELECT name FROM sqlite_master WHERE type IN ('table', 'view') ORDER BY name", ArrayView<const DbParam>(), &rows)) [[unlikely]] return false;
  const uint64_t count = rows->row_count() < 200 ? rows->row_count() : 200;
  for (uint64_t i = 0; i < count; ++i) {
    UniquePointer<Table> table = UniquePointer<Table>::make(allocator_, allocator_);
    if (!table || !table->name.assign(rows->text(i, 0))) [[unlikely]] return false;
    const StringView name = table->name.view();
    String sql(allocator_);
    Rows columns;
    if (!build_sql(&sql, "SELECT * FROM $1 LIMIT 0", ArrayView<const StringView>(&name, 1))) [[unlikely]] return false;
    // (a table this engine cannot read, such as a virtual one, is none of ours)
    if (!run(sql.view(), ArrayView<const DbParam>(), &columns)) {
      if (connection_.last_error().status == DbStatus::OutOfMemory) [[unlikely]] return false;
      continue;
    }
    for (uint32_t c = 0; c < columns->column_count(); ++c) {
      String column(allocator_);
      if (!column.assign(columns->column_name(c)) || !table->columns.push_back(static_cast<String&&>(column))) [[unlikely]] return false;
    }
    if (!tables_.push_back(static_cast<UniquePointer<Table>&&>(table))) [[unlikely]] return false;
  }
  return true;
}

// Looks at a few texts: whether they are text at all, and whether they are HTML.
bool Module::sample(const Table& table, const String& column, bool* readable, bool* looks_like_html) {
  String sql(allocator_);
  const StringView names[2] = {column.view(), table.name.view()};
  Rows rows;
  if (!build_sql(&sql, "SELECT $1 FROM $2 WHERE $1 IS NOT NULL LIMIT 5", ArrayView<const StringView>(names)) || !run(sql.view(), ArrayView<const DbParam>(), &rows)) [[unlikely]]
    return false;
  uint64_t strange = 0, all = 0, tags = 0, controls = 0;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    ByteBuffer bytes(allocator_);
    if (!rows->get_bytes(r, 0, &bytes)) continue;
    const ConstByteView view = bytes.view().first(bytes.size() < 4096 ? bytes.size() : 4096);
    for (uint64_t i = 0; i < view.size(); ++i) {
      const uint8_t b = view[i];
      strange += (b < 0x20) & (b != '\t') & (b != '\r') & (b != '\n');
      tags += b == '<';
      controls += b == '\\';
    }
    all += view.size();
  }
  *readable = strange * 50 <= all;   // (a stray control character here and there is only sloppy)
  *looks_like_html = tags > controls;
  return true;
}

bool Module::read_details(StringView leaf, bool* locked) {
  *locked = table("sqliteplus_license") != nullptr;
  const StringView stem = leaf.rfind('.') == StringView::npos ? leaf : leaf.first(leaf.rfind('.'));
  if (const Table* t = table("Details")) {
    String sql(allocator_);
    const StringView name = t->name.view();
    Rows rows;
    if (!build_sql(&sql, "SELECT * FROM $1 LIMIT 1", ArrayView<const StringView>(&name, 1))) [[unlikely]] return false;
    if (run(sql.view(), ArrayView<const DbParam>(), &rows) && rows->row_count() != 0) {
      const auto value = [&](StringView names) {
        const String* column = t->column(names);
        const int32_t index = column ? rows->find_column(column->view()) : -1;
        return index < 0 ? StringView() : rows->text(0, static_cast<uint32_t>(index)).trimmed();
      };
      // (control characters have no place on a tab or in a list)
      const auto keep = [](StringView text, String* out) {
        for (const char c : text.first(text.size() < 255 ? text.size() : 255).chars())
          if (!out->push_back(static_cast<uint8_t>(c) < 0x20 || c == 0x7F ? ' ' : c)) [[unlikely]] return false;
        return true;
      };
      if (!keep(value("Title Description"), &details_.title) || !keep(value("Abbreviation"), &details_.abbreviation) || !details_.information.assign(value("Information Comments")))
          [[unlikely]]
        return false;
      details_.right_to_left = is_yes(value("RightToLeft"));
      details_.strongs = is_yes(value("Strong Strongs"));
      *locked |= is_yes(value("Encryption Encrypted"));
    } else if (connection_.last_error().status == DbStatus::OutOfMemory) [[unlikely]] {
      return false;
    }
  }
  if (details_.title.empty() && !details_.title.assign(details_.abbreviation.empty() ? stem : details_.abbreviation.view())) [[unlikely]] return false;
  return !details_.abbreviation.empty() || details_.abbreviation.assign(stem);
}

ModuleStatus Module::identify(StringView leaf) {
  const Ending* ending = find_ending(leaf);
  const StringView letters = ending_of(leaf);
  // --- What it is, by its tables
  const Table* text_table = nullptr;
  const String* text = nullptr;
  if (const Table* t = table("Bible"); t && t->column("Book") && t->column("Chapter") && t->column("Verse") && t->column("Scripture")) {
    kind_ = ModuleKind::Bible;
    text_table = t;
    text = t->column("Scripture");
    const StringView names[5] = {t->column("Verse")->view(), text->view(), t->name.view(), t->column("Book")->view(), t->column("Chapter")->view()};
    if (!build_sql(&verses_sql_, "SELECT $1, $2 FROM $3 WHERE $4 = ? AND $5 = ? ORDER BY $1", ArrayView<const StringView>(names))) [[unlikely]] return ModuleStatus::OutOfMemory;
    if (const Table* n = table("Notes"); n && n->column("Book") && n->column("Chapter") && n->column("ID") && n->column("Note Notes")) {
      const StringView note_names[5] = {n->column("Note Notes")->view(), n->name.view(), n->column("Book")->view(), n->column("Chapter")->view(), n->column("ID")->view()};
      if (!build_sql(&notes_sql_, "SELECT $1 FROM $2 WHERE $3 = ? AND $4 = ? AND $5 = ? LIMIT 1", ArrayView<const StringView>(note_names))) [[unlikely]] return ModuleStatus::OutOfMemory;
    }
  } else if (const Table* verses = table("Verses VerseCommentary"); verses && verses->column("Book") && verses->column("ChapterBegin Chapter") && verses->column("Comments Comment")) {
    kind_ = ModuleKind::Commentary;
    text_table = verses;
    text = verses->column("Comments Comment");
  } else {
    // The others: one table of entries under a headword, or under a day.
    struct Shape {
      ModuleKind kind;
      const char* tables;
      const char* keys;
      const char* texts;
    };
    constexpr Shape kShapes[] = {
        {ModuleKind::Devotions, "Devotions Devotion Devotional Devotionals", "Month", "Devotion Devotional Content Comments Notes"},
        {ModuleKind::Dictionary, "Dictionary Lexicon Definitions", "Topic Word Title Strong Entry", "Definition Content Comments Notes"},
        {ModuleKind::Topics, "Topics Topic Reference Chapters Notes", "Title Topic Chapter Word Entry", "Notes Content Comments Definition Text"},
    };
    for (const Shape& shape : kShapes) {
      const Table* t = table(shape.tables);
      if (!t) continue;
      const String* key = t->column(shape.keys);
      const String* day = t->column("Day");
      const String* body = t->column(shape.texts);
      // A layout nobody has written down: the headword comes first and the text last.
      if (shape.kind != ModuleKind::Devotions && t->columns.count() >= 2 && (!key || !body || key == body)) {
        key = &t->columns[0];
        body = &t->columns[t->columns.count() - 1];
      }
      if (!key || !body || key == body || (shape.kind == ModuleKind::Devotions && !day)) continue;
      kind_ = shape.kind;
      text_table = t;
      text = body;
      if (!content_.table.assign(t->name.view()) || !content_.key.assign(key->view()) || !content_.text.assign(body->view()) || (day && !content_.day.assign(day->view()))) [[unlikely]]
        return ModuleStatus::OutOfMemory;
      break;
    }
  }
  bool locked = false;
  if (!read_details(leaf, &locked)) [[unlikely]] return ModuleStatus::OutOfMemory;
  if (locked) return ModuleStatus::Locked;
  if (kind_ == ModuleKind::None) return ModuleStatus::NotAModule;
  // (what the ending says settles dictionaries that call their table otherwise)
  if (ending && kind_ == ModuleKind::Topics && ending->kind == ModuleKind::Dictionary) kind_ = ModuleKind::Dictionary;
  bool readable = true, html = false;
  if (!sample(*text_table, *text, &readable, &html)) [[unlikely]] return failure();
  if (!readable) return ModuleStatus::Locked;
  const char last = letters.size() == 4 ? letters[3] : 0;
  markup_ = last == 'i' || last == 'I' ? MarkupKind::Html : last == 'x' || last == 'X' ? MarkupKind::Rtf : html ? MarkupKind::Html : MarkupKind::Rtf;
  return ModuleStatus::Ok;
}

ModuleStatus Module::open(StringView path) {
  connection_.close();
  sword_.reset();
  kind_ = ModuleKind::None;
  details_ = ModuleDetails(allocator_);
  tables_.clear();
  chapters_.clear();
  notes_sql_.clear();
  content_.day.clear();
  StringView folder, leaf;
  if (!filesystem::split_parent(path, &folder, &leaf) || !path_.assign(path)) [[unlikely]] return ModuleStatus::NotFound;
  // What the file begins with tells an SQLite database from the others.
  {
    UniquePointer<filesystem::IFile> file;
    if (files_.open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) return ModuleStatus::NotFound;
    uint8_t head[32] = {};
    uint64_t got = 0;
    if (file->read(0, ByteView(head), &got) != filesystem::Status::Ok) [[unlikely]] return ModuleStatus::NotFound;
    const StringView start(ConstByteView(head).first(got));
    if (start.size() >= 19 && (start.substr(4, 15).equals("Standard Jet DB") || start.substr(4, 15).equals("Standard ACE DB"))) return ModuleStatus::OldFormat;
    // A SWORD module of CrossWire is a .zip archive.
    if (start.size() >= 4 && start[0] == 'P' && start[1] == 'K' && (start[2] == 3 || start[2] == 5)) {
      UniquePointer<SwordModule> module = UniquePointer<SwordModule>::make(allocator_, allocator_, files_);
      if (!module) [[unlikely]] return ModuleStatus::OutOfMemory;
      const ModuleStatus status = module->open(path);
      if (status != ModuleStatus::Ok) return status;
      const ModuleDetails& from = module->details();
      if (!details_.title.assign(from.title.view()) || !details_.abbreviation.assign(from.abbreviation.view()) || !details_.information.assign(from.information.view())) [[unlikely]]
        return ModuleStatus::OutOfMemory;
      details_.right_to_left = from.right_to_left;
      details_.strongs = from.strongs;
      kind_ = ModuleKind::Bible;
      markup_ = MarkupKind::Osis;
      sword_ = static_cast<UniquePointer<SwordModule>&&>(module);
      return ModuleStatus::Ok;
    }
    if (!start.starts_with("SQLite format 3")) return ending_of(leaf).equals_ignore_case("refx") ? ModuleStatus::Compressed : ModuleStatus::Damaged;
  }
  if (connection_.open(path, false) != DbStatus::Ok) [[unlikely]] return failure();
  ModuleStatus status = read_tables() ? ModuleStatus::Ok : failure();
  if (status == ModuleStatus::Ok) status = identify(leaf);
  if (status != ModuleStatus::Ok) {
    connection_.close();
    kind_ = ModuleKind::None;
  }
  return status;
}

bool Module::load_contents() {
  if (kind_ != ModuleKind::Bible || chapters_.count() != 0) return true;
  if (sword_) {   // (the KJV division: the only versification a SWORD module is read with)
    if (!chapters_.resize(kBookCount)) [[unlikely]] return false;
    for (uint32_t b = 1; b <= kCanonicalBooks; ++b) chapters_[b - 1] = static_cast<uint16_t>(book_info(b)->chapters);
    return true;
  }
  const Table* t = table("Bible");
  String sql(allocator_);
  const StringView names[3] = {t->column("Book")->view(), t->column("Chapter")->view(), t->name.view()};
  Rows rows;
  if (!build_sql(&sql, "SELECT $1, MAX($2) FROM $3 GROUP BY $1", ArrayView<const StringView>(names)) || !run(sql.view(), ArrayView<const DbParam>(), &rows)) [[unlikely]] return false;
  if (!chapters_.resize(kBookCount)) [[unlikely]] return false;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    const uint16_t book = small_number(*rows, r, 0, kBookCount);
    if (book != 0) chapters_[book - 1] = small_number(*rows, r, 1, kMaxChapter);
  }
  return true;
}

bool Module::chapter(uint32_t book, uint32_t chapter, List<VerseText>* out) {
  out->clear();
  if (kind_ != ModuleKind::Bible) return true;
  if (sword_) return sword_->chapter(book, chapter, out);
  const DbParam parameters[2] = {DbParam::from_int(book), DbParam::from_int(chapter)};
  Rows rows;
  if (!run(verses_sql_.view(), ArrayView<const DbParam>(parameters), &rows)) [[unlikely]] return false;
  const uint64_t count = rows->row_count() < kMaxVerse * 4 ? rows->row_count() : kMaxVerse * 4;
  for (uint64_t r = 0; r < count; ++r) {
    VerseText verse(allocator_);
    verse.verse = small_number(*rows, r, 0, kMaxVerse);
    // (some modules keep a chapter's title as verse 0: it is shown without a number)
    if (rows->is_null(r, 1) || rows->text(r, 1).trimmed().empty()) continue;
    if (!verse.text.assign(rows->text(r, 1)) || !out->push_back(static_cast<VerseText&&>(verse))) [[unlikely]] return false;
  }
  return true;
}

bool Module::note(uint32_t book, uint32_t chapter, StringView id, String* out) {
  out->clear();
  if (notes_sql_.empty()) return true;
  const DbParam parameters[3] = {DbParam::from_int(book), DbParam::from_int(chapter), DbParam::from_text(id)};
  Rows rows;
  if (!run(notes_sql_.view(), ArrayView<const DbParam>(parameters), &rows)) [[unlikely]] return false;
  return rows->row_count() == 0 || out->assign(rows->text(0, 0));
}

bool Module::comments(const Reference& at, List<Comment>* out) {
  out->clear();
  if (kind_ != ModuleKind::Commentary) return true;
  const auto add = [&](const Reference& reference, StringView text) {
    if (text.trimmed().empty()) return true;
    Comment comment(allocator_);
    comment.reference = reference;
    return comment.text.assign(text) && out->push_back(static_cast<Comment&&>(comment));
  };
  String sql(allocator_);
  const DbParam book = DbParam::from_int(at.book), chapter = DbParam::from_int(at.chapter), verse = DbParam::from_int(at.verse);
  const Table* t = table("Verses VerseCommentary");
  const StringView text = t->column("Comments Comment")->view(), chapter_begin = t->column("ChapterBegin Chapter")->view();
  const String* chapter_end = t->column("ChapterEnd");
  const String* verse_begin = t->column("VerseBegin Verse");
  const String* verse_end = t->column("VerseEnd");
  if (verse_begin) {
    const StringView names[7] = {text,
                                 chapter_begin,
                                 chapter_end ? chapter_end->view() : chapter_begin,
                                 verse_begin->view(),
                                 verse_end ? verse_end->view() : verse_begin->view(),
                                 t->name.view(),
                                 t->column("Book")->view()};
    if (at.verse != 0) {
      // (an end that is missing or 0 is where the comment begins)
      const DbParam parameters[5] = {book, chapter, chapter, verse, DbParam::from_int(int64_t{at.chapter} * 1000 + at.verse)};
      Rows rows;
      if (!build_sql(&sql,
                     "SELECT $1, $2, COALESCE(NULLIF($3, 0), $2) AS ce, $4, COALESCE(NULLIF($5, 0), $4) AS ve FROM $6 WHERE $7 = ? AND $4 > 0 AND ($2 < ? OR ($2 = ? AND $4 <= ?)) "
                     "AND COALESCE(NULLIF($3, 0), $2) * 1000 + COALESCE(NULLIF($5, 0), $4) >= ? ORDER BY $2, $4",
                     ArrayView<const StringView>(names)) ||
          !run(sql.view(), ArrayView<const DbParam>(parameters), &rows)) [[unlikely]]
        return false;
      for (uint64_t r = 0; r < rows->row_count() && r < 100; ++r) {
        Reference reference = Reference::to(at.book, small_number(*rows, r, 1, kMaxChapter), small_number(*rows, r, 3, 999));
        const uint16_t end_chapter = small_number(*rows, r, 2, kMaxChapter), end_verse = small_number(*rows, r, 4, 999);
        if (end_chapter >= reference.chapter) reference.end_chapter = end_chapter;
        if (end_verse != 0) reference.end_verse = end_verse;
        if (!add(reference, rows->text(r, 0))) [[unlikely]] return false;
      }
    }
    // A comment on "verse 0" is on the chapter (or, of chapter 0, on the book).
    const DbParam parameters[2] = {book, chapter};
    Rows rows;
    if (!build_sql(&sql, "SELECT $1, $2 FROM $6 WHERE $7 = ? AND $2 IN (?, 0) AND COALESCE($4, 0) = 0 ORDER BY $2 DESC", ArrayView<const StringView>(names)) ||
        !run(sql.view(), ArrayView<const DbParam>(parameters), &rows)) [[unlikely]]
      return false;
    for (uint64_t r = 0; r < rows->row_count() && r < 100; ++r)
      if (!add(Reference::to(at.book, small_number(*rows, r, 1, kMaxChapter)), rows->text(r, 0))) [[unlikely]] return false;
  }
  const struct {
    const char* tables;
    bool whole_book;
  } kWider[2] = {{"Chapters ChapterCommentary", false}, {"Books BookCommentary", true}};
  for (const auto& wider : kWider) {
    const Table* w = table(wider.tables);
    if (!w) continue;
    const String* body = w->column("Comments Comment");
    const String* of_book = w->column("Book");
    const String* of_chapter = w->column("Chapter ChapterBegin");
    if (!body || !of_book || (!wider.whole_book && !of_chapter)) continue;
    const StringView names[4] = {body->view(), w->name.view(), of_book->view(), wider.whole_book ? StringView() : of_chapter->view()};
    const DbParam parameters[2] = {book, chapter};
    Rows rows;
    if (!build_sql(&sql, wider.whole_book ? "SELECT $1 FROM $2 WHERE $3 = ?" : "SELECT $1 FROM $2 WHERE $3 = ? AND $4 = ?", ArrayView<const StringView>(names)) ||
        !run(sql.view(), ArrayView<const DbParam>(parameters).first(wider.whole_book ? 1 : 2), &rows)) [[unlikely]]
      return false;
    for (uint64_t r = 0; r < rows->row_count() && r < 100; ++r)
      if (!add(Reference::to(at.book, wider.whole_book ? uint16_t{0} : at.chapter), rows->text(r, 0))) [[unlikely]] return false;
  }
  return true;
}

bool Module::topics(StringView prefix, List<String>* out) {
  out->clear();
  if (kind_ != ModuleKind::Dictionary && kind_ != ModuleKind::Topics) return true;
  String sql(allocator_), pattern(allocator_);
  for (const char c : prefix.chars())
    if (((c == '%' || c == '_' || c == '\\') && !pattern.push_back('\\')) || !pattern.push_back(c)) [[unlikely]] return false;
  if (!pattern.push_back('%')) [[unlikely]] return false;
  const StringView names[2] = {content_.key.view(), content_.table.view()};
  // A topic file is a book: its chapters keep their order.
  const char* order = kind_ == ModuleKind::Topics && prefix.empty() ? "SELECT $1 FROM $2 WHERE $1 LIKE ? ESCAPE '\\' LIMIT ?"
                                                                    : "SELECT $1 FROM $2 WHERE $1 LIKE ? ESCAPE '\\' ORDER BY $1 COLLATE NOCASE LIMIT ?";
  const DbParam parameters[2] = {DbParam::from_text(pattern.view()), DbParam::from_int(kMaxTopics)};
  Rows rows;
  if (!build_sql(&sql, order, ArrayView<const StringView>(names)) || !run(sql.view(), ArrayView<const DbParam>(parameters), &rows)) [[unlikely]] return false;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    String topic(allocator_);
    if (rows->text(r, 0).empty()) continue;
    if (!topic.assign(rows->text(r, 0)) || !out->push_back(static_cast<String&&>(topic))) [[unlikely]] return false;
  }
  return true;
}

bool Module::entry(StringView topic, String* out, bool* found) {
  out->clear();
  *found = false;
  if ((kind_ != ModuleKind::Dictionary && kind_ != ModuleKind::Topics) || topic.empty()) return true;
  const StringView names[3] = {content_.text.view(), content_.table.view(), content_.key.view()};
  String sql(allocator_), loose(allocator_);
  if (!build_sql(&sql, "SELECT $1 FROM $2 WHERE $3 = ? LIMIT 1", ArrayView<const StringView>(names)) ||
      !build_sql(&loose, "SELECT $1 FROM $2 WHERE $3 = ? COLLATE NOCASE LIMIT 1", ArrayView<const StringView>(names))) [[unlikely]]
    return false;
  const auto look = [&](StringView statement, StringView key) {
    const DbParam parameter = DbParam::from_text(key);
    Rows rows;
    if (!run(statement, ArrayView<const DbParam>(&parameter, 1), &rows)) [[unlikely]] return false;
    *found = rows->row_count() != 0;
    return !*found || out->assign(rows->text(0, 0));
  };
  if (!look(sql.view(), topic)) [[unlikely]] return false;
  // "G25" may stand in the dictionary as "G0025" or "G00025", and the other way round.
  uint64_t number = 0;
  const StringView digits = topic.without_prefix(1);
  if (!*found && (topic[0] == 'G' || topic[0] == 'H') && digits.parse_uint(&number)) {
    for (uint32_t width = 1; width <= 5 && !*found; ++width) {
      String key(allocator_), plain(allocator_);
      if (!plain.append_uint(number) || !key.push_back(topic[0])) [[unlikely]] return false;
      for (uint64_t i = plain.size(); i < width; ++i)
        if (!key.push_back('0')) [[unlikely]] return false;
      if (!key.append(plain.view())) [[unlikely]] return false;
      if (!key.view().equals(topic) && !look(sql.view(), key.view())) [[unlikely]] return false;
    }
  }
  return *found || look(loose.view(), topic);
}

bool Module::devotion(uint32_t month, uint32_t day, String* out) {
  out->clear();
  if (kind_ != ModuleKind::Devotions) return true;
  const StringView names[4] = {content_.text.view(), content_.table.view(), content_.key.view(), content_.day.view()};
  const DbParam parameters[2] = {DbParam::from_int(month), DbParam::from_int(day)};
  String sql(allocator_);
  Rows rows;
  if (!build_sql(&sql, "SELECT $1 FROM $2 WHERE $3 = ? AND $4 = ?", ArrayView<const StringView>(names)) || !run(sql.view(), ArrayView<const DbParam>(parameters), &rows)) [[unlikely]]
    return false;
  for (uint64_t r = 0; r < rows->row_count() && r < 20; ++r)   // (a morning and an evening one, in some)
    if ((r != 0 && !out->append(markup_ == MarkupKind::Html ? "<hr>" : "\\par\\par ")) || !out->append(rows->text(r, 0))) [[unlikely]] return false;
  return true;
}

}  // namespace bible
