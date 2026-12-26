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

#include "Bible/Sword.hpp"
#include "Dom/Entities.hpp"
#include "Dom/LegacyEncodings.hpp"
#include "Media/Zip.hpp"
#include "Media/Zlib.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace bible {

namespace {

// The number of verses of every chapter of the KJV, Genesis to Revelation (the KJV versification): 40 values for Genesis, 27 for
// Exodus, and so on to Revelation's 22 chapters. See src/Bible/BookNames.hpp for the number of chapters of each book.
constexpr uint8_t kKjvVerses[1189] = {
    31, 25, 24, 26, 32, 22, 24, 22, 29, 32, 32, 20, 18, 24, 21, 16, 27, 33, 38, 18, 34, 24, 20, 67, 34, 35, 46, 22, 35, 43,
    55, 32, 20, 31, 29, 43, 36, 30, 23, 23, 57, 38, 34, 34, 28, 34, 31, 22, 33, 26, 22, 25, 22, 31, 23, 30, 25, 32, 35, 29,
    10, 51, 22, 31, 27, 36, 16, 27, 25, 26, 36, 31, 33, 18, 40, 37, 21, 43, 46, 38, 18, 35, 23, 35, 35, 38, 29, 31, 43, 38,
    17, 16, 17, 35, 19, 30, 38, 36, 24, 20, 47, 8, 59, 57, 33, 34, 16, 30, 37, 27, 24, 33, 44, 23, 55, 46, 34, 54, 34, 51,
    49, 31, 27, 89, 26, 23, 36, 35, 16, 33, 45, 41, 50, 13, 32, 22, 29, 35, 41, 30, 25, 18, 65, 23, 31, 40, 16, 54, 42, 56,
    29, 34, 13, 46, 37, 29, 49, 33, 25, 26, 20, 29, 22, 32, 32, 18, 29, 23, 22, 20, 22, 21, 20, 23, 30, 25, 22, 19, 19, 26,
    68, 29, 20, 30, 52, 29, 12, 18, 24, 17, 24, 15, 27, 26, 35, 27, 43, 23, 24, 33, 15, 63, 10, 18, 28, 51, 9, 45, 34, 16,
    33, 36, 23, 31, 24, 31, 40, 25, 35, 57, 18, 40, 15, 25, 20, 20, 31, 13, 31, 30, 48, 25, 22, 23, 18, 22, 28, 36, 21, 22,
    12, 21, 17, 22, 27, 27, 15, 25, 23, 52, 35, 23, 58, 30, 24, 42, 15, 23, 29, 22, 44, 25, 12, 25, 11, 31, 13, 27, 32, 39,
    12, 25, 23, 29, 18, 13, 19, 27, 31, 39, 33, 37, 23, 29, 33, 43, 26, 22, 51, 39, 25, 53, 46, 28, 34, 18, 38, 51, 66, 28,
    29, 43, 33, 34, 31, 34, 34, 24, 46, 21, 43, 29, 53, 18, 25, 27, 44, 27, 33, 20, 29, 37, 36, 21, 21, 25, 29, 38, 20, 41,
    37, 37, 21, 26, 20, 37, 20, 30, 54, 55, 24, 43, 26, 81, 40, 40, 44, 14, 47, 40, 14, 17, 29, 43, 27, 17, 19, 8, 30, 19,
    32, 31, 31, 32, 34, 21, 30, 17, 18, 17, 22, 14, 42, 22, 18, 31, 19, 23, 16, 22, 15, 19, 14, 19, 34, 11, 37, 20, 12, 21,
    27, 28, 23, 9, 27, 36, 27, 21, 33, 25, 33, 27, 23, 11, 70, 13, 24, 17, 22, 28, 36, 15, 44, 11, 20, 32, 23, 19, 19, 73,
    18, 38, 39, 36, 47, 31, 22, 23, 15, 17, 14, 14, 10, 17, 32, 3, 22, 13, 26, 21, 27, 30, 21, 22, 35, 22, 20, 25, 28, 22,
    35, 22, 16, 21, 29, 29, 34, 30, 17, 25, 6, 14, 23, 28, 25, 31, 40, 22, 33, 37, 16, 33, 24, 41, 30, 24, 34, 17, 6, 12,
    8, 8, 12, 10, 17, 9, 20, 18, 7, 8, 6, 7, 5, 11, 15, 50, 14, 9, 13, 31, 6, 10, 22, 12, 14, 9, 11, 12, 24, 11,
    22, 22, 28, 12, 40, 22, 13, 17, 13, 11, 5, 26, 17, 11, 9, 14, 20, 23, 19, 9, 6, 7, 23, 13, 11, 11, 17, 12, 8, 12,
    11, 10, 13, 20, 7, 35, 36, 5, 24, 20, 28, 23, 10, 12, 20, 72, 13, 19, 16, 8, 18, 12, 13, 17, 7, 18, 52, 17, 16, 15,
    5, 23, 11, 13, 12, 9, 9, 5, 8, 28, 22, 35, 45, 48, 43, 13, 31, 7, 10, 10, 9, 8, 18, 19, 2, 29, 176, 7, 8, 9,
    4, 8, 5, 6, 5, 6, 8, 8, 3, 18, 3, 3, 21, 26, 9, 8, 24, 13, 10, 7, 12, 15, 21, 10, 20, 14, 9, 6, 33, 22,
    35, 27, 23, 35, 27, 36, 18, 32, 31, 28, 25, 35, 33, 33, 28, 24, 29, 30, 31, 29, 35, 34, 28, 28, 27, 28, 27, 33, 31, 18,
    26, 22, 16, 20, 12, 29, 17, 18, 20, 10, 14, 17, 17, 11, 16, 16, 13, 13, 14, 31, 22, 26, 6, 30, 13, 25, 22, 21, 34, 16,
    6, 22, 32, 9, 14, 14, 7, 25, 6, 17, 25, 18, 23, 12, 21, 13, 29, 24, 33, 9, 20, 24, 17, 10, 22, 38, 22, 8, 31, 29,
    25, 28, 28, 25, 13, 15, 22, 26, 11, 23, 15, 12, 17, 13, 12, 21, 14, 21, 22, 11, 12, 19, 12, 25, 24, 19, 37, 25, 31, 31,
    30, 34, 22, 26, 25, 23, 17, 27, 22, 21, 21, 27, 23, 15, 18, 14, 30, 40, 10, 38, 24, 22, 17, 32, 24, 40, 44, 26, 22, 19,
    32, 21, 28, 18, 16, 18, 22, 13, 30, 5, 28, 7, 47, 39, 46, 64, 34, 22, 22, 66, 22, 22, 28, 10, 27, 17, 17, 14, 27, 18,
    11, 22, 25, 28, 23, 23, 8, 63, 24, 32, 14, 49, 32, 31, 49, 27, 17, 21, 36, 26, 21, 26, 18, 32, 33, 31, 15, 38, 28, 23,
    29, 49, 26, 20, 27, 31, 25, 24, 23, 35, 21, 49, 30, 37, 31, 28, 28, 27, 27, 21, 45, 13, 11, 23, 5, 19, 15, 11, 16, 14,
    17, 15, 12, 14, 16, 9, 20, 32, 21, 15, 16, 15, 13, 27, 14, 17, 14, 15, 21, 17, 10, 10, 11, 16, 13, 12, 13, 15, 16, 20,
    15, 13, 19, 17, 20, 19, 18, 15, 20, 15, 23, 21, 13, 10, 14, 11, 15, 14, 23, 17, 12, 17, 14, 9, 21, 14, 17, 18, 6, 25,
    23, 17, 25, 48, 34, 29, 34, 38, 42, 30, 50, 58, 36, 39, 28, 27, 35, 30, 34, 46, 46, 39, 51, 46, 75, 66, 20, 45, 28, 35,
    41, 43, 56, 37, 38, 50, 52, 33, 44, 37, 72, 47, 20, 80, 52, 38, 44, 39, 49, 50, 56, 62, 42, 54, 59, 35, 35, 32, 31, 37,
    43, 48, 47, 38, 71, 56, 53, 51, 25, 36, 54, 47, 71, 53, 59, 41, 42, 57, 50, 38, 31, 27, 33, 26, 40, 42, 31, 25, 26, 47,
    26, 37, 42, 15, 60, 40, 43, 48, 30, 25, 52, 28, 41, 40, 34, 28, 41, 38, 40, 30, 35, 27, 27, 32, 44, 31, 32, 29, 31, 25,
    21, 23, 25, 39, 33, 21, 36, 21, 14, 23, 33, 27, 31, 16, 23, 21, 13, 20, 40, 13, 27, 33, 34, 31, 13, 40, 58, 24, 24, 17,
    18, 18, 21, 18, 16, 24, 15, 18, 33, 21, 14, 24, 21, 29, 31, 26, 18, 23, 22, 21, 32, 33, 24, 30, 30, 21, 23, 29, 23, 25,
    18, 10, 20, 13, 18, 28, 12, 17, 18, 20, 15, 16, 16, 25, 21, 18, 26, 17, 22, 16, 15, 15, 25, 14, 18, 19, 16, 14, 20, 28,
    13, 28, 39, 40, 29, 25, 27, 26, 18, 17, 20, 25, 25, 22, 19, 14, 21, 22, 18, 10, 29, 24, 21, 21, 13, 14, 25, 20, 29, 22,
    11, 14, 17, 17, 13, 21, 11, 19, 17, 18, 20, 8, 21, 18, 24, 21, 15, 27, 21,
};

constexpr uint64_t kMaxConfBytes = 256 * 1024;
constexpr uint64_t kMaxIndexBytes = 32ull << 20;
constexpr uint64_t kMaxDataBytes = 256ull << 20;
constexpr uint64_t kMaxBlockBytes = 64ull << 20;

constexpr bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }
constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool ends_with_conf(StringView name) { return name.size() >= 5 && name.substr(name.size() - 5).equals_ignore_case(".conf"); }


