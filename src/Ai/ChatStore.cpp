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

#include "Ai/ChatStore.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Move.hpp"

namespace ai {

namespace shared = desktop::appman;      // (the installers' helpers for folders and small files)
namespace layout = filesystem::layout;
using filesystem::Status;

namespace {
constexpr uint64_t kMaxSettings = 1 << 20, kMaxChat = 64 << 20;
constexpr uint64_t kTitleLength = 60;

constexpr uint64_t kCopyPiece = 1 << 20;

// The number in "<number>.json"; 0: it is no conversation's name.
uint64_t number_in(StringView name) {
  if (!name.ends_with(".json") || name.size() <= 5 || name.size() > 5 + 18) return 0;
  uint64_t n = 0;
  for (const char c : name.without_suffix(5)) {
    if (static_cast<uint32_t>(c - '0') >= 10) return 0;
    n = n * 10 + static_cast<uint64_t>(c - '0');
  }
  return n;
}
}  // namespace

bool replace_text_file(filesystem::IFileSystem& files, allocators::IAllocator& allocator, StringView path, StringView text) {
  String fresh(allocator);
  if (!fresh.assign(path) || !fresh.append(".new") || !shared::write_text_file(files, fresh, text)) [[unlikely]] return false;
  const Status old = files.remove(path);
  return (old == Status::Ok || old == Status::NotFound) && files.rename(fresh, path) == Status::Ok;
}

// Reads a file replace_text_file() writes: if it stopped between the two steps, the new one is there under its other name.
static bool read_replaced(filesystem::IFileSystem& files, allocators::IAllocator& allocator, StringView path, uint64_t limit, String* out) {
  if (shared::read_text_file(files, allocator, path, limit, out)) return true;
  String fresh(allocator);
  return fresh.assign(path) && fresh.append(".new") && shared::read_text_file(files, allocator, fresh, limit, out);
}

bool AssistantSettings::copy_from(const AssistantSettings& other) {
  context = other.context, device_memory = other.device_memory, only_processor = other.only_processor, think = other.think, tools = other.tools;
  return model.assign(other.model) && instructions.assign(other.instructions);
}

bool ChatStore::load_settings(AssistantSettings* out) {
  String text(allocator_);
  if (!read_replaced(files_, allocator_, layout::kAssistantSettings, kMaxSettings, &text)) return true;      // (none yet)
  const Value v = parse_json(allocator_, text);
  if (!v.is_object()) return true;
  const AssistantSettings first(allocator_);
  const int64_t context = v.get("context").as_int(first.context), memory = v.get("device_memory").as_int(0);
  out->context = static_cast<uint32_t>(context < kMinContext ? kMinContext : context > kMaxContext ? kMaxContext : context);
  out->device_memory = memory > 0 ? static_cast<uint64_t>(memory) : 0;
  out->only_processor = v.get("only_processor").as_bool(first.only_processor);
  out->think = v.get("think").as_bool(first.think);
  out->tools.files = v.get("tools").get("files").as_bool(first.tools.files);
  out->tools.applications = v.get("tools").get("applications").as_bool(first.tools.applications);
  out->tools.web = v.get("tools").get("web").as_bool(first.tools.web);
  out->tools.comfyui = v.get("tools").get("comfyui").as_bool(first.tools.comfyui);
  return out->model.assign(v.get("model").as_text()) && out->instructions.assign(v.get("instructions").as_text());
}

bool ChatStore::save_settings(const AssistantSettings& settings) {
  Value v = Value::object(allocator_), tools = Value::object(allocator_);
  String text(allocator_);
  return tools.set("files", Value::boolean(settings.tools.files)) && tools.set("applications", Value::boolean(settings.tools.applications)) && tools.set("web", Value::boolean(settings.tools.web)) &&
         tools.set("comfyui", Value::boolean(settings.tools.comfyui)) &&
         v.set_text("model", settings.model) && v.set_text("instructions", settings.instructions) && v.set("context", Value::integer(settings.context)) &&
         v.set("device_memory", Value::integer(static_cast<int64_t>(settings.device_memory))) && v.set("only_processor", Value::boolean(settings.only_processor)) &&
         v.set("think", Value::boolean(settings.think)) && v.set("tools", tools) && write_json(v, JsonStyle{2, false}, &text) && shared::make_folders(files_, layout::kAssistantFolder) &&
         replace_text_file(files_, allocator_, layout::kAssistantSettings, text);
}

bool ChatStore::path_of(uint64_t number, String* out) const { return out->assign(layout::kAssistantChats) && out->append("/") && out->append_uint(number) && out->append(".json"); }

bool ChatStore::load() {
  chats_.clear();
  String path(allocator_), text(allocator_);
  if (!path.assign(layout::kAssistantChats) || !path.append("/index.json")) [[unlikely]] return false;
  if (!read_replaced(files_, allocator_, path, kMaxSettings * 8, &text)) return rebuild();
  const Value list = parse_json(allocator_, text);
  if (!list.is_array()) return rebuild();
  for (uint64_t i = 0; i < list.size(); ++i) {
    ChatSummary c(allocator_);
    const int64_t number = list.at(i).get("number").as_int(), changed = list.at(i).get("changed").as_int();
    if (number <= 0) return rebuild();
    c.number = static_cast<uint64_t>(number), c.changed = changed > 0 ? static_cast<uint64_t>(changed) : 0;
    if (!c.title.assign(list.at(i).get("title").as_text()) || !chats_.push_back(util::move(c))) [[unlikely]] return false;
  }
  return true;
}

bool ChatStore::rebuild() {
  chats_.clear();
  UniquePointer<filesystem::IDirectory> folder;
  const Status s = files_.open_directory(layout::kAssistantChats, &folder);
  if (s != Status::Ok) return s == Status::NotFound;
  filesystem::DirectoryEntry entry;
  while (folder->next(&entry) == Status::Ok) {
    ChatSummary c(allocator_);
    c.number = number_in(entry.name.c_str());
    c.changed = entry.modified;
    Conversation messages(allocator_);
    if (!c.number || !read(c.number, &messages)) continue;
    if (!chat_title(messages.view(), &c.title)) [[unlikely]] return false;
    uint64_t at = 0;
    while (at < chats_.count() && (chats_[at].changed > c.changed || (chats_[at].changed == c.changed && chats_[at].number > c.number))) ++at;
    if (!chats_.insert(at, util::move(c))) [[unlikely]] return false;
  }
  folder.reset();
  return write_index();
}

bool ChatStore::write_index() {
  Value list = Value::array(allocator_);
  String path(allocator_), text(allocator_);
  for (const ChatSummary& c : chats_.view()) {
    Value v = Value::object(allocator_);
    if (!v.set("number", Value::integer(static_cast<int64_t>(c.number))) || !v.set_text("title", c.title) || !v.set("changed", Value::integer(static_cast<int64_t>(c.changed))) || !list.push(v)) [[unlikely]] return false;
  }
  return write_json(list, JsonStyle{1, false}, &text) && path.assign(layout::kAssistantChats) && path.append("/index.json") && shared::make_folders(files_, layout::kAssistantChats) &&
         replace_text_file(files_, allocator_, path, text);
}

bool ChatStore::read(uint64_t number, Conversation* out) {
  String path(allocator_), text(allocator_);
  out->clear();
  if (!number || !path_of(number, &path) || !read_replaced(files_, allocator_, path, kMaxChat, &text)) return false;
  const Value chat = parse_json(allocator_, text);
  const Value& messages = chat.get("messages");
  if (!messages.is_array()) return false;
  for (uint64_t i = 0; i < messages.size(); ++i) {
    UniquePointer<ChatMessage> m = UniquePointer<ChatMessage>::make(allocator_, allocator_);
    if (!m || !message_from_value(allocator_, messages.at(i), m.get()) || !out->push_back(util::move(m))) return false;
  }
  return true;
}

bool ChatStore::write(uint64_t* number, ConversationView messages, uint64_t now) {
  Value chat = Value::object(allocator_), list = Value::array(allocator_);
  String path(allocator_), text(allocator_);
  ChatSummary summary(allocator_);
  for (const UniquePointer<ChatMessage>& m : messages) {
    const Value v = message_to_value(allocator_, *m);
    if (!v.is_object() || !list.push(v)) [[unlikely]] return false;
  }
  summary.number = *number, summary.changed = now;
  uint64_t old = chats_.count();
  for (uint64_t i = 0; i < chats_.count(); ++i) {
    if (!*number && chats_[i].number >= summary.number) summary.number = chats_[i].number;
    if (*number && chats_[i].number == *number) old = i;
  }
  filesystem::DirectoryEntry entry;
  if (!*number) {      // (a file the index does not know is not written over)
    do ++summary.number;
    while (path_of(summary.number, &path) && files_.stat(path, &entry) == Status::Ok);
  }
  if (!chat_title(messages, &summary.title) || !chat.set("messages", list) || !write_json(chat, JsonStyle{}, &text) || !path_of(summary.number, &path) || !shared::make_folders(files_, layout::kAssistantChats) ||
      !replace_text_file(files_, allocator_, path, text)) [[unlikely]] return false;
  *number = summary.number;
  if (old < chats_.count()) (void)chats_.remove_at(old);
  return chats_.insert(0, util::move(summary)) && write_index();
}

bool ChatStore::path_of_file(StringView file, String* out) const {
  const uint64_t dot = file.find('.');
  bool ok = dot != StringView::npos && dot > 0 && file.size() <= 32;      // (it comes from a conversation's file: it must not lead anywhere else)
  for (uint64_t i = 0; i < file.size(); ++i) ok = ok && (static_cast<uint32_t>(file[i] - '0') < 10 || i == dot || (i > dot && static_cast<uint32_t>(file[i] - 'a') < 26));
  return ok && out->assign(layout::kAssistantAttachments) && out->push_back('/') && out->append(file);
}

// A name no file has yet.
bool ChatStore::fresh_file(StringView extension, String* file) {
  if (!shared::make_folders(files_, layout::kAssistantAttachments)) [[unlikely]] return false;
  kernel::ScopedMutex guard(files_lock_);
  if (!last_file_) {
    UniquePointer<filesystem::IDirectory> folder;
    if (files_.open_directory(layout::kAssistantAttachments, &folder) != Status::Ok) [[unlikely]] return false;
    for (filesystem::DirectoryEntry entry; folder->next(&entry) == Status::Ok;) {
      uint64_t n = 0;
      const StringView name = entry.name.view();
      const uint64_t dot = name.find('.');
      if (dot != StringView::npos && dot <= 18 && name.first(dot).parse_uint(&n) && n > last_file_) last_file_ = n;
    }
  }
  file->clear();
  if (!file->append_uint(++last_file_) || !file->push_back('.')) [[unlikely]] return false;
  for (const char c : extension.first(extension.size() < 8 ? extension.size() : 8)) {
    const char small = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    if ((static_cast<uint32_t>(small - 'a') < 26 || static_cast<uint32_t>(small - '0') < 10) && !file->push_back(small)) [[unlikely]] return false;
  }
  return true;
}

bool ChatStore::keep_file(StringView path, String* file) {
  const uint64_t slash = path.rfind('/'), dot = path.rfind('.');
  if (slash == StringView::npos || dot == StringView::npos || dot < slash) return false;
  String to(allocator_);
  UniquePointer<filesystem::IFile> from, copy;
  if (files_.open_file(path, filesystem::OpenMode::Read, &from) != Status::Ok || from->size() == 0 || from->size() > kMaxFile) return false;
  if (path.first(slash) == layout::kAssistantAttachments) return path_of_file(path.without_prefix(slash + 1), &to) && file->assign(path.without_prefix(slash + 1));
  ByteBuffer piece(allocator_);
  if (!piece.append_unwritten(kCopyPiece) || !fresh_file(path.without_prefix(dot + 1), file) || !path_of_file(*file, &to) || files_.open_file(to, filesystem::OpenMode::CreateTruncate, &copy) != Status::Ok) [[unlikely]] return false;
  bool ok = true;
  for (uint64_t at = 0; ok && at < from->size(); at += kCopyPiece) {
    const ByteView part = piece.writable_view().at_most(from->size() - at);
    uint64_t got = 0, done = 0;
    ok = from->read(at, part, &got) == Status::Ok && got == part.size() && copy->write(at, part, &done) == Status::Ok && done == part.size();
  }
  ok = ok && copy->flush() == Status::Ok;
  copy.reset();
  if (!ok) (void)files_.remove(to);
  return ok;
}

bool ChatStore::keep_bytes(ConstByteView bytes, StringView extension, String* path) {
  String file(allocator_);
  UniquePointer<filesystem::IFile> copy;
  uint64_t done = 0;
  if (bytes.empty() || bytes.size() > kMaxFile || !fresh_file(extension, &file) || !path_of_file(file, path) || files_.open_file(*path, filesystem::OpenMode::CreateTruncate, &copy) != Status::Ok) [[unlikely]] return false;
  const bool ok = copy->write(0, bytes, &done) == Status::Ok && done == bytes.size() && copy->flush() == Status::Ok;
  copy.reset();
  if (!ok) (void)files_.remove(*path);
  return ok;
}

void ChatStore::remove_file(StringView file) {
  String path(allocator_);
  if (path_of_file(file, &path)) (void)files_.remove(path);      // (one that is gone already is as good)
}

bool ChatStore::remove(uint64_t number) {
  String path(allocator_);
  Conversation messages(allocator_);
  (void)read(number, &messages);      // (for its files; a damaged one is deleted all the same)
  if (!path_of(number, &path)) [[unlikely]] return false;
  const Status s = files_.remove(path);
  if (s != Status::Ok && s != Status::NotFound) return false;
  for (const UniquePointer<ChatMessage>& m : messages)
    for (const Attachment& a : m->attachments.view()) remove_file(a.file);
  for (uint64_t i = chats_.count(); i-- > 0;)
    if (chats_[i].number == number) (void)chats_.remove_at(i);
  return write_index();
}

bool chat_title(ConversationView messages, String* out) {
  out->clear();
  for (const UniquePointer<ChatMessage>& m : messages) {
    if (m->role != ChatMessage::Role::User) continue;
    StringView text = m->text.view().trimmed();
    if (text.empty() && m->attachments.count()) text = m->attachments[0].name;
    const uint64_t line = text.find('\n');
    if (line != StringView::npos) text = text.first(line).trimmed();
    uint64_t n = text.size() < kTitleLength ? text.size() : kTitleLength;
    while (n < text.size() && n > 0 && (static_cast<uint8_t>(text[n]) & 0xC0) == 0x80) --n;      // (whole characters)
    return out->append(text.first(n)) && (n == text.size() || out->append("..."));
  }
  return true;
}

}  // namespace ai
