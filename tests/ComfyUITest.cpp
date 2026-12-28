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

// Host-side tests for ComfyUI workflows (src/Ai/ComfyUI.hpp): reading the UI and API formats, the template repository, the conversion of UI workflows into
// API prompts with a pretended /object_info, and the assistant's tools with a pretended ComfyUI server and network. Also damages workflow texts.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "Ai/ComfyUI.hpp"
#include "Ai/ComfyUIService.hpp"
#include "Ai/Tools.hpp"
#include "Crypto/Crypto.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"

using namespace ai;
using filesystem::Status;
namespace layout = filesystem::layout;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t left = -1;
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (left == 0) return nullptr;
    if (left > 0) --left;
    const uint64_t a = alignment < 64 ? 64 : alignment;
    if (size > (uint64_t{1} << 32)) return nullptr;
    void* p = aligned_alloc(a, (size + a - 1) & ~(a - 1));
    if (p) ++live;
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};
static TestAllocator g_pool;

static std::string str(StringView v) { return std::string(v.data(), v.size()); }
static StringView view(const std::string& s) { return StringView(s.data(), s.size()); }

static void put(filesystem::IFileSystem& fs, const char* path, const std::string& bytes) {
  UniquePointer<filesystem::IFile> f;
  uint64_t done = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == Status::Ok &&
        f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &done) == Status::Ok && done == bytes.size());
}
static bool exists(filesystem::IFileSystem& fs, const char* path) {
  filesystem::DirectoryEntry entry;
  return fs.stat(path, &entry) == Status::Ok;
}
static std::string get(filesystem::IFileSystem& fs, const char* path) {
  UniquePointer<filesystem::IFile> f;
  if (fs.open_file(path, filesystem::OpenMode::Read, &f) != Status::Ok) return "(none)";
  std::string out(f->size(), 0);
  uint64_t done = 0;
  if (f->read(0, ByteView(reinterpret_cast<uint8_t*>(out.data()), out.size()), &done) != Status::Ok || done != out.size()) return "(unreadable)";
  return out;
}

// --- Names ------------------------------------------------------------------

static void test_names() {
  CHECK(comfy_valid_template_name("image_z_image_turbo") && comfy_valid_template_name("image_z-image.v2") && !comfy_valid_template_name("") && !comfy_valid_template_name("../evil") &&
        !comfy_valid_template_name("a/b") && !comfy_valid_template_name(".hidden") && !comfy_valid_template_name("a..b"));
  CHECK(comfy_valid_model_directory("checkpoints") && comfy_valid_model_directory("text_encoders") && comfy_valid_model_directory("vae") && !comfy_valid_model_directory("audio") &&
        !comfy_valid_model_directory("../models") && !comfy_valid_model_directory(""));
  CHECK(comfy_valid_model_name("qwen_3_4b.safetensors") && comfy_valid_model_name("sub folder/model file.safetensors") && !comfy_valid_model_name("/etc/passwd") &&
        !comfy_valid_model_name("a/../b") && !comfy_valid_model_name("a//b") && !comfy_valid_model_name("a\\b") && !comfy_valid_model_name("./x") && !comfy_valid_model_name(""));
  String out(g_pool);
  CHECK(comfy_normalize_server(" http://127.0.0.1:8188///", &out) && str(out) == "http://127.0.0.1:8188" && comfy_normalize_server("https://comfy.example", &out) &&
        !comfy_normalize_server("ftp://x", &out) && !comfy_normalize_server("http://", &out) && !comfy_normalize_server("http://a b", &out) && !comfy_normalize_server("http://x/?q", &out));
  CHECK(comfy_url_encode("out file+1.png", &out) && str(out) == "out%20file%2B1.png" && comfy_url_encode("a/b", &out) && str(out) == "a%2Fb");
}

// --- Reading workflows and templates ----------------------------------------

static const char* kWorkflow =
    R"({"nodes":[{"id":1,"type":"LoadImage","mode":0,"widgets_values":["/Desktop/Pictures/in.png"],"inputs":[],"outputs":[{"type":"IMAGE"}]},)"
    R"({"id":2,"type":"CLIPTextEncode","mode":0,"widgets_values":["a cat"],"properties":{"models":[{"name":"clip.safetensors","url":"https://example.com/clip.safetensors","directory":"text_encoders","hash":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","hash_type":"SHA256"}]},"inputs":[],"outputs":[{"type":"CONDITIONING"}]},)"
    R"({"id":3,"type":"SaveImage","mode":0,"widgets_values":["prefix"],"inputs":[{"name":"images","type":"IMAGE","link":1}]},)"
    R"({"id":4,"type":"Note","widgets_values":["just a note"]}],)"
    R"("links":[[1,1,0,3,0,"IMAGE"]],"definitions":{"subgraphs":[]}})";

