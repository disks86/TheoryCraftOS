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

#include "Ai/ComfyUI.hpp"
#include "FileSystem/Path.hpp"
#include "Script/Number.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Move.hpp"
#include "Utility/UniquePointer.hpp"

namespace ai {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool contains_ci(StringView text, StringView word) {
  if (word.size() > text.size()) return false;
  for (uint64_t at = 0; at + word.size() <= text.size(); ++at) {
    uint64_t same = 0;
    while (same < word.size() && lower(text[at + same]) == lower(word[same])) ++same;
    if (same == word.size()) return true;
  }
  return false;
}

bool say(String* out, StringView a, StringView b = StringView(), StringView c = StringView()) {
  out->clear();
  return out->append(a) && out->append(b) && out->append(c);
}

// A JSON value as the text of a node id or link id: numbers as their decimal digits, text as it is.
bool id_text(const Value& id, String* out) {
  if (id.is_int()) return out->clear(), out->append_int(id.as_int());
  if (id.is_text()) return out->assign(id.as_text());
  if (id.is_number()) return out->clear(), out->append_int(static_cast<int64_t>(id.as_number()));
  return false;
}

bool text_value(allocators::IAllocator& a, StringView text, Value* out) {
  *out = Value::text(a, text);
  return out->defined();
}

bool set_text(allocators::IAllocator& a, Value* obj, StringView key, StringView text) {
  Value v;
  return text_value(a, text, &v) && obj->set(key, v);
}

bool is_api_prompt(const Value& v) {
  if (!v.is_object()) return false;
  for (uint64_t i = 0; i < v.size(); ++i) {
    const Value& node = v.at(i);
    if (node.is_object() && node.get("class_type").is_text() && node.get("inputs").is_object()) return true;
  }
  return false;
}

bool input_type_is_widget(const Value& type) {
  if (type.is_array()) return true;      // a combo of choices
  const StringView name = type.as_text();
  if (name == "INT" || name == "FLOAT" || name == "STRING" || name == "BOOLEAN" || name == "COMBO" || name == "COMFY_DYNAMICGROUP_V3") return true;
  // Types whose value the ComfyUI front-end keeps in a widget, even when the node declares them as its own (larger than text) value.
  static constexpr const char* kDomWidgets[] = {"LOAD_3D", "LOAD_3D_ADVANCED", "PREVIEW_3D", "AUDIO_UI", "AUDIO_RECORD", "WEBCAM",
                                                   "IMAGEUPLOAD", "AUDIOUPLOAD", "BOUNDING_BOXES", "COLORS", "COLOR"};
  for (const char* dom : kDomWidgets)
    if (name == StringView(dom)) return true;
  return name.starts_with("COMFY_") && contains_ci(name, "COMBO");
}

// --- Models, prompts and node types of a workflow ---------------------------

struct LoaderFallback {
  const char* type;
  const char* input;
  const char* directory;
  bool two = false;
};
constexpr LoaderFallback kLoaders[] = {
    {"CheckpointLoaderSimple", "ckpt_name", "checkpoints"}, {"CheckpointLoader", "ckpt_name", "checkpoints"},
    {"VAELoader", "vae_name", "vae"}, {"LoraLoader", "lora_name", "loras"}, {"LoraLoaderModelOnly", "lora_name", "loras"},
    {"UNETLoader", "unet_name", "diffusion_models"}, {"CLIPLoader", "clip_name", "text_encoders"},
    {"DualCLIPLoader", "clip_name1", "text_encoders", true}, {"ControlNetLoader", "control_net_name", "controlnet"},
    {"UpscaleModelLoader", "model_name", "upscale_models"}, {"CLIPVisionLoader", "clip_name", "clip_vision"},
    {"GLIGENLoader", "gligen_name", "gligen"}, {"StyleModelLoader", "style_model_name", "style_models"},
};

bool ui_first_text(const Value& widgets, String* out) {
  if (widgets.is_array()) {
    for (uint64_t i = 0; i < widgets.size(); ++i)
      if (widgets.at(i).is_text() && !widgets.at(i).as_text().empty()) return out->assign(widgets.at(i).as_text());
  } else if (widgets.is_object()) {
    for (uint64_t i = 0; i < widgets.size(); ++i)
      if (widgets.at(i).is_text() && !widgets.at(i).as_text().empty()) return out->assign(widgets.at(i).as_text());
  }
  return false;
}

void add_model(ComfyWorkflow* out, StringView name, StringView url, StringView directory, StringView sha256) {
  if (name.empty() || directory.empty()) return;
  for (const ComfyModelFile& m : out->models)
    if (m.name == name && m.directory == directory) return;
  ComfyModelFile file(out->allocator);
  if (!(file.name.assign(name) && file.url.assign(url) && file.directory.assign(directory) && file.sha256.assign(sha256))) return;
  (void)out->models.push_back(util::move(file));
}

void add_node_type(ComfyWorkflow* out, StringView type) {
  if (type.empty()) return;
  for (const String& t : out->node_types)
    if (t == type) return;
  String s(out->allocator);
  if (s.assign(type)) (void)out->node_types.push_back(util::move(s));
}

void collect_models_from_node(const Value& node, bool api, ComfyWorkflow* out) {
  const StringView type = api ? node.get("class_type").as_text() : node.get("type").as_text();
  bool found = false;
  const Value& models = node.get("properties").get("models");
  for (uint64_t i = 0; models.is_array() && i < models.size(); ++i) {
    const Value& m = models.at(i);
    const StringView name = m.get("name").as_text();
    StringView directory = m.get("directory").as_text();
    if (directory.empty()) directory = StringView("checkpoints");
    StringView sha;
    if (m.get("hash_type").as_text().equals_ignore_case("SHA256") || m.get("hash_type").as_text().empty()) sha = m.get("hash").as_text();
    if (sha.size() == 64) add_model(out, name, m.get("url").as_text(), directory, sha);
    else add_model(out, name, m.get("url").as_text(), directory, StringView());
    found |= !name.empty();
  }
  if (found) return;
  for (const LoaderFallback& loader : kLoaders) {
    if (type != StringView(loader.type)) continue;
    String value(out->allocator), value2(out->allocator);
    if (api) {
      (void)value.assign(node.get("inputs").get(loader.input).as_text());
      if (loader.two) (void)value2.assign(node.get("inputs").get("clip_name2").as_text());
    } else {
      const Value& widgets = node.get("widgets_values");
      if (widgets.is_array()) {
        uint32_t taken = 0;
        for (uint64_t i = 0; i < widgets.size() && taken < (loader.two ? 2u : 1u); ++i)
          if (widgets.at(i).is_text() && !widgets.at(i).as_text().empty()) (taken++ ? value2 : value).assign(widgets.at(i).as_text());
      } else if (widgets.is_object()) {
        (void)value.assign(widgets.get(loader.input).as_text());
        if (loader.two) (void)value2.assign(widgets.get("clip_name2").as_text());
      }
    }
    if (!value.empty()) add_model(out, value.view(), StringView(), loader.directory, StringView());
    if (loader.two && !value2.empty()) add_model(out, value2.view(), StringView(), loader.directory, StringView());
  }
}

void collect_prompt_from_node(const Value& node, bool api, ComfyWorkflow* out) {
  const StringView type = api ? node.get("class_type").as_text() : node.get("type").as_text();
  if (type != "CLIPTextEncode" && type != "CLIPTextEncodeSDXL" && type != "CLIPTextEncodeSDXLRefiner") return;
  if (api) {
    if (type == "CLIPTextEncode") {
      const StringView text = node.get("inputs").get("text").as_text();
      if (!text.empty()) {
        String s(out->allocator);
        if (s.assign(text)) (void)out->prompts.push_back(util::move(s));
      }
      return;
    }
    const char* keys[] = {"text_g", "text_l"};
    for (const char* key : keys) {
      const StringView text = node.get("inputs").get(key).as_text();
      if (text.empty()) continue;
      String s(out->allocator);
      if (s.assign(text)) (void)out->prompts.push_back(util::move(s));
    }
    return;
  }
  const Value& widgets = node.get("widgets_values");
  if (type == "CLIPTextEncode") {
    String text(out->allocator);
    if (ui_first_text(widgets, &text)) (void)out->prompts.push_back(util::move(text));
    return;
  }
  for (uint64_t i = 0; widgets.is_array() && i < widgets.size() && i < 2; ++i) {
    if (!widgets.at(i).is_text() || widgets.at(i).as_text().empty()) continue;
    String part(out->allocator);
    if (part.assign(widgets.at(i).as_text())) (void)out->prompts.push_back(util::move(part));
  }
}

void collect_workflow_nodes(const Value& nodes, bool api, ComfyWorkflow* out) {
  for (uint64_t i = 0; nodes.is_array() && i < nodes.size(); ++i) {
    const Value& node = nodes.at(i);
    if (!node.is_object()) continue;
    const StringView type = node.get("type").as_text();
    if (!type.empty() && type != "Note" && type != "MarkdownNote" && type != "PrimitiveNode" && type != "GetNode" && type != "SetNode" && type != "Reroute")
      add_node_type(out, type);
    collect_models_from_node(node, api, out);
    collect_prompt_from_node(node, api, out);
  }
}

void collect_api_nodes(const Value& prompt, ComfyWorkflow* out) {
  for (uint64_t i = 0; i < prompt.size(); ++i) {
    const Value& node = prompt.at(i);
    if (!node.is_object()) continue;
    add_node_type(out, node.get("class_type").as_text());
    collect_models_from_node(node, true, out);
    collect_prompt_from_node(node, true, out);
  }
}

// --- Input declarations from /object_info -----------------------------------

struct InputSpec {
  Value type;
  Value default_value;
  bool has_default = false;
  bool widget = false;
  bool control_after_generate = false;
  bool dynamic_combo = false;
  bool autogrow = false;
};

void read_input_spec(const Value& spec, InputSpec* out) {
  out->type = Value();
  out->default_value = Value();
  out->has_default = false;
  out->widget = false;
  out->control_after_generate = false;
  out->dynamic_combo = false;
  out->autogrow = false;
  if (!spec.is_array() || spec.size() == 0) return;
  out->type = spec.at(0);
  const Value& options = spec.at(1);
  if (out->type.is_text()) {
    out->dynamic_combo = out->type.as_text() == "COMFY_DYNAMICCOMBO_V3";
    out->autogrow = out->type.as_text() == "COMFY_AUTOGROW_V3";
  }
  if (options.is_object()) {
    out->widget = !options.get("forceInput").as_bool() &&
                  (out->type.is_array() || input_type_is_widget(out->type) || !options.get("widgetType").as_text().empty() || options.get("socketless").as_bool());
    out->control_after_generate = options.get("control_after_generate").as_bool();
    if (options.get("default").defined()) {
      out->default_value = options.get("default");
      out->has_default = true;
    }
  } else {
    out->widget = input_type_is_widget(out->type);
  }
  if (!out->has_default && out->type.is_array() && out->type.size() > 0) {
    out->default_value = out->type.at(0);
    out->has_default = true;
  }
}

bool is_control_keyword(StringView value) {
  return value == "fixed" || value == "increment" || value == "decrement" || value == "randomize";
}

bool is_load3d_button_value(const Value& value) {
  if (!value.is_text()) return false;
  const StringView text = value.as_text();
  return text == "upload3dmodel" || text == "uploadExtraResources" || text == "clear";
}

bool connection_compatible(StringView a, StringView b) {
  if (a == "*" || b == "*" || a.empty() || b.empty()) return true;
  StringView ra = a;
  while (!ra.empty()) {
    StringView pa;
    (void)ra.next_token(',', &pa);
    pa = pa.trimmed();
    if (pa == "*") return true;
    StringView rb = b;
    while (!rb.empty()) {
      StringView pb;
      (void)rb.next_token(',', &pb);
      if (pa.equals_ignore_case(pb.trimmed())) return true;
    }
  }
  return false;
}

}  // namespace

// --- Names ------------------------------------------------------------------

bool comfy_valid_template_name(StringView name) {
  if (name.empty() || name.size() > 120 || name[0] == '.' || name.starts_with("-")) return false;
  bool dot = false;
  for (const char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    if (!ok) return false;
    if (c == '.') {
      if (dot) return false;
      dot = true;
    } else {
      dot = false;
    }
  }
  return true;
}

bool comfy_valid_model_directory(StringView directory) {
  constexpr const char* kKnown[] = {"checkpoints", "clip", "clip_vision", "configs", "controlnet", "diffusion_models", "embeddings", "gligen", "hypernetworks",
                                    "loras", "model_patches", "photomakers", "style_models", "text_encoders", "upscale_models", "vae", "audio_encoders", "vae_approx"};
  for (const char* known : kKnown)
    if (directory == StringView(known)) return true;
  return false;
}

bool comfy_valid_model_name(StringView name) {
  if (name.empty() || name.size() > 1024 || name[0] == '/' || name.ends_with('/') || name.find("//") != StringView::npos || name.find('\\') != StringView::npos) return false;
  StringView rest = name, component;
  bool any = false;
  while (filesystem::next_component(&rest, &component)) {
    if (!filesystem::valid_name(component) || filesystem::is_dot(component)) return false;
    for (const char c : component)
      if (static_cast<uint8_t>(c) < ' ') return false;
    any = true;
  }
  return any;
}

// --- Reading workflows and templates ----------------------------------------

bool parse_comfy_workflow(allocators::IAllocator& allocator, StringView text, ComfyWorkflow* out, String* error) {
  out->document = Value();
  out->api_format = false;
  out->models.clear();
  out->prompts.clear();
  out->node_types.clear();
  const Value root = parse_json(allocator, text);
  if (!root.is_object()) return say(error, "This is not a ComfyUI workflow (it is not a JSON object)."), false;
  if (root.get("nodes").is_array()) {
    out->document = root;
    collect_workflow_nodes(root.get("nodes"), false, out);
    const Value& defs = root.get("definitions").get("subgraphs");
    for (uint64_t i = 0; defs.is_array() && i < defs.size(); ++i) collect_workflow_nodes(defs.at(i).get("nodes"), false, out);
    return true;
  }
  Value prompt = root;
  if (!is_api_prompt(root) && is_api_prompt(root.get("prompt"))) prompt = root.get("prompt");
  if (!is_api_prompt(prompt)) return say(error, "This is not a ComfyUI workflow: it has neither a list of UI nodes nor an API prompt."), false;
  out->document = prompt;
  out->api_format = true;
  collect_api_nodes(prompt, out);
  return true;
}