uint32_t chapters_of(uint32_t book) {
  const BookInfo* info = book_info(book);
  return info ? info->chapters : 0;
}

uint32_t offset_of_book(uint32_t book) {
  uint32_t offset = 0;
  for (uint32_t b = 1; b < book; ++b) offset += chapters_of(b);
  return offset;
}

uint32_t verses_of_book(uint32_t book) {
  const uint32_t offset = offset_of_book(book), chapters = chapters_of(book);
  uint32_t total = 0;
  for (uint32_t c = 0; c < chapters && offset + c < 1189; ++c) total += kKjvVerses[offset + c];
  return total;
}

uint32_t verse_count(uint32_t book, uint32_t chapter) {
  if (book < 1 || book > kCanonicalBooks || chapter < 1 || chapter > chapters_of(book)) return 0;
  return kKjvVerses[offset_of_book(book) + chapter - 1];
}

// The slot of a verse in a testament's index: 0 is the module heading, 1 the testament heading, then for every book its heading, for every
// chapter its heading, and the verses (as VerseKey numbers them in SWORD).
uint32_t slot_of(uint32_t book, uint32_t chapter, uint32_t verse) {
  const uint32_t first = book <= kFirstNewTestamentBook ? 1 : kFirstNewTestamentBook;
  uint32_t slot = 2;
  for (uint32_t b = first; b < book; ++b) slot += 1 + chapters_of(b) + verses_of_book(b);
  slot += 1;   // the book's heading
  for (uint32_t c = 1; c < chapter; ++c) slot += 1 + verse_count(book, c);
  slot += 1;   // the chapter's heading
  return slot + verse - 1;
}

