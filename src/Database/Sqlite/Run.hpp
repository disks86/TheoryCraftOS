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

// Carrying out a resolved statement: where rows come from, how expressions are computed, how a SELECT runs.
#pragma once
#include "Database/Sqlite/BTree.hpp"
#include "Database/Sqlite/Plan.hpp"

namespace database::sqlite {

class Engine;

// What a step of a SELECT says to the one that gave it a row.
enum class Flow : uint8_t { Go, Stop /* no more rows are wanted */, Fail };

class RowSink {
 public:
  // The values are only there during the call.
  virtual Flow row(ArrayView<const Value> values) = 0;

 protected:
  ~RowSink() = default;
};

// A value in as little memory as possible, with its bytes somewhere else.
struct Packed {
  union {
    int64_t integer;
    double real;
    const char* data;
  };
  uint32_t size = 0;
  ValueType type = ValueType::Null;
  bool json = false;
  Packed() : integer(0) {}
  void load(Value* out) const {
    switch (type) {
      case ValueType::Null: out->set_null(); break;
      case ValueType::Integer: out->set_integer(integer); break;
      case ValueType::Real: out->set_real(real); break;
      default:
        out->borrow(type, StringView(data, size));
        out->mark_json(json);
        break;
    }
  }
};
static_assert(sizeof(Packed) == 16);

// Rows kept in memory for as long as it lives.
class RowStore {
 public:
  static constexpr uint64_t kLimit = 512u << 20;
  explicit RowStore(allocators::IAllocator& allocator) : arena_(allocator) {}
  // `extra` more (NULL) values are put behind the row's.
  [[nodiscard]] bool add(ArrayView<const Value> values, uint32_t extra, ArrayView<Packed>* out);
  [[nodiscard]] bool pack(const Value& v, Packed* out);
  void clear() { arena_.clear(); }
  uint64_t bytes() const { return arena_.bytes_used(); }

 private:
  Arena arena_;
};

// Rows that are found by the hash of their first values.
class RowSet {
 public:
  struct Entry {
    uint64_t hash;
    ArrayView<Packed> row;
    uint32_t next;        // the next one with an equal key (from 1; 0: none)
    bool removed;
    bool chained;         // not the first one of its key
    uint32_t last = 0;    // (of the first one) the last one with its key
  };
  RowSet(allocators::IAllocator& allocator, uint32_t keys, TextEncoding encoding) : store_(allocator), entries_(allocator), slots_(allocator), collations_(allocator), keys_(keys), encoding_(encoding) {}
  // The collations of the keys (BINARY for those not given).
  [[nodiscard]] bool set_collations(ArrayView<const Collation> collations) { return collations_.append(collations); }
  // The entry with this key, or nullptr.
  Entry* find(ArrayView<const Value> key);
  Entry* next_equal(const Entry* e) { return e->next ? &entries_[e->next - 1] : nullptr; }
  // Adds a row unless there is one with its key: *entry is then that one.
  [[nodiscard]] bool add(ArrayView<const Value> row, Entry** entry, bool* added);
  // Adds a row whatever there is.
  [[nodiscard]] bool add_more(ArrayView<const Value> row);
  // Puts another row with an equal key in the place of one. (Memory is only taken for bytes that are different.)
  [[nodiscard]] bool replace(Entry* entry, ArrayView<const Value> row);
  List<Entry>& entries() { return entries_; }
  uint64_t bytes() const { return store_.bytes() + entries_.count() * sizeof(Entry); }
  void clear();
  bool has_null = false;   // (an IN has seen one)

 private:
  uint64_t hash_of(ArrayView<const Value> key) const;
  bool equal(const Entry& e, ArrayView<const Value> key) const;
  uint64_t* slot_of(uint64_t hash, ArrayView<const Value> key);
  bool grow();

  RowStore store_;
  List<Entry> entries_;
  List<uint64_t> slots_;   // open addressing; entry number + 1
  List<Collation> collations_;
  uint32_t keys_;
  TextEncoding encoding_;
};

class Frame;

// Something that has a current row whose columns expressions can read.
class Source {
 public:
  enum class Kind : uint8_t { None, Table, Index, Values, Packed };
  explicit Source(allocators::IAllocator& allocator) : index_fields_(allocator), probe_(allocator) {}

  // Rows of a table, read from its own tree, or from an index (and from the tree only what the index does not have).
  [[nodiscard]] bool open_table(Engine& engine, const Table* table, const Index* index);
  void set_values(ArrayView<const Value> values) { kind_ = Kind::Values; null_row = false; values_ = values; }
  void set_packed(ArrayView<const Packed> row) { kind_ = Kind::Packed; null_row = false; packed_ = row; }
  void set_rowid(int64_t rowid) { rowid_ = rowid; has_rowid_ = true; }
  void set_table(const Table* table) { table_ = table; }
  void reset() { kind_ = Kind::None; has_rowid_ = false; null_row = false; }

  Cursor& cursor() { return *cursor_; }
  Cursor& index_cursor() { return *index_cursor_; }
  const Table* table() const { return table_; }
  // The current row of the index has to be looked up in the table again.
  void moved() { found_ = false; }
  [[nodiscard]] bool column(Frame& frame, int32_t column, Value* out);
  [[nodiscard]] bool rowid(Engine& engine, int64_t* out);
  // Puts the table's own cursor at the row (which an index has led to).
  [[nodiscard]] bool find_row(Engine& engine);

