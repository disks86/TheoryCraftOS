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

// The 3D Editor's scene: the objects that make up a model (each a mesh with a name, a position, a rotation around the
// X, Y and Z axes in degrees, a scale and a colour), which one is selected, undo and redo, and the file formats: the
// editor's own .tc3d project (XML), Wavefront .obj, STL, PLY, glTF 2.0 (.gltf and .glb), COLLADA (.dae), X3D (.x3d)
// and 3MF (.3mf). Files are untrusted: the parsers check every number, index, count and size, and refuse a damaged
// file with a message instead of touching memory out of bounds. Undo and redo hold serialized snapshots of the whole
// scene (at most kMaxUndo of them), so every change is one call.
#pragma once
#include <stdint.h>
#include "Model3D/Mesh.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace model3d {

constexpr uint32_t kMaxObjects = 512;
constexpr uint32_t kMaxNameBytes = 128;
constexpr uint32_t kMaxUndo = 64;
constexpr uint64_t kMaxUndoBytes = 16 * 1024 * 1024;

// Where import_gltf() gets buffers that live in another file beside the model (buffer.uri in a .gltf file).
class ResourceLoader {
 public:
  ~ResourceLoader() = default;   // (not virtual: the kernel has no operator delete; a loader is used through the reference given to import_model)
  // Loads the file named `uri` (as written in the model) into `out`. False if it is missing or unreadable.
  [[nodiscard]] virtual bool load(StringView uri, String* out) = 0;
};

// The model file formats the editor reads and writes, chosen by file extension.
enum class ModelFormat : uint8_t { Tc3d, Obj, Stl, Ply, Gltf, Glb, Dae, X3d, ThreeMf };

struct Object3D {
  String name;
  Mesh mesh;
  Vec3 position{0, 0, 0};
  Vec3 rotation{0, 0, 0};   // degrees, around X then Y then Z
  Vec3 scale{1, 1, 1};
  uint32_t color = 0xFFC0C0C0;   // 0xAARRGGBB
  bool visible = true;

  explicit Object3D(allocators::IAllocator& allocator) : name(allocator), mesh(allocator) {}
  // A local point of the mesh in the scene: scaled, rotated and then moved.
  Vec3 to_world(const Vec3& local) const;
};

class Scene {
 public:
  explicit Scene(allocators::IAllocator& allocator);
  Scene(const Scene&) = delete;
  Scene& operator=(const Scene&) = delete;

  allocators::IAllocator& allocator() const { return allocator_; }

  // --- Objects and selection
  uint64_t object_count() const { return objects_.count(); }
  const Object3D* object(uint64_t index) const { return objects_.get(index) ? &*objects_[index] : nullptr; }
  Object3D* object(uint64_t index) { return objects_.get(index) ? &*objects_[index] : nullptr; }
  int32_t selected_index() const { return selected_; }
  const Object3D* selected_object() const { return selected_ >= 0 ? object(static_cast<uint64_t>(selected_)) : nullptr; }
  Object3D* selected_object() { return selected_ >= 0 ? object(static_cast<uint64_t>(selected_)) : nullptr; }
  // Selects an object, or nothing for any index that is not an object (such as -1).
  void select(int32_t index);

  // --- Changes (each records an undo step first, clears redo and keeps the selection sensible)
  [[nodiscard]] bool add_primitive(Primitive kind);
  [[nodiscard]] bool delete_selected();
  [[nodiscard]] bool duplicate_selected();
  [[nodiscard]] bool reset_transform();
  // Records the current state so that the next change can be undone as one step; call it before a drag changes things.
  [[nodiscard]] bool checkpoint();

  // --- Undo and redo
  bool can_undo() const { return !undo_.empty(); }
  bool can_redo() const { return !redo_.empty(); }
  [[nodiscard]] bool undo();
  [[nodiscard]] bool redo();
  void forget_history() { undo_.clear(); redo_.clear(); }

  // An empty scene with no history: the starting point of a new document.
  void clear();

  // --- The .tc3d project format (XML text)
  [[nodiscard]] bool to_text(String* out) const;
  // Replaces the whole scene and clears the history. On failure the scene is unchanged and `error` says why.
  [[nodiscard]] bool from_text(StringView text, String* error = nullptr);