static void test_parse() {
  ComfyWorkflow w(g_pool);
  String error(g_pool);
  CHECK(parse_comfy_workflow(g_pool, kWorkflow, &w, &error) && !w.api_format && w.prompts.count() == 1 && str(w.prompts[0]) == "a cat");
  CHECK(w.models.count() == 1 && str(w.models[0].name) == "clip.safetensors" && str(w.models[0].directory) == "text_encoders" &&
        str(w.models[0].url) == "https://example.com/clip.safetensors" && str(w.models[0].sha256) == "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
  CHECK(w.node_types.count() == 3);
  for (const String& t : w.node_types) CHECK(str(t) != "Note");
  // The API format, and the API prompt wrapped in {"prompt": ...}.
  const char* api = R"({"3":{"class_type":"KSampler","inputs":{"seed":5,"cfg":7.5,"positive":["4",0]}},"4":{"class_type":"CLIPTextEncode","inputs":{"text":"a dog"}},"9":{"class_type":"CheckpointLoaderSimple","inputs":{"ckpt_name":"dream.safetensors"}}})";
  CHECK(parse_comfy_workflow(g_pool, api, &w, &error) && w.api_format && w.prompts.count() == 1 && str(w.prompts[0]) == "a dog" && w.models.count() == 1 &&
        str(w.models[0].name) == "dream.safetensors" && str(w.models[0].directory) == "checkpoints" && str(w.models[0].url).empty());
  std::string wrapped = std::string("{\"prompt\":") + api + "}";
  CHECK(parse_comfy_workflow(g_pool, view(wrapped), &w, &error) && w.api_format && w.prompts.count() == 1);
  CHECK(!parse_comfy_workflow(g_pool, "not json", &w, &error) && !error.empty());
  CHECK(!parse_comfy_workflow(g_pool, "{\"a\":1}", &w, &error) && !parse_comfy_workflow(g_pool, "[]", &w, &error) && !parse_comfy_workflow(g_pool, "", &w, &error));

  // The template index.
  const char* index =
      R"([{"category":"image","title":"Image","templates":[)"
      R"({"name":"image_z_image_turbo","title":"Z-Image Turbo","description":"Fast image generation","mediaType":"image","models":["qwen_3_4b.safetensors","z image"],"tags":["image","turbo"]},)"
      R"({"name":"video_wan","title":"Wan Video","description":"Make a video","mediaType":"video","models":["wan.safetensors"],"tags":["video"]},)"
      R"({"name":"../evil","title":"Bad"}]},)"
      R"({"category":"audio","templates":[{"name":"audio_music","title":"Music","description":"Songs","mediaType":"audio"}]}])";
  List<ComfyTemplate> all(g_pool);
  CHECK(parse_comfy_template_index(g_pool, index, &all, &error) && all.count() == 3);
  List<const ComfyTemplate*> found(g_pool);
  CHECK(search_comfy_templates(all, "image z-image", 10, &found) && found.count() == 1 && str(found[0]->name) == "image_z_image_turbo");
  CHECK(search_comfy_templates(all, "VIDEO", 10, &found) && found.count() == 1 && str(found[0]->name) == "video_wan");
  CHECK(search_comfy_templates(all, "songs", 10, &found) && found.count() == 1 && str(found[0]->category) == "audio");
  CHECK(search_comfy_templates(all, "", 2, &found) && found.count() == 2 && search_comfy_templates(all, "", 10, &found) && found.count() == 3);
  CHECK(search_comfy_templates(all, "nothing here", 10, &found) && found.count() == 0);
  CHECK(!parse_comfy_template_index(g_pool, "{}", &all, &error) && all.count() == 0);
}

// --- The UI format to the API prompt ----------------------------------------

static const char* kObjectInfo =
    R"({)"
    R"("CLIPTextEncode":{"input":{"required":{"text":["STRING",{"multiline":true}]}},"input_order":{"required":["text"]}},)"
    R"("Echo":{"input":{"required":{"text":["STRING"]}},"input_order":{"required":["text"]}},)"
    R"("LoadImage":{"input":{"required":{"image":[["a.png","b.png"]]}},"input_order":{"required":["image"]}},)"
    R"("SaveImage":{"input":{"required":{"images":["IMAGE"],"filename_prefix":["STRING",{"default":"ComfyUI"}]}},"input_order":{"required":["images","filename_prefix"]},"output_node":true},)"
    R"("Load3D":{"input":{"required":{"model_file":["COMBO",{"options":["none","toy.glb"]}],"image":["LOAD_3D",{}],"width":["INT",{"default":1024}],"height":["INT",{"default":1024}]}},"input_order":{"required":["model_file","image","width","height"]}},)"
    R"("Load3DAdvanced":{"input":{"required":{"model_file":["COMBO",{"options":["none","m.obj"]}],"viewport_state":["LOAD_3D",{}],"width":["INT",{"default":1024}],"height":["INT",{"default":1024}]}},"input_order":{"required":["model_file","viewport_state","width","height"]}},)"
    R"("Preview3DAdvanced":{"input":{"required":{"model_3d":["FILE_3D",{}],"viewport_state":["LOAD_3D",{}],"width":["INT",{"default":1024}],"height":["INT",{"default":1024}]},"optional":{"camera_info":["LOAD3D_CAMERA",{}]}},"input_order":{"required":["model_3d","viewport_state","width","height"],"optional":["camera_info"]},"output_node":true},)"
    R"("ImageStitch":{"input":{"required":{"image1":["IMAGE",{}],"direction":[["right","down","left","up"],{"default":"right"}],"match_image_size":["BOOLEAN",{"default":true}],"spacing_width":["INT",{"default":0}],"spacing_color":[["white","black","red","green","blue"],{"default":"white"}]},"optional":{"image2":["IMAGE",{}]}},"input_order":{"required":["image1","direction","match_image_size","spacing_width","spacing_color"],"optional":["image2"]}},)"
    R"("KSampler":{"input":{"required":{"seed":["INT",{"default":0,"control_after_generate":true}],"steps":["INT",{"default":20}],"cfg":["FLOAT",{"default":8.0}],"sampler_name":[["euler","dpmpp_2m"]],"scheduler":[["normal","karras"]],"positive":["CONDITIONING"]},"optional":{"denoise":["FLOAT",{"default":1.0}]}},"input_order":{"required":["seed","steps","cfg","sampler_name","scheduler","positive"],"optional":["denoise"]}},)"
    R"("DynamicComboNode":{"input":{"required":{"mode":["COMFY_DYNAMICCOMBO_V3",{"options":[{"key":"simple","inputs":{"required":{}}},{"key":"size","inputs":{"required":{"width":["INT",{"default":10}],"height":["INT",{"default":20}]}}}]}],"after":["INT",{"default":7}]}},"input_order":{"required":["mode","after"]}},)"
    R"("AutoNode":{"input":{"required":{"images":["COMFY_AUTOGROW_V3",{"template":{"input":{"required":{"image":["IMAGE",{}]}},"prefix":"image","min":1,"max":3}}],"floats":["COMFY_AUTOGROW_V3",{"template":{"input":{"required":{"float":["FLOAT",{"default":0.0,"forceInput":true}]}},"prefix":"u_float","min":0,"max":3}}]}},"input_order":{"required":["images","floats"]},"output_node":true},)"
    R"("Viewer":{"input":{"required":{"view":["IMAGECOMPARE",{"socketless":true}],"state":["VIEW_STATE",{}]}},"input_order":{"required":["view","state"]}},)"
    R"("Sink":{"input":{"required":{"image":["IMAGE"]},"optional":{"extra":["IMAGE"]}},"input_order":{"required":["image"],"optional":["extra"]}},)"
    R"("SizeNode":{"input":{"required":{"width":["INT",{"default":512}],"height":["INT",{"default":512}]}},"input_order":{"required":["width","height"]}},)"
    R"("PreviewAny":{"input":{"required":{"source":["*"]}},"input_order":{"required":["source"]},"output_node":true},)"
    R"("SaveVideo":{"input":{"required":{"video":["VIDEO"],"filename_prefix":["STRING",{"default":"video/ComfyUI"}]}},"input_order":{"required":["video","filename_prefix"]},"output_node":true},)"
    R"("CheckpointLoaderSimple":{"input":{"required":{"ckpt_name":[["have.safetensors"]]}},"input_order":{"required":["ckpt_name"]}},)"
    R"("VAELoader":{"input":{"required":{"vae_name":["COMBO",{"options":[]}]}},"input_order":{"required":["vae_name"]}})"
    R"(})";

static const char* kGraph =
    R"({"nodes":[)"
    R"({"id":1,"type":"PrimitiveNode","widgets_values":["a cat"],"outputs":[{"type":"STRING"}]},)"
    R"({"id":2,"type":"CLIPTextEncode","inputs":[{"name":"text","type":"STRING","link":1,"widget":{"name":"text"}}],"widgets_values":[""],"outputs":[{"type":"CONDITIONING"}]},)"
    R"({"id":3,"type":"KSampler","inputs":[{"name":"positive","type":"CONDITIONING","link":3}],"widgets_values":[42,"randomize",8,1.5,"euler","normal",0.75],"outputs":[{"type":"LATENT"}],"title":"Sampler"},)"
    R"({"id":4,"type":"SetNode","inputs":[{"name":"value","link":4}],"widgets_values":["saved"]},)"
    R"({"id":5,"type":"GetNode","widgets_values":["saved"],"outputs":[{"type":"CONDITIONING"}]},)"
    R"({"id":6,"type":"Echo","inputs":[{"name":"text","type":"STRING","link":5}]},)"
    R"({"id":7,"type":"Reroute","inputs":[{"name":"","type":"*","link":2}],"outputs":[{"type":"CONDITIONING"}]},)"
    R"({"id":8,"type":"UpscaleImage","mode":4,"inputs":[{"name":"image","type":"STRING","link":6},{"name":"model_name","type":"STRING","link":null,"widget":{"name":"model_name"}}],"widgets_values":["x.pth"],"outputs":[{"type":"STRING"}]},)"
    R"({"id":9,"type":"Note","widgets_values":["a note"]},)"
    R"({"id":10,"type":"PrimitiveNode","widgets_values":["bypassed text"],"outputs":[{"type":"STRING"}]},)"
    R"({"id":11,"type":"Echo","inputs":[{"name":"text","type":"STRING","link":7}]},)"
    R"({"id":12,"type":"Echo","mode":2,"widgets_values":["muted"]},)"
    R"({"id":13,"type":"sg-uuid","inputs":[{"name":"text","type":"STRING","link":null,"widget":{"name":"text"}}],"widgets_values":["promoted text"],"outputs":[{"type":"CONDITIONING"}]},)"
    R"({"id":14,"type":"Echo","inputs":[{"name":"text","type":"STRING","link":8}]},)"
    R"({"id":15,"type":"sg-uuid","inputs":[{"name":"text","type":"STRING","link":9}],"widgets_values":["ignored"],"outputs":[{"type":"CONDITIONING"}]},)"
    R"({"id":16,"type":"PrimitiveNode","widgets_values":["linked text"],"outputs":[{"type":"STRING"}]},)"
    R"({"id":17,"type":"Echo","inputs":[{"name":"text","type":"STRING","link":10}]})"
    R"(],"links":[[1,1,0,2,0,"STRING"],[2,2,0,7,0,"CONDITIONING"],[3,7,0,3,0,"CONDITIONING"],[4,2,0,4,0,"CONDITIONING"],[5,2,0,6,0,"CONDITIONING"],)"
    R"([6,10,0,8,0,"STRING"],[7,8,0,11,0,"STRING"],[8,13,0,14,0,"CONDITIONING"],[9,16,0,15,0,"STRING"],[10,15,0,17,0,"CONDITIONING"]],)"
    R"("definitions":{"subgraphs":[{"id":"sg-uuid","widgets":[],"inputs":[{"name":"text","type":"STRING","linkIds":[20]}],"outputs":[{"name":"CONDITIONING","type":"CONDITIONING","linkIds":[21]}],)"
    R"("inputNode":{"id":-10},"outputNode":{"id":-20},"nodes":[{"id":1,"type":"CLIPTextEncode","inputs":[{"name":"text","type":"STRING","link":20,"widget":{"name":"text"}}],"widgets_values":["inner default"],"outputs":[{"type":"CONDITIONING"}]}],)"
    R"("links":[{"id":20,"origin_id":-10,"origin_slot":0,"target_id":1,"target_slot":0,"type":"STRING"},{"id":21,"origin_id":1,"origin_slot":0,"target_id":-20,"target_slot":0,"type":"CONDITIONING"}]}]}})";

static void test_convert() {
  const Value info = parse_json(g_pool, kObjectInfo), graph = parse_json(g_pool, kGraph);
  CHECK(info.is_object() && graph.is_object());
  Value api;
  String error(g_pool);
  CHECK(comfy_ui_to_api(g_pool, graph, info, &api, &error) && api.is_object());
  if (!api.is_object()) return;
  // A widget input linked from a PrimitiveNode through nothing; a widget that is ignored; control_after_generate skipped; KSampler defaults filled.
  CHECK(str(api.get("2").get("inputs").get("text").as_text()) == "a cat");
  const Value& sampler = api.get("3").get("inputs");
  CHECK(sampler.get("seed").as_int() == 42 && sampler.get("steps").as_int() == 8 && fabs(sampler.get("cfg").as_number() - 1.5) < 1e-9 &&
        str(sampler.get("sampler_name").as_text()) == "euler" && str(sampler.get("scheduler").as_text()) == "normal" && fabs(sampler.get("denoise").as_number() - 0.75) < 1e-9);
  CHECK(sampler.get("positive").is_array() && sampler.get("positive").at(0).as_text() == StringView("2") && sampler.get("positive").at(1).as_int() == 0);
  CHECK(str(api.get("3").get("_meta").get("title").as_text()) == "Sampler" && str(api.get("3").get("class_type").as_text()) == "KSampler");
  // Reroute, Get/Set, bypassed node, subgraph with a promoted widget and with a linked input.
  const Value& echo6 = api.get("6").get("inputs").get("text");
  CHECK(echo6.is_array() && echo6.at(0).as_text() == StringView("2") && echo6.at(1).as_int() == 0);
  CHECK(str(api.get("11").get("inputs").get("text").as_text()) == "bypassed text");
  CHECK(str(api.get("13:1").get("inputs").get("text").as_text()) == "promoted text");
  const Value& echo14 = api.get("14").get("inputs").get("text");
  CHECK(echo14.is_array() && echo14.at(0).as_text() == StringView("13:1") && echo14.at(1).as_int() == 0);
  CHECK(str(api.get("15:1").get("inputs").get("text").as_text()) == "linked text");
  const Value& echo17 = api.get("17").get("inputs").get("text");
  CHECK(echo17.is_array() && echo17.at(0).as_text() == StringView("15:1") && echo17.at(1).as_int() == 0);
  // Virtual, muted and bypassed nodes make no API nodes.
  for (const char* gone : {"1", "4", "5", "7", "8", "9", "10", "12", "13", "15", "16"}) CHECK(!api.get(gone).defined());
  // SaveImage gets the default of its widget-less-by-name input.
  const Value save_graph = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"LoadImage","widgets_values":["b.png"]},{"id":2,"type":"SaveImage","inputs":[{"name":"images","type":"IMAGE","link":1}],"widgets_values":["mine"]}],"links":[[1,1,0,2,0,"IMAGE"]]})");
  Value save_api;
  CHECK(comfy_ui_to_api(g_pool, save_graph, info, &save_api, &error) && str(save_api.get("1").get("inputs").get("image").as_text()) == "b.png" &&
        str(save_api.get("2").get("inputs").get("filename_prefix").as_text()) == "mine" && save_api.get("2").get("inputs").get("images").is_array());
  // Missing widget value falls back to the schema default; missing required input is an error.
  const Value defaults = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"LoadImage","widgets_values":["a.png"]},{"id":2,"type":"SaveImage","inputs":[{"name":"images","type":"IMAGE","link":1}],"widgets_values":[]}],"links":[[1,1,0,2,0,"IMAGE"]]})");
  Value made;
  CHECK(comfy_ui_to_api(g_pool, defaults, info, &made, &error) && str(made.get("2").get("inputs").get("filename_prefix").as_text()) == "ComfyUI");
  const Value missing = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"SaveImage","inputs":[],"widgets_values":[]}],"links":[]})");
  CHECK(!comfy_ui_to_api(g_pool, missing, info, &made, &error) && !error.empty() && error.view().contains("SaveImage"));
  // An unconnected node that no output node leads to keeps its prompt entry without the missing input, as the front-end writes it.
  const Value stray = parse_json(g_pool, R"({"nodes":[)"
      R"({"id":1,"type":"LoadImage","widgets_values":["a.png"]},)"
      R"({"id":2,"type":"ImageStitch","inputs":[{"name":"image1","type":"IMAGE","link":null},{"name":"image2","type":"IMAGE","link":null}],"widgets_values":["right",true,0,"white"]},)"
      R"({"id":3,"type":"SaveImage","inputs":[{"name":"images","type":"IMAGE","link":1}],"widgets_values":["mine"]})"
      R"(],"links":[[1,1,0,3,0,"IMAGE"]]})");
  CHECK(comfy_ui_to_api(g_pool, stray, info, &made, &error) && made.get("2").defined() && !made.get("2").get("inputs").get("image1").defined() &&
        str(made.get("2").get("inputs").get("direction").as_text()) == "right" && made.get("2").get("inputs").get("spacing_color").is_text());
  const Value needed_stitch = parse_json(g_pool, R"({"nodes":[)"
      R"({"id":1,"type":"ImageStitch","widgets_values":["right",true,0,"white"]},)"
      R"({"id":2,"type":"SaveImage","inputs":[{"name":"images","type":"IMAGE","link":1}],"widgets_values":["x"]})"
      R"(],"links":[[1,1,0,2,0,"IMAGE"]]})");
  CHECK(!comfy_ui_to_api(g_pool, needed_stitch, info, &made, &error) && error.view().contains("ImageStitch") && error.view().contains("image1"));
  // 3D viewport widgets: Load3D has the front-end's button values before its viewport slot; old Preview3DAdvanced saves have no widget values.
  const Value load3d = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"Load3D","widgets_values":["toy.glb","upload3dmodel","uploadExtraResources","clear","",1024,768]}],"links":[]})");
  CHECK(comfy_ui_to_api(g_pool, load3d, info, &made, &error) && str(made.get("1").get("inputs").get("model_file").as_text()) == "toy.glb" &&
        made.get("1").get("inputs").get("image").is_text() && made.get("1").get("inputs").get("image").as_text().empty() &&
        made.get("1").get("inputs").get("width").as_int() == 1024 && made.get("1").get("inputs").get("height").as_int() == 768);
  const Value load3d_advanced = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"Load3DAdvanced","widgets_values":["m.obj","",1024,768]}],"links":[]})");
  CHECK(comfy_ui_to_api(g_pool, load3d_advanced, info, &made, &error) && made.get("1").get("inputs").get("viewport_state").is_text() &&
        made.get("1").get("inputs").get("viewport_state").as_text().empty() && made.get("1").get("inputs").get("width").as_int() == 1024 &&
        made.get("1").get("inputs").get("height").as_int() == 768);
  const Value preview3d = parse_json(g_pool, R"({"nodes":[)"
      R"({"id":1,"type":"LoadImage","widgets_values":["a.png"]},)"
      R"({"id":2,"type":"Preview3DAdvanced","inputs":[{"name":"model_3d","type":"FILE_3D","link":1}]})"
      R"(],"links":[[1,1,0,2,0,"IMAGE"]]})");
  CHECK(comfy_ui_to_api(g_pool, preview3d, info, &made, &error) && made.get("2").get("inputs").get("viewport_state").is_text() &&
        made.get("2").get("inputs").get("viewport_state").as_text().empty() && made.get("2").get("inputs").get("width").as_int() == 1024 &&
        made.get("2").get("inputs").get("height").as_int() == 1024);
  const Value preview3d_saved = parse_json(g_pool, R"({"nodes":[)"
      R"({"id":1,"type":"LoadImage","widgets_values":["a.png"]},)"
      R"({"id":2,"type":"Preview3DAdvanced","inputs":[{"name":"model_3d","type":"FILE_3D","link":1}],"widgets_values":["",256,128]})"
      R"(],"links":[[1,1,0,2,0,"IMAGE"]]})");
  CHECK(comfy_ui_to_api(g_pool, preview3d_saved, info, &made, &error) && made.get("2").get("inputs").get("viewport_state").as_text().empty() &&
        made.get("2").get("inputs").get("width").as_int() == 256 && made.get("2").get("inputs").get("height").as_int() == 128);
  const Value unknown = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"NoSuchNode","inputs":[],"widgets_values":[]}],"links":[]})");
  CHECK(!comfy_ui_to_api(g_pool, unknown, info, &made, &error) && error.view().contains("NoSuchNode"));
  // Dynamic combo widgets: nested inputs follow their choice (by position or by name); autogrow inputs use group.item names.
  const Value combo = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"DynamicComboNode","widgets_values":["size",30,40,9]},{"id":2,"type":"DynamicComboNode","widgets_values_named":{"mode":"size","mode.width":123,"mode.height":456,"after":7}}],"links":[]})");
  CHECK(comfy_ui_to_api(g_pool, combo, info, &made, &error) && made.get("1").get("inputs").get("mode").as_text() == StringView("size") &&
        made.get("1").get("inputs").get("mode.width").as_int() == 30 && made.get("1").get("inputs").get("mode.height").as_int() == 40 &&
        made.get("1").get("inputs").get("after").as_int() == 9 && made.get("2").get("inputs").get("mode.width").as_int() == 123 &&
        made.get("2").get("inputs").get("mode.height").as_int() == 456 && made.get("2").get("inputs").get("after").as_int() == 7);
  const Value simple_combo = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"DynamicComboNode","widgets_values":["simple",9]}],"links":[]})");
  CHECK(comfy_ui_to_api(g_pool, simple_combo, info, &made, &error) && made.get("1").get("inputs").get("after").as_int() == 9 && !made.get("1").get("inputs").get("mode.width").defined());
  const Value grow = parse_json(g_pool, R"({"nodes":[)"
      R"({"id":1,"type":"LoadImage","widgets_values":["a.png"],"outputs":[{"type":"IMAGE"}]},)"
      R"({"id":2,"type":"PrimitiveNode","widgets_values":[2.5],"outputs":[{"type":"FLOAT"}]},)"
      R"({"id":3,"type":"AutoNode","inputs":[{"name":"images.image0","type":"IMAGE","link":1},{"name":"floats.u_float0","type":"FLOAT","link":2}],"widgets_values":[]})"
      R"(],"links":[[1,1,0,3,0,"IMAGE"],[2,2,0,3,1,"FLOAT"]]})");
  CHECK(comfy_ui_to_api(g_pool, grow, info, &made, &error));
  if (made.get("3").defined()) {
    const Value& grown = made.get("3").get("inputs");
    CHECK(grown.get("images.image0").is_array() && grown.get("images.image0").at(0).as_text() == StringView("1") && fabs(grown.get("floats.u_float0").as_number() - 2.5) < 1e-9 &&
          !grown.get("images.image1").defined() && !grown.get("floats.u_float1").defined());
  }
  const Value grow_missing = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"AutoNode","inputs":[],"widgets_values":[]}],"links":[]})");
  CHECK(!comfy_ui_to_api(g_pool, grow_missing, info, &made, &error) && error.view().contains("images.image0"));
  // Socketless required inputs get null when empty; named values work for inputs that are not widgets.
  const Value viewer = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"Viewer","widgets_values_named":{"state":"open"}}],"links":[]})");
  CHECK(comfy_ui_to_api(g_pool, viewer, info, &made, &error) && made.get("1").get("inputs").get("view").is_null() &&
        str(made.get("1").get("inputs").get("state").as_text()) == "open");
  // Promoted subgraph widgets: no host value falls back to the interior source widget; a host value reaches every target, plain sockets included.
  const char* sg_inputs =
      R"J("definitions":{"subgraphs":[{"id":"sg-input","inputs":[{"name":"text","type":"STRING","linkIds":[102,113]},{"name":"width","type":"INT","linkIds":[104,114]}],"outputs":[],"nodes":[{"id":1,"type":"Echo","inputs":[{"name":"text","type":"STRING","link":102,"widget":{"name":"text"}}],"widgets_values":["inner text"],"outputs":[{"type":"STRING"}]},{"id":2,"type":"SizeNode","inputs":[{"name":"width","type":"INT","link":104,"widget":{"name":"width"}}],"widgets_values":[1024,512]},{"id":3,"type":"PreviewAny","inputs":[{"name":"source","type":"*","link":113}]},{"id":4,"type":"PreviewAny","inputs":[{"name":"source","type":"*","link":114}]}],"links":[{"id":102,"origin_id":-10,"origin_slot":0,"target_id":1,"target_slot":0,"type":"STRING"},{"id":104,"origin_id":-10,"origin_slot":1,"target_id":2,"target_slot":0,"type":"INT"},{"id":113,"origin_id":-10,"origin_slot":0,"target_id":3,"target_slot":0,"type":"*"},{"id":114,"origin_id":-10,"origin_slot":1,"target_id":4,"target_slot":0,"type":"*"}]}]}})J";
  std::string sg_fallback = std::string(R"J({"nodes":[{"id":88,"type":"sg-input","inputs":[{"name":"text","type":"STRING","link":null,"widget":{"name":"text"}},{"name":"width","type":"INT","link":null,"widget":{"name":"width"}}],"widgets_values":[]}],"links":[],)J") +
                           sg_inputs;
  const Value sg_fallback_graph = parse_json(g_pool, view(sg_fallback));
  CHECK(comfy_ui_to_api(g_pool, sg_fallback_graph, info, &made, &error) && str(made.get("88:1").get("inputs").get("text").as_text()) == "inner text" &&
        made.get("88:2").get("inputs").get("width").as_int() == 1024 && made.get("88:2").get("inputs").get("height").as_int() == 512 &&
        str(made.get("88:3").get("inputs").get("source").as_text()) == "inner text" && made.get("88:4").get("inputs").get("source").as_int() == 1024);
  std::string sg_host = std::string(R"J({"nodes":[{"id":88,"type":"sg-input","inputs":[{"name":"text","type":"STRING","link":null,"widget":{"name":"text"}},{"name":"width","type":"INT","link":null,"widget":{"name":"width"}}],"widgets_values":["host text",768]}],"links":[],)J") +
                       sg_inputs;
  const Value sg_host_graph = parse_json(g_pool, view(sg_host));
  CHECK(comfy_ui_to_api(g_pool, sg_host_graph, info, &made, &error) && str(made.get("88:1").get("inputs").get("text").as_text()) == "host text" &&
        made.get("88:2").get("inputs").get("width").as_int() == 768 && str(made.get("88:3").get("inputs").get("source").as_text()) == "host text" &&
        made.get("88:4").get("inputs").get("source").as_int() == 768);
  // A subgraph output whose declared link id is missing is dropped, as the front-end does, so the outer input stays out of the prompt.
  const Value dangling_output = parse_json(g_pool, R"J({"nodes":[{"id":92,"type":"sg-dangling","outputs":[{"type":"VIDEO","links":[1]}]},{"id":75,"type":"SaveVideo","inputs":[{"name":"video","type":"VIDEO","link":1}],"widgets_values":["video/out"]}],"links":[[1,92,0,75,0,"VIDEO"]],"definitions":{"subgraphs":[{"id":"sg-dangling","inputs":[],"outputs":[{"name":"VIDEO","type":"VIDEO","linkIds":[265]}],"nodes":[{"id":97,"type":"LoadImage","widgets_values":["a.png"],"outputs":[{"type":"IMAGE","links":[]}]}],"links":[]}]}})J");
  CHECK(comfy_ui_to_api(g_pool, dangling_output, info, &made, &error) && made.get("75").defined() && !made.get("75").get("inputs").get("video").defined() &&
        str(made.get("75").get("inputs").get("filename_prefix").as_text()) == "video/out" && made.get("92:97").defined());
  // A link from a bypassed node with no matching input is left out when its target input is optional.
  const Value dropped = parse_json(g_pool, R"({"nodes":[)"
      R"({"id":1,"type":"LoadImage","widgets_values":["a.png"],"outputs":[{"type":"IMAGE"}]},)"
      R"({"id":2,"type":"LoadImage","mode":4,"widgets_values":["b.png"],"outputs":[{"type":"IMAGE"}]},)"
      R"({"id":3,"type":"Sink","inputs":[{"name":"image","type":"IMAGE","link":1},{"name":"extra","type":"IMAGE","link":2}]})"
      R"(],"links":[[1,1,0,3,0,"IMAGE"],[2,2,0,3,1,"IMAGE"]]})");
  CHECK(comfy_ui_to_api(g_pool, dropped, info, &made, &error) && made.get("3").get("inputs").get("image").is_array() && !made.get("3").get("inputs").get("extra").defined());
  // A damaged link and an API workflow.
  const Value broken = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"SaveImage","inputs":[{"name":"images","type":"IMAGE","link":99}],"widgets_values":["x"]}],"links":[]})");
  CHECK(!comfy_ui_to_api(g_pool, broken, info, &made, &error) && !error.view().empty());
  const Value already = parse_json(g_pool, R"({"5":{"class_type":"Echo","inputs":{"text":"x"}}})");
  CHECK(comfy_ui_to_api(g_pool, already, Value(), &made, &error) && str(made.get("5").get("class_type").as_text()) == "Echo");
  // Checking a workflow against the server: missing node types and missing model files are all named, known ones are not.
  const char* check_graph = R"({"nodes":[)"
      R"({"id":1,"type":"CheckpointLoaderSimple","widgets_values":["absent.safetensors"]},)"
      R"({"id":2,"type":"VAELoader","widgets_values":["gone-vae.safetensors"]},)"
      R"({"id":3,"type":"NoSuchNode","widgets_values":[]},)"
      R"({"id":4,"type":"MutedGhost","mode":2,"widgets_values":[]},)"
      R"({"id":5,"type":"BypassedGhost","mode":4,"widgets_values":[]},)"
      R"({"id":6,"type":"sg-uuid","inputs":[]},)"
      R"({"id":7,"type":"CheckpointLoaderSimple","widgets_values":["have.safetensors"]},)"
      R"({"id":8,"type":"OtherGhost","widgets_values":[]},)"
      R"({"id":9,"type":"NoSuchNode","widgets_values":[]}],"links":[],)"
      R"("definitions":{"subgraphs":[{"id":"sg-uuid","nodes":[{"id":1,"type":"DeepGhost","widgets_values":[]}],"links":[]}]}})";
  ComfyWorkflow checked(g_pool);
  CHECK(parse_comfy_workflow(g_pool, check_graph, &checked, &error));
  List<ComfyMissing> gap(g_pool);
  Value checked_prompt;
  CHECK(comfy_check_prompt(g_pool, checked, info, &checked_prompt, gap, &error) && checked_prompt.is_object());
  CHECK(gap.count() == 5);
  if (gap.count() == 5) {
    CHECK(gap[0].kind == ComfyMissingKind::NodeType && str(gap[0].node_type) == "NoSuchNode");
    CHECK(gap[1].kind == ComfyMissingKind::NodeType && str(gap[1].node_type) == "DeepGhost");
    CHECK(gap[2].kind == ComfyMissingKind::NodeType && str(gap[2].node_type) == "OtherGhost");
    CHECK(gap[3].kind == ComfyMissingKind::ModelFile && str(gap[3].folder) == "checkpoints" && str(gap[3].name) == "absent.safetensors" &&
          str(gap[3].node_type) == "CheckpointLoaderSimple");
    CHECK(gap[4].kind == ComfyMissingKind::ModelFile && str(gap[4].folder) == "vae" && str(gap[4].name) == "gone-vae.safetensors");
  }
  // The prompt leaves the nodes the server does not have out; a model the server offers is not missing.
  CHECK(checked_prompt.get("1").defined() && checked_prompt.get("2").defined() && checked_prompt.get("7").defined() && !checked_prompt.get("3").defined() &&
        !checked_prompt.get("4").defined() && !checked_prompt.get("5").defined() && !checked_prompt.get("8").defined() && !checked_prompt.get("9").defined());
  // An API prompt is checked the same way; a combo that is not a model file list is not reported.
  ComfyWorkflow check_api_w(g_pool);
  CHECK(parse_comfy_workflow(g_pool, R"({"prompt":{"1":{"class_type":"CheckpointLoaderSimple","inputs":{"ckpt_name":"absent.safetensors"}},"2":{"class_type":"GhostNode","inputs":{}}}})",
                             &check_api_w, &error));
  CHECK(comfy_check_prompt(g_pool, check_api_w, info, &checked_prompt, gap, &error) && gap.count() == 2 &&
        str(gap[0].node_type) == "GhostNode" && gap[1].kind == ComfyMissingKind::ModelFile && str(gap[1].folder) == "checkpoints" &&
        str(gap[1].name) == "absent.safetensors");
  ComfyWorkflow check_api2(g_pool);
  const std::string check_api_text = R"({"1":{"class_type":"CheckpointLoaderSimple","inputs":{"ckpt_name":"absent.safetensors"}},)"
      R"("2":{"class_type":"VAELoader","inputs":{"vae_name":"gone-vae.safetensors"}},)"
      R"("3":{"class_type":"KSampler","inputs":{"sampler_name":"not-a-model"}},)"
      R"("4":{"class_type":"CheckpointLoaderSimple","inputs":{"ckpt_name":"have.safetensors"}}})";
  CHECK(parse_comfy_workflow(g_pool, view(check_api_text), &check_api2, &error));
  CHECK(comfy_check_prompt(g_pool, check_api2, info, &checked_prompt, gap, &error) && gap.count() == 2 &&
        str(gap[0].folder) == "checkpoints" && str(gap[0].name) == "absent.safetensors" && str(gap[1].folder) == "vae" &&
        str(gap[1].name) == "gone-vae.safetensors");
}

