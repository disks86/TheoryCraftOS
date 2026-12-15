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

#include "Document/Pdf/PdfWriter.hpp"

#include "Media/Zlib.hpp"

namespace document::pdf {

namespace {

constexpr uint64_t kUnwritten = UINT64_MAX;
constexpr char kHex[] = "0123456789ABCDEF";

// The characters that end a token: white space and the delimiters (ISO 32000-1, 7.2.2).
constexpr bool is_delimiter(uint8_t c) {
  return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}
constexpr bool is_white(uint8_t c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }

// Decimal digits of `value` into the end of `digits`; returns where they start.
uint32_t format_unsigned(uint64_t value, char (&digits)[24]) {
  uint32_t at = sizeof(digits);
  do {
    digits[--at] = static_cast<char>('0' + value % 10);
    value /= 10;
  } while (value != 0);
  return at;
}

// The next code point of UTF-8 text (U+FFFD for a byte that does not start a well-formed character, which then counts as one byte).
uint32_t next_code_point(StringView text, uint64_t* at) {
  const uint8_t first = static_cast<uint8_t>(text[*at]);
  const uint32_t length = first < 0x80 ? 1 : (first >> 5) == 6 ? 2 : (first >> 4) == 14 ? 3 : (first >> 3) == 30 ? 4 : 0;
  if (length == 0 || text.size() - *at < length) [[unlikely]] {
    ++*at;
    return 0xFFFD;
  }
  uint32_t value = length == 1 ? first : length == 2 ? first & 0x1F : length == 3 ? first & 0x0F : first & 0x07;
  for (uint32_t i = 1; i < length; ++i) {
    const uint8_t next = static_cast<uint8_t>(text[*at + i]);
    if ((next & 0xC0) != 0x80) [[unlikely]] {
      ++*at;
      return 0xFFFD;
    }
    value = (value << 6) | (next & 0x3F);
  }
  constexpr uint32_t kSmallest[5] = {0, 0, 0x80, 0x800, 0x10000};
  if (value < kSmallest[length] || value > 0x10FFFF || (value >= 0xD800 && value < 0xE000)) [[unlikely]] {
    ++*at;
    return 0xFFFD;
  }
  *at += length;
  return value;
}

uint64_t mix64(uint64_t h) {
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}

}  // namespace

void content_hash(ConstByteView data, uint8_t out[16]) {
  uint64_t a = 0xCBF29CE484222325ull, b = 0x84222325CBF29CE4ull ^ data.size();
  for (const uint8_t byte : data) {
    a = (a ^ byte) * 0x100000001B3ull;
    b = (b ^ byte) * 0x100000001B3ull + 0x9E3779B97F4A7C15ull;
  }
  a = mix64(a ^ data.size());
  b = mix64(b + a);
  for (uint32_t i = 0; i < 8; ++i) {
    out[i] = static_cast<uint8_t>(a >> (56 - 8 * i));
    out[8 + i] = static_cast<uint8_t>(b >> (56 - 8 * i));
  }
}

// --- Tokens -----------------------------------------------------------------------------------------------------------------------------

void Tokens::put(ConstByteView bytes) {
  if (status_ != Status::Ok) [[unlikely]] return;
  if (bytes.size() > kMaxBytes - (out_.size() < kMaxBytes ? out_.size() : kMaxBytes)) [[unlikely]] {
    fail(Status::TooLarge);
    return;
  }
  if (!out_.append(bytes)) [[unlikely]] fail(Status::OutOfMemory);
}

void Tokens::separate() {
  const uint64_t size = out_.size();
  if (size == 0 || after_opening_) return;
  const uint8_t last = out_.view()[size - 1];
  if (!is_white(last)) put_char(' ');
}

void Tokens::delimiter(StringView text, bool opening) {
  // ("[0 0 612 792]" and "<< /Type /Page >>": a space before what opens, and before the end of a dictionary)
  if (opening || text[0] == '>') separate();
  put(text);
  after_opening_ = opening && text[0] == '[';
}

void Tokens::keyword(StringView word) {
  separate();
  put(word);
  after_opening_ = false;
}

void Tokens::newline() {
  put_char('\n');
  after_opening_ = false;
}

void Tokens::raw(ConstByteView bytes) {
  put(bytes);
  after_opening_ = false;
}

void Tokens::name(StringView name) {
  separate();
  put_char('/');
  for (const char c : name) {
    const uint8_t byte = static_cast<uint8_t>(c);
    // (7.3.5: a byte outside '!'..'~', a delimiter and the number sign itself are written as #xx)
    if (byte < '!' || byte > '~' || is_delimiter(byte) || byte == '#') {
      const char escaped[3] = {'#', kHex[byte >> 4], kHex[byte & 15]};
      put(StringView(escaped, 3));
    } else {
      put_char(c);
    }
  }
  after_opening_ = false;
}

void Tokens::integer(int64_t value) {
  separate();
  char digits[24];
  const uint64_t magnitude = value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
  uint32_t at = format_unsigned(magnitude, digits);
  if (value < 0) digits[--at] = '-';
  put(StringView(digits + at, sizeof(digits) - at));
  after_opening_ = false;
}

void Tokens::real(Real value) {
  constexpr uint64_t kScale = 10000;   // 10^kDecimals
  static_assert(kDecimals == 4);
  if (value.denominator <= 0) [[unlikely]] {
    fail(Status::InvalidData);
    return;
  }
  const bool negative = value.numerator < 0;
  uint64_t magnitude = negative ? 0 - static_cast<uint64_t>(value.numerator) : static_cast<uint64_t>(value.numerator);
  uint64_t denominator = static_cast<uint64_t>(value.denominator);
  // (a denominator above 2^32 loses its low bits, and the numerator with it: the result moves by far less than the last decimal)
  while (denominator > (1ull << 32)) {
    denominator >>= 1;
    magnitude >>= 1;
  }
  // magnitude / denominator in units of 1/kScale, rounded half up; the whole part and the remainder apart, so nothing overflows.
  const uint64_t whole = magnitude / denominator, rest = magnitude % denominator;
  uint64_t fraction = (rest * kScale * 2 + denominator) / (denominator * 2);
  uint64_t whole_part = whole;
  if (fraction >= kScale) {
    whole_part += fraction / kScale;
    fraction %= kScale;
  }
  separate();
  char digits[24];
  uint32_t at = format_unsigned(whole_part, digits);
  if (negative && (whole_part != 0 || fraction != 0)) digits[--at] = '-';
  put(StringView(digits + at, sizeof(digits) - at));
  if (fraction != 0) {
    char decimals[kDecimals + 1];
    decimals[0] = '.';
    uint32_t length = kDecimals;
    for (uint32_t i = kDecimals; i > 0; --i) {
      decimals[i] = static_cast<char>('0' + fraction % 10);
      fraction /= 10;
    }
    while (decimals[length] == '0') --length;
    put(StringView(decimals, length + 1));
  }
  after_opening_ = false;
}

void Tokens::literal_string(ConstByteView bytes) {
  separate();
  put_char('(');
  for (const uint8_t byte : bytes) {
    if (byte == '(' || byte == ')' || byte == '\\') {
      const char escaped[2] = {'\\', static_cast<char>(byte)};
      put(StringView(escaped, 2));
    } else if (byte < ' ' || byte > '~') {
      const char escaped[4] = {'\\', static_cast<char>('0' + (byte >> 6)), static_cast<char>('0' + ((byte >> 3) & 7)), static_cast<char>('0' + (byte & 7))};
      put(StringView(escaped, 4));
    } else {
      put_char(static_cast<char>(byte));
    }
  }
  put_char(')');
  after_opening_ = false;
}

void Tokens::hex_string(ConstByteView bytes) {
  separate();
  put_char('<');
  for (const uint8_t byte : bytes) {
    const char pair[2] = {kHex[byte >> 4], kHex[byte & 15]};
    put(StringView(pair, 2));
  }
  put_char('>');
  after_opening_ = false;
}

void Tokens::text_string(StringView utf8) {
  bool ascii = true;
  for (const char c : utf8) ascii &= static_cast<uint8_t>(c) >= ' ' && static_cast<uint8_t>(c) <= '~';
  if (ascii) {
    literal_string(utf8.bytes());
    return;
  }
  separate();
  put("<FEFF");
  for (uint64_t at = 0; at < utf8.size();) {
    const uint32_t code = next_code_point(utf8, &at);
    uint16_t units[2];
    uint32_t count = 1;
    if (code >= 0x10000) {
      units[0] = static_cast<uint16_t>(0xD800 + ((code - 0x10000) >> 10));
      units[1] = static_cast<uint16_t>(0xDC00 + ((code - 0x10000) & 0x3FF));
      count = 2;
    } else {
      units[0] = static_cast<uint16_t>(code);
    }
    for (uint32_t i = 0; i < count; ++i) {
      const char quad[4] = {kHex[units[i] >> 12], kHex[(units[i] >> 8) & 15], kHex[(units[i] >> 4) & 15], kHex[units[i] & 15]};
      put(StringView(quad, 4));
    }
  }
  put_char('>');
  after_opening_ = false;
}

void Tokens::reference(uint32_t object) {
  integer(object);
  integer(0);
  keyword("R");
}

// --- Writer -----------------------------------------------------------------------------------------------------------------------------

Writer::Writer(allocators::IAllocator& allocator, ByteBuffer* out) : allocator_(allocator), out_(*out), tokens_(*out), offsets_(allocator) {
  out_.clear();
  // (the second line: a comment of four bytes above 127, as 7.5.2 recommends for a file holding binary data)
  tokens_.raw("%PDF-1.7\n%\xE2\xE3\xCF\xD3\n");
}

uint32_t Writer::new_object() {
  if (!tokens_.ok()) [[unlikely]] return 0;
  if (offsets_.count() >= kMaxObjects) [[unlikely]] {
    tokens_.fail(Status::TooLarge);
    return 0;
  }
  if (!offsets_.push_back(kUnwritten)) [[unlikely]] {
    tokens_.fail(Status::OutOfMemory);
    return 0;
  }
  return static_cast<uint32_t>(offsets_.count());
}

void Writer::begin_object(uint32_t object) {
  if (!tokens_.ok()) [[unlikely]] return;
  if (finished_ || open_ != 0 || object == 0 || object > offsets_.count() || offsets_[object - 1] != kUnwritten) [[unlikely]] {
    tokens_.fail(Status::InvalidData);
    return;
  }
  offsets_[object - 1] = out_.size();
  open_ = object;
  tokens_.integer(object);
  tokens_.integer(0);
  tokens_.keyword("obj");
  tokens_.newline();
}

void Writer::end_object() {
  if (!tokens_.ok()) [[unlikely]] return;
  if (open_ == 0) [[unlikely]] {
    tokens_.fail(Status::InvalidData);
    return;
  }
  tokens_.newline();
  tokens_.keyword("endobj");
  tokens_.newline();
  open_ = 0;
}

void Writer::stream_data(ConstByteView data, bool compress) {
  if (!tokens_.ok()) [[unlikely]] return;
  if (open_ == 0) [[unlikely]] {
    tokens_.fail(Status::InvalidData);
    return;
  }
  ByteBuffer packed(allocator_);
  ConstByteView body = data;
  if (compress) {
    if (!media::deflate(data, &packed, kDeflateLevel, allocator_)) [[unlikely]] {
      tokens_.fail(Status::OutOfMemory);
      return;
    }
    body = packed.view();
    tokens_.name("Filter");
    tokens_.name("FlateDecode");
  }
  tokens_.name("Length");
  tokens_.integer(static_cast<int64_t>(body.size()));
  tokens_.end_dictionary();
  tokens_.newline();
  tokens_.keyword("stream");
  // (7.3.8.1: the data starts after an end of line, and an end of line before "endstream" is not part of it)
  tokens_.newline();
  tokens_.raw(body);
  tokens_.newline();
  tokens_.keyword("endstream");
}

void Writer::stream_object(uint32_t object, ConstByteView data, bool compress) {
  begin_object(object);
  tokens_.begin_dictionary();
  stream_data(data, compress);
  end_object();
}

uint32_t Writer::catalog(uint32_t page_tree) {
  const uint32_t object = new_object();
  begin_object(object);
  tokens_.begin_dictionary();
  tokens_.name("Type");
  tokens_.name("Catalog");
  tokens_.name("Pages");
  tokens_.reference(page_tree);
  tokens_.end_dictionary();
  end_object();
  return object;
}

void Writer::page_tree(uint32_t object, ArrayView<const uint32_t> pages) {
  if (pages.size() > kMaxPages) [[unlikely]] {
    tokens_.fail(Status::TooLarge);
    return;
  }
  begin_object(object);
  tokens_.begin_dictionary();
  tokens_.name("Type");
  tokens_.name("Pages");
  tokens_.name("Kids");
  tokens_.begin_array();
  for (const uint32_t page : pages) tokens_.reference(page);
  tokens_.end_array();
  tokens_.name("Count");
  tokens_.integer(static_cast<int64_t>(pages.size()));
  tokens_.end_dictionary();
  end_object();
}

void Writer::page(uint32_t object, uint32_t parent, Real width, Real height, uint32_t resources, uint32_t content) {
  begin_object(object);
  tokens_.begin_dictionary();
  tokens_.name("Type");
  tokens_.name("Page");
  tokens_.name("Parent");
  tokens_.reference(parent);
  tokens_.name("MediaBox");
  tokens_.begin_array();
  tokens_.integer(0);
  tokens_.integer(0);
  tokens_.real(width);
  tokens_.real(height);
  tokens_.end_array();
  tokens_.name("Resources");
  tokens_.reference(resources);
  tokens_.name("Contents");
  tokens_.reference(content);
  tokens_.end_dictionary();
  end_object();
}

uint32_t Writer::info(StringView title, StringView creator, StringView producer) {
  const uint32_t object = new_object();
  begin_object(object);
  tokens_.begin_dictionary();
  if (!title.empty()) {
    tokens_.name("Title");
    tokens_.text_string(title);
  }
  if (!creator.empty()) {
    tokens_.name("Creator");
    tokens_.text_string(creator);
  }
  if (!producer.empty()) {
    tokens_.name("Producer");
    tokens_.text_string(producer);
  }
  tokens_.end_dictionary();
  end_object();
  return object;
}

Status Writer::finish(uint32_t root, uint32_t info) {
  if (!tokens_.ok()) [[unlikely]] return tokens_.status();
  if (finished_ || open_ != 0 || root == 0 || root > offsets_.count() || info > offsets_.count()) [[unlikely]] {
    tokens_.fail(Status::InvalidData);
    return tokens_.status();
  }
  for (const uint64_t offset : offsets_.view()) {
    if (offset == kUnwritten) [[unlikely]] {
      tokens_.fail(Status::InvalidData);
      return tokens_.status();
    }
  }
  // The /ID: a hash of everything before the cross-reference table, so the same document gives the same file (14.4).
  uint8_t id[16];
  content_hash(out_.view(), id);

  // The cross-reference table (7.5.4): one subsection of every object, each entry exactly 20 bytes.
  const uint64_t xref = out_.size();
  if (!out_.reserve_more(64 + 20 * (offsets_.count() + 1))) [[unlikely]] {
    tokens_.fail(Status::OutOfMemory);
    return tokens_.status();
  }
  tokens_.raw("xref\n0 ");
  tokens_.integer(static_cast<int64_t>(offsets_.count() + 1));
  tokens_.raw("\n0000000000 65535 f\r\n");
  for (const uint64_t offset : offsets_.view()) {
    if (offset > 9999999999ull) [[unlikely]] {
      tokens_.fail(Status::TooLarge);
      return tokens_.status();
    }
    char entry[20];
    uint64_t value = offset;
    for (int32_t i = 9; i >= 0; --i) {
      entry[i] = static_cast<char>('0' + value % 10);
      value /= 10;
    }
    const char tail[10] = {' ', '0', '0', '0', '0', '0', ' ', 'n', '\r', '\n'};
    for (uint32_t i = 0; i < 10; ++i) entry[10 + i] = tail[i];
    tokens_.raw(StringView(entry, 20));
  }

  tokens_.raw("trailer\n");
  tokens_.begin_dictionary();
  tokens_.name("Size");
  tokens_.integer(static_cast<int64_t>(offsets_.count() + 1));
  tokens_.name("Root");
  tokens_.reference(root);
  if (info != 0) {
    tokens_.name("Info");
    tokens_.reference(info);
  }
  tokens_.name("ID");
  tokens_.begin_array();
  tokens_.hex_string(ConstByteView(id, 16));
  tokens_.hex_string(ConstByteView(id, 16));
  tokens_.end_array();
  tokens_.end_dictionary();
  tokens_.raw("\nstartxref\n");
  tokens_.integer(static_cast<int64_t>(xref));
  tokens_.raw("\n%%EOF\n");
  finished_ = true;
  return tokens_.status();
}

}  // namespace document::pdf
