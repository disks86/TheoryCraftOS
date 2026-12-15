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

// A conversation, and the two translations it needs: into the tokens a model reads (PromptWriter: by the chat template that came with the model), and from
// the text a model writes, piece by piece, into what it said, what it thought and what tools it calls (AnswerReader).
//
// What people, documents and tools say can never pass for the template's own marks ("<|im_end|>"): such names in it are cut apart before the model reads them.
#pragma once
#include <stdint.h>
#include "Ai/Gguf.hpp"
#include "Ai/Template.hpp"
#include "Ai/Tokenizer.hpp"
#include "Ai/Value.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace ai {

struct ToolCall {
  explicit ToolCall(allocators::IAllocator& a) : name(a), raw(a) {}
  String name;          // empty: the model wrote something that is no call
  Value arguments;      // an object
  String raw;           // as the model wrote it, with its marks
};

// A picture or recording that is part of what the user said.
struct Attachment {
  enum class Kind : uint8_t { Picture, Sound };
  explicit Attachment(allocators::IAllocator& a) : name(a), file(a), source(a) {}
  Kind kind = Kind::Picture;
  String name;             // as the user knows it: "cat.png"
  String file;             // the copy in the assistant's folder (ChatStore::path_of_file); "": none yet
  String source;           // where it is to be copied from; not kept
  bool failed = false;     // it could not be read

  // By the extension. False: neither a picture nor sound.
  [[nodiscard]] static bool kind_of(StringView name, Kind* out);
};

struct ChatMessage {
  enum class Role : uint8_t { User, Assistant, Tool };
  explicit ChatMessage(allocators::IAllocator& a) : text(a), thinking(a), calls(a), tool(a), attachments(a) {}
  Role role = Role::User;
  String text;
  String thinking;          // Assistant: what it thought first
  List<ToolCall> calls;     // Assistant: the tools it called then; the Tool messages that follow answer them in order
  String tool;              // Tool: whose answer this is
  List<Attachment> attachments;      // User
  bool failed = false;      // Tool: it did not do what it was asked. Assistant: the answer was stopped or broke off
};

using Conversation = List<UniquePointer<ChatMessage>>;
using ConversationView = ArrayView<const UniquePointer<ChatMessage>>;

// One message as JSON, and back (for the saved chats).
[[nodiscard]] Value message_to_value(allocators::IAllocator& allocator, const ChatMessage& message);
[[nodiscard]] bool message_from_value(allocators::IAllocator& allocator, const Value& value, ChatMessage* out);

class PromptWriter {
 public:
  explicit PromptWriter(allocators::IAllocator& allocator) : allocator_(allocator), template_(allocator), begin_(allocator), end_(allocator) {}

  // Takes the chat template out of the model's file (or a plain one if it has none). False with *error if it cannot be read.
  [[nodiscard]] bool load(const GgufFile& file, const Tokenizer& tokenizer, String* error);
  bool supports_tools() const { return supports_tools_; }          // whether the template can tell the model about tools
  bool supports_thinking() const { return supports_thinking_; }    // whether the model can be told to think first, or not to

  struct Request {
    StringView system;                            // instructions before everything; may be empty
    ConversationView messages;
    Value tools;                                  // an array of tool definitions (ToolBox::definitions), or Undefined
    bool think = true;
    TemplateClock now;
    // Attachments. What the model cannot take, or has failed, is only mentioned. `place` appends the tokens that stand for one it can take.
    bool pictures = false, sounds = false;
    StringView picture_word;                      // what the model's template writes in a picture's place ("<image>"); it is taken out again
    bool (*place)(void* context, const Attachment& attachment, List<TokenId>* out) = nullptr;
    void* context = nullptr;

    bool takes(const Attachment& a) const { return place && !a.failed && (a.kind == Attachment::Kind::Picture ? pictures : sounds); }
  };
  // The tokens of the conversation, up to where the model's answer starts. *thinking: the answer starts in the middle of a thought.
  [[nodiscard]] bool write(const Request& request, const Tokenizer& tokenizer, List<TokenId>* out, bool* thinking, String* error) const;

 private:
  [[nodiscard]] bool variables(const Request& request, const Tokenizer& tokenizer, bool system_apart, Value* out) const;
  allocators::IAllocator& allocator_;
  ChatTemplate template_;
  String begin_, end_;
  bool supports_tools_ = false, supports_thinking_ = false, names_calls_ = false;
  bool knows_pictures_ = false, wants_lists_ = false;      // the template has a place for pictures; a message's content must be a list of its parts
};

// Takes a model's answer apart while it is being written. The forms of tool calls it knows: <tool_call>{...}</tool_call> (Qwen, Hermes and many more),
// <|tool_call|>[...] (Granite, Phi), [TOOL_CALLS][...] (Mistral), and an answer that is nothing but a JSON object with a name and arguments (Llama 3).
class AnswerReader {
 public:
  // `tools`: whether tools were offered (an answer that is all JSON may be a call then). `thinking`: the answer starts inside a thought.
  AnswerReader(allocators::IAllocator& allocator, ChatMessage& message, bool tools, bool thinking)
      : allocator_(allocator), message_(message), held_(allocator), tools_(tools), state_(thinking ? State::Thought : State::Start) {}

  // Whether a control token of that name means something here: it is to be given to add() like text. Others are left out.
  static bool knows(StringView control);
  // More of the answer. What can be shown is in the message at once, always whole characters. False if memory ran out.
  [[nodiscard]] bool add(StringView bytes);
  // The answer is over: what was held back is dealt with.
  [[nodiscard]] bool finish();
  // Whether it is in the middle of writing a tool call.
  bool calling() const { return state_ == State::Call || state_ == State::OpenCall || state_ == State::Json; }

 private:
  // Start: nothing but blanks so far. Call: ended by a mark. OpenCall: to the answer's end. Json: perhaps a call, perhaps just JSON.
  enum class State : uint8_t { Start, Text, Thought, Call, OpenCall, Json };
  [[nodiscard]] bool step(bool last, bool* more);
  [[nodiscard]] bool take_calls(StringView raw, StringView inside);
  bool drop(uint64_t bytes);      // from the front of held_

  allocators::IAllocator& allocator_;
  ChatMessage& message_;
  String held_;
  bool tools_;
  State state_;
};

}  // namespace ai
