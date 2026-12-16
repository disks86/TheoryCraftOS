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

// Makes a library (a ZIM archive with its search indexes) of the drug labels of openFDA: a page for each label, lists of them by substance and by letter, and
// everything the Knowledge Base needs to search it like any other library. The files go in one after the other; then the indexes are made.
#pragma once
#include <stdint.h>
#include "Crypto/Crypto.hpp"
#include "Knowledge/DrugLabels.hpp"
#include "Knowledge/XapianWriter.hpp"
#include "Knowledge/ZimWriter.hpp"
#include "Media/Zip.hpp"

namespace knowledge {

// Adds texts to an index: their words, without the ones that are in every text, brought to their stems. Each word is worked out once.
class WordIndexer {
 public:
  explicit WordIndexer(allocators::IAllocator& allocator) : allocator_(allocator), slots_(allocator), texts_(allocator), folded_(allocator), stem_(allocator), words_(allocator) {}
  // The index of texts has the stems, the one of titles the words and the stems marked with a Z: as libzim makes them.
  enum class Form : uint8_t { Text, Title };
  [[nodiscard]] bool add(StringView text, Form form, uint32_t times, XapianWriter* index);
  // For the index's note of this name.
  static StringView stop_words();

 private:
  struct Slot {
    uint64_t hash = 0;                      // 0: free
    uint32_t at = 0, length = 0, terms = 0;      // in texts_: what was written, and behind it the terms, each after its length
  };
  [[nodiscard]] bool learn(StringView word, Form form, uint64_t hash, Slot* slot);
  allocators::IAllocator& allocator_;
  List<Slot> slots_;
  uint32_t used_ = 0;
  ByteBuffer texts_;
  String folded_, stem_;
  List<String> words_;
};

enum class LabelLibraryResult : uint8_t { Ok, Damaged, OtherSet, OutOfMemory, Stopped, File };      // OtherSet: the file is of another day than the ones before

// A file that is written from its beginning to its end, and read when it is complete.
class LabelLibrary {
 public:
  static constexpr uint32_t kMostRecords = 5000000;

  // `archive`: the library; `scratch` and `index`: files that are of no use afterwards. All must be empty.
  LabelLibrary(allocators::IAllocator& allocator, IByteOutput& archive, IByteOutput& scratch, IByteOutput& index, Stop stop = {});

  [[nodiscard]] LabelLibraryResult begin();
  // A .json.zip file of the set. `progress` is told how much of the uncompressed file is done.
  struct Progress {
    void (*function)(void* context, uint64_t done, uint64_t total) = nullptr;
    void* context = nullptr;
  };
  [[nodiscard]] LabelLibraryResult add_file(media::IZipSource& file, Progress progress);
  // Whether all labels of the set are there.
  bool is_complete() const { return found_ == total_ && total_ > 0; }
  // Makes the lists, and writes what is left to the scratch file: it can then be read for the next step.
  [[nodiscard]] LabelLibraryResult end_files();
  // Makes the indexes of the texts and of the titles in the index file, which can be read then.
  [[nodiscard]] LabelLibraryResult make_index(media::IByteSource& scratch, Progress progress);
  // Finishes the library, but for archive_header(), which belongs at its beginning, and the MD5 of it all at its end.
  [[nodiscard]] LabelLibraryResult finish(media::IByteSource& index);

  ConstByteView archive_header() const { return archive_.header(); }
  StringView date() const { return date_; }
  uint64_t labels() const { return labels_.count(); }
  // Why it was File.
  filesystem::Status status() const { return status_; }

 private:
  class FileSink;
  struct Label {
    uint64_t text = 0;      // in names_: the title, the substance, the number
    uint16_t title = 0, substance = 0, id = 0;
  };
  // Pages that list others.
  struct Group {
    uint32_t first = 0, count = 0;      // labels
  };
  StringView title_of(const Label& l) const { return StringView(names_.view().subview(l.text, l.title)); }
  StringView substance_of(const Label& l) const { return StringView(names_.view().subview(l.text + l.title, l.substance)); }
  StringView id_of(const Label& l) const { return StringView(names_.view().subview(l.text + l.title + l.substance, l.id)); }
  LabelLibraryResult check(filesystem::Status status);
  LabelLibraryResult on_info(const LabelFileInfo& info);
  LabelLibraryResult on_record(const ai::Value& record);
  [[nodiscard]] LabelLibraryResult add_page(StringView path, StringView title, StringView html, StringView words);
  [[nodiscard]] LabelLibraryResult add_lists();
  [[nodiscard]] LabelLibraryResult add_title(StringView path, StringView title);
  [[nodiscard]] LabelLibraryResult add_note(StringView name, StringView value);
  // Pages with the items [0, count) in letters and pages: `name(i)` is the text they are sorted by, `item(i, html)` writes one.
  template <class Name, class Item>
  [[nodiscard]] LabelLibraryResult add_alphabet(StringView folder, StringView heading, uint32_t count, Name&& name, Item&& item, String* letters);
  [[nodiscard]] bool substance_path(StringView substance, String* out) const;

  allocators::IAllocator& allocator_;
  IByteOutput& scratch_;
  IByteOutput& index_;
  Stop stop_;
  ZimWriter archive_;
  XapianWriter texts_;
  UniquePointer<XapianWriter> titles_;
  WordIndexer indexer_;
  LabelPage page_;
  String date_;
  uint64_t total_ = 0, found_ = 0;      // labels there are, and records that were read
  List<Label> labels_;
  ByteBuffer names_;
  uint64_t text_index_bytes_ = 0, title_index_bytes_ = 0;
  crypto::Hasher identity_;              // of the labels that went in
  uint8_t uuid_[16] = {};
  filesystem::Status status_ = filesystem::Status::Ok;
};

}  // namespace knowledge