  bool null_row = false;        // all columns are NULL (the other side of an outer join)

 private:
  bool default_value(Frame& frame, int32_t column, Value* out);

  Kind kind_ = Kind::None;
  bool found_ = false, has_rowid_ = false;
  uint32_t generating_ = 0;
  int64_t rowid_ = 0;
  const Table* table_ = nullptr;
  const Index* index_ = nullptr;
  const BTree* tree_ = nullptr;      // whose cursors these are
  KeyInfo key_, index_key_;
  UniquePointer<Cursor> cursor_, index_cursor_;
  ArrayView<const Value> values_;
  ArrayView<const Packed> packed_;
  List<int32_t> index_fields_;   // by column: the field of the index entry, or -1
  List<Value> probe_;
};

// What a SELECT inside a statement has found already.
struct SelectState {
  explicit SelectState(allocators::IAllocator& allocator) : values(allocator), rows(allocator) {}
  bool ready = false;            // `values` (or `exists`, or `set`) is what it gives each time
  bool exists = false;
  List<Value> values;
  UniquePointer<RowSet> set;
  // Rows that are read more than once.
  bool rows_ready = false;
  UniquePointer<RowStore> store;
  List<ArrayView<Packed>> rows;
  // The row that the recursive part of a CTE works on.
  ArrayView<const Packed> current;
};
// Rows of one FROM item, found by the hash of some values.
struct HashState {
  UniquePointer<RowSet> set;
  bool ready = false;
  int64_t changes = 0;           // how much had been changed when it was made
};

// One statement (or one run of a trigger) with the state of everything in it.
class Frame {
 public:
  Frame(Engine& engine, Arena& arena, Program& program);
  Engine& engine() { return engine_; }
  Arena& arena() { return arena_; }
  allocators::IAllocator& allocator() { return allocator_; }
  Fault& fault() { return fault_; }
  TextEncoding encoding() const;

  Source* source(int32_t cursor);             // nullptr: no memory
  SelectState* select_state(uint32_t id);
  HashState* hash_state(int32_t cursor);
  // The row that CHECKs, generated columns and index expressions are about.
  Source* self = nullptr;

  [[nodiscard]] bool eval(const Expr* e, Value* out);
  // Whether a condition holds (NULL does not).
  [[nodiscard]] bool holds(const Expr* e, bool* out);
  [[nodiscard]] bool eval_row(const Expr* e, List<Value>* out);
  Flow run(Select* s, RowSink& sink);
  // Puts the values of an IN in a set (or finds that they are in one already).
  [[nodiscard]] bool in_values(const Expr* e, RowSet** out, UniquePointer<RowSet>* keep);
  // The rows of a subquery, kept.
  [[nodiscard]] bool keep_rows(Select* s, SelectState* state);
  [[nodiscard]] bool whole_number(const Expr* e, int64_t* out);   // LIMIT, OFFSET

 private:
  bool scalar_error() { return fault_.set(Code::Error, "row value misused"); }
  bool eval_comparison(const Expr* e, Value* out);
  bool compare_rows(const Expr* e, const Expr* left, const Expr* right, Op op, Value* out);
  bool eval_in(const Expr* e, Value* out);
  bool eval_case(const Expr* e, Value* out);
  bool eval_function(const Expr* e, Value* out);
  bool eval_subquery(const Expr* e, List<Value>* out);
  bool eval_exists(const Expr* e, Value* out);
  Flow run_compound(Select* s, RowSink& sink);
  Flow run_recursive(Select* s, RowSink& sink);

  Engine& engine_;
  allocators::IAllocator& allocator_;
  Arena& arena_;
  Fault& fault_;
  Program& program_;
  List<UniquePointer<Source>> sources_;
  List<UniquePointer<SelectState>> selects_;
  List<UniquePointer<HashState>> hashes_;
};

// Compares two values that have the affinity of the comparison applied already.
[[nodiscard]] bool prepare_comparison(allocators::IAllocator& allocator, Affinity affinity, Value* a, Value* b);
[[nodiscard]] bool arithmetic(Op op, const Value& a, const Value& b, TextEncoding encoding, Value* out);

// Puts rows in order.
class Sorter {
 public:
  Sorter(allocators::IAllocator& allocator, ArrayView<const OrderKey> keys, TextEncoding encoding, uint64_t keep)
      : allocator_(allocator), keys_(keys), encoding_(encoding), keep_(keep), rows_(allocator) {}
  // `row`: first the values to sort by, then the rest.
  [[nodiscard]] bool add(ArrayView<const Value> row);
  [[nodiscard]] bool sort();
  List<ArrayView<Packed>>& rows() { return rows_; }

 private:
  bool shrink();
  allocators::IAllocator& allocator_;
  ArrayView<const OrderKey> keys_;
  TextEncoding encoding_;
  uint64_t keep_;                // only the first so many are wanted
  UniquePointer<RowStore> store_;
  List<ArrayView<Packed>> rows_;
};
int compare_packed(ArrayView<const Packed> a, ArrayView<const Packed> b, ArrayView<const OrderKey> keys, TextEncoding encoding);

// Finds the best way to read the tables of one SELECT.
[[nodiscard]] bool plan_select(Frame& frame, Select* s);
// The rows of json_each() and the like.
Flow builtin_rows(Frame& frame, const Table* table, ArrayView<const Value> arguments, RowSink& sink);

}  // namespace database::sqlite
