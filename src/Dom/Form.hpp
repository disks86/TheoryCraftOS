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

// Forms: what the elements <form>, <input>, <button>, <select>, <option>, <textarea>, <fieldset> and <output> hold and how they behave, apart from how they
// look (Renderer.cpp) or how a page reacts to them (Page.cpp).
//
// A control has two kinds of value, as in HTML: the one in the markup (the value attribute, the text of a <textarea>, the selected / checked attributes) and
// the one the user or a script gave it since. The second is kept in the node (Node::form_state says which controls have one; a changed text is in Node::data),
// so reset() can go back to the first, and the :checked, :focus, :valid ... selectors can see the state.
//
//   values       get_value() / set_value() as the `value` property reads and writes them (a number field is sanitized, a checkbox's is "on" without a value
//                attribute, a select's is its selected option's); is_checked() / set_checked() (radio buttons of a group clear each other); options of a select.
//   reset        reset_control() / reset_form(): back to what the markup says.
//   submission   form_entries() lists what a submit sends (disabled controls, unnamed ones, unchecked boxes and the buttons that were not pressed are left
//                out); encode_urlencoded() / encode_multipart() / encode_plain() make the three bodies of enctype.
//   validity     validity() says which constraints a control breaks (required, type email / url / number, pattern, minlength, maxlength, min, max, step);
//                validation_message() is what a browser tells the user. pattern is a small regular expression matcher (regex_match()) - the script engine has none.
#pragma once
#include "Dom/Dom.hpp"
#include "Dom/LegacyEncodings.hpp"