uint32_t read_u32(const uint8_t* p) { return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint32_t read_u16(const uint8_t* p) { return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8; }

}  // namespace

class SwordModule::ZipSource final : public media::IZipSource {
 public:
  explicit ZipSource(UniquePointer<filesystem::IFile> file) : file_(static_cast<UniquePointer<filesystem::IFile>&&>(file)) {}
  uint64_t size() const override { return file_->size(); }
  [[nodiscard]] bool read(uint64_t offset, ByteView out) override {
    uint64_t got = 0;
    return file_->read(offset, out, &got) == filesystem::Status::Ok && got == out.size();
  }

 private:
  UniquePointer<filesystem::IFile> file_;
};

struct SwordModule::Conf {
  explicit Conf(allocators::IAllocator& allocator)
      : name(allocator), title(allocator), abbreviation(allocator), information(allocator), data_path(allocator), mod_drv(allocator), compress_type(allocator),
        block_type(allocator), versification(allocator), source_type(allocator), encoding(allocator) {}
  String name, title, abbreviation, information, data_path;
  String mod_drv, compress_type, block_type, versification, source_type, encoding;
  bool right_to_left = false, strongs = false, locked = false;
};

SwordModule::SwordModule(allocators::IAllocator& allocator, filesystem::IFileSystem& files)
    : allocator_(allocator), files_(files), prefix_(allocator), data_path_(allocator), details_(allocator), old_testament_(allocator), new_testament_(allocator) {}

