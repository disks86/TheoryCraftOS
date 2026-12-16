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

// What the assistant's tools can do with the applications of the desktop. The desktop implements it (Desktop/AssistantApplications.hpp); everything that goes
// in and out is text as a model writes and reads it. Windows and controls have numbers, which are never used again for another one.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"

namespace ai {

struct ApplicationAction {
  enum class Kind : uint8_t { Look, Click, Type, Press, Close };
  enum class Button : uint8_t { Left, Right, Middle };
  Kind kind = Kind::Look;
  StringView window, control;       // a number, or a title or name (control: may be empty)
  StringView item;                  // Click: something inside the control: a row, a menu item, a tab
  StringView text;                  // Type: the text; Press: the keys ("ctrl+s", "down down enter")
  Button button = Button::Left;
  bool twice = false;               // Click: a double click
  bool replace = false;             // Type: in place of what is there
  bool has_point = false;           // Click: at (x, y) of the control, not in its middle
  int32_t x = 0, y = 0;
  uint64_t start = 1;               // Look: the line to start at
};

class IApplications {
 public:
  // The applications that can be opened, and the windows that are open.
  [[nodiscard]] virtual bool list_available(String* out) = 0;
  [[nodiscard]] virtual bool list_open(String* out) = 0;
  // Opens one. False: it did not work, and *out says why.
  virtual bool open(StringView name, String* out) = 0;

  enum class Consent : uint8_t { NotNeeded, Ask, Refused };
  // Whether the user must agree to this. Ask: *question is what to ask, and if they agree, *grants is the window that need not be asked about again in the
  // same answer (0: none). `granted` are those so far. Refused: it cannot be done, and *question says why, for the model.
  [[nodiscard]] virtual Consent check(const ApplicationAction& action, ArrayView<const uint32_t> granted, String* question, uint32_t* grants) = 0;
  // Does it. *out (about `most` bytes at the most) is what came of it; false: it did not work, and *out says why.
  virtual bool run(const ApplicationAction& action, uint64_t most, const bool* cancel, String* out) = 0;

 protected:
  ~IApplications() = default;
};

}  // namespace ai
