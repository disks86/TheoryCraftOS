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

#include "Desktop/ComfyWorkflowEditor.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;

namespace {

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) {
  return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)};
}

int32_t width_of(const Button& b) { return Button::standard_size_for(b.text()).width; }

StringView clipped(StringView text, uint64_t max_chars) {
  uint64_t chars = 0, at = 0;
  while (at < text.size() && chars < max_chars) {
    ++at;
    while (at < text.size() && (static_cast<uint8_t>(text[at]) & 0xC0) == 0x80) ++at;
    ++chars;
  }
  return text.first(at);
}

}  // namespace

ComfyWorkflowEditor::ComfyWorkflowEditor(allocators::IAllocator& allocator)
    : Frame(allocator), allocator_(allocator), about_(allocator), node_label_(allocator), value_label_(allocator), message_(allocator), diagram_(allocator), list_(allocator), value_(allocator),
      all_(allocator), save_(allocator), cancel_(allocator), path_(allocator), original_(allocator), problem_(allocator), graph_(allocator), parameters_(allocator), visible_(allocator) {
  set_title("Edit Workflow");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_padding(Insets::all(8));

  about_.set_text("Choose a node in the diagram to see its values. Save writes them to the workflow file.");
  node_label_.set_text("All values");
  diagram_.on_selection_changed(Handler::immediate(&ComfyWorkflowEditor::on_node, this));
  diagram_.on_edit_started(Handler::immediate(&ComfyWorkflowEditor::on_diagram_edit_started, this));
  diagram_.on_edit_changed(Handler::immediate(&ComfyWorkflowEditor::on_diagram_edit_changed, this));
  (void)list_.add_column("Node", 130);
  (void)list_.add_column("Parameter", 82);
  (void)list_.add_column("Value", 140);
  list_.set_view_mode(ViewMode::Details);
  list_.on_selection_changed(Handler::immediate(&ComfyWorkflowEditor::on_row, this));
  value_label_.set_text("Value:");
  value_.set_max_length(65536);
  value_.on_changed(Handler::immediate(&ComfyWorkflowEditor::on_value, this));
  all_.set_text("All Values");
  all_.on_click(Handler::immediate(&ComfyWorkflowEditor::on_all, this));
  save_.set_text("Save");
  save_.set_default(true);
  save_.on_click(Handler::immediate(&ComfyWorkflowEditor::on_save, this));
  cancel_.set_text("Cancel");
  cancel_.on_click(Handler::immediate(&ComfyWorkflowEditor::on_cancel, this));
  add(&about_);
  add(&diagram_);
  add(&node_label_);
  add(&all_);
  add(&list_);
  add(&value_label_);
  add(&value_);
  add(&message_);
  add(&save_);
  add(&cancel_);
}

bool ComfyWorkflowEditor::show(WindowManager& manager, filesystem::IFileSystem& files, StringView path, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  problem_.clear(), path_.clear(), original_.clear();
  parameters_.clear(), visible_.clear();
  accepted_ = false, loading_ = false, viewing_ = -1, shown_ = -1;
  files_ = &files;
  message_.set_text(StringView());
  diagram_.set_diagram(nullptr);
  if (!path_.assign(path)) {
    (void)problem_.assign("There is not enough memory.");
    return false;
  }
  if (!appman::read_text_file(files, allocator_, path_.view(), 32ull << 20, &original_)) {
    (void)problem_.assign("Could not read the workflow file.");
    return false;
  }
  String error(allocator_);
  if (!ai::comfy_workflow_diagram(allocator_, original_.view(), &graph_, &error)) {
    problem_ = util::move(error);
    return false;
  }
  if (!ai::comfy_list_parameters(allocator_, original_.view(), &parameters_, &error)) {
    problem_ = util::move(error);
    return false;
  }
  // The value rows of a diagram node are the node's values, in the same order.
  for (uint32_t ni = 0; ni < graph_.nodes.count(); ++ni) {
    ai::ComfyDiagramNode& node = graph_.nodes[ni];
    if (node.note) continue;
    uint32_t at = 0;
    for (uint64_t pi = 0; pi < parameters_.count() && at < node.row_count; ++pi) {
      if (parameters_[pi].node != node.label.view()) continue;
      graph_.rows[node.row_first + at].parameter = static_cast<int32_t>(pi);
      ++at;
    }
  }
  diagram_.set_diagram(&graph_);
  show_values(-1, false);
  if (parameters_.count() == 0) {
    save_.set_enabled(false);
    message_.set_text("This workflow has no values to edit.");
  } else {
    save_.set_enabled(true);
  }
  on_closed(result);
  const Rect2D all = manager.dialog_area();
  const int32_t x = (static_cast<int32_t>(all.width) - kWidth) / 2, y = (static_cast<int32_t>(all.height) - kHeight) / 3;
  set_bounds({all.x + (x > 0 ? x : 0), all.y + (y > 0 ? y : 0), static_cast<uint32_t>(kWidth), static_cast<uint32_t>(kHeight)});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus(parameters_.count() > 0 ? static_cast<Control*>(&list_) : static_cast<Control*>(&cancel_));
  }
  return true;
}