bool parse_comfy_template_index(allocators::IAllocator& allocator, StringView text, List<ComfyTemplate>* out, String* error) {
  out->clear();
  const Value root = parse_json(allocator, text);
  if (!root.is_array()) return say(error, "The list of ComfyUI workflows from the repository is not valid."), false;
  for (uint64_t c = 0; c < root.size(); ++c) {
    const Value& category = root.at(c);
    if (!category.is_object()) continue;
    const StringView category_name = category.get("category").as_text().empty() ? category.get("title").as_text() : category.get("category").as_text();
    const Value& templates = category.get("templates");
    for (uint64_t i = 0; templates.is_array() && i < templates.size(); ++i) {
      const Value& t = templates.at(i);
      if (!t.is_object()) continue;
      const StringView name = t.get("name").as_text();
      if (!comfy_valid_template_name(name)) continue;
      ComfyTemplate item(allocator);
      if (!(item.name.assign(name) && item.title.assign(t.get("title").as_text()) && item.description.assign(t.get("description").as_text()) &&
            item.category.assign(category_name) && item.media_type.assign(t.get("mediaType").as_text())))
        return say(error, "There is not enough memory to read the list of ComfyUI workflows."), false;
      for (uint64_t m = 0; m < t.get("models").size(); ++m) {
        const StringView model = t.get("models").at(m).as_text();
        if (model.empty()) continue;
        (void)((!item.models.empty() && (item.models.append(", ") || true)) && item.models.append(model));
      }
      for (uint64_t m = 0; m < t.get("tags").size(); ++m) {
        const StringView tag = t.get("tags").at(m).as_text();
        if (tag.empty()) continue;
        (void)((!item.tags.empty() && (item.tags.append(", ") || true)) && item.tags.append(tag));
      }
      if (!out->push_back(util::move(item))) return say(error, "There is not enough memory to read the list of ComfyUI workflows."), false;
    }
  }
  return true;
}

bool search_comfy_templates(const List<ComfyTemplate>& all, StringView query, uint64_t limit, List<const ComfyTemplate*>* out) {
  out->clear();
  for (const ComfyTemplate& t : all) {
    if (out->count() >= limit) break;
    bool all_match = true;
    StringView rest = query;
    for (StringView word; rest.next_token(' ', &word);) {
      word = word.trimmed();
      if (word.empty()) continue;
      const bool match = contains_ci(t.name.view(), word) || contains_ci(t.title.view(), word) || contains_ci(t.description.view(), word) ||
                         contains_ci(t.category.view(), word) || contains_ci(t.models.view(), word) || contains_ci(t.tags.view(), word);
      if (!match) {
        all_match = false;
        break;
      }
    }
    if (all_match && !out->push_back(&t)) return false;
  }
  return true;
}

// --- The UI format to the API prompt ----------------------------------------

namespace {

struct FlatLink {
  explicit FlatLink(allocators::IAllocator& a) : from(a), value() {}
  String from;
  uint32_t slot = 0;
  bool literal = false;
  Value value;
};

struct FlatNode {
  explicit FlatNode(allocators::IAllocator& a) : id(a), node() {}
  String id;
  Value node;
  bool bypassed = false, muted = false;
  UniquePointer<List<int64_t>> links;      // one per entry of node.inputs: the FlatLink number (from 1), or 0
};

struct Source {
  explicit Source(allocators::IAllocator& a) : value(), from(a) {}
  bool literal = false;
  Value value;
  String from;
  uint32_t slot = 0;
};

bool source_empty(const Source& s) { return !s.literal && s.from.empty(); }

struct InstanceOutput {
  explicit InstanceOutput(allocators::IAllocator& a) : source(a) {}
  bool defined = false;
  Source source;
};

struct Instance {
  explicit Instance(allocators::IAllocator& a) : id(a) {}
  String id;
  UniquePointer<List<InstanceOutput>> outputs;
};

struct SetVariable {
  explicit SetVariable(allocators::IAllocator& a) : name(a), source(a) {}
  String name;
  Source source;
};

struct ScopeLink {
  explicit ScopeLink(allocators::IAllocator& a) : id(a), from(a), to(a) {}
  String id, from, to;
  uint32_t from_slot = 0, to_slot = 0;
};

struct SubgraphDef {
  explicit SubgraphDef(allocators::IAllocator& a) : id(a) {}
  String id;
  Value definition;
};

struct Converter {
  Converter(allocators::IAllocator& a, const Value& info) : allocator(a), object_info(info), nodes(a), links(a), instances(a), subgraphs(a), sets(a), link_errors(a) {}
  allocators::IAllocator& allocator;
  const Value& object_info;
  List<FlatNode> nodes;
  List<FlatLink> links;
  List<Instance> instances;
  List<SubgraphDef> subgraphs;
  List<SetVariable> sets;
  List<String> link_errors;
  uint32_t expansion = 0;
  mutable bool trace_dropped = false;

  const FlatNode* node_by_id(StringView id) const {
    for (const FlatNode& n : nodes)
      if (n.id == id) return &n;
    return nullptr;
  }
  const Instance* instance_by_id(StringView id) const {
    for (const Instance& i : instances)
      if (i.id == id) return &i;
    return nullptr;
  }
  const SubgraphDef* subgraph_by_id(StringView id) const {
    for (const SubgraphDef& s : subgraphs)
      if (s.id == id) return &s;
    return nullptr;
  }
  const Value* node_in(const Value& nodes_value, StringView id) const {
    String text(allocator);
    for (uint64_t i = 0; nodes_value.is_array() && i < nodes_value.size(); ++i) {
      const Value& node = nodes_value.at(i);
      if (node.is_object() && id_text(node.get("id"), &text) && text == id) return &node;
    }
    return nullptr;
  }

  // The saved widget value of an interior node, by name or by its schema position. This is the value the front-end seeds a promoted
  // subgraph widget with when the host instance has no value of its own.
  bool node_widget_value(const Value& node, StringView widget_name, Value* out) const {
    const Value& widgets = node.get("widgets_values");
    const Value& named = node.get("widgets_values_named");
    if (widgets.is_object() && widgets.get(widget_name).defined()) {
      *out = widgets.get(widget_name);
      return true;
    }
    if (named.is_object() && named.get(widget_name).defined()) {
      *out = named.get(widget_name);
      return true;
    }
    if (!widgets.is_array()) return false;
    const Value& schema = object_info.get(node.get("type").as_text());
    if (!schema.is_object()) return false;
    uint64_t index = 0;
    const auto read_section = [&](auto&& self, const Value& section, const Value& order, StringView prefix) -> bool {
      if (!section.is_object()) return false;
      const uint64_t count = order.is_array() ? order.size() : section.size();
      for (uint64_t i = 0; i < count; ++i) {
        const StringView key = order.is_array() ? order.at(i).as_text() : section.key_at(i);
        if (key.empty()) continue;
        String full_storage(allocator);
        StringView full = key;
        if (!prefix.empty()) {
          if (!full_storage.assign(prefix) || !full_storage.push_back('.') || !full_storage.append(key)) return false;
          full = full_storage.view();
        }
        const Value& spec_value = section.get(key);
        InputSpec spec;
        read_input_spec(spec_value, &spec);
        if (!spec.widget) continue;
        const bool have = index < widgets.size();
        Value selected;
        if (have) selected = widgets.at(index);
        ++index;
        if (spec.control_after_generate && index < widgets.size() && widgets.at(index).is_text() && is_control_keyword(widgets.at(index).as_text())) ++index;
        if (full == widget_name) {
          if (!have) return false;
          *out = selected;
          return true;
        }
        if (spec.dynamic_combo && have && selected.is_text()) {
          const Value& options = spec_value.is_array() ? spec_value.at(1).get("options") : Value();
          for (uint64_t o = 0; options.is_array() && o < options.size(); ++o) {
            if (options.at(o).get("key").as_text() != selected.as_text()) continue;
            const Value& chosen = options.at(o).get("inputs");
            if (self(self, chosen.get("required"), Value(), full)) return true;
            if (self(self, chosen.get("optional"), Value(), full)) return true;
            break;
          }
        }
      }
      return false;
    };
    return read_section(read_section, schema.get("input").get("required"), schema.get("input_order").get("required"), StringView()) ||
           read_section(read_section, schema.get("input").get("optional"), schema.get("input_order").get("optional"), StringView());
  }

  // The value a subgraph host instance holds for a promoted input, as the front-end stores it: quarantined legacy values by name
  // first, then named values, then the positional widgets_values list.
  bool host_promoted_value(const Value& host, StringView input_name, uint32_t value_index, Value* out) const {
    const Value& quarantine = host.get("properties").get("proxyWidgetErrorQuarantine");
    for (uint64_t i = quarantine.is_array() ? quarantine.size() : 0; i-- > 0;) {
      const Value& entry = quarantine.at(i);
      if (!entry.is_object() || !entry.get("hostValue").defined()) continue;
      const Value& original = entry.get("originalEntry");
      if (!original.is_array() || original.size() < 2 || original.at(1).as_text() != input_name) continue;
      const Value& source = original.at(0);
      if ((source.is_int() && source.as_int() == -1) || source.as_text() == "-1") {
        *out = entry.get("hostValue");
        return true;
      }
    }
    const Value& named = host.get("widgets_values_named");
    if (named.is_object() && named.get(input_name).defined()) {
      *out = named.get(input_name);
      return true;
    }
    const Value& values = host.get("widgets_values");
    if (values.is_array() && value_index < values.size()) {
      *out = values.at(value_index);
      return true;
    }
    return false;
  }

  bool fail(StringView message) {
    String s(allocator);
    if (s.assign(message)) (void)link_errors.push_back(util::move(s));
    return false;
  }
  bool fail(StringView a, StringView b, StringView c = StringView()) {
    String s(allocator);
    if (s.assign(a) && s.append(b) && s.append(c)) (void)link_errors.push_back(util::move(s));
    return false;
  }

  void copy_source(Source* out, const Source& in) const {
    out->literal = in.literal;
    out->value = in.value;
    (void)out->from.assign(in.from.view());
    out->slot = in.slot;
  }

  bool origin_source(StringView prefix, const List<Source>* boundary, StringView origin_id, uint32_t origin_slot, Source* out) {
    out->literal = false;
    out->value = Value();
    (void)out->from.assign(StringView());
    out->slot = 0;
    if (origin_id == "-10" && boundary) {
      if (origin_slot >= boundary->count()) return fail("A link comes from a subgraph input that does not exist.");
      copy_source(out, (*boundary)[origin_slot]);
      return true;
    }
    if (!out->from.assign(prefix) || !out->from.append(origin_id)) return fail("There is not enough memory for this workflow.");
    out->slot = origin_slot;
    return true;
  }

  bool build_scope_links(const Value& links_value, List<ScopeLink>* out) {
    for (uint64_t i = 0; i < links_value.size(); ++i) {
      const Value& row = links_value.at(i);
      ScopeLink link(allocator);
      if (row.is_array() && row.size() >= 6) {
        if (!(id_text(row.at(0), &link.id) && id_text(row.at(1), &link.from) && id_text(row.at(3), &link.to))) continue;
        link.from_slot = static_cast<uint32_t>(row.at(2).as_int(0));
        link.to_slot = static_cast<uint32_t>(row.at(4).as_int(0));
      } else if (row.is_object()) {
        if (!(id_text(row.get("id"), &link.id) && id_text(row.get("origin_id"), &link.from) && id_text(row.get("target_id"), &link.to))) continue;
        link.from_slot = static_cast<uint32_t>(row.get("origin_slot").as_int(0));
        link.to_slot = static_cast<uint32_t>(row.get("target_slot").as_int(0));
      } else {
        continue;
      }
      if (!out->push_back(util::move(link))) return fail("There is not enough memory for this workflow.");
    }
    return true;
  }

  // Adds a node (or a bypassed/muted subgraph instance) with its input links resolved through `scope`.
  bool add_flat(const Value& node, String* global_id, int64_t mode, StringView prefix, const List<Source>* boundary, const List<ScopeLink>& scope) {
    FlatNode flat(allocator);
    flat.id = util::move(*global_id);
    flat.node = node;
    flat.muted = mode == 2, flat.bypassed = mode == 4;
    const Value& node_inputs = node.get("inputs");
    flat.links = UniquePointer<List<int64_t>>::make(allocator, allocator);
    if (!flat.links || !flat.links->resize(node_inputs.size())) return fail("There is not enough memory for this workflow.");
    for (uint64_t i = 0; i < node_inputs.size(); ++i) {
      String link_id(allocator);
      if (!id_text(node_inputs.at(i).get("link"), &link_id)) continue;
      const ScopeLink* found = nullptr;
      for (const ScopeLink& sl : scope)
        if (sl.id == link_id.view()) {
          found = &sl;
          break;
        }
      if (!found) continue;
      Source source(allocator);
      if (!origin_source(prefix, boundary, found->from.view(), found->from_slot, &source)) return false;
      if (source_empty(source)) continue;
      FlatLink link(allocator);
      if (source.literal) {
        link.literal = true;
        link.value = source.value;
      } else {
        if (!link.from.assign(source.from.view())) return fail("There is not enough memory for this workflow.");
        link.slot = source.slot;
      }
      if (!links.push_back(util::move(link))) return fail("There is not enough memory for this workflow.");
      (*flat.links)[i] = static_cast<int64_t>(links.count());
    }
    return nodes.push_back(util::move(flat)) || fail("There is not enough memory for this workflow.");
  }

