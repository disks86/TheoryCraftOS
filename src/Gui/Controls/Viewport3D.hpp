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

// The 3D view of the 3D Editor: a software renderer into its own pixel cache (shown with Painter::image), a z-buffer,
// flat shaded faces lit from the upper front, a ground grid with coloured axes, and optional wireframe. It shows a
// model3d::Scene from an orbiting camera: the four tool buttons pick, move, rotate and scale the selected object by
// dragging with the left button; dragging with the middle button orbits the camera, Shift+middle pans, the wheel zooms,
// the arrow keys orbit and + and - zoom. The right button opens the context menu the editor sets. Colours come from the
// theme (background, grid, axes, selection) except the objects' own colours. Rendering caps the buffer at kMaxViewSide
// pixels a side and does nothing more on an allocation failure.
#pragma once
#include <stdint.h>
#include "Graphics/GraphicsTypes.hpp"
#include "Gui/Control.hpp"
#include "Model3D/Scene.hpp"
#include "Utility/AllocatedView.hpp"

namespace gui {

enum class ViewportTool : uint8_t { Select, Move, Rotate, Scale };
enum class ViewPreset : uint8_t { Perspective, Front, Top, Side };

class Viewport3D : public Control {
 public:
  static constexpr int32_t kBorder = 2;
  static constexpr uint32_t kMaxViewSide = 4096;
  static constexpr float kFieldOfViewDegrees = 45.0f;

  explicit Viewport3D(allocators::IAllocator& allocator);
  ~Viewport3D();

  // The scene shown (nullptr: nothing). The view keeps the pointer; refresh() after the scene changes.
  void set_scene(model3d::Scene* scene);
  model3d::Scene* scene() const { return scene_; }
  void refresh();

  void set_tool(ViewportTool tool);
  ViewportTool tool() const { return tool_; }
  void set_wireframe(bool wireframe);
  bool wireframe() const { return wireframe_; }
  void on_tool_changed(Handler handler) { UiGuard lock(this); tool_changed_ = handler; }
  // Fired when a drag changed the selected object (checkpoint() was already recorded), and when a click changed the selection.
  void on_scene_changed(Handler handler) { UiGuard lock(this); scene_changed_ = handler; }
  void on_selection_changed(Handler handler) { UiGuard lock(this); selection_changed_ = handler; }

  // --- Camera
  void set_view(ViewPreset preset);
  ViewPreset view_preset() const { return preset_; }
  bool perspective() const { return perspective_; }
  // Moves and zooms the camera so that every object is in view.
  void frame_all();
  void reset_camera();
  float yaw() const { return yaw_; }
  float pitch() const { return pitch_; }
  float distance() const { return distance_; }
  model3d::Vec3 target() const { return target_; }
  void set_camera(float yaw_degrees, float pitch_degrees, float distance, const model3d::Vec3& target);

  // --- The rendered picture (view coordinates are the pixels inside the border, 0 .. view_width() - 1)
  uint32_t view_width() const { return width_; }
  uint32_t view_height() const { return height_; }
  const graphics::Surface& surface() const { return surface_; }
  uint32_t pixel(int32_t x, int32_t y) const;   // 0 outside
  // Where a world point falls in the view; false if it is behind the camera.
  bool world_to_view(const model3d::Vec3& world, int32_t* x, int32_t* y) const;
  // The object under a view pixel, or -1 for none.
  int32_t pick_at(int32_t x, int32_t y) const;

  bool focusable() const override { return true; }
  CursorShape cursor_shape(int32_t x, int32_t y) const override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {560, 400}; }

 private:
  struct Basis {
    model3d::Vec3 eye, forward, right, up;
    float focal = 1;
  };
  struct CamPoint {
    float x = 0, y = 0, z = 0;
  };
  struct ScreenPoint {
    float x = 0, y = 0, key = 0;
    bool ok = false;
  };
  enum class Drag : uint8_t { None, Orbit, Pan, Translate, Rotate, Scale };

  Basis make_basis() const;
  float ortho_scale() const;
  static CamPoint to_camera(const Basis& basis, const model3d::Vec3& world);
  bool project(const Basis& basis, const CamPoint& point, ScreenPoint* out) const;
  bool project_world(const Basis& basis, const model3d::Vec3& world, ScreenPoint* out) const;
  void resize_buffers(uint32_t width, uint32_t height);
  void render(const Theme& theme);
  void draw_line(const Basis& basis, const model3d::Vec3& from, const model3d::Vec3& to, uint32_t color, bool depth_test);
  void fill_triangle(const ScreenPoint& a, const ScreenPoint& b, const ScreenPoint& c, uint32_t color);
  void draw_object(const Theme& theme, const Basis& basis, uint64_t index, bool selected);
  uint32_t shade(uint32_t color, const model3d::Vec3& normal) const;
  bool view_point(const MouseArgs& args, int32_t* x, int32_t* y) const;
  bool begin_tool_drag(const model3d::Vec3& world_hit);
  void update_tool_drag(int32_t view_x, int32_t view_y);
  bool has_shift() const;

  model3d::Scene* scene_ = nullptr;
  Handler scene_changed_, selection_changed_, tool_changed_;
  ViewportTool tool_ = ViewportTool::Select;
  bool wireframe_ = false;
  bool perspective_ = true;
  ViewPreset preset_ = ViewPreset::Perspective;
  float yaw_ = 35, pitch_ = 25, distance_ = 7;
  model3d::Vec3 target_{0, 0, 0};

  ArrayView<uint32_t> pixels_;
  ArrayView<float> depth_;
  graphics::Surface surface_;
  uint32_t width_ = 0, height_ = 0;
  bool dirty_ = true;
  uint32_t background_ = 0xFF404040, grid_color_ = 0xFF808080, axis_x_color_ = 0xFFC62828, axis_y_color_ = 0xFF1565C0;
  uint32_t axis_z_color_ = 0xFFF9C02D, selection_color_ = 0xFFFFFFFF;

  Drag drag_ = Drag::None;
  int32_t down_x_ = 0, down_y_ = 0, last_x_ = 0, last_y_ = 0;
  int32_t drag_index_ = -1;
  bool drag_moved_ = false;
  float drag_yaw_ = 0, drag_pitch_ = 0;
  model3d::Vec3 drag_target_{0, 0, 0};
  model3d::Vec3 start_position_{0, 0, 0}, start_rotation_{0, 0, 0}, start_scale_{1, 1, 1};
};

}  // namespace gui