SwordModule::~SwordModule() { close(); }

void SwordModule::close() {
  reader_.reset();
  source_.reset();
  prefix_.clear();
  data_path_.clear();
  details_ = ModuleDetails(allocator_);
  compressed_ = wide_ = latin1_ = false;
  block_letter_ = 'b';
  const auto reset = [](Testament* t) {
    t->present = t->index_loaded = t->blocks_loaded = t->data_loaded = false;
    t->index.clear();
    t->blocks.clear();
    t->data.clear();
    t->block_valid = false;
    t->block.clear();
  };
  reset(&old_testament_);
  reset(&new_testament_);
}

bool SwordModule::parse_member(StringView file, String* out) const {
  return out->clear(), out->assign(prefix_.view()) && out->append(data_path_.view()) && out->append(file);
}

bool SwordModule::has_member(StringView name) const {
  return reader_ && reader_->find(name) != nullptr;
}

SwordModule::Load SwordModule::load_member(StringView name, uint64_t max_size, ByteBuffer* out) {
  const media::ZipEntry* entry = reader_->find(name);
  if (!entry) return Load::Missing;
  out->clear();
  return reader_->extract(*entry, max_size, out) ? Load::Ok : Load::Failed;
}

// A text of the .conf with no control characters, `\par` as a space, and at most `limit` bytes.
static bool copy_conf_text(String* out, StringView value, bool replace_par, uint64_t limit) {
  out->clear();
  uint64_t written = 0;
  for (uint64_t i = 0; i < value.size() && written < limit;) {
    const char c = value[i];
    if (c == '\\' && replace_par && i + 4 <= value.size() && value[i + 1] == 'p' && value[i + 2] == 'a' && value[i + 3] == 'r') {
      if (!out->push_back(' ')) [[unlikely]] return false;
      ++written;
      i += 4;
      continue;
    }
    if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) {
      if (!out->push_back(' ')) [[unlikely]] return false;
    } else if (!out->push_back(c)) {
      return false;
    }
    ++written;
    ++i;
  }
  return true;
}