// --- The prettended network and server ---------------------------------------

struct FakeNet final : IModelNetwork {
  std::map<std::string, std::string> gets, downloads;
  std::map<std::string, std::pair<uint32_t, std::string>> posts;
  std::vector<std::string> post_bodies, asked;
  bool offline = false;
  bool fetch(StringView url, StringView, uint64_t max_bytes, String* body, uint32_t* status) override {
    const std::string key = str(url);
    asked.push_back(key);
    if (offline) return *status = 0, false;
    const auto it = gets.find(key);
    *status = it == gets.end() ? 404 : 200;
    const std::string text = it == gets.end() ? "{}" : it->second;
    return text.size() <= max_bytes && body->assign(view(text));
  }
  bool post(StringView url, StringView, ConstByteView body, uint64_t, String* answer, uint32_t* status) override {
    const std::string key = str(url);
    asked.push_back("POST " + key);
    post_bodies.push_back(str(StringView(body)));
    if (offline) return *status = 0, false;
    const auto it = posts.find(key);
    *status = it == posts.end() ? 404 : it->second.first;
    return answer->assign(view(it == posts.end() ? std::string("{}") : it->second.second));
  }
  bool download(StringView url, uint64_t offset, uint64_t* start, Sink sink, void* context, const bool*) override {
    const std::string key = str(url);
    asked.push_back(key);
    *start = 0;
    if (offline) return false;
    const auto it = downloads.find(key);
    if (it == downloads.end() || offset != 0) return false;
    const std::string& data = it->second;
    return data.empty() || sink(context, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
  }
  StringView last_error() const override { return "the pretended network is down"; }
};

static std::string sha256_hex(const std::string& bytes) {
  crypto::Hasher hasher(crypto::HashKind::Sha256);
  hasher.update(ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
  uint8_t digest[32] = {};
  hasher.finish(digest);
  constexpr const char* kHex = "0123456789abcdef";
  std::string out;
  for (uint32_t i = 0; i < 32; ++i) {
    out += kHex[(digest[i] >> 4) & 15];
    out += kHex[digest[i] & 15];
  }
  return out;
}

static void test_tools() {
  filesystem::RamFileSystem fs(g_pool);
  for (const char* folder : {"/Desktop", "/Desktop/Documents", "/Desktop/Pictures", "/Linux", "/Linux/opt", "/AppStore"}) CHECK(fs.create_directory(folder) == Status::Ok);
  put(fs, "/Desktop/Pictures/in.png", "PICTUREBYTES");
  put(fs, "/AppStore/private.txt", "secret");
  FakeNet net;
  const std::string index =
      R"([{"category":"image","title":"Image","templates":[{"name":"image_z_image_turbo","title":"Z-Image Turbo","description":"Fast image generation","mediaType":"image","models":["clip.safetensors"],"tags":["image"]}]}])";
  const std::string model_info =
      R"({"LoadImage":{"input":{"required":{"image":[["a.png","b.png"]]}},"input_order":{"required":["image"]}},)"
      R"("CLIPTextEncode":{"input":{"required":{"text":["STRING",{"multiline":true}]}},"input_order":{"required":["text"]}},)"
      R"("SaveImage":{"input":{"required":{"images":["IMAGE"],"filename_prefix":["STRING",{"default":"ComfyUI"}]}},"input_order":{"required":["images","filename_prefix"]}},)"
      R"("CheckpointLoaderSimple":{"input":{"required":{"ckpt_name":[["dream.safetensors"]]}},"input_order":{"required":["ckpt_name"]}},)"
      R"("LoadImageMask":{"input":{"required":{"image":[["a.png"]],"channel":[["alpha","red"]]}},"input_order":{"required":["image","channel"]}},)"
      R"("LoadVideo":{"input":{"required":{"file":[["clip.mp4"]]}},"input_order":{"required":["file"]}},)"
      R"("VHS_LoadVideo":{"input":{"required":{"video":[["clip.mp4"]]}},"input_order":{"required":["video"]}},)"
      R"("LoadAudio":{"input":{"required":{"audio":[["already.mp3"]]}},"input_order":{"required":["audio"]}}})";
  const std::string server = "http://127.0.0.1:8188";
  net.gets[kComfyUITemplatesIndexUrl] = index;
  net.gets[std::string(kComfyUITemplatesUrl) + "image_z_image_turbo.json"] = kWorkflow;
  net.gets[server + "/object_info"] = model_info;
  net.gets[server + "/history/job-1"] =
      R"({"job-1":{"outputs":{"3":{"images":[{"filename":"out.png","subfolder":"","type":"output"}]}},"status":{"status_str":"success","completed":true,"messages":[]}}})";
  net.gets[server + "/view?filename=out.png&subfolder=&type=output"] = "PNGDATA";
  net.posts[server + "/upload/image"] = {200, R"({"name":"in.png","subfolder":"","type":"input"})"};
  net.posts[server + "/prompt"] = {200, R"({"prompt_id":"job-1","number":1,"node_errors":{}})"};
  net.downloads["https://example.com/models/vae.safetensors"] = "MODELDATA";

  ToolHost host;
  host.files = &fs, host.network = &net;
  ToolBox box(g_pool, host);
  ToolChoice choice;
  choice.comfyui = true;
  const Value offered = box.definitions(choice);
  bool names[5] = {};
  for (uint64_t i = 0; i < offered.size(); ++i) {
    const StringView n = offered.at(i).get("function").get("name").as_text();
    names[0] |= n == "list_comfyui_workflows", names[1] |= n == "open_comfyui_workflow", names[2] |= n == "download_comfyui_workflow";
    names[3] |= n == "download_comfyui_model", names[4] |= n == "run_comfyui_workflow";
  }
  for (const bool there : names) CHECK(there);
  bool absent = true;
  const Value off = box.definitions(ToolChoice{true, true, true, false});
  for (uint64_t i = 0; i < off.size(); ++i) absent &= !off.at(i).get("function").get("name").as_text().starts_with("list_comfyui");
  CHECK(absent);

  // What the user is asked.
  String q(g_pool);
  const auto ask = [&](const ToolChoice& c, const char* name, const char* args) {
    String question(g_pool);
    return box.check(c, name, parse_json(g_pool, args), &question);
  };
  using Ask = ToolBox::Ask;
  CHECK(ask(choice, "list_comfyui_workflows", "{}") == Ask::No);
  CHECK(ask(ToolChoice{true, true, true, false}, "list_comfyui_workflows", "{}") == Ask::Refused);
  CHECK(ask(choice, "download_comfyui_workflow", R"({"name":"image_z_image_turbo"})") == Ask::Yes);
  CHECK(ask(choice, "download_comfyui_workflow", R"({"name":"../evil"})") == Ask::Refused);
  CHECK(ask(choice, "download_comfyui_model", R"({"name":"vae.safetensors","directory":"vae","url":"https://example.com/models/vae.safetensors"})") == Ask::Yes);
  CHECK(ask(choice, "download_comfyui_model", R"({"name":"vae.safetensors","directory":"../../etc","url":"https://example.com/x"})") == Ask::Refused);
  CHECK(ask(choice, "download_comfyui_model", R"({"name":"vae.safetensors","directory":"vae","url":"file:///etc/passwd"})") == Ask::Refused);
  CHECK(ask(choice, "download_comfyui_model", R"({"name":"../x","directory":"vae","url":"https://example.com/x"})") == Ask::Refused);
  CHECK(ask(choice, "open_comfyui_workflow", R"({"path":"/Desktop/nope.json"})") == Ask::Refused);
  CHECK(ask(choice, "run_comfyui_workflow", R"({"path":"/AppStore/private.txt"})") == Ask::Yes);
  CHECK(ask(choice, "run_comfyui_workflow", R"({"path":"/AppStore/nothere.txt"})") == Ask::Refused);

  const auto run = [&](const char* name, const char* args, bool works = true) {
    String r(g_pool);
    CHECK(box.run(name, parse_json(g_pool, args), nullptr, &r) == works && !r.empty());
    return str(r);
  };
  const std::string listed = run("list_comfyui_workflows", R"({"query":"z-image"})");
  CHECK(listed.find("image_z_image_turbo") != std::string::npos && listed.find("Z-Image Turbo") != std::string::npos && listed.find("workflows in the repository") != std::string::npos);
  CHECK(run("list_comfyui_workflows", R"({"query":"nothingatall"})").find("No ComfyUI workflow") != std::string::npos);

  // Downloading a template saves it where open_comfyui_workflow finds it.
  const std::string downloaded = run("download_comfyui_workflow", R"({"name":"image_z_image_turbo"})");
  CHECK(downloaded.find("/Desktop/Documents/ComfyUI/image_z_image_turbo.json") != std::string::npos && downloaded.find("text_encoders/clip.safetensors") != std::string::npos);
  CHECK(exists(fs, "/Desktop/Documents/ComfyUI/image_z_image_turbo.json") && get(fs, "/Desktop/Documents/ComfyUI/image_z_image_turbo.json") == kWorkflow);
  const std::string opened = run("open_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})");
  CHECK(opened.find("UI workflow") != std::string::npos && opened.find("a cat") != std::string::npos && opened.find("text_encoders/clip.safetensors") != std::string::npos &&
        opened.find("downloadable") != std::string::npos);
  CHECK(run("open_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})") == opened);
  run("download_comfyui_workflow", R"({"name":"missing_template"})", false);
  run("open_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json/../x"})", false);
  run("open_comfyui_workflow", R"({"path":"/AppStore/private.txt"})", false);
  CHECK(exists(fs, "/AppStore/private.txt"));

  // Downloading a model: where it goes, its checksum, and the failures.
  const std::string model = run("download_comfyui_model", R"({"name":"vae.safetensors","directory":"vae","url":"https://example.com/models/vae.safetensors"})");
  CHECK(model.find("/Linux/opt/ComfyUI/models/vae/vae.safetensors") != std::string::npos && exists(fs, "/Linux/opt/ComfyUI/models/vae/vae.safetensors") &&
        get(fs, "/Linux/opt/ComfyUI/models/vae/vae.safetensors") == "MODELDATA");
  for (const char* path : {"/Linux/opt/ComfyUI/models", "/Linux/opt/ComfyUI/models/vae"}) CHECK(exists(fs, path));
  const std::string good_sha = sha256_hex("MODELDATA");
  const std::string with_sha = R"({"name":"sub/big.safetensors","directory":"diffusion_models","url":"https://example.com/models/vae.safetensors","sha256":")" + good_sha + R"("})";
  CHECK(run("download_comfyui_model", with_sha.c_str()).find("sub/big.safetensors") != std::string::npos && get(fs, "/Linux/opt/ComfyUI/models/diffusion_models/sub/big.safetensors") == "MODELDATA");
  const std::string bad_sha = R"({"name":"bad.safetensors","directory":"vae","url":"https://example.com/models/vae.safetensors","sha256":"0000000000000000000000000000000000000000000000000000000000000000"})";
  CHECK(run("download_comfyui_model", bad_sha.c_str(), false).find("SHA-256") != std::string::npos && !exists(fs, "/Linux/opt/ComfyUI/models/vae/bad.safetensors") &&
        !exists(fs, "/Linux/opt/ComfyUI/models/vae/bad.safetensors.part"));
  run("download_comfyui_model", R"({"name":"vae.safetensors","directory":"vae","url":"https://example.com/none.safetensors"})", false);
  CHECK(!exists(fs, "/Linux/opt/ComfyUI/models/vae/vae.safetensors.part"));

  // Running the downloaded workflow: conversion, picture upload, /prompt, /history and /view.
  net.post_bodies.clear();
  const std::string ran = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})");
  CHECK(ran.find("/Desktop/Pictures/out.png") != std::string::npos && get(fs, "/Desktop/Pictures/out.png") == "PNGDATA");
  CHECK(net.post_bodies.size() == 2 && net.post_bodies[0].find("filename=\"in.png\"") != std::string::npos && net.post_bodies[0].find("PICTUREBYTES") != std::string::npos &&
        net.post_bodies[1].find("\"prompt\"") != std::string::npos && net.post_bodies[1].find("\"in.png\"") != std::string::npos &&
        net.post_bodies[1].find("\"a cat\"") != std::string::npos && net.post_bodies[1].find("clients") == std::string::npos);
  // The same output again gets another name; a second run finishes too.
  const std::string ran2 = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})");
  CHECK(ran2.find("/Desktop/Pictures/out-1.png") != std::string::npos && exists(fs, "/Desktop/Pictures/out-1.png") && get(fs, "/Desktop/Pictures/out-1.png") == "PNGDATA");

  // A workflow the server cannot run stops before upload and queueing, with the missing node types and model files named.
  put(fs, "/Desktop/Documents/missing_model.json",
      R"({"nodes":[{"id":1,"type":"LoadImage","widgets_values":["in.png"]},)"
      R"({"id":2,"type":"CheckpointLoaderSimple","widgets_values":["absent.safetensors"]},)"
      R"({"id":3,"type":"SaveImage","inputs":[{"name":"images","type":"IMAGE","link":1}],"widgets_values":["x"]}],)"
      R"("links":[[1,1,0,3,0,"IMAGE"]]})");
  net.post_bodies.clear();
  const std::string no_model = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/missing_model.json"})", false);
  CHECK(no_model.find("Missing model files: checkpoints/absent.safetensors (CheckpointLoaderSimple).") != std::string::npos &&
        no_model.find("Missing node types") == std::string::npos && net.post_bodies.empty());
  put(fs, "/Desktop/Documents/missing_all.json",
      R"({"nodes":[{"id":1,"type":"NoSuchNode","widgets_values":[]},)"
      R"({"id":2,"type":"GhostNode","widgets_values":[]},)"
      R"({"id":3,"type":"CheckpointLoaderSimple","widgets_values":["absent.safetensors"]}],"links":[]})");
  const std::string no_all = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/missing_all.json"})", false);
  CHECK(no_all.find("Missing node types: NoSuchNode, GhostNode.") != std::string::npos &&
        no_all.find("Missing model files: checkpoints/absent.safetensors (CheckpointLoaderSimple).") != std::string::npos && net.post_bodies.empty());
  put(fs, "/Desktop/Documents/have_model.json",
      R"({"1":{"class_type":"CheckpointLoaderSimple","inputs":{"ckpt_name":"dream.safetensors"}},)"
      R"("2":{"class_type":"SaveImage","inputs":{"images":["1",0],"filename_prefix":"m"}}})");
  CHECK(run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/have_model.json"})").find("ComfyUI ran the workflow") != std::string::npos);
  // Pictures, videos and sounds that are neither on this computer nor listed by the server are reported by name before queueing.
  put(fs, "/Desktop/Documents/missing_input.json",
      R"({"1":{"class_type":"LoadImage","inputs":{"image":"missing.png"}},)"
      R"("2":{"class_type":"LoadVideo","inputs":{"file":"missing.mp4"}},)"
      R"("3":{"class_type":"LoadAudio","inputs":{"audio":"missing.wav"}},)"
      R"("4":{"class_type":"SaveImage","inputs":{"images":["1",0],"filename_prefix":"m"}}})");
  net.post_bodies.clear();
  const std::string no_input = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/missing_input.json"})", false);
  CHECK(no_input.find("Missing input files: missing.png (LoadImage), missing.mp4 (LoadVideo), missing.wav (LoadAudio).") != std::string::npos &&
        net.post_bodies.empty());
  put(fs, "/Desktop/Documents/missing_both.json",
      R"({"1":{"class_type":"CheckpointLoaderSimple","inputs":{"ckpt_name":"absent.safetensors"}},)"
      R"("2":{"class_type":"LoadImage","inputs":{"image":"nope.png"}},)"
      R"("3":{"class_type":"SaveImage","inputs":{"images":["2",0],"filename_prefix":"m"}}})");
  const std::string no_both = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/missing_both.json"})", false);
  CHECK(no_both.find("Missing model files: checkpoints/absent.safetensors (CheckpointLoaderSimple).\nMissing input files: nope.png (LoadImage).") != std::string::npos &&
        net.post_bodies.empty());
  // A file the server lists for the loader input is used as it is, with no upload.
  put(fs, "/Desktop/Documents/server_input.json",
      R"({"1":{"class_type":"LoadImage","inputs":{"image":"b.png"}},)"
      R"("2":{"class_type":"SaveImage","inputs":{"images":["1",0],"filename_prefix":"m"}}})");
  net.post_bodies.clear();
  CHECK(run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/server_input.json"})").find("ComfyUI ran the workflow") != std::string::npos);
  CHECK(net.post_bodies.size() == 1 && net.post_bodies[0].find("\"b.png\"") != std::string::npos);

  // Results with other output key names (a_images, b_images), sounds and videos; previews of inputs are not results.
  net.gets[server + "/history/job-3"] = R"({"job-3":{"outputs":{"3":{"a_images":[{"filename":"side-a.png","subfolder":"","type":"temp"}],"b_images":[{"filename":"side-b.png","subfolder":"","type":"temp"}],"input_images":[{"filename":"went-in.png","subfolder":"","type":"temp"}],"histogram":[1,2,3]},"4":{"audio":[{"filename":"tone.wav","subfolder":"","type":"output"}],"video":[{"filename":"clip.mp4","subfolder":"","type":"output"}]}},"status":{"status_str":"success","completed":true,"messages":[]}}})";
  for (const char* u : {"side-a.png", "side-b.png", "went-in.png", "tone.wav", "clip.mp4"}) {
    std::string query = "filename=";
    query += u;
    query += "&subfolder=&type=";
    query += (std::string(u).find("side-") == 0 || std::string(u) == "went-in.png") ? "temp" : "output";
    net.gets[server + "/view?" + query] = std::string("DATA-") + u;
  }
  net.posts[server + "/prompt"] = {200, R"({"prompt_id":"job-3","number":3,"node_errors":{}})"};
  const std::string many = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})");
  CHECK(many.find("/Desktop/Pictures/side-a.png") != std::string::npos && many.find("/Desktop/Pictures/side-b.png") != std::string::npos &&
        many.find("/Desktop/Audio/tone.wav") != std::string::npos && many.find("/Desktop/Video/clip.mp4") != std::string::npos && many.find("went-in.png") == std::string::npos);
  CHECK(get(fs, "/Desktop/Pictures/side-a.png") == "DATA-side-a.png" && get(fs, "/Desktop/Audio/tone.wav") == "DATA-tone.wav" && get(fs, "/Desktop/Video/clip.mp4") == "DATA-clip.mp4" &&
        !exists(fs, "/Desktop/Pictures/went-in.png"));
  // A server that refuses the prompt says why; a failed job says why.
  net.posts[server + "/prompt"] = {400, R"({"error":{"type":"prompt_outputs_failed_validation","message":"Prompt outputs failed validation"},"node_errors":{"3":{"errors":[{"message":"Value not in list","details":"ckpt_name"}]}}})"};
  const std::string refused = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})", false);
  CHECK(refused.find("Prompt outputs failed validation") != std::string::npos && refused.find("Value not in list") != std::string::npos);
  net.gets[server + "/history/job-2"] = R"({"job-2":{"outputs":{},"status":{"status_str":"error","completed":true,"messages":[["execution_error",{"node_type":"KSampler","exception_message":"out of memory"}]]}}})";
  net.posts[server + "/prompt"] = {200, R"({"prompt_id":"job-2","number":2,"node_errors":{}})"};
  const std::string failed_job = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})", false);
  CHECK(failed_job.find("out of memory") != std::string::npos);

  // Pictures, videos and sounds that loaders name are uploaded from /Desktop or ComfyUI's input folder, by full path or by a name.
  for (const char* folder : {"/Desktop/Video", "/Desktop/Audio", "/Linux/opt/ComfyUI", "/Linux/opt/ComfyUI/input"})
    CHECK(exists(fs, folder) || fs.create_directory(folder) == Status::Ok);
  put(fs, "/Desktop/Pictures/clip.png", "PNG-CLIP");
  put(fs, "/Desktop/Pictures/direct.png", "PNG-DIRECT");
  put(fs, "/Desktop/Pictures/mask.png", "PNG-MASK");
  put(fs, "/Desktop/Video/clip.mp4", "MP4-CLIP");
  put(fs, "/Linux/opt/ComfyUI/input/server.mp4", "MP4-SERVER");
  put(fs, "/Desktop/Audio/voice.wav", "WAV-VOICE");
  const char* media_workflow =
      R"({"1":{"class_type":"LoadImage","inputs":{"image":"clip.png"}},)"
      R"("2":{"class_type":"LoadImage","inputs":{"image":"/Desktop/Pictures/direct.png"}},)"
      R"("3":{"class_type":"LoadImageMask","inputs":{"image":"mask.png","channel":"alpha"}},)"
      R"("4":{"class_type":"LoadVideo","inputs":{"file":"/Desktop/Video/clip.mp4"}},)"
      R"("5":{"class_type":"VHS_LoadVideo","inputs":{"video":"server.mp4"}},)"
      R"("6":{"class_type":"LoadAudio","inputs":{"audio":"voice.wav"}},)"
      R"("7":{"class_type":"LoadAudio","inputs":{"audio":"already.mp3"}},)"
      R"("8":{"class_type":"SaveImage","inputs":{"images":["1",0],"filename_prefix":"media"}}})";
  put(fs, "/Desktop/Documents/media.json", media_workflow);
  net.posts[server + "/upload/image"] = {200, R"({"name":"uploaded.bin","subfolder":"picked","type":"input"})"};
  net.posts[server + "/prompt"] = {200, R"({"prompt_id":"job-1","number":1,"node_errors":{}})"};
  net.post_bodies.clear();
  const std::string media_ran = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/media.json"})");
  CHECK(media_ran.find("ComfyUI ran the workflow") != std::string::npos);
  CHECK(net.post_bodies.size() == 7);
  const auto posted = [&](const std::string& text) {
    for (const std::string& body : net.post_bodies) if (body.find(text) != std::string::npos) return true;
    return false;
  };
  CHECK(posted("filename=\"clip.png\"") && posted("PNG-CLIP"));
  CHECK(posted("filename=\"direct.png\"") && posted("PNG-DIRECT"));
  CHECK(posted("filename=\"mask.png\"") && posted("PNG-MASK"));
  CHECK(posted("filename=\"clip.mp4\"") && posted("MP4-CLIP") && posted("Content-Type: video/mp4"));
  CHECK(posted("filename=\"server.mp4\"") && posted("MP4-SERVER"));
  CHECK(posted("filename=\"voice.wav\"") && posted("WAV-VOICE") && posted("Content-Type: audio/wav"));
  CHECK(net.post_bodies.size() == 7 && net.post_bodies[6].find("\"prompt\"") != std::string::npos);
  const std::string& media_prompt = net.post_bodies[6];
  CHECK(media_prompt.find("\"image\":\"picked/uploaded.bin\"") != std::string::npos && media_prompt.find("\"file\":\"picked/uploaded.bin\"") != std::string::npos &&
        media_prompt.find("\"video\":\"picked/uploaded.bin\"") != std::string::npos && media_prompt.find("\"audio\":\"picked/uploaded.bin\"") != std::string::npos &&
        media_prompt.find("\"already.mp3\"") != std::string::npos);
  // An input file outside /Desktop and ComfyUI's input folder is not read or sent.
  put(fs, "/AppStore/secret.png", "SECRET");
  put(fs, "/Desktop/Documents/secret.json", R"({"1":{"class_type":"LoadImage","inputs":{"image":"/AppStore/secret.png"}}})");
  net.post_bodies.clear();
  const std::string outside = run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/secret.json"})", false);
  CHECK(outside.find("outside your files and ComfyUI's input folder") != std::string::npos && net.post_bodies.empty());
  // Cancelling stops the job on the server: removed from the queue, then interrupted if it runs.
  net.posts[server + "/prompt"] = {200, R"({"prompt_id":"job-1","number":1,"node_errors":{}})"};
  net.posts[server + "/queue"] = {200, "{}"};
  net.posts[server + "/interrupt"] = {200, "{}"};
  net.post_bodies.clear();
  net.asked.clear();
  bool cancel = true;
  String stopped(g_pool);
  CHECK(!box.run("run_comfyui_workflow", parse_json(g_pool, R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})"), &cancel, &stopped));
  CHECK(str(stopped).find("Stopped waiting for ComfyUI to run the workflow") != std::string::npos && str(stopped).find("ComfyUI was asked to stop the job") != std::string::npos);
  const auto asked_at = [&](const std::string& where) {
    for (size_t i = 0; i < net.asked.size(); ++i) if (net.asked[i] == where) return static_cast<int>(i);
    return -1;
  };
  const int prompt_at = asked_at("POST " + server + "/prompt"), queue_at = asked_at("POST " + server + "/queue"),
            interrupt_at = asked_at("POST " + server + "/interrupt");
  CHECK(prompt_at >= 0 && queue_at == prompt_at + 1 && interrupt_at == queue_at + 1);
  const auto body_with = [&](const std::string& text) {
    for (const std::string& body : net.post_bodies) if (body.find(text) != std::string::npos) return true;
    return false;
  };
  CHECK(body_with(R"("delete":["job-1"])") && body_with(R"("prompt_id":"job-1")"));
  // A server that refuses the cancel says so.
  net.posts[server + "/interrupt"] = {500, R"({"error":{"message":"cannot stop"}})"};
  CHECK(!box.run("run_comfyui_workflow", parse_json(g_pool, R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})"), &cancel, &stopped));
  CHECK(str(stopped).find("could not be stopped on the server") != std::string::npos && str(stopped).find("cannot stop") != std::string::npos);
  net.posts[server + "/interrupt"] = {200, "{}"};
  // No server at all.
  net.offline = true;
  CHECK(run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/ComfyUI/image_z_image_turbo.json"})", false).find("Is ComfyUI running?") != std::string::npos);
  CHECK(run("list_comfyui_workflows", "{}", false).find("Could not fetch") != std::string::npos);
  CHECK(run("download_comfyui_model", R"({"name":"vae.safetensors","directory":"vae","url":"https://example.com/models/vae.safetensors"})", false).find("Could not download") != std::string::npos);
  net.offline = false;
  // A file that is not a workflow.
  put(fs, "/Desktop/Documents/bad.json", "{not json");
  CHECK(run("open_comfyui_workflow", R"({"path":"/Desktop/Documents/bad.json"})", false).find("Could not open") != std::string::npos);
  run("run_comfyui_workflow", R"({"path":"/Desktop/Documents/bad.json"})", false);
}

// --- The service behind the ComfyUI page -------------------------------------

static void test_service() {
  filesystem::RamFileSystem fs(g_pool);
  for (const char* folder : {"/Desktop", "/Desktop/Documents", "/Desktop/Documents/ComfyUI", "/Desktop/Pictures", "/AppStore"}) CHECK(fs.create_directory(folder) == Status::Ok);
  const char* work = R"({"nodes":[{"id":1,"type":"LoadImage","widgets_values":["in.png"],"outputs":[{"type":"IMAGE"}]},{"id":2,"type":"SaveImage","inputs":[{"name":"images","type":"IMAGE","link":1}],"widgets_values":["x"]}],"links":[[1,1,0,2,0,"IMAGE"]]})";
  put(fs, "/Desktop/Documents/ComfyUI/good.json", work);
  put(fs, "/Desktop/Documents/ComfyUI/bad.json", "{not json");
  put(fs, "/Desktop/Documents/ComfyUI/notes.txt", "ignored");
  put(fs, "/AppStore/private.json", work);

  FakeNet net;
  const std::string server = "http://127.0.0.1:8188";
  net.gets[kComfyUITemplatesIndexUrl] =
      R"([{"category":"image","title":"Image","templates":[{"name":"image_demo","title":"Demo Image","description":"Makes a picture","mediaType":"image","models":["clip.safetensors"],"tags":["demo"]}]}])";
  net.gets[std::string(kComfyUITemplatesUrl) + "image_demo.json"] = work;
  net.gets[server + "/object_info"] =
      R"({"LoadImage":{"input":{"required":{"image":[["in.png"]]}},"input_order":{"required":["image"]}},)"
      R"("SaveImage":{"input":{"required":{"images":["IMAGE"],"filename_prefix":["STRING",{"default":"ComfyUI"}]}},"input_order":{"required":["images","filename_prefix"]}},)"
      R"("CLIPTextEncode":{"input":{"required":{"text":["STRING",{"multiline":true}]}},"input_order":{"required":["text"]}}})";
  net.gets[server + "/history/job-1"] =
      R"({"job-1":{"outputs":{"2":{"images":[{"filename":"out.png","subfolder":"","type":"output"}]}},"status":{"status_str":"success","completed":true,"messages":[]}}})";
  net.gets[server + "/view?filename=out.png&subfolder=&type=output"] = "PNGDATA";
  net.posts[server + "/prompt"] = {200, R"({"prompt_id":"job-1","number":1,"node_errors":{}})"};
  net.posts[server + "/queue"] = {200, "{}"};
  net.posts[server + "/interrupt"] = {200, "{}"};

  ComfyUIHost host;
  host.files = &fs, host.network = &net;
  uint32_t changes = 0;
  host.changed = [](void* c) { ++*static_cast<uint32_t*>(c); };
  host.context = &changes;
  ComfyUIService service(g_pool, host);
  service.start();
  ComfyUIServiceStatus st(g_pool);
  CHECK(service.status(&st) && st.job == ComfyUIJob::None && st.workflows_serial == 1 && !st.templates_loaded && !st.failed);
  bool good = false, bad = false, sorted = true;
  std::string previous;
  service.with_workflows([&](ArrayView<const ComfyUILocalWorkflow> list) {
    CHECK(list.size() == 2);      // (notes.txt is not a workflow)
    for (const ComfyUILocalWorkflow& w : list) {
      const std::string name = str(w.name.view());
      sorted &= previous.empty() || previous <= name;
      previous = name;
      if (w.name == "good") {
        good = w.valid() && str(w.details.view()).find("ComfyUI workflow") != std::string::npos && str(w.details.view()).find("in.png") == std::string::npos &&
               str(w.brief.view()).find("UI workflow") != std::string::npos && str(w.brief.view()).find("2 node types") != std::string::npos;
      }
      if (w.name == "bad") bad = !w.valid() && str(w.problem.view()).find("not a workflow") != std::string::npos && str(w.brief.view()) == "Not a workflow";
    }
  });
  CHECK(good && bad && sorted);

  // The list of templates comes from the network; without it the reason is kept; with it the templates can be searched.
  net.offline = true;
  CHECK(service.load_templates() && service.status(&st) && st.job == ComfyUIJob::None && st.failed && !st.templates_loaded && str(st.result.view()).find("Could not fetch") != std::string::npos);
  CHECK(changes > 0);
  net.offline = false;
  const uint32_t before_serial = st.status_serial;
  CHECK(service.load_templates() && service.status(&st) && st.templates_loaded && !st.failed && st.status_serial > before_serial && str(st.result.view()).find("Loaded 1") != std::string::npos);
  List<const ComfyTemplate*> found(g_pool);
  CHECK(service.search_templates("demo", 10, &found) && found.count() == 1 && str(found[0]->name) == "image_demo");
  CHECK(service.search_templates("nothing", 10, &found) && found.count() == 0);

  // A template is downloaded into the folder of workflows and appears in the list.
  CHECK(!service.download_template("../evil"));
  CHECK(service.download_template("image_demo") && service.status(&st) && st.job == ComfyUIJob::None && !st.failed && str(st.result.view()).find("Downloaded the ComfyUI workflow") != std::string::npos &&
        exists(fs, "/Desktop/Documents/ComfyUI/image_demo.json"));
  uint64_t count = 0;
  service.with_workflows([&](ArrayView<const ComfyUILocalWorkflow> list) { count = list.size(); });
  CHECK(count == 3 && st.workflows_serial > 1);

  // Running a workflow here: only files under /Desktop, and only a workflow file.
  CHECK(!service.run_workflow("/AppStore/private.json"));
  CHECK(!service.run_workflow("/Desktop/Documents/ComfyUI/nope.json"));
  CHECK(!service.run_workflow("/Desktop/Documents/ComfyUI"));
  CHECK(service.run_workflow("/Desktop/Documents/ComfyUI/good.json") && service.status(&st) && st.job == ComfyUIJob::None && !st.failed &&
        str(st.result.view()).find("ComfyUI ran the workflow") != std::string::npos && exists(fs, "/Desktop/Pictures/out.png") && get(fs, "/Desktop/Pictures/out.png") == "PNGDATA");
  // A workflow that cannot be read or run says why.
  CHECK(service.run_workflow("/Desktop/Documents/ComfyUI/bad.json") && service.status(&st) && st.failed && str(st.result.view()).find("Could not open the ComfyUI workflow") != std::string::npos);
  put(fs, "/Desktop/Documents/missing.json", R"({"nodes":[{"id":1,"type":"GhostNode","widgets_values":[]}],"links":[]})");
  CHECK(service.run_workflow("/Desktop/Documents/missing.json") && service.status(&st) && st.failed && str(st.result.view()).find("Missing node types: GhostNode") != std::string::npos);
  // Refresh reads the folder again.
  put(fs, "/Desktop/Documents/ComfyUI/another.json", work);
  const uint32_t workflows_before = st.workflows_serial;
  CHECK(service.refresh_workflows());
  CHECK(service.status(&st) && st.workflows_serial == workflows_before + 1);
  service.with_workflows([&](ArrayView<const ComfyUILocalWorkflow> list) { count = list.size(); });
  CHECK(count == 4);
  // Without a network, templates and downloads are refused and the reason is kept.
  net.offline = true;
  CHECK(service.run_workflow("/Desktop/Documents/ComfyUI/good.json") && service.status(&st) && st.failed && str(st.result.view()).find("Is ComfyUI running?") != std::string::npos);
  net.offline = false;
}

// --- Damaged workflows -------------------------------------------------------

static void test_damaged() {
  const Value info = parse_json(g_pool, kObjectInfo);
  const std::string base = kGraph;
  uint32_t seed = 12345;
  const auto next = [&]() {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
  };
  String error(g_pool);
  for (uint32_t round = 0; round < 400; ++round) {
    std::string text = base;
    if (round % 2 == 0) {
      text.resize(next() % (text.size() + 1));      // (cut short)
    } else {
      for (uint32_t n = 1 + next() % 4; n > 0; --n) text[next() % text.size()] = static_cast<char>(next() & 0x7f);      // (bytes changed)
    }
    ComfyWorkflow w(g_pool);
    if (!parse_comfy_workflow(g_pool, view(text), &w, &error)) continue;
    Value api;
    (void)comfy_ui_to_api(g_pool, w.document, info, &api, &error);
  }
  // Workflows whose links point nowhere, whose subgraphs loop, and with very deep nesting do not crash or hang.
  const Value looped = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"Reroute","inputs":[{"name":"","link":1}],"outputs":[{"type":"*"}]},{"id":2,"type":"Reroute","inputs":[{"name":"","link":2}],"outputs":[{"type":"*"}]},{"id":3,"type":"Echo","inputs":[{"name":"text","type":"STRING","link":3}]}],"links":[[1,2,0,1,0,"*"],[2,1,0,2,0,"*"],[3,1,0,3,0,"STRING"]]})");
  Value api;
  CHECK(!comfy_ui_to_api(g_pool, looped, info, &api, &error) && error.view().contains("link into the node"));
  const Value no_links = parse_json(g_pool, R"({"nodes":[{"id":1,"type":"SaveImage","inputs":[{"name":"images","type":"IMAGE","link":5}],"widgets_values":["x"]}],"links":[[1,9,0,1,0,"STRING"]]})");
  CHECK(!comfy_ui_to_api(g_pool, no_links, info, &api, &error));
  const Value empty = parse_json(g_pool, R"({"nodes":[],"links":[]})");
  CHECK(!comfy_ui_to_api(g_pool, empty, info, &api, &error));
  ComfyWorkflow odd(g_pool);
  (void)parse_comfy_workflow(g_pool, R"({"nodes":[{"id":1}],"links":[]})", &odd, &error);
}