  bool expand_scope(const Value& nodes_value, const Value& links_value, StringView prefix, const List<Source>* boundary, uint32_t depth) {
    if (depth > 8 || ++expansion > 20000) return fail("The workflow's subgraphs are nested too deeply.");
    List<ScopeLink> scope(allocator);
    if (!build_scope_links(links_value, &scope)) return false;
    for (uint64_t i = 0; i < nodes_value.size(); ++i) {
      const Value& node = nodes_value.at(i);
      if (!node.is_object()) continue;
      String local_id(allocator), global_id(allocator);
      if (!id_text(node.get("id"), &local_id)) continue;
      if (!global_id.assign(prefix) || !global_id.append(local_id.view())) return fail("There is not enough memory for this workflow.");
      const StringView type = node.get("type").as_text();
      const int64_t mode = node.get("mode").as_int(0);
      const SubgraphDef* def = subgraph_by_id(type);
      if (def && mode != 2 && mode != 4) {
        const Value& definition = def->definition;
        List<ScopeLink> inner_scope(allocator);
        if (!build_scope_links(definition.get("links"), &inner_scope)) return false;
        List<Source> input_sources(allocator);
        const Value& def_inputs = definition.get("inputs");
        const Value& host_inputs = node.get("inputs");
        uint32_t value_index = 0;
        for (uint64_t in = 0; def_inputs.is_array() && in < def_inputs.size(); ++in) {
          const Value& in_def = def_inputs.at(in);
          Source source(allocator);
          bool linked = false, promoted_widget = false;
          Value fallback;
          bool has_fallback = false;
          StringView input_name;
          if (in_def.is_object()) {
            input_name = in_def.get("name").as_text();
            for (uint64_t h = 0; host_inputs.is_array() && h < host_inputs.size() && !linked; ++h) {
              const Value& entry = host_inputs.at(h);
              if (entry.get("name").as_text() != input_name) continue;
              String link_id(allocator);
              if (!id_text(entry.get("link"), &link_id)) continue;
              for (const ScopeLink& sl : scope) {
                if (sl.id != link_id.view()) continue;
                if (!origin_source(prefix, boundary, sl.from.view(), sl.from_slot, &source)) return false;
                linked = true;
                break;
              }
            }
            // The front-end walks the input's boundary links in order and takes the first link whose interior target is a
            // widget-backed input. A host with no value of its own seeds that widget from the interior source widget's value.
            const Value& link_ids = in_def.get("linkIds");
            for (uint64_t li = 0; link_ids.is_array() && li < link_ids.size(); ++li) {
              String link_id(allocator);
              if (!id_text(link_ids.at(li), &link_id)) continue;
              uint32_t owners = 0;
              for (uint64_t di = 0; di < def_inputs.size(); ++di) {
                const Value& other_ids = def_inputs.at(di).get("linkIds");
                for (uint64_t oi = 0; other_ids.is_array() && oi < other_ids.size(); ++oi) {
                  String other_id(allocator);
                  if (id_text(other_ids.at(oi), &other_id) && other_id == link_id.view()) ++owners;
                }
              }
              if (owners != 1) continue;
              const ScopeLink* found = nullptr;
              for (const ScopeLink& sl : inner_scope)
                if (sl.id == link_id.view()) {
                  found = &sl;
                  break;
                }
              if (!found || found->from != "-10") continue;
              const Value* target = node_in(definition.get("nodes"), found->to.view());
              if (!target) continue;
              if (subgraph_by_id(target->get("type").as_text())) continue;
              const Value& target_inputs = target->get("inputs");
              if (!target_inputs.is_array() || found->to_slot >= target_inputs.size()) continue;
              const Value& target_input = target_inputs.at(found->to_slot);
              const Value& marker = target_input.get("widget");
              if (!(marker.is_object() || marker.as_bool())) continue;
              StringView widget_name = marker.is_object() ? marker.get("name").as_text() : StringView();
              if (widget_name.empty()) widget_name = target_input.get("name").as_text();
              if (widget_name.empty()) widget_name = input_name;
              promoted_widget = true;
              has_fallback = node_widget_value(*target, widget_name, &fallback);
              break;
            }
            if (!promoted_widget && !link_ids.is_array() && input_type_is_widget(in_def.get("type"))) promoted_widget = true;
          }
          if (!linked && promoted_widget) {
            Value host_value;
            if (host_promoted_value(node, input_name, value_index, &host_value)) {
              source.literal = true;
              source.value = host_value;
            } else if (has_fallback) {
              source.literal = true;
              source.value = fallback;
            }
          }
          if (promoted_widget) ++value_index;
          if (!input_sources.push_back(util::move(source))) return fail("There is not enough memory for this workflow.");
        }
        // What the definition's outputs point to.
        String child(allocator);
        if (!child.assign(global_id.view()) || !child.push_back(':')) return fail("There is not enough memory for this workflow.");
        UniquePointer<List<InstanceOutput>> outputs = UniquePointer<List<InstanceOutput>>::make(allocator, allocator);
        if (!outputs) return fail("There is not enough memory for this workflow.");
        const Value& def_outputs = definition.get("outputs");
        for (uint64_t o = 0; def_outputs.is_array() && o < def_outputs.size(); ++o)
          if (!outputs->push_back(InstanceOutput(allocator))) return fail("There is not enough memory for this workflow.");
        const Value& def_links = definition.get("links");
        for (uint64_t j = 0; def_links.is_array() && j < def_links.size(); ++j) {
          const Value& row = def_links.at(j);
          String target(allocator), origin(allocator);
          uint32_t target_slot = 0, origin_slot = 0;
          if (row.is_object()) {
            if (!(id_text(row.get("target_id"), &target) && id_text(row.get("origin_id"), &origin))) continue;
            target_slot = static_cast<uint32_t>(row.get("target_slot").as_int(0));
            origin_slot = static_cast<uint32_t>(row.get("origin_slot").as_int(0));
          } else if (row.is_array() && row.size() >= 6) {
            if (!(id_text(row.at(3), &target) && id_text(row.at(1), &origin))) continue;
            target_slot = static_cast<uint32_t>(row.at(4).as_int(0));
            origin_slot = static_cast<uint32_t>(row.at(2).as_int(0));
          } else {
            continue;
          }
          if (target != "-20" || target_slot >= outputs->count()) continue;
          Source s(allocator);
          if (origin == "-10") {
            if (!origin_source(prefix, &input_sources, origin.view(), origin_slot, &s)) return false;
          } else {
            if (!s.from.assign(child.view()) || !s.from.append(origin.view())) return fail("There is not enough memory for this workflow.");
            s.slot = origin_slot;
          }
          if (source_empty(s)) continue;
          (*outputs)[target_slot].defined = true;
          copy_source(&(*outputs)[target_slot].source, s);
        }
        if (!expand_scope(definition.get("nodes"), definition.get("links"), child.view(), &input_sources, depth + 1)) return false;
        Instance instance(allocator);
        instance.id = util::move(global_id);
        instance.outputs = util::move(outputs);
        if (!instances.push_back(util::move(instance))) return fail("There is not enough memory for this workflow.");
        continue;
      }
      if (!add_flat(node, &global_id, mode, prefix, boundary, scope)) return false;
    }
    return true;
  }

