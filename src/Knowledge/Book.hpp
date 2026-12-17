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

// One library that is open for reading: the archive, its search indexes and what it says about itself.
#pragma once
#include "Knowledge/SearchText.hpp"
#include "Knowledge/XapianIndex.hpp"
#include "Knowledge/ZimArchive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace knowledge {

class Book {
 public:
  explicit Book(allocators::IAllocator& allocator)
      : name_(allocator), title_(allocator), description_(allocator), language_(allocator), date_(allocator), creator_(allocator), host_(allocator), stop_words_(allocator), archive_(allocator) {}

  // `name` is what the rest of the system calls it (KnowledgeStore.hpp).
  [[nodiscard]] ZimResult open(StringView name, UniquePointer<media::IByteSource> source);

  StringView name() const { return name_; }
  StringView title() const { return title_; }
  StringView description() const { return description_; }
  StringView language() const { return language_; }
  StringView date() const { return date_; }
  StringView creator() const { return creator_; }
  // The first part of its pages' addresses, 32 hexadecimal digits that no other archive has (ArchivePages.hpp).
  StringView host() const { return host_; }
  ZimArchive& archive() { return archive_; }
  XapianIndex* text_index() { return text_.get(); }        // null: it has none, or one this system cannot read
  XapianIndex* title_index() { return titles_.get(); }
  // How the words of the text index were shortened. None: in a way that is not known here.
  Stemming stemming() const { return stemming_; }
  // Words the text index leaves out because they are everywhere ("the").
  bool is_stop_word(StringView folded) const;

 private:
  UniquePointer<XapianIndex> open_index(StringView path);
  void read_text(StringView name, String* out);

  String name_, title_, description_, language_, date_, creator_, host_;
  List<String> stop_words_;      // sorted
  Stemming stemming_ = Stemming::None;
  ZimArchive archive_;
  UniquePointer<XapianIndex> text_, titles_;      // (read the archive: gone before it is)
};

}  // namespace knowledge