  // --- The .obj mesh format
  [[nodiscard]] bool export_obj(String* out) const;
  // Replaces the whole scene (one object per `o` group, or one called "Object") and clears the history.
  [[nodiscard]] bool import_obj(StringView text, String* error = nullptr);

  // --- STL (.stl): ASCII or binary read, binary write; all objects are combined with their transforms applied.
  [[nodiscard]] bool export_stl(String* out) const;
  [[nodiscard]] bool import_stl(StringView data, String* error = nullptr);

  // --- PLY (.ply): ASCII, binary little-endian and binary big-endian read, ASCII write; combined with transforms.
  [[nodiscard]] bool export_ply(String* out) const;
  [[nodiscard]] bool import_ply(StringView data, String* error = nullptr);

  // --- glTF 2.0: .gltf (JSON with embedded data or external buffers) and .glb (binary container).
  [[nodiscard]] bool export_gltf(String* out) const;
  [[nodiscard]] bool export_glb(String* out) const;
  [[nodiscard]] bool import_gltf(StringView data, String* error = nullptr, ResourceLoader* loader = nullptr);
  [[nodiscard]] bool import_glb(StringView data, String* error = nullptr, ResourceLoader* loader = nullptr) { return import_gltf(data, error, loader); }

  // --- COLLADA 1.4/1.5 (.dae, XML).
  [[nodiscard]] bool export_dae(String* out) const;
  [[nodiscard]] bool import_dae(StringView text, String* error = nullptr);

  // --- X3D (.x3d, XML).
  [[nodiscard]] bool export_x3d(String* out) const;
  [[nodiscard]] bool import_x3d(StringView text, String* error = nullptr);

  // --- 3MF (.3mf, Open Packaging ZIP with XML).
  [[nodiscard]] bool export_3mf(String* out) const;
  [[nodiscard]] bool import_3mf(StringView data, String* error = nullptr);

  // --- Dispatch by file extension (PathView for the format; false for an unknown extension)
  [[nodiscard]] bool export_model(StringView path, String* out) const;
  [[nodiscard]] bool import_model(StringView path, StringView data, String* error = nullptr, ResourceLoader* loader = nullptr);
  static bool format_of(StringView path, ModelFormat* out);
  // True for the file names the editor opens and saves: .tc3d, .obj, .stl, .ply, .gltf, .glb, .dae, .x3d and .3mf, in any letter case.
  static bool is_model_name(StringView path);
  // The colour the editor gives an imported object with no colour of its own (the primitive palette, by index).
  static uint32_t palette_color(uint64_t index);

 private:
  struct RawFace {
    uint32_t index[4] = {0, 0, 0, 0};
    uint8_t count = 3;
  };
  struct RawObject {
    String name;
    List<RawFace> faces;
    explicit RawObject(allocators::IAllocator& allocator) : name(allocator), faces(allocator) {}
  };

  [[nodiscard]] bool record_undo();
  [[nodiscard]] bool parse_document(StringView text, List<UniquePointer<Object3D>>* objects, int32_t* selected, String* error);
  [[nodiscard]] bool install(List<UniquePointer<Object3D>>* objects, int32_t selected, bool keep_history);
  [[nodiscard]] bool unique_name(StringView base, String* out) const;
  bool name_taken(StringView name, int32_t except) const;
  static uint32_t primitive_color(Primitive kind);

  allocators::IAllocator& allocator_;
  List<UniquePointer<Object3D>> objects_;
  int32_t selected_ = -1;
  List<String> undo_;
  List<String> redo_;
};

// --- Number text helpers shared with the viewport and the editor
// Appends a float with four decimal places (e.g. "-1.2500"), rounded; a value outside the range it can show is written "0.0000".
[[nodiscard]] bool append_float(String* out, float value);
// Reads a decimal number (optional sign, digits, optional fraction and exponent) and rejects anything else. Values
// outside +-1e7 are refused, so a damaged file cannot produce infinities.
bool parse_float(StringView text, float* out);
// Appends `value` as eight hex digits (0xAARRGGBB).
[[nodiscard]] bool append_color(String* out, uint32_t color);
bool parse_color(StringView text, uint32_t* out);

}  // namespace model3d
