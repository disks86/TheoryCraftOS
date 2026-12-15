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

// PRAGMA integrity_check: every page is in one place, the trees are in order, and indexes and tables agree.
#include "Database/Sqlite/Define.hpp"

namespace database::sqlite {

bool Checker::use_page(uint32_t page, uint32_t root, const char* what) {
  if (page == 0 || page > db_.pager.page_count()) {
    (void)say("Tree ", root, ": invalid page number ", page);
    return false;
  }
  if (pages_.contains(page)) {
    (void)say("Tree ", root, ": ", what, "2nd reference to page ", page);
    return false;
  }
  return pages_.add(page);
}

void Checker::check_map(uint32_t page, uint8_t type, uint32_t parent, uint32_t root) {
  if (!vacuum_) return;
  uint8_t have;
  uint32_t from;
  if (!db_.tree.read_map(page, &have, &from)) {
    fault_.clear();
    (void)say("Tree ", root, ": Failed to read ptrmap key=", page);
    return;
  }
  if (have != type || from != parent)
    (void)say("Tree ", root, ": Bad ptr map entry key=", page, " expected=(", static_cast<uint32_t>(type), ",", parent, ") got=(", static_cast<uint32_t>(have), ",", from, ")");
}

// `low`: the last rowid in front of this subtree; `high`: no rowid may be above it.
bool Checker::check_tree(uint32_t root, uint32_t page, bool table, uint32_t depth, int64_t* low, int64_t* high, uint32_t* leaf_depth) {
  if (full()) return true;
  if (depth >= kMaxDepth || !engine_.stack().enough()) {
    (void)say("Tree ", root, " page ", page, ": the tree is too deep");
    return true;
  }
  if (!use_page(page, root, "")) return fault_.any() ? false : true;
  PageRef ref;
  Node node;
  if (!db_.pager.get(page, &ref) || !db_.tree.load_node(ref, &node)) {
    if (primary_code(fault_.code_or_memory()) != Code::Corrupt) return false;
    fault_.clear();
    (void)say("Tree ", root, " page ", page, ": btreeInitPage() returns error code 11");
    return true;
  }
  if (node.table != table) {
    (void)say("Tree ", root, " page ", page, ": btreeInitPage() returns error code 11");
    return true;
  }
  // What each byte of the page is used for, so that nothing lies on top of something else.
  const uint32_t usable = db_.pager.usable_size();
  List<uint8_t> used(allocator_);
  if (!used.resize(usable)) [[unlikely]] return false;
  const auto take = [&](uint32_t from, uint32_t size) {
    bool clash = from > usable || size > usable - from;
    for (uint32_t i = from; !clash && i < from + size; ++i) {
      clash = used[i] != 0;
      used[i] = 1;
    }
    if (clash) (void)say("Tree ", root, " page ", page, ": Multiple uses for byte ", from, " of page ", page);
    return !clash;
  };
  if (!take(0, node.pointers() + 2 * node.cells)) return true;
  int64_t last = *low;
  for (uint32_t i = 0; i < node.cells && !full(); ++i) {
    Cell cell;
    if (!db_.tree.load_cell(ref, node, i, &cell)) {
      if (primary_code(fault_.code_or_memory()) != Code::Corrupt) return false;
      fault_.clear();
      (void)say("Tree ", root, " page ", page, " cell ", i, ": the cell is out of range");
      continue;
    }
    (void)take(cell.start, cell.size < 4 ? 4 : cell.size);   // (never less than a free block needs)
    if (cell.child) {
      check_map(cell.child, 5, page, root);
      if (!check_tree(root, cell.child, table, depth + 1, &last, high, leaf_depth)) return false;
    }
    if (table) {
      if (node.leaf ? cell.rowid <= last && !(last == INT64_MIN && i == 0) : cell.rowid < last) (void)say("Tree ", root, " page ", page, " cell ", i, ": Rowid ", cell.rowid, " out of order");
      last = cell.rowid;
    }
    if (cell.overflow) {
      uint64_t left = cell.payload - cell.local;
      uint32_t at = cell.overflow, before = page;
      uint8_t type = 3;
      while (at && left && !full()) {
        check_map(at, type, before, root);
        if (!use_page(at, root, "")) {
          if (fault_.any()) return false;
          break;
        }
        PageRef over;
        if (!db_.pager.get(at, &over)) return false;
        const uint64_t here = usable - 4;
        left -= left < here ? left : here;
        before = at;
        type = 4;
        at = get32(over.data(), 0);
      }
      if (!full() && (left || at)) (void)say("Tree ", root, " page ", page, " cell ", i, ": overflow list length is wrong");
    }
  }
  if (node.right_child) {
    check_map(node.right_child, 5, page, root);
    if (!check_tree(root, node.right_child, table, depth + 1, &last, high, leaf_depth)) return false;
  }
  *low = last;
  if (node.leaf) {
    if (*leaf_depth && *leaf_depth != depth + 1) (void)say("Tree ", root, " page ", page, ": Child page depth differs");
    *leaf_depth = depth + 1;
  }
  // The free space: blocks in a list, and the bytes that are too few for one.
  const ConstByteView bytes = ref.data();
  uint32_t free = 0;
  for (uint32_t at = get16(bytes, node.header + 1), rounds = 0; at; ++rounds) {
    if (at + 4 > usable || rounds > usable / 4) {
      (void)say("Tree ", root, " page ", page, ": the list of free blocks is broken");
      break;
    }
    const uint32_t size = get16(bytes, at + 2);
    if (!take(at, size)) break;
    free = get16(bytes, at);
    if (free && free <= at) {
      (void)say("Tree ", root, " page ", page, ": the list of free blocks is broken");
      break;
    }
    at = free;
  }
  const uint32_t content = get16(bytes, node.header + 5) ? get16(bytes, node.header + 5) : 65536;
  uint32_t gaps = 0;
  for (uint32_t i = content; i < usable; ++i) gaps += used[i] == 0;
  if (!full() && gaps != bytes[node.header + 7]) (void)say("Tree ", root, " page ", page, ": Fragmentation of ", gaps, " bytes reported as ", static_cast<uint32_t>(bytes[node.header + 7]), " on page ", page);
  return true;
}

bool Checker::check_free_list() {
  uint32_t trunk, count, seen = 0;
  if (!db_.tree.get_meta(Meta::FreeTrunk, &trunk) || !db_.tree.get_meta(Meta::FreeCount, &count)) return false;
  while (trunk && !full()) {
    check_map(trunk, 2, 0, 0);
    if (!use_page(trunk, 0, "")) {
      if (fault_.any()) return false;
      break;
    }
    ++seen;
    PageRef ref;
    if (!db_.pager.get(trunk, &ref)) return false;
    const uint32_t leaves = get32(ref.data(), 4);
    if (leaves > db_.pager.usable_size() / 4 - 2) {
      (void)say("Freelist: freelist leaf count too big on page ", trunk);
      break;
    }
    for (uint32_t i = 0; i < leaves && !full(); ++i) {
      const uint32_t leaf = get32(ref.data(), 8 + 4 * uint64_t{i});
      check_map(leaf, 2, 0, 0);
      if (use_page(leaf, 0, "")) ++seen;
      else if (fault_.any()) return false;
    }
    trunk = get32(ref.data(), 0);
  }
  if (!full() && seen != count) (void)say("Freelist: size is ", seen, " but should be ", count);
  return true;
}

bool Checker::check_rows(Changer& changer, const Table& t, bool quick) {
  if (t.without_rowid && !t.primary) return true;
  KeyInfo key;
  if (t.without_rowid) key = t.primary->key_info(db_.tree.encoding());
  Cursor cursor(db_.tree);
  cursor.open(t.root, t.without_rowid ? &key : nullptr);
  if (!cursor.first()) return false;
  RowImage row(allocator_);
  List<Value> values(allocator_);
  List<uint64_t> entries(allocator_);
  List<UniquePointer<Cursor>> cursors(allocator_);
  List<KeyInfo> keys(allocator_);
  if (!entries.resize(t.indexes.count()) || !keys.resize(t.indexes.count())) [[unlikely]] return false;
  for (uint32_t i = 0; i < t.indexes.count(); ++i) {
    keys[i] = t.indexes[i]->key_info(db_.tree.encoding());
    UniquePointer<Cursor> c = UniquePointer<Cursor>::make(allocator_, db_.tree);
    if (!c) [[unlikely]] return false;
    c->open(t.indexes[i]->root, &keys[i]);
    if (!cursors.push_back(util::move(c))) [[unlikely]] return false;
  }
  Program program;
  Arena arena(allocator_);
  Frame frame(engine_, arena, program);
  List<Value> before(allocator_);
  for (uint64_t number = 1; cursor.valid() && !full(); ++number) {
    if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
    if (!changer.read_row(t, cursor, &row)) return false;
    if (t.without_rowid) {
      bool sorted = before.count() == 0;
      for (uint32_t k = 0; k < t.primary->key_columns && !sorted; ++k) {
        const int c = compare_values(before[k], row.values[static_cast<uint64_t>(t.primary->columns[k].column)], t.primary->columns[k].collation, engine_.encoding());
        if (c == 0) continue;
        sorted = (c < 0) != t.primary->columns[k].descending;
        if (!sorted) break;
        break;
      }
      if (!sorted && !say("row not in PRIMARY KEY order for ", t.name)) return true;
      if (!before.resize(t.primary->key_columns)) [[unlikely]] return false;
      for (uint32_t k = 0; k < t.primary->key_columns; ++k) before[k] = row.values[static_cast<uint64_t>(t.primary->columns[k].column)];
    }
    for (uint32_t c = 0; c < t.columns.count(); ++c) {
      const Column& column = t.columns[c];
      const Value& v = row.values[c];
      if (static_cast<int32_t>(c) == t.rowid_column) continue;
      if (v.is_null()) {
        if (column.not_null && !say("NULL value in ", t.name, ".", column.name)) return true;
        continue;
      }
      if (t.strict) {
        bool fits = true;
        const char* name = "";
        switch (column.strict) {
          case Column::Strict::Int: fits = v.type() == ValueType::Integer; name = "INT"; break;
          case Column::Strict::Integer: fits = v.type() == ValueType::Integer; name = "INTEGER"; break;
          case Column::Strict::Real: fits = v.is_number(); name = "REAL"; break;
          case Column::Strict::Text: fits = v.is_text(); name = "TEXT"; break;
          case Column::Strict::Blob: fits = v.is_blob(); name = "BLOB"; break;
          default: break;
        }
        if (!fits && !say("non-", name, " value in ", t.name, ".", column.name)) return true;
      } else if (column.affinity == Affinity::Text && v.is_number()) {
        if (!say("NUMERIC value in ", t.name, ".", column.name)) return true;
      } else if (is_numeric(column.affinity) && v.is_text()) {
        Value n = v;
        apply_comparison_numeric(&n);
        if (!n.is_text() && !say("TEXT value in ", t.name, ".", column.name)) return true;
      }
    }
    if (!engine_.settings().ignore_checks) {
      bool fits = true;
      frame.self = &row.source;
      for (const Check& check : t.checks) {
        Value v;
        if (!frame.eval(check.expr, &v)) return false;
        fits = fits && value_truth(v, true);
      }
      if (!fits && !say("CHECK constraint failed in ", t.name)) return true;
    }
    for (uint32_t i = 0; i < t.indexes.count() && !quick; ++i) {
      const Index& index = *t.indexes[i];
      if (index.primary_tree || !index.unknown_collation.empty()) continue;
      bool included;
      if (!changer.entry_values(index, row, &values, &included)) return false;
      if (!included) continue;
      ++entries[i];
      Cursor& at = *cursors[i];
      int c = 1;
      if (!at.seek_key(values.view()) || (at.valid() && !at.compare(values.view(), &c))) return false;
      if (c != 0) {
        if (!say("row ", number, " missing from index ", index.name)) return true;
        continue;
      }
      bool null = false;
      for (uint32_t k = 0; k < index.key_columns; ++k) null |= values[k].is_null();
      if (!index.unique || null) continue;
      if (!at.next()) return false;
      c = 1;
      if (at.valid() && !at.compare(ArrayView<const Value>(values.view().data(), index.key_columns), &c)) return false;
      if (c == 0 && !say("non-unique entry in index ", index.name)) return true;
    }
    if (!cursor.next()) return false;
  }
  for (uint32_t i = 0; i < t.indexes.count() && !quick && !full(); ++i) {
    const Index& index = *t.indexes[i];
    if (index.primary_tree || !index.unknown_collation.empty()) continue;
    uint64_t have;
    if (!db_.tree.count_entries(index.root, &have)) return false;
    if (have != entries[i] && !say("wrong # of entries in index ", index.name)) return true;
  }
  return true;
}

bool Checker::run(Changer& changer, const Table* only, bool quick) {
  if (db_.pager.page_count() == 0) return true;
  if (!db_.tree.auto_vacuum(&vacuum_)) return false;
  const auto tree = [&](uint32_t root, bool table) {
    int64_t low = INT64_MIN, high = INT64_MAX;
    uint32_t leaf = 0;
    if (vacuum_ && root > 1) check_map(root, 1, 0, root);
    return check_tree(root, root, table, 0, &low, &high, &leaf);
  };
  if (!only && !check_free_list()) return false;
  for (const Table* t : db_.schema.tables) {
    if (t->view || t->virtual_table || (only && !same_name(t->name, only->name))) continue;
    if (!tree(t->root, !t->without_rowid)) return false;
    for (const Index* i : t->indexes)
      if (!i->primary_tree && !tree(i->root, false)) return false;
  }
  if (!only) {
    for (uint32_t p = 1; p <= db_.pager.page_count() && !full(); ++p) {
      const bool map = vacuum_ && db_.tree.is_map_page(p);
      if (p == db_.pager.lock_page()) continue;
      if (map && pages_.contains(p)) (void)say("Page ", p, ": pointer map referenced");
      else if (!map && !pages_.contains(p)) (void)say("Page ", p, ": never used");
    }
  }
  if (messages_.count()) return true;   // (trees that are broken cannot be walked)
  for (const Table* t : db_.schema.tables) {
    if (t->view || t->virtual_table || t->builtin != Builtin::None || (only && !same_name(t->name, only->name))) continue;
    if (!check_rows(changer, only ? *only : *t, quick)) {
      if (primary_code(fault_.code_or_memory()) != Code::Corrupt) return false;
      fault_.clear();
      if (!say("unable to read the rows of ", t->name)) return true;
    }
  }
  return true;
}

}  // namespace database::sqlite
