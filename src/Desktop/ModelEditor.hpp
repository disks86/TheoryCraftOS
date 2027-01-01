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

// The 3D Editor application: a window with a menu bar (File: New, Open, Save, Save As, Exit; Edit: Undo, Redo, Duplicate, Delete, Deselect;
// View: Perspective, Front, Top, Side, Wireframe, Frame All; Add: Plane, Cube, UV Sphere, Cylinder, Cone, Torus; Object: Reset Transform;
// Tools: Select, Move, Rotate, Scale; Help: About 3D Editor), a strip of the four tools at the left, the Viewport3D in the middle, a side panel
// with the object list and the selected object's position, rotation and scale, and a status bar. A new model starts with one cube, like Blender.
// Objects are picked by clicking them in the view, moved, rotated and scaled by dragging with the tool in use, or changed from the menus;
// undo and redo cover every change. Files are the editor's .tc3d projects, .obj meshes, .stl, .ply, .gltf/.glb, .dae, .x3d and .3mf: Open and
// Save As choose the file in the shared FileDialog, Save writes to the file the model came from (or asks like Save As when there is none); the
// format follows the extension (.tc3d otherwise). Ctrl+N, Ctrl+O, Ctrl+S, Ctrl+Shift+S, Ctrl+Z, Ctrl+Y, Ctrl+D, Del, Esc and Home do what their menu items do,
// and G, R and S pick a tool while the view has the focus. A command that cannot work right now is disabled in its menu. Warnings, information
// and errors appear in the shared NoticeDialog. The title is "Model name - 3D Editor" (a new model is "Model 1", "Model 2"...), and New, Open
// and closing the window ask Save / Don't Save / Cancel first when there are unsaved changes (see DocumentFrame).
#pragma once
#include "Desktop/DocumentFrame.hpp"
#include "Desktop/FileDialog.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/ToolStrip.hpp"
#include "Gui/Controls/Viewport3D.hpp"
#include "Model3D/Scene.hpp"

namespace desktop {

class ModelEditor : public DocumentFrame {
 public:
  static constexpr uint64_t kMaxFileBytes = 64u << 20;

  explicit ModelEditor(allocators::IAllocator& allocator);

  // The filesystem models are opened from and saved to (nullptr: none). It must outlive the window.
  void set_file_system(filesystem::IFileSystem* fs) { fs_ = fs; }
  // The dialog that Open and Save As use (nullptr: none, the commands are then disabled). It must outlive the window.
  void set_file_dialog(FileDialog* dialog) { dialog_ = dialog; }

  // Starts a new model with one cube. False (nothing changes yet) while there are unsaved changes: the question is then on screen and the new
  // model starts when the answer allows it.
  bool new_model();
  // Loads the model at `path`; false if it cannot be read (an error dialog says why) or unsaved changes are in the way.
  bool open_file(StringView path);
  // Saves to `path` (the document's path when empty). False if that fails.
  bool save_file(StringView path = StringView());
  // The commands behind File > Open and File > Save As: they show the dialog and carry on when a file is picked.
  void ask_open();
  void ask_save_as();
  // True if a file name has a model extension the editor reads or writes (case does not matter).
  static bool is_model_name(StringView name) { return model3d::Scene::is_model_name(name); }

  model3d::Scene& scene() { return scene_; }
  const model3d::Scene& scene() const { return scene_; }
  gui::Viewport3D& viewport() { return viewport_; }
  gui::ToolStrip& tools() { return tools_; }
  gui::ListView& outliner() { return outliner_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::ContextMenu& view_menu() { return view_menu_; }
  gui::Label& status_label() { return status_; }
  gui::Label& info_label() { return info_; }
  bool modified() const { return modified_; }

  // A file dragged here from a file explorer is opened (just like File > Open).
  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return fs_ && is_model_name(text); }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override { open_file(text); }
  bool on_key(const gui::KeyArgs& args) override;

 protected:
  bool document_modified() const override { return modified_; }
  bool save_document() override { return save_file(); }
  void carry_out(Next next, StringView path) override;
  void say(StringView text) override { status_.set_text(text); }

 private:
  static constexpr uint32_t kToolCount = 4;

