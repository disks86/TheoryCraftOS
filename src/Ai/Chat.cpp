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

#include "Ai/Chat.hpp"

namespace ai {

namespace {

// U+E000, for private use: it stands inside the marks found in what people say, so that they are no marks any more, and is taken out again when the text has
// been through the template. One that was in the text itself is dropped.
constexpr char kCut[] = "\xEE\x80\x80";

// U+E001: the place of an attachment, in the same way.
constexpr char kPlace[] = "\xEE\x80\x81";

constexpr char kPlainTemplate[] =
    "{% for m in messages %}<|im_start|>{{ m.role }}\n{{ m.content }}<|im_end|>\n{% endfor %}{% if add_generation_prompt %}<|im_start|>assistant\n{% endif %}";

constexpr uint64_t kNowhere = StringView::npos;

bool is_blank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }

// Appends `text` with every mark of the model's in it cut apart.
bool append_guarded(const Tokenizer& tokenizer, StringView text, String* out) {
  while (!text.empty()) {
    if (text.size() >= 3 && (text.first(3) == StringView(kCut, 3) || text.first(3) == StringView(kPlace, 3))) {
      text = text.without_prefix(3);
      continue;
    }
    const uint64_t mark = tokenizer.special_length(text);
    if (!out->push_back(text[0])) [[unlikely]] return false;
    text = text.without_prefix(1);
    if (mark > 1 && !out->append(StringView(kCut, 3))) [[unlikely]] return false;
  }
  return true;
}

// The bytes at the end of `s` that may be the start of `mark`.
uint64_t partial(StringView s, StringView mark) {
  uint64_t n = mark.size() - 1 < s.size() ? mark.size() - 1 : s.size();
  while (n > 0 && !(s.without_prefix(s.size() - n) == mark.first(n))) --n;
  return n;
}

// The bytes at the end of `s` that are the start of a character whose rest is missing.
uint64_t unfinished_character(StringView s) {
  for (uint64_t back = 1; back <= 3 && back <= s.size(); ++back) {
    const uint8_t c = static_cast<uint8_t>(s[s.size() - back]);
    if ((c & 0xC0) == 0x80) continue;
    const uint32_t length = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    return length > back ? back : 0;
  }
  return 0;
}

constexpr StringView kThink = "<think>", kEndThink = "</think>", kCall = "<tool_call>", kEndCall = "</tool_call>";
constexpr StringView kOpenCalls[] = {"<|tool_call|>", "[TOOL_CALLS]", "<|python_tag|>"};

}  // namespace

bool Attachment::kind_of(StringView name, Kind* out) {
  constexpr StringView kPictures[] = {"png", "jpg", "jpeg", "bmp", "gif", "qoi", "tga", "tif", "tiff", "webp", "ppm", "pnm", "ico"};
  constexpr StringView kSounds[] = {"wav", "mp3", "ogg", "flac", "opus", "aac", "m4a", "aif", "aiff", "au", "oga"};
  const uint64_t dot = name.rfind('.');
  if (dot == kNowhere) return false;
  const StringView extension = name.without_prefix(dot + 1);
  bool picture = false, sound = false;
  for (const StringView e : kPictures) picture |= e.equals_ignore_case(extension);
  for (const StringView e : kSounds) sound |= e.equals_ignore_case(extension);
  *out = sound ? Kind::Sound : Kind::Picture;
  return picture || sound;
}

