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

#include "Database/SqlServer/SqlServerConnection.hpp"
#include "Utility/Utf16.hpp"

namespace database::sqlserver {

namespace {
constexpr uint32_t kNarrowLimit = 8000;         // the bytes that a parameter which is not a (max) one can hold
constexpr uint16_t kProcExecuteSql = 10;        // sp_executesql, by its number
}  // namespace

SqlServerConnection::SqlServerConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream)
    : allocator_(allocator),
      channel_(allocator, util::move(stream)),
      session_(allocator),
      out_(allocator),
      messages_(allocator),
      error_(allocator),
      query_timeout_ms_(options.query_timeout_ms),
      max_result_bytes_(options.max_result_bytes) {}

SqlServerConnection::~SqlServerConnection() { close(); }

void SqlServerConnection::close() {
  if (!open_) return;
  open_ = false;
  channel_.close();   // (TDS has no goodbye: the server rolls back what is open when the connection ends)
}

DbStatus SqlServerConnection::refuse(DbStatus status, StringView text) {
  error_.set(status, text);
  return status;
}

DbStatus SqlServerConnection::broken(DbStatus status, StringView text) {
  error_.set(status, text);
  close();
  return status;
}

// What goes before a batch or a call: the transaction it belongs to.
void SqlServerConnection::put_headers(bool* fits) {
  *fits = out_.put32(22) && out_.put32(18) && out_.put16(2) && out_.put32(static_cast<uint32_t>(session_.transaction)) && out_.put32(static_cast<uint32_t>(session_.transaction >> 32)) &&
          out_.put32(1);
}

// The type and value of an nvarchar parameter: nvarchar(4000), or nvarchar(max) in one chunk when that is too short.
bool SqlServerConnection::put_text_parameter(StringView text) {
  ByteBuffer wide(allocator_);
  if (!util::append_utf16le(&wide, text)) [[unlikely]] return false;   // (it is valid UTF-8: see run())
  const uint32_t size = static_cast<uint32_t>(wide.size());
  const bool large = wide.size() > kNarrowLimit;
  if (!out_.put8(type::kNVarChar) || !out_.put16(large ? 0xFFFF : kNarrowLimit) || !out_.append(ConstByteView(session_.collation.bytes))) [[unlikely]] return false;
  if (large) return out_.put32(size) && out_.put32(0) && out_.put32(size) && out_.append(wide.view()) && out_.put32(0);
  return out_.put16(size) && out_.append(wide.view());
}

bool SqlServerConnection::put_type_and_value(const DbParam& p) {
  const auto put64 = [&](uint64_t v) { return out_.put32(static_cast<uint32_t>(v)) && out_.put32(static_cast<uint32_t>(v >> 32)); };
  switch (p.kind) {
    case DbParam::Kind::Boolean: return out_.put8(type::kBitN) && out_.put8(1) && out_.put8(1) && out_.put8(p.boolean);
    case DbParam::Kind::Integer: return out_.put8(type::kIntN) && out_.put8(8) && out_.put8(8) && put64(static_cast<uint64_t>(p.integer));
    case DbParam::Kind::Real: return out_.put8(type::kFloatN) && out_.put8(8) && out_.put8(8) && put64(__builtin_bit_cast(uint64_t, p.real));
    case DbParam::Kind::Text: return put_text_parameter(p.text);
    case DbParam::Kind::Bytes: {
      const uint32_t size = static_cast<uint32_t>(p.bytes.size());
      const bool large = size > kNarrowLimit;
      if (!out_.put8(type::kVarBinary) || !out_.put16(large ? 0xFFFF : kNarrowLimit)) [[unlikely]] return false;
      if (large) return put64(size) && out_.put32(size) && out_.append(p.bytes) && out_.put32(0);
      return out_.put16(size) && out_.append(p.bytes);
    }
    case DbParam::Kind::Null: break;   // (stands in the SQL)
  }
  return true;
}

// What a parameter is declared as. "" for NULL, which is none.
static StringView declared_type(const DbParam& p) {
  switch (p.kind) {
    case DbParam::Kind::Boolean: return "bit";
    case DbParam::Kind::Integer: return "bigint";
    case DbParam::Kind::Real: return "float";
    case DbParam::Kind::Text: {
      uint64_t units = 0;   // of UTF-16: one for every character, two for those of four bytes
      for (const char c : p.text) units += ((static_cast<uint8_t>(c) & 0xC0) != 0x80) + (static_cast<uint8_t>(c) >= 0xF0);
      return units * 2 > kNarrowLimit ? "nvarchar(max)" : "nvarchar(4000)";
    }
    case DbParam::Kind::Bytes: return p.bytes.size() > kNarrowLimit ? "varbinary(max)" : "varbinary(8000)";
    case DbParam::Kind::Null: break;
  }
  return StringView();
}

