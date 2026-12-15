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
// Large objects: what a locator stands for is read and written with calls of its own.
#include "Database/Oracle/OracleConnection.hpp"
#include "Database/Oracle/OracleJson.hpp"

namespace database::oracle {

namespace {

constexpr uint64_t kTemporaryLocator = 40;
constexpr uint64_t kPieceSize = 1u << 20;   // (bytes or characters) read at a time

// Bits in a locator.
bool has_bit(ConstByteView locator, uint64_t at, uint8_t bit) {
  uint8_t b = 0;
  return locator.try_get(at, &b) && (b & bit) != 0;
}
bool is_temporary(ConstByteView locator) { return has_bit(locator, 4, 0x40) || has_bit(locator, 7, 0x01); }
bool is_wide(ConstByteView locator, uint8_t form) { return form == charset::kNationalForm || has_bit(locator, 6, 0x80); }   // (its text is sent as UTF-16 then)
bool is_little_endian(ConstByteView locator) { return has_bit(locator, 7, 0x40); }

}  // namespace

// `locator` is replaced by the one in the answer. `contents` (may be nullptr) gets what was read, appended.
DbStatus OracleConnection::lob_call(const LobCall& what, ByteBuffer* locator, ByteBuffer* contents, uint64_t limit, uint64_t* amount) {
  const bool creates = what.operation == lob::kCreateTemporary;
  MessageWriter out(&out_);
  out_.clear();
  put_call(out, function::kLob);
  out.u8(1).number(locator->size()).u8(0).number(creates ? lob::kSessionDuration : 0).number(0).number(0).u8(creates).u8(0).u8(creates).number(what.operation).u8(0).u8(0);
  // (for a new object the two offsets say what kind it is: the form of its text, and its type)
  out.number(what.offset).number(creates ? what.amount : 0).u8(what.has_amount).zeros(6).raw(locator->view());
  if (creates) out.number(what.offset == charset::kNationalForm ? session_.national_charset : charset::kUtf8);
  if (!what.data.empty()) out.u8(message::kLobData).bytes(what.data);
  if (what.has_amount) out.number(what.amount);
  if (!out.ok()) [[unlikely]] return no_memory();
  AnswerReader answer(allocator_, channel_, session_, messages_);
  ByteBuffer returned(allocator_);
  answer.expect_lob(contents, limit, &returned, locator->size(),
                    creates ? AnswerReader::LobAnswer::NewObject : what.has_amount ? AnswerReader::LobAnswer::Amount : AnswerReader::LobAnswer::Locator);
  const DbStatus status = call(answer);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (answer.error()) [[unlikely]] return server_error(answer, nullptr);
  if (answer.too_large()) [[unlikely]] return refuse(DbStatus::TooLarge, "a value is larger than the limit for a result");
  if (amount) *amount = answer.lob_amount();
  if (returned.size() == locator->size()) locator->writable_view().copy_from(returned.view());
  return DbStatus::Ok;
}

DbStatus OracleConnection::create_temporary(uint8_t type, uint8_t form, ByteBuffer* locator) {
  locator->clear();
  if (!locator->put_zeros(kTemporaryLocator)) [[unlikely]] return no_memory();
  LobCall create;
  create.operation = lob::kCreateTemporary;
  create.offset = form;
  create.amount = type;
  return lob_call(create, locator, nullptr, 0, nullptr);
}

// Makes a temporary object with these contents (UTF-8 for text), which is freed with the next call after free_if_temporary().
DbStatus OracleConnection::store_temporary(uint8_t type, uint8_t form, ConstByteView contents, ByteBuffer* locator) {
  DbStatus status = create_temporary(type, form, locator);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  ByteBuffer wide(allocator_);
  if (type == type::kClob && is_wide(locator->view(), form)) {
    if (!append_utf16be(&wide, StringView(contents))) [[unlikely]] return no_memory();   // (it is valid UTF-8: see run())
    if (is_little_endian(locator->view()) && form != charset::kNationalForm) {
      const ByteView bytes = wide.writable_view();
      for (uint64_t i = 0; i + 1 < bytes.size(); i += 2) {
        const uint8_t b = bytes[i];
        bytes[i] = bytes[i + 1];
        bytes[i + 1] = b;
      }
    }
    contents = wide.view();
  }
  LobCall write;
  write.operation = lob::kWrite;
  write.offset = 1;
  write.data = contents;
  status = lob_call(write, locator, nullptr, 0, nullptr);
  if (status != DbStatus::Ok) [[unlikely]] free_if_temporary(locator->view());
  return status;
}

void OracleConnection::free_if_temporary(ConstByteView locator) {
  // (when memory runs out the server keeps it until the session ends. All in the list are of one size, so another kind waits for that as well.)
  if (!is_temporary(locator) || locator.size() != kTemporaryLocator) return;
  for (uint64_t at = 0; at < freeing_.size(); at += kTemporaryLocator)   // (a parameter can come back as it went)
    if (freeing_.view().subview(at, kTemporaryLocator).equals(locator)) return;
  (void)freeing_.append(locator);
}

DbStatus OracleConnection::fetch_lob(uint8_t type, uint8_t form, ConstByteView where, uint64_t limit, String* out, bool* too_large) {
  *too_large = false;
  ByteBuffer locator(allocator_), contents(allocator_);
  if (!locator.append(where)) [[unlikely]] return no_memory();
  DbStatus status = DbStatus::Ok;
  const bool file = type == type::kBfile;
  if (file) {
    LobCall open;
    open.operation = lob::kFileOpen;
    open.amount = lob::kReadOnly;
    open.has_amount = true;
    status = lob_call(open, &locator, nullptr, 0, nullptr);
    if (status != DbStatus::Ok) [[unlikely]] return status;
  }
  uint64_t size = 0;
  LobCall length;
  length.operation = lob::kLength;
  length.has_amount = true;
  status = lob_call(length, &locator, nullptr, 0, &size);
  *too_large = status == DbStatus::Ok && size > limit;   // (bytes, or characters that have at least one byte each)
  for (uint64_t done = 0; status == DbStatus::Ok && !*too_large && done < size;) {
    LobCall read;
    read.operation = lob::kRead;
    read.offset = done + 1;
    read.amount = size - done < kPieceSize ? size - done : kPieceSize;
    read.has_amount = true;
    uint64_t got = 0;
    status = lob_call(read, &locator, &contents, kPieceSize * 4, &got);
    if (status == DbStatus::Ok && (got == 0 || got > read.amount)) [[unlikely]] break;   // (it has become shorter)
    done += got;
    *too_large = contents.size() > (type == type::kClob ? limit * 2 : limit);
  }
  if (file && open_) {
    DbError first(allocator_);
    if (status != DbStatus::Ok) [[unlikely]] first = util::move(error_);
    LobCall close;
    close.operation = lob::kFileClose;
    const DbStatus closed = lob_call(close, &locator, nullptr, 0, nullptr);
    if (status != DbStatus::Ok) [[unlikely]] error_ = util::move(first);
    else status = closed;
  }
  if (status != DbStatus::Ok || *too_large) [[unlikely]] return status;
  const uint64_t before = out->size();
  bool fits = true;
  switch (type) {
    case type::kClob:
      if (!is_wide(locator.view(), form)) fits = append_text(out, charset::kUtf8, contents.view());
      else if (is_little_endian(locator.view()) && form != charset::kNationalForm) fits = append_utf8_from_utf16le(out, contents.view());
      else fits = append_utf8_from_utf16be(out, contents.view());
      break;
    case type::kJson: case type::kVector: {
      const Decoded result = type == type::kJson ? append_oson(allocator_, out, contents.view(), limit, too_large) : append_vector(out, contents.view());
      if (result == Decoded::Malformed) [[unlikely]] return refuse(DbStatus::Protocol, "the server sent a value that is not valid for its type");
      fits = result == Decoded::Ok;
      break;
    }
    default: fits = out->append("\\x") && append_hex(out, contents.view()); break;
  }
  if (!fits) [[unlikely]] return no_memory();
  if (out->size() - before > limit) {
    out->truncate(before);
    *too_large = true;
  }
  return DbStatus::Ok;
}

}  // namespace database::oracle
