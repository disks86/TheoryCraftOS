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

#include "Desktop/ModelEditor.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/AllocatedView.hpp"

namespace desktop {

using namespace gui;
using filesystem::IFile;
using filesystem::OpenMode;
using filesystem::Status;

namespace {

uint32_t g_models = 0;   // numbers the new models: "Model 1", "Model 2"...

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool ends_with_ci(StringView path, StringView suffix) {
  if (path.size() < suffix.size()) return false;
  const uint64_t start = path.size() - suffix.size();
  for (uint64_t i = 0; i < suffix.size(); ++i)
    if (lower(path[start + i]) != lower(suffix[i])) return false;
  return true;
}

// The text with a leading '/' and no surrounding blanks.
bool normalize(StringView in, String* out) {
  uint64_t from = 0, to = in.size();
  while (from < to && in[from] == ' ') ++from;
  while (to > from && in[to - 1] == ' ') --to;
  out->clear();
  if (from == to) return true;
  if (in[from] != '/' && !out->push_back('/')) [[unlikely]] return false;
  return out->append(in.substr(from, to - from));
}

const FileDialog::Filter kModelFilters[] = {
    {"3D Models", "tc3d;obj;stl;ply;gltf;glb;dae;x3d;3mf"},
    {"3D Editor Projects", "tc3d"},
    {"Wavefront OBJ", "obj"},
    {"STL Models", "stl"},
    {"PLY Models", "ply"},
    {"glTF Models", "gltf;glb"},
    {"COLLADA Models", "dae"},
    {"X3D Models", "x3d"},
    {"3MF Models", "3mf"},
    {"All Files", "*"}};
constexpr uint32_t kModelFilterCount = sizeof kModelFilters / sizeof kModelFilters[0];

void icon_select(Painter& p, const Rect2D& a, uint32_t ink) {   // an arrow pointer
  p.line(a.x + 5, a.y + 2, a.x + 5, a.y + 12, ink);
  p.line(a.x + 5, a.y + 2, a.x + 10, a.y + 8, ink);
  p.line(a.x + 10, a.y + 8, a.x + 5, a.y + 8, ink);
  p.line(a.x + 5, a.y + 10, a.x + 8, a.y + 13, ink);
  p.line(a.x + 8, a.y + 13, a.x + 11, a.y + 8, ink);
}

void icon_move(Painter& p, const Rect2D& a, uint32_t ink) {   // four arrows
  p.line(a.x + 8, a.y + 2, a.x + 8, a.y + 14, ink);
  p.line(a.x + 2, a.y + 8, a.x + 14, a.y + 8, ink);
  p.line(a.x + 8, a.y + 2, a.x + 5, a.y + 5, ink);
  p.line(a.x + 8, a.y + 2, a.x + 11, a.y + 5, ink);
  p.line(a.x + 8, a.y + 14, a.x + 5, a.y + 11, ink);
  p.line(a.x + 8, a.y + 14, a.x + 11, a.y + 11, ink);
  p.line(a.x + 2, a.y + 8, a.x + 5, a.y + 5, ink);
  p.line(a.x + 2, a.y + 8, a.x + 5, a.y + 11, ink);
  p.line(a.x + 14, a.y + 8, a.x + 11, a.y + 5, ink);
  p.line(a.x + 14, a.y + 8, a.x + 11, a.y + 11, ink);
}

void icon_rotate(Painter& p, const Rect2D& a, uint32_t ink) {   // an arc with an arrow head
  p.line(a.x + 4, a.y + 5, a.x + 8, a.y + 2, ink);
  p.line(a.x + 8, a.y + 2, a.x + 12, a.y + 5, ink);
  p.line(a.x + 12, a.y + 5, a.x + 13, a.y + 9, ink);
  p.line(a.x + 13, a.y + 9, a.x + 11, a.y + 12, ink);
  p.line(a.x + 11, a.y + 12, a.x + 7, a.y + 14, ink);
  p.line(a.x + 7, a.y + 14, a.x + 3, a.y + 12, ink);
  p.line(a.x + 4, a.y + 5, a.x + 4, a.y + 9, ink);
  p.line(a.x + 4, a.y + 5, a.x + 8, a.y + 5, ink);
}

void icon_scale(Painter& p, const Rect2D& a, uint32_t ink) {   // a small box and a big box
  p.outline({a.x + 2, a.y + 10, 4, 4}, ink);
  p.outline({a.x + 9, a.y + 2, 5, 5}, ink);
  p.line(a.x + 5, a.y + 10, a.x + 10, a.y + 5, ink);
  p.line(a.x + 7, a.y + 5, a.x + 10, a.y + 5, ink);
  p.line(a.x + 10, a.y + 5, a.x + 10, a.y + 8, ink);
}

struct ToolDef {
  const char* name;
  ToolIcon icon;
};
const ToolDef kTools[] = {{"Select", icon_select}, {"Move", icon_move}, {"Rotate", icon_rotate}, {"Scale", icon_scale}};

bool append_short(String* out, float value, int decimals) {
  if (!out) return false;
  if (!(value == value) || value > 9999.0f || value < -9999.0f) value = 0;
  const int64_t scale = decimals == 2 ? 100 : 10;
  int64_t scaled = static_cast<int64_t>(value * static_cast<float>(scale) + (value >= 0 ? 0.5f : -0.5f));
  if (scaled < 0) {
    if (!out->push_back('-')) return false;
    scaled = -scaled;
  }
  if (!out->append_uint(static_cast<uint64_t>(scaled / scale)) || !out->push_back('.')) return false;
  const uint64_t frac = static_cast<uint64_t>(scaled % scale);
  char digits[2] = {static_cast<char>('0' + (decimals == 2 ? frac / 10 : frac)), static_cast<char>('0' + (decimals == 2 ? frac % 10 : 0))};
  return out->append(StringView(digits, decimals == 2 ? 2 : 1));
}

// Loads external resources a model refers to (glTF buffer.uri) from the disk, beside the model file.
class FsResourceLoader final : public model3d::ResourceLoader {
 public:
  FsResourceLoader(filesystem::IFileSystem& fs, StringView directory, allocators::IAllocator& allocator)
      : fs_(fs), directory_(allocator), allocator_(allocator), ready_(directory_.assign(directory)) {}
  bool ready() const { return ready_; }
  bool load(StringView uri, String* out) override {
    if (!ready_ || !out) return false;
    String path(allocator_);
    if (!path.assign(uri.starts_with('/') ? uri : directory_.view()) || (uri.starts_with('/') ? false : !path.append(uri))) return false;
    UniquePointer<IFile> file;
    if (fs_.open_file(path.view(), OpenMode::Read, &file) != Status::Ok) return false;
    const uint64_t size = file->size();
    if (size > ModelEditor::kMaxFileBytes) return false;
    ArrayView<uint8_t> bytes = allocate_view<uint8_t>(allocator_, size ? size : 1);
    uint64_t got = 0;
    const Status status = bytes.empty() ? Status::OutOfMemory : size ? file->read(0, bytes.first(size), &got) : Status::Ok;
    file.reset();
    bool ok = status == Status::Ok && got == size && out->reserve(got);
    if (ok && got) ok = out->append(StringView(reinterpret_cast<const char*>(bytes.data()), got));
    release_view(allocator_, bytes);
    return ok;
  }