  static void on_new(void* self, gui::Control&);
  static void on_open(void* self, gui::Control&);
  static void on_save(void* self, gui::Control&);
  static void on_save_as(void* self, gui::Control&);
  static void on_exit(void* self, gui::Control&);
  static void on_open_picked(void* self, gui::Control&);
  static void on_save_picked(void* self, gui::Control&);
  static void on_undo(void* self, gui::Control&);
  static void on_redo(void* self, gui::Control&);
  static void on_duplicate(void* self, gui::Control&);
  static void on_delete(void* self, gui::Control&);
  static void on_deselect(void* self, gui::Control&);
  static void on_reset_transform(void* self, gui::Control&);
  static void on_toggle_wireframe(void* self, gui::Control&);
  static void on_frame_all(void* self, gui::Control&);
  static void on_about(void* self, gui::Control&);
  static void on_menu_opening(void* self, gui::Control&);
  static void on_view_menu_opening(void* self, gui::Control&);
  static void on_tool(void* self, gui::Control&);
  static void on_tool_hover(void* self, gui::Control&);
  static void on_tool_changed(void* self, gui::Control&);
  static void on_outliner_selection(void* self, gui::Control&);
  static void on_viewport_selection(void* self, gui::Control&);
  static void on_viewport_changed(void* self, gui::Control&);
  template <model3d::Primitive P>
  static void on_add_item(void* self, gui::Control&) {
    static_cast<ModelEditor*>(self)->add_primitive(P);
  }
  template <gui::ViewPreset V>
  static void on_view_item(void* self, gui::Control&) {
    static_cast<ModelEditor*>(self)->viewport_.set_view(V);
    static_cast<ModelEditor*>(self)->update_menus();
    static_cast<ModelEditor*>(self)->update_info();
  }
  template <int T>
  static void on_tool_item(void* self, gui::Control&) {
    auto* e = static_cast<ModelEditor*>(self);
    e->tools_.select_tool(T);
    e->apply_tool(static_cast<gui::ViewportTool>(T));
  }

  bool start_new();
  bool read_model(StringView path);
  bool write_model(StringView path);
  void show_open_dialog();
  void add_primitive(model3d::Primitive kind);
  bool delete_selected();
  bool duplicate_selected();
  bool reset_transform();
  void deselect();
  void undo();
  void redo();
  void set_tool(gui::ViewportTool tool);
  void apply_tool(gui::ViewportTool tool);
  void sync_scene(bool rebuild_list);
  void refresh_outliner();
  void update_info();
  void update_menus();
  void update_properties();
  bool can_open() const { return dialog_ && fs_; }
  bool can_save() const { return fs_ && (!path().empty() || dialog_); }

  gui::MenuBar menu_;
  gui::Panel side_panel_, props_panel_;
  gui::Label objects_label_, props_title_, position_label_, rotation_label_, scale_label_;
  gui::ListView outliner_;
  gui::ToolStrip tools_;
  gui::Viewport3D viewport_;
  gui::ContextMenu view_menu_;
  gui::Panel status_bar_;
  gui::Label status_, info_;

  gui::MenuItem *open_item_ = nullptr, *save_item_ = nullptr, *save_as_item_ = nullptr;
  gui::MenuItem *undo_item_ = nullptr, *redo_item_ = nullptr, *duplicate_item_ = nullptr, *delete_item_ = nullptr, *deselect_item_ = nullptr,
                *reset_item_ = nullptr, *wireframe_item_ = nullptr;
  gui::MenuItem* view_items_[4] = {nullptr, nullptr, nullptr, nullptr};
  gui::MenuItem* tool_items_[kToolCount] = {nullptr, nullptr, nullptr, nullptr};
  gui::MenuItem *ctx_wireframe_ = nullptr, *ctx_duplicate_ = nullptr, *ctx_delete_ = nullptr, *ctx_reset_ = nullptr;

  model3d::Scene scene_;
  filesystem::IFileSystem* fs_ = nullptr;
  FileDialog* dialog_ = nullptr;
  bool modified_ = false;
  bool updating_outliner_ = false;
};

}  // namespace desktop
