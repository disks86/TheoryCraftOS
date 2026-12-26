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

#include "Desktop/AssistantApplications.hpp"
#include "Desktop/Desktop.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Windows/TabFrame.hpp"
#include "Kernel/Thread.hpp"

namespace desktop {

using namespace gui;
using Part = ControlDescription::Part;
using Mark = ControlDescription::Mark;
using Opens = ControlDescription::Opens;

namespace {

constexpr uint64_t kPatienceUs = 1500000;      // for what a click or key sets off
constexpr uint32_t kFewItems = 12, kMostKeys = 60;
constexpr uint64_t kMostText = 8000, kMostAsked = 400;      // characters typed at once; and where each text is shown to the user first

// The programs of the desktop by Desktop::AppKind. Plain: it works on what the user sees in it and nothing else, so one question is enough for all the
// clicks and keys of an answer. The others run commands, reach the network, change the system or delete files: each click and text is asked about.
struct Application {
  StringView name;
  bool plain;
};
constexpr Application kApplications[] = {{"", false}, {"File Explorer", false}, {"Text Editor", true}, {"Paint", true}, {"Terminal", false}, {"Media Player", true}, {"Spreadsheet", true}, {"Database", false},
                                         {"Web Browser", false}, {"Calculator", true}, {"Calendar", true}, {"To-Do", true}, {"App Manager", false}, {"Word Processor", true}, {"Presenter", true},
                                         {"File Transfer", false}, {"Remote Desktop", false}, {"Assistant", false}, {"Maps", false}, {"Bible", false}, {"Knowledge Base", false}, {"PDF Viewer", false}, {"Education", false}, {"Video Editor", true}, {"Email", true}};
static_assert(sizeof(kApplications) / sizeof(kApplications[0]) == Desktop::kAppEmail + 1, "one entry per kind of application");
const Application& application_of(const Frame& frame) {
  const uint8_t kind = frame.app_kind();
  return kApplications[kind <= Desktop::kAppEmail ? kind : 0];
}
bool is_own(const Frame& frame) { return frame.app_kind() == Desktop::kAppAssistant; }

bool is_inside(const Control* around, const Control* c) {
  for (; c; c = c->parent())
    if (c == around) return true;
  return false;
}

// Text on one line and not longer than `most` bytes.
bool append_line(String* out, StringView text, uint64_t most = 80) {
  text = text.trimmed();
  const bool cut = text.size() > most;
  if (cut) {
    uint64_t n = most;
    while (n && (static_cast<uint8_t>(text[n]) & 0xC0) == 0x80) --n;
    text = text.first(n);
  }
  for (const char c : text)
    if (!out->push_back(static_cast<uint8_t>(c) < 0x20 || c == 0x7F ? ' ' : c)) [[unlikely]] return false;
  return !cut || out->append("...");
}
bool append_quoted(String* out, StringView text, uint64_t most = 80) { return out->append("\"") && append_line(out, text, most) && out->append("\""); }
bool append_number(String* out, uint32_t number) { return out->append("[") && out->append_uint(number) && out->append("] "); }

// "[12]", "#12" and "12" are the number 12.
bool number_of(StringView text, uint64_t* number) {
  text = text.trimmed();
  if (text.starts_with("[") && text.ends_with("]")) text = text.substr(1, text.size() - 2);
  else if (text.starts_with("#")) text = text.substr(1);
  return text.parse_uint(number);
}
StringView without_colon(StringView text) {
  text = text.trimmed();
  return text.ends_with(":") ? text.first(text.size() - 1) : text;
}
bool same_name(StringView a, StringView b) { return ControlDescription::same_name(without_colon(a), without_colon(b)); }
bool contains_any_case(StringView text, StringView part) {
  for (uint64_t i = 0; i + part.size() <= text.size(); ++i)
    if (text.substr(i, part.size()).equals_ignore_case(part)) return true;
  return false;
}

bool fail(String* out, StringView a, StringView b = StringView(), StringView c = StringView()) {
  out->clear();
  (void)(out->append(a) && append_line(out, b) && out->append(c));
  return false;
}

bool append_part(const Part& part, uint64_t number, String* out) {
  if (!out->append_uint(number) || !out->append(". ") || !append_line(out, part.text, 160)) [[unlikely]] return false;
  if (part.selected && !out->append(" (selected)")) [[unlikely]] return false;
  if (part.mark != Mark::None && !out->append(part.mark == Mark::On ? " (on)" : " (off)")) [[unlikely]] return false;
  if (part.opens != Opens::No && !out->append(part.opens == Opens::Open ? " (open)" : " (closed)")) [[unlikely]] return false;
  return part.enabled || out->append(" (disabled)");
}

}  // namespace

// A control of a window that is worth telling about.
struct AssistantApplications::Row {
  explicit Row(allocators::IAllocator& allocator) : name(allocator), label(allocator) {}
  Control* control = nullptr;
  StringView kind;
  String name;       // what it says
  String label;      // what the label before it says, if it says nothing itself
  bool call(String* out) const {      // button "Save", text box "Name"
    const StringView called = name.empty() ? without_colon(label) : name.view();
    return out->append(kind) && (called.empty() || (out->append(" ") && append_quoted(out, called)));
  }
};

// What a control showed before an action.
struct AssistantApplications::Shown {
  explicit Shown(allocators::IAllocator& allocator) : text(allocator) {}
  uint32_t serial = 0;
  String text;
};

struct AssistantApplications::Key {
  uint8_t usage = 0, modifiers = 0;
};
struct AssistantApplications::Keys {
  explicit Keys(allocators::IAllocator& allocator) : keys(allocator), told(allocator) {}
  List<Key> keys;
  String told;      // what will be typed, for the user
};

// --- Windows ------------------------------------------------------------------------------------------------

// Calls f(frame) for every window of an application, tabs one by one.
template <typename F>
void AssistantApplications::each_window(F&& f) const {
  for (uint32_t i = 0; i < windows_.window_count(); ++i) {
    Frame* frame = windows_.window_at(i);
    if (!frame) continue;
    TabFrame* tabs = frame->as_tabs();
    if (!tabs) {
      if (frame->decorated() || !frame->title().empty()) f(*frame);
      continue;
    }
    for (uint32_t t = 0; t < tabs->tab_count(); ++t)
      if (Frame* tab = tabs->tab_at(t)) f(*tab);
  }
}

Frame* AssistantApplications::window_numbered(uint32_t serial) const {
  Frame* found = nullptr;
  each_window([&](Frame& f) { found = f.serial() == serial ? &f : found; });
  return found;
}

Frame* AssistantApplications::front() const {
  Frame* active = windows_.active();
  TabFrame* tabs = active ? active->as_tabs() : nullptr;
  return tabs ? tabs->selected() : active;
}

bool AssistantApplications::took_front() {
  const Frame* f = front();
  took_front_ = took_front_ && !(f && is_own(*f));      // (the user came back to it)
  return took_front_;
}

const Control* AssistantApplications::own_lane() const {
  const Control* own = nullptr;
  window_.locked([&] { each_window([&](Frame& f) { own = is_own(f) && !f.modal() ? &f : own; }); });
  return own;
}

bool AssistantApplications::name_window(const Frame& frame, String* out) const {
  const StringView application = application_of(frame).name;
  if (application.empty() || application.equals_ignore_case(frame.title())) return append_line(out, frame.title().empty() ? StringView("(a window without a title)") : frame.title());
  return out->append(application) && out->append(" ") && append_quoted(out, frame.title());
}

Frame* AssistantApplications::find_window(StringView wanted, String* why) const {
  wanted = wanted.trimmed();
  if (wanted.size() > 1 && wanted.starts_with("\"") && wanted.ends_with("\"")) wanted = wanted.substr(1, wanted.size() - 2);
  uint64_t number = 0;
  if (number_of(wanted, &number) && number <= UINT32_MAX)
    if (Frame* frame = window_numbered(static_cast<uint32_t>(number))) return frame;
  // By its whole title, then the application's name, then a part of the title: the first of these that fits any window must fit only one.
  Frame* found = nullptr;
  uint32_t count = 0;
  String all(allocator_);
  for (uint32_t way = 0; way < 3 && count == 0 && !wanted.empty(); ++way)
    each_window([&](Frame& f) {
      const bool fits = way == 0 ? f.title().equals_ignore_case(wanted) : way == 1 ? application_of(f).name.equals_ignore_case(wanted) : contains_any_case(f.title(), wanted);
      if (!fits) return;
      ++count;
      found = &f;
      (void)(all.append("\n") && append_number(&all, f.serial()) && name_window(f, &all));
    });
  if (count == 1) return found;
  if (count == 0) return (void)fail(why, "There is no open window \"", wanted, "\". list_open_applications tells which there are."), nullptr;
  (void)fail(why, "There are several windows \"", wanted, "\". Use the number of one:");
  (void)why->append(all);
  return nullptr;
}

bool AssistantApplications::list_available(String* out) {
  bool fine = true;
  window_.locked([&] {
    for (uint32_t i = 0; fine && i < start_.item_count(); ++i) {
      const MenuItem* item = start_.item(i);
      if (!item || item->separator || !item->enabled() || item->text.view().ends_with("...")) continue;      // (what asks something first is for the user)
      fine = append_line(out, item->text) && out->append("\n");
    }
  });
  return fine;
}

bool AssistantApplications::list_open(String* out) {
  bool fine = true, any = false;
  window_.locked([&] {
    const Frame* active = front();
    each_window([&](Frame& f) {
      any = true;
      const Frame* outer = f.host() ? f.host() : &f;
      fine = fine && append_number(out, f.serial()) && name_window(f, out) && (&f != active || out->append(" (in front)")) && (outer->state() != Frame::State::Minimized || out->append(" (minimized)")) &&
             (!f.modal() || out->append(" (a dialog that must be answered first)")) && (!is_own(f) || out->append(" (this conversation; it cannot be used)")) && out->append("\n");
    });
  });
  return fine && (any || out->append("No application is open."));
}

bool AssistantApplications::open(StringView name, String* out) {
  Handler open;
  bool fine = true, blocked = false;
  uint32_t before = 0;
  window_.locked([&] {
    const StringView wanted = ControlDescription::plain(name);
    if (const Frame* f = front()) before = f->serial(), blocked = f->modal();
    for (uint32_t i = 0; i < start_.item_count(); ++i) {
      const MenuItem* item = start_.item(i);
      if (item && !item->separator && item->enabled() && !item->text.view().ends_with("...") && item->text.view().equals_ignore_case(wanted)) open = item->on_click;
    }
  });
  if (!open) {
    (void)fail(out, "There is no application \"", name, "\". There are:\n");
    (void)list_available(out);
    return false;
  }
  if (blocked) return fail(out, "A dialog is open, which the user must answer first.");
  open(sender_);      // (not under the lock: as a click on it runs)
  (void)window_.wait_for_handlers(kPatienceUs, own_lane());
  window_.locked([&] {
    const Frame* f = front();
    if (!f || is_own(*f)) {
      fine = out->append("Started.");
      return;
    }
    if (f->serial() != before) took_front_ = true;
    fine = out->append("In front now: ") && append_number(out, f->serial()) && name_window(*f, out) && out->append(". list_controls tells what is in it.");
  });
  return fine;
}

// --- Controls -----------------------------------------------------------------------------------------------

// The controls inside `inside` in the order they were added, without those that only hold others. `label`: what the label before the next one says.
bool AssistantApplications::collect(Control& inside, List<Row>* rows, String* label) const {
  for (uint32_t i = 0; i < inside.child_count(); ++i) {
    Control* child = inside.child(i);
    if (!child->visible() || child->bounds().width == 0 || child->bounds().height == 0) continue;
    ControlDescription d(allocator_, 0, 0);
    child->describe(&d);
    if (!d.complete()) [[unlikely]] return false;
    if (d.kind != "control" && !d.plumbing && !(d.kind == "label" && d.text.view().trimmed().empty())) {      // (an empty label only keeps a place)
      Row row(allocator_);
      row.control = child, row.kind = d.kind;
      if (!row.name.assign(d.text) || (d.text.empty() && !row.label.assign(*label)) || !rows->push_back(util::move(row))) [[unlikely]] return false;
      if (!label->assign(d.kind == "label" && d.text.view().trimmed().ends_with(":") ? d.text.view() : StringView())) [[unlikely]] return false;
    }
    if (!d.whole && !collect(*child, rows, label)) [[unlikely]] return false;
  }
  return true;
}

Control* AssistantApplications::popup_of(Frame& frame) const {
  Control *popup = window_.popup(), *owner = window_.popup_owner();
  if (!popup || !owner) return nullptr;
  if (is_inside(&frame, owner)) return popup;
  // A context menu is in no tree: it is the window's if one of its controls has it.
  struct Walk {
    static bool has(const Control& c, const Control* menu) {
      if (c.context_menu() && static_cast<const Control*>(c.context_menu()) == menu) return true;
      for (uint32_t i = 0; i < c.child_count(); ++i)
        if (has(*c.child(i), menu)) return true;
      return false;
    }
  };
  return Walk::has(frame, owner) ? popup : nullptr;
}

bool AssistantApplications::rows_of(Frame& frame, List<Row>* rows) const {
  String label(allocator_);
  window_.layout();      // (where everything is now, also in a window that was not drawn yet)
  if (Control* popup = popup_of(frame)) {      // (first: it has the mouse and the keys now)
    ControlDescription d(allocator_, 0, 0);
    popup->describe(&d);
    Row row(allocator_);
    row.control = popup, row.kind = d.kind;
    if (!row.name.assign(d.text) || !rows->push_back(util::move(row)) || (!d.whole && !collect(*popup, rows, &label))) [[unlikely]] return false;
    label.clear();
  }
  return collect(frame, rows, &label);
}

const AssistantApplications::Row* AssistantApplications::find_control(const List<Row>& rows, StringView wanted, String* why) const {
  // By what it says or is labelled; a label only if nothing else is called so. Then by its number, and last by what it is, if there is only one such.
  const Row* found = nullptr;
  uint32_t count = 0;
  String all(allocator_);
  uint64_t number = 0;
  const bool is_number = number_of(wanted, &number);
  for (uint32_t way = 0; way < 4 && count == 0; ++way)
    for (const Row& r : rows) {
      const bool named = (!r.name.empty() && same_name(r.name, wanted)) || (!r.label.empty() && same_name(r.label, wanted)), label = r.kind == "label";
      if (!(way == 0 ? named && !label : way == 1 ? is_number && r.control->serial() == number : way == 2 ? named && label : r.kind.equals_ignore_case(wanted.trimmed()))) continue;
      ++count;
      found = &r;
      if (count <= kFewItems) (void)(all.append("\n") && append_number(&all, r.control->serial()) && r.call(&all));
    }
  if (count == 1) return found;
  if (count == 0) return (void)fail(why, "There is no control \"", wanted, "\" in this window now. list_controls tells which there are."), nullptr;
  (void)fail(why, "There are several controls \"", wanted, "\". Use the number of one:");
  (void)why->append(all);
  return nullptr;
}

// The item of `control` that is called `wanted`, or has that number in its list. *all is what the control was described with (not all of it has to be in
// there). False with *why empty: there is none.
bool AssistantApplications::find_item(Control& control, StringView wanted, ControlDescription* all, uint32_t* index, String* why) const {
  control.describe(all);
  uint32_t count = 0, whole = 0;
  for (uint32_t i = 0; i < all->parts.count(); ++i) {
    const Part& p = all->parts[i];
    ++count;
    // ("File > Save" is also found by "Save"; but what is called just that comes first)
    const bool plain = p.name_at == 0;
    if (count == 1 || (plain && whole == 0)) *index = i;
    whole += plain;
  }
  if (count == 1 || whole == 1) return true;
  if (count == 0) return false;
  String names(allocator_);
  for (uint32_t i = 0; i < all->parts.count() && i < kFewItems; ++i) (void)(names.append("\n") && append_line(&names, all->parts[i].text, 160));
  (void)fail(why, "There are several items \"", wanted, "\". Say which, with its whole text up to the name (\"File > Save\") or its number in list_controls:");
  (void)why->append(names);
  return false;
}

// The control (and the item in it) an action is about.
bool AssistantApplications::resolve(const List<Row>& rows, const Action& action, const Row** row, StringView* item, String* why) const {
  *row = nullptr, *item = action.item.trimmed();
  if (!action.control.trimmed().empty()) {
    *row = find_control(rows, action.control, why);
    if (*row || !item->empty()) return *row != nullptr;
    *item = action.control.trimmed();      // (maybe it is not a control but something in one)
  }
  if (item->empty()) return fail(why, "Say which control, or which item.");
  const Row* found = nullptr;
  String none(allocator_);
  for (const Row& r : rows) {
    if (found && r.control->parent() == nullptr) continue;
    ControlDescription d(allocator_, ControlDescription::kAll, 0, *item);
    r.control->describe(&d);
    if (d.parts.count() == 0) continue;
    if (found) return fail(why, "More than one control has an item \"", *item, "\". Say which control.");
    found = &r;
    if (r.control->parent() == nullptr) break;      // (an open menu: what is in it is meant)
  }
  if (!found) return action.control.trimmed().empty() ? fail(why, "There is no item \"", *item, "\" in this window now. list_controls tells what there is.") : false;
  *row = found;
  return true;
}

// --- Doing it ----------------------------------------------------------------------------------------------

bool AssistantApplications::bring_to_front(Frame& frame, String* why) {
  if (front() != &frame) {
    window_.close_popup();
    frame.activate();
    window_.layout();
    took_front_ = true;
  }
  const Frame* now = front();
  if (now == &frame) return true;
  (void)fail(why, now && now->modal() ? "Another window must be answered first: " : "The window cannot be brought to the front; in front is: ");
  if (now) (void)(append_number(why, now->serial()) && name_window(*now, why));
  return false;
}

void AssistantApplications::reveal(Control& control) {
  Rect2D area = {0, 0, control.bounds().width, control.bounds().height};
  for (Control* c = &control; c->parent(); c = c->parent()) {
    area.x += c->bounds().x, area.y += c->bounds().y;
    c->parent()->reveal_area(area);
  }
  window_.layout();
}

Rect2D AssistantApplications::area_on_show(const Control& control) const {
  Rect2D area = {0, 0, control.bounds().width, control.bounds().height};
  for (const Control* c = &control; c; c = c->parent()) {
    area = intersect(area, {0, 0, c->bounds().width, c->bounds().height});
    if (!c->parent() && c != window_.popup()) break;      // (the window itself)
    area.x += c->bounds().x, area.y += c->bounds().y;
  }
  return area;
}

// Clicks on `area` of the control (its coordinates).
bool AssistantApplications::press(Control& control, const Rect2D& area, const Action& action, String* why) {
  if (!control.effectively_enabled()) return fail(why, "It is disabled now.");
  const Rect2D shown = area_on_show(control);
  Point origin = control.window_origin();
  const Control* root = &control;
  while (root->parent()) root = root->parent();
  if (root == window_.popup()) origin.x += root->bounds().x, origin.y += root->bounds().y;
  const Rect2D at = intersect({origin.x + area.x, origin.y + area.y, area.width, area.height}, shown);
  if (at.width == 0 || at.height == 0) return fail(why, "It is not on show in the window (the window may be too small).");
  const int32_t x = at.x + static_cast<int32_t>(at.width / 2), y = at.y + static_cast<int32_t>(at.height / 2);
  const Control* hit = window_.control_at(x, y);
  if (!hit || !is_inside(&control, hit)) return fail(why, "It is covered by something else now.");
  const uint8_t held = window_.held_modifiers();
  window_.set_held_modifiers(0);      // (what the user holds down is not meant for this)
  const MouseButton button = action.button == Action::Button::Right ? MouseButton::Right : action.button == Action::Button::Middle ? MouseButton::Middle : MouseButton::Left;
  const Point pointer = window_.pointer();
  for (uint32_t i = 0; i < 1u + action.twice; ++i) {
    window_.mouse_move(x, y);
    window_.mouse_button(x, y, button, true);
    window_.mouse_button(x, y, button, false);
  }
  window_.set_held_modifiers(held);
  if (!window_.popup()) window_.mouse_move(pointer.x, pointer.y);      // (the pointer is the user's)
  return true;
}

bool AssistantApplications::press_item(Control& control, StringView item, const Action& action, String* why) {
  why->clear();
  ControlDescription named(allocator_, ControlDescription::kAll, 0, item), all(allocator_, ControlDescription::kAll, 0);
  uint32_t index = 0;
  uint64_t number = 0;
  ControlDescription* from = &named;
  if (!find_item(control, item, &named, &index, why)) {
    if (!why->empty()) return false;
    control.describe(&all);
    if (!number_of(item, &number) || number == 0 || number > all.parts.count()) return fail(why, "There is no item \"", item, "\" in it. list_controls with this control tells what is in it.");
    index = static_cast<uint32_t>(number - 1), from = &all;
  }
  if (!from->complete()) [[unlikely]] return fail(why, "Memory ran out.");
  const Part* part = &from->parts[index];
  if (!part->enabled) return fail(why, "\"", part->text, "\" is disabled now.");
  if (part->from == Part::kItself) {
    Rect2D area = part->area;
    if (area.width == 0 || area.height == 0) {
      control.reveal_part(part->key);
      window_.layout();
      ControlDescription again(allocator_, ControlDescription::kAll, 0, from == &named ? item : StringView());
      control.describe(&again);
      if (index < again.parts.count() && again.parts[index].key == part->key) area = again.parts[index].area;
    }
    return area.width && area.height ? press(control, area, action, why) : fail(why, "\"", part->text, "\" could not be brought on show in the window.");
  }
  // It is in a menu or list that has to be opened first.
  Rect2D opener{0, 0, control.bounds().width, control.bounds().height};
  if (part->from >= 0) {
    if (from == &named) control.describe(&all);      // (for where the menu's title is)
    for (const Part& p : all.parts)
      if (p.key == part->key && p.from == Part::kItself) opener = p.area;
  }
  Action open;
  if (!press(control, opener, open, why)) return false;
  Control* popup = window_.popup();
  if (!popup || !is_inside(&control, window_.popup_owner())) return fail(why, "Its list did not open.");
  ControlDescription inside(allocator_, ControlDescription::kAll, 0, part->name());
  popup->describe(&inside);
  if (inside.parts.count() != 1) {
    window_.close_popup();
    return fail(why, "\"", part->text, inside.parts.count() ? "\" is there more than once." : "\" is not there any more.");
  }
  Rect2D area = inside.parts[0].area;
  if (area.width == 0 || area.height == 0) {
    popup->reveal_part(inside.parts[0].key);
    ControlDescription again(allocator_, ControlDescription::kAll, 0, part->name());
    popup->describe(&again);
    area = again.parts.count() == 1 ? again.parts[0].area : Rect2D{};
  }
  if (area.width && area.height && press(*popup, area, action, why)) return true;
  if (why->empty()) (void)fail(why, "\"", part->text, "\" could not be brought on show.");
  window_.close_popup();
  return false;
}

bool AssistantApplications::click(const Action& action, String* out) {
  uint32_t frame_number = 0, control_number = 0;
  List<Shown> before(allocator_);
  bool done = false;
  // The user may be dragging something just now: that comes first.
  for (uint32_t tries = 0; tries < 100; ++tries) {
    bool busy = false;
    window_.locked([&] {
      busy = window_.pointer_busy();
      if (busy) return;
      Frame* frame = find_window(action.window, out);
      if (!frame || !bring_to_front(*frame, out)) return;
      frame_number = frame->serial();
      List<Row> rows(allocator_);
      const Row* row = nullptr;
      StringView item;
      if (!rows_of(*frame, &rows)) [[unlikely]] return (void)fail(out, "Memory ran out.");
      if (!resolve(rows, action, &row, &item, out)) return;
      before.clear();
      if (!remember(*frame, rows, &before)) [[unlikely]] return (void)fail(out, "Memory ran out.");
      Control& control = *row->control;
      const Control* root = &control;
      while (root->parent()) root = root->parent();
      if (root != window_.popup()) {
        window_.close_popup();      // (or the click would only do that)
        reveal(control);
      }
      control_number = root != window_.popup() ? control.serial() : 0;
      if (!item.empty()) {
        done = press_item(control, item, action, out);
        return;
      }
      Rect2D area{0, 0, control.bounds().width, control.bounds().height};
      if (action.has_point) {
        if (action.x < 0 || action.y < 0 || static_cast<uint32_t>(action.x) >= area.width || static_cast<uint32_t>(action.y) >= area.height) return (void)fail(out, "That point is not on the control.");
        area = {action.x, action.y, 1, 1};
      }
      done = press(control, area, action, out);
    });
    if (!busy) {
      if (!done) return false;
      out->clear();
      return out->append("Clicked.") && settle(action, frame_number, control_number, before, out);
    }
    kernel::sleep_us(10000);
  }
  return fail(out, "The user is using the mouse. Try again later.");
}

bool AssistantApplications::remember(const Frame& frame, const List<Row>& rows, List<Shown>* shown) const {
  if (!application_of(frame).plain) return true;
  for (const Row& r : rows) {
    ControlDescription d(allocator_, 0, 200);
    r.control->describe(&d);
    Shown s(allocator_);
    s.serial = r.control->serial();
    if (!d.complete() || !s.text.assign(d.secret ? StringView() : d.has_value ? d.value.view() : d.text.view()) || !shown->push_back(util::move(s))) [[unlikely]] return false;
  }
  return true;
}

bool AssistantApplications::settle(const Action& action, uint32_t frame_number, uint32_t control_number, const List<Shown>& before, String* out) {
  bool fine = window_.wait_for_handlers(kPatienceUs, own_lane()) || out->append(" The application is still working on it.");
  window_.locked([&] {
    Frame* frame = window_numbered(frame_number);
    const Frame* now = front();
    if (!frame) fine = fine && out->append(" The window is closed now.");
    if (now && now != frame) fine = fine && out->append(" In front now: ") && append_number(out, now->serial()) && name_window(*now, out) && (!now->modal() || out->append(", a dialog that must be answered first")) && out->append(".");
    if (!frame || !fine) return;
    if (Control* popup = popup_of(*frame)) {
      ControlDescription d(allocator_, kFewItems, 0);
      popup->describe(&d);
      fine = out->append(" Open now: ") && append_number(out, popup->serial()) && out->append(d.kind);
      for (uint32_t i = 0; fine && i < d.parts.count(); ++i) fine = out->append("\n") && append_part(d.parts[i], uint64_t{i} + 1, out);
      if (d.part_count > d.parts.count()) fine = fine && out->append("\n...");
      return;
    }
    List<Row> rows(allocator_);
    if (!rows_of(*frame, &rows)) [[unlikely]] return;
    for (const Row& r : rows) {
      if (r.control->serial() != control_number) continue;
      ControlDescription d(allocator_, 0, 200);
      r.control->describe(&d);
      if (d.mark != Mark::None) fine = fine && out->append(d.mark == Mark::On ? " It is on now." : " It is off now.");
      if (d.has_value && !d.secret && (action.kind != Action::Kind::Click || d.value_size < 200)) fine = fine && out->append(" It holds now: ") && append_quoted(out, d.value, 200);
    }
    // What else says something different now: the display of a calculator, a status line.
    List<Shown> after(allocator_);
    if (before.count() == 0 || !remember(*frame, rows, &after)) return;
    uint32_t told = 0;
    for (const Shown& now_shown : after)
      for (const Shown& was : before) {
        if (was.serial != now_shown.serial || was.serial == control_number || was.text == now_shown.text.view() || told >= 4) continue;
        ++told;
        for (const Row& r : rows)
          if (r.control->serial() == was.serial) fine = fine && out->append(" The ") && out->append(r.kind) && out->append(" shows now: ") && append_quoted(out, now_shown.text, 200);
      }
  });
  return fine;
}

// --- Keys -------------------------------------------------------------------------------------------------

namespace {

// The key that types `c`; false: the keyboard has none.
bool key_for(char c, uint8_t* usage, uint8_t* modifiers) {
  for (uint8_t shift = 0; shift < 2; ++shift)
    for (uint8_t u = hardware::key::kA; u <= 0x38; ++u)
      if (u != hardware::key::kEnter && u != hardware::key::kTab && hardware::key_to_ascii(u, shift ? hardware::modifier::kLeftShift : 0) == c) {
        *usage = u, *modifiers = shift ? hardware::modifier::kLeftShift : 0;
        return true;
      }
  return false;
}

// What models write where the keyboard has another sign.
struct Spelling {
  StringView written, typed;
};
constexpr Spelling kSpellings[] = {{"\xE2\x80\x98", "'"}, {"\xE2\x80\x99", "'"}, {"\xE2\x80\x9C", "\""}, {"\xE2\x80\x9D", "\""}, {"\xE2\x80\x93", "-"}, {"\xE2\x80\x94", "-"},
                                   {"\xE2\x88\x92", "-"}, {"\xE2\x80\xA6", "..."}, {"\xC2\xA0", " "}, {"\xC3\x97", "*"}, {"\xC3\xB7", "/"}, {"\r\n", "\n"}};

struct NamedKey {
  StringView name;
  uint8_t usage;
};
constexpr NamedKey kNamedKeys[] = {{"enter", hardware::key::kEnter}, {"return", hardware::key::kEnter}, {"escape", hardware::key::kEscape}, {"esc", hardware::key::kEscape}, {"tab", hardware::key::kTab},
                                   {"space", hardware::key::kSpace}, {"backspace", hardware::key::kBackspace}, {"delete", hardware::key::kDelete}, {"del", hardware::key::kDelete}, {"insert", 0x49}, {"home", 0x4A},
                                   {"end", 0x4D}, {"pageup", hardware::key::kPageUp}, {"page_up", hardware::key::kPageUp}, {"pagedown", hardware::key::kPageDown}, {"page_down", hardware::key::kPageDown},
                                   {"up", hardware::key::kUp}, {"down", hardware::key::kDown}, {"left", hardware::key::kLeft}, {"right", hardware::key::kRight}, {"menu", 0x65}, {"plus", 0x2E}};

}  // namespace

bool AssistantApplications::parse_keys(const Action& action, Keys* keys, String* why) const {
  if (action.kind == Action::Kind::Type) {
    if (action.text.size() > kMostText) return fail(why, "The text is too long to be typed at once.");
    for (uint64_t i = 0; i < action.text.size();) {
      StringView rest = action.text.substr(i), piece = rest.first(1);
      uint64_t used = 1;
      for (const Spelling& s : kSpellings)
        if (rest.starts_with(s.written)) piece = s.typed, used = s.written.size();
      for (const char c : piece) {
        Key k;
        if (c == '\n' || c == '\t') k.usage = c == '\n' ? hardware::key::kEnter : hardware::key::kTab;
        else if (!key_for(c, &k.usage, &k.modifiers)) {
          uint64_t n = 1;
          while (n < rest.size() && (static_cast<uint8_t>(rest[n]) & 0xC0) == 0x80) ++n;
          return fail(why, "Nothing was typed: the keyboard has no key for \"", rest.first(n), "\".");
        }
        if (!keys->keys.push_back(k) || !(c == '\n' ? keys->told.append(" [Enter] ") : c == '\t' ? keys->told.append(" [Tab] ") : keys->told.push_back(c))) [[unlikely]] return fail(why, "Memory ran out.");
      }
      i += used;
    }
    return keys->keys.count() || action.replace ? true : fail(why, "There is no text to type.");
  }
  StringView rest = action.text.trimmed();
  while (!rest.empty()) {
    uint64_t end = 0;
    while (end < rest.size() && rest[end] != ' ' && rest[end] != ',' && rest[end] != '\n') ++end;
    if (end == 0 && rest[0] == ',') end = 1;      // (the comma key)
    const StringView word = rest.first(end);
    StringView left = word;
    rest = rest.substr(end);
    while (!rest.empty() && (rest[0] == ' ' || rest[0] == '\n' || (rest[0] == ',' && rest.size() > 1))) rest = rest.substr(1);
    Key k;
    for (uint64_t plus = left.find('+'); plus != StringView::npos && plus > 0 && plus + 1 < left.size(); plus = left.find('+')) {
      const StringView m = left.first(plus);
      const uint8_t bit = m.equals_ignore_case("ctrl") || m.equals_ignore_case("control") ? hardware::modifier::kLeftControl : m.equals_ignore_case("shift") ? hardware::modifier::kLeftShift
                          : m.equals_ignore_case("alt") ? hardware::modifier::kLeftAlt : 0;
      if (!bit) return fail(why, "There is no key \"", word, "\" that can be pressed. Use for example ctrl+s, shift+tab, enter, down or f5.");
      k.modifiers |= bit;
      left = left.substr(plus + 1);
    }
    for (const NamedKey& n : kNamedKeys)
      if (left.equals_ignore_case(n.name)) k.usage = n.usage, k.modifiers |= n.name == "plus" ? hardware::modifier::kLeftShift : 0;
    uint64_t f = 0;
    if (!k.usage && left.size() > 1 && (left[0] == 'f' || left[0] == 'F') && left.substr(1).parse_uint(&f) && f - 1 < 12) k.usage = static_cast<uint8_t>(hardware::key::kF1 + f - 1);
    if (!k.usage && left.size() == 1) {
      // (Ctrl+S is the S key without Shift, however it is written)
      const char c = k.modifiers && static_cast<uint32_t>(left[0] - 'A') < 26 ? static_cast<char>(left[0] + 32) : left[0];
      uint8_t with = 0;
      if (key_for(c, &k.usage, &with)) k.modifiers |= with;
    }
    if (!k.usage) return fail(why, "There is no key \"", word, "\" that can be pressed. Use for example ctrl+s, shift+tab, enter, down or f5.");
    // What belongs to the desktop, not to the window (Desktop::on_shortcut).
    const bool alt = k.modifiers & hardware::modifier::kLeftAlt, control = k.modifiers & hardware::modifier::kLeftControl;
    const bool tab = k.usage == hardware::key::kTab, escape = k.usage == hardware::key::kEscape;
    if ((alt && (tab || escape || k.usage == hardware::key::kF1 + 3 || k.usage == hardware::key::kF1 + 5)) || (control && (tab || escape)))
      return fail(why, "\"", word, "\" is a key of the desktop and not of the window. To close a window use close_application.");
    if (keys->keys.count() >= kMostKeys) return fail(why, "That is too many keys at once.");
    if (!keys->keys.push_back(k) || !(keys->told.empty() || keys->told.append(", ")) || !keys->told.append(word)) [[unlikely]] return fail(why, "Memory ran out.");
  }
  return keys->keys.count() ? true : fail(why, "Say which keys.");
}

// Whether a key pressed now goes to the window.
bool AssistantApplications::can_type(Frame& frame) const {
  if (front() != &frame || window_.pointer_busy()) return false;
  return window_.popup() ? popup_of(frame) != nullptr : window_.focus() && is_inside(&frame, window_.focus());
}

// One key as a keyboard sends it: the modifiers down, the key, all of them up again.
void AssistantApplications::send_key(const Key& key) {
  const uint8_t held = window_.held_modifiers();
  KeyArgs args;
  for (uint8_t bit = 0; bit < 8; ++bit) {
    if (!(key.modifiers & (1u << bit))) continue;
    args.usage = static_cast<uint8_t>(hardware::key::kLeftControl + bit), args.modifiers |= static_cast<uint8_t>(1u << bit);
    window_.set_held_modifiers(args.modifiers);
    (void)window_.raw_key(args, true);
  }
  window_.set_held_modifiers(key.modifiers);
  args.usage = key.usage, args.modifiers = key.modifiers, args.character = hardware::key_to_ascii(key.usage, key.modifiers);
  if (!window_.raw_key(args, true)) window_.key(args);
  (void)window_.raw_key(args, false);
  args.character = 0;
  for (uint8_t bit = 0; bit < 8; ++bit) {
    if (!(key.modifiers & (1u << bit))) continue;
    args.usage = static_cast<uint8_t>(hardware::key::kLeftControl + bit), args.modifiers &= static_cast<uint8_t>(~(1u << bit));
    (void)window_.raw_key(args, false);
  }
  window_.set_held_modifiers(held);
}

bool AssistantApplications::type(const Action& action, const bool* cancel, String* out) {
  const bool text = action.kind == Action::Kind::Type;
  Keys keys(allocator_);
  if (!parse_keys(action, &keys, out)) return false;
  uint32_t frame_number = 0, control_number = 0;
  List<Shown> before(allocator_);
  bool ready = false;
  window_.locked([&] {
    Frame* frame = find_window(action.window, out);
    if (!frame || !bring_to_front(*frame, out)) return;
    frame_number = frame->serial();
    Control* control = nullptr;
    const bool named = !action.control.trimmed().empty();
    if (named || text || !popup_of(*frame)) window_.close_popup();      // (keys go to an open menu otherwise)
    if (named) {
      List<Row> rows(allocator_);
      if (!rows_of(*frame, &rows)) [[unlikely]] return (void)fail(out, "Memory ran out.");
      const Row* row = find_control(rows, action.control, out);
      if (!row) return;
      control = row->control;
      // The keyboard goes to it, or to the first thing in it that takes keys (the box of a number box).
      struct Walk {
        static Control* first(Control* c) {
          if (c->focusable()) return c;
          for (uint32_t i = 0; i < c->child_count(); ++i)
            if (c->child(i)->visible())
              if (Control* found = first(c->child(i))) return found;
          return nullptr;
        }
      };
      Control* target = Walk::first(control);
      if (!target) return (void)fail(out, "That control takes no keys.");
      if (!target->effectively_enabled()) return (void)fail(out, "It is disabled now.");
      reveal(*control);
      if (!window_.focus() || !is_inside(control, window_.focus())) window_.set_focus(target);
    } else if (!window_.popup()) {
      if (!window_.focus() || !is_inside(frame, window_.focus()))
        if (Control* first = frame->initial_focus()) window_.set_focus(first);
      control = window_.focus();
    }
    if (!can_type(*frame)) return (void)fail(out, "The window does not take keys now.");
    if (control) {
      ControlDescription d(allocator_, 0, 0);
      control->describe(&d);
      if (text && d.read_only) return (void)fail(out, "Its text cannot be changed.");
      if (text && d.foreign) return (void)fail(out, "That is another program's window.");
      const bool holds_text = d.kind == "text box" || d.kind == "text editor" || d.kind == "document" || d.kind == "number box";
      // (a space or Enter would press the button the keyboard is on; other keys are the window's)
      if (text && !named && (d.kind == "button" || d.mark != Mark::None) && (action.text.contains(' ') || action.text.contains('\n')))
        return (void)fail(out, "The keyboard is on a button now. Say which control the text is for.");
      if (action.replace && !holds_text) return (void)fail(out, "Only the text of a text box or document can be replaced.");
      control_number = control->serial();
    }
    List<Row> rows(allocator_);
    if (!rows_of(*frame, &rows) || !remember(*frame, rows, &before)) [[unlikely]] return (void)fail(out, "Memory ran out.");
    if (action.replace) {
      send_key({hardware::key::kA, hardware::modifier::kLeftControl});
      if (keys.keys.count() == 0) send_key({hardware::key::kDelete, 0});
    }
    ready = true;
  });
  if (!ready) return false;
  uint64_t done = 0;
  for (; done < keys.keys.count() && !(cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)); ++done) {
    const Key& k = keys.keys[done];
    bool sent = false;
    window_.locked([&] {
      Frame* frame = window_numbered(frame_number);
      if (!frame || !can_type(*frame)) return;
      send_key(k);
      sent = true;
    });
    if (!sent) break;
    // What a key sets off (a dialog that opens) decides where the next one goes.
    if (!text || k.usage == hardware::key::kEnter || k.usage == hardware::key::kTab) (void)window_.wait_for_handlers(kPatienceUs, own_lane());
  }
  out->clear();
  if (done < keys.keys.count()) {
    (void)(out->append("Stopped after ") && out->append_uint(done) && out->append(" of ") && out->append_uint(keys.keys.count()) && out->append(" keys, because the window no longer had the keyboard.") &&
           settle(action, frame_number, control_number, before, out));
    return false;
  }
  return out->append(text ? "Typed." : "Pressed.") && settle(action, frame_number, control_number, before, out);
}

