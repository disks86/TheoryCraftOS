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

#include "Bible/Library.hpp"
#include "FileSystem/Path.hpp"
#include "FileSystem/SystemLayout.hpp"

namespace bible {

using database::DbParam;
using database::DbStatus;
namespace layout = filesystem::layout;

namespace {

constexpr StringView kUnfinished(".adding");      // after the name of a module that is being copied
constexpr StringView kSettingsHeader("TheoryCraftOS Bible settings 1");
constexpr uint64_t kCopyBytes = 256 * 1024;

// "name<TAB>value" lines: the texts, and the switches.
struct TextSetting {
  const char* name;
  String Settings::*value;
};
constexpr TextSetting kTexts[] = {{"bible", &Settings::bible},           {"compare", &Settings::compare}, {"commentary", &Settings::commentary},
                                  {"dictionary", &Settings::dictionary}, {"topics", &Settings::topics},   {"devotions", &Settings::devotions}};
struct SwitchSetting {
  const char* name;
  bool Settings::*value;
};
constexpr SwitchSetting kSwitches[] = {{"strongs", &Settings::strongs}, {"notes", &Settings::notes}, {"red", &Settings::red_letters}};

// The name of a file in the modules folder, and no way out of it.
bool plain_file_name(StringView name) {
  if (!filesystem::valid_name(name) || name.contains('/') || name.contains('\\')) return false;
  for (const char c : name.chars())
    if (static_cast<uint8_t>(c) < 0x20) return false;
  return true;
}

int32_t order_of(const LibraryEntry& a, const LibraryEntry& b) {
  if (a.kind != b.kind) return a.kind < b.kind ? -1 : 1;
  const StringView x = a.title.view(), y = b.title.view();
  const auto lower = [](char c) { return static_cast<uint8_t>(c >= 'A' && c <= 'Z' ? c + 32 : c); };
  for (uint64_t i = 0; i < x.size() && i < y.size(); ++i)
    if (lower(x[i]) != lower(y[i])) return lower(x[i]) < lower(y[i]) ? -1 : 1;
  if (x.size() != y.size()) return x.size() < y.size() ? -1 : 1;
  return a.file.view().compare(b.file.view());
}

}  // namespace

bool make_folders(filesystem::IFileSystem& files) {
  const char* const folders[] = {layout::kAppStore, layout::kBibleFolder, layout::kBibleModules};
  for (const char* folder : folders) {
    const filesystem::Status status = files.create_directory(StringView(folder));
    if (status != filesystem::Status::Ok && status != filesystem::Status::AlreadyExists) [[unlikely]] return false;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------ Library

bool Library::path_of(StringView file, String* path) const { return path->assign(layout::kBibleModules) && path->push_back('/') && path->append(file); }

bool Library::refresh() {
  entries_.clear();
  UniquePointer<filesystem::IDirectory> folder;
  if (files_.open_directory(layout::kBibleModules, &folder) != filesystem::Status::Ok || !folder) return true;
  filesystem::DirectoryEntry found;
  while (entries_.count() < kMaxModules && folder->next(&found) == filesystem::Status::Ok) {
    const StringView name(found.name);
    if (found.type != filesystem::NodeType::File || !is_module_name(name)) continue;
    LibraryEntry entry(allocator_);
    String path(allocator_);
    Module module(allocator_, registry_, files_);
    if (!entry.file.assign(name) || !path_of(name, &path)) [[unlikely]] return false;
    entry.status = module.open(path.view());
    if (entry.status == ModuleStatus::OutOfMemory) [[unlikely]] return false;
    const ModuleDetails& details = module.details();
    entry.kind = module.kind();
    entry.right_to_left = details.right_to_left;
    const bool named = entry.title.assign(details.title.empty() ? name : details.title.view()) && entry.abbreviation.assign(details.abbreviation.empty() ? name : details.abbreviation.view());
    if (!named) [[unlikely]] return false;
    uint64_t at = entries_.count();
    while (at > 0 && order_of(entry, entries_[at - 1]) < 0) --at;
    if (!entries_.insert(at, static_cast<LibraryEntry&&>(entry))) [[unlikely]] return false;
  }
  return true;
}

const LibraryEntry* Library::find(StringView file) const {
  for (const LibraryEntry& e : entries_.view())
    if (e.file.view().equals_ignore_case(file)) return &e;
  return nullptr;
}

UniquePointer<Module> Library::open(StringView file, ModuleStatus* status) const {
  *status = ModuleStatus::OutOfMemory;
  String path(allocator_);
  UniquePointer<Module> module = UniquePointer<Module>::make(allocator_, allocator_, registry_, files_);
  if (!module || !path_of(file, &path)) [[unlikely]] return UniquePointer<Module>();
  *status = module->open(path.view());
  return *status == ModuleStatus::Ok ? static_cast<UniquePointer<Module>&&>(module) : UniquePointer<Module>();
}

ImportStatus Library::import(StringView source, IImportObserver* observer, ModuleStatus* module_status) const {
  *module_status = ModuleStatus::Ok;
  StringView folder, leaf;
  if (!filesystem::split_parent(source, &folder, &leaf) || !plain_file_name(leaf) || !is_module_name(leaf)) [[unlikely]] {
    *module_status = ModuleStatus::NotAModule;
    return ImportStatus::Unreadable;
  }
  {
    Module module(allocator_, registry_, files_);
    *module_status = module.open(source);
    if (*module_status == ModuleStatus::OutOfMemory) [[unlikely]] return ImportStatus::OutOfMemory;
    if (*module_status != ModuleStatus::Ok) return ImportStatus::Unreadable;
  }
  String path(allocator_);
  ByteBuffer bytes(allocator_);
  if (!path_of(leaf, &path) || !path.append(kUnfinished) || !bytes.put_zeros(kCopyBytes)) [[unlikely]] return ImportStatus::OutOfMemory;
  if (!make_folders(files_)) [[unlikely]] return ImportStatus::WriteFailed;
  UniquePointer<filesystem::IFile> from, to;
  if (files_.open_file(source, filesystem::OpenMode::Read, &from) != filesystem::Status::Ok || !from) [[unlikely]] return ImportStatus::ReadFailed;
  if (files_.open_file(path.view(), filesystem::OpenMode::CreateTruncate, &to) != filesystem::Status::Ok || !to) [[unlikely]] return ImportStatus::WriteFailed;
  const uint64_t all = from->size();
  ImportStatus status = ImportStatus::Ok;
  for (uint64_t at = 0; at < all && status == ImportStatus::Ok;) {
    const uint64_t wanted = all - at < kCopyBytes ? all - at : kCopyBytes;
    uint64_t got = 0, put = 0;
    if (from->read(at, bytes.writable_view().first(wanted), &got) != filesystem::Status::Ok || got == 0) [[unlikely]] {
      status = ImportStatus::ReadFailed;
      break;
    }
    const filesystem::Status written = to->write(at, bytes.view().first(got), &put);
    if (written != filesystem::Status::Ok || put != got) [[unlikely]] {
      status = written == filesystem::Status::NoSpace ? ImportStatus::NoSpace : ImportStatus::WriteFailed;
      break;
    }
    at += got;
    if (observer && !observer->on_copied(at, all)) status = ImportStatus::Stopped;
  }
  if (status == ImportStatus::Ok && to->flush() != filesystem::Status::Ok) [[unlikely]] status = ImportStatus::WriteFailed;
  to = UniquePointer<filesystem::IFile>();
  if (status != ImportStatus::Ok) (void)files_.remove(path.view());
  return status;
}

bool Library::finish_import(StringView file) {
  String path(allocator_), copy(allocator_);
  if (!plain_file_name(file) || !path_of(file, &path) || !copy.assign(path.view()) || !copy.append(kUnfinished)) [[unlikely]] return false;
  const filesystem::Status removed = files_.remove(path.view());
  if ((removed != filesystem::Status::Ok && removed != filesystem::Status::NotFound) || files_.rename(copy.view(), path.view()) != filesystem::Status::Ok) [[unlikely]] {
    (void)files_.remove(copy.view());
    return false;
  }
  (void)files_.flush();
  return true;
}

bool Library::staging_path(StringView file, String* path) const {
  return plain_file_name(file) && is_module_name(file) && path_of(file, path) && path->append(kUnfinished);
}

ImportStatus Library::finish_download(StringView file, ModuleStatus* module_status) {
  *module_status = ModuleStatus::Ok;
  String path(allocator_);
  if (!plain_file_name(file) || !is_module_name(file) || !path_of(file, &path) || !path.append(kUnfinished)) [[unlikely]] {
    *module_status = ModuleStatus::NotFound;
    return ImportStatus::OutOfMemory;
  }
  {
    Module module(allocator_, registry_, files_);
    *module_status = module.open(path.view());
    if (*module_status == ModuleStatus::OutOfMemory) [[unlikely]] return ImportStatus::OutOfMemory;
    if (*module_status != ModuleStatus::Ok) {
      abandon_import(file);
      return ImportStatus::Unreadable;
    }
  }
  return finish_import(file) ? ImportStatus::Ok : ImportStatus::WriteFailed;
}

void Library::abandon_import(StringView file) {
  String copy(allocator_);
  if (plain_file_name(file) && path_of(file, &copy) && copy.append(kUnfinished)) (void)files_.remove(copy.view());
}

bool Library::remove(StringView file) {
  String path(allocator_);
  return plain_file_name(file) && path_of(file, &path) && files_.remove(path.view()) == filesystem::Status::Ok;
}

// -------------------------------------------------------------------------------------------------------------------- Study notes

bool StudyNotes::open() {
  if (connection_.is_open()) return true;
  if (!make_folders(files_) || connection_.open(layout::kBibleNotes, true) != DbStatus::Ok) [[unlikely]] return false;
  // As e-Sword's own commentaries are laid out, so that it opens this one too.
  constexpr StringView kTables[] = {
      "CREATE TABLE IF NOT EXISTS Details (Description NVARCHAR(255), Abbreviation NVARCHAR(50), Comments TEXT, Version INT)",
      "CREATE TABLE IF NOT EXISTS Books (Book INT, Comments TEXT)",
      "CREATE TABLE IF NOT EXISTS Chapters (Book INT, Chapter INT, Comments TEXT)",
      "CREATE TABLE IF NOT EXISTS Verses (Book INT, ChapterBegin INT, ChapterEnd INT, VerseBegin INT, VerseEnd INT, Comments TEXT)",
      "CREATE INDEX IF NOT EXISTS BookIndex ON Books (Book)",
      "CREATE INDEX IF NOT EXISTS BookChapterIndex ON Chapters (Book, Chapter)",
      "CREATE INDEX IF NOT EXISTS BookChapterVerseIndex ON Verses (Book, ChapterBegin, VerseBegin)",
      "INSERT INTO Details SELECT 'Study Notes', 'Notes', 'Notes written in TheoryCraftOS.', 3 WHERE NOT EXISTS (SELECT 1 FROM Details)",
  };
  for (const StringView& sql : kTables) {
    if (connection_.execute(sql) == DbStatus::Ok) continue;
    connection_.close();
    return false;
  }
  return true;
}

bool StudyNotes::read(const Reference& at, String* rtf) {
  rtf->clear();
  if (!is_open()) [[unlikely]] return false;
  const DbParam parameters[3] = {DbParam::from_int(at.book), DbParam::from_int(at.chapter), DbParam::from_int(at.verse)};
  UniquePointer<database::IResultSet> rows;
  const DbStatus status = at.verse == 0 ? connection_.execute("SELECT Comments FROM Chapters WHERE Book = ? AND Chapter = ?", ArrayView<const DbParam>(parameters).first(2), &rows)
                                        : connection_.execute("SELECT Comments FROM Verses WHERE Book = ? AND ChapterBegin = ? AND VerseBegin = ?", ArrayView<const DbParam>(parameters), &rows);
  if (status != DbStatus::Ok || !rows) [[unlikely]] return false;
  return rows->row_count() == 0 || rtf->assign(rows->text(0, 0));
}

bool StudyNotes::write(const Reference& at, StringView rtf) {
  if (!is_open() || rtf.size() > kMaxNoteBytes) [[unlikely]] return false;
  const DbParam book = DbParam::from_int(at.book), chapter = DbParam::from_int(at.chapter), verse = DbParam::from_int(at.verse), text = DbParam::from_text(rtf);
  const DbParam place[3] = {book, chapter, verse};
  const DbParam chapter_row[3] = {book, chapter, text};
  const DbParam verse_row[6] = {book, chapter, chapter, verse, verse, text};
  UniquePointer<database::IResultSet> none;
  if (connection_.begin() != DbStatus::Ok) [[unlikely]] return false;
  DbStatus status = at.verse == 0 ? connection_.execute("DELETE FROM Chapters WHERE Book = ? AND Chapter = ?", ArrayView<const DbParam>(place).first(2), &none)
                                  : connection_.execute("DELETE FROM Verses WHERE Book = ? AND ChapterBegin = ? AND VerseBegin = ?", ArrayView<const DbParam>(place), &none);
  if (status == DbStatus::Ok && !rtf.empty())
    status = at.verse == 0 ? connection_.execute("INSERT INTO Chapters VALUES (?, ?, ?)", ArrayView<const DbParam>(chapter_row), &none)
                           : connection_.execute("INSERT INTO Verses VALUES (?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(verse_row), &none);
  if (status == DbStatus::Ok) status = connection_.commit();
  if (status == DbStatus::Ok) return true;
  (void)connection_.rollback();
  return false;
}

bool StudyNotes::noted_verses(uint32_t book, uint32_t chapter, List<uint16_t>* out) {
  out->clear();
  if (!is_open()) [[unlikely]] return false;
  const DbParam parameters[4] = {DbParam::from_int(book), DbParam::from_int(chapter), DbParam::from_int(book), DbParam::from_int(chapter)};
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT 0 AS v FROM Chapters WHERE Book = ? AND Chapter = ? UNION SELECT VerseBegin FROM Verses WHERE Book = ? AND ChapterBegin = ? ORDER BY v",
                          ArrayView<const DbParam>(parameters), &rows) != DbStatus::Ok || !rows) [[unlikely]]
    return false;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    int64_t verse = 0;
    if (rows->get_int(r, 0, &verse) && verse >= 0 && verse <= kMaxVerse && !out->push_back(static_cast<uint16_t>(verse))) [[unlikely]] return false;
  }
  return true;
}

// ----------------------------------------------------------------------------------------------------------------------- Settings

bool Settings::encode(String* out) const {
  out->clear();
  bool ok = out->append(kSettingsHeader) && out->push_back('\n');
  for (const TextSetting& t : kTexts) {
    const String& value = this->*t.value;
    if (!value.empty()) ok = ok && out->append(t.name) && out->push_back('\t') && out->append(value.view()) && out->push_back('\n');
  }
  for (const SwitchSetting& s : kSwitches) ok = ok && out->append(s.name) && out->append(this->*s.value ? "\ton\n" : "\toff\n");
  ok = ok && out->append("zoom\t") && out->append_uint(zoom) && out->append("\nplace\t") && out->append_uint(place.book) && out->push_back(' ') && out->append_uint(place.chapter) &&
       out->push_back(' ') && out->append_uint(place.verse) && out->push_back('\n');
  return ok;
}

bool Settings::decode(StringView text) {
  StringView line;
  if (text.size() > kMaxFileBytes || !text.next_token('\n', &line) || !line.trimmed().equals(kSettingsHeader)) return false;
  while (text.next_token('\n', &line)) {
    StringView name, value;
    if (line.ends_with('\r')) line = line.without_suffix(1);
    if (!line.split_once('\t', &name, &value)) continue;
    for (const TextSetting& t : kTexts)
      if (name.equals(t.name) && plain_file_name(value) && !(this->*t.value).assign(value)) [[unlikely]] return false;
    for (const SwitchSetting& s : kSwitches)
      if (name.equals(s.name) && (value.equals("on") || value.equals("off"))) this->*s.value = value.equals("on");
    uint64_t number = 0;
    if (name.equals("zoom") && value.parse_uint(&number) && number >= kMinZoom && number <= kMaxZoom) zoom = static_cast<uint32_t>(number);
    if (name.equals("place")) {
      uint64_t parts[3] = {};
      uint32_t read = 0;
      StringView part;
      while (read < 3 && value.next_token(' ', &part) && part.parse_uint(&parts[read])) ++read;
      if (read == 3 && book_info(static_cast<uint32_t>(parts[0] > 255 ? 0 : parts[0])) && parts[1] >= 1 && parts[1] <= kMaxChapter && parts[2] <= kMaxVerse)
        place = Reference::to(static_cast<uint8_t>(parts[0]), static_cast<uint16_t>(parts[1]), static_cast<uint16_t>(parts[2]));
    }
  }
  return true;
}

void Settings::load(allocators::IAllocator& allocator, filesystem::IFileSystem& files) {
  // The file, or the new one of a save that was cut short before it took the old one's place.
  const char* const paths[] = {layout::kBibleSettings, layout::kBibleSettingsNew};
  for (const char* path : paths) {
    UniquePointer<filesystem::IFile> file;
    if (files.open_file(StringView(path), filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) continue;
    const uint64_t size = file->size();
    ByteBuffer data(allocator);
    uint64_t got = 0;
    if (size == 0 || size > kMaxFileBytes || !data.put_zeros(size) || file->read(0, data.writable_view(), &got) != filesystem::Status::Ok || got != size) continue;
    if (decode(StringView(data.view()))) return;
  }
}

bool Settings::save(allocators::IAllocator& allocator, filesystem::IFileSystem& files) const {
  String text(allocator);
  if (!encode(&text) || !make_folders(files)) [[unlikely]] return false;
  {
    UniquePointer<filesystem::IFile> file;
    if (files.open_file(layout::kBibleSettingsNew, filesystem::OpenMode::CreateTruncate, &file) != filesystem::Status::Ok || !file) [[unlikely]] return false;
    uint64_t put = 0;
    if (file->write(0, text.view().bytes(), &put) != filesystem::Status::Ok || put != text.size() || file->flush() != filesystem::Status::Ok) [[unlikely]] {
      file = UniquePointer<filesystem::IFile>();
      (void)files.remove(layout::kBibleSettingsNew);
      return false;
    }
  }
  // (rename() does not replace: the old file goes first. Between the two, load() finds the new one.)
  const filesystem::Status removed = files.remove(layout::kBibleSettings);
  if (removed != filesystem::Status::Ok && removed != filesystem::Status::NotFound) [[unlikely]] return false;
  return files.rename(layout::kBibleSettingsNew, layout::kBibleSettings) == filesystem::Status::Ok && files.flush() == filesystem::Status::Ok;
}

}  // namespace bible