  bool trace_link(const FlatNode& node, uint64_t input_index, Source* out, uint32_t depth) const;
  bool trace_source(const Source& in, Source* out, uint32_t depth) const;
  bool collect_reachable(List<String>* out) const;
};

// The nodes ComfyUI validates when it runs a prompt: the output nodes and everything their inputs lead to. Other nodes stay in the prompt
// (the front-end writes every un-muted node) but the server never runs them, so their missing required inputs are not errors.
bool Converter::collect_reachable(List<String>* out) const {
  out->clear();
  const auto remember = [&](StringView id) {
    for (const String& seen : *out)
      if (seen == id) return true;
    String copy(allocator);
    return copy.assign(id) && out->push_back(util::move(copy));
  };
  for (const FlatNode& fn : nodes) {
    if (fn.muted || fn.bypassed) continue;
    const Value& schema = object_info.get(fn.node.get("type").as_text());
    if (schema.is_object() && schema.get("output_node").as_bool() && !remember(fn.id.view())) return false;
  }
  for (uint64_t index = 0; index < out->count(); ++index) {
    const FlatNode* fn = node_by_id((*out)[index].view());
    if (!fn || !fn->links) continue;
    const Value& inputs = fn->node.get("inputs");
    for (uint64_t i = 0; inputs.is_array() && i < inputs.size() && i < fn->links->count(); ++i) {
      if ((*fn->links)[i] <= 0) continue;
      Source source(allocator);
      trace_dropped = false;
      if (!trace_link(*fn, i, &source, 0)) continue;
      if (source.literal || source.from.empty()) continue;
      if (!node_by_id(source.from.view())) continue;
      if (!remember(source.from.view())) return false;
    }
  }
  return true;
}

bool Converter::trace_link(const FlatNode& node, uint64_t input_index, Source* out, uint32_t depth) const {
  const int64_t link_number = (*node.links)[input_index];
  if (link_number <= 0 || static_cast<uint64_t>(link_number) > links.count()) return false;
  const FlatLink& link = links[static_cast<uint64_t>(link_number) - 1];
  if (link.literal) {
    out->literal = true;
    out->value = link.value;
    (void)out->from.assign(StringView());
    out->slot = 0;
    return true;
  }
  Source next(allocator);
  if (!next.from.assign(link.from.view())) return false;
  next.slot = link.slot;
  return trace_source(next, out, depth + 1);
}

bool Converter::trace_source(const Source& in, Source* out, uint32_t depth) const {
  if (in.literal) {
    copy_source(out, in);
    return true;
  }
  if (depth > 100) return false;
  if (const Instance* instance = instance_by_id(in.from.view())) {
    if (!instance->outputs || in.slot >= instance->outputs->count() || !(*instance->outputs)[in.slot].defined) {
      // A subgraph output whose inner link is missing is dropped by the front-end, so this input has no value.
      trace_dropped = true;
      return false;
    }
    return trace_source((*instance->outputs)[in.slot].source, out, depth + 1);
  }
  const FlatNode* node = node_by_id(in.from.view());
  if (!node) return false;
  const StringView type = node->node.get("type").as_text();
  if (type == "PrimitiveNode") {
    const Value& widgets = node->node.get("widgets_values");
    out->literal = true;
    out->value = widgets.is_array() && widgets.size() > 0 ? widgets.at(0) : widgets.get("value");
    (void)out->from.assign(StringView());
    out->slot = 0;
    return true;
  }
  if (type == "Reroute") {
    if (!node->links || node->links->count() == 0 || (*node->links)[0] <= 0) return false;
    return trace_link(*node, 0, out, depth + 1);
  }
  if (type == "GetNode") {
    const Value& widgets = node->node.get("widgets_values");
    String name(allocator);
    if (!(widgets.is_array() && widgets.size() > 0 ? id_text(widgets.at(0), &name) : false)) return false;
    for (uint64_t i = sets.count(); i-- > 0;)
      if (sets[i].name == name.view()) return trace_source(sets[i].source, out, depth + 1);
    return false;
  }
  if (type == "SetNode" || type == "Note" || type == "MarkdownNote") return false;
  if (node->muted) {
    trace_dropped = true;
    return false;
  }
  if (node->bypassed) {
    const Value& outputs = node->node.get("outputs");
    const StringView out_type = outputs.at(in.slot).get("type").as_text();
    const Value& inputs = node->node.get("inputs");
    int64_t chosen = -1;
    if (!node->links) return false;
    if (in.slot < inputs.size() && (*node->links)[in.slot] > 0 && connection_compatible(inputs.at(in.slot).get("type").as_text(), out_type)) chosen = static_cast<int64_t>(in.slot);
    if (chosen < 0) {
      int64_t exact = -1, compat = -1;
      for (uint64_t i = 0; i < inputs.size(); ++i) {
        if ((*node->links)[i] <= 0) continue;
        const StringView in_type = inputs.at(i).get("type").as_text();
        if (exact < 0 && in_type == out_type) exact = static_cast<int64_t>(i);
        if (compat < 0 && connection_compatible(in_type, out_type)) compat = static_cast<int64_t>(i);
      }
      chosen = exact >= 0 ? exact : compat;
    }
    if (chosen < 0) {
      trace_dropped = true;
      return false;
    }
    return trace_link(*node, static_cast<uint64_t>(chosen), out, depth + 1);
  }
  copy_source(out, in);
  return true;
}

// Builds one API node from a UI node. Sets *skip if the node does not belong in a prompt. With missing_nodes, a node type the server does not
// have is skipped and named there instead of being an error.
bool convert_node(const Converter& c, const FlatNode& fn, bool require_inputs, Value* out, bool* skip, String* error, List<ComfyMissing>* missing_nodes) {
  *skip = false;
  const StringView type = fn.node.get("type").as_text();
  if (type.empty() || fn.muted || fn.bypassed || type == "Note" || type == "MarkdownNote" || type == "PrimitiveNode" || type == "GetNode" || type == "SetNode" ||
      type == "Reroute" || type == "LoadImageOutput") {
    *skip = true;
    return true;
  }
  allocators::IAllocator& a = c.allocator;
  const Value& schema = c.object_info.get(type);
  if (!schema.is_object()) {
    if (!missing_nodes) return say(error, "This workflow uses a node that the ComfyUI server does not have: ", type, "."), false;
    bool seen = false;
    for (const ComfyMissing& m : *missing_nodes)
      if (m.kind == ComfyMissingKind::NodeType && m.node_type == type) seen = true;
    if (!seen) {
      ComfyMissing m(a);
      m.kind = ComfyMissingKind::NodeType;
      if (!m.node_type.assign(type) || !missing_nodes->push_back(util::move(m))) return say(error, "There is not enough memory for this workflow."), false;
    }
    *skip = true;
    return true;
  }

  Value inputs = Value::object(a);
  if (!inputs.defined()) return say(error, "There is not enough memory for this workflow."), false;
  List<String> linked(a), dropped(a);

  const Value& node_inputs = fn.node.get("inputs");
  for (uint64_t i = 0; node_inputs.is_array() && i < node_inputs.size(); ++i) {
    const StringView name = node_inputs.at(i).get("name").as_text();
    if (name.empty() || !fn.links || i >= fn.links->count() || (*fn.links)[i] <= 0) continue;
    Source source(a);
    c.trace_dropped = false;
    if (!c.trace_link(fn, i, &source, 0)) {
      // A link from a muted or bypassed node, or from a subgraph output with no inner link, resolves to no value in ComfyUI.
      // The front-end leaves that input out of the prompt.
      if (c.trace_dropped) {
        String dropped_name(a);
        if (!dropped_name.assign(name) || !dropped.push_back(util::move(dropped_name))) return say(error, "There is not enough memory for this workflow."), false;
        continue;
      }
      return say(error, "A link into the node \"", fn.id.view(), "\" comes from a node that is not in the workflow or is muted."), false;
    }
    String name_copy(a);
    if (!name_copy.assign(name) || !linked.push_back(util::move(name_copy))) return say(error, "There is not enough memory for this workflow."), false;
    if (source.literal) {
      if (!inputs.set(name, source.value)) return say(error, "There is not enough memory for this workflow."), false;
    } else {
      Value pair = Value::array(a), id;
      if (!pair.defined() || !text_value(a, source.from.view(), &id)) return say(error, "There is not enough memory for this workflow."), false;
      if (!pair.push(id) || !pair.push(Value::integer(source.slot)) || !inputs.set(name, pair)) return say(error, "There is not enough memory for this workflow."), false;
    }
  }
  const auto is_linked = [&](StringView name) {
    for (const String& n : linked)
      if (n == name) return true;
    return false;
  };
  const auto is_dropped = [&](StringView name) {
    for (const String& n : dropped)
      if (n == name) return true;
    return false;
  };

  const Value& widgets = fn.node.get("widgets_values");
  const Value& widgets_named = fn.node.get("widgets_values_named");
  const bool named_values = widgets.is_object();
  uint64_t widget_index = 0;

  const auto missing_input = [&](StringView name) {
    return (error->clear(), error->append("The node \"") && error->append(fn.id.view()) && error->append("\" (") && error->append(type) &&
            error->append(") needs the input \"") && error->append(name) && error->append("\".\""), false);
  };
  const auto set_input = [&](StringView name, Value value) {
    if (value.is_array()) {
      Value wrapped = Value::object(a);
      if (!wrapped.defined() || !wrapped.set("__value__", value)) return false;
      value = wrapped;
    }
    return inputs.set(name, value);
  };
  const auto dom_widget_default = [&](const InputSpec& spec, Value* value) {
    if (!spec.type.is_text()) return false;
    const StringView t = spec.type.as_text();
    if (t == "LOAD_3D" || t == "LOAD_3D_ADVANCED" || t == "PREVIEW_3D") *value = Value::text(a, StringView());
    else if (t == "BOUNDING_BOXES" || t == "COLORS") *value = Value::array(a);
    else return false;
    return value->defined();
  };
  const auto consume_widget = [&](StringView name, bool skip, const InputSpec& spec, bool top_level, Value* value, bool* have) {
    *have = false;
    if (named_values || widgets_named.is_object()) {
      if (widgets.is_object() && widgets.get(name).defined()) *value = widgets.get(name), *have = true;
      else if (widgets_named.is_object() && widgets_named.get(name).defined()) *value = widgets_named.get(name), *have = true;
    } else if (widgets.is_array()) {
      bool buttons_skipped = false;
      if (!skip && top_level && spec.type.is_text() && spec.type.as_text() == "LOAD_3D") {
        // The front-end's 3D viewer adds "upload 3d model", "upload extra resources" and "clear" button widgets before the viewport
        // widget of a node with a model_file widget (Load3D, and old Load3DAdvanced saves). Those values sit in widgets_values too.
        const Value& model_file = schema.get("input").get("required").get("model_file");
        InputSpec model_spec;
        read_input_spec(model_file, &model_spec);
        if (model_spec.widget) {
          if (type == "Load3DAdvanced") {
            if (widget_index + 1 < widgets.size() && widgets.at(widget_index).is_text() && widgets.at(widget_index).as_text() == "upload3dmodel" &&
                widgets.at(widget_index + 1).is_text() && widgets.at(widget_index + 1).as_text() == "uploadExtraResources") {
              uint64_t skip_count = widgets.size() - widget_index;
              if (skip_count > 3) skip_count = 3;
              widget_index += skip_count;
              buttons_skipped = true;
            }
          } else {
            while (widget_index < widgets.size() && is_load3d_button_value(widgets.at(widget_index))) {
              ++widget_index;
              buttons_skipped = true;
            }
          }
        }
      }
      if (widget_index < widgets.size()) {
        const Value saved = widgets.at(widget_index++);
        if (!skip) {
          *value = saved;
          *have = true;
        }
        // A linked widget input still holds its saved value in widgets_values, so the next widget keeps its place.
        if (spec.control_after_generate && widget_index < widgets.size() && widgets.at(widget_index).is_text() && is_control_keyword(widgets.at(widget_index).as_text())) ++widget_index;
      } else if (!skip && buttons_skipped && spec.type.is_text() && spec.type.as_text() == "LOAD_3D") {
        // A save that ends after its button values still names the viewport slot; the empty value is its state.
        *value = Value::text(a, StringView());
        *have = value->defined();
      }
    }
    // Old saves have no widgets_values at all for a node the front-end later gave a DOM widget (3D viewport state and the like).
    if (!*have && !skip && dom_widget_default(spec, value)) *have = true;
  };

  const auto process_section = [&](auto&& self, const Value& section, const Value& order, bool required, StringView prefix) -> bool {
    if (!section.is_object()) return true;
    const uint64_t count = order.is_array() ? order.size() : section.size();
    for (uint64_t i = 0; i < count; ++i) {
      const StringView key = order.is_array() ? order.at(i).as_text() : section.key_at(i);
      if (key.empty()) continue;
      String full_storage(a);
      StringView full = key;
      if (!prefix.empty()) {
        if (!full_storage.assign(prefix) || !full_storage.push_back('.') || !full_storage.append(key)) return say(error, "There is not enough memory for this workflow."), false;
        full = full_storage.view();
      }
      if (is_dropped(full)) continue;
      const Value& spec_value = section.get(key);
      InputSpec spec;
      read_input_spec(spec_value, &spec);
      const bool linked_here = is_linked(full);
      const Value& options = spec_value.is_array() ? spec_value.at(1) : Value();

      if (spec.autogrow) {
        const Value& tmpl = options.get("template");
        const Value& tmpl_input = tmpl.get("input");
        const Value& tmpl_required = tmpl_input.get("required");
        const Value& tmpl_optional = tmpl_input.get("optional");
        const Value& tmpl_section = tmpl_required.is_object() && tmpl_required.size() > 0 ? tmpl_required : tmpl_optional;
        const bool tmpl_is_required = tmpl_required.is_object() && tmpl_required.size() > 0;
        InputSpec item_spec;
        if (tmpl_section.is_object() && tmpl_section.size() > 0) read_input_spec(tmpl_section.at(0), &item_spec);
        const uint64_t min = static_cast<uint64_t>(tmpl.get("min").as_int(0));
        const Value& names = tmpl.get("names");
        const bool use_names = names.is_array() && names.size() > 0;
        const uint64_t max = use_names ? names.size() : static_cast<uint64_t>(tmpl.get("max").as_int(0));
        const StringView item_prefix = tmpl.get("prefix").as_text();
        const uint64_t limit = max > 100 ? 100 : max;
        for (uint64_t item = 0; item < limit; ++item) {
          String component(a), item_full(a);
          if (use_names) {
            if (!component.assign(names.at(item).as_text())) return say(error, "There is not enough memory for this workflow."), false;
          } else {
            if (item_prefix.empty()) break;
            if (!(component.assign(item_prefix) && component.append_uint(item))) return say(error, "There is not enough memory for this workflow."), false;
          }
          if (!(item_full.assign(full) && item_full.push_back('.') && item_full.append(component.view()))) return say(error, "There is not enough memory for this workflow."), false;
          if (is_linked(item_full.view())) continue;
          Value named_value;
          bool have_named = false;
          if (widgets.is_object() && widgets.get(item_full.view()).defined()) named_value = widgets.get(item_full.view()), have_named = true;
          else if (widgets_named.is_object() && widgets_named.get(item_full.view()).defined()) named_value = widgets_named.get(item_full.view()), have_named = true;
          if (have_named) {
            if (!set_input(item_full.view(), named_value)) return say(error, "There is not enough memory for this workflow."), false;
            continue;
          }
          const bool item_required = tmpl_is_required && item < min;
          if (item_required && require_inputs) return missing_input(item_full.view());
          // Optional autogrow entries that are absent stay out of the API prompt.
          (void)item_spec;
        }
        continue;
      }

      if (spec.widget) {
        Value value;
        bool have_value = false;
        consume_widget(full, linked_here, spec, prefix.empty(), &value, &have_value);
        if (linked_here) {
          if (!spec.dynamic_combo) continue;
        } else if (have_value) {
          if (!set_input(full, value)) return say(error, "There is not enough memory for this workflow."), false;
        } else if (spec.has_default) {
          if (!set_input(full, spec.default_value)) return say(error, "There is not enough memory for this workflow."), false;
          value = spec.default_value;
          have_value = true;
        } else if (required && !spec.dynamic_combo) {
          if (options.get("socketless").as_bool()) {
            if (!set_input(full, Value::null())) return say(error, "There is not enough memory for this workflow."), false;
          } else if (require_inputs) {
            return missing_input(full);
          }
        }
        if (spec.dynamic_combo && !linked_here) {
          const Value* selected = nullptr;
          if (have_value) {
            const Value& opts = options.get("options");
            for (uint64_t o = 0; opts.is_array() && o < opts.size(); ++o)
              if (opts.at(o).get("key").as_text() == value.as_text()) {
                selected = &opts.at(o);
                break;
              }
          }
          if (selected) {
            const Value& chosen = selected->get("inputs");
            if (!self(self, chosen.get("required"), chosen.get("required").defined() ? Value() : Value(), true, full)) return false;
            if (!self(self, chosen.get("optional"), Value(), false, full)) return false;
          }
        }
      } else {
        if (linked_here) continue;
        Value named_value;
        bool have_named = false;
        if (widgets.is_object() && widgets.get(full).defined()) named_value = widgets.get(full), have_named = true;
        else if (widgets_named.is_object() && widgets_named.get(full).defined()) named_value = widgets_named.get(full), have_named = true;
        if (have_named) {
          if (!set_input(full, named_value)) return say(error, "There is not enough memory for this workflow."), false;
        } else if (spec.has_default && !inputs.has(full)) {
          if (!set_input(full, spec.default_value)) return say(error, "There is not enough memory for this workflow."), false;
        } else if (required && !inputs.has(full)) {
          if (options.get("socketless").as_bool()) {
            if (!set_input(full, Value::null())) return say(error, "There is not enough memory for this workflow."), false;
          } else if (require_inputs) {
            return missing_input(full);
          }
        }
      }
    }
    return true;
  };

  const char* sections[] = {"required", "optional"};
  for (const char* section_name : sections) {
    const bool required = section_name[0] == 'r';
    const Value& section = schema.get("input").get(section_name);
    const Value& order = schema.get("input_order").get(section_name);
    if (!process_section(process_section, section, order, required, StringView())) return false;
  }

  *out = Value::object(a);
  if (!out->defined()) return say(error, "There is not enough memory for this workflow."), false;
  if (!set_text(a, out, "class_type", type) || !out->set("inputs", inputs)) return say(error, "There is not enough memory for this workflow."), false;
  Value meta = Value::object(a);
  if (!meta.defined()) return say(error, "There is not enough memory for this workflow."), false;
  const StringView title = fn.node.get("title").as_text().empty() ? type : fn.node.get("title").as_text();
  if (!set_text(a, &meta, "title", title) || !out->set("_meta", meta)) return say(error, "There is not enough memory for this workflow."), false;
  return true;
}

}  // namespace

namespace {

bool ui_to_api_impl(allocators::IAllocator& allocator, const Value& workflow, const Value& object_info, Value* out, List<ComfyMissing>* missing_nodes,
                    String* error) {
  if (!workflow.is_object()) return say(error, "This is not a ComfyUI workflow."), false;
  if (!workflow.get("nodes").is_array()) {
    Value prompt = workflow;
    if (!is_api_prompt(workflow) && is_api_prompt(workflow.get("prompt"))) prompt = workflow.get("prompt");
    if (!is_api_prompt(prompt)) return say(error, "This is not a ComfyUI workflow."), false;
    *out = prompt.copy(allocator);
    return out->defined() || (say(error, "There is not enough memory for this workflow."), false);
  }
  if (!object_info.is_object()) return say(error, "The ComfyUI server did not send what its nodes are."), false;
  Converter c(allocator, object_info);
  const Value& defs = workflow.get("definitions").get("subgraphs");
  for (uint64_t i = 0; defs.is_array() && i < defs.size(); ++i) {
    const Value& def = defs.at(i);
    if (!def.is_object()) continue;
    SubgraphDef s(allocator);
    if (!id_text(def.get("id"), &s.id) || s.id.empty()) continue;
    s.definition = def;
    if (!c.subgraphs.push_back(util::move(s))) return say(error, "There is not enough memory for this workflow."), false;
  }
  if (!c.expand_scope(workflow.get("nodes"), workflow.get("links"), StringView(), nullptr, 0))
    return say(error, c.link_errors.count() ? c.link_errors[c.link_errors.count() - 1].view() : StringView("The workflow's links do not make sense.")), false;
  // The variables SetNode/GetNode use.
  for (const FlatNode& fn : c.nodes) {
    if (fn.node.get("type").as_text() != "SetNode") continue;
    SetVariable variable(allocator);
    const Value& widgets = fn.node.get("widgets_values");
    if (!(widgets.is_array() && widgets.size() > 0 && id_text(widgets.at(0), &variable.name))) continue;
    if (!fn.links || fn.links->count() == 0 || (*fn.links)[0] <= 0) continue;
    const FlatLink& link = c.links[static_cast<uint64_t>((*fn.links)[0]) - 1];
    if (link.literal) {
      variable.source.literal = true;
      variable.source.value = link.value;
    } else {
      if (!variable.source.from.assign(link.from.view())) [[unlikely]] return say(error, "There is not enough memory for this workflow."), false;
      variable.source.slot = link.slot;
    }
    if (!c.sets.push_back(util::move(variable))) return say(error, "There is not enough memory for this workflow."), false;
  }
  List<String> reachable(allocator);
  if (!c.collect_reachable(&reachable)) return say(error, "There is not enough memory for this workflow."), false;
  Value result = Value::object(allocator);
  if (!result.defined()) return say(error, "There is not enough memory for this workflow."), false;
  for (const FlatNode& fn : c.nodes) {
    Value node;
    bool skip = false;
    bool needed = false;
    for (const String& id : reachable)
      if (id == fn.id.view()) {
        needed = true;
        break;
      }
    if (!convert_node(c, fn, needed, &node, &skip, error, missing_nodes)) return false;
    if (skip) continue;
    if (!result.set(fn.id.view(), node)) return say(error, "There is not enough memory for this workflow."), false;
  }
  if (result.size() == 0 && (!missing_nodes || missing_nodes->empty())) return say(error, "This workflow has no nodes that ComfyUI can run."), false;
  *out = result;
  return true;
}

}  // namespace