bool AssistantApplications::close(const Action& action, String* out) {
  uint32_t number = 0;
  window_.locked([&] {
    Frame* frame = find_window(action.window, out);
    if (!frame) return;
    if (!frame->close_enabled()) return (void)fail(out, "This window cannot be closed now.");
    if (windows_.has_modal() && front() != frame) return (void)bring_to_front(*frame, out), (void)(out->empty() && out->append("A dialog must be answered first."));
    number = frame->serial();
    window_.close_popup();
    frame->close();
  });
  if (!number) return false;
  (void)window_.wait_for_handlers(kPatienceUs, own_lane());
  bool closed = false;
  window_.locked([&] {
    closed = window_numbered(number) == nullptr;
    const Frame* now = front();
    if (closed) return (void)out->append("Closed.");
    if (!now || now->serial() == number || !now->modal()) return (void)out->append("The window was asked to close, but it is still open.");
    (void)(out->append("The window is still open: it asks something first, in ") && append_number(out, now->serial()) && name_window(*now, out) && out->append("."));
    took_front_ = true;
  });
  return closed;
}

// --- Telling -----------------------------------------------------------------------------------------------

bool AssistantApplications::look(const Action& action, uint64_t most, String* out) {
  bool fine = false;
  window_.locked([&] {
    Frame* frame = find_window(action.window, out);
    if (!frame) return;
    List<Row> rows(allocator_);
    if (!rows_of(*frame, &rows)) [[unlikely]] return (void)fail(out, "Memory ran out.");
    const uint64_t start = action.start ? action.start : 1;
    const Point corner = frame->window_origin();
    uint64_t line = 0;
    bool more = false;
    if (!action.control.trimmed().empty()) {
      // One control, with everything about it.
      const Row* row = find_control(rows, action.control, out);
      if (!row) return;
      const Control& c = *row->control;
      ControlDescription d(allocator_, ControlDescription::kAll, most / 2);
      c.describe(&d);
      if (!d.complete()) [[unlikely]] return (void)fail(out, "Memory ran out.");
      const Point at = c.parent() ? c.window_origin() : Point{c.bounds().x, c.bounds().y};
      const Rect2D shown = area_on_show(c);
      fine = append_number(out, c.serial()) && row->call(out);
      if (start == 1) {
        fine = fine && out->append("\nenabled: ") && out->append(c.effectively_enabled() ? "yes" : "no") && out->append("\non show: ") && out->append(shown.width && shown.height ? "yes" : "no, it must be scrolled to") &&
               out->append("\nhas the keyboard: ") && out->append(window_.focus() && is_inside(&c, window_.focus()) ? "yes" : "no") && out->append("\nposition in the window: ") && out->append_int(at.x - corner.x) &&
               out->append(", ") && out->append_int(at.y - corner.y) && out->append("\nsize: ") && out->append_uint(c.bounds().width) && out->append(" x ") && out->append_uint(c.bounds().height);
        if (d.mark != Mark::None) fine = fine && out->append("\nstate: ") && out->append(d.mark == Mark::On ? "on" : "off");
        if (d.read_only) fine = fine && out->append("\nread-only: yes");
        if (d.has_range) fine = fine && out->append("\nrange: ") && out->append_int(d.lowest) && out->append(" to ") && out->append_int(d.highest);
        if (d.secret) fine = fine && out->append("\nvalue: a password, which is not told");
        if (d.has_value) fine = fine && out->append("\nvalue: ") && out->append(d.value);
        if (d.value_size > d.value.size()) fine = fine && out->append("\n[This is a part of it: there are ") && out->append_uint(d.value_size) && out->append(" bytes.]");
        if (d.parts.count()) fine = fine && out->append("\nitems:");
      }
      for (const Part& p : d.parts) {
        if (++line < start || !fine) continue;
        if (out->size() >= most) {
          more = true;
          break;
        }
        fine = out->append("\n") && append_part(p, line, out);
      }
    } else {
      fine = append_number(out, frame->serial()) && name_window(*frame, out) && out->append(":");
      for (const Row& r : rows) {
        if (++line < start || !fine) continue;
        if (out->size() >= most) {
          more = true;
          break;
        }
        const Control& c = *r.control;
        ControlDescription d(allocator_, ControlDescription::kAll, 120);
        c.describe(&d);
        fine = out->append("\n") && append_number(out, c.serial()) && r.call(out);
        if (d.secret) fine = fine && out->append(", a password");
        else if (d.has_value) fine = fine && out->append(", value ") && append_quoted(out, d.value, 120) && (d.value_size <= d.value.size() || out->append(" and more"));
        if (d.mark != Mark::None) fine = fine && out->append(d.mark == Mark::On ? " (on)" : " (off)");
        if (d.read_only) fine = fine && out->append(" (read-only)");
        if (!c.effectively_enabled()) fine = fine && out->append(" (disabled)");
        if (window_.focus() == &c) fine = fine && out->append(" (has the keyboard)");
        uint32_t told = 0;
        for (uint32_t i = 0; fine && i < d.parts.count() && told < kFewItems; ++i) {
          if (d.parts[i].from != Part::kItself) continue;
          ++told;
          fine = out->append("\n  ") && append_part(d.parts[i], uint64_t{i} + 1, out);
        }
        if (told < d.part_count) fine = fine && out->append("\n  ") && out->append_uint(d.part_count - told) && out->append(" more items: list_controls with control ") && out->append_uint(c.serial());
      }
      if (rows.count() == 0) fine = fine && out->append(" it has no controls.");
    }
    if (more) fine = fine && out->append("\n[There is more: use start ") && out->append_uint(line) && out->append(".]");
  });
  return fine;
}

