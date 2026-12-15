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

// How a SELECT is carried out. The resolver says what is computed (groups, windows, sorting), the planner in which order the tables are read and by which index.
//
// Rows go from stage to stage: the loops over the tables give rows; aggregation turns them into groups, window functions add values to them; the result is
// computed, made distinct, sorted and cut to the LIMIT. A stage that gathers rows keeps only the columns that are needed later. They become a source of their own
// (`group_cursor`, `window_cursor`), and what comes after the stage refers to that one instead of the tables.
#pragma once
#include "Database/Sqlite/Ast.hpp"
#include "Database/Sqlite/Functions.hpp"
#include "Database/Sqlite/Schema.hpp"

namespace database::sqlite {

struct OrderKey {
  int32_t result = -1;           // a column of the result, or -1: the expression
  Expr* expr = nullptr;
  bool descending = false, nulls_first = true;
  Collation collation = Collation::Binary;
};

struct ConstraintTerm {
  Expr* expr = nullptr;
  uint64_t needs = 0;            // the items (by their place in FROM) that have to be read first
  int32_t on_item = -1;          // a condition of the ON of this outer join; -1: of WHERE or of an inner join
  bool used = false;             // an index sees to it
};

enum class Path : uint8_t {
  Scan,        // all rows of the table in the order of its tree
  Rowid,       // the row (or rows, for IN) with a rowid, or a range of them
  Index,       // an index: some first columns equal, then maybe a range of the next one
  Stream,      // a subquery, whose rows are used as they come
  Rows,        // a subquery whose rows are kept
  Hash,        // rows found by the hash of some values: a subquery's, or a table's that has no fitting index
  Recursive,   // the rows that the recursive part of a CTE works on
  Function,    // json_each() and the like
};

struct KeyPart {
  Expr* value = nullptr;         // the value to look for; nullptr with `in`
  Expr* in = nullptr;            // or an IN: each of its values in turn
  Expr* own = nullptr;           // (Hash) what is compared with it on this table's side
  Affinity affinity = Affinity::None;   // what the value is turned into first
  Collation collation = Collation::Binary;
  bool matches_null = false;     // IS
};

struct Level {
  SourceItem* item = nullptr;
  uint32_t place = 0;            // in FROM
  Path path = Path::Scan;
  const Index* index = nullptr;
  bool covering = false;         // the index has all that is needed
  bool backwards = false;
  Vec<KeyPart> equal;
  Expr* low = nullptr;
  Expr* high = nullptr;
  bool low_inclusive = false, high_inclusive = false;
  Affinity low_affinity = Affinity::None, high_affinity = Affinity::None;
  Vec<Expr*> match;              // ON of an outer join: a row that does not fit is no match
  Vec<Expr*> filter;             // checked once the row is there
  bool left = false, right = false;   // keeps rows without a match from the left, from the right
  bool last_key_nulls = false;   // (a range with only an upper end starts behind the NULLs)
};

struct SelectPlan {
  uint32_t id = 0;               // its place in the state of the running statement
  bool correlated = false;       // it looks at rows outside of itself
  bool resolved = false;
  // --- of one SELECT
  Vec<Expr*> first;              // conditions that do not depend on any row
  Vec<Level> levels;
  bool aggregate = false;
  Vec<Expr*> aggregates;         // the calls; their values are the first columns of group_cursor
  int32_t group_cursor = -1;
  Vec<Expr*> group_columns;   // the columns behind them, taken from one row of the group
  Vec<Collation> group_collations;
  Vec<Expr*> windows;
  int32_t window_cursor = -1;
  Vec<Expr*> window_columns;
  Vec<OrderKey> order;
  bool in_order = false;         // the loops give the rows in the order that is wanted
  bool count_only = false;       // count(*) of one whole table
  int32_t extreme = 0;           // only min() (1) or max() (2) of what the first level's order begins with: the first row will do
  // --- of a compound: its parts from left to right, with the compound's own order in `order` of the last one
  Vec<Select*> parts;
  bool compound = false;
  // --- of the body of a recursive CTE
  uint32_t first_recursive = 0;  // the part where the recursion begins; 0: there is none
  uint32_t uses = 1;             // how many items read the rows
  bool planned = false;
};

// What a resolved statement needs when it runs.
struct Program {
  uint32_t cursors = 0;
  uint32_t selects = 0;
  Vec<SourceItem*> items;        // by cursor (nullptr for those that are not in a FROM)
};

}  // namespace database::sqlite
