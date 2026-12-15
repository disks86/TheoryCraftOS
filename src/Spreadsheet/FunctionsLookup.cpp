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

// Finding things in areas and arrays, and references made while a formula runs.
#include "Spreadsheet/Functions.hpp"

namespace spreadsheet {

namespace {

constexpr uint64_t kNowhere = ~uint64_t{0};

// One row or one column of a value.
struct Line {
  FormulaEvaluator& e;
  const Value& value;
  bool down;              // a column
  uint32_t fixed = 0;     // which row or column it is
  uint64_t length() const { return down ? e.rows(value) : e.columns(value); }
  // From here on all are alike.
  uint64_t live() const { return down ? e.live_rows(value) : e.columns(value); }
  Scalar at(uint64_t i) const { return down ? e.at(value, fixed, static_cast<uint32_t>(i)) : e.at(value, static_cast<uint32_t>(i), fixed); }
};

// An empty cell that is looked for counts as 0.
Scalar wanted_of(const Scalar& s) { return s.is_empty() ? Scalar::of_number(0) : s; }

// The first element equal to `wanted` (the last one, going `backwards`), or kNowhere.
uint64_t find_equal(const Line& line, const Scalar& wanted, bool wildcards, bool backwards, bool blanks) {
  wildcards = wildcards && wanted.is_text() && has_wildcards(wanted.text());
  uint64_t steps = 0;
  auto fits = [&](const Scalar& s) {
    if (s.is_empty()) return blanks && wanted.is_empty();
    if (!wildcards) return FormulaEvaluator::same(s, wanted);
    return s.is_text() && fits_pattern(wanted.text(), s.text(), true, &steps);
  };
  const uint64_t length = line.length(), live = line.live() < length ? line.live() : length;
  if (backwards && live < length && fits(line.at(live))) return length - 1;
  uint64_t found = kNowhere;
  for (uint64_t k = 0; k < live && !line.e.stopped(); ++k) {   // (to the end while cells are waited for, so that all are asked for at once)
    const uint64_t i = backwards ? live - 1 - k : k;
    if (found == kNowhere && fits(line.at(i))) found = i;
    if (found != kNowhere && !line.e.waiting()) break;
  }
  line.e.spend(steps);
  if (found == kNowhere && !backwards && live < length && fits(line.at(live))) return live;
  return found;
}

// In a line in ascending order: the last element that is not more than `wanted`. Elements of another kind (headings, errors, empty cells) are passed over.
uint64_t find_sorted(const Line& line, const Scalar& wanted) {
  const uint64_t length = line.length(), live = line.live();
  uint64_t low = 0, high = live < length ? live + 1 : length, found = kNowhere;
  while (low < high && !line.e.waiting() && !line.e.stopped()) {
    const uint64_t middle = (low + high) / 2;
    uint64_t probe = middle;
    Scalar s = line.at(probe);
    while (s.kind() != wanted.kind() && ++probe < high && !line.e.waiting() && !line.e.stopped()) s = line.at(probe);
    if (probe >= high) {
      high = middle;
    } else if (FormulaEvaluator::compare(s, wanted) <= 0) {
      found = probe;
      low = probe + 1;
    } else {
      high = middle;
    }
  }
  return found == live && live < length ? length - 1 : found;
}

// XLOOKUP and XMATCH: exact (0), or the next smaller (-1) or larger (1) one, or with wildcards (2).
uint64_t find_nearest(const Line& line, const Scalar& wanted, int64_t mode, bool backwards) {
  const uint64_t exact = find_equal(line, wanted, mode == 2, backwards, true);
  if (exact != kNowhere || mode == 0 || mode == 2) return exact;
  uint64_t found = kNowhere;
  Scalar best;
  const uint64_t length = line.length(), live = line.live() < length ? line.live() + 1 : length;
  for (uint64_t k = 0; k < live && !line.e.stopped(); ++k) {
    const uint64_t i = backwards ? live - 1 - k : k;
    const Scalar s = line.at(i);
    if (s.kind() != wanted.kind() || FormulaEvaluator::compare(s, wanted) != (mode < 0 ? -1 : 1)) continue;
    if (found != kNowhere && FormulaEvaluator::compare(s, best) != (mode < 0 ? 1 : -1)) continue;
    found = i;
    best = s;
  }
  return found;
}

// Part of a value: of an area an area, so that the result can be used as a reference.
Value part_of(FormulaEvaluator& e, const Value& value, uint32_t c0, uint32_t r0, uint32_t columns, uint32_t rows) {
  if (value.is_areas()) {
    const Area& a = value.areas[0];
    return e.area({a.sheet, a.c0 + c0, a.r0 + r0, a.c0 + c0 + columns - 1, a.r0 + r0 + rows - 1});
  }
  if (columns == 1 && rows == 1) return e.at(value, c0, r0);
  const uint32_t live = e.live_rows(value), stored = live <= r0 ? 1 : live - r0 < rows ? live - r0 : rows;
  Matrix* made = e.matrix(columns, rows, stored);
  if (!made) [[unlikely]] return e.no_room();
  for (uint32_t r = 0; r < stored + (stored < rows); ++r)
    for (uint32_t c = 0; c < columns; ++c) made->at(c, r) = e.at(value, c0 + c, r0 + r);
  return e.array(made);
}

bool is_union(const Value& v) { return v.is_areas() && v.areas.size() != 1; }

}  // namespace

// VLOOKUP (0), HLOOKUP (1).
Value fn_vlookup(Arguments& a) {
  const bool down = a.variant == 0;
  const Value& table = a[1];
  if (table.is_error()) return table;
  const int64_t which = a.whole(2);
  const bool near = a.truth(3, true);
  if (a.failed()) return a.failure();
  if (which < 1 || is_union(table)) return a.e.error(ErrorKind::Value);
  if (which > (down ? a.e.columns(table) : a.e.rows(table))) return a.e.error(ErrorKind::Reference);
  const Line line{a.e, table, down};
  const Scalar wanted = wanted_of(a[0].one);
  const uint64_t found = near ? find_sorted(line, wanted) : find_equal(line, wanted, true, false, false);
  if (found == kNowhere) return a.e.error(ErrorKind::NotAvailable);
  const uint32_t at = static_cast<uint32_t>(found), other = static_cast<uint32_t>(which - 1);
  return down ? a.e.at(table, other, at) : a.e.at(table, at, other);
}

Value fn_lookup(Arguments& a) {
  const Value& table = a[1];
  if (table.is_error()) return table;
  if (is_union(table) || (a.given(2) && is_union(a[2]))) return a.e.error(ErrorKind::Value);
  const uint32_t columns = a.e.columns(table), rows = a.e.rows(table);
  // It looks along the longer side; without a third argument the result is from the other end of the table.
  const Line line{a.e, table, rows >= columns};
  if (a.given(2) && columns > 1 && rows > 1) return a.e.error(ErrorKind::NotAvailable);
  const uint64_t found = find_sorted(line, wanted_of(a[0].one));
  if (found == kNowhere) return a.e.error(ErrorKind::NotAvailable);
  const uint32_t at = static_cast<uint32_t>(found);
  if (!a.given(2)) return line.down ? a.e.at(table, columns - 1, at) : a.e.at(table, at, rows - 1);
  if (a[2].is_error()) return a[2];
  const uint32_t width = a.e.columns(a[2]), height = a.e.rows(a[2]);
  if (width > 1 && height > 1) return a.e.error(ErrorKind::NotAvailable);
  if (a[2].is_areas()) {   // (the result may be beside a longer list: it goes on in the cells after the area)
    Area b = a[2].areas[0];
    (width > 1 ? b.c0 : b.r0) += at;
    if (b.c0 >= kColumns || b.r0 >= kRows) return a.e.error(ErrorKind::NotAvailable);
    return a.e.read(b, 0, 0);
  }
  if (at >= (width > 1 ? width : height)) return a.e.error(ErrorKind::NotAvailable);
  return width > 1 ? a.e.at(a[2], at, 0) : a.e.at(a[2], 0, at);
}

namespace {
// The modes XLOOKUP and XMATCH share. False if the arguments make no sense.
bool find_x(Arguments& a, uint32_t first_mode, uint64_t* found, bool* down) {
  const Value& list = a[1];
  const int64_t match = a.whole(first_mode), search = a.whole(first_mode + 1, 1);
  if (a.failed()) return false;
  const uint32_t columns = a.e.columns(list), rows = a.e.rows(list);
  if (is_union(list) || (columns > 1 && rows > 1) || match < -1 || match > 2 || search < -2 || search > 2 || search == 0) {
    a.fail(ErrorKind::Value);
    return false;
  }
  *down = columns == 1;
  *found = find_nearest(Line{a.e, list, *down}, a[0].one, match, search < 0);   // (a list in order is searched from end to end too: the result is the same)
  return true;
}
}  // namespace

Value fn_xlookup(Arguments& a) {
  if (a[1].is_error()) return a[1];
  if (a[2].is_error()) return a[2];
  uint64_t found = kNowhere;
  bool down = false;
  if (!find_x(a, 4, &found, &down)) return a.failure();
  const Value& results = a[2];
  const uint32_t columns = a.e.columns(results), rows = a.e.rows(results);
  const uint32_t length = down ? a.e.rows(a[1]) : a.e.columns(a[1]);
  const bool along = length == 1 ? rows == 1 || columns != 1 : down;   // (one value alone: the results are a row or a column)
  if (is_union(results) || (along ? rows : columns) != length) return a.e.error(ErrorKind::Value);
  if (found == kNowhere) return a.given(3) ? a.e.evaluate(a.nodes[3]) : Value(a.e.error(ErrorKind::NotAvailable));
  const uint32_t at = static_cast<uint32_t>(found);
  return along ? part_of(a.e, results, 0, at, columns, 1) : part_of(a.e, results, at, 0, 1, rows);
}

Value fn_xmatch(Arguments& a) {
  if (a[1].is_error()) return a[1];
  uint64_t found = kNowhere;
  bool down = false;
  if (!find_x(a, 2, &found, &down)) return a.failure();
  return found == kNowhere ? a.e.error(ErrorKind::NotAvailable) : a.e.number(static_cast<double>(found + 1));
}

Value fn_match(Arguments& a) {
  const Value& list = a[1];
  if (list.is_error()) return list;
  const double mode = a.number(2, 1);
  if (a.failed()) return a.failure();
  const uint32_t columns = a.e.columns(list), rows = a.e.rows(list);
  if (is_union(list) || (columns > 1 && rows > 1)) return a.e.error(ErrorKind::NotAvailable);
  const Line line{a.e, list, columns == 1};
  const Scalar wanted = wanted_of(a[0].one);
  uint64_t found = kNowhere;
  if (mode == 0) {
    found = find_equal(line, wanted, true, false, false);
  } else if (mode > 0) {
    found = find_sorted(line, wanted);
  } else {   // the list is in descending order: the last one that is not less, or the first that is equal
    const uint64_t length = line.length(), live = line.live() < length ? line.live() + 1 : length;
    for (uint64_t i = 0; i < live && !a.e.stopped(); ++i) {
      const Scalar s = line.at(i);
      if (s.kind() != wanted.kind()) continue;
      const int order = FormulaEvaluator::compare(s, wanted);
      if (order >= 0) found = i;
      if (order <= 0) break;
    }
  }
  return found == kNowhere ? a.e.error(ErrorKind::NotAvailable) : a.e.number(static_cast<double>(found + 1));
}

Value fn_index(Arguments& a) {
  if (a[0].is_error()) return a[0];
  int64_t row = a.whole(1), column = a.whole(2);
  const int64_t which = a.whole(3, 1);
  if (a.failed()) return a.failure();
  if (row < 0 || column < 0 || which < 1) return a.e.error(ErrorKind::Value);
  Value from = a[0];
  if (which > (from.is_areas() ? static_cast<int64_t>(from.areas.size()) : 1)) return a.e.error(ErrorKind::Reference);
  if (from.is_areas()) from.areas = from.areas.subview(static_cast<uint64_t>(which - 1), 1);
  const uint32_t columns = a.e.columns(from), rows = a.e.rows(from);
  if (a.count() == 2 && rows == 1) {   // in a single row one index is enough
    column = row;
    row = rows == 1 && columns > 1 ? 1 : row;
    if (columns == 1) column = 1;
  }
  if (row > rows || column > columns) return a.e.error(ErrorKind::Reference);
  // 0 is all of them.
  return part_of(a.e, from, column == 0 ? 0 : static_cast<uint32_t>(column - 1), row == 0 ? 0 : static_cast<uint32_t>(row - 1), column == 0 ? columns : 1, row == 0 ? rows : 1);
}

Value fn_offset(Arguments& a) {
  if (a[0].is_error()) return a[0];
  if (!a[0].is_areas() || is_union(a[0])) return a.e.error(ErrorKind::Value);
  const Area& from = a[0].areas[0];
  const int64_t down = a.whole(1), right = a.whole(2);
  const int64_t height = a.given(3) ? a.whole(3) : from.rows(), width = a.given(4) ? a.whole(4) : from.columns();
  if (a.failed()) return a.failure();
  int64_t r0 = from.r0 + down, c0 = from.c0 + right;
  if (height == 0 || width == 0) return a.e.error(ErrorKind::Reference);
  int64_t r1 = r0 + (height > 0 ? height - 1 : height + 1), c1 = c0 + (width > 0 ? width - 1 : width + 1);   // (a negative size goes up or to the left)
  if (r1 < r0) { const int64_t r = r0; r0 = r1; r1 = r; }
  if (c1 < c0) { const int64_t c = c0; c0 = c1; c1 = c; }
  if (r0 < 0 || c0 < 0 || r1 >= kRows || c1 >= kColumns) return a.e.error(ErrorKind::Reference);
  return a.e.area({from.sheet, static_cast<uint32_t>(c0), static_cast<uint32_t>(r0), static_cast<uint32_t>(c1), static_cast<uint32_t>(r1)});
}

Value fn_indirect(Arguments& a) {
  StringView written = a.text(0).trimmed();
  const bool letters = a.truth(1, true);
  if (a.failed()) return a.failure();
  String converted(a.e.allocator());
  if (!letters) {
    if (!append_from_r1c1(&converted, written, a.e.column(), a.e.row())) [[unlikely]] {
      a.e.memory().set_failed();
      return a.e.no_room();
    }
    written = converted.view();
  }
  uint64_t at = 0;
  Reference ref;
  if (!read_reference(written, &at, &ref) || at != written.size()) {
    // A name may stand for cells; names are replaced when a file is read, so those in a text are not known any more.
    bool name = !written.empty() && !is_digit(written[0]);
    for (const char c : written) name = name && is_name_char(c);
    return name ? a.e.not_known(ErrorKind::Reference, true) : a.e.error(ErrorKind::Reference);
  }
  ref.normalize();
  Sheet* sheet = a.e.sheet_of(ref.sheet);
  if (!sheet) return a.e.error(ErrorKind::Reference);
  return a.e.area({sheet, ref.c0, ref.r0, ref.c1, ref.r1});
}

Value fn_address(Arguments& a) {
  const int64_t row = a.whole(0), column = a.whole(1), fixed = a.given(2) ? a.whole(2) : 1;
  const bool letters = !a.given(3) || a.truth(3);
  const StringView sheet = a.text(4);
  if (a.failed()) return a.failure();
  if (row < 1 || row > kRows || column < 1 || column > kColumns || fixed < 1 || fixed > 4) return a.e.error(ErrorKind::Value);
  const bool row_fixed = fixed <= 2, column_fixed = fixed == 1 || fixed == 3;
  String out(a.e.allocator());
  bool ok = !a.given(4) || ((sheet.empty() || append_sheet_name(&out, sheet)) && out.push_back('!'));
  if (letters) {
    Reference ref;
    ref.c0 = ref.c1 = static_cast<uint32_t>(column - 1);
    ref.r0 = ref.r1 = static_cast<uint32_t>(row - 1);
    ref.c0_fixed = column_fixed;
    ref.r0_fixed = row_fixed;
    ok = ok && append_reference(&out, ref);
  } else {
    auto part = [&](char letter, int64_t value, bool is_fixed) { return out.push_back(letter) && (is_fixed || out.push_back('[')) && out.append_int(value) && (is_fixed || out.push_back(']')); };
    ok = ok && part('R', row, row_fixed) && part('C', column, column_fixed);
  }
  if (!ok) [[unlikely]] a.e.memory().set_failed();
  return a.e.text(out.view());
}

// ROW (0), COLUMN (1).
Value fn_row_column(Arguments& a) {
  const bool column = a.variant == 1;
  uint32_t from = (column ? a.e.column() : a.e.row()) + 1, count = column ? a.e.filled_columns() : a.e.filled_rows();   // (of the cells the formula is in)
  if (a.given(0)) {
    if (a[0].is_error()) return a[0];
    if (!a[0].is_areas() || is_union(a[0])) return a.e.error(ErrorKind::Value);
    const Area& area = a[0].areas[0];
    from = (column ? area.c0 : area.r0) + 1;
    count = a.e.array_mode() ? (column ? area.columns() : area.rows()) : 1;
  }
  if (count == 1) return a.e.number(from);
  Matrix* made = a.e.matrix(column ? count : 1, column ? 1 : count);
  if (!made) [[unlikely]] return a.e.no_room();
  for (uint32_t i = 0; i < count; ++i) made->cells[i] = a.e.number(static_cast<double>(from) + i);
  return a.e.array(made);
}

// ROWS (0), COLUMNS (1).
Value fn_rows_columns(Arguments& a) {
  if (a[0].is_error()) return a[0];
  if (is_union(a[0])) return a.e.error(ErrorKind::Reference);
  return a.e.number(a.variant == 1 ? a.e.columns(a[0]) : a.e.rows(a[0]));
}

Value fn_areas(Arguments& a) {
  if (a[0].is_error()) return a[0];
  return a[0].is_areas() ? a.e.number(static_cast<double>(a[0].areas.size())) : a.e.error(ErrorKind::Value);
}

Value fn_transpose(Arguments& a) {
  if (a[0].is_error()) return a[0];
  if (is_union(a[0])) return a.e.error(ErrorKind::Value);
  const uint32_t columns = a.e.columns(a[0]), rows = a.e.rows(a[0]);
  Matrix* made = a.e.matrix(rows, columns);
  if (!made) [[unlikely]] return a.e.no_room();
  for (uint32_t r = 0; r < rows && !a.e.stopped(); ++r)
    for (uint32_t c = 0; c < columns; ++c) made->at(r, c) = a.e.at(a[0], c, r);
  return a.e.array(made);
}

}  // namespace spreadsheet