 private:
  filesystem::IFileSystem& fs_;
  String directory_;
  allocators::IAllocator& allocator_;
  bool ready_ = false;
};

}  // namespace

ModelEditor::ModelEditor(allocators::IAllocator& allocator)
    : DocumentFrame(allocator, "3D Editor", "Model", &g_models),
      menu_(allocator),
      side_panel_(allocator),
      props_panel_(allocator),
      objects_label_(allocator),
      props_title_(allocator),
      position_label_(allocator),
      rotation_label_(allocator),
      scale_label_(allocator),
      outliner_(allocator),
      tools_(allocator),
      viewport_(allocator),
      view_menu_(allocator),
      status_bar_(allocator),
      status_(allocator),
      info_(allocator),
      scene_(allocator) {
  set_bounds({50, 30, 900, 620});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);

  // --- Menus
  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(Handler::immediate(&ModelEditor::on_menu_opening, this));
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("New", {&ModelEditor::on_new, this}, "Ctrl+N");
    open_item_ = file->add_item("Open...", {&ModelEditor::on_open, this}, "Ctrl+O");
    save_item_ = file->add_item("Save", {&ModelEditor::on_save, this}, "Ctrl+S");
    save_as_item_ = file->add_item("Save As...", {&ModelEditor::on_save_as, this}, "Ctrl+Shift+S");
    file->add_separator();
    file->add_item("Exit", {&ModelEditor::on_exit, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    undo_item_ = edit->add_item("Undo", {&ModelEditor::on_undo, this}, "Ctrl+Z");
    redo_item_ = edit->add_item("Redo", {&ModelEditor::on_redo, this}, "Ctrl+Y");
    edit->add_separator();
    duplicate_item_ = edit->add_item("Duplicate", {&ModelEditor::on_duplicate, this}, "Ctrl+D");
    delete_item_ = edit->add_item("Delete", {&ModelEditor::on_delete, this}, "Del");
    edit->add_separator();
    deselect_item_ = edit->add_item("Deselect", {&ModelEditor::on_deselect, this}, "Esc");
  }
  if (Menu* view = menu_.add_menu("View")) {
    view_items_[0] = view->add_item("Perspective", {&ModelEditor::on_view_item<ViewPreset::Perspective>, this});
    view_items_[1] = view->add_item("Front", {&ModelEditor::on_view_item<ViewPreset::Front>, this});
    view_items_[2] = view->add_item("Top", {&ModelEditor::on_view_item<ViewPreset::Top>, this});
    view_items_[3] = view->add_item("Side", {&ModelEditor::on_view_item<ViewPreset::Side>, this});
    view->add_separator();
    wireframe_item_ = view->add_item("Wireframe", {&ModelEditor::on_toggle_wireframe, this});
    view->add_item("Frame All", {&ModelEditor::on_frame_all, this}, "Home");
  }
  if (Menu* add = menu_.add_menu("Add")) {
    add->add_item("Plane", {&ModelEditor::on_add_item<model3d::Primitive::Plane>, this});
    add->add_item("Cube", {&ModelEditor::on_add_item<model3d::Primitive::Cube>, this});
    add->add_item("UV Sphere", {&ModelEditor::on_add_item<model3d::Primitive::Sphere>, this});
    add->add_item("Cylinder", {&ModelEditor::on_add_item<model3d::Primitive::Cylinder>, this});
    add->add_item("Cone", {&ModelEditor::on_add_item<model3d::Primitive::Cone>, this});
    add->add_item("Torus", {&ModelEditor::on_add_item<model3d::Primitive::Torus>, this});
  }
  if (Menu* object = menu_.add_menu("Object")) reset_item_ = object->add_item("Reset Transform", {&ModelEditor::on_reset_transform, this});
  if (Menu* tools = menu_.add_menu("Tools")) {
    static constexpr void (*kChoose[kToolCount])(void*, Control&) = {&ModelEditor::on_tool_item<0>, &ModelEditor::on_tool_item<1>,
                                                                   &ModelEditor::on_tool_item<2>, &ModelEditor::on_tool_item<3>};
    const char* shortcuts[kToolCount] = {"", "G", "R", "S"};
    for (uint32_t i = 0; i < kToolCount; ++i) tool_items_[i] = tools->add_item(kTools[i].name, {kChoose[i], this}, shortcuts[i]);
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About 3D Editor", {&ModelEditor::on_about, this});

  // --- Side panel: the object list and the selected object's numbers.
  side_panel_.set_dock(DockStyle::Right);
  side_panel_.set_size(205, 0);
  side_panel_.set_padding(Insets::all(4));
  objects_label_.set_text("Objects:");
  objects_label_.set_dock(DockStyle::Top);
  objects_label_.set_size(0, 20);
  props_panel_.set_dock(DockStyle::Bottom);
  props_panel_.set_size(0, 86);
  props_panel_.set_style(PanelStyle::Sunken);
  props_panel_.set_padding(Insets::all(3));
  props_title_.set_dock(DockStyle::Top);
  props_title_.set_size(0, 18);
  position_label_.set_dock(DockStyle::Top);
  position_label_.set_size(0, 17);
  rotation_label_.set_dock(DockStyle::Top);
  rotation_label_.set_size(0, 17);
  scale_label_.set_dock(DockStyle::Top);
  scale_label_.set_size(0, 17);
  props_panel_.add(&props_title_);
  props_panel_.add(&position_label_);
  props_panel_.add(&rotation_label_);
  props_panel_.add(&scale_label_);
  outliner_.set_dock(DockStyle::Fill);
  outliner_.set_view_mode(ViewMode::Details);
  outliner_.add_column("Object", 170);
  outliner_.on_selection_changed({&ModelEditor::on_outliner_selection, this});
  side_panel_.add(&objects_label_);
  side_panel_.add(&props_panel_);
  side_panel_.add(&outliner_);   // Fill goes last

  // --- The tools at the left and the view.
  tools_.set_columns(1);
  for (const ToolDef& t : kTools) tools_.add_tool(t.name, t.icon);
  tools_.set_dock(DockStyle::Left);
  tools_.set_size(tools_.content_size().width, 0);
  tools_.on_selection_changed({&ModelEditor::on_tool, this});
  tools_.on_hover_changed({&ModelEditor::on_tool_hover, this});

  ctx_wireframe_ = view_menu_.add_item("Wireframe", {&ModelEditor::on_toggle_wireframe, this});
  view_menu_.add_separator();
  ctx_duplicate_ = view_menu_.add_item("Duplicate", {&ModelEditor::on_duplicate, this}, "Ctrl+D");
  ctx_delete_ = view_menu_.add_item("Delete", {&ModelEditor::on_delete, this}, "Del");
  ctx_reset_ = view_menu_.add_item("Reset Transform", {&ModelEditor::on_reset_transform, this});
  view_menu_.add_separator();
  view_menu_.add_item("Perspective", {&ModelEditor::on_view_item<ViewPreset::Perspective>, this});
  view_menu_.add_item("Front", {&ModelEditor::on_view_item<ViewPreset::Front>, this});
  view_menu_.add_item("Top", {&ModelEditor::on_view_item<ViewPreset::Top>, this});
  view_menu_.add_item("Side", {&ModelEditor::on_view_item<ViewPreset::Side>, this});
  view_menu_.add_item("Frame All", {&ModelEditor::on_frame_all, this}, "Home");
  view_menu_.on_opening(Handler::immediate(&ModelEditor::on_view_menu_opening, this));
  viewport_.set_context_menu(&view_menu_);
  viewport_.set_dock(DockStyle::Fill);
  viewport_.set_scene(&scene_);
  viewport_.on_selection_changed({&ModelEditor::on_viewport_selection, this});
  viewport_.on_scene_changed({&ModelEditor::on_viewport_changed, this});
  viewport_.on_tool_changed({&ModelEditor::on_tool_changed, this});

  // --- The status bar.
  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  info_.set_dock(DockStyle::Right);
  info_.set_size(220, 0);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&info_);
  status_bar_.add(&status_);

  add(&menu_);
  add(&status_bar_);
  add(&side_panel_);
  add(&tools_);
  add(&viewport_);   // Fill goes last

  // A new model starts with one cube, like Blender.
  if (scene_.add_primitive(model3d::Primitive::Cube)) {
    scene_.forget_history();
    scene_.select(0);
  }
  viewport_.reset_camera();
  viewport_.frame_all();
  sync_scene(true);
  say("Add objects from the Add menu, then pick and drag them in the view.");
}

// --- State ---------------------------------------------------------------------------------

void ModelEditor::refresh_outliner() {
  updating_outliner_ = true;
  outliner_.clear_items();
  for (uint64_t i = 0; i < scene_.object_count(); ++i) {
    const model3d::Object3D* object = scene_.object(i);
    if (!object) continue;
    const StringView cell = object->name.view();
    (void)outliner_.add_item(&cell, 1, ItemIcon::File);
  }
  const int32_t selected = scene_.selected_index();
  outliner_.select_item(selected >= 0 && static_cast<uint64_t>(selected) < scene_.object_count() ? selected : -1);
  updating_outliner_ = false;
}

void ModelEditor::update_properties() {
  const model3d::Object3D* object = scene_.selected_object();
  if (!object) {
    props_title_.set_text("No selection");
    position_label_.set_text("");
    rotation_label_.set_text("");
    scale_label_.set_text("");
    return;
  }
  String title(allocator()), text(allocator());
  title.assign("Selected: ");
  title.append(object->name.view());
  props_title_.set_text(title.view());
  text.clear();
  text.append("Pos: ");
  append_short(&text, object->position.x, 2);
  text.append(", ");
  append_short(&text, object->position.y, 2);
  text.append(", ");
  append_short(&text, object->position.z, 2);
  position_label_.set_text(text.view());
  text.clear();
  text.append("Rot: ");
  append_short(&text, object->rotation.x, 1);
  text.append(", ");
  append_short(&text, object->rotation.y, 1);
  text.append(", ");
  append_short(&text, object->rotation.z, 1);
  rotation_label_.set_text(text.view());
  text.clear();
  text.append("Scale: ");
  append_short(&text, object->scale.x, 2);
  text.append(", ");
  append_short(&text, object->scale.y, 2);
  text.append(", ");
  append_short(&text, object->scale.z, 2);
  scale_label_.set_text(text.view());
}

void ModelEditor::update_info() {
  update_properties();
  const model3d::Object3D* object = scene_.selected_object();
  String text(allocator());
  if (object) {
    text.append(object->name.view());
    text.append(" - ");
    text.append_uint(object->mesh.vertex_count());
    text.append(" vertices, ");
    text.append_uint(object->mesh.face_count());
    text.append(" faces");
  } else {
    text.append_uint(scene_.object_count());
    text.append(scene_.object_count() == 1 ? " object" : " objects");
    text.append(", nothing selected");
  }
  info_.set_text(text.view());
}

void ModelEditor::update_menus() {
  const bool has_selection = scene_.selected_object() != nullptr;
  if (open_item_) open_item_->set_enabled(can_open());
  if (save_item_) save_item_->set_enabled(can_save());
  if (save_as_item_) save_as_item_->set_enabled(can_open());
  if (undo_item_) undo_item_->set_enabled(scene_.can_undo());
  if (redo_item_) redo_item_->set_enabled(scene_.can_redo());
  if (duplicate_item_) duplicate_item_->set_enabled(has_selection && scene_.object_count() < model3d::kMaxObjects);
  if (delete_item_) delete_item_->set_enabled(has_selection);
  if (deselect_item_) deselect_item_->set_enabled(has_selection);
  if (reset_item_) reset_item_->set_enabled(has_selection);
  if (wireframe_item_) wireframe_item_->set_checked(viewport_.wireframe());
  const int32_t preset = static_cast<int32_t>(viewport_.view_preset());
  for (int i = 0; i < 4; ++i)
    if (view_items_[i]) view_items_[i]->set_checked(i == preset);
  const int32_t tool = static_cast<int32_t>(viewport_.tool());
  for (uint32_t i = 0; i < kToolCount; ++i)
    if (tool_items_[i]) tool_items_[i]->set_checked(static_cast<int32_t>(i) == tool);
  if (ctx_wireframe_) ctx_wireframe_->set_checked(viewport_.wireframe());
  if (ctx_duplicate_) ctx_duplicate_->set_enabled(has_selection && scene_.object_count() < model3d::kMaxObjects);
  if (ctx_delete_) ctx_delete_->set_enabled(has_selection);
  if (ctx_reset_) ctx_reset_->set_enabled(has_selection);
}

void ModelEditor::sync_scene(bool rebuild_list) {
  if (rebuild_list) refresh_outliner();
  update_info();
  update_menus();
  viewport_.refresh();
}

// --- Commands ------------------------------------------------------------------------------

bool ModelEditor::start_new() {
  scene_.clear();
  if (scene_.add_primitive(model3d::Primitive::Cube)) {
    scene_.forget_history();
    scene_.select(0);
  }
  modified_ = false;
  name_new_document();
  viewport_.reset_camera();
  viewport_.frame_all();
  sync_scene(true);
  say("New model.");
  return true;
}

bool ModelEditor::new_model() {
  if (!ready_for(Next::New)) return false;
  return start_new();
}

void ModelEditor::add_primitive(model3d::Primitive kind) {
  if (!scene_.add_primitive(kind)) {
    say(scene_.object_count() >= model3d::kMaxObjects ? "The model already has as many objects as it can hold."
                                                      : "The object could not be added: there is not enough memory.");
    return;
  }
  modified_ = true;
  sync_scene(true);
  String message(allocator());
  const model3d::Object3D* object = scene_.selected_object();
  if (object) format_message(&message, "Added %1.", object->name.view());
  say(message.view());
}

bool ModelEditor::delete_selected() {
  if (!scene_.delete_selected()) {
    say("There is nothing to delete.");
    return false;
  }
  modified_ = true;
  sync_scene(true);
  say("Deleted the object.");
  return true;
}

bool ModelEditor::duplicate_selected() {
  if (!scene_.duplicate_selected()) {
    say(scene_.selected_object() ? "The model already has as many objects as it can hold." : "Select an object to duplicate.");
    return false;
  }
  modified_ = true;
  sync_scene(true);
  say("Duplicated the object.");
  return true;
}

bool ModelEditor::reset_transform() {
  if (!scene_.reset_transform()) {
    say(scene_.selected_object() ? "The object is already at its original position, rotation and scale." : "Select an object first.");
    return false;
  }
  modified_ = true;
  sync_scene(false);
  say("Reset the object's position, rotation and scale.");
  return true;
}

void ModelEditor::deselect() {
  if (scene_.selected_index() < 0) return;
  scene_.select(-1);
  viewport_.refresh();
  updating_outliner_ = true;
  outliner_.select_item(-1);
  updating_outliner_ = false;
  update_info();
  update_menus();
}

void ModelEditor::undo() {
  if (!scene_.undo()) {
    say("Nothing to undo.");
    return;
  }
  modified_ = true;
  sync_scene(true);
  say("Undone.");
}

void ModelEditor::redo() {
  if (!scene_.redo()) {
    say("Nothing to redo.");
    return;
  }
  modified_ = true;
  sync_scene(true);
  say("Redone.");
}

void ModelEditor::set_tool(ViewportTool tool) {
  viewport_.set_tool(tool);
  update_menus();
}

void ModelEditor::apply_tool(ViewportTool tool) {
  if (viewport_.tool() != tool) viewport_.set_tool(tool);
  if (tools_.selected_tool() != static_cast<int32_t>(tool)) tools_.select_tool(static_cast<int32_t>(tool));
  update_menus();
}

// --- Files ---------------------------------------------------------------------------------

void ModelEditor::carry_out(Next next, StringView path) {
  if (next == Next::New) start_new();
  else if (next == Next::Open) show_open_dialog();
  else if (next == Next::OpenFile) read_model(path);
}

bool ModelEditor::read_model(StringView requested) {
  if (!fs_) return false;
  String path(allocator());
  if (!normalize(requested, &path) || path.empty()) return false;
  const StringView name = name_of(path.view());
  UniquePointer<IFile> file;
  Status status = fs_->open_file(path.view(), OpenMode::Read, &file);
  if (status != Status::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  const uint64_t size = file->size();
  if (size > kMaxFileBytes) {
    file.reset();
    notify(NoticeKind::Error, "\"%1\" is too large for 3D Editor, which opens models of up to 64 MB. Open it with another program.", name);
    return false;
  }
  ArrayView<uint8_t> bytes = allocate_view<uint8_t>(allocator(), size ? size : 1);
  uint64_t got = 0;
  status = bytes.empty() ? Status::OutOfMemory : size ? file->read(0, bytes.first(size), &got) : Status::Ok;
  file.reset();
  String text(allocator());
  bool ok = status == Status::Ok && text.reserve(got);
  if (ok && got) ok = text.append(StringView(reinterpret_cast<const char*>(bytes.data()), got));
  release_view(allocator(), bytes);
  if (!ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status == Status::Ok ? Status::OutOfMemory : status, false));
    return false;
  }
  String directory(allocator());
  {
    const StringView full_path = path.view();
    uint64_t slash = full_path.size();
    while (slash > 0 && full_path[slash - 1] != '/') --slash;
    if (!directory.assign(full_path.substr(0, slash == 0 ? 0 : slash))) [[unlikely]] {
      notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(Status::OutOfMemory, false));
      return false;
    }
    if (directory.empty()) (void)directory.assign("/");
  }
  FsResourceLoader loader(*fs_, directory.view(), allocator());
  String error(allocator());
  const bool parsed = loader.ready() && scene_.import_model(path.view(), text.view(), &error, &loader);
  if (!parsed) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name,
           !loader.ready() ? StringView("Not enough memory to open the model.")
                           : error.empty() ? StringView("The file is not a model the editor can read.") : error.view());
    return false;
  }
  String saved(allocator());
  if (!saved.assign(path.view())) [[unlikely]] {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(Status::OutOfMemory, false));
    return false;
  }
  name_document(saved.view());
  modified_ = false;
  viewport_.frame_all();
  sync_scene(true);
  String message(allocator());
  format_message(&message, "Opened \"%1\".", name);
  say(message.view());
  return true;
}

