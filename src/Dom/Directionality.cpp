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

#include "Dom/Directionality.hpp"
#include "Font/BidiClass.hpp"

namespace dom {

bool has_auto_direction_value(const Node* n) {
  if (n->is_tag("textarea")) return true;
  if (!n->is_tag("input")) return false;
  switch (input_type(n)) {
    case InputType::Hidden: case InputType::Text: case InputType::Search: case InputType::Tel: case InputType::Url: case InputType::Email: case InputType::Password:
    case InputType::Submit: case InputType::Reset: case InputType::Button: return true;
    default: return false;
  }
}

bool auto_direction_is_rtl(const Node* n) {
  if (has_auto_direction_value(n)) {
    String value(n->owner->allocator());
    get_value(n, &value);
    return font::bidi::first_strong_direction(value.view()) == 1;
  }
  for (const Node* at = n->first_child; at;) {
    if (at->is_text()) {
      const int32_t direction = font::bidi::first_strong_direction(at->data.view());
      if (direction >= 0) return direction == 1;
    }
    // (text in these says nothing about what is around them)
    const bool own = at->is_element() && (dir_attribute(at) != DirAttribute::None || at->is_tag("bdi") || at->is_tag("script") || at->is_tag("style") || at->is_tag("textarea"));
    if (!own && at->first_child) {
      at = at->first_child;
      continue;
    }
    while (at != n && !at->next) at = at->parent;
    at = at == n ? nullptr : at->next;
  }
  return false;
}

bool is_right_to_left(const Node* element) {
  for (const Node* e = element; e; e = event_parent(e)) {
    if (!e->is_element()) continue;
    const DirAttribute dir = dir_attribute(e);
    if (dir == DirAttribute::Ltr || dir == DirAttribute::Rtl) return dir == DirAttribute::Rtl;
    if (dir == DirAttribute::Auto || e->is_tag("bdi")) return auto_direction_is_rtl(e);
    if (e->is_tag("input") && input_type(e) == InputType::Tel) return false;   // (telephone numbers)
  }
  return false;
}

}  // namespace dom
