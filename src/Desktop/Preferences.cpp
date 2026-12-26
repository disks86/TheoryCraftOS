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

#include "Desktop/Preferences.hpp"
#include "Database/Local/SystemSettings.hpp"

namespace desktop {

namespace {
void copy_text(char* out, uint32_t capacity, StringView text) {
  uint32_t n = 0;
  for (; n < text.size() && n + 1 < capacity; ++n) out[n] = text[n];
  out[n] = 0;
}

struct Definition {
  PreferenceCategory category;
  PreferenceId id;
  const char* name;
  const char* detail;
  const char* const* options;
  uint32_t choices;
};

const char* const kColorModes[] = {"Light", "Dark"};
const Definition kDefinitions[] = {
    {PreferenceCategory::Appearance, PreferenceId::ColorMode, "Color mode",
     "Use light or dark colors for windows, the desktop and the controls.", kColorModes, 2},
};
constexpr uint32_t kDefinitionCount = static_cast<uint32_t>(sizeof kDefinitions / sizeof kDefinitions[0]);
}  // namespace

const char* preference_category_name(PreferenceCategory category) {
  switch (category) {
    case PreferenceCategory::Appearance: return "Appearance";
    default: return "System";
  }
}

uint32_t Preferences::count() const { return kDefinitionCount; }

uint32_t Preferences::selected(PreferenceId id) const {
  switch (id) {
    case PreferenceId::ColorMode: return color_mode_ < kDefinitions[0].choices ? color_mode_ : 0;
    default: return 0;
  }
}

bool Preferences::entry(uint32_t index, PreferenceEntry* out) const {
  if (!out || index >= kDefinitionCount) return false;
  const Definition& d = kDefinitions[index];
  PreferenceEntry e;
  e.category = d.category;
  e.id = d.id;
  copy_text(e.name, sizeof e.name, StringView(d.name));
  copy_text(e.detail, sizeof e.detail, StringView(d.detail));
  e.choices = d.choices < kMaxPreferenceOptions ? d.choices : kMaxPreferenceOptions;
  for (uint32_t i = 0; i < e.choices; ++i) copy_text(e.options[i], sizeof e.options[i], StringView(d.options[i]));
  e.selected = selected(d.id);
  if (e.selected >= e.choices) e.selected = 0;
  if (e.choices) copy_text(e.value, sizeof e.value, StringView(d.options[e.selected]));
  *out = e;
  return true;
}

void Preferences::load(database::local::SystemSettings* settings) {
  settings_ = settings;
  if (!settings_) return;
  color_mode_ = settings_->get_bool("appearance", "dark_mode", false) ? 1 : 0;
  if (applier_) applier_(applier_context_, PreferenceId::ColorMode, color_mode_);
}

bool Preferences::choose(PreferenceId id, uint32_t option) {
  switch (id) {
    case PreferenceId::ColorMode:
      if (option >= kDefinitions[0].choices) return false;
      color_mode_ = option;
      break;
    default:
      return false;
  }
  if (settings_) (void)settings_->set_bool("appearance", "dark_mode", color_mode_ == 1);
  if (applier_) applier_(applier_context_, id, selected(id));
  return true;
}

}  // namespace desktop