bool ModelEditor::write_model(StringView requested) {
  String path(allocator());
  if (!fs_ || !path.assign(requested) || path.empty()) {
    save_abandoned();
    if (!fs_) say("There is no disk to save models on.");
    return false;
  }
  if (!ends_with_ci(path.view(), ".tc3d") && !ends_with_ci(path.view(), ".obj")) {
    if (!path.append(".tc3d")) [[unlikely]] {
      save_abandoned();
      return false;
    }
  }
  const StringView name = name_of(path.view());
  String text(allocator());
  const bool encoded = scene_.export_model(path.view(), &text);
  if (!encoded) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name, file_advice(Status::OutOfMemory, true));
    return false;
  }
  UniquePointer<IFile> file;
  Status status = fs_->open_file(path.view(), OpenMode::CreateTruncate, &file);
  uint64_t written = 0;
  if (status == Status::Ok && !text.empty())
    status = file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()), &written);
  if (status == Status::Ok && written != text.size()) status = Status::NoSpace;
  if (status == Status::Ok) status = file->flush();
  file.reset();
  if (status != Status::Ok) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name, file_advice(status, true));
    return false;
  }
  fs_->flush();
  String saved(allocator());
  if (!saved.assign(path.view())) [[unlikely]] {
    save_abandoned();
    return false;
  }
  name_document(saved.view());
  modified_ = false;
  sync_scene(false);
  String message(allocator());
  format_message(&message, "Saved \"%1\".", document_name());
  say(message.view());
  document_saved();   // (what waited for the save - New, Open, closing - goes ahead)
  return true;
}

