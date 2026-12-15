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

#include "Spreadsheet/Workbook.hpp"

#include "Spreadsheet/Formula.hpp"
#include "Utility/Move.hpp"

namespace spreadsheet {

namespace {
// The length of UTF-8 text in UTF-16 units, as Excel counts it.
uint64_t units_of(StringView text) {
  uint64_t n = 0;
  for (const char c : text) n += (static_cast<uint8_t>(c) & 0xC0) != 0x80 ? (static_cast<uint8_t>(c) >= 0xF0 ? 2 : 1) : 0;
  return n;
}
bool is_allowed_in_name(char c) { return c != '[' && c != ']' && c != ':' && c != '*' && c != '?' && c != '/' && c != '\\' && static_cast<uint8_t>(c) >= 0x20; }
bool is_allowed_name(StringView name) {
  bool ok = !name.empty() && units_of(name) <= Workbook::kMaxSheetName && name[0] != '\'' && name[name.size() - 1] != '\'';
  for (const char c : name) ok = ok && is_allowed_in_name(c);
  return ok;
}
}  // namespace

Sheet* Workbook::add_sheet(StringView name) {
  if (sheets_.count() >= kMaxSheets) return nullptr;
  UniquePointer<Named> made = UniquePointer<Named>::make(allocator_, allocator_);
  if (!made) [[unlikely]] return nullptr;
  made->cells = UniquePointer<Sheet>::make(allocator_, allocator_, this);
  if (!made->cells || !made->name.assign(name)) [[unlikely]] return nullptr;
  for (uint64_t n = sheets_.count() + 1; made->name.empty() || find_sheet(made->name.view()); ++n) {   // (no two of one name)
    if (!made->name.assign(name.empty() ? StringView("Sheet") : name) || (!name.empty() && !made->name.push_back('_')) || !made->name.append_uint(n)) [[unlikely]] return nullptr;
  }
  Sheet* sheet = made->cells.get();
  return sheets_.push_back(util::move(made)) ? sheet : nullptr;
}

Sheet* Workbook::find_sheet(StringView name, uint32_t* index) {
  for (uint32_t i = 0; i < sheets_.count(); ++i) {
    if (!sheets_[i]->name.view().equals_ignore_case(name)) continue;
    if (index) *index = i;
    return sheets_[i]->cells.get();
  }
  return nullptr;
}

void Workbook::clear() {
  sheets_.clear();
  formats_.clear();
  names_.clear();
  active_ = 0;
  ++clock_.now;
}

bool Workbook::modified() const {
  for (const UniquePointer<Named>& s : sheets_.view())
    if (s->cells->modified()) return true;
  return false;
}

void Workbook::mark_saved() {
  for (const UniquePointer<Named>& s : sheets_.view()) s->cells->mark_saved();
}

uint16_t Workbook::add_format(StringView code) {
  if (code.empty() || code.equals_ignore_case("General")) return 0;
  for (uint64_t i = 0; i < formats_.count(); ++i)
    if (formats_[i].view().equals(code)) return static_cast<uint16_t>(i + 1);
  String own(allocator_);
  if (formats_.count() >= kMaxFormats || !own.assign(code) || !formats_.push_back(util::move(own))) return 0;
  return static_cast<uint16_t>(formats_.count());
}

bool Workbook::add_name(StringView name, StringView meaning, int32_t sheet) {
  if (name.empty() || meaning.empty()) return true;
  Name n(allocator_);
  n.sheet = sheet;
  if (!n.name.assign(name) || !n.meaning.assign(meaning.starts_with('=') ? meaning.substr(1) : meaning)) [[unlikely]] return false;
  return names_.push_back(util::move(n));
}

class Workbook::Renamer final : public IFormulaNames {
 public:
  Renamer(Workbook& book, ArrayView<const String> old_names) : book_(book), old_(old_names) {}
  int32_t sheet = -1;

