/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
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

// Host tool behind tests/comfy_templates_live.sh: converts every template of a ComfyUI template index with the /object_info of a live
// ComfyUI server. Templates that use node types the server does not have are counted as skipped; all others must parse and convert.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "Ai/ComfyUI.hpp"

using namespace ai;

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t a = alignment < 64 ? 64 : alignment;
    return aligned_alloc(a, (size + a - 1) & ~(a - 1));
  }
  void deallocate(void* p) override { free(p); }
};

static bool read_file(const std::string& path, std::string* out) {
  FILE* file = fopen(path.c_str(), "rb");
  if (!file) return false;
  if (fseek(file, 0, SEEK_END) != 0) return fclose(file), false;
  const long end = ftell(file);
  if (end < 0 || fseek(file, 0, SEEK_SET) != 0) return fclose(file), false;
  out->assign(static_cast<size_t>(end), 0);
  const size_t got = end > 0 ? fread(out->data(), 1, static_cast<size_t>(end), file) : 0;
  fclose(file);
  if (got != static_cast<size_t>(end)) return false;
  return true;
}

static std::string text(StringView value) { return std::string(value.data(), value.size()); }

static bool virtual_type(StringView type) {
  return type == "Note" || type == "MarkdownNote" || type == "PrimitiveNode" || type == "GetNode" || type == "SetNode" || type == "Reroute";
}

static void collect_types(const Value& nodes, const Value& subgraphs, std::set<std::string>* types, std::set<std::string>* entered, uint32_t depth) {
  if (!nodes.is_array() || depth > 32) return;
  for (uint64_t i = 0; i < nodes.size(); ++i) {
    const Value& node = nodes.at(i);
    if (!node.is_object()) continue;
    const StringView type = node.get("type").as_text();
    if (type.empty()) continue;
    const Value* definition = nullptr;
    for (uint64_t s = 0; subgraphs.is_array() && s < subgraphs.size(); ++s) {
      const Value& candidate = subgraphs.at(s);
      if (candidate.is_object() && candidate.get("id").as_text() == type) {
        definition = &candidate;
        break;
      }
    }
    if (definition) {
      const std::string id = text(type);
      if (entered->insert(id).second) collect_types(definition->get("nodes"), subgraphs, types, entered, depth + 1);
    } else if (!virtual_type(type)) {
      types->insert(text(type));
    }
  }
}

int main(int argc, char** argv) {
  if (argc == 3 && strcmp(argv[1], "list") == 0) {
    std::string index_text;
    if (!read_file(argv[2], &index_text)) return fprintf(stderr, "Could not read the template index %s.\n", argv[2]), 2;
    TestAllocator allocator;
    String error(allocator);
    List<ComfyTemplate> templates(allocator);
    if (!parse_comfy_template_index(allocator, StringView(index_text.data(), index_text.size()), &templates, &error)) {
      fprintf(stderr, "Could not read the template index: %.*s\n", static_cast<int>(error.size()), error.data());
      return 2;
    }
    for (const ComfyTemplate& t : templates) printf("%.*s\n", static_cast<int>(t.name.size()), t.name.data());
    return 0;
  }
  if (argc != 5 || strcmp(argv[1], "check") != 0) {
    fprintf(stderr, "Usage: %s list INDEX | %s check INDEX OBJECT_INFO TEMPLATES_DIR\n", argv[0], argv[0]);
    return 2;
  }
  std::string index_text, info_text;
  if (!read_file(argv[2], &index_text)) return fprintf(stderr, "Could not read the template index %s.\n", argv[2]), 2;
  if (!read_file(argv[3], &info_text)) return fprintf(stderr, "Could not read /object_info from %s.\n", argv[3]), 2;
  TestAllocator allocator;
  String error(allocator);
  List<ComfyTemplate> templates(allocator);
  if (!parse_comfy_template_index(allocator, StringView(index_text.data(), index_text.size()), &templates, &error)) {
    fprintf(stderr, "Could not read the template index: %.*s\n", static_cast<int>(error.size()), error.data());
    return 2;
  }
  const Value object_info = parse_json(allocator, StringView(info_text.data(), info_text.size()));
  if (!object_info.is_object() || object_info.size() == 0) {
    fprintf(stderr, "The /object_info answer is not a JSON object of node types.\n");
    return 2;
  }

  uint64_t api = 0, converted = 0, skipped = 0, failed = 0;
  std::map<std::string, uint64_t> missing_types;
  for (const ComfyTemplate& t : templates) {
    const std::string name = text(t.name);
    std::string template_text;
    const std::string path = std::string(argv[4]) + "/" + name + ".json";
    if (!read_file(path, &template_text)) {
      ++failed;
      printf("FAIL %s: missing or unreadable (%s)\n", name.c_str(), path.c_str());
      continue;
    }
    ComfyWorkflow workflow(allocator);
    if (!parse_comfy_workflow(allocator, StringView(template_text.data(), template_text.size()), &workflow, &error)) {
      ++failed;
      printf("FAIL %s: could not read the workflow: %.*s\n", name.c_str(), static_cast<int>(error.size()), error.data());
      continue;
    }
    if (workflow.api_format) {
      ++api;
      continue;
    }
    std::set<std::string> types, entered;
    const Value& subgraphs = workflow.document.get("definitions").get("subgraphs");
    collect_types(workflow.document.get("nodes"), subgraphs, &types, &entered, 0);
    if (types.empty()) {
      ++skipped;
      continue;
    }
    bool supported = true;
    for (const std::string& type : types) {
      if (!object_info.get(StringView(type.data(), type.size())).is_object()) {
        supported = false;
        ++missing_types[type];
      }
    }
    if (!supported) {
      ++skipped;
      continue;
    }
    Value prompt;
    if (!comfy_ui_to_api(allocator, workflow.document, object_info, &prompt, &error) || !prompt.is_object()) {
      ++failed;
      printf("FAIL %s: could not convert the workflow: %.*s\n", name.c_str(), static_cast<int>(error.size()), error.data());
      continue;
    }
    ++converted;
  }
  printf("ComfyUI templates: total %llu, already API prompts %llu, converted %llu, skipped (node types the server lacks) %llu, failed %llu\n",
         static_cast<unsigned long long>(templates.count()), static_cast<unsigned long long>(api), static_cast<unsigned long long>(converted),
         static_cast<unsigned long long>(skipped), static_cast<unsigned long long>(failed));
  if (!missing_types.empty()) {
    std::vector<std::pair<uint64_t, std::string>> listed;
    for (const auto& entry : missing_types) listed.push_back({entry.second, entry.first});
    std::sort(listed.begin(), listed.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    printf("Node types in skipped templates that the server does not have (top %zu of %zu):", std::min<size_t>(listed.size(), 15), listed.size());
    for (size_t i = 0; i < listed.size() && i < 15; ++i) printf(" %s (%llu)", listed[i].second.c_str(), static_cast<unsigned long long>(listed[i].first));
    printf("\n");
  }
  return failed ? 1 : 0;
}
