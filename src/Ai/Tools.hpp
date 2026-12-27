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

// The tools the assistant offers its model: what they are called, what the model is told about them, when the user is asked first, and what they do.
//
// A model is not to be trusted with more than the user lets it: it may have read a text that tells it what to do. So a tool that changes something, that looks
// outside the user's own files (/Desktop), or that sends anything over the network asks every time, with the exact file or address in the question, and
// where the assistant keeps its own files it has no business at all. Working an application is asked about as IApplications says: once for a whole answer
// where an application only works on what the user sees in it, for each click and text where it can do more than that.
#pragma once
#include <stdint.h>
#include "Ai/Applications.hpp"
#include "Ai/ComfyUI.hpp"
#include "Ai/ModelDownload.hpp"
#include "Ai/Template.hpp"
#include "Ai/Value.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace ai {

// What tools need from the machine. A tool whose part is missing is not offered.
struct ToolHost {
  filesystem::IFileSystem* files = nullptr;
  IModelNetwork* network = nullptr;
  void* context = nullptr;
  bool (*now)(void* context, TemplateClock* out) = nullptr;
  bool (*describe_system)(void* context, String* out) = nullptr;                              // the computer and what it runs, as a few lines
  IApplications* applications = nullptr;
  StringView comfyui_server = kComfyUIDefaultServer;                 // where the ComfyUI server listens
  StringView comfyui_folder = "/Linux/opt/ComfyUI";                 // the ComfyUI installation (its models/ and input/ folders)
};

// Which the user allows at all.
struct ToolChoice {
  bool files = true, applications = true, web = false, comfyui = false;
};

class ToolBox {
 public:
  static constexpr uint64_t kMaxResult = 12000;      // bytes of an answer, unless set_max_result() says less

  ToolBox(allocators::IAllocator& allocator, const ToolHost& host) : allocator_(allocator), host_(host) {}

  // How long an answer may be: more than a part of what the model can remember would push the conversation out of it.
  void set_max_result(uint64_t bytes) { max_result_ = bytes < kMaxResult ? bytes : kMaxResult; }

  // The tools on offer, as the chat templates want them: an array of {"type": "function", "function": {name, description, parameters}}. Undefined: no memory.
  [[nodiscard]] Value definitions(const ToolChoice& choice) const;

  enum class Ask : uint8_t { No, Yes, Refused };
  // Whether the user must agree to this call. Yes: *question is what to ask. Refused: it can never be done (or makes no sense), and *question says why, for the model.
  // `granted`: the windows the user let the assistant use for this answer; if they agree to this too, *grants (if not 0) is one more.
  [[nodiscard]] Ask check(const ToolChoice& choice, StringView name, const Value& arguments, String* question, ArrayView<const uint32_t> granted = {}, uint32_t* grants = nullptr) const;
  // Does it. *result is what the model is told; false: it did not work (and *result says why).
  bool run(StringView name, const Value& arguments, const bool* cancel, String* result) const;

  // A call in a few words for the user: "Read /Desktop/a.txt".
  [[nodiscard]] static bool describe(StringView name, const Value& arguments, String* out);

 private:
  bool list_folder(StringView path, String* out) const;
  bool read_file(StringView path, int64_t first_line, String* out) const;
  bool write_file(StringView path, StringView text, bool append, String* out) const;
  bool find_files(StringView folder, StringView name, const bool* cancel, String* out) const;
  bool search(StringView folder, StringView name, uint32_t depth, const bool* cancel, uint32_t* looked_at, uint32_t* found, String* out) const;
  bool fetch_page(StringView url, String* out) const;
  bool comfy_list(const Value& arguments, String* out) const;
  bool comfy_open(const Value& arguments, String* out) const;
  bool comfy_download_workflow(const Value& arguments, const bool* cancel, String* out) const;
  bool comfy_download_model(const Value& arguments, const bool* cancel, String* out) const;
  bool comfy_run(const Value& arguments, const bool* cancel, String* out) const;

  allocators::IAllocator& allocator_;
  ToolHost host_;
  uint64_t max_result_ = kMaxResult;
};

// Arithmetic: + - * / % ^ ( ), pi, e, and sqrt, abs, ln, log, exp, sin, cos, tan, round, floor, ceil. False: it is no expression (or has no value).
[[nodiscard]] bool calculate(StringView expression, double* out);
// The text of a web page without its tags, scripts and styles.
[[nodiscard]] bool page_text(StringView html, uint64_t limit, String* out);
// A path as models write them ("~/notes.txt", "Desktop/a", "/Desktop//a/./b") as a whole one. False for one with "..".
[[nodiscard]] bool clean_path(StringView path, String* out);

}  // namespace ai