void ComfyWorkflowEditor::show_values(int32_t node, bool keep_selection) {
  const int32_t keep = keep_selection ? shown_ : -1;
  commit_current();
  list_.clear_items();
  visible_.clear();
  viewing_ = node;
  for (uint64_t i = 0; i < parameters_.count(); ++i) {
    if (node >= 0 && static_cast<uint64_t>(node) < graph_.nodes.count() && parameters_[i].node != graph_.nodes[static_cast<uint64_t>(node)].label.view()) continue;
    const ai::ComfyParameter& p = parameters_[i];
    const StringView cells[] = {p.node.view(), p.name.view(), p.value.view()};
    const int32_t row = list_.add_item(cells, 3, ItemIcon::File);
    if (row < 0 || !visible_.push_back(static_cast<int32_t>(i))) break;
  }
  if (node >= 0 && static_cast<uint64_t>(node) < graph_.nodes.count()) {
    String title(allocator_);
    (void)(title.assign("Values: ") && title.append(clipped(graph_.nodes[static_cast<uint64_t>(node)].label.view(), 46)));
    node_label_.set_text(title.view());
  } else {
    node_label_.set_text("All values");
  }
  all_.set_enabled(node >= 0);
  int32_t select = -1;
  if (visible_.count() > 0) {
    if (keep >= 0) {
      for (uint64_t r = 0; r < visible_.count(); ++r)
        if (visible_[r] == keep) select = static_cast<int32_t>(r);
    }
    if (select < 0) select = 0;
  }
  shown_ = -1;
  list_.select_item(select);
  if (visible_.count() == 0) {
    loading_ = true;
    (void)value_.set_text(StringView());
    loading_ = false;
    value_.set_enabled(false);
    message_.set_text(node >= 0 ? "This node has no values to edit." : StringView());
  } else {
    message_.set_text(StringView());
  }
}

void ComfyWorkflowEditor::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t left = area.x, top = area.y, width = static_cast<int32_t>(area.width), bottom = area.y + static_cast<int32_t>(area.height);
  place(about_, rect(left, top, width, 20));
  const int32_t editor_height = 3 * TextEditor::kLineHeight + 2 * (TextEditor::kBorder + TextEditor::kPad), row_height = Painter::kControlHeight, label_height = 20;
  const int32_t save_width = width_of(save_), cancel_width = width_of(cancel_);
  int32_t y = bottom - row_height;
  place(cancel_, rect(left + width - cancel_width, y, cancel_width, row_height));
  place(save_, rect(left + width - cancel_width - 8 - save_width, y, save_width, row_height));
  y -= 6 + label_height;
  place(message_, rect(left, y, width, label_height));
  const int32_t main_top = top + 20 + 6, main_bottom = y - 6;
  const int32_t pane_width = width - 12;
  const int32_t diagram_width = pane_width * 56 / 100;
  const int32_t right_x = left + diagram_width + 12, right_width = width - diagram_width - 12;
  place(diagram_, rect(left, main_top, diagram_width, main_bottom - main_top));
  diagram_.layout();
  const int32_t all_width = width_of(all_);
  place(all_, rect(right_x + right_width - all_width, main_top + (28 - row_height) / 2, all_width, row_height));
  place(node_label_, rect(right_x, main_top, right_width - all_width - 8, 28));
  const int32_t list_top = main_top + 28 + 6;
  int32_t vy = main_bottom - editor_height;
  place(value_, rect(right_x, vy, right_width, editor_height));
  value_.layout();
  vy -= 4 + label_height;
  place(value_label_, rect(right_x, vy, right_width, label_height));
  vy -= 4;
  place(list_, rect(right_x, list_top, right_width, vy - list_top));
  list_.layout();
}

void ComfyWorkflowEditor::on_node(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowEditor*>(self);
  UiGuard lock(d);
  d->show_values(d->diagram_.selected_node(), true);
}

void ComfyWorkflowEditor::on_all(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowEditor*>(self);
  UiGuard lock(d);
  d->diagram_.finish_edit(true);
  d->diagram_.clear_selection();      // (on_node then shows all values)
  if (d->viewing_ >= 0) d->show_values(-1, true);
}

void ComfyWorkflowEditor::on_diagram_edit_started(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowEditor*>(self);
  UiGuard lock(d);
  d->message_.set_text(StringView());
  d->select_parameter_row(d->diagram_.edit_parameter());
}

