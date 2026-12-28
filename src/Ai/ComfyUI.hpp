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

// ComfyUI workflows for the assistant: the files ComfyUI saves (its UI workflow format and the API prompt format), the workflow templates of the ComfyUI
// repository (Comfy-Org/workflow_templates, which ComfyUI's own template browser uses), the models those templates name, and the HTTP API of a local
// ComfyUI server (127.0.0.1:8188 by default).
//
//   list_comfyui_workflows    searches the template index of the ComfyUI repository
//   download_comfyui_workflow fetches one template JSON into /Desktop/Documents/ComfyUI
//   open_comfyui_workflow     reads a workflow file, its prompts, nodes and models
//   download_comfyui_model    fetches a model file into ComfyUI/models/<directory>/
//   run_comfyui_workflow      converts a UI workflow with the server's /object_info, checks it for missing node types, model files and media inputs,
//                             queues it on /prompt, waits on /history and saves what /view gives; a cancelled run removes the prompt from /queue and
//                             stops it on /interrupt
#pragma once
#include <stdint.h>
#include "Ai/ModelDownload.hpp"
#include "Ai/Value.hpp"
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace ai {

inline constexpr const char* kComfyUIWorkflowRepository = "https://raw.githubusercontent.com/Comfy-Org/workflow_templates/main";
inline constexpr const char* kComfyUITemplatesIndexUrl = "https://raw.githubusercontent.com/Comfy-Org/workflow_templates/main/templates/index.json";
inline constexpr const char* kComfyUITemplatesUrl = "https://raw.githubusercontent.com/Comfy-Org/workflow_templates/main/templates/";
inline constexpr const char* kComfyUIDefaultServer = "http://127.0.0.1:8188";

// A model file a workflow needs, with where ComfyUI keeps it and where it can be downloaded (empty when the workflow only names it).
struct ComfyModelFile {
  explicit ComfyModelFile(allocators::IAllocator& a) : name(a), url(a), directory(a), sha256(a) {}
  String name;             // file name (may contain a relative sub-folder)
  String url;              // https://... ; "" if the workflow does not say
  String directory;        // the folder under ComfyUI/models: "checkpoints", "loras", "vae", ...
  String sha256;           // 64 lower-case hex digits; "" if not known
};

// One entry of the template index.
struct ComfyTemplate {
  explicit ComfyTemplate(allocators::IAllocator& a) : name(a), title(a), description(a), category(a), media_type(a), models(a), tags(a) {}
  String name;             // used in the URL and as the file name
  String title;
  String description;
  String category;
  String media_type;       // "image", "video", "audio", "3d"
  String models;           // display names, comma separated
  String tags;             // comma separated
};

// A workflow as read from a file.
struct ComfyWorkflow {
  explicit ComfyWorkflow(allocators::IAllocator& a) : allocator(a), document(), models(a), prompts(a), node_types(a) {}
  allocators::IAllocator& allocator;
  Value document;               // the JSON object: the API prompt itself for API format, the UI graph for UI format
  bool api_format = false;      // {id: {class_type, inputs}} instead of {nodes: [...], links: [...]}
  List<ComfyModelFile> models;  // without duplicates
  List<String> prompts;         // texts of CLIP text encoders, in order
  List<String> node_types;      // distinct class types, in first-seen order
};

// Valid names for ComfyUI's model folders and model files, and for template file names.
[[nodiscard]] bool comfy_valid_model_directory(StringView directory);
[[nodiscard]] bool comfy_valid_model_name(StringView name);
[[nodiscard]] bool comfy_valid_template_name(StringView name);

// Reads a workflow (UI format or API format). False with a plain reason if it is neither.
[[nodiscard]] bool parse_comfy_workflow(allocators::IAllocator& allocator, StringView text, ComfyWorkflow* out, String* error);
// Reads templates/index.json of the ComfyUI repository.
[[nodiscard]] bool parse_comfy_template_index(allocators::IAllocator& allocator, StringView text, List<ComfyTemplate>* out, String* error);
// Those templates in which every word of `query` occurs (in name, title, description, category, models or tags), in any case. No words: all.
[[nodiscard]] bool search_comfy_templates(const List<ComfyTemplate>& all, StringView query, uint64_t limit, List<const ComfyTemplate*>* out);
// A few lines about a workflow: its format, number of node types, prompts and the models it names, as open_comfyui_workflow shows it.
[[nodiscard]] bool comfy_workflow_summary(const ComfyWorkflow& workflow, StringView path, String* out);

// One value a user can change in a workflow file: a node's widget (UI workflow) or input (API prompt).
struct ComfyParameter {
  enum class Kind : uint8_t { Integer, Number, Bool, Text };
  explicit ComfyParameter(allocators::IAllocator& a) : node(a), name(a), value(a), path(a) {}
  String node;     // the node: its title or type and its id, e.g. "KSampler #3"
  String name;     // the widget or input name; "value 3" when the file does not name it
  String value;    // the value as text
  Kind kind = Kind::Text;
  String path;     // where it is in the file: a JSON pointer, e.g. "/nodes/0/widgets_values/2"
};

// Lists the values of a workflow that a user can change: text, whole numbers, decimal numbers and true/false. Notes are left out.
[[nodiscard]] bool comfy_list_parameters(allocators::IAllocator& allocator, StringView text, List<ComfyParameter>* out, String* error);
// Writes the workflow back with each parameter's value in place of the one at its path. False (with a reason in *error) if a value is not of the
// form its place had.
[[nodiscard]] bool comfy_save_parameters(allocators::IAllocator& allocator, StringView text, const List<ComfyParameter>& parameters, String* out, String* error);

// A box of the workflow diagram: a node, with its title, its input and value rows and its colors.
// One value line of a node box (a widget of a UI node or a scalar input of an API node).
struct ComfyDiagramRow {
  explicit ComfyDiagramRow(allocators::IAllocator& a) : name(a), value(a) {}
  String name;
  String value;
  int32_t parameter = -1;      // the index of the value in ComfyParameter form that this row edits, or -1 (a note)
};
struct ComfyDiagramNode {
  explicit ComfyDiagramNode(allocators::IAllocator& a) : id(a), type(a), title(a), label(a) {}
  String id;          // the node id as the file writes it
  String type;        // class type ("KSampler", "LoadImage", ...)
  String title;       // shown in the title bar: the node's title or its type
  String label;       // the same name as ComfyParameter::node, to show that node's values
  uint32_t row_first = 0, row_count = 0;      // its rows in ComfyDiagram::rows
  int32_t x = 0, y = 0, w = 240, h = 80;      // in diagram coordinates
  uint32_t color = 0xFF4A4A55;                // title bar color (0xAARRGGBB)
  bool note = false;                          // a Note or MarkdownNote box
};
// A colored group around nodes (UI format: "groups").
struct ComfyDiagramGroup {
  explicit ComfyDiagramGroup(allocators::IAllocator& a) : title(a) {}
  String title;
  int32_t x = 0, y = 0, w = 0, h = 0;
  uint32_t color = 0xFF3F789E;
};
// A wire from an output slot to an input slot, with its ends in diagram coordinates.
struct ComfyDiagramLink {
  int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  uint32_t color = 0xFF8888AA;
};
// The workflow as a diagram to draw: positions and sizes (from a UI workflow, or laid out from an API prompt), groups, links and colors.
// The workflow as a diagram to draw: positions and sizes (from a UI workflow, or laid out from an API prompt), groups, links and colors. Rows with a
// parameter index show values that can be edited in place.
struct ComfyDiagram {
  explicit ComfyDiagram(allocators::IAllocator& a) : nodes(a), rows(a), groups(a), links(a) {}
  List<ComfyDiagramNode> nodes;
  List<ComfyDiagramRow> rows;
  List<ComfyDiagramGroup> groups;
  List<ComfyDiagramLink> links;
  int32_t width = 0, height = 0;
};
// Reads a workflow as a diagram (UI format or API prompt, wrapped or not). Coordinates start at 0,0 and fit inside width x height.
[[nodiscard]] bool comfy_workflow_diagram(allocators::IAllocator& allocator, StringView text, ComfyDiagram* out, String* error);

// Converts a UI-format workflow into an API prompt using the server's /object_info. Subgraphs, reroutes, primitive nodes, Get/Set nodes, muted nodes and
// bypassed nodes are handled. False (with a reason in *error) if a node type is unknown, an input is missing, or the workflow is damaged.
[[nodiscard]] bool comfy_ui_to_api(allocators::IAllocator& allocator, const Value& workflow, const Value& object_info, Value* out, String* error);
// The prompt the server takes for any workflow: an API-format one is copied, a UI-format one is converted.
[[nodiscard]] bool comfy_api_prompt(allocators::IAllocator& allocator, const ComfyWorkflow& workflow, const Value& object_info, Value* out, String* error);

// One thing a workflow needs that the ComfyUI server does not have: a node type, or a model file a loader node names.
enum class ComfyMissingKind { NodeType, ModelFile, InputFile };
struct ComfyMissing {
  explicit ComfyMissing(allocators::IAllocator& a) : node_type(a), name(a), folder(a) {}
  ComfyMissingKind kind = ComfyMissingKind::NodeType;
  String node_type;  // the missing node type, or the loader node type that wants the model or input file
  String name;       // the model or input file name (with its sub-folder, if it has one); empty for a node type
  String folder;     // the model folder under ComfyUI/models ("checkpoints", "loras", ...); empty if not known or not a model
};

// Makes the prompt the server takes (like comfy_api_prompt) and checks it against the server's /object_info before anything is queued.
// Node types the server does not have are left out of the prompt and listed in *missing; model files that the prompt names in combo inputs
// the server does not offer are listed too (models the server has are not listed). In prompt order and without duplicates.
[[nodiscard]] bool comfy_check_prompt(allocators::IAllocator& allocator, const ComfyWorkflow& workflow, const Value& object_info, Value* out,
                                      List<ComfyMissing>& missing, String* error);

// --- The ComfyUI server ------------------------------------------------------

// The address as given ("http://127.0.0.1:8188/" is "http://127.0.0.1:8188"). False for anything but http:// or https://.
[[nodiscard]] bool comfy_normalize_server(StringView server, String* out);

// GET /object_info into *out.
[[nodiscard]] bool comfy_fetch_object_info(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, Value* out, String* error);
// POST /prompt with {"prompt": prompt, "client_id": "theorycraftos-assistant"}; *prompt_id is what the server queued it under.
[[nodiscard]] bool comfy_submit_prompt(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, const Value& prompt, String* prompt_id, String* error);
// GET /history/<prompt_id>. *done: the entry has an outputs object (or a finished status). *failed: the server ran it and it failed; *error says why.
[[nodiscard]] bool comfy_get_history(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, StringView prompt_id, Value* out, bool* done, bool* failed,
                                     String* error);
// POST /upload/image with one file (a picture, video or sound); *stored is the path a loader node then names (subfolder/name when there is a subfolder).
[[nodiscard]] bool comfy_upload_file(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, StringView name, ConstByteView bytes, String* stored,
                                     String* error);
// Stops a prompt on the server: POST /queue with {"delete": [prompt_id]} removes it when it is waiting, and POST /interrupt with {"prompt_id": prompt_id}
// stops it when it is running (other prompts are not touched). True if both requests were accepted.
[[nodiscard]] bool comfy_cancel_prompt(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, StringView prompt_id, String* error);
[[nodiscard]] bool comfy_upload_file(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, StringView name, ConstByteView bytes, String* stored,
                                     String* error);

// Percent-encodes one URL query value (for /view?filename=...).
[[nodiscard]] bool comfy_url_encode(StringView value, String* out);

}  // namespace ai
