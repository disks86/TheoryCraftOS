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

// JSON in the binary form that SQLite keeps it in ("JSONB"): every value is a head, with its kind and the size of what follows, and then that. Arrays and objects hold
// their values (objects each name and then its value) one after the other. Numbers and texts stay as they were written.
#pragma once
#include "Database/Sqlite/Common.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace database::sqlite {

enum class JsonKind : uint8_t {
  Null, True, False, Integer, Integer5 /* 0x1F */, Real, Real5 /* .5 */,
  Text, TextEscaped /* with \n and the like */, Text5 /* ... and those only JSON5 has */, TextRaw /* a text as it is, not JSON yet */,
  Array, Object,
};
inline bool is_json_text(JsonKind k) { return k >= JsonKind::Text && k <= JsonKind::TextRaw; }

struct JsonNode {
  JsonKind kind = JsonKind::Null;
  uint64_t start = 0;      // of its head
  uint64_t body = 0;       // ... and of what follows
  uint64_t end = 0;
};

enum class JsonFind : uint8_t { Found, Missing, BadPath, Malformed };
enum class JsonEdit : uint8_t { Remove, Replace, Insert, Set };

constexpr uint32_t kJsonDepth = 1000;

// Makes the binary form from text. False: it is not JSON (or JSON5), *error is where; or memory ran out (*error is UINT64_MAX).
// *extended: it is JSON5 but not JSON.
[[nodiscard]] bool json_parse(StringView text, ByteBuffer* out, bool* extended, uint64_t* error);
// Looks at the head of the value at `at`, which has to end before `limit`.
[[nodiscard]] bool json_node(ConstByteView json, uint64_t at, uint64_t limit, JsonNode* out);
// Whether a blob looks like JSON in binary form, and whether it really is.
bool json_is_binary(ConstByteView json);
bool json_is_valid_binary(ConstByteView json, const StackLimit& stack);
// Back to text. False: malformed, or out of memory.
[[nodiscard]] bool json_text(ConstByteView json, const JsonNode& node, const StackLimit& stack, String* out);
[[nodiscard]] bool json_pretty(ConstByteView json, const JsonNode& node, const StackLimit& stack, StringView indent, uint32_t level, String* out);
// A text in quotes, with everything escaped that has to be.
[[nodiscard]] bool json_quote(StringView text, String* out);
// What a text node says.
[[nodiscard]] bool json_unescape(ConstByteView json, const JsonNode& node, String* out);
// Follows a path (without the '$' at its front). *label: where the name of the member is (0 if it is none).
JsonFind json_find(ConstByteView json, const JsonNode& root, StringView path, JsonNode* out, uint64_t* label);
// The number of values in an array (of names and values in an object).
[[nodiscard]] bool json_count(ConstByteView json, const JsonNode& node, uint64_t* out);
[[nodiscard]] bool json_append(ByteBuffer* out, JsonKind kind, ConstByteView body);
// `json` with the value at `path` changed. `value`: in binary form.
[[nodiscard]] bool json_edit(ConstByteView json, StringView path, JsonEdit how, ConstByteView value, ByteBuffer* out, JsonFind* result);
// RFC 7396.
[[nodiscard]] bool json_merge(ConstByteView target, const JsonNode* at, ConstByteView patch, const JsonNode& with, const StackLimit& stack, ByteBuffer* out);

}  // namespace database::sqlite