  bool replace_name(StringView name, String* out, bool* failed) override {
    // A name that comes with its sheet ("Sheet1!Rate", "'A b'!Rate").
    int32_t own = sheet;
    const uint64_t bang = name.rfind('!');
    if (bang != StringView::npos) {
      String unquoted(book_.allocator_);
      uint32_t index = 0;
      if (!append_unquoted_sheet(&unquoted, name.first(bang))) [[unlikely]] return *failed = true;
      if (book_.find_sheet(unquoted.view(), &index)) own = static_cast<int32_t>(index);
      name = name.substr(bang + 1);
    }
    const Name* found = nullptr;
    for (const Name& n : book_.names_.view())
      if (n.name.view().equals_ignore_case(name) && (n.sheet == own || (n.sheet < 0 && !found))) found = &n;
    if (!found) return false;
    // One piece stands alone, anything longer in brackets.
    uint64_t at = 0;
    (void)next_piece_of(found->meaning.view(), &at);
    const bool single = at == found->meaning.size();
    if ((!single && !out->push_back('(')) || !out->append(found->meaning.view()) || (!single && !out->push_back(')'))) [[unlikely]] *failed = true;
    return true;
  }
  bool replace_sheet(StringView written, String* out, bool* failed) override {
    if (old_.empty()) return false;
    String name(book_.allocator_);
    if (!append_unquoted_sheet(&name, written)) [[unlikely]] return *failed = true;
    for (uint32_t i = 0; i < old_.size(); ++i) {
      if (!old_[i].view().equals_ignore_case(name.view())) continue;
      if (!append_sheet_name(out, book_.sheet_name(i))) [[unlikely]] *failed = true;
      return true;
    }
    return false;
  }

 private:
  Workbook& book_;
  ArrayView<const String> old_;
};

bool Workbook::finish_loading() {
  if (sheets_.count() == 0 && !add_sheet(StringView())) [[unlikely]] return false;
  if (active_ >= sheets_.count()) active_ = 0;
  // Sheets with names Excel would not take: shorter, and without its forbidden characters.
  List<String> old(allocator_);
  bool renamed = false;
  for (const UniquePointer<Named>& s : sheets_.view()) {
    String copy(allocator_);
    if (!copy.assign(s->name.view()) || !old.push_back(util::move(copy))) [[unlikely]] return false;
    renamed = renamed || !is_allowed_name(s->name.view());
  }
  for (uint64_t i = 0; renamed && i < sheets_.count(); ++i) {
    if (is_allowed_name(sheets_[i]->name.view())) continue;
    String base(allocator_);
    for (const char c : sheets_[i]->name.view())
      if (!base.push_back(is_allowed_in_name(c) && c != '\'' ? c : '_')) [[unlikely]] return false;
    if (base.empty() && !base.assign("Sheet")) [[unlikely]] return false;
    while (units_of(base.view()) > kMaxSheetName - 5) {
      uint64_t end = base.size() - 1;
      while (end > 0 && (static_cast<uint8_t>(base[end]) & 0xC0) == 0x80) --end;
      base.truncate(end);
    }
    String fresh(allocator_);
    uint32_t index = 0;
    for (uint64_t n = 1;; ++n) {
      if (!fresh.assign(base.view()) || (n > 1 && (!fresh.push_back('_') || !fresh.append_uint(n)))) [[unlikely]] return false;
      if (!find_sheet(fresh.view(), &index) || index == i) break;
    }
    if (!sheets_[i]->name.assign(fresh.view())) [[unlikely]] return false;
  }

  if (renamed || names_.count() != 0) {
    Renamer renamer(*this, renamed ? old.view() : ArrayView<String>());
    // What the names mean may hold names itself: a few rounds settle that (names that lead back to themselves stay as they are).
    for (uint32_t round = 0; round < 4; ++round) {
      bool any = false;
      for (uint64_t i = 0; i < names_.count(); ++i) {
        String next(allocator_);
        bool changed = false;
        renamer.sheet = names_[i].sheet;
        if (!append_renamed(&next, names_[i].meaning.view(), renamer, &changed)) [[unlikely]] return false;
        if (changed && next.size() <= 4096) names_[i].meaning = util::move(next);
        any = any || changed;
      }
      if (!any || names_.count() == 0) break;
    }
    for (uint32_t i = 0; i < sheets_.count(); ++i) {
      Sheet& s = *sheets_[i]->cells;
      renamer.sheet = static_cast<int32_t>(i);
      for (uint32_t c = 0, r = 0; s.next_cell(&c, &r); ++c) {
        StringView formula;
        bool array = false, changed = false;
        CellRange range;
        if (s.array_at(c, r, &range) && !range.begins_at(c, r)) continue;
        if (!formula_of(s.text(c, r), &formula, &array)) continue;
        String next(allocator_);
        if (!append_renamed(&next, formula, renamer, &changed)) [[unlikely]] return false;
        if (changed && !s.replace_formula(c, r, next.view())) [[unlikely]] return false;
      }
    }
    names_.clear();
  }
  clock_.loaded = clock_.now;
  mark_saved();
  return true;
}

}  // namespace spreadsheet