DbStatus SqlServerConnection::run(StringView sql, ArrayView<const DbParam> params, DbResultList* all, UniquePointer<IResultSet>* last) {
  if (last) last->reset();
  if (!open_) return refuse(DbStatus::Closed, "the connection is closed");
  error_.clear();
  messages_.clear();
  clear_cancel();
  constexpr uint64_t kMaxText = 1u << 30;   // (what the lengths in the protocol can say, at two bytes for a character)
  if (!valid_utf8(sql) || sql.size() >= kMaxText / 2) [[unlikely]] return refuse(DbStatus::InvalidArgument, "the SQL is not valid UTF-8, or too long");
  if (params.size() > kMaxParameters) [[unlikely]] return refuse(DbStatus::InvalidArgument, "SQL Server takes no more than 2098 parameters");
  for (const DbParam& p : params) {
    if (p.kind == DbParam::Kind::Text && (!valid_utf8(p.text) || p.text.size() >= kMaxText / 2)) [[unlikely]] return refuse(DbStatus::InvalidArgument, "a text value is not valid UTF-8, or too long");
    if (p.kind == DbParam::Kind::Bytes && p.bytes.size() >= kMaxText) [[unlikely]] return refuse(DbStatus::InvalidArgument, "a binary value is too long");
    if (p.kind == DbParam::Kind::Real && !__builtin_isfinite(p.real)) [[unlikely]] return refuse(DbStatus::InvalidArgument, "SQL Server has no infinite numbers and no NaN");
  }
  String text(allocator_);
  uint32_t markers = 0;
  if (!translate_markers(sql, params, &text, &markers)) [[unlikely]] return no_memory();
  if (markers != params.size()) [[unlikely]] {
    String why(allocator_);
    if (!why.append("the SQL has ") || !why.append_uint(markers) || !why.append(" parameter markers (?) but ") || !why.append_uint(params.size()) || !why.append(" values were given")) [[unlikely]]
      return no_memory();
    return refuse(DbStatus::InvalidArgument, why.view());
  }

  out_.clear();
  bool fits;
  put_headers(&fits);
  if (params.empty()) {
    fits = fits && util::append_utf16le(&out_, text.view());
  } else {   // sp_executesql @statement, @parameters, @P1, @P2, ...
    String declarations(allocator_);
    for (uint64_t i = 0; i < params.size(); ++i) {
      const StringView as = declared_type(params[i]);
      if (!as.empty())
        fits = fits && (declarations.empty() || declarations.push_back(',')) && declarations.append("@P") && declarations.append_uint(i + 1) && declarations.push_back(' ') && declarations.append(as);
    }
    fits = fits && out_.put16(0xFFFF) && out_.put16(kProcExecuteSql) && out_.put16(0) && out_.put16(0) /* no name, a value */ && put_text_parameter(text.view());
    if (!declarations.empty()) fits = fits && out_.put16(0) && put_text_parameter(declarations.view());
    for (uint64_t i = 0; i < params.size() && fits; ++i) {
      if (params[i].kind == DbParam::Kind::Null) continue;
      String name(allocator_);
      fits = name.append("@P") && name.append_uint(i + 1) && out_.put8(static_cast<uint8_t>(name.size())) && util::append_utf16le(&out_, name.view()) && out_.put8(0) && put_type_and_value(params[i]);
    }
  }
  if (!fits) [[unlikely]] {
    out_.clear();
    return no_memory();
  }
  const bool sent = channel_.send(params.empty() ? packet::kBatch : packet::kRpc, out_.view(), query_timeout_ms_);
  out_.clear();
  if (!sent) [[unlikely]] return broken(channel_.status(), channel_.error_text());
  channel_.start_answer(query_timeout_ms_, this);
  AnswerReader answer(allocator_, channel_, session_, error_, messages_, max_result_bytes_);
  const DbStatus status = answer.read(sql, all, last);
  if (answer.broken()) [[unlikely]] close();
  return status;
}

DbStatus SqlServerConnection::execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) { return run(sql, params, nullptr, result); }

DbStatus SqlServerConnection::execute_all(StringView sql, DbResultList* results) { return run(sql, ArrayView<const DbParam>(), results, nullptr); }

}  // namespace database::sqlserver