bool comfy_ui_to_api(allocators::IAllocator& allocator, const Value& workflow, const Value& object_info, Value* out, String* error) {
  return ui_to_api_impl(allocator, workflow, object_info, out, nullptr, error);
}

bool comfy_api_prompt(allocators::IAllocator& allocator, const ComfyWorkflow& workflow, const Value& object_info, Value* out, String* error) {
  if (workflow.api_format) {
    *out = workflow.document.copy(allocator);
    return out->defined() || (say(error, "There is not enough memory for this workflow."), false);
  }
  return comfy_ui_to_api(allocator, workflow.document, object_info, out, error);
}

// --- What the server is missing for a workflow -------------------------------

namespace {

bool has_model_extension(StringView name) {
  const uint64_t slash = name.rfind('/');
  const StringView file = slash == StringView::npos ? name : name.without_prefix(slash + 1);
  const uint64_t dot = file.rfind('.');
  if (dot == StringView::npos || dot + 1 >= file.size()) return false;
  const StringView ext = file.without_prefix(dot + 1);
  char low[16] = {};
  if (ext.size() >= sizeof(low)) return false;
  for (uint32_t i = 0; i < ext.size(); ++i) low[i] = lower(ext[i]);
  const StringView e(low, ext.size());
  return e == "safetensors" || e == "ckpt" || e == "pt" || e == "pt2" || e == "pth" || e == "bin" || e == "gguf" || e == "sft" || e == "onnx";
}

const char* model_folder_for(StringView type, StringView input) {
  for (const LoaderFallback& loader : kLoaders) {
    if (type != StringView(loader.type)) continue;
    if (input == StringView(loader.input) || (loader.two && input == StringView("clip_name2"))) return loader.directory;
  }
  if (type == "TripleCLIPLoader" && (input == "clip_name1" || input == "clip_name2" || input == "clip_name3")) return "text_encoders";
  return nullptr;
}

bool is_model_input_name(StringView input) {
  return input == "ckpt_name" || input == "vae_name" || input == "lora_name" || input == "unet_name" || input == "clip_name" || input == "clip_name1" ||
         input == "clip_name2" || input == "clip_name3" || input == "control_net_name" || input == "gligen_name" || input == "style_model_name";
}

}  // namespace

namespace {

bool find_missing_models(allocators::IAllocator& allocator, const Value& prompt, const Value& object_info, List<ComfyMissing>& out, String* error) {
  if (!prompt.is_object()) return true;
  for (uint64_t n = 0; n < prompt.size(); ++n) {
    const Value& node = prompt.at(n);
    if (!node.is_object()) continue;
    const StringView type = node.get("class_type").as_text();
    const Value& schema = object_info.get(type);
    if (!schema.is_object()) continue;      // (an unknown node type is named as a missing node type)
    const Value& inputs = node.get("inputs");
    for (uint64_t i = 0; inputs.is_object() && i < inputs.size(); ++i) {
      const StringView input = inputs.key_at(i);
      const Value& value = inputs.at(i);
      if (!value.is_text() || value.as_text().empty()) continue;
      const StringView chosen = value.as_text();
      const Value& spec_value = schema.get("input").get("required").get(input);
      const Value& spec = spec_value.defined() ? spec_value : schema.get("input").get("optional").get(input);
      if (!spec.is_array() || spec.size() == 0) continue;
      const Value& first = spec.at(0);
      const Value& choices = first.is_array() ? first : (first.as_text() == StringView("COMBO") && spec.size() > 1 ? spec.at(1).get("options") : Value());
      if (!choices.is_array()) continue;
      bool listed = false, model_choices = false;
      for (uint64_t c = 0; c < choices.size(); ++c) {
        const StringView choice = choices.at(c).as_text();
        if (choice == chosen) listed = true;
        if (!model_choices && has_model_extension(choice)) model_choices = true;
      }
      if (listed) continue;
      const char* folder = model_folder_for(type, input);
      if (!folder && !model_choices && !is_model_input_name(input) && !has_model_extension(chosen)) continue;
      bool duplicate = false;
      for (const ComfyMissing& m : out)
        if (m.kind == ComfyMissingKind::ModelFile && m.name == chosen && (folder ? m.folder == StringView(folder) : m.folder.empty())) duplicate = true;
      if (duplicate) continue;
      ComfyMissing m(allocator);
      m.kind = ComfyMissingKind::ModelFile;
      if (!m.node_type.assign(type) || !m.name.assign(chosen) || (folder && !m.folder.assign(folder))) return say(error, "There is not enough memory."), false;
      if (!out.push_back(util::move(m))) return say(error, "There is not enough memory."), false;
    }
  }
  return true;
}

}  // namespace

bool comfy_check_prompt(allocators::IAllocator& allocator, const ComfyWorkflow& workflow, const Value& object_info, Value* out,
                        List<ComfyMissing>& missing, String* error) {
  missing.clear();
  if (!object_info.is_object()) return say(error, "The ComfyUI server did not send what its nodes are."), false;
  Value prompt;
  if (workflow.api_format) {
    prompt = workflow.document.copy(allocator);
    if (!prompt.defined()) return say(error, "There is not enough memory for this workflow."), false;
    for (uint64_t i = 0; i < prompt.size(); ++i) {
      const Value& node = prompt.at(i);
      if (!node.is_object()) continue;
      const StringView type = node.get("class_type").as_text();
      if (type.empty() || object_info.get(type).is_object()) continue;
      bool seen = false;
      for (const ComfyMissing& m : missing)
        if (m.kind == ComfyMissingKind::NodeType && m.node_type == type) seen = true;
      if (seen) continue;
      ComfyMissing m(allocator);
      m.kind = ComfyMissingKind::NodeType;
      if (!m.node_type.assign(type) || !missing.push_back(util::move(m))) return say(error, "There is not enough memory."), false;
    }
  } else {
    if (!ui_to_api_impl(allocator, workflow.document, object_info, &prompt, &missing, error)) return false;
  }
  if (!find_missing_models(allocator, prompt, object_info, missing, error)) return false;
  *out = prompt;
  return true;
}

// --- The ComfyUI server ------------------------------------------------------

namespace {

bool get_json(IModelNetwork& network, allocators::IAllocator& allocator, StringView url, uint64_t max_bytes, Value* out, uint32_t* status, String* error) {
  if (!out) return say(error, "There is not enough memory."), false;
  String body(allocator);
  uint32_t code = 0;
  if (!network.fetch(url, "application/json, */*;q=0.5", max_bytes, &body, &code))
    return say(error, "Could not reach ComfyUI at ", url, ": "), error->append(network.last_error()), false;
  if (status) *status = code;
  if (code == 0 || code >= 400) return (void)say(error, "ComfyUI answered with error "), (void)error->append_uint(code), false;
  const Value parsed = parse_json(allocator, body.view());
  if (!parsed.is_object() && !parsed.is_array()) return say(error, "ComfyUI sent an answer that is not JSON."), false;
  *out = parsed;
  return true;
}

// Takes the human part of ComfyUI's error JSON ({"error": {"message": ...}, "node_errors": {...}}).
void server_error(const Value& body, String* error) {
  if (!body.is_object()) return;
  const Value& err = body.get("error");
  error->clear();
  if (err.is_object()) {
    if (!err.get("message").as_text().empty()) (void)error->append(err.get("message").as_text());
    else if (!err.get("details").as_text().empty()) (void)error->append(err.get("details").as_text());
    else (void)error->append(err.get("type").as_text());
  } else if (err.is_text()) {
    (void)error->append(err.as_text());
  }
  const Value& nodes = body.get("node_errors");
  if (nodes.is_object()) {
    for (uint64_t i = 0; i < nodes.size(); ++i) {
      const Value& list = nodes.at(i).get("errors");
      for (uint64_t j = 0; list.is_array() && j < list.size(); ++j) {
        const StringView message = list.at(j).get("message").as_text();
        const StringView details = list.at(j).get("details").as_text();
        if (message.empty() && details.empty()) continue;
        if (!error->empty()) (void)error->append("; ");
        (void)error->append(message);
        if (!details.empty()) (void)(error->append(" (") && error->append(details) && error->append(")"));
        return;
      }
    }
  }
}

}  // namespace

bool comfy_normalize_server(StringView server, String* out) {
  while (!server.empty() && (server[server.size() - 1] == '/' || server[server.size() - 1] == ' ')) server = server.first(server.size() - 1);
  while (!server.empty() && server[0] == ' ') server = server.without_prefix(1);
  if (!server.starts_with("http://") && !server.starts_with("https://")) return false;
  const uint64_t scheme = server.starts_with("https://") ? 8 : 7;
  if (server.size() <= scheme) return false;
  for (const char ch : server)
    if (static_cast<uint8_t>(ch) <= ' ' || static_cast<uint8_t>(ch) > 126 || ch == '?' || ch == '#') return false;
  return out->assign(server);
}

bool comfy_fetch_object_info(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, Value* out, String* error) {
  String base(allocator), url(allocator);
  if (!comfy_normalize_server(server, &base)) return say(error, "The ComfyUI address is not valid: ", server), false;
  if (!url.assign(base.view()) || !url.append("/object_info")) return say(error, "There is not enough memory."), false;
  Value info;
  if (!get_json(network, allocator, url.view(), 64ull << 20, &info, nullptr, error)) return false;
  if (!info.is_object()) return say(error, "ComfyUI did not send the list of its nodes."), false;
  *out = info;
  return true;
}

bool comfy_submit_prompt(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, const Value& prompt, String* prompt_id, String* error) {
  String base(allocator), url(allocator);
  if (!comfy_normalize_server(server, &base)) return say(error, "The ComfyUI address is not valid: ", server), false;
  if (!url.assign(base.view()) || !url.append("/prompt")) return say(error, "There is not enough memory."), false;
  Value envelope = Value::object(allocator);
  if (!envelope.defined() || !envelope.set("prompt", prompt) || !set_text(allocator, &envelope, "client_id", "theorycraftos-assistant"))
    return say(error, "There is not enough memory."), false;
  String body(allocator);
  if (!write_json(envelope, JsonStyle{}, &body)) return say(error, "There is not enough memory."), false;
  String answer(allocator);
  uint32_t status = 0;
  if (!network.post(url.view(), "application/json", ConstByteView(reinterpret_cast<const uint8_t*>(body.data()), body.size()), 8ull << 20, &answer, &status))
    return say(error, "Could not reach ComfyUI at ", base.view(), ": "), error->append(network.last_error()), false;
  const Value response = parse_json(allocator, answer.view());
  if (status == 0 || status >= 400) {
    server_error(response, error);
    if (error->empty()) {
      (void)say(error, "ComfyUI refused the workflow (error ");
      (void)(error->append_uint(status) && error->append(")."));
    }
    return false;
  }
  const StringView id = response.get("prompt_id").as_text();
  if (id.empty()) {
    server_error(response, error);
    if (error->empty()) (void)say(error, "ComfyUI did not queue the workflow.");
    return false;
  }
  return prompt_id->assign(id);
}

bool comfy_get_history(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, StringView prompt_id, Value* out, bool* done, bool* failed, String* error) {
  *done = false;
  *failed = false;
  String base(allocator), url(allocator), encoded(allocator);
  if (!comfy_normalize_server(server, &base)) return say(error, "The ComfyUI address is not valid: ", server), false;
  if (!comfy_url_encode(prompt_id, &encoded)) return say(error, "There is not enough memory."), false;
  if (!url.assign(base.view()) || !url.append("/history/") || !url.append(encoded.view())) return say(error, "There is not enough memory."), false;
  uint32_t status = 0;
  Value history;
  if (!get_json(network, allocator, url.view(), 16ull << 20, &history, &status, error)) return false;
  if (!history.is_object()) return say(error, "ComfyUI sent a history that makes no sense."), false;
  const Value& entry = history.get(prompt_id);
  if (!entry.is_object()) return true;      // (still queued or running)
  const Value& state = entry.get("status");
  const StringView status_str = state.get("status_str").as_text();
  if (status_str == "error") {
    *done = true;
    *failed = true;
    const Value& messages = state.get("messages");
    for (uint64_t i = 0; messages.is_array() && i < messages.size(); ++i) {
      const Value& message = messages.at(i);
      if (!message.is_array() || message.size() < 2) continue;
      const Value& data = message.at(1);
      const StringView text = data.get("message").as_text().empty() ? data.get("exception_message").as_text() : data.get("message").as_text();
      if (!text.empty()) {
        (void)say(error, "ComfyUI could not run the workflow: ", text);
        return true;
      }
    }
    (void)say(error, "ComfyUI could not run the workflow.");
    return true;
  }
  if (state.get("completed").as_bool() || status_str == "success" || entry.get("outputs").is_object()) {
    *done = true;
    *out = entry.copy(allocator);
    return out->defined() || (say(error, "There is not enough memory."), false);
  }
  return true;
}

