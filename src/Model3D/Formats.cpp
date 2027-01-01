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

// Chooses a model file format from its extension and dispatches reading and writing to the format readers and
// writers in the other files of this folder. The supported formats are the open ones: .tc3d, .obj, .stl, .ply,
// .gltf, .glb, .dae, .x3d and .3mf.
#include "Model3D/FormatInternal.hpp"
#include "Model3D/Scene.hpp"

namespace model3d {

using format_detail::ends_with_ci;

bool Scene::format_of(StringView path, ModelFormat* out) {
  ModelFormat kind = ModelFormat::Tc3d;
  if (ends_with_ci(path, ".tc3d")) kind = ModelFormat::Tc3d;
  else if (ends_with_ci(path, ".obj")) kind = ModelFormat::Obj;
  else if (ends_with_ci(path, ".stl")) kind = ModelFormat::Stl;
  else if (ends_with_ci(path, ".ply")) kind = ModelFormat::Ply;
  else if (ends_with_ci(path, ".gltf")) kind = ModelFormat::Gltf;
  else if (ends_with_ci(path, ".glb")) kind = ModelFormat::Glb;
  else if (ends_with_ci(path, ".dae")) kind = ModelFormat::Dae;
  else if (ends_with_ci(path, ".x3d")) kind = ModelFormat::X3d;
  else if (ends_with_ci(path, ".3mf")) kind = ModelFormat::ThreeMf;
  else return false;
  if (out) *out = kind;
  return true;
}

bool Scene::is_model_name(StringView path) { return format_of(path, nullptr); }

bool Scene::export_model(StringView path, String* out) const {
  ModelFormat kind = ModelFormat::Tc3d;
  if (!format_of(path, &kind)) return false;
  switch (kind) {
    case ModelFormat::Tc3d: return to_text(out);
    case ModelFormat::Obj: return export_obj(out);
    case ModelFormat::Stl: return export_stl(out);
    case ModelFormat::Ply: return export_ply(out);
    case ModelFormat::Gltf: return export_gltf(out);
    case ModelFormat::Glb: return export_glb(out);
    case ModelFormat::Dae: return export_dae(out);
    case ModelFormat::X3d: return export_x3d(out);
    case ModelFormat::ThreeMf: return export_3mf(out);
  }
  return false;
}

bool Scene::import_model(StringView path, StringView data, String* error, ResourceLoader* loader) {
  ModelFormat kind = ModelFormat::Tc3d;
  if (!format_of(path, &kind)) return format_detail::fail(error, "This file is not a 3D model the editor can read.");
  switch (kind) {
    case ModelFormat::Tc3d: return from_text(data, error);
    case ModelFormat::Obj: return import_obj(data, error);
    case ModelFormat::Stl: return import_stl(data, error);
    case ModelFormat::Ply: return import_ply(data, error);
    case ModelFormat::Gltf: return import_gltf(data, error, loader);
    case ModelFormat::Glb: return import_glb(data, error, loader);
    case ModelFormat::Dae: return import_dae(data, error);
    case ModelFormat::X3d: return import_x3d(data, error);
    case ModelFormat::ThreeMf: return import_3mf(data, error);
  }
  return format_detail::fail(error, "This file is not a 3D model the editor can read.");
}

}  // namespace model3d
