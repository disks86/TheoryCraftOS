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

// Which way an element's text runs as HTML says it ("the directionality" in the standard's section on the dir attribute): what the dir attribute, <bdi>
// and the first letters of the text mean. The style sheets' defaults and the :dir() selector ask here.
#pragma once
#include "Dom/Form.hpp"

namespace dom {

enum class DirAttribute : uint8_t { None, Ltr, Rtl, Auto };
inline DirAttribute dir_attribute(const Node* n) {
  StringView d;
  if (!get_attribute(n, "dir", &d)) return DirAttribute::None;
  return d.equals_ignore_case("rtl") ? DirAttribute::Rtl : d.equals_ignore_case("auto") ? DirAttribute::Auto : d.equals_ignore_case("ltr") ? DirAttribute::Ltr : DirAttribute::None;
}

// A text control whose direction dir=auto takes from its value.
bool has_auto_direction_value(const Node* n);

// The direction of an element with dir=auto (or a <bdi>): that of the first strong character in its text, or left to right.
bool auto_direction_is_rtl(const Node* n);

// The directionality of an element: its own, or that of the nearest element around it that has one.
bool is_right_to_left(const Node* element);

}  // namespace dom
