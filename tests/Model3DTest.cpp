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

// Host tests for the 3D Editor's model (src/Model3D, docs/ModelEditor.md): the primitives and their winding, transforms,
// scene edits and undo, the .tc3d project and .obj mesh round trips, and damaged input (truncation, bit flips, bad
// indices and numbers) and allocation failures, under AddressSanitizer and UndefinedBehaviorSanitizer.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include "Model3D/Mesh.hpp"
#include "Model3D/Scene.hpp"

using namespace model3d;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  uint64_t fail_after = UINT64_MAX;
  void* allocate(uint64_t size) override {
    if (fail_after == 0) return nullptr;
    if (fail_after != UINT64_MAX) --fail_after;
    ++live;
    return malloc(size ? size : 1);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

static int g_failed = 0;
#define CHECK(...)                                                \
  do {                                                            \
    if (!(__VA_ARGS__)) {                                         \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);     \
      fflush(stdout);                                             \
      ++g_failed;                                                 \
    }                                                             \
  } while (0)

static bool near(float a, float b, float eps = 1e-3f) { return fabsf(a - b) <= eps; }

static void test_numbers() {
  TestAllocator a;
  {
  String text(a);
  CHECK(append_float(&text, -1.25f));
  CHECK(text.view().equals("-1.2500"));
  text.clear();
  CHECK(append_float(&text, 0.00004f));
  CHECK(text.view().equals("0.0000"));
  text.clear();
  CHECK(append_float(&text, 999.5f));
  CHECK(text.view().equals("999.5000"));
  float v = 0;
  CHECK(parse_float(" 12.5 ", &v) && near(v, 12.5f));
  CHECK(parse_float("-3", &v) && near(v, -3));
  CHECK(parse_float("1e-2", &v) && near(v, 0.01f, 1e-5f));
  CHECK(parse_float("+2.5E2", &v) && near(v, 250));
  CHECK(!parse_float("", &v));
  CHECK(!parse_float("abc", &v));
  CHECK(!parse_float("1.2.3", &v));
  CHECK(!parse_float("nan", &v));
  CHECK(!parse_float("inf", &v));
  CHECK(!parse_float("1e999", &v));
  CHECK(!parse_float("100000000", &v));
  CHECK(!parse_float("1 2", &v));
  uint32_t color = 0;
  CHECK(parse_color("#FFC08040", &color) && color == 0xFFC08040u);
  CHECK(parse_color("112233", &color) && color == 0xFF112233u);
  CHECK(!parse_color("12345", &color));
  CHECK(!parse_color("GGGGGG", &color));
  String hex(a);
  CHECK(append_color(&hex, 0xFF0102ABu));
  CHECK(hex.view().equals("FF0102AB"));
  }
  CHECK(a.live == 0);
}

static void test_primitives() {
  TestAllocator a;
  {
    for (uint32_t kind = 0; kind < kPrimitiveCount; ++kind) {
      Mesh mesh(a);
      const Primitive primitive = static_cast<Primitive>(kind);
      CHECK(build_primitive(primitive, &mesh));
      CHECK(mesh.vertex_count() > 0 && mesh.face_count() > 0);
      CHECK(primitive_name(primitive) != nullptr);
      Vec3 lo, hi;
      CHECK(mesh.bounds(&lo, &hi));
      CHECK(hi.x > lo.x && hi.y > lo.y);
      // Every face's winding points outward (the primitive is around the origin, the torus around its tube).
      for (uint64_t f = 0; f < mesh.face_count(); ++f) {
        const Face& face = mesh.faces()[f];
        CHECK(face.count == 3 || face.count == 4);
        for (uint8_t k = 0; k < face.count; ++k) CHECK(face.index(k) < mesh.vertex_count());
        const Vec3 p0 = mesh.vertices()[face.a], p1 = mesh.vertices()[face.b], p2 = mesh.vertices()[face.c];
        Vec3 normal;
        CHECK(normalize(cross(p1 - p0, p2 - p0), &normal));
        if (primitive != Primitive::Torus) {
          const Vec3 center = p0 + p1 + p2;
          CHECK(dot(normal, center) > -1e-4f);
        }
      }
    }
    Mesh cube(a);
    CHECK(build_primitive(Primitive::Cube, &cube));
    CHECK(cube.vertex_count() == 8 && cube.face_count() == 6);
    Vec3 lo, hi;
    CHECK(cube.bounds(&lo, &hi) && near(lo.x, -1) && near(hi.x, 1) && near(lo.z, -1) && near(hi.z, 1));
    Mesh plane(a);
    CHECK(build_primitive(Primitive::Plane, &plane));
    CHECK(plane.vertex_count() == 4 && plane.face_count() == 1 && plane.faces()[0].count == 4);
    // Out-of-range faces are refused.
    Mesh small(a);
    CHECK(small.add_vertex({0, 0, 0}));
    CHECK(!small.add_triangle(0, 1, 2));
    CHECK(!small.add_quad(0, 0, 0, 5));
    CHECK(small.add_vertex({1, 0, 0}));
    CHECK(small.add_vertex({0, 1, 0}));
    CHECK(small.add_triangle(0, 1, 2));
    // A copy is independent.
    Mesh copy(a);
    CHECK(copy.copy_from(cube));
    CHECK(copy.vertex_count() == cube.vertex_count() && copy.face_count() == cube.face_count());
    copy.vertices()[0].x = 99;
    CHECK(cube.vertices()[0].x == -1);
  }
  CHECK(a.live == 0);
}