bool ModelEditor::open_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested, &path) || path.empty()) return false;
  if (!ready_for(Next::OpenFile, path.view())) return false;
  return read_model(path.view());
}

bool ModelEditor::save_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested.empty() ? this->path() : requested, &path) || path.empty()) {
    ask_save_as();   // nowhere to save to yet: the same as Save As
    return false;
  }
  return write_model(path.view());
}

void ModelEditor::show_open_dialog() {
  if (!can_open() || !manager()) return;
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, ".tc3d", false, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Open", kModelFilters, kModelFilterCount, start.view(), {&ModelEditor::on_open_picked, this}))
    say("The Open dialog is already open for another window.");
}

void ModelEditor::ask_open() {
  if (!can_open() || !manager()) return;   // (the menu item is disabled then)
  if (ready_for(Next::Open)) show_open_dialog();
}

void ModelEditor::ask_save_as() {
  if (!can_open() || !manager()) {
    save_abandoned();
    return;
  }
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, ".tc3d", true, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Save As", kModelFilters, kModelFilterCount, start.view(), {&ModelEditor::on_save_picked, this})) {
    save_abandoned();
    say("The Save As dialog is already open for another window.");
  }
}

void ModelEditor::on_open_picked(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  if (e->dialog_->accepted()) e->read_model(e->dialog_->selected_path());   // (the unsaved changes were dealt with before the dialog opened)
}