bool comfy_url_encode(StringView value, String* out) {
  out->clear();
  constexpr const char* kHex = "0123456789ABCDEF";
  for (const char c : value) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
    if (plain) {
      if (!out->push_back(c)) return false;
    } else {
      if (!out->push_back('%') || !out->push_back(kHex[(static_cast<uint8_t>(c) >> 4) & 15]) || !out->push_back(kHex[static_cast<uint8_t>(c) & 15])) return false;
    }
  }
  return true;
}

bool comfy_cancel_prompt(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, StringView prompt_id, String* error) {
  if (prompt_id.empty()) return true;
  String base(allocator);
  if (!comfy_normalize_server(server, &base)) return say(error, "The ComfyUI address is not valid: ", server), false;
  // Remove the prompt from the queue in case it is still waiting, then interrupt it in case it is running. With prompt_id, /interrupt stops only
  // that prompt, so another job on the server is not touched.
  const auto post = [&](StringView endpoint, const Value& payload) {
    String url(allocator), body(allocator), answer(allocator);
    if (!url.assign(base.view()) || !url.push_back('/') || !url.append(endpoint)) return say(error, "There is not enough memory."), false;
    if (!write_json(payload, JsonStyle{}, &body)) return say(error, "There is not enough memory."), false;
    uint32_t status = 0;
    if (!network.post(url.view(), "application/json", ConstByteView(reinterpret_cast<const uint8_t*>(body.data()), body.size()), 1ull << 20, &answer, &status))
      return say(error, "Could not reach ComfyUI at ", base.view(), ": "), error->append(network.last_error()), false;
    if (status == 0 || status >= 400) {
      const Value response = parse_json(allocator, answer.view());
      server_error(response, error);
      if (error->empty()) (void)(say(error, "ComfyUI answered with error ") && error->append_uint(status) && error->append("."));
      return false;
    }
    return true;
  };
  Value ids = Value::array(allocator), remove = Value::object(allocator), interrupt = Value::object(allocator);
  Value queued_id = Value::text(allocator, prompt_id), running_id = Value::text(allocator, prompt_id);
  if (!ids.defined() || !remove.defined() || !interrupt.defined() || !queued_id.defined() || !running_id.defined() || !ids.push(queued_id) ||
      !remove.set("delete", ids) || !interrupt.set("prompt_id", running_id))
    return say(error, "There is not enough memory."), false;
  return post("queue", remove) && post("interrupt", interrupt);
}

bool comfy_upload_file(IModelNetwork& network, allocators::IAllocator& allocator, StringView server, StringView name, ConstByteView bytes, String* stored, String* error) {
  String base(allocator), url(allocator);
  if (!comfy_normalize_server(server, &base)) return say(error, "The ComfyUI address is not valid: ", server), false;
  if (!url.assign(base.view()) || !url.append("/upload/image")) return say(error, "There is not enough memory."), false;
  StringView file = name;
  const uint64_t slash = file.rfind('/');
  if (slash != StringView::npos) file = file.without_prefix(slash + 1);
  if (file.empty()) return say(error, "The file has no name to upload."), false;
  String lowered(allocator);
  for (uint64_t i = 0; i < file.size(); ++i)
    if (!lowered.push_back(lower(file[i]))) return say(error, "There is not enough memory."), false;
  const StringView extension = lowered.view();
  StringView mime = "application/octet-stream";
  if (extension.ends_with(".png")) mime = "image/png";
  else if (extension.ends_with(".jpg") || extension.ends_with(".jpeg")) mime = "image/jpeg";
  else if (extension.ends_with(".webp")) mime = "image/webp";
  else if (extension.ends_with(".gif")) mime = "image/gif";
  else if (extension.ends_with(".bmp")) mime = "image/bmp";
  else if (extension.ends_with(".tif") || extension.ends_with(".tiff")) mime = "image/tiff";
  else if (extension.ends_with(".mp4") || extension.ends_with(".m4v")) mime = "video/mp4";
  else if (extension.ends_with(".webm")) mime = "video/webm";
  else if (extension.ends_with(".mov")) mime = "video/quicktime";
  else if (extension.ends_with(".mkv")) mime = "video/x-matroska";
  else if (extension.ends_with(".avi")) mime = "video/x-msvideo";
  else if (extension.ends_with(".mpeg") || extension.ends_with(".mpg")) mime = "video/mpeg";
  else if (extension.ends_with(".3gp")) mime = "video/3gpp";
  else if (extension.ends_with(".mp3")) mime = "audio/mpeg";
  else if (extension.ends_with(".wav")) mime = "audio/wav";
  else if (extension.ends_with(".flac")) mime = "audio/flac";
  else if (extension.ends_with(".ogg")) mime = "audio/ogg";
  else if (extension.ends_with(".opus")) mime = "audio/opus";
  else if (extension.ends_with(".m4a") || extension.ends_with(".aac")) mime = "audio/mp4";
  else if (extension.ends_with(".aiff") || extension.ends_with(".aif")) mime = "audio/aiff";
  constexpr const char* kBoundary = "----TheoryCraftOSAssistantBoundary";
  ByteBuffer body(allocator);
  const auto add = [&](StringView text) { return body.append(text.bytes()); };
  bool ok = add("--") && add(kBoundary) && add("\r\nContent-Disposition: form-data; name=\"image\"; filename=\"") && add(file) && add("\"\r\nContent-Type: ") && add(mime) &&
            add("\r\n\r\n") && body.append(bytes) && add("\r\n--") && add(kBoundary) && add("\r\nContent-Disposition: form-data; name=\"overwrite\"\r\n\r\ntrue\r\n--") &&
            add(kBoundary) && add("--\r\n");
  if (!ok) return say(error, "There is not enough memory to upload the file."), false;
  String content_type(allocator);
  if (!content_type.assign("multipart/form-data; boundary=") || !content_type.append(kBoundary)) return say(error, "There is not enough memory."), false;
  String answer(allocator);
  uint32_t status = 0;
  if (!network.post(url.view(), content_type.view(), body.view(), 1ull << 20, &answer, &status))
    return say(error, "Could not upload the file to ComfyUI: ", network.last_error()), false;
  const Value response = parse_json(allocator, answer.view());
  if (status == 0 || status >= 400) {
    server_error(response, error);
    if (error->empty()) {
      (void)say(error, "ComfyUI refused the file (error ");
      (void)(error->append_uint(status) && error->append(")."));
    }
    return false;
  }
  const StringView uploaded = response.get("name").as_text();
  if (uploaded.empty()) return say(error, "ComfyUI did not say what it called the uploaded file."), false;
  const StringView subfolder = response.get("subfolder").as_text();
  stored->clear();
  if (!subfolder.empty() && !(stored->assign(subfolder) && stored->push_back('/') && stored->append(uploaded)))
    return say(error, "There is not enough memory."), false;
  if (subfolder.empty() && !stored->assign(uploaded)) return say(error, "There is not enough memory."), false;
  return true;
}

namespace {

uint64_t whole_prefix(StringView text, uint64_t most) {
  if (text.size() <= most) return text.size();
  while (most > 0 && (static_cast<uint8_t>(text[most]) & 0xC0) == 0x80) --most;
  return most;
}

}  // namespace

bool comfy_workflow_summary(const ComfyWorkflow& w, StringView path, String* out) {
  out->clear();
  if (!(out->append("ComfyUI workflow: ") && out->append(path) && out->append("\nFormat: ") && out->append(w.api_format ? "API prompt" : "UI workflow") && out->append("\nNodes: ") &&
        out->append_uint(w.node_types.count())))
    return false;
  if (!w.prompts.empty()) {
    (void)out->append("\nPrompts:");
    uint64_t shown = 0;
    for (const String& p : w.prompts) {
      if (shown++ >= 6) {
        (void)out->append("\n- ...");
        break;
      }
      const StringView text = p.view();
      (void)out->append("\n- \"");
      (void)out->append(text.first(whole_prefix(text, 240)));
      (void)out->append(text.size() > 240 ? "...\"" : "\"");
    }
  }
  if (!w.models.empty()) {
    (void)out->append("\nModels needed:");
    for (const ComfyModelFile& m : w.models) {
      (void)(out->append("\n- ") && out->append(m.directory.view()) && out->push_back('/') && out->append(m.name.view()));
      if (m.url.empty()) (void)out->append(" (the workflow has no download address)");
      else (void)out->append(" (downloadable)");
    }
  } else {
    (void)out->append("\nModels needed: none named by the workflow.");
  }
  return true;
}

// --- Editing values ---------------------------------------------------------

namespace {

bool pointer_append_key(String* path, StringView key) {
  if (!path->push_back('/')) return false;
  for (const char c : key) {
    if (c == '~') {
      if (!path->append("~0")) return false;
    } else if (c == '/') {
      if (!path->append("~1")) return false;
    } else if (!path->push_back(c)) {
      return false;
    }
  }
  return true;
}

bool pointer_append_index(String* path, uint64_t index) { return path->push_back('/') && path->append_uint(index); }

struct PointerStep {
  explicit PointerStep(allocators::IAllocator& a) : key(a) {}
  String key;
};

bool parse_pointer(allocators::IAllocator& a, StringView pointer, List<PointerStep>* out) {
  out->clear();
  if (pointer.empty()) return true;
  if (pointer[0] != '/') return false;
  uint64_t at = 1;
  while (true) {
    uint64_t end = at;
    while (end < pointer.size() && pointer[end] != '/') ++end;
    PointerStep step(a);
    for (uint64_t i = at; i < end; ++i) {
      char c = pointer[i];
      if (c == '~' && i + 1 < end && (pointer[i + 1] == '0' || pointer[i + 1] == '1')) {
        c = pointer[i + 1] == '0' ? '~' : '/';
        ++i;
      }
      if (!step.key.push_back(c)) return false;
    }
    if (!out->push_back(util::move(step))) return false;
    if (end >= pointer.size()) break;
    at = end + 1;
  }
  return true;
}

const Value* value_at_pointer(const Value& value, const List<PointerStep>& steps, uint64_t depth) {
  if (depth >= steps.count()) return &value;
  const StringView key = steps[depth].key.view();
  if (value.is_object()) {
    const Value& child = value.get(key);
    return child.defined() ? value_at_pointer(child, steps, depth + 1) : nullptr;
  }
  if (value.is_array()) {
    uint64_t index = 0;
    if (!key.parse_uint(&index) || index >= value.size()) return nullptr;
    return value_at_pointer(value.at(index), steps, depth + 1);
  }
  return nullptr;
}

bool replace_at_pointer(allocators::IAllocator& a, const Value& source, const List<PointerStep>& steps, uint64_t depth, const Value& replacement, Value* out) {
  if (depth >= steps.count()) {
    *out = replacement;
    return true;
  }
  const StringView key = steps[depth].key.view();
  if (source.is_object()) {
    Value object = Value::object(a);
    if (!object.defined()) return false;
    for (uint64_t i = 0; i < source.size(); ++i) {
      const StringView name = source.key_at(i);
      Value child;
      if (name == key) {
        if (!replace_at_pointer(a, source.at(i), steps, depth + 1, replacement, &child)) return false;
      } else {
        child = source.at(i).copy(a);
        if (!child.defined() && source.at(i).defined()) return false;
      }
      if (!object.set(name, child)) return false;
    }
    *out = object;
    return true;
  }
  if (source.is_array()) {
    uint64_t index = 0;
    if (!key.parse_uint(&index) || index >= source.size()) return false;
    Value array = Value::array(a);
    if (!array.defined()) return false;
    for (uint64_t i = 0; i < source.size(); ++i) {
      Value child;
      if (i == index) {
        if (!replace_at_pointer(a, source.at(i), steps, depth + 1, replacement, &child)) return false;
      } else {
        child = source.at(i).copy(a);
        if (!child.defined() && source.at(i).defined()) return false;
      }
      if (!array.push(child)) return false;
    }
    *out = array;
    return true;
  }
  return false;
}

bool parameter_kind_and_text(const Value& value, ComfyParameter::Kind* kind, String* text) {
  switch (value.kind()) {
    case Value::Kind::Int:
      if (kind) *kind = ComfyParameter::Kind::Integer;
      text->clear();
      return text->append_int(value.as_int());
    case Value::Kind::Float:
      if (kind) *kind = ComfyParameter::Kind::Number;
      text->clear();
      script::number_to_string(value.as_number(), text);
      return true;
    case Value::Kind::Bool:
      if (kind) *kind = ComfyParameter::Kind::Bool;
      return text->assign(value.as_bool() ? StringView("true") : StringView("false"));
    case Value::Kind::Text:
      if (kind) *kind = ComfyParameter::Kind::Text;
      return text->assign(value.as_text());
    default: return false;
  }
}

bool make_ui_node_label(allocators::IAllocator& a, const Value& node, String* out) {
  const StringView type = node.get("type").as_text();
  const StringView title = node.get("title").as_text();
  String id(a);
  if (!id_text(node.get("id"), &id)) id.clear();
  out->clear();
  if (!out->assign(!title.empty() ? title : type)) return false;
  if (!title.empty() && !type.empty() && !(out->append(" (") && out->append(type) && out->push_back(')'))) return false;
  if (!id.empty() && !(out->append(" #") && out->append(id.view()))) return false;
  return true;
}

bool prefix_context(String* label, StringView context) {
  if (context.empty()) return true;
  String full(label->allocator());
  if (!full.assign(context) || !full.append(" / ") || !full.append(label->view())) return false;
  return label->assign(full.view());
}

void widget_names(allocators::IAllocator& a, const Value& node, List<String>* names) {
  const Value& inputs = node.get("inputs");
  for (uint64_t i = 0; inputs.is_array() && i < inputs.size(); ++i) {
    const Value& entry = inputs.at(i);
    if (!entry.is_object()) continue;
    const Value& widget = entry.get("widget");
    if (!(widget.is_object() || widget.as_bool())) continue;
    StringView name = widget.is_object() ? widget.get("name").as_text() : StringView();
    if (name.empty()) name = entry.get("name").as_text();
    if (name.empty()) continue;
    String copy(a);
    if (copy.assign(name)) (void)names->push_back(util::move(copy));
  }
}

bool add_ui_nodes(allocators::IAllocator& a, const Value& nodes, const String& base, StringView context, List<ComfyParameter>* out) {
  if (!nodes.is_array()) return true;
  for (uint64_t ni = 0; ni < nodes.size(); ++ni) {
    const Value& node = nodes.at(ni);
    if (!node.is_object()) continue;
    const StringView type = node.get("type").as_text();
    if (type == "Note" || type == "MarkdownNote") continue;
    String label(a);
    if (!make_ui_node_label(a, node, &label) || !prefix_context(&label, context)) return false;
    String node_path(a);
    if (!node_path.assign(base.view()) || !pointer_append_key(&node_path, "nodes") || !pointer_append_index(&node_path, ni)) return false;
    const Value& widgets = node.get("widgets_values");
    const Value& named = node.get("widgets_values_named");
    const bool named_only = !widgets.is_array() && !widgets.is_object();
    const Value& values = named_only ? named : widgets;
    if (!values.is_array() && !values.is_object()) continue;
    String values_path(a);
    if (!values_path.assign(node_path.view()) || !pointer_append_key(&values_path, named_only ? StringView("widgets_values_named") : StringView("widgets_values"))) return false;
    if (values.is_object()) {
      for (uint64_t wi = 0; wi < values.size(); ++wi) {
        const StringView name = values.key_at(wi);
        ComfyParameter p(a);
        if (!parameter_kind_and_text(values.at(wi), &p.kind, &p.value)) continue;
        if (!(p.node.assign(label.view()) && p.name.assign(name))) return false;
        if (!p.path.assign(values_path.view()) || !pointer_append_key(&p.path, name)) return false;
        if (!out->push_back(util::move(p))) return false;
      }
      continue;
    }
    List<String> names(a);
    widget_names(a, node, &names);
    uint64_t name_index = 0;
    bool last_number = false;
    for (uint64_t wi = 0; wi < values.size(); ++wi) {
      const Value& v = values.at(wi);
      if (last_number && v.is_text() && is_control_keyword(v.as_text())) {
        last_number = false;
        continue;
      }
      last_number = v.is_number();
      if (!(v.is_text() || v.is_number() || v.is_bool())) {
        if (name_index < names.count()) ++name_index;
        continue;
      }
      ComfyParameter p(a);
      if (!parameter_kind_and_text(v, &p.kind, &p.value)) continue;
      if (!p.node.assign(label.view())) return false;
      if (name_index < names.count()) {
        if (!p.name.assign(names[name_index].view())) return false;
      } else {
        String fallback(a);
        if (!(fallback.append("value ") && fallback.append_uint(wi + 1)) || !p.name.assign(fallback.view())) return false;
      }
      if (!p.path.assign(values_path.view()) || !pointer_append_index(&p.path, wi)) return false;
      if (!out->push_back(util::move(p))) return false;
      if (name_index < names.count()) ++name_index;
    }
  }
  return true;
}

bool add_api_nodes(allocators::IAllocator& a, const Value& prompt, const String& base, List<ComfyParameter>* out) {
  if (!prompt.is_object()) return true;
  for (uint64_t ni = 0; ni < prompt.size(); ++ni) {
    const StringView node_key = prompt.key_at(ni);
    const Value& node = prompt.at(ni);
    if (!node.is_object()) continue;
    const StringView type = node.get("class_type").as_text();
    if (type.empty()) continue;
    const Value& inputs = node.get("inputs");
    if (!inputs.is_object()) continue;
    String label(a), node_path(a);
    if (!(label.assign(type) && label.append(" #") && label.append(node_key))) return false;
    if (!node_path.assign(base.view()) || !pointer_append_key(&node_path, node_key) || !pointer_append_key(&node_path, "inputs")) return false;
    for (uint64_t ii = 0; ii < inputs.size(); ++ii) {
      const StringView name = inputs.key_at(ii);
      ComfyParameter p(a);
      if (!parameter_kind_and_text(inputs.at(ii), &p.kind, &p.value)) continue;
      if (!(p.node.assign(label.view()) && p.name.assign(name))) return false;
      if (!p.path.assign(node_path.view()) || !pointer_append_key(&p.path, name)) return false;
      if (!out->push_back(util::move(p))) return false;
    }
  }
  return true;
}

}  // namespace