ModuleStatus SwordModule::read_conf(StringView member, Conf* conf) {
  const media::ZipEntry* entry = reader_->find(member);
  if (!entry) return ModuleStatus::Damaged;
  ByteBuffer bytes(allocator_);
  if (!reader_->extract(*entry, kMaxConfBytes, &bytes)) return ModuleStatus::Damaged;
  StringView text(bytes.view());
  StringView line;
  while (text.next_token('\n', &line)) {
    if (line.ends_with('\r')) line = line.without_suffix(1);
    const StringView trimmed = line.trimmed();
    if (trimmed.empty() || trimmed.starts_with('#')) continue;
    if (trimmed.starts_with('[') && trimmed.ends_with(']')) {
      if (!conf->name.assign(trimmed.substr(1, trimmed.size() - 2).trimmed())) [[unlikely]] return ModuleStatus::OutOfMemory;
      continue;
    }
    StringView key, value;
    if (!line.split_once('=', &key, &value)) continue;
    key = key.trimmed();
    value = value.trimmed();
    if (key.empty() || key.contains('[')) continue;   // (localized values are not needed)
    if (key.equals_ignore_case("Description") || key.equals_ignore_case("Title")) {
      if (!copy_conf_text(&conf->title, value, false, 255)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("Abbreviation")) {
      if (!copy_conf_text(&conf->abbreviation, value, false, 50)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("About") || key.equals_ignore_case("Information")) {
      if (!copy_conf_text(&conf->information, value, true, 65536)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("DataPath")) {
      if (!conf->data_path.assign(value)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("ModDrv")) {
      if (!conf->mod_drv.assign(value)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("CompressType")) {
      if (!conf->compress_type.assign(value)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("BlockType")) {
      if (!conf->block_type.assign(value)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("Versification")) {
      if (!conf->versification.assign(value)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("SourceType")) {
      if (!conf->source_type.assign(value)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("Encoding")) {
      if (!conf->encoding.assign(value)) [[unlikely]] return ModuleStatus::OutOfMemory;
    } else if (key.equals_ignore_case("CipherKey")) {
      conf->locked = true;      // a CipherKey line, even empty, marks a publisher lock
    } else if (key.equals_ignore_case("Direction")) {
      conf->right_to_left = value.equals_ignore_case("RtoL");
    } else if (key.equals_ignore_case("Feature")) {
      if (value.equals_ignore_case("StrongsNumbers")) conf->strongs = true;
    }
  }
  return ModuleStatus::Ok;
}

// "modules/texts/ztext/kjv/" from "./modules/texts/ztext/kjv/"; false if it goes up or has odd characters.
static bool normalize_path(StringView value, String* out, allocators::IAllocator& allocator) {
  out->clear();
  String joined(allocator);
  for (const char c : value.chars()) {
    const char fixed = c == '\\' ? '/' : c;
    if (static_cast<uint8_t>(fixed) < 0x20 || fixed == 0) return false;
    if (!joined.push_back(fixed)) [[unlikely]] return false;
  }
  StringView part, rest(joined.view());
  while (rest.next_token('/', &part)) {
    if (part.empty() || part == ".") continue;
    if (part == "..") return false;
    if (!out->append(part) || !out->push_back('/')) [[unlikely]] return false;
  }
  return true;
}

ModuleStatus SwordModule::open(StringView path) {
  close();
  UniquePointer<filesystem::IFile> file;
  if (files_.open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) return ModuleStatus::NotFound;
  source_ = UniquePointer<ZipSource>::make(allocator_, static_cast<UniquePointer<filesystem::IFile>&&>(file));
  if (!source_) [[unlikely]] return ModuleStatus::OutOfMemory;
  reader_ = UniquePointer<media::ZipReader>::make(allocator_, allocator_, *source_);
  if (!reader_) [[unlikely]] {
    source_.reset();
    return ModuleStatus::OutOfMemory;
  }
  if (!reader_->open()) {
    close();
    return ModuleStatus::Damaged;
  }
  // The module's own .conf, in mods.d/.
  const media::ZipEntry* conf_entry = nullptr;
  for (const media::ZipEntry& entry : reader_->entries()) {
    const StringView name(entry.name.view());
    if (entry.directory() || !ends_with_conf(name) || name.find(StringView("mods.d/")) == StringView::npos) continue;
    conf_entry = &entry;
    break;
  }
  if (!conf_entry) {
    close();
    return ModuleStatus::NotAModule;
  }
  {
    const StringView name(conf_entry->name.view());
    const uint64_t mods = name.find(StringView("mods.d/"));
    if (!prefix_.assign(name.first(mods))) [[unlikely]] {
      close();
      return ModuleStatus::OutOfMemory;
    }
  }
  Conf conf(allocator_);
  ModuleStatus status = read_conf(conf_entry->name.view(), &conf);
  if (status != ModuleStatus::Ok) {
    close();
    return status;
  }
  if (conf.locked) {
    close();
    return ModuleStatus::Locked;
  }
  // --- What this program reads
  if (conf.mod_drv.view().equals_ignore_case("RawText")) {
    compressed_ = false;
    wide_ = false;
  } else if (conf.mod_drv.view().equals_ignore_case("RawText4")) {
    compressed_ = false;
    wide_ = true;
  } else if (conf.mod_drv.view().equals_ignore_case("zText")) {
    compressed_ = true;
    wide_ = false;
  } else if (conf.mod_drv.view().equals_ignore_case("zText4")) {
    compressed_ = true;
    wide_ = true;
  } else {
    close();
    return conf.mod_drv.empty() ? ModuleStatus::NotAModule : ModuleStatus::Unsupported;
  }
  if (!conf.versification.empty() && !conf.versification.view().equals_ignore_case("KJV")) {
    close();
    return ModuleStatus::Unsupported;
  }
  if (!conf.source_type.empty() && !conf.source_type.view().equals_ignore_case("OSIS")) {
    close();
    return ModuleStatus::Unsupported;
  }
  if (conf.encoding.empty() || conf.encoding.view().equals_ignore_case("UTF-8") || conf.encoding.view().equals_ignore_case("UTF8")) {
    latin1_ = false;
  } else if (conf.encoding.view().equals_ignore_case("Latin-1") || conf.encoding.view().equals_ignore_case("ISO-8859-1") || conf.encoding.view().equals_ignore_case("CP1252")) {
    latin1_ = true;
  } else {
    close();
    return ModuleStatus::Unsupported;
  }
  if (compressed_) {
    if (!conf.compress_type.view().equals_ignore_case("ZIP")) {
      close();
      return ModuleStatus::Unsupported;   // (LZSS, BZIP2 and XZ are not read)
    }
    if (conf.block_type.empty() || conf.block_type.view().equals_ignore_case("BOOK")) {
      block_letter_ = 'b';
    } else if (conf.block_type.view().equals_ignore_case("CHAPTER")) {
      block_letter_ = 'c';
    } else if (conf.block_type.view().equals_ignore_case("VERSE")) {
      block_letter_ = 'v';
    } else {
      close();
      return ModuleStatus::Unsupported;
    }
  }
  if (!normalize_path(conf.data_path.view(), &data_path_, allocator_) || data_path_.empty()) {
    close();
    return ModuleStatus::Damaged;
  }
  // --- The files of the text
  String name(allocator_);
  const auto has = [&](const char* file) { return parse_member(file, &name) && has_member(name.view()); };
  bool old_ok = false, new_ok = false;
  if (!compressed_) {
    old_ok = has("ot.vss") && has("ot");
    new_ok = has("nt.vss") && has("nt");
  } else {
    const auto has_z = [&](const char* testament, char kind, const char* extension) {
      if (!parse_member(testament, &name) || !name.push_back('.') || !name.push_back(kind) || !name.append(extension)) return false;
      return has_member(name.view());
    };
    old_ok = has_z("ot", block_letter_, "zs") && has_z("ot", block_letter_, "zv") && has_z("ot", block_letter_, "zz");
    new_ok = has_z("nt", block_letter_, "zs") && has_z("nt", block_letter_, "zv") && has_z("nt", block_letter_, "zz");
  }
  if (!old_ok && !new_ok) {
    close();
    return ModuleStatus::Damaged;
  }
  old_testament_.present = old_ok;
  new_testament_.present = new_ok;
  // --- The Details
  const StringView fallback = conf.name.empty() ? StringView() : conf.name.view();
  if (!details_.title.assign(conf.title.empty() ? fallback : conf.title.view()) || !details_.abbreviation.assign(conf.abbreviation.empty() ? (fallback.empty() ? StringView("SWORD") : fallback) : conf.abbreviation.view()) ||
      !details_.information.assign(conf.information.view())) [[unlikely]] {
    close();
    return ModuleStatus::OutOfMemory;
  }
  if (details_.title.empty() && !details_.title.assign(details_.abbreviation.view())) [[unlikely]] {
    close();
    return ModuleStatus::OutOfMemory;
  }
  details_.right_to_left = conf.right_to_left;
  details_.strongs = conf.strongs;
  return ModuleStatus::Ok;
}

bool SwordModule::load_index(Testament& testament, bool new_testament) {
  if (testament.index_loaded) return true;
  String name(allocator_);
  const char* testament_name = new_testament ? "nt" : "ot";
  if (!compressed_) {
    if (!parse_member(testament_name, &name) || !name.append(".vss")) [[unlikely]] return false;
  } else {
    if (!parse_member(testament_name, &name) || !name.push_back('.') || !name.push_back(block_letter_) || !name.append("zv")) [[unlikely]] return false;
  }
  if (load_member(name.view(), kMaxIndexBytes, &testament.index) != Load::Ok) return false;
  testament.index_loaded = true;
  return true;
}

bool SwordModule::load_blocks(Testament& testament, bool new_testament) {
  if (testament.blocks_loaded) return true;
  String name(allocator_);
  const char* testament_name = new_testament ? "nt" : "ot";
  if (!parse_member(testament_name, &name) || !name.push_back('.') || !name.push_back(block_letter_) || !name.append("zs")) [[unlikely]] return false;
  if (load_member(name.view(), kMaxIndexBytes, &testament.blocks) != Load::Ok) return false;
  testament.blocks_loaded = true;
  return true;
}

bool SwordModule::load_data(Testament& testament, bool new_testament) {
  if (testament.data_loaded) return true;
  String name(allocator_);
  const char* testament_name = new_testament ? "nt" : "ot";
  if (!compressed_) {
    if (!parse_member(testament_name, &name)) [[unlikely]] return false;
  } else {
    if (!parse_member(testament_name, &name) || !name.push_back('.') || !name.push_back(block_letter_) || !name.append("zz")) [[unlikely]] return false;
  }
  if (load_member(name.view(), kMaxDataBytes, &testament.data) != Load::Ok) return false;
  testament.data_loaded = true;
  return true;
}

bool SwordModule::decode_text(const uint8_t* bytes, uint64_t size, String* out) const {
  out->clear();
  if (!latin1_) return out->assign(StringView(reinterpret_cast<const char*>(bytes), size));
  String decoded(allocator_);
  dom::DecoderState state;
  if (!dom::decode_legacy(dom::Encoding::Windows1252, &state, ConstByteView(bytes, size), true, false, &decoded)) return false;
  for (uint64_t at = 0; at < decoded.size();) {
    const uint32_t cp = dom::next_code_point(decoded.view(), &at);
    if (!wordprocessor::append_code_point(out, cp)) [[unlikely]] return false;
  }
  return true;
}

bool SwordModule::read_verse(uint32_t book, uint32_t chapter, uint32_t verse, String* out) {
  out->clear();
  if (book < 1 || book > kCanonicalBooks || verse_count(book, chapter) == 0) return true;
  if (verse < 1 || verse > verse_count(book, chapter)) return true;
  const bool new_testament = book >= kFirstNewTestamentBook;
  Testament& testament = new_testament ? new_testament_ : old_testament_;
  if (!testament.present) return true;
  if (!load_index(testament, new_testament)) return false;
  const uint32_t slot = slot_of(book, chapter, verse);
  const uint8_t* index = testament.index.view().data();
  const uint64_t index_size = testament.index.size();
  if (!compressed_) {
    const uint64_t record = wide_ ? 8 : 6;
    if (static_cast<uint64_t>(slot) * record + record > index_size) return true;
    const uint8_t* p = index + static_cast<uint64_t>(slot) * record;
    const uint32_t start = read_u32(p);
    const uint32_t size = wide_ ? read_u32(p + 4) : read_u16(p + 4);
    if (size == 0) return true;
    if (!load_data(testament, new_testament)) return false;
    if (start > testament.data.size() || size > testament.data.size() - start) return false;
    return decode_text(testament.data.view().data() + start, size, out);
  }
  const uint64_t record = wide_ ? 12 : 10;
  if (static_cast<uint64_t>(slot) * record + record > index_size) return true;
  const uint8_t* p = index + static_cast<uint64_t>(slot) * record;
  const uint32_t block_number = read_u32(p);
  const uint32_t start = read_u32(p + 4);
  const uint32_t size = wide_ ? read_u32(p + 8) : read_u16(p + 8);
  if (size == 0) return true;
  if (!load_blocks(testament, new_testament) || !load_data(testament, new_testament)) return false;
  const uint64_t block_record = static_cast<uint64_t>(block_number) * 12;
  if (block_record + 12 > testament.blocks.size()) return false;
  const uint8_t* b = testament.blocks.view().data() + block_record;
  const uint32_t offset = read_u32(b);
  const uint32_t compressed_size = read_u32(b + 4);
  if (offset > testament.data.size() || compressed_size > testament.data.size() - offset) return false;
  if (!testament.block_valid || testament.block_number != block_number) {
    testament.block.clear();
    if (!media::inflate(ConstByteView(testament.data.view().data() + offset, compressed_size), &testament.block, kMaxBlockBytes)) return false;
    testament.block_number = block_number;
    testament.block_valid = true;
  }
  if (start > testament.block.size() || size > testament.block.size() - start) return false;
  return decode_text(testament.block.view().data() + start, size, out);
}

bool SwordModule::chapter(uint32_t book, uint32_t chapter, List<VerseText>* out) {
  out->clear();
  if (book < 1 || book > kCanonicalBooks) return true;
  const uint32_t verses = verse_count(book, chapter);
  for (uint32_t v = 1; v <= verses; ++v) {
    VerseText text(allocator_);
    if (!read_verse(book, chapter, v, &text.text)) return false;
    if (text.text.view().trimmed().empty()) continue;
    text.verse = static_cast<uint16_t>(v);
    if (!out->push_back(static_cast<VerseText&&>(text))) [[unlikely]] return false;
  }
  return true;
}

}  // namespace bible