Value message_to_value(allocators::IAllocator& allocator, const ChatMessage& message) {
  Value v = Value::object(allocator);
  constexpr const char* kRoles[] = {"user", "assistant", "tool"};
  bool ok = v.set_text("role", kRoles[static_cast<uint32_t>(message.role)]) && v.set_text("text", message.text);
  if (!message.thinking.empty()) ok = ok && v.set_text("thinking", message.thinking);
  if (!message.tool.empty()) ok = ok && v.set_text("tool", message.tool);
  if (message.failed) ok = ok && v.set("failed", Value::boolean(true));
  if (message.attachments.count()) {
    Value files = Value::array(allocator);
    for (const Attachment& a : message.attachments.view()) {
      Value file = Value::object(allocator);
      ok = ok && file.set_text("kind", a.kind == Attachment::Kind::Sound ? "sound" : "picture") && file.set_text("name", a.name) && file.set_text("file", a.file) && (!a.failed || file.set("failed", Value::boolean(true))) &&
           files.push(file);
    }
    ok = ok && v.set("attachments", files);
  }
  if (message.calls.count()) {
    Value calls = Value::array(allocator);
    for (const ToolCall& c : message.calls.view()) {
      Value call = Value::object(allocator);
      ok = ok && call.set_text("name", c.name) && call.set("arguments", c.arguments) && call.set_text("raw", c.raw) && calls.push(call);
    }
    ok = ok && v.set("calls", calls);
  }
  return ok ? v : Value();
}

bool message_from_value(allocators::IAllocator& allocator, const Value& value, ChatMessage* out) {
  const StringView role = value.get("role").as_text();
  if (!value.is_object() || !value.get("text").is_text()) [[unlikely]] return false;
  if (role == "user") out->role = ChatMessage::Role::User;
  else if (role == "assistant") out->role = ChatMessage::Role::Assistant;
  else if (role == "tool") out->role = ChatMessage::Role::Tool;
  else return false;
  out->failed = value.get("failed").as_bool();
  if (!out->text.assign(value.get("text").as_text()) || !out->thinking.assign(value.get("thinking").as_text()) || !out->tool.assign(value.get("tool").as_text())) [[unlikely]] return false;
  const Value& files = value.get("attachments");
  for (uint64_t i = 0; files.is_array() && i < files.size(); ++i) {
    Attachment a(allocator);
    const Value& file = files.at(i);
    a.kind = file.get("kind").as_text() == "sound" ? Attachment::Kind::Sound : Attachment::Kind::Picture;
    if (!a.name.assign(file.get("name").as_text()) || !a.file.assign(file.get("file").as_text())) [[unlikely]] return false;
    a.failed = file.get("failed").as_bool() || a.file.empty();
    if (!out->attachments.push_back(util::move(a))) [[unlikely]] return false;
  }
  const Value& calls = value.get("calls");
  for (uint64_t i = 0; calls.is_array() && i < calls.size(); ++i) {
    ToolCall call(allocator);
    call.arguments = calls.at(i).get("arguments");
    if (!call.name.assign(calls.at(i).get("name").as_text()) || !call.raw.assign(calls.at(i).get("raw").as_text()) || !out->calls.push_back(util::move(call))) [[unlikely]] return false;
  }
  return true;
}

// --- PromptWriter -----------------------------------------------------------

bool PromptWriter::load(const GgufFile& file, const Tokenizer& tokenizer, String* error) {
  const StringView text = file.text("tokenizer.chat_template");
  const StringView source = text.empty() ? StringView(kPlainTemplate) : text;
  if (tokenizer.begin_token() != kNoToken && !begin_.assign(tokenizer.bytes(tokenizer.begin_token()))) [[unlikely]] return false;
  if (tokenizer.end_token() != kNoToken && !end_.assign(tokenizer.bytes(tokenizer.end_token()))) [[unlikely]] return false;
  String why(allocator_);
  if (!template_.parse(source, &why)) {
    (void)(error->assign("The model's prompt format cannot be read (") && error->append(why) && error->append(")."));
    return false;
  }
  supports_tools_ = source.find("tools") != kNowhere;
  names_calls_ = source.find("tool_calls") != kNowhere;
  supports_thinking_ = source.find("enable_thinking") != kNowhere;
  knows_pictures_ = source.find("'image'") != kNowhere || source.find("\"image\"") != kNowhere;
  wants_lists_ = knows_pictures_ && source.find("is string") == kNowhere;
  return true;
}