bool comfy_list_parameters(allocators::IAllocator& allocator, StringView text, List<ComfyParameter>* out, String* error) {
  out->clear();
  const Value root = parse_json(allocator, text);
  if (!root.is_object()) return say(error, "This is not a ComfyUI workflow (it is not a JSON object)."), false;
  if (root.get("nodes").is_array()) {
    String base(allocator);
    if (!add_ui_nodes(allocator, root.get("nodes"), base, StringView(), out)) return say(error, "There is not enough memory to read the workflow."), false;
    const Value& defs = root.get("definitions").get("subgraphs");
    for (uint64_t si = 0; defs.is_array() && si < defs.size(); ++si) {
      const Value& graph = defs.at(si);
      if (!graph.is_object() || !graph.get("nodes").is_array()) continue;
      String sub_base(allocator), context(allocator);
      if (!sub_base.assign("/definitions/subgraphs") || !pointer_append_index(&sub_base, si)) return say(error, "There is not enough memory to read the workflow."), false;
      StringView name = graph.get("name").as_text();
      if (name.empty()) name = graph.get("id").as_text();
      if (!name.empty()) {
        if (!context.assign(name)) return say(error, "There is not enough memory to read the workflow."), false;
      } else if (!(context.assign("Subgraph ") && context.append_uint(si + 1))) {
        return say(error, "There is not enough memory to read the workflow."), false;
      }
      if (!add_ui_nodes(allocator, graph.get("nodes"), sub_base, context.view(), out)) return say(error, "There is not enough memory to read the workflow."), false;
    }
    return true;
  }
  bool wrapped = false;
  const Value* prompt = &root;
  if (!is_api_prompt(root) && is_api_prompt(root.get("prompt"))) {
    prompt = &root.get("prompt");
    wrapped = true;
  }
  if (!is_api_prompt(*prompt)) return say(error, "This is not a ComfyUI workflow: it has neither a list of UI nodes nor an API prompt."), false;
  String base(allocator);
  if (wrapped && !base.assign("/prompt")) return say(error, "There is not enough memory to read the workflow."), false;
  if (!add_api_nodes(allocator, *prompt, base, out)) return say(error, "There is not enough memory to read the workflow."), false;
  return true;
}

bool comfy_save_parameters(allocators::IAllocator& allocator, StringView text, const List<ComfyParameter>& parameters, String* out, String* error) {
  Value current = parse_json(allocator, text);
  if (!current.is_object()) return say(error, "This is not a ComfyUI workflow (it is not a JSON object)."), false;
  for (const ComfyParameter& p : parameters) {
    Value replacement;
    if (p.kind == ComfyParameter::Kind::Text) {
      replacement = Value::text(allocator, p.value.view());
      if (!replacement.defined()) return say(error, "There is not enough memory to save the workflow."), false;
    } else {
      replacement = parse_json(allocator, p.value.view().trimmed());
      const bool ok = p.kind == ComfyParameter::Kind::Bool ? replacement.is_bool()
                      : p.kind == ComfyParameter::Kind::Integer ? replacement.is_int()
                                                                 : replacement.is_number();
      if (!ok) {
        error->clear();
        if (!(error->append("The value of \"") && error->append(p.name.view()) &&
              error->append(p.kind == ComfyParameter::Kind::Bool ? "\" must be true or false."
                          : p.kind == ComfyParameter::Kind::Integer ? "\" must be a whole number."
                                                                     : "\" must be a number.")))
          return false;
        return false;
      }
    }
    List<PointerStep> steps(allocator);
    if (!parse_pointer(allocator, p.path.view(), &steps)) return say(error, "The workflow's values are not where they were."), false;
    const Value* old = value_at_pointer(current, steps, 0);
    if (!old) return say(error, "The workflow does not have the value of \"", p.name.view(), "\" any more."), false;
    if (old->equals(replacement)) continue;
    Value next;
    if (!replace_at_pointer(allocator, current, steps, 0, replacement, &next)) return say(error, "There is not enough memory to save the workflow."), false;
    current = next;
  }
  out->clear();
  if (!write_json(current, JsonStyle{2, false}, out)) return say(error, "There is not enough memory to save the workflow."), false;
  return true;
}

// --- The workflow as a diagram ----------------------------------------------

namespace {

constexpr uint32_t kDiagramBackground = 0xFF1E1E1E;
constexpr int32_t kNodeHeader = 26, kRowHeight = 18, kSlotStart = 8;

// Reads component `index` of an array or a JS-like object {"0": x, "1": y}.
int32_t component(const Value& v, uint64_t index, int32_t fallback) {
  if (v.is_array()) return index < v.size() && v.at(index).is_number() ? static_cast<int32_t>(v.at(index).as_number()) : fallback;
  if (v.is_object()) {
    char key[8];
    key[0] = static_cast<char>('0' + index);
    key[1] = 0;
    const Value& n = v.get(StringView(key));
    if (n.is_number()) return static_cast<int32_t>(n.as_number());
  }
  return fallback;
}

uint32_t parse_color(StringView text, uint32_t fallback) {
  text = text.trimmed();
  if (text.starts_with('#')) text = text.without_prefix(1);
  if (text.size() != 6 && text.size() != 8) return fallback;
  uint32_t value = 0;
  for (const char c : text) {
    const uint32_t digit = c >= '0' && c <= '9' ? static_cast<uint32_t>(c - '0')
                           : c >= 'a' && c <= 'f' ? static_cast<uint32_t>(c - 'a' + 10)
                           : c >= 'A' && c <= 'F' ? static_cast<uint32_t>(c - 'A' + 10)
                                                  : 16;
    if (digit > 15) return fallback;
    value = value * 16 + digit;
  }
  return text.size() == 6 ? (value | 0xFF000000u) : value;
}

uint32_t node_color(StringView type) {
  if (type.contains("Sampler") || type.contains("Scheduler") || type.contains("Guider") || type.contains("Noise")) return 0xFF6E4B8E;
  if (type.contains("CLIP") || type.contains("Text") || type.contains("Prompt") || type.contains("Conditioning")) return 0xFF2F6E78;
  if (type.contains("Latent") || type.contains("Empty") || type.contains("Mask")) return 0xFF7D4555;
  if (type.equals_ignore_case("VAEDecode") || type.equals_ignore_case("VAEEncode") || type.contains("VAE")) return 0xFF8A3E3E;
  if (type.contains("ControlNet") || type.contains("Lora") || type.contains("LoRA")) return 0xFF4C7452;
  if (type.contains("Upscale") || type.contains("Resize") || type.contains("Crop") || type.contains("Image")) return 0xFF746A3C;
  if (type.contains("Load") || type.contains("Save") || type.contains("Preview")) return 0xFF3E5B78;
  if (type.contains("Model") || type.contains("Checkpoint") || type.contains("UNET") || type.contains("Unet")) return 0xFF40557A;
  return 0xFF4A4A55;
}

uint32_t link_color(StringView type) {
  if (type == "MODEL") return 0xFF9A7BC8;
  if (type == "CLIP") return 0xFFD8C04A;
  if (type == "VAE") return 0xFFD06060;
  if (type == "LATENT") return 0xFFD080A8;
  if (type == "IMAGE" || type == "MASK") return 0xFF6FA8DC;
  if (type == "CONDITIONING") return 0xFFD89A50;
  if (type == "CONTROL_NET") return 0xFF78B878;
  return 0xFF9A9AAE;
}

bool add_node_rows(allocators::IAllocator& a, const Value& node, List<ComfyDiagramRow>* rows) {
  const Value& widgets = node.get("widgets_values");
  const Value& named = node.get("widgets_values_named");
  const Value& values = (widgets.is_array() || widgets.is_object()) ? widgets : named;
  if (values.is_object()) {
    for (uint64_t i = 0; i < values.size(); ++i) {
      ComfyDiagramRow row(a);
      if (!parameter_kind_and_text(values.at(i), nullptr, &row.value)) continue;
      if (!row.name.assign(values.key_at(i))) return false;
      if (!rows->push_back(util::move(row))) return false;
    }
    return true;
  }
  if (!values.is_array()) return true;
  List<String> names(a);
  widget_names(a, node, &names);
  uint64_t name_index = 0;
  bool last_number = false;
  for (uint64_t i = 0; i < values.size(); ++i) {
    const Value& v = values.at(i);
    if (last_number && v.is_text() && is_control_keyword(v.as_text())) {
      last_number = false;
      continue;
    }
    last_number = v.is_number();
    if (!(v.is_text() || v.is_number() || v.is_bool())) {
      if (name_index < names.count()) ++name_index;
      continue;
    }
    ComfyDiagramRow row(a);
    if (!parameter_kind_and_text(v, nullptr, &row.value)) continue;
    if (name_index < names.count()) {
      if (!row.name.assign(names[name_index].view())) return false;
      ++name_index;
    }
    if (!rows->push_back(util::move(row))) return false;
  }
  return true;
}

// Height of a node from its rows and slots (the title bar, one line per row, and a little padding).
int32_t node_height(uint32_t rows, uint32_t slots) {
  const uint32_t lines = rows > slots ? rows : slots;
  const int32_t h = kNodeHeader + static_cast<int32_t>(lines) * kRowHeight + 10;
  return h < 56 ? 56 : h;
}

int32_t slot_y(const ComfyDiagramNode& node, uint64_t slot) {
  const int32_t y = node.y + kNodeHeader + kSlotStart + static_cast<int32_t>(slot) * kRowHeight + kRowHeight / 2;
  const int32_t top = node.y + kNodeHeader, bottom = node.y + node.h - 4;
  return y < top ? top : y > bottom ? bottom : y;
}

int32_t find_node_by_id(const List<ComfyDiagramNode>& nodes, StringView id) {
  for (uint64_t i = 0; i < nodes.count(); ++i)
    if (nodes[i].id.view() == id) return static_cast<int32_t>(i);
  return -1;
}

void normalize_diagram(ComfyDiagram* out) {
  if (out->nodes.count() == 0 && out->groups.count() == 0) {
    out->width = 200, out->height = 120;
    return;
  }
  int32_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;
  bool any = false;
  const auto take = [&](int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!any) {
      min_x = x, min_y = y, max_x = x + w, max_y = y + h, any = true;
      return;
    }
    if (x < min_x) min_x = x;
    if (y < min_y) min_y = y;
    if (x + w > max_x) max_x = x + w;
    if (y + h > max_y) max_y = y + h;
  };
  for (const ComfyDiagramGroup& g : out->groups) take(g.x, g.y, g.w, g.h);
  for (const ComfyDiagramNode& n : out->nodes) take(n.x, n.y, n.w, n.h);
  const int32_t dx = 24 - min_x, dy = 24 - min_y;
  if (dx != 0 || dy != 0) {
    for (ComfyDiagramNode& n : out->nodes) n.x += dx, n.y += dy;
    for (ComfyDiagramGroup& g : out->groups) g.x += dx, g.y += dy;
    for (ComfyDiagramLink& l : out->links) l.x1 += dx, l.y1 += dy, l.x2 += dx, l.y2 += dy;
  }
  out->width = max_x + dx + 40;
  out->height = max_y + dy + 40;
}