void ComfyWorkflowEditor::on_diagram_edit_changed(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowEditor*>(self);
  UiGuard lock(d);
  const int32_t p = d->diagram_.changed_parameter();
  if (p < 0 || static_cast<uint64_t>(p) >= d->parameters_.count()) return;
  const StringView text = d->diagram_.changed_value();
  if (!d->parameters_[static_cast<uint64_t>(p)].value.assign(text)) return;
  for (uint32_t row = 0; row < d->visible_.count(); ++row)
    if (d->visible_[row] == p) (void)d->list_.set_item_text(row, 2, text);
  if (d->shown_ == p) {
    d->loading_ = true;
    (void)d->value_.set_text(text);
    d->loading_ = false;
  }
  d->message_.set_text(StringView());
}

void ComfyWorkflowEditor::select_parameter_row(int32_t parameter) {
  for (uint32_t row = 0; row < visible_.count(); ++row) {
    if (visible_[row] != parameter) continue;
    list_.select_item(static_cast<int32_t>(row));
    if (shown_ != parameter) load_current();
    return;
  }
}

void ComfyWorkflowEditor::sync_parameter_to_diagram(int32_t parameter) {
  if (parameter < 0 || static_cast<uint64_t>(parameter) >= parameters_.count()) return;
  for (uint32_t ni = 0; ni < graph_.nodes.count(); ++ni) {
    const ai::ComfyDiagramNode& node = graph_.nodes[ni];
    for (uint32_t r = 0; r < node.row_count; ++r) {
      ai::ComfyDiagramRow& row = graph_.rows[node.row_first + r];
      if (row.parameter != parameter) continue;
      (void)row.value.assign(parameters_[static_cast<uint64_t>(parameter)].value.view());
      diagram_.invalidate();
      return;
    }
  }
}

void ComfyWorkflowEditor::on_row(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowEditor*>(self);
  UiGuard lock(d);
  d->commit_current();
  d->load_current();
}

void ComfyWorkflowEditor::on_value(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowEditor*>(self);
  if (d->loading_) return;
  UiGuard lock(d);
  d->message_.set_text(StringView());
  if (d->shown_ < 0 || static_cast<uint64_t>(d->shown_) >= d->parameters_.count()) return;
  // A value typed beside the diagram shows in the diagram at once too.
  if (!d->parameters_[static_cast<uint64_t>(d->shown_)].value.assign(d->value_.text())) return;
  for (uint32_t row = 0; row < d->visible_.count(); ++row)
    if (d->visible_[row] == d->shown_) (void)d->list_.set_item_text(row, 2, d->value_.text());
  d->sync_parameter_to_diagram(d->shown_);
}

void ComfyWorkflowEditor::commit_current() {
  if (shown_ < 0 || static_cast<uint64_t>(shown_) >= parameters_.count()) return;
  ai::ComfyParameter& p = parameters_[static_cast<uint64_t>(shown_)];
  const StringView text = value_.text();
  if (p.value == text) return;
  if (!p.value.assign(text)) return;
  for (uint32_t row = 0; row < visible_.count(); ++row)
    if (visible_[row] == shown_) (void)list_.set_item_text(row, 2, text);
}

void ComfyWorkflowEditor::load_current() {
  const int32_t row = list_.selected_item();
  const int32_t index = row >= 0 && static_cast<uint64_t>(row) < visible_.count() ? visible_[static_cast<uint64_t>(row)] : -1;
  shown_ = index >= 0 && static_cast<uint64_t>(index) < parameters_.count() ? index : -1;
  loading_ = true;
  if (shown_ >= 0) (void)value_.set_text(parameters_[static_cast<uint64_t>(shown_)].value.view());
  else (void)value_.set_text(StringView());
  loading_ = false;
  value_.set_enabled(shown_ >= 0);
  message_.set_text(StringView());
}

bool ComfyWorkflowEditor::save() {
  commit_current();
  if (!save_.enabled() || parameters_.count() == 0) return false;
  String text(allocator_), error(allocator_);
  if (!ai::comfy_save_parameters(allocator_, original_.view(), parameters_, &text, &error)) {
    message_.set_text(error.view());
    if (Window* win = window()) win->set_focus(&value_);
    return false;
  }
  if (!appman::write_text_file(*files_, path_.view(), text.view())) {
    message_.set_text("Could not write the workflow file.");
    return false;
  }
  accepted_ = true;
  close();
  return true;
}

void ComfyWorkflowEditor::on_save(void* self, Control&) { (void)static_cast<ComfyWorkflowEditor*>(self)->save(); }
void ComfyWorkflowEditor::on_cancel(void* self, Control&) { static_cast<ComfyWorkflowEditor*>(self)->close(); }

bool ComfyWorkflowEditor::on_key(const KeyArgs& args) {
  using namespace hardware;
  if ((args.modifiers & modifier::kControl) && args.usage == key::kA + ('s' - 'a')) {
    if (save_.enabled()) save_.click();
    return true;
  }
  if (args.usage == key::kEnter && save_.enabled()) {
    Window* win = window();
    if (!win || win->focus() != &value_) {
      save_.click();
      return true;
    }
  }
  return Frame::on_key(args);
}

}  // namespace desktop