static void test_transforms() {
  TestAllocator a;
  Object3D o(a);
  o.rotation = {0, 0, 90};
  Vec3 p = o.to_world({1, 0, 0});
  CHECK(near(p.x, 0, 2e-3f) && near(p.y, 1, 2e-3f) && near(p.z, 0));
  o.rotation = {90, 0, 0};
  p = o.to_world({0, 1, 0});
  CHECK(near(p.x, 0) && near(p.y, 0, 2e-3f) && near(p.z, 1, 2e-3f));
  o.rotation = {0, 0, 0};
  o.position = {2, 3, 4};
  o.scale = {2, 3, 4};
  p = o.to_world({1, 1, 1});
  CHECK(near(p.x, 4) && near(p.y, 6) && near(p.z, 8));
  CHECK(a.live == 0);
}

static void test_scene_edits_and_undo() {
  TestAllocator a;
  {
    Scene scene(a);
    CHECK(scene.object_count() == 0 && scene.selected_index() == -1);
    CHECK(scene.add_primitive(Primitive::Cube));
    CHECK(scene.object_count() == 1 && scene.selected_index() == 0);
    CHECK(scene.selected_object() && scene.selected_object()->name.view().equals("Cube"));
    CHECK(scene.add_primitive(Primitive::Cube));
    CHECK(scene.object_count() == 2 && scene.selected_object()->name.view().equals("Cube.001"));
    CHECK(scene.add_primitive(Primitive::Sphere));
    CHECK(scene.object_count() == 3 && scene.selected_object()->name.view().equals("UV Sphere"));
    // Duplicate.
    CHECK(scene.duplicate_selected());
    CHECK(scene.object_count() == 4 && scene.selected_index() == 3);
    CHECK(scene.selected_object()->name.view().equals("UV Sphere.001"));
    CHECK(scene.object(2)->mesh.vertex_count() == scene.object(3)->mesh.vertex_count());
    // Move, reset, undo and redo.
    scene.forget_history();
    scene.select(0);
    scene.selected_object()->position = {5, 0, 0};
    scene.selected_object()->scale = {2, 2, 2};
    CHECK(scene.reset_transform());
    CHECK(scene.selected_object()->position.x == 0 && scene.selected_object()->scale.x == 1);
    CHECK(!scene.reset_transform());
    CHECK(scene.undo());
    CHECK(near(scene.selected_object()->position.x, 5) && near(scene.selected_object()->scale.x, 2));
    CHECK(scene.redo());
    CHECK(scene.selected_object()->position.x == 0 && scene.selected_object()->scale.x == 1);
    CHECK(scene.delete_selected());
    CHECK(scene.object_count() == 3 && scene.selected_index() == 0);
    CHECK(scene.undo());
    CHECK(scene.object_count() == 4 && scene.selected_index() == 0);
    CHECK(scene.redo());
    CHECK(scene.object_count() == 3);
    // Delete everything, then undo the deletions one by one.
    while (scene.object_count() > 0 && scene.delete_selected()) CHECK(true);
    CHECK(scene.object_count() == 0 && scene.selected_index() == -1);
    for (int i = 0; i < 3; ++i) CHECK(scene.undo());
    CHECK(scene.object_count() == 3 && scene.selected_object() != nullptr);
    // A checkpoint captures the state before a drag.
    scene.select(0);
    const float start_x = scene.selected_object()->position.x;
    CHECK(scene.checkpoint());
    scene.selected_object()->position = {7, 8, 9};
    scene.selected_object()->rotation = {0, 0, 45};
    CHECK(scene.undo());
    CHECK(scene.object_count() == 3 && near(scene.selected_object()->position.x, start_x) && scene.selected_object()->rotation.z == 0);
    CHECK(scene.redo());
    CHECK(near(scene.selected_object()->position.x, 7) && near(scene.selected_object()->position.y, 8));
    // Selection out of range selects nothing.
    scene.select(99);
    CHECK(scene.selected_index() == -1 && !scene.delete_selected() && !scene.duplicate_selected() && !scene.reset_transform());
  }
  CHECK(a.live == 0);
}

