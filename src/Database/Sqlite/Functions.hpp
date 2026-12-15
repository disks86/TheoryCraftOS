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

// The functions SQL can call.
#pragma once
#include "Database/Sqlite/Ast.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace database::sqlite {

class Engine;

// One call of a function. It puts the answer in `result` (NULL to begin with) and returns whether it worked; fail() says why not.
struct Call {
  Engine& engine;
  allocators::IAllocator& allocator;
  Fault& fault;
  ArrayView<const Value> arguments;
  Value& result;
  Collation collation;
  const FunctionInfo& info;

  uint64_t count() const { return arguments.size(); }
  const Value& arg(uint64_t i) const { return arguments[i]; }
  template <class... Parts>
  bool fail(const Parts&... parts) { return fault.set(Code::Error, parts...); }
  [[nodiscard]] bool give_text(StringView text) { return result.copy_text(allocator, text); }
  [[nodiscard]] bool give_text(const String& text) { return result.copy_text(allocator, text.view()); }
};

enum class Aggregate : uint8_t {
  None, Count, Sum, Total, Average, Min, Max, GroupConcat, JsonArray, JsonObject,
  // Only as window functions.
  RowNumber, Rank, DenseRank, PercentRank, CumeDist, Ntile, Lag, Lead, FirstValue, LastValue, NthValue,
};

enum FunctionFlags : uint8_t {
  kVaries = 1,          // another answer each time (random)
  kConstantInStatement = 2,   // the same during one statement only (date('now')): not for an index
  kSubtype = 4,         // knows JSON from text
  kBinaryJson = 8,      // jsonb_...
};

struct FunctionInfo {
  const char* name;
  int8_t least, most;        // how many arguments; most < 0: any number
  uint8_t flags;
  Aggregate aggregate;
  bool (*call)(Call& call);
  uint32_t data;             // for functions that share their code
};

// Functions without `call`: the evaluator looks only at the arguments it needs.
constexpr uint32_t kCoalesceFunction = 1, kIfFunction = 2;

// Finds a function that takes `arguments` arguments. *wrong_count: there is one of that name, but not with so many.
const FunctionInfo* find_function(StringView name, uint32_t arguments, bool* wrong_count);

// The groups of functions, each in its own file.
ArrayView<const FunctionInfo> core_functions();
ArrayView<const FunctionInfo> math_functions();
ArrayView<const FunctionInfo> date_functions();
ArrayView<const FunctionInfo> json_functions();

// What an aggregate has gathered.
class AggregateState {
 public:
  explicit AggregateState(allocators::IAllocator& allocator) : text(allocator), lengths(allocator) {}
  int64_t count = 0;
  int64_t integer = 0;
  double sum = 0, error = 0;     // Kahan and Babuska's sum
  bool approximate = false, overflow = false;
  bool any = false;
  Value best;                    // min, max
  String text;                   // group_concat, json_group_...
  List<uint64_t> lengths;        // ... of each separator and each element in it, so that the first can be taken out again
  uint64_t head = 0, start = 0;  // the first one that still counts, and where it begins
};
// Takes in one row. `skip`: whether the row is not the one that holds the smallest or largest value.
[[nodiscard]] bool aggregate_step(Aggregate kind, AggregateState& state, Call& call, bool* skip);
// Takes the first row out again (not for Min and Max).
[[nodiscard]] bool aggregate_inverse(Aggregate kind, AggregateState& state, Call& call);
// The answer for the rows so far; `state` can go on.
[[nodiscard]] bool aggregate_value(Aggregate kind, const AggregateState& state, Call& call);

// Puts a value into JSON text. False (and the fault says why) for a blob that is not JSON itself.
[[nodiscard]] bool append_json_value(Call& call, const Value& v, String* out);
// The answer is JSON text in its binary form.
[[nodiscard]] bool give_binary_json(Call& call, StringView text);
// LIKE and GLOB. `escape`: 0 for none.
bool like_match(StringView pattern, StringView text, uint32_t escape, bool ignore_case);
bool glob_match(StringView pattern, StringView text);

}  // namespace database::sqlite
