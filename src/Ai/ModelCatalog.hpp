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

// The models the assistant offers in its "get new models" list: well-known ones its engine runs, from small to large. Any other model can still be fetched by
// its name (ModelName.hpp). The names, families and sizes are what the registries said on 2026-12-15; the size that counts is the one the registry says when
// a model is fetched.
#pragma once
#include <stdint.h>
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace ai {

struct CatalogModel {
  StringView name;             // what ModelDownload::run() takes
  StringView title;
  StringView description;      // one line
  StringView family;           // the GGUF architecture
  StringView parameters;       // "4B"
  uint64_t bytes = 0;          // what is downloaded, and the space it takes
  bool tools = false;          // can call tools
  bool thinking = false;       // reasons before it answers
  bool experts = false;        // a mixture of experts: large, but only a part of it works on each word, so it is fast for its size
  bool pictures = false;       // can look at pictures
  bool sounds = false;         // can listen

  // About how much memory it needs while in use: its weights, and room for the conversation and the calculations.
  constexpr uint64_t memory_bytes() const { return bytes + bytes / 8 + (uint64_t{512} << 20); }
};

// All of them, smallest first.
ArrayView<const CatalogModel> model_catalog();
// Those in which every word of `text` occurs (in the name, title, description, family or size; "tools", "thinking", "experts", "pictures" and "sound" find the models that can do
// that), in any case. No words: all. False if memory ran out.
[[nodiscard]] bool search_models(StringView text, List<const CatalogModel*>* out);

}  // namespace ai