// A message's words, or the list of its parts: a place for each of the `pictures` in it, and the words.
static bool set_content(allocators::IAllocator& allocator, StringView text, uint32_t pictures, bool list, Value* message) {
  if (!list) return message->set_text("content", text);
  Value parts = Value::array(allocator), words = Value::object(allocator);
  for (uint32_t i = 0; i < pictures; ++i) {
    Value picture = Value::object(allocator);
    if (!picture.set_text("type", "image") || !parts.push(picture)) [[unlikely]] return false;
  }
  return words.set_text("type", "text") && words.set_text("text", text) && parts.push(words) && message->set("content", parts);
}

bool PromptWriter::variables(const Request& request, const Tokenizer& tokenizer, bool system_apart, Value* out) const {
  Value root = Value::object(allocator_), messages = Value::array(allocator_);
  String text(allocator_), system(allocator_);
  bool ok = append_guarded(tokenizer, request.system, &system);
  if (system_apart && !system.empty()) {
    Value m = Value::object(allocator_);
    ok = ok && m.set_text("role", "system") && set_content(allocator_, system, 0, wants_lists_, &m) && messages.push(m);
  }
  bool first = true;
  for (const UniquePointer<ChatMessage>& entry : request.messages) {
    const ChatMessage& message = *entry;
    if (!ok) [[unlikely]] return false;
    Value m = Value::object(allocator_);
    text.clear();
    if (first && !system_apart && !system.empty()) ok = text.append(system) && text.append("\n\n");
    first = false;
    uint32_t pictures = 0;
    for (const Attachment& a : message.attachments.view()) {      // (first what there is to see or hear, then what is said about it)
      const bool picture = a.kind == Attachment::Kind::Picture;
      if (request.takes(a)) {
        pictures += picture;
        ok = ok && text.append(StringView(kPlace, 3));
      } else {
        ok = ok && text.append(picture ? "[A picture, \"" : "[A recording, \"") && append_guarded(tokenizer, a.name, &text) && text.append(a.failed ? "\", which cannot be opened]\n" : "\", which you cannot perceive]\n");
      }
    }
    ok = ok && append_guarded(tokenizer, message.text, &text);
    switch (message.role) {
      case ChatMessage::Role::User: ok = ok && m.set_text("role", "user"); break;
      case ChatMessage::Role::Tool: ok = ok && m.set_text("role", "tool") && m.set_text("name", message.tool); break;
      case ChatMessage::Role::Assistant: {
        ok = ok && m.set_text("role", "assistant");
        if (!message.thinking.empty()) {
          String thinking(allocator_);
          ok = ok && append_guarded(tokenizer, message.thinking, &thinking) && m.set_text("reasoning_content", thinking);
        }
        Value calls = Value::array(allocator_);
        for (const ToolCall& call : message.calls.view()) {
          // (a template that knows no calls, or something the model wrote that is none, is given the words themselves)
          if (!names_calls_ || call.name.empty()) {
            ok = ok && text.append(call.raw);
            continue;
          }
          Value c = Value::object(allocator_), function = Value::object(allocator_);
          ok = ok && function.set_text("name", call.name) && function.set("arguments", call.arguments) && c.set_text("type", "function") && c.set("function", function) && calls.push(c);
        }
        if (calls.size()) ok = ok && m.set("tool_calls", calls);
        break;
      }
    }
    ok = ok && set_content(allocator_, text, pictures, wants_lists_ || (knows_pictures_ && pictures), &m) && messages.push(m);
  }
  ok = ok && root.set("messages", messages) && root.set("add_generation_prompt", Value::boolean(true)) && root.set_text("bos_token", begin_) && root.set_text("eos_token", end_);
  if (supports_thinking_) ok = ok && root.set("enable_thinking", Value::boolean(request.think));
  if (request.tools.is_array() && request.tools.size()) ok = ok && root.set("tools", request.tools);
  *out = root;
  return ok;
}

