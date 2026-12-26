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

// The user and system preferences the computer manager's Preferences tab shows, grouped by category. Each preference has a name, a line that
// says what it does, and a small set of named values of which one is chosen. The values are kept in the system settings
// ("appearance"/"dark_mode") when there are some, and a change is handed to the applier (the desktop) to put into use.
#pragma once
#include "Utility/StringView.hpp"
#include <stdint.h>

namespace database::local { class SystemSettings; }

namespace desktop {

enum class PreferenceCategory : uint8_t { Appearance };
constexpr uint32_t kPreferenceCategoryCount = 1;
constexpr uint32_t kMaxPreferenceOptions = 8;

// "Appearance"
const char* preference_category_name(PreferenceCategory category);

enum class PreferenceId : uint8_t { ColorMode };

struct PreferenceEntry {
  PreferenceCategory category = PreferenceCategory::Appearance;
  PreferenceId id = PreferenceId::ColorMode;
  char name[64] = {};
  char detail[96] = {};                         // one line about what it does
  char value[32] = {};                          // the chosen value's name
  char options[kMaxPreferenceOptions][24] = {};  // the values it can have
  uint32_t choices = 0;
  uint32_t selected = 0;                        // the chosen value's index
};

class Preferences {
 public:
  // Reads the saved values from `settings` (nullptr: the defaults stay) and hands them to the applier.
  void load(database::local::SystemSettings* settings);
  // Called when a preference changed, after its value was set and saved.
  using Applier = void (*)(void* context, PreferenceId id, uint32_t selected);
  void set_applier(Applier applier, void* context) {
    applier_ = applier;
    applier_context_ = context;
  }
  uint32_t count() const;
  bool entry(uint32_t index, PreferenceEntry* out) const;
  // The chosen value's index (0 for an unknown preference).
  uint32_t selected(PreferenceId id) const;
  // Picks a value of a preference; false if the preference or the value is not there. The value is saved and applied.
  [[nodiscard]] bool choose(PreferenceId id, uint32_t option);
  bool dark_mode() const { return selected(PreferenceId::ColorMode) == 1; }

 private:
  database::local::SystemSettings* settings_ = nullptr;
  Applier applier_ = nullptr;
  void* applier_context_ = nullptr;
  uint32_t color_mode_ = 0;  // 0: Light, 1: Dark
};

}  // namespace desktop