static void test_project_round_trip() {
  TestAllocator a;
  {
    Scene scene(a);
    CHECK(scene.add_primitive(Primitive::Cube));
    CHECK(scene.add_primitive(Primitive::Torus));
    scene.select(0);
    scene.selected_object()->position = {1.25f, -2.5f, 3.75f};
    scene.selected_object()->rotation = {10, 20, 30};
    scene.selected_object()->scale = {1.5f, 2, 0.5f};
    scene.selected_object()->color = 0xFF112233u;
    scene.select(1);
    scene.selected_object()->position = {-4, 0.5f, 0};

    String text(a);
    CHECK(scene.to_text(&text));
    Scene loaded(a);
    String error(a);
    CHECK(loaded.from_text(text.view(), &error));
    CHECK(loaded.object_count() == 2);
    CHECK(loaded.selected_index() == 1);
    CHECK(loaded.object(0) && loaded.object(0)->name.view().equals("Cube"));
    CHECK(loaded.object(0)->color == 0xFF112233u);
    CHECK(near(loaded.object(0)->position.x, 1.25f) && near(loaded.object(0)->position.y, -2.5f) && near(loaded.object(0)->position.z, 3.75f));
    CHECK(near(loaded.object(0)->rotation.x, 10) && near(loaded.object(0)->rotation.y, 20) && near(loaded.object(0)->rotation.z, 30));
    CHECK(near(loaded.object(0)->scale.x, 1.5f) && near(loaded.object(0)->scale.y, 2) && near(loaded.object(0)->scale.z, 0.5f));
    CHECK(loaded.object(1)->mesh.vertex_count() == scene.object(1)->mesh.vertex_count());
    CHECK(loaded.object(1)->mesh.face_count() == scene.object(1)->mesh.face_count());
    CHECK(!loaded.can_undo() && !loaded.can_redo());

    // Names with XML characters survive.
    Scene special(a);
    CHECK(special.add_primitive(Primitive::Cube));
    CHECK(special.object(0)->name.assign("A<&>\"B"));
    String xml(a);
    CHECK(special.to_text(&xml));
    Scene reread(a);
    CHECK(reread.from_text(xml.view(), &error));
    CHECK(reread.object_count() == 1 && reread.object(0)->name.view().equals("A<&>\"B"));

    // OBJ export and import apply transforms and keep vertices and faces.
    String obj(a);
    CHECK(scene.export_obj(&obj));
    Scene imported(a);
    CHECK(imported.import_obj(obj.view(), &error));
    CHECK(imported.object_count() == 2);
    CHECK(imported.object(0)->name.view().equals("Cube"));
    CHECK(imported.object(0)->mesh.vertex_count() == 8 && imported.object(0)->mesh.face_count() == 6);
    CHECK(near(imported.object(0)->position.x, 0));
    const Vec3 world = scene.object(0)->to_world(scene.object(0)->mesh.vertices()[0]);
    CHECK(near(imported.object(0)->mesh.vertices()[0].x, world.x, 2e-3f));
    CHECK(near(imported.object(0)->mesh.vertices()[0].y, world.y, 2e-3f));
    CHECK(near(imported.object(0)->mesh.vertices()[0].z, world.z, 2e-3f));
  }
  CHECK(a.live == 0);
}