bool PromptWriter::write(const Request& request, const Tokenizer& tokenizer, List<TokenId>* out, bool* thinking, String* error) const {
  String text(allocator_), why(allocator_);
  bool done = false;
  for (uint32_t attempt = 0; attempt < 2 && !done; ++attempt) {      // (some models have no place for instructions: their template refuses them, and they go in front of the first message)
    Value root;
    if (!variables(request, tokenizer, attempt == 0, &root)) [[unlikely]] {
      (void)error->assign("There is not enough memory for this conversation.");
      return false;
    }
    done = template_.render(root, request.now, &text, &why);
    if (request.system.empty()) break;
  }
  if (!done) {
    (void)(error->assign("The model's prompt format refused this conversation (") && error->append(why) && error->append(")."));
    return false;
  }
  out->clear();
  StringView rest = text;
  // (the begin token is put in front if the model wants one and its template does not write it)
  bool ok = !tokenizer.wants_begin_token() || tokenizer.begin_token() == kNoToken || (rest.size() >= begin_.size() && rest.first(begin_.size()) == begin_.view()) || out->push_back(tokenizer.begin_token());
  // The attachments that have a place, in order.
  List<const Attachment*> places(allocator_);
  for (const UniquePointer<ChatMessage>& m : request.messages)
    for (const Attachment& a : m->attachments.view()) ok = ok && (!request.takes(a) || places.push_back(&a));
  uint64_t placed = 0;
  while (ok && !rest.empty()) {
    uint64_t cut = 0;      // the next of the two characters that stand for something
    while (cut < rest.size() && !rest.without_prefix(cut).starts_with(StringView(kCut, 3)) && !rest.without_prefix(cut).starts_with(StringView(kPlace, 3))) ++cut;
    StringView piece = rest.first(cut);
    rest = rest.without_prefix(cut);
    uint64_t here = 0;
    while (rest.starts_with(StringView(kPlace, 3))) ++here, rest = rest.without_prefix(3);
    // (what the template wrote in the pictures' place goes: their tokens say that themselves)
    for (uint64_t i = 0; i < here && !request.picture_word.empty() && piece.ends_with(request.picture_word); ++i) piece = piece.without_suffix(request.picture_word.size());
    ok = tokenizer.encode(piece, true, out);
    for (; ok && here; --here, ++placed) ok = placed < places.count() && request.place(request.context, *places[placed], out);
    if (rest.starts_with(StringView(kCut, 3))) rest = rest.without_prefix(3);
  }
  if (!ok) [[unlikely]] {
    (void)error->assign("There is not enough memory for this conversation.");
    return false;
  }
  const StringView end = text.view().trimmed();
  *thinking = end.size() >= kThink.size() && end.without_prefix(end.size() - kThink.size()) == kThink;
  return true;
}

// --- AnswerReader -----------------------------------------------------------

bool AnswerReader::knows(StringView control) {
  bool known = control == kThink || control == kEndThink || control == kCall || control == kEndCall;
  for (const StringView mark : kOpenCalls) known |= control == mark;
  return known;
}

bool AnswerReader::drop(uint64_t bytes) {
  String rest(allocator_);
  if (!rest.assign(held_.view().without_prefix(bytes))) [[unlikely]] return false;
  held_ = util::move(rest);
  return true;
}

// One call, or an array of them, out of `inside`. What is none is kept as a call without a name, so that the model can be told.
bool AnswerReader::take_calls(StringView raw, StringView inside) {
  Value calls = parse_json(allocator_, inside.trimmed());
  if (calls.is_object()) {
    Value list = Value::array(allocator_);
    if (!list.push(calls)) [[unlikely]] return false;
    calls = list;
  }
  const uint64_t count = calls.is_array() ? calls.size() : 0;
  for (uint64_t i = 0; i < (count ? count : 1); ++i) {
    ToolCall call(allocator_);
    const Value& item = calls.at(i).get("function").is_object() ? calls.at(i).get("function") : calls.at(i);
    const Value& arguments = item.has("arguments") ? item.get("arguments") : item.get("parameters");
    call.arguments = arguments.is_text() ? parse_json(allocator_, arguments.as_text()) : arguments;
    if (!call.arguments.is_object()) call.arguments = Value::object(allocator_);
    if (!call.name.assign(item.get("name").as_text()) || (i == 0 && !call.raw.assign(raw)) || !message_.calls.push_back(util::move(call))) [[unlikely]] return false;
  }
  return true;
}