void ModelEditor::on_save_picked(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  if (e->dialog_->accepted()) e->write_model(e->dialog_->selected_path());
  else e->save_abandoned();
}

// --- Events --------------------------------------------------------------------------------

void ModelEditor::on_new(void* self, Control&) { static_cast<ModelEditor*>(self)->new_model(); }
void ModelEditor::on_open(void* self, Control&) { static_cast<ModelEditor*>(self)->ask_open(); }
void ModelEditor::on_save(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  if (e->can_save()) e->save_file();
}
void ModelEditor::on_save_as(void* self, Control&) { static_cast<ModelEditor*>(self)->ask_save_as(); }
void ModelEditor::on_exit(void* self, Control&) { static_cast<ModelEditor*>(self)->exit_requested(); }
void ModelEditor::on_undo(void* self, Control&) { static_cast<ModelEditor*>(self)->undo(); }
void ModelEditor::on_redo(void* self, Control&) { static_cast<ModelEditor*>(self)->redo(); }
void ModelEditor::on_duplicate(void* self, Control&) { static_cast<ModelEditor*>(self)->duplicate_selected(); }
void ModelEditor::on_delete(void* self, Control&) { static_cast<ModelEditor*>(self)->delete_selected(); }
void ModelEditor::on_deselect(void* self, Control&) { static_cast<ModelEditor*>(self)->deselect(); }
void ModelEditor::on_reset_transform(void* self, Control&) { static_cast<ModelEditor*>(self)->reset_transform(); }

