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

// The name of a model, as a person types or pastes it, taken apart:
//
//   qwen3   qwen3:4b   library/qwen3:4b          the models of ollama.com
//   user/model:tag                               somebody's model there
//   ollama.com/library/x   registry.ollama.ai/library/qwen3:4b   https://ollama.com/user/model
//   hf.co/user/repo   hf.co/user/repo:Q4_K_M   huggingface.co/...      a repository with GGUF files on Hugging Face; the tag is the quantization
//   https://huggingface.co/user/repo/blob/main/file.gguf (or /resolve/)  one file of such a repository
//   registry.example.com/space/model:tag         another registry that speaks the same protocol
//   local/name                                   a file the user brought along (ModelStore::import_file)
//
// "ollama run " or "ollama pull " in front is ignored: model pages show their name that way. Every part is checked strictly, since it ends up in a URL and in a
// folder name: letters, digits, '.', '_' and '-', not starting with '.' or '-', and never "..".
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace ai {

struct ModelName {
  // Registry: asked for by tag. File: one file of a Hugging Face repository that a tag cannot name (in a folder, or of another revision). Local: imported.
  enum class Source : uint8_t { Registry, File, Local };

  explicit ModelName(allocators::IAllocator& a)
      : host(a), space(a), repository(a), tag(a), revision(a), path(a), display(a), folder(a) {}

  Source source = Source::Registry;
  bool hugging_face = false;
  String host;             // "registry.ollama.ai", "huggingface.co", ... ("" for Local)
  String space;            // the namespace: "library", a user
  String repository;
  String tag;              // "latest" when none was given (Registry)
  String revision, path;   // File: the branch or commit, and the file within the repository
  String display;          // the short name shown to the user; parses to the same model again
  String folder;           // the name of its folder in the store: in lower case, since FAT and both registries ignore case
};

// False if `typed` is not the name of a model (or memory ran out).
[[nodiscard]] bool parse_model_name(StringView typed, ModelName* out);
// The name a store folder stands for, for a folder whose files do not say it (any more). False if it is not such a folder.
[[nodiscard]] bool model_name_of_folder(StringView folder, ModelName* out);
// "local/<name>" for a file at `path`: its name without ".gguf", with what a name may not contain replaced by '-'.
[[nodiscard]] bool local_model_name(StringView path, ModelName* out);
// The quantization a tag or file name mentions ("Q4_K_M", "IQ3_M", "BF16"), or "".
StringView quantization_in(StringView text);

}  // namespace ai