// --- Editing values ---------------------------------------------------------

static void test_parameters() {
  String error(g_pool);
  List<ComfyParameter> parameters(g_pool);
  // A UI workflow: widget names come from the inputs' widget markers, the seed's control value is not a parameter, notes are left out,
  // and the nodes of a subgraph are listed with the subgraph's name.
  const char* ui =
      R"({"nodes":[)"
      R"({"id":3,"type":"KSampler","title":"Sampler","inputs":[{"name":"model","type":"MODEL","link":1},)"
      R"({"name":"seed","type":"INT","widget":{"name":"seed"}},{"name":"steps","type":"INT","widget":{"name":"steps"}},)"
      R"({"name":"cfg","type":"FLOAT","widget":{"name":"cfg"}}],)"
      R"("widgets_values":[0,"randomize",8,1.5]},)"
      R"({"id":4,"type":"CLIPTextEncode","widgets_values":["a cat"]},)"
      R"({"id":5,"type":"Note","widgets_values":["a note"]}],)"
      R"("links":[],"definitions":{"subgraphs":[{"id":"sg-1","name":"Inner","nodes":[)"
      R"({"id":7,"type":"EmptyLatentImage","inputs":[{"name":"width","type":"INT","widget":{"name":"width"}}],"widgets_values":[512]}]}]}})";
  CHECK(comfy_list_parameters(g_pool, ui, &parameters, &error) && parameters.count() == 5);
  CHECK(str(parameters[0].node) == "Sampler (KSampler) #3" && str(parameters[0].name) == "seed" && str(parameters[0].value) == "0" &&
        parameters[0].kind == ComfyParameter::Kind::Integer && str(parameters[0].path) == "/nodes/0/widgets_values/0");
  CHECK(str(parameters[1].name) == "steps" && str(parameters[1].value) == "8" && str(parameters[1].path) == "/nodes/0/widgets_values/2");
  CHECK(str(parameters[2].name) == "cfg" && str(parameters[2].value) == "1.5" && parameters[2].kind == ComfyParameter::Kind::Number && str(parameters[2].path) == "/nodes/0/widgets_values/3");
  CHECK(str(parameters[3].node) == "CLIPTextEncode #4" && str(parameters[3].name) == "value 1" && str(parameters[3].value) == "a cat" &&
        parameters[3].kind == ComfyParameter::Kind::Text);
  CHECK(str(parameters[4].node) == "Inner / EmptyLatentImage #7" && str(parameters[4].name) == "width" && str(parameters[4].value) == "512" &&
        str(parameters[4].path) == "/definitions/subgraphs/0/nodes/0/widgets_values/0");
  // Saving changes only the values that were changed: the seed's control value, the note and the links stay.
  CHECK(parameters[0].value.assign("42") && parameters[1].value.assign("20") && parameters[2].value.assign("7.5") && parameters[3].value.assign("a dog") && parameters[4].value.assign("768"));
  String saved(g_pool);
  CHECK(comfy_save_parameters(g_pool, ui, parameters, &saved, &error));
  ComfyWorkflow workflow(g_pool);
  CHECK(parse_comfy_workflow(g_pool, saved.view(), &workflow, &error) && !workflow.api_format && workflow.prompts.count() == 1 && str(workflow.prompts[0]) == "a dog");
  const Value saved_json = parse_json(g_pool, saved.view());
  const Value& sampler = saved_json.get("nodes").at(0);
  CHECK(sampler.get("widgets_values").at(0).as_int() == 42 && sampler.get("widgets_values").at(1).as_text() == "randomize" &&
        sampler.get("widgets_values").at(2).as_int() == 20 && sampler.get("widgets_values").at(3).as_number() == 7.5);
  CHECK(saved_json.get("nodes").at(1).get("widgets_values").at(0).as_text() == "a dog" && saved_json.get("nodes").at(2).get("widgets_values").at(0).as_text() == "a note");
  CHECK(saved_json.get("links").is_array());
  CHECK(saved_json.get("definitions").get("subgraphs").at(0).get("nodes").at(0).get("widgets_values").at(0).as_int() == 768);
  // A value that does not fit its place is refused, with the parameter's name.
  CHECK(parameters[1].value.assign("many") && !comfy_save_parameters(g_pool, ui, parameters, &saved, &error) && error.view().contains("steps") && error.view().contains("whole number"));
  CHECK(parameters[1].value.assign("20") && parameters[2].value.assign("1.2.3") && !comfy_save_parameters(g_pool, ui, parameters, &saved, &error) && error.view().contains("number"));

  // An API prompt, on its own and wrapped in {"prompt": ...}: inputs with names, link lists left out, true/false kept as such.
  const char* api =
      R"({"3":{"class_type":"KSampler","inputs":{"seed":5,"cfg":7.5,"positive":["4",0],"enabled":true,"prompt":"a dog"}},)"
      R"("4":{"class_type":"CLIPTextEncode","inputs":{"text":"a cat"}}})";
  CHECK(comfy_list_parameters(g_pool, api, &parameters, &error) && parameters.count() == 5);
  CHECK(str(parameters[0].node) == "KSampler #3" && str(parameters[0].name) == "seed" && str(parameters[0].path) == "/3/inputs/seed");
  CHECK(str(parameters[2].name) == "enabled" && str(parameters[2].value) == "true" && parameters[2].kind == ComfyParameter::Kind::Bool &&
        str(parameters[3].name) == "prompt" && str(parameters[4].name) == "text" && str(parameters[4].path) == "/4/inputs/text");
  CHECK(parameters[0].value.assign("99") && parameters[1].value.assign("6.25") && parameters[2].value.assign("false") && parameters[3].value.assign("a fox") &&
        parameters[4].value.assign("a hound"));
  CHECK(comfy_save_parameters(g_pool, api, parameters, &saved, &error));
  const Value changed = parse_json(g_pool, saved.view());
  CHECK(changed.get("3").get("inputs").get("seed").as_int() == 99 && changed.get("3").get("inputs").get("cfg").as_number() == 6.25 &&
        !changed.get("3").get("inputs").get("enabled").as_bool(true) && changed.get("3").get("inputs").get("prompt").as_text() == "a fox" &&
        changed.get("4").get("inputs").get("text").as_text() == "a hound" && changed.get("3").get("inputs").get("positive").at(0).as_text() == "4");
  CHECK(parameters[2].value.assign("yes") && !comfy_save_parameters(g_pool, api, parameters, &saved, &error) && error.view().contains("true or false"));
  CHECK(parameters[2].value.assign("false"));
  std::string wrapped = std::string("{\"prompt\":") + api + "}";
  CHECK(comfy_list_parameters(g_pool, view(wrapped), &parameters, &error) && parameters.count() == 5 && str(parameters[0].path) == "/prompt/3/inputs/seed");
  CHECK(parameters[0].value.assign("7") && comfy_save_parameters(g_pool, view(wrapped), parameters, &saved, &error));
  const Value kept = parse_json(g_pool, saved.view());
  CHECK(kept.get("prompt").get("3").get("inputs").get("seed").as_int() == 7 && kept.get("prompt").get("4").get("inputs").get("text").as_text() == "a cat");
  // What is not a workflow has no parameters.
  CHECK(!comfy_list_parameters(g_pool, "not json", &parameters, &error) && !error.empty());
  CHECK(!comfy_list_parameters(g_pool, R"({"a":1})", &parameters, &error) && !comfy_list_parameters(g_pool, "[]", &parameters, &error));
}

