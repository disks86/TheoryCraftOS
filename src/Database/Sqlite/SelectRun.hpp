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

// One SELECT (not a compound) while it runs.
#pragma once
#include "Database/Sqlite/Functions.hpp"
#include "Database/Sqlite/Run.hpp"

namespace database::sqlite {

class SelectRun {
 public:
  SelectRun(Frame& frame, Select* s, RowSink& sink);
  Flow run();

 private:
  struct Group {
    explicit Group(allocators::IAllocator& allocator) : states(allocator), distinct(allocator), sorters(allocator) {}
    List<UniquePointer<AggregateState>> states;
    List<UniquePointer<RowSet>> distinct;    // the arguments seen, for DISTINCT
    List<UniquePointer<Sorter>> sorters;     // the rows, for group_concat(x ORDER BY y)
    ArrayView<Packed> columns;               // of the row that stands for the group
    ArrayView<Packed> keys;
    bool has_columns = false;
  };
  struct LevelState {
    UniquePointer<RowSet> matched;           // the rows of a RIGHT JOIN that had a match
  };

  // --- The loops
  Flow loops();
  Flow loop(uint32_t n);
  Flow visit(uint32_t n, bool* matched);
  Flow read_table(uint32_t n, bool* matched);
  Flow read_rowids(uint32_t n, bool* matched);
  Flow read_index(uint32_t n, uint32_t part, bool* matched);
  Flow read_rows(uint32_t n, bool* matched);
  Flow read_hash(uint32_t n, bool* matched);
  Flow read_function(uint32_t n, bool* matched);
  Flow unmatched_right(uint32_t n);
  bool build_hash(const Level& level, HashState* state);
  bool all_hold(const Vec<Expr*>& conditions, bool* out);
  bool row_key(uint32_t n, List<Value>* key);
  Flow next_level(uint32_t n);

  // --- The stages behind them
  Flow joined_row();
  bool start_groups();
  bool new_group(UniquePointer<Group>* out);
  Flow add_to_group();
  bool step(Group& group, uint32_t i, ArrayView<const Value> arguments, bool* skip);
  bool keep_group_columns(Group& group);
  Flow finish_groups();
  Flow finish_group(Group& group);
  bool keep_window_row();
  Flow finish_windows();
  Flow result_row();
  Flow give(ArrayView<const Value> values);
  Flow finish_order();

  Frame& frame_;
  allocators::IAllocator& allocator_;
  Engine& engine_;
  Fault& fault_;
  Select* s_;
  SelectPlan* plan_;
  RowSink& sink_;

  List<UniquePointer<LevelState>> levels_;
  List<Value> probe_;                        // the key an index is searched with
  int64_t limit_ = -1, offset_ = 0;
  bool sorting_ = false;
  bool sink_stopped_ = false;

  UniquePointer<RowSet> group_keys_;
  List<UniquePointer<Group>> groups_;
  UniquePointer<RowStore> group_store_;
  List<Value> group_values_;

  UniquePointer<RowStore> window_store_;
  List<ArrayView<Packed>> window_rows_;

  UniquePointer<RowSet> distinct_;
  UniquePointer<Sorter> sorter_;
  List<Value> result_;
  friend class WindowRun;
};

// Window functions over the rows that a SELECT has gathered. A row has: room for the result of each function, the columns that are kept, and for each function the
// values of its PARTITION BY, its ORDER BY, its arguments, and whether FILTER lets it count.
class WindowRun {
 public:
  WindowRun(Frame& frame, const SelectPlan& plan, List<ArrayView<Packed>>& rows, RowStore& store) : frame_(frame), plan_(plan), rows_(rows), store_(store) {}
  static uint32_t width(const SelectPlan& plan);
  // Appends what the windows need to the row that is being put together.
  [[nodiscard]] static bool gather(Frame& frame, const SelectPlan& plan, List<Value>* row);
  [[nodiscard]] bool run();

 private:
  struct Layout {
    uint32_t partition, order, arguments, filter;   // where they begin in the row
  };
  Layout layout_of(uint32_t w) const;
  bool sort_for(uint32_t w);
  bool same_sorting(uint32_t a, uint32_t b) const;
  bool run_window(uint32_t w);
  bool run_partition(uint32_t w, uint64_t first, uint64_t end);
  bool run_ranking(uint32_t w, uint64_t first, uint64_t end);
  bool run_frames(uint32_t w, uint64_t first, uint64_t end);
  bool peers(uint32_t w, uint64_t a, uint64_t b) const;
  bool offset_value(const WindowSpec& spec, const Expr* e, bool start, Value* out);
  bool load_arguments(uint32_t w, uint64_t row, List<Value>* out) const;
  bool store_result(uint32_t w, uint64_t row, const Value& v);
  Frame& frame_;
  const SelectPlan& plan_;
  List<ArrayView<Packed>>& rows_;
  RowStore& store_;
};

}  // namespace database::sqlite