void ModelEditor::on_toggle_wireframe(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  e->viewport_.set_wireframe(!e->viewport_.wireframe());
  e->update_menus();
  e->update_info();
  e->say(e->viewport_.wireframe() ? "Wireframe view." : "Solid view.");
}

void ModelEditor::on_frame_all(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  e->viewport_.frame_all();
  e->say("Framed all objects.");
}

void ModelEditor::on_about(void* self, Control&) {
  static_cast<ModelEditor*>(self)->show_about(
      "3D Editor builds simple 3D models from primitives - planes, cubes, spheres, cylinders, cones and tori. Add them from the Add menu, pick them in "
      "the view, and move, rotate or scale them with the tools. Save models as 3D Editor projects (.tc3d), Wavefront OBJ (.obj), STL (.stl), "
      "PLY (.ply), glTF 2.0 (.gltf, .glb), COLLADA (.dae), X3D (.x3d) or 3MF (.3mf) and open them again later.");
}

void ModelEditor::on_menu_opening(void* self, Control&) { static_cast<ModelEditor*>(self)->update_menus(); }
void ModelEditor::on_view_menu_opening(void* self, Control&) { static_cast<ModelEditor*>(self)->update_menus(); }

void ModelEditor::on_tool(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  const int32_t selected = e->tools_.selected_tool();
  if (selected < 0) return;
  e->apply_tool(static_cast<ViewportTool>(selected));
  e->say(e->tools_.tool_name(static_cast<uint32_t>(selected)));
}