static void test_diagram() {
  String error(g_pool);
  ComfyDiagram d(g_pool);
  const char* ui =
      R"({"groups":[{"title":"Sampling","bounding":[-20,-10,520,220],"color":"#3f789e"}],)"
      R"("nodes":[)"
      R"({"id":1,"type":"CheckpointLoader","title":"Model","pos":[10,20],"size":[180,90],"widgets_values":["dream.safetensors"]},)"
      R"({"id":2,"type":"KSampler","pos":[300,40],"size":[260,140],"inputs":[{"name":"model","type":"MODEL","link":1},)"
      R"({"name":"seed","type":"INT","widget":{"name":"seed"}},{"name":"steps","type":"INT","widget":{"name":"steps"}}],)"
      R"("outputs":[{"type":"LATENT"}],"widgets_values":[12,"randomize",20]},)"
      R"({"id":3,"type":"Note","pos":[300,-100],"size":[200,70],"widgets_values":["a note"]}],)"
      R"("links":[[1,1,0,2,0,"MODEL"]]})";
  CHECK(comfy_workflow_diagram(g_pool, ui, &d, &error));
  CHECK(d.nodes.count() == 3 && d.groups.count() == 1 && d.links.count() == 1 && d.rows.count() == 4);
  CHECK(d.groups[0].title == "Sampling" && d.groups[0].color == 0xFF3F789E && d.groups[0].w == 520);
  CHECK(d.nodes[0].label == "Model (CheckpointLoader) #1" && d.nodes[0].title == "Model" && d.nodes[0].type == "CheckpointLoader" && !d.nodes[0].note);
  CHECK(d.nodes[1].label == "KSampler #2" && d.nodes[1].row_count == 2 && d.nodes[1].color == 0xFF6E4B8E);      // (the seed's control value is not a row)
  CHECK(d.rows[d.nodes[1].row_first].name == "seed" && d.rows[d.nodes[1].row_first].value == "12" &&
        d.rows[d.nodes[1].row_first + 1].name == "steps" && d.rows[d.nodes[1].row_first + 1].value == "20");
  CHECK(d.nodes[2].note && d.nodes[2].title == "Note" && d.nodes[2].row_count == 1 && d.rows[d.nodes[2].row_first].value == "a note");
  CHECK(d.nodes[0].x >= 0 && d.nodes[0].y >= 0 && d.nodes[0].x < d.nodes[1].x && d.links[0].x1 == d.nodes[0].x + d.nodes[0].w &&
        d.links[0].x2 == d.nodes[1].x && d.links[0].y2 >= d.nodes[1].y && d.links[0].y2 <= d.nodes[1].y + d.nodes[1].h);
  CHECK(d.width >= d.nodes[1].x + d.nodes[1].w && d.height >= d.groups[0].y + d.groups[0].h);

  // An API prompt is laid out in columns from its links: a node that reads another is to its right.
  const char* api =
      R"({"4":{"class_type":"CLIPTextEncode","inputs":{"text":"a cat"},"_meta":{"title":"Prompt"}},)"
      R"("3":{"class_type":"KSampler","inputs":{"seed":5,"model":["4",0]}}})";
  CHECK(comfy_workflow_diagram(g_pool, api, &d, &error));
  CHECK(d.nodes.count() == 2 && d.links.count() == 1 && d.rows.count() == 2);
  CHECK(d.nodes[0].label == "CLIPTextEncode #4" && d.nodes[0].title == "Prompt" && d.nodes[0].row_count == 1 && d.rows[0].name == "text" && d.rows[0].value == "a cat");
  CHECK(d.nodes[1].label == "KSampler #3" && d.nodes[1].row_count == 1 && d.rows[1].name == "seed" && d.rows[1].value == "5");
  CHECK(d.nodes[0].x < d.nodes[1].x && d.links[0].x1 == d.nodes[0].x + d.nodes[0].w && d.links[0].x2 == d.nodes[1].x);
  // Wrapped: the same diagram. A loop of links does not hang.
  std::string wrapped = std::string("{\"prompt\":") + api + "}";
  ComfyDiagram w(g_pool);
  CHECK(comfy_workflow_diagram(g_pool, view(wrapped), &w, &error) && w.nodes.count() == 2 && w.links.count() == 1);
  const char* loop = R"({"a":{"class_type":"A","inputs":{"x":["b",0]}},"b":{"class_type":"B","inputs":{"x":["a",0]}}})";
  CHECK(comfy_workflow_diagram(g_pool, loop, &w, &error) && w.nodes.count() == 2 && w.links.count() == 2 && w.width > 0 && w.height > 0);
  // Notes without size, missing positions and damaged input are handled.
  CHECK(comfy_workflow_diagram(g_pool, R"({"nodes":[{"id":1,"type":"SaveImage","widgets_values":["x"]}]})", &w, &error) && w.nodes.count() == 1 && w.nodes[0].h >= 56);
  CHECK(!comfy_workflow_diagram(g_pool, "not json", &w, &error) && !error.empty());
  CHECK(!comfy_workflow_diagram(g_pool, R"({"a":1})", &w, &error));
}

int main() {
  test_names();
  test_parse();
  test_convert();
  test_tools();
  test_service();
  test_parameters();
  test_diagram();
  test_damaged();
  printf("%s: %d checks, %d failed\n", g_failed ? "FAILED" : "PASSED", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