// --- What the user is asked, and the way in ----------------------------------------------------------------

ai::IApplications::Consent AssistantApplications::check(const Action& action, ArrayView<const uint32_t> granted, String* question, uint32_t* grants) {
  Consent consent = Consent::Refused;
  *grants = 0;
  Keys keys(allocator_);
  const bool typing = action.kind == Action::Kind::Type || action.kind == Action::Kind::Press;
  if (typing && !parse_keys(action, &keys, question)) return Consent::Refused;
  window_.locked([&] {
    Frame* frame = find_window(action.window, question);
    if (!frame) return;
    const auto refuse = [&](StringView why) { (void)fail(question, why); };
    if (is_own(*frame)) return refuse("The assistant's own window cannot be used.");
    ControlDescription d(allocator_, 0, 0);
    for (uint32_t i = 0; i < frame->child_count(); ++i) frame->child(i)->describe(&d);
    if (d.foreign && action.kind != Action::Kind::Close) return refuse("That is the window of a Windows or Linux program: only the program knows what is in it, so it can be closed but not used.");
    const bool plain = application_of(*frame).plain;
    bool known = false;
    for (const uint32_t g : granted) known |= g == frame->serial();
    const bool looking = action.kind == Action::Kind::Look;
    if (known && (plain || looking)) {
      consent = Consent::NotNeeded;
      return;
    }
    question->clear();
    bool fine = true;
    if (plain) {
      fine = question->append("Let the assistant look at this window and use it (click, type, close it) until it has finished this answer?\n");
      *grants = frame->serial();
    } else if (looking) {
      fine = question->append("Let the assistant look at what this window shows, until it has finished this answer?\n");
      *grants = frame->serial();
    } else if (action.kind == Action::Kind::Close) {
      fine = question->append("Close this window?\n");
    } else {
      // Exactly what it will do.
      List<Row> rows(allocator_);
      String why(allocator_), what(allocator_);
      const Row* row = nullptr;
      StringView item;
      if (!rows_of(*frame, &rows)) [[unlikely]] return refuse("Memory ran out.");
      const bool named = !action.control.trimmed().empty();
      if (action.kind == Action::Kind::Click ? !resolve(rows, action, &row, &item, &why) : named && !(row = find_control(rows, action.control, &why))) {
        consent = Consent::Refused;
        (void)question->assign(why);
        return;
      }
      if (keys.told.size() > kMostAsked) return refuse("The text is too long: in this window the user is shown every text first, so type at most 400 characters at once.");
      if (!item.empty()) fine = append_quoted(&what, item) && what.append(" in ");
      fine = fine && (row ? row->call(&what) : what.append("what has the keyboard"));
      if (action.kind == Action::Kind::Click) {
        fine = fine && question->append(action.twice ? "Double-click " : action.button == Action::Button::Right ? "Right-click " : "Click ") && question->append(what);
        if (action.has_point) fine = fine && question->append(" at ") && question->append_int(action.x) && question->append(", ") && question->append_int(action.y);
      } else {
        fine = fine && question->append(action.kind == Action::Kind::Press ? "Press " : action.replace ? "Replace the text with " : "Type ") && append_quoted(question, keys.told, kMostAsked + 1) && question->append(" in ") &&
               question->append(what);
      }
      fine = fine && question->append(" of this window?\n");
    }
    if (!fine || !name_window(*frame, question)) [[unlikely]] return refuse("Memory ran out.");
    consent = Consent::Ask;
  });
  return consent;
}

bool AssistantApplications::run(const Action& action, uint64_t most, const bool* cancel, String* out) {
  out->clear();
  // (the question was asked about the same window; still, what can never be done is never done)
  bool fine = true;
  window_.locked([&] {
    const Frame* frame = find_window(action.window, out);
    fine = frame && (!is_own(*frame) || fail(out, "The assistant's own window cannot be used."));
  });
  if (!fine) return false;
  switch (action.kind) {
    case Action::Kind::Look: return look(action, most, out);
    case Action::Kind::Click: return click(action, out);
    case Action::Kind::Type:
    case Action::Kind::Press: return type(action, cancel, out);
    case Action::Kind::Close: return close(action, out);
  }
  return false;
}

}  // namespace desktop
