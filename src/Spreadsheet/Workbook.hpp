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

// A workbook: the sheets of one document, their names, and the number formats their cells use.
#pragma once
#include "ObjectContainer/List.hpp"
#include "Spreadsheet/Sheet.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace spreadsheet {

class Workbook {
 public:
  static constexpr uint32_t kMaxSheets = 1024;
  static constexpr uint32_t kMaxFormats = 4096;
  static constexpr uint64_t kMaxSheetName = 31;   // characters, as in Excel

  explicit Workbook(allocators::IAllocator& allocator) : allocator_(allocator), sheets_(allocator), formats_(allocator), names_(allocator) {}

  allocators::IAllocator& allocator() const { return allocator_; }

  uint32_t sheet_count() const { return static_cast<uint32_t>(sheets_.count()); }
  Sheet& sheet(uint32_t index) { return *sheets_[index]->cells; }
  const Sheet& sheet(uint32_t index) const { return *sheets_[index]->cells; }
  StringView sheet_name(uint32_t index) const { return sheets_[index]->name.view(); }
  // Adds an empty sheet after the others ("" names it "Sheet1", "Sheet2" ...). nullptr if there are too many or memory ran out.
  Sheet* add_sheet(StringView name);
  // The sheet of that name (letters compare without regard to case), or nullptr.
  Sheet* find_sheet(StringView name, uint32_t* index = nullptr);
  // The sheet that is shown.
  uint32_t active() const { return active_; }
  void set_active(uint32_t index) { active_ = index < sheets_.count() ? index : 0; }
  // Takes every sheet, format and name away.
  void clear();

  bool modified() const;
  void mark_saved();
  ChangeClock& clock() { return clock_; }

  // --- Number formats (see NumberFormat.hpp). Index 0 is the general one, "".
  // The index of the format, which is added if it is new; 0 when there are too many or memory ran out.
  uint16_t add_format(StringView code);
  StringView format(uint16_t index) const { return index > 0 && index <= formats_.count() ? formats_[index - 1].view() : StringView(); }
  uint32_t format_count() const { return static_cast<uint32_t>(formats_.count()) + 1; }

  // --- While a file is read
  // Remembers what a name (of a range, a constant, a table's column) stands for: a formula without its '='. finish_loading() puts that in place of the name.
  // `sheet` is the name's own sheet, or -1 for the whole workbook's.
  [[nodiscard]] bool add_name(StringView name, StringView meaning, int32_t sheet = -1);
  // Has the workbook any name?
  bool has_names() const { return names_.count() != 0; }
  // Ends the reading of a file: names are replaced by what they mean, sheets whose names other programs would refuse get ones they take (the formulas
  // follow), there is at least one sheet, and nothing counts as changed. False if memory ran out.
  [[nodiscard]] bool finish_loading();

 private:
  struct Named {
    explicit Named(allocators::IAllocator& allocator) : name(allocator), cells(UniquePointer<Sheet>()) {}
    String name;
    UniquePointer<Sheet> cells;
  };
  struct Name {
    explicit Name(allocators::IAllocator& allocator) : name(allocator), meaning(allocator) {}
    String name, meaning;
    int32_t sheet = -1;
  };
  class Renamer;

  allocators::IAllocator& allocator_;
  List<UniquePointer<Named>> sheets_;
  List<String> formats_;
  List<Name> names_;
  ChangeClock clock_;
  uint32_t active_ = 0;
};

}  // namespace spreadsheet
