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

// The drug labels of openFDA (https://open.fda.gov/apis/drug/label/): what manufacturers say about the medicines sold in the United States, as they filed it with
// the FDA. They come as JSON files of some hundred megabytes each, which are read here record by record, and each record is made into a page. What is put on the
// pages is text: nothing in a label can be more than that on them.
#pragma once
#include <stdint.h>
#include "Ai/Value.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace knowledge {

// What a file says about itself.
struct LabelFileInfo {
  explicit LabelFileInfo(allocators::IAllocator& a) : date(a) {}
  String date;                                 // of the whole set: "2026-12-16"
  uint64_t first = 0, limit = 0, total = 0;    // which records are in it, and how many there are in all files
};

// Cuts a file into its records, however it comes in pieces.
class LabelFileReader {
 public:
  static constexpr uint64_t kMaxRecord = 32u << 20;
  enum class Result : uint8_t { Ok, NotLabels, OutOfMemory, Stopped };
  class ISink {
   public:
    virtual Result on_info(const LabelFileInfo& info) = 0;      // before the first record
    virtual Result on_record(const ai::Value& record) = 0;

   protected:
    ~ISink() = default;
  };

  // `only_count`: the records are counted, not read, and the sink gets none.
  LabelFileReader(allocators::IAllocator& allocator, ISink& sink, bool only_count = false) : allocator_(allocator), sink_(sink), only_count_(only_count), kept_(allocator), key_(allocator) {}
  // What stops it is given back, then and from now on.
  Result feed(ConstByteView bytes);
  // After the last piece: whether the file was whole.
  Result finish() const { return result_ != Result::Ok ? result_ : ended_ && informed_ ? Result::Ok : Result::NotLabels; }
  uint64_t records() const { return records_; }

 private:
  enum class Keeping : uint8_t { Nothing, Info, Record };
  Result object(StringView text);

  allocators::IAllocator& allocator_;
  ISink& sink_;
  const bool only_count_;
  String kept_;                      // the beginning of an object that went on in the next piece
  String key_;                       // the latest text on the first level
  Keeping keeping_ = Keeping::Nothing;
  bool in_text_ = false, escaped_ = false, in_records_ = false, informed_ = false, ended_ = false;
  uint32_t depth_ = 0;
  uint64_t records_ = 0;
  Result result_ = Result::Ok;
};

// A label as a page.
struct LabelPage {
  explicit LabelPage(allocators::IAllocator& a) : id(a), name(a), substance(a), title(a), html(a), words(a) {}
  String id;             // the number of the set of versions this label is in: small letters, digits and dashes
  String name;           // what the product is called
  String substance;      // the name of what is in it ("Ibuprofen"); "" if openFDA does not know
  String title;          // "Advil (Ibuprofen) – Haleon"
  String html;
  String words;          // what it is found by: all the text on it
};
enum class LabelResult : uint8_t { Ok, NoLabel, OutOfMemory };      // NoLabel: a record without what makes it one
// `date`: of the set. Replaces what was in *out.
[[nodiscard]] LabelResult make_label_page(const ai::Value& record, StringView date, LabelPage* out);

// Pieces that all pages of the library have: what comes before the content ("up" is the way to the top: "../"), and after it.
[[nodiscard]] bool begin_label_page(StringView title, StringView up, String* html);
[[nodiscard]] bool end_label_page(String* html);
StringView label_styles();
// Says that the pages do not replace a doctor, and where they are from.
[[nodiscard]] bool append_label_notice(String* html);

}  // namespace knowledge