static void test_bad_input() {
  TestAllocator a;
  {
    Scene good(a);
    CHECK(good.add_primitive(Primitive::Cube));
    String text(a);
    CHECK(good.to_text(&text));
    const std::string valid(text.data(), static_cast<size_t>(text.size()));

    // Every truncation is refused cleanly and leaves the scene as it was.
    for (size_t cut = 0; cut < valid.size(); ++cut) {
      Scene scene(a);
      CHECK(scene.add_primitive(Primitive::Cube));
      String error(a);
      const bool ok = scene.from_text(StringView(valid.data(), cut), &error);
      if (cut < valid.size() - 1) CHECK(!ok);
      CHECK(scene.object_count() == 1);
    }
    // Every single-bit change either fails or yields a well-formed scene.
    for (size_t at = 0; at < valid.size(); at += 3) {
      std::string damaged = valid;
      damaged[at] ^= 0x04;
      Scene scene(a);
      String error(a);
      const bool ok = scene.from_text(StringView(damaged.data(), damaged.size()), &error);
      if (ok) {
        CHECK(scene.object_count() >= 1);
        for (uint64_t i = 0; i < scene.object_count(); ++i) {
          const Object3D* o = scene.object(i);
          CHECK(o && o->mesh.vertex_count() > 0 && o->mesh.face_count() > 0);
          for (uint64_t f = 0; f < o->mesh.face_count(); ++f) {
            const Face& face = o->mesh.faces()[f];
            for (uint8_t k = 0; k < face.count; ++k) CHECK(face.index(k) < o->mesh.vertex_count());
          }
        }
      }
    }
    // Bad documents.
    struct BadDoc {
      const char* text;
    };
    const char* bad_docs[] = {
        "",
        "hello",
        "<tc3d></tc3d>",
        "<tc3d version=\"2\"></tc3d>",
        "<tc3d version=\"1\"><object name=\"x\" px=\"0\" py=\"0\" pz=\"0\" rx=\"0\" ry=\"0\" rz=\"0\" sx=\"1\" sy=\"1\" sz=\"1\">"
        "<v x=\"0\" y=\"0\" z=\"0\"/><f a=\"0\" b=\"1\" c=\"2\"/></object></tc3d>",
        "<tc3d version=\"1\"><object name=\"x\" px=\"nan\" py=\"0\" pz=\"0\" rx=\"0\" ry=\"0\" rz=\"0\" sx=\"1\" sy=\"1\" sz=\"1\">"
        "<v x=\"0\" y=\"0\" z=\"0\"/><v x=\"1\" y=\"0\" z=\"0\"/><v x=\"0\" y=\"1\" z=\"0\"/><f a=\"0\" b=\"1\" c=\"2\"/></object></tc3d>",
        "<tc3d version=\"1\"><object name=\"x\" px=\"0\" py=\"0\" pz=\"0\" rx=\"0\" ry=\"0\" rz=\"0\" sx=\"1\" sy=\"1\" sz=\"1\">"
        "<v x=\"0\" y=\"0\" z=\"0\"/><v x=\"1\" y=\"0\" z=\"0\"/><v x=\"0\" y=\"1\" z=\"0\"/><f a=\"0\" b=\"1\" c=\"9\"/></object></tc3d>",
        "<tc3d version=\"1\"><object name=\"x\" px=\"0\" py=\"0\" pz=\"0\" rx=\"0\" ry=\"0\" rz=\"0\" sx=\"1\" sy=\"1\" sz=\"1\">"
        "<v x=\"0\" y=\"0\" z=\"0\"/><f a=\"0\" b=\"0\" c=\"0\" d=\"4294967295\"/></object></tc3d>",
        "<tc3d version=\"1\" selected=\"5\"></tc3d>",
        "<tc3d version=\"1\"><object name=\"x\" px=\"0\" py=\"0\" pz=\"0\" rx=\"0\" ry=\"0\" rz=\"0\" sx=\"1\" sy=\"1\" sz=\"1\"></object></tc3d>",
        "<tc3d version=\"1\"><object name=\"x\" px=\"0\" py=\"0\" pz=\"0\" rx=\"0\" ry=\"0\" rz=\"0\" sx=\"1\" sy=\"1\" sz=\"1\">"
        "<v x=\"0\" y=\"0\" z=\"0\"/><v x=\"1\" y=\"0\" z=\"0\"/><v x=\"0\" y=\"1\" z=\"0\"/><f a=\"0\" b=\"1\" c=\"2\"/></object>"
        "<object name=\"x\"",
    };
    for (const char* doc : bad_docs) {
      Scene scene(a);
      CHECK(scene.add_primitive(Primitive::Cube));
      String error(a);
      CHECK(!scene.from_text(StringView(doc), &error));
      CHECK(scene.object_count() == 1);
    }

    // OBJ: negative indices, quads and polygons, groups, and damaged files.
    const char* obj = "# comment\no Quad\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 0.5 0.5 0\nf 1 2 3 4\nf -5 -4 -1\nvn 0 0 1\n";
    Scene obj_scene(a);
    String error(a);
    CHECK(obj_scene.import_obj(StringView(obj), &error));
    CHECK(obj_scene.object_count() == 1 && obj_scene.object(0)->name.view().equals("Quad"));
    CHECK(obj_scene.object(0)->mesh.vertex_count() == 5);
    CHECK(obj_scene.object(0)->mesh.face_count() == 2);
    CHECK(obj_scene.object(0)->mesh.faces()[0].count == 4 && obj_scene.object(0)->mesh.faces()[1].count == 3);
    const char* obj_two_groups = "o A\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\no B\nv 0 0 1\nv 1 0 1\nv 0 1 1\nf 4 5 6\n";
    Scene two(a);
    CHECK(two.import_obj(StringView(obj_two_groups), &error));
    CHECK(two.object_count() == 2 && two.object(0)->name.view().equals("A") && two.object(1)->name.view().equals("B"));
    CHECK(two.object(0)->mesh.vertex_count() == 3 && two.object(1)->mesh.vertex_count() == 3);
    const char* bad_obj[] = {
        "",
        "v 0 0 0\nv 1 0 0\n",
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 9\n",
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2\n",
        "v 0 0 nan\nv 1 0 0\nv 0 1 0\nf 1 2 3\n",
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 0 1 2\n",
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nf -4 1 2\n",
    };
    for (const char* doc : bad_obj) {
      Scene scene(a);
      CHECK(!scene.import_obj(StringView(doc), &error));
      CHECK(scene.object_count() == 0);
    }
    // A cut OBJ line is damaged, never read out of bounds.
    const std::string valid_obj = obj_two_groups;
    for (size_t cut = 0; cut < valid_obj.size(); ++cut) {
      Scene scene(a);
      String err(a);
      const bool ok = scene.import_obj(StringView(valid_obj.data(), cut), &err);
      if (ok) CHECK(scene.object_count() >= 1);
    }
  }
  CHECK(a.live == 0);
}

static void test_out_of_memory() {
  // Every allocation point failing in turn: the operations return false and leak nothing.
  for (uint64_t fail_at = 0; fail_at < 60; ++fail_at) {
    TestAllocator a;
    a.fail_after = fail_at;
    {
      Scene scene(a);
      (void)scene.add_primitive(Primitive::Cube);
      (void)scene.add_primitive(Primitive::Sphere);
      (void)scene.duplicate_selected();
      String text(a);
      if (scene.to_text(&text)) {
        Scene other(a);
        String error(a);
        (void)other.from_text(text.view(), &error);
      }
      String obj(a);
      if (scene.export_obj(&obj)) {
        Scene imported(a);
        String error(a);
        (void)imported.import_obj(obj.view(), &error);
      }
      (void)scene.undo();
      (void)scene.redo();
      (void)scene.delete_selected();
    }
    CHECK(a.live == 0);
  }
}

int main() {
  test_numbers();
  test_primitives();
  test_transforms();
  test_scene_edits_and_undo();
  test_project_round_trip();
  test_bad_input();
  test_out_of_memory();
  if (g_failed != 0) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("Model3DTest: all checks passed\n");
  return 0;
}
