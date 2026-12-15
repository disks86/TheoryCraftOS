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

// What the assistant keeps under /AppStore/Assistant besides its models: the settings, and the conversations (Chats/<number>.json each, and Chats/index.json,
// a list of their titles so that they need not all be read; it is made again from them if it is gone or damaged). The pictures and recordings in them are
// copied to Attachments/<number>.<extension>: what a conversation is about should not go when its file is moved or deleted. They go with the conversation.
#pragma once
#include "Ai/Chat.hpp"
#include "Ai/Tools.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Sync.hpp"

namespace ai {

struct AssistantSettings {
  explicit AssistantSettings(allocators::IAllocator& a) : model(a), instructions(a) {}
  String model;                        // ModelRecord::name of the one to talk to; "": none chosen
  String instructions;                 // the user's own, for every conversation
  uint32_t context = 8192;             // tokens
  uint64_t device_memory = 0;          // bytes the model may take on the device; 0: as much as is sensible
  bool only_processor = false;         // not to use accelerators
  bool think = true;                   // models that can think before they answer do
  ToolChoice tools;

  [[nodiscard]] bool copy_from(const AssistantSettings& other);
};

struct ChatSummary {
  explicit ChatSummary(allocators::IAllocator& a) : title(a) {}
  uint64_t number = 0;
  String title;
  uint64_t changed = 0;                // seconds since 1970; 0: not known
};

class ChatStore {
 public:
  static constexpr uint32_t kMinContext = 1024, kMaxContext = 131072;
  ChatStore(allocators::IAllocator& allocator, filesystem::IFileSystem& files) : allocator_(allocator), files_(files), chats_(allocator) {}

  // The settings; what is missing or makes no sense is as at first.
  [[nodiscard]] bool load_settings(AssistantSettings* out);
  [[nodiscard]] bool save_settings(const AssistantSettings& settings);

  // Reads the list of conversations.
  [[nodiscard]] bool load();
  const List<ChatSummary>& chats() const { return chats_; }      // the last changed first
  [[nodiscard]] bool read(uint64_t number, Conversation* out);
  // Writes a conversation and puts it first. *number 0: a new one, which gets a number.
  [[nodiscard]] bool write(uint64_t* number, ConversationView messages, uint64_t now);
  [[nodiscard]] bool remove(uint64_t number);

  static constexpr uint64_t kMaxFile = uint64_t{256} << 20;
  // Copies a picture or recording: *file is what path_of_file() takes. One that is in the folder already is taken as it is.
  [[nodiscard]] bool keep_file(StringView path, String* file);
  // Keeps one that is in memory ("png"); *path is where it is now.
  [[nodiscard]] bool keep_bytes(ConstByteView bytes, StringView extension, String* path);
  [[nodiscard]] bool path_of_file(StringView file, String* out) const;
  void remove_file(StringView file);

 private:
  [[nodiscard]] bool path_of(uint64_t number, String* out) const;
  [[nodiscard]] bool rebuild();
  [[nodiscard]] bool write_index();
  [[nodiscard]] bool fresh_file(StringView extension, String* file);
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  List<ChatSummary> chats_;
  kernel::Mutex files_lock_;    // of last_file_
  uint64_t last_file_ = 0;      // 0: not looked yet
};

// Writes a file so that either the old or the new one is there, whatever happens.
[[nodiscard]] bool replace_text_file(filesystem::IFileSystem& files, allocators::IAllocator& allocator, StringView path, StringView text);
// The start of a conversation as its title.
[[nodiscard]] bool chat_title(ConversationView messages, String* out);

}  // namespace ai