bool diagram_ui(allocators::IAllocator& a, const Value& root, ComfyDiagram* out, String* error) {
  const Value& nodes = root.get("nodes");
  if (!nodes.is_array()) return say(error, "This is not a ComfyUI workflow."), false;
  const Value& groups = root.get("groups");
  for (uint64_t gi = 0; groups.is_array() && gi < groups.size(); ++gi) {
    const Value& g = groups.at(gi);
    if (!g.is_object()) continue;
    const Value& bounding = g.get("bounding");
    if (!bounding.is_array() && !bounding.is_object()) continue;
    ComfyDiagramGroup group(a);
    if (!group.title.assign(g.get("title").as_text())) return say(error, "There is not enough memory."), false;
    group.x = component(bounding, 0, 0), group.y = component(bounding, 1, 0);
    group.w = component(bounding, 2, 240), group.h = component(bounding, 3, 160);
    if (group.w < 40) group.w = 40;
    if (group.h < 30) group.h = 30;
    group.color = parse_color(g.get("color").as_text(), group.color);
    if (!out->groups.push_back(util::move(group))) return say(error, "There is not enough memory."), false;
  }
  for (uint64_t ni = 0; ni < nodes.size(); ++ni) {
    const Value& n = nodes.at(ni);
    if (!n.is_object()) continue;
    const StringView type = n.get("type").as_text();
    ComfyDiagramNode node(a);
    if (!id_text(n.get("id"), &node.id)) return say(error, "There is not enough memory."), false;
    if (!node.type.assign(type) || !node.title.assign(n.get("title").as_text().empty() ? type : n.get("title").as_text()))
      return say(error, "There is not enough memory."), false;
    node.note = type == "Note" || type == "MarkdownNote";
    node.color = node.note ? 0xFF4A4430 : node_color(type);
    if (!make_ui_node_label(a, n, &node.label)) return say(error, "There is not enough memory."), false;
    node.row_first = static_cast<uint32_t>(out->rows.count());
    if (node.note) {
      node.title.assign("Note");
      const Value& widgets = n.get("widgets_values");
      const Value& text = widgets.is_array() && widgets.size() > 0 ? widgets.at(0) : widgets;
      if (text.is_text()) {
        ComfyDiagramRow row(a);
        if (!row.value.assign(text.as_text()) || !out->rows.push_back(util::move(row))) return say(error, "There is not enough memory."), false;
      }
    } else if (!add_node_rows(a, n, &out->rows)) {
      return say(error, "There is not enough memory."), false;
    }
    node.row_count = static_cast<uint32_t>(out->rows.count()) - node.row_first;
    const Value& pos = n.get("pos");
    const Value& size = n.get("size");
    const bool has_pos = pos.is_array() || (pos.is_object() && pos.get(StringView("0")).defined());
    node.x = has_pos ? component(pos, 0, 0) : static_cast<int32_t>(ni % 5) * 300;
    node.y = has_pos ? component(pos, 1, 0) : static_cast<int32_t>(ni / 5) * 220;
    node.w = component(size, 0, 240);
    const int32_t given_h = component(size, 1, 0);
    if (node.w < 160) node.w = 160;
    const Value& inputs = n.get("inputs");
    const Value& outputs = n.get("outputs");
    const uint32_t slots = static_cast<uint32_t>((outputs.is_array() ? outputs.size() : 0) > (inputs.is_array() ? inputs.size() : 0)
                                                    ? (outputs.is_array() ? outputs.size() : 0)
                                                    : (inputs.is_array() ? inputs.size() : 0));
    const int32_t want_h = node.note ? (given_h > 0 ? given_h : 90) : (given_h > 0 ? given_h : node_height(node.row_count, slots));
    const int32_t least_h = node.note ? 40 : node_height(node.row_count, slots);
    node.h = want_h < least_h ? least_h : want_h;
    if (node.h > 1200) node.h = 1200;
    if (!out->nodes.push_back(util::move(node))) return say(error, "There is not enough memory."), false;
  }
  const Value& links = root.get("links");
  for (uint64_t li = 0; links.is_array() && li < links.size(); ++li) {
    const Value& l = links.at(li);
    String origin_id(a), target_id(a), type(a);
    uint64_t origin_slot = 0, target_slot = 0;
    bool good = false;
    if (l.is_array() && l.size() >= 5) {
      good = id_text(l.at(1), &origin_id) && id_text(l.at(3), &target_id);
      const Value& so = l.at(2), &st = l.at(4);
      origin_slot = so.is_number() && so.as_number() > 0 ? static_cast<uint64_t>(so.as_number()) : 0;
      target_slot = st.is_number() && st.as_number() > 0 ? static_cast<uint64_t>(st.as_number()) : 0;
      if (l.size() >= 6) (void)type.assign(l.at(5).as_text());
    } else if (l.is_object()) {
      good = id_text(l.get("origin_id"), &origin_id) && id_text(l.get("target_id"), &target_id);
      const Value& so = l.get("origin_slot"), &st = l.get("target_slot");
      origin_slot = so.is_number() && so.as_number() > 0 ? static_cast<uint64_t>(so.as_number()) : 0;
      target_slot = st.is_number() && st.as_number() > 0 ? static_cast<uint64_t>(st.as_number()) : 0;
      (void)type.assign(l.get("type").as_text());
    }
    if (!good) continue;
    const int32_t from = find_node_by_id(out->nodes, origin_id.view()), to = find_node_by_id(out->nodes, target_id.view());
    if (from < 0 || to < 0) continue;
    const ComfyDiagramNode& fn = out->nodes[static_cast<uint64_t>(from)];
    const ComfyDiagramNode& tn = out->nodes[static_cast<uint64_t>(to)];
    ComfyDiagramLink link;
    link.x1 = fn.x + fn.w, link.y1 = slot_y(fn, origin_slot);
    link.x2 = tn.x, link.y2 = slot_y(tn, target_slot);
    link.color = link_color(type.view());
    if (!out->links.push_back(link)) return say(error, "There is not enough memory."), false;
  }
  return true;
}

bool diagram_api(allocators::IAllocator& a, const Value& prompt, ComfyDiagram* out, String* error) {
  for (uint64_t ni = 0; ni < prompt.size(); ++ni) {
    const Value& n = prompt.at(ni);
    if (!n.is_object()) continue;
    const StringView type = n.get("class_type").as_text();
    if (type.empty()) continue;
    ComfyDiagramNode node(a);
    if (!node.id.assign(prompt.key_at(ni)) || !node.type.assign(type)) return say(error, "There is not enough memory."), false;
    const StringView title = n.get("_meta").get("title").as_text();
    if (!node.title.assign(title.empty() ? type : title)) return say(error, "There is not enough memory."), false;
    if (!(node.label.assign(type) && node.label.append(" #") && node.label.append(node.id.view()))) return say(error, "There is not enough memory."), false;
    node.color = node_color(type);
    const Value& inputs = n.get("inputs");
    node.row_first = static_cast<uint32_t>(out->rows.count());
    for (uint64_t ii = 0; inputs.is_object() && ii < inputs.size(); ++ii) {
      const Value& v = inputs.at(ii);
      if (!(v.is_text() || v.is_number() || v.is_bool())) continue;
      ComfyDiagramRow row(a);
      if (!parameter_kind_and_text(v, nullptr, &row.value)) continue;
      if (!row.name.assign(inputs.key_at(ii)) || !out->rows.push_back(util::move(row))) return say(error, "There is not enough memory."), false;
    }
    node.row_count = static_cast<uint32_t>(out->rows.count()) - node.row_first;
    const uint32_t input_count = static_cast<uint32_t>(inputs.is_object() ? inputs.size() : 0);
    node.w = 240;
    node.h = node_height(node.row_count, input_count);
    if (!out->nodes.push_back(util::move(node))) return say(error, "There is not enough memory."), false;
  }
  // Lay the nodes out in columns by how far each one is from the nodes it reads (an input that names another node).
  List<int32_t> depths(a);
  for (uint64_t i = 0; i < out->nodes.count(); ++i) {
    if (!depths.push_back(-1)) return say(error, "There is not enough memory."), false;
  }
  const auto is_ref = [&](const Value& v, String* key) {
    if (!v.is_array() || v.size() != 2 || !v.at(0).is_text()) return false;
    return find_node_by_id(out->nodes, v.at(0).as_text()) >= 0 && (key->assign(v.at(0).as_text()), true);
  };
  const auto depth_of = [&](auto&& self, int32_t index, List<int32_t>& busy) -> int32_t {
    if (index < 0 || static_cast<uint64_t>(index) >= depths.count()) return 0;
    if (depths[static_cast<uint64_t>(index)] >= 0) return depths[static_cast<uint64_t>(index)];
    for (const int32_t b : busy)
      if (b == index) return 0;      // (a loop in the prompt: no deeper column)
    if (!busy.push_back(index)) return 0;
    int32_t deep = 0;
    const Value& inputs = prompt.get(out->nodes[static_cast<uint64_t>(index)].id.view()).get("inputs");
    for (uint64_t ii = 0; inputs.is_object() && ii < inputs.size(); ++ii) {
      String key(a);
      if (!is_ref(inputs.at(ii), &key)) continue;
      const int32_t from = find_node_by_id(out->nodes, key.view());
      if (from < 0) continue;
      const int32_t d = self(self, from, busy) + 1;
      if (d > deep) deep = d;
    }
    depths[static_cast<uint64_t>(index)] = deep > 126 ? 126 : deep;
    return depths[static_cast<uint64_t>(index)];
  };
  for (uint64_t i = 0; i < out->nodes.count(); ++i) {
    List<int32_t> busy(a);
    (void)depth_of(depth_of, static_cast<int32_t>(i), busy);
  }
  int32_t next_y[128];
  for (int32_t& y : next_y) y = 40;
  for (uint64_t i = 0; i < out->nodes.count(); ++i) {
    ComfyDiagramNode& node = out->nodes[i];
    const int32_t layer = depths[i];
    node.x = 40 + layer * 300;
    node.y = next_y[layer];
    next_y[layer] += node.h + 36;
  }
  // The wires: every input whose value is ["<node id>", <slot>].
  for (uint64_t i = 0; i < out->nodes.count(); ++i) {
    const ComfyDiagramNode& to = out->nodes[i];
    const Value& inputs = prompt.get(to.id.view()).get("inputs");
    uint64_t slot = 0;
    for (uint64_t ii = 0; inputs.is_object() && ii < inputs.size(); ++ii, ++slot) {
      String key(a);
      if (!is_ref(inputs.at(ii), &key)) continue;
      const int32_t from_index = find_node_by_id(out->nodes, key.view());
      if (from_index < 0) continue;
      const ComfyDiagramNode& from = out->nodes[static_cast<uint64_t>(from_index)];
      ComfyDiagramLink link;
      link.x1 = from.x + from.w, link.y1 = from.y + kNodeHeader + 16;
      link.x2 = to.x, link.y2 = slot_y(to, slot);
      link.color = link_color(StringView());
      if (!out->links.push_back(link)) return say(error, "There is not enough memory."), false;
    }
  }
  return true;
}

}  // namespace

bool comfy_workflow_diagram(allocators::IAllocator& allocator, StringView text, ComfyDiagram* out, String* error) {
  out->nodes.clear(), out->rows.clear(), out->groups.clear(), out->links.clear();
  out->width = 0, out->height = 0;
  const Value root = parse_json(allocator, text);
  if (!root.is_object()) return say(error, "This is not a ComfyUI workflow (it is not a JSON object)."), false;
  if (root.get("nodes").is_array()) {
    if (!diagram_ui(allocator, root, out, error)) return false;
  } else {
    const Value* prompt = &root;
    if (!is_api_prompt(root) && is_api_prompt(root.get("prompt"))) prompt = &root.get("prompt");
    if (!is_api_prompt(*prompt)) return say(error, "This is not a ComfyUI workflow: it has neither a list of UI nodes nor an API prompt."), false;
    if (!diagram_api(allocator, *prompt, out, error)) return false;
  }
  normalize_diagram(out);
  return true;
}

}  // namespace ai
