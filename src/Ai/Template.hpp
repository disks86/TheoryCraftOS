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

// The template language in which language models describe their prompt format: a model file carries a text such as
//   {% for m in messages %}<|im_start|>{{ m.role }}\n{{ m.content }}<|im_end|>\n{% endfor %}
// (`tokenizer.chat_template`) and rendering it with the conversation gives the text the model continues. This is the part of Jinja2 that such templates
// use, with the settings Hugging Face's transformers library has (which the models were trained with): trim_blocks, lstrip_blocks, break and continue, its
// tojson, strftime_now and raise_exception.
//
// Templates come with downloaded files, so neither parse() nor render() trusts them: nesting, steps, memory and output are limited and every fault is
// an error, never a crash or an endless loop.
#pragma once
#include <stdint.h>
#include "Ai/Value.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace ai {

// The time strftime_now() tells.
struct TemplateClock {
  int32_t year = 1970;
  int32_t month = 1;        // 1..12
  int32_t day = 1;          // 1..31
  int32_t weekday = 4;      // 0 = Sunday .. 6 = Saturday
  int32_t hour = 0;
  int32_t minute = 0;
  int32_t second = 0;
};

class ChatTemplate {
 public:
  static constexpr uint64_t kMaxSource = 1 << 20;               // bytes of a template
  static constexpr uint64_t kMaxOutput = 16 << 20;              // bytes of a rendered text
  static constexpr uint64_t kMaxMemory = 128 << 20;             // bytes the values of one render may take at a time
  static constexpr uint64_t kMaxSteps = 4'000'000;              // expressions and statements one render may evaluate (long texts count as several)

  explicit ChatTemplate(allocators::IAllocator& allocator) : allocator_(allocator) {}

  // Reads a template. False if it is not valid: *error (may be null) says what and the line, and the object holds no template.
  [[nodiscard]] bool parse(StringView source, String* error);
  // Renders with `variables`, an object (messages, tools, add_generation_prompt, bos_token, ...), into *out, which it replaces. False if the template failed
  // or ran into a limit: *error (may be null) says why; what raise_exception() was given is there as it is, since it is meant for the user.
  // Several threads may render one template at once (with variables of their own).
  [[nodiscard]] bool render(const Value& variables, const TemplateClock& now, String* out, String* error) const;

 private:
  struct Program;

  allocators::IAllocator& allocator_;
  UniquePointer<Program> program_;
};

}  // namespace ai