namespace dom {

enum FormStateBit : uint16_t {
  kFormValueDirty = 1,     // the value was changed (a text field's text is in Node::data)
  kFormCheckedDirty = 2,   // the checkedness / selectedness was changed (kFormChecked is it)
  kFormChecked = 4,
  kFormFocused = 8,
  kFormFocusRing = 256,    // ... and it was reached with the keyboard: the focus is drawn around it
  kFormIndeterminate = 64, // a checkbox in neither state
  kFormModal = 32,         // a <dialog> opened with showModal()
  kFormFullscreen = 128,   // the element that is displayed fullscreen (the Fullscreen API)
  kFormEdited = 16,        // the user typed in it (that is what makes maxlength / minlength count)
};

enum class InputType : uint8_t {
  Text, Search, Tel, Url, Email, Password, Number, Range, Date, Time, DateTimeLocal, Month, Week, Color, Checkbox, Radio, File, Hidden, Image, Button, Submit, Reset
};
InputType input_type(const Node* input);   // from the type attribute (text when it is missing or not a type)
bool is_text_field(InputType type);        // shows text that is typed (all but the buttons, boxes, range, color, file and hidden)

// The elements a form lists as its controls (input, button, select, textarea, fieldset, output).
bool is_listed_control(const Node* n);
// Those whose value a submit sends (input, button, select, textarea).
bool is_submittable(const Node* n);
bool is_button(const Node* n);   // <button>, <input type=submit / reset / button / image>
bool is_submit_button(const Node* n);
bool is_reset_button(const Node* n);
// The form a control belongs to: the one the form attribute names, else the nearest <form> above it. nullptr if none.
Node* form_owner(const Node* control);
// The controls of a form, in tree order (those inside it, and those elsewhere that name it with their form attribute).
void form_controls(const Node* form, List<Node*>* out);
bool is_disabled(const Node* control);   // its own disabled attribute, or a disabled <fieldset> around it (outside its first <legend>)
bool is_read_only(const Node* control);
// What can have the focus: a control that is not disabled or hidden, a link, and any element with a tabindex.
bool is_focusable(const Node* n);
// Where the Tab key goes: the positive tabindex values first, from the lowest (1 ...), then 0, the elements in the order of the document; -1: it passes by.
int32_t tab_order(const Node* n);

// --- Values
void get_value(const Node* control, String* out);
// Sets what the control holds; `sanitize` brings it to what the type allows (the typing of the user does not: "-" is on its way to a number).
bool set_value(Node* control, StringView value, bool sanitize = true);
void default_value(const Node* control, String* out);   // what the markup says
// For a checkbox or radio button, and for an <option> (its selectedness).
bool is_checked(const Node* n);
void set_checked(Node* n, bool checked);
// The checked radio button of the group of `radio` (which may be `radio` itself), or nullptr.
Node* checked_radio_of_group(Node* radio);
// True if a radio button of the group of `radio` is checked.
bool radio_group_has_checked(const Node* radio);

void select_options(const Node* select, List<Node*>* out);   // the <option>s of a select (also those in an <optgroup>)
void option_value(const Node* option, String* out);          // its value attribute, else its text
void option_text(const Node* option, String* out);           // its text, white space collapsed
bool select_is_list(const Node* select);                     // multiple, or size above 1: shown as a list
int32_t selected_index(const Node* select);                  // -1 if none
void set_selected_index(Node* select, int32_t index);
void select_all_off(Node* select);

void reset_control(Node* control);
void reset_form(Node* form);

// --- Text selection (a text field or textarea; positions are bytes of the value)
// The selection and where the caret is, kept within the text. start <= end; the caret is one of them.
void get_selection(const Node* control, uint32_t* start, uint32_t* end, uint32_t* caret);
void set_selection(Node* control, uint32_t start, uint32_t end);   // the caret goes to the end of it
void place_caret(Node* control, uint32_t anchor, uint32_t caret);  // what is between them is selected, whichever comes first
// The word (or the spaces, or the signs) at a place of a text.
void word_around(StringView text, uint32_t at, uint32_t* start, uint32_t* end);
// Where the caret goes by a word to the left (-1) or right (+1): to the start of one.
uint32_t word_step(StringView text, uint32_t at, int direction);
// Replaces the selection with `text` (inserts it at the caret if nothing is selected); the caret goes after it. The user typed it (maxlength counts).
bool replace_selection(Node* control, StringView text, bool user = true);
// Backspace (direction -1) and Delete (+1): removes the selection, else the character before / after the caret.
bool delete_selection(Node* control, int direction);
// Moves the caret by `delta` characters (INT32_MIN: to the start, INT32_MAX: to the end); `extend` keeps the other end of the selection where it was.
void move_caret(Node* control, int32_t delta, bool extend);

// --- Files (a file input holds what was chosen: name, type and bytes)
bool add_file(Node* input, StringView name, StringView type, ConstByteView bytes, bool replace);
uint32_t file_count(const Node* input);
bool file_at(const Node* input, uint32_t index, StringView* name, StringView* type, StringView* bytes);
void clear_files(Node* input);

// --- Submission
struct Entry {
  explicit Entry(allocators::IAllocator& a) : name(a), value(a), filename(a), content_type(a) {}
  String name, value;   // (a file: value is its bytes)
  bool file = false;
  String filename, content_type;
};
// What submitting `form` with `submitter` (a button, or nullptr) sends. False if memory ran out.
bool form_entries(const Node* form, const Node* submitter, List<Entry>* out);
// The name of the window a link or form shows its page in: the element's own `target`, else that of the first <base target> of the document ("" for neither).
StringView browsing_target(const Node* element);
// Whether the window a link or form opens has no opener: rel has noopener or noreferrer, or (without rel=opener) the target is _blank.
bool opens_without_opener(const Node* element);
bool encode_urlencoded(const List<Entry>& entries, String* out);
bool encode_urlencoded(const List<Entry>& entries, Encoding encoding, String* out);   // the bytes in that encoding ("&#NNN;" for what it cannot hold)                              // name=value&name=value, as application/x-www-form-urlencoded
bool encode_multipart(const List<Entry>& entries, StringView boundary, String* out);          // multipart/form-data
bool encode_plain(const List<Entry>& entries, String* out);
// Date and time fields. The value as a number: days since 1970-01-01 (date), months since January 1970 (month), weeks since the one 1970-01-01 is in (week),
// milliseconds since midnight (time) or since 1970-01-01 (datetime-local). False if the text is not a valid value of the type, or the number out of the years 1 to 9999.
bool is_date_type(InputType type);
bool date_number(InputType type, StringView text, int64_t* out);
bool date_text(InputType type, int64_t number, String* out);
int64_t date_step(const Node* input);   // the step attribute in the same unit (0: any)
double date_scale(InputType type);      // what that number is multiplied with for valueAsNumber
// What such a field shows: its value, with the letters of the pattern (yyyy-mm-dd) where nothing has been filled in yet. A value that is not complete is kept like that.
StringView date_pattern(InputType type);   // empty for the other types
bool date_shown(const Node* input, String* out);
// The parts of that text that are filled in one at a time (the year, the month ...): where they are in it and the numbers that can be in them. Returns how many.
struct DatePart {
  uint32_t start = 0, end = 0;
  int32_t low = 0, high = 0;
  int32_t step = 1;          // what the arrow keys move it by
  bool year = false;
};
constexpr uint32_t kMostDateParts = 7;
uint32_t date_parts(const Node* input, StringView shown, DatePart out[kMostDateParts]);
// The part the caret of the field is in.
uint32_t date_part_at(const DatePart* parts, uint32_t count, uint32_t caret);
// Fills in a part with a number (held within what can be in it), or empties it (-1). The text stays in the field while parts of it are empty, but is no value.
// False if nothing changed or memory ran out.
bool set_date_part(Node* input, uint32_t part, int32_t number);
int32_t date_part_number(StringView shown, const DatePart& part);   // -1: it is empty
// The value `steps` steps away, within min and max; false if the field is not one of those or the value is not valid.
bool step_date(Node* input, int32_t steps);
bool valid_date_text(InputType type, StringView text);
// The value scripts and forms get: while what is typed in a number, date or time field is not (yet) one, that is empty.
void get_settled_value(const Node* control, String* out);
bool url_encode(StringView text, String* out);                                                // one component (space is "+")

// --- Validity
enum ValidityBit : uint32_t {
  kValueMissing = 1, kTypeMismatch = 2, kPatternMismatch = 4, kTooLong = 8, kTooShort = 16, kRangeUnderflow = 32, kRangeOverflow = 64, kStepMismatch = 128,
  kBadInput = 256, kCustomError = 512,
};
// Lets the page say which controls a script called setCustomValidity() on.
struct ValidityHooks {
  bool (*has_custom_error)(void* context, const Node* control) = nullptr;
  void* context = nullptr;
  // The states of a control that is barred from validation too (disabled, read-only): a ValidityState tells them, :invalid and submission do not ask.
  bool even_if_barred = false;
};
bool will_validate(const Node* control);   // is subject to constraints (not disabled, read-only, hidden, or a plain button)
uint32_t validity(const Node* control, const ValidityHooks* hooks = nullptr);
// What to tell the user about a control that breaks a constraint ("" if it breaks none).
bool validation_message(const Node* control, uint32_t flags, String* out);
// The first control of the form that breaks one (nullptr if the form is valid).
Node* first_invalid(const Node* form, const ValidityHooks* hooks = nullptr);

// --- Small tools
// Does the whole of `text` match the regular expression? (Literals, ., classes [a-z], \d \w \s and their capitals, groups, |, * + ? {n,m}, ^ and $. A
// pattern that cannot be read, or is too costly, matches.)
bool regex_match(StringView pattern, StringView text);
bool parse_number(StringView text, double* out);
void format_number(double value, String* out);
// Moves a number or range field up or down by `steps` of its step (false if it is not one).
bool step_value(Node* input, int32_t steps);

}  // namespace dom
