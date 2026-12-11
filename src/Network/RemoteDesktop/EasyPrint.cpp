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

#include "Network/RemoteDesktop/EasyPrint.hpp"

namespace network::remote {

void PrintPrompts::set_notify(void (*notify)(void* context), void* context) {
  kernel::ScopedMutex lock(mutex_);
  notify_ = notify;
  notify_context_ = context;
}

void PrintPrompts::notify() {
  void (*call)(void*) = nullptr;
  void* context = nullptr;
  {
    kernel::ScopedMutex lock(mutex_);
    call = notify_;
    context = notify_context_;
  }
  if (call) call(context);
}

PrintPrompts::Slot* PrintPrompts::find(uint32_t id) {
  if (id == 0) return nullptr;
  for (Slot& s : slots_)
    if (s.used && s.prompt.id == id) return &s;
  return nullptr;
}

uint32_t PrintPrompts::ask(const Prompt& prompt) {
  uint32_t id = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    for (Slot& s : slots_) {
      if (s.used) continue;
      s = Slot();
      s.used = true;
      s.prompt = prompt;
      s.prompt.printer_name[sizeof s.prompt.printer_name - 1] = 0;
      id = next_id_++;
      if (next_id_ == 0) next_id_ = 1;
      s.prompt.id = id;
      break;
    }
  }
  if (id) notify();
  return id;
}

bool PrintPrompts::take_answer(uint32_t id, bool* accepted, DriverSettings* settings) {
  kernel::ScopedMutex lock(mutex_);
  Slot* s = find(id);
  if (!s || !s->answered) return false;
  *accepted = s->accepted;
  *settings = s->prompt.settings;
  *s = Slot();   // (answered: forgotten)
  return true;
}

void PrintPrompts::withdraw(uint32_t id) {
  bool changed = false;
  {
    kernel::ScopedMutex lock(mutex_);
    Slot* s = find(id);
    if (!s || s->answered || s->withdrawn) return;
    if (!s->shown) {
      // Never shown: answered here, as cancelled.
      s->answered = true;
      s->accepted = false;
      s->shown = true;
      return;
    }
    s->withdrawn = true;
    changed = true;
  }
  if (changed) notify();
}

void PrintPrompts::move(uint32_t id, int32_t x, int32_t y) {
  {
    kernel::ScopedMutex lock(mutex_);
    Slot* s = find(id);
    if (!s || s->answered) return;
    s->prompt.has_position = true;
    s->prompt.x = x;
    s->prompt.y = y;
    s->moved = s->shown;   // (not shown yet: it opens there)
  }
  notify();
}

void PrintPrompts::clear() {
  {
    kernel::ScopedMutex lock(mutex_);
    for (Slot& s : slots_) {
      if (!s.used) continue;
      if (s.shown && !s.answered) {
        // The interface still shows it: it sees the withdrawal, closes it, and its answer frees the slot (nobody takes it).
        s.withdrawn = true;
        s.orphan = true;
        continue;
      }
      s = Slot();
    }
  }
  notify();
}

bool PrintPrompts::take_shown(Prompt* out) {
  kernel::ScopedMutex lock(mutex_);
  for (Slot& s : slots_) {
    if (!s.used || s.shown || s.answered) continue;
    s.shown = true;
    s.moved = false;
    *out = s.prompt;
    return true;
  }
  return false;
}

bool PrintPrompts::take_change(uint32_t id, bool* withdrawn, bool* moved, int32_t* x, int32_t* y) {
  kernel::ScopedMutex lock(mutex_);
  *withdrawn = *moved = false;
  Slot* s = find(id);
  if (!s) {
    // Forgotten (the session ended and nobody waits for it): closed.
    *withdrawn = true;
    return true;
  }
  if (s->answered) return false;
  if (s->withdrawn && !s->withdrawal_seen) {
    s->withdrawal_seen = true;
    *withdrawn = true;
  }
  if (s->moved) {
    s->moved = false;
    *moved = true;
    *x = s->prompt.x;
    *y = s->prompt.y;
  }
  return *withdrawn || *moved;
}

void PrintPrompts::answer(uint32_t id, bool accepted, const DriverSettings& settings) {
  {
    kernel::ScopedMutex lock(mutex_);
    Slot* s = find(id);
    if (!s || s->answered) return;
    if (s->orphan) {
      *s = Slot();
      return;
    }
    s->answered = true;
    // A withdrawn question is answered as cancelled, whatever the user pressed last.
    s->accepted = accepted && !s->withdrawn;
    s->prompt.settings = settings;
  }
  notify();
}

uint32_t PrintPrompts::open_count() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const Slot& s : slots_) n += s.used;
  return n;
}

}  // namespace network::remote
