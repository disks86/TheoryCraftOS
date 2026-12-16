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

// A PDF file (ISO 32000-1, 7.5): where its objects are - cross-reference tables and streams, and hybrid files with both, every update of the file - and the
// objects themselves, from the file or from object streams, decrypted. A file whose tables are damaged or missing is searched for its objects instead, so
// that truncated downloads and files put together by hand open as far as they go.
//
// The whole file is kept in memory. Used by one thread at a time.
#pragma once
#include "Document/Pdf/Reader/PdfCrypt.hpp"
#include "Document/Pdf/Reader/PdfFilters.hpp"
#include "Document/Pdf/Reader/PdfObject.hpp"
#include "ObjectContainer/Dictionary.hpp"

namespace document::pdf {

enum class OpenResult : uint8_t {
  Ok,
  NotPdf,               // nothing in it looks like PDF
  Damaged,              // no page could be found
  NeedsPassword,        // or the password given is wrong
  UnsupportedSecurity,  // encrypted for certificates, or in a way no standard describes
  OutOfMemory,
};

// What is left of a stream whose last filter gives a picture: File::decode() stops there.
enum class ImageCodec : uint8_t { None, Jpeg, Jpeg2000, CcittFax, Jbig2 };

class File {
 public:
  static constexpr uint32_t kMaxObjects = 1u << 23;

  explicit File(allocators::IAllocator& allocator)
      : allocator_(allocator), data_(allocator), entries_(allocator), objects_(allocator), containers_(allocator), decryption_(allocator) {}
  File(const File&) = delete;
  File& operator=(const File&) = delete;

  // The bytes of the file go here before open().
  ByteBuffer& data() { return data_; }
  // May be called again with another password after NeedsPassword.
  OpenResult open(ConstByteView password);

  allocators::IAllocator& allocator() const { return allocator_; }
  const Dictionary* trailer() const { return trailer_.as_dictionary(); }
  const Dictionary* catalog() const { return catalog_.as_dictionary(); }
  bool encrypted() const { return encrypted_; }
  bool may_copy() const { return !encrypted_ || decryption_.may_copy(); }
  bool may_print() const { return !encrypted_ || decryption_.may_print(); }
  // The tables were damaged, and the objects were searched for.
  bool repaired() const { return repaired_; }
  uint64_t object_count() const { return entries_.count(); }

  // The object a reference leads to (through further references); anything else is returned as it is. Null for what is not there.
  Object resolve(const Object& object);
  Object get(const Dictionary* dictionary, StringView key) { return dictionary ? resolve(dictionary->get(key)) : Object(); }
  // The first of two names for the same entry (inline images abbreviate).
  Object get(const Dictionary* dictionary, StringView key, StringView short_key);
  Object get(const Array* array, uint64_t i) { return array ? resolve((*array)[i]) : Object(); }
  Object load(uint32_t number);

  // The bytes of a stream with its filters undone. With `codec`, a last filter that gives a picture is left alone: *codec says which, *parameters are its.
  // Without, such a stream gives nothing. False if memory ran out.
  [[nodiscard]] bool decode(const Object& stream, ByteBuffer* out, ImageCodec* codec = nullptr, Object* parameters = nullptr);
  // The same for data that is not a stream of the file: an inline image, whose dictionary names its filters.
  [[nodiscard]] bool decode(const Dictionary* dictionary, ConstByteView raw, ByteBuffer* out, ImageCodec* codec, Object* parameters);

 private:
  struct Entry {
    enum class Kind : uint8_t { Unknown, Free, Plain, Packed } kind = Kind::Unknown;
    bool loading = false;        // its own loading leads back to it
    uint32_t generation = 0;     // Packed: the index in the object stream
    uint64_t position = 0;       // Plain: the offset in the file; Packed: the number of the object stream
  };
  struct Container {
    uint32_t number = 0;
    SharedPointer<ByteBuffer> data;
    uint64_t first = 0, count = 0;
    uint64_t used = 0;
  };
  static constexpr uint64_t kContainers = 16;   // object streams kept decoded

  bool read_tables();
  bool read_section(uint64_t position, Object* trailer);
  bool read_table(Parser* parser, Object* trailer);
  bool read_stream_table(const Object& stream);
  bool rebuild();
  bool expand_containers();
  Entry* entry_for(uint32_t number);
  Object load_plain(uint32_t number, const Entry& entry);
  Object load_packed(uint32_t number, const Entry& entry);
  const Container* container(uint32_t number);
  bool parse_indirect(uint64_t position, uint32_t number, bool lengths, Object* out);
  uint64_t stream_length(uint64_t start, const Object& length);
  bool find_catalog();
  OpenResult unlock(ConstByteView password);
  Object deep_resolve(const Object& object, uint32_t depth);
  void forget_objects() {
    objects_.clear();
    containers_.clear();
  }
  ConstByteView bytes() const { return data_.view().dropped(base_); }

  allocators::IAllocator& allocator_;
  ByteBuffer data_;
  uint64_t base_ = 0;   // where "%PDF-" is: offsets count from there
  List<Entry> entries_;
  ::Dictionary<uint32_t, Object> objects_;
  List<Container> containers_;
  uint64_t container_clock_ = 0;
  Object trailer_, catalog_;
  Decryption decryption_;
  bool encrypted_ = false, repaired_ = false, unlocked_ = false, read_ = false;
  uint32_t encrypt_object_ = 0;   // its strings are not encrypted
  uint32_t depth_ = 0;            // of load(), which comes back to itself through stream lengths and object streams
};

}  // namespace document::pdf