// Deals with the front of held_. *more: there may be more to do with what is left.
bool AnswerReader::step(bool last, bool* more) {
  *more = false;
  const StringView held = held_;
  if (held.empty()) return true;
  if (state_ == State::Start) {
    uint64_t blanks = 0;
    while (blanks < held.size() && is_blank(held[blanks])) ++blanks;
    if (blanks == held.size()) return last ? drop(blanks) : true;
    state_ = tools_ && held[blanks] == '{' ? State::Json : State::Text;
    *more = true;
    return drop(blanks);
  }
  if (state_ == State::Text) {
    // The first mark in it; without one, everything but what may be the start of one.
    StringView found;
    uint64_t at = kNowhere, keep = last ? 0 : unfinished_character(held);
    const auto look_for = [&](StringView mark) {
      const uint64_t here = held.find(mark), open = last ? 0 : partial(held, mark);
      if (here < at) at = here, found = mark;
      keep = open > keep ? open : keep;
    };
    look_for(kThink), look_for(kCall);
    for (const StringView mark : kOpenCalls) look_for(mark);
    const uint64_t shown = at == kNowhere ? held.size() - keep : at;
    if (!message_.text.append(held.first(shown))) [[unlikely]] return false;
    if (at == kNowhere) return drop(shown);
    state_ = found == kThink ? State::Thought : found == kCall ? State::Call : State::OpenCall;
    *more = true;
    return drop(found == kThink ? at + kThink.size() : at);
  }
  if (state_ == State::Thought) {
    const uint64_t at = held.find(kEndThink), open = partial(held, kEndThink), broken = unfinished_character(held);
    StringView shown = held.first(at != kNowhere ? at : last ? held.size() : held.size() - (open > broken ? open : broken));
    const uint64_t taken = shown.size();
    while (message_.thinking.empty() && !shown.empty() && is_blank(shown[0])) shown = shown.without_prefix(1);
    if (!message_.thinking.append(shown)) [[unlikely]] return false;
    if (at == kNowhere && !last) return drop(taken);
    uint64_t end = message_.thinking.size();      // (it is over: the blanks behind it are none of it)
    while (end > 0 && is_blank(message_.thinking.view()[end - 1])) --end;
    message_.thinking.truncate(end);
    if (at == kNowhere) return drop(taken);
    state_ = State::Start;
    *more = true;
    return drop(at + kEndThink.size());
  }
  if (state_ == State::Call) {
    const uint64_t end = held.find(kEndCall);
    if (end == kNowhere && !last) return true;
    const uint64_t all = end == kNowhere ? held.size() : end + kEndCall.size();
    if (!take_calls(held.first(all), held.first(end == kNowhere ? all : end).without_prefix(kCall.size()))) [[unlikely]] return false;
    state_ = State::Start;
    *more = end != kNowhere;
    return drop(all);
  }
  if (!last) return true;
  if (state_ == State::OpenCall) {
    uint64_t mark = 0;
    for (const StringView m : kOpenCalls)
      if (held.size() >= m.size() && held.first(m.size()) == m) mark = m.size();
    return take_calls(held, held.without_prefix(mark)) && drop(held.size());
  }
  const Value v = parse_json(allocator_, held.trimmed());      // Json
  const bool call = v.get("name").is_text() && (v.get("parameters").is_object() || v.get("arguments").is_object());
  return (call ? take_calls(held, held) : message_.text.append(held)) && drop(held.size());
}

bool AnswerReader::add(StringView bytes) {
  bool more = true;
  if (!held_.append(bytes)) [[unlikely]] return false;
  while (more)
    if (!step(false, &more)) [[unlikely]] return false;
  return true;
}

bool AnswerReader::finish() {
  bool more = true;
  while (more)
    if (!step(true, &more)) [[unlikely]] return false;
  while (!message_.text.empty() && is_blank(message_.text.view()[message_.text.size() - 1])) message_.text.truncate(message_.text.size() - 1);
  return true;
}

}  // namespace ai
