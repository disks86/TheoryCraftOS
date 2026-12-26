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

// A Bible module of the SWORD project (CrossWire), as CrossWire publishes it: one .zip file with a configuration file in mods.d/ and the text
// and indexes of the module in modules/. See docs/Bible.md for the layout.
//
// This reads Bibles only, with RawText or RawText4 (plain files) or zText or zText4 (blocks compressed with zlib, CompressType=ZIP), the KJV
// versification and OSIS text. A module with a CipherKey is locked by its publisher, and is refused like a locked e-Sword module. Everything
// in the archive is untrusted: names, offsets and sizes are checked, and what is damaged is passed over.
#pragma once
#include "Bible/Module.hpp"
#include "Media/Zip.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace bible {

class SwordModule {
 public:
  SwordModule(allocators::IAllocator& allocator, filesystem::IFileSystem& files);
  ~SwordModule();
  SwordModule(const SwordModule&) = delete;
  SwordModule& operator=(const SwordModule&) = delete;

  // Reads the module's .conf and checks the files it names. Wrong status: NotFound, NotAModule, Locked, Unsupported, Damaged, OutOfMemory.
  [[nodiscard]] ModuleStatus open(StringView path);
  const ModuleDetails& details() const { return details_; }
  static constexpr MarkupKind markup() { return MarkupKind::Osis; }
  // The verses of a chapter that have text, numbered as in the KJV. False if memory ran out or the data cannot be read.
  [[nodiscard]] bool chapter(uint32_t book, uint32_t chapter, List<VerseText>* out);
  void close();

 private:
  class ZipSource;
  struct Testament {
    explicit Testament(allocators::IAllocator& allocator) : index(allocator), blocks(allocator), data(allocator), block(allocator) {}
    bool present = false, index_loaded = false, blocks_loaded = false, data_loaded = false;
    ByteBuffer index;          // .vss, or .bzv
    ByteBuffer blocks;         // .bzs
    ByteBuffer data;           // ot/nt, or .bzz
    bool block_valid = false;
    uint32_t block_number = 0;
    ByteBuffer block;          // the last block inflated
  };
  struct Conf;

  [[nodiscard]] ModuleStatus read_conf(StringView member, Conf* conf);
  [[nodiscard]] bool parse_member(StringView file, String* out) const;
  [[nodiscard]] bool has_member(StringView name) const;
  enum class Load : uint8_t { Ok, Missing, Failed };
  [[nodiscard]] Load load_member(StringView name, uint64_t max_size, ByteBuffer* out);
  [[nodiscard]] bool load_index(Testament& testament, bool new_testament);
  [[nodiscard]] bool load_blocks(Testament& testament, bool new_testament);
  [[nodiscard]] bool load_data(Testament& testament, bool new_testament);
  [[nodiscard]] bool read_verse(uint32_t book, uint32_t chapter, uint32_t verse, String* out);
  [[nodiscard]] bool decode_text(const uint8_t* bytes, uint64_t size, String* out) const;

  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  UniquePointer<ZipSource> source_;
  UniquePointer<media::ZipReader> reader_;
  String prefix_;            // the folder before modules/ in the archive, with '/' at the end (or empty)
  String data_path_;
  ModuleDetails details_;
  bool compressed_ = false;
  bool wide_ = false;
  bool latin1_ = false;
  char block_letter_ = 'b';
  Testament old_testament_, new_testament_;
};

}  // namespace bible