void ModelEditor::on_tool_hover(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  const int32_t hovered = e->tools_.hovered_tool();
  if (hovered >= 0) e->say(e->tools_.tool_name(static_cast<uint32_t>(hovered)));
}

void ModelEditor::on_tool_changed(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  if (e->tools_.selected_tool() != static_cast<int32_t>(e->viewport_.tool())) e->tools_.select_tool(static_cast<int32_t>(e->viewport_.tool()));
  e->update_menus();
}

void ModelEditor::on_outliner_selection(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  if (e->updating_outliner_) return;
  const int32_t item = e->outliner_.selected_item();
  e->scene_.select(item);
  e->viewport_.refresh();
  e->update_info();
  e->update_menus();
}

void ModelEditor::on_viewport_selection(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  e->updating_outliner_ = true;
  const int32_t selected = e->scene_.selected_index();
  e->outliner_.select_item(selected >= 0 && static_cast<uint64_t>(selected) < e->scene_.object_count() ? selected : -1);
  e->updating_outliner_ = false;
  e->update_info();
  e->update_menus();
}

void ModelEditor::on_viewport_changed(void* self, Control&) {
  auto* e = static_cast<ModelEditor*>(self);
  e->modified_ = true;
  e->update_info();
  e->update_menus();
}

bool ModelEditor::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  if (args.modifiers & hardware::modifier::kControl) {
    switch (args.usage) {
      case key::kA + 13: new_model(); return true;   // N
      case key::kA + 14: ask_open(); return true;    // O
      case key::kA + 18:                             // S
        if (args.modifiers & hardware::modifier::kShift) ask_save_as();
        else if (can_save()) save_file();
        return true;
      case key::kA + 25:                             // Z, and Shift+Z is Redo as Ctrl+Y is
        if (args.modifiers & hardware::modifier::kShift) redo();
        else undo();
        return true;
      case key::kA + 24: redo(); return true;        // Y
      case key::kA + 3: duplicate_selected(); return true;   // D
      default: break;
    }
    return false;
  }
  if (!args.modifiers) {
    if (args.usage == key::kDelete) {
      delete_selected();
      return true;
    }
    if (args.usage == key::kEscape) {
      deselect();
      return true;
    }
    const bool view_focused = !window() || window()->focus() == &viewport_ || window()->focus() == this;
    if (view_focused) {
      switch (args.usage) {
        case key::kA + 6: apply_tool(ViewportTool::Move); say("Move tool: drag the selected object."); return true;     // G
        case key::kA + 17: apply_tool(ViewportTool::Rotate); say("Rotate tool: drag the selected object."); return true;   // R
        case key::kA + 18: apply_tool(ViewportTool::Scale); say("Scale tool: drag the selected object."); return true;     // S
        default: break;
      }
    }
  }
  return Frame::on_key(args);
}

}  // namespace desktop
