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

}  // namespace

ComfyWorkflowEditor::ComfyWorkflowEditor(allocators::IAllocator& allocator)
    : Frame(allocator), allocator_(allocator), about_(allocator), value_label_(allocator), message_(allocator), list_(allocator), value_(allocator), save_(allocator), cancel_(allocator),
      path_(allocator), original_(allocator), problem_(allocator), parameters_(allocator) {
  set_title("Edit Workflow");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_padding(Insets::all(8));

  about_.set_text("Choose a value to change. Save writes it to the workflow file.");
  (void)list_.add_column("Node", 230);
  (void)list_.add_column("Parameter", 140);
  (void)list_.add_column("Value", 260);
  list_.set_view_mode(ViewMode::Details);
  list_.on_selection_changed(Handler::immediate(&ComfyWorkflowEditor::on_row, this));
  value_label_.set_text("Value:");
  value_.set_max_length(65536);
  value_.on_changed(Handler::immediate(&ComfyWorkflowEditor::on_value, this));
  save_.set_text("Save");
  save_.set_default(true);
  save_.on_click(Handler::immediate(&ComfyWorkflowEditor::on_save, this));
  cancel_.set_text("Cancel");
  cancel_.on_click(Handler::immediate(&ComfyWorkflowEditor::on_cancel, this));
  add(&about_);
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
  parameters_.clear();
  accepted_ = false, loading_ = false, shown_ = -1;
  files_ = &files;
  message_.set_text(StringView());
  if (!path_.assign(path)) {
    (void)problem_.assign("There is not enough memory.");
    return false;
  }
  if (!appman::read_text_file(files, allocator_, path_.view(), 32ull << 20, &original_)) {
    (void)problem_.assign("Could not read the workflow file.");
    return false;
  }
  String error(allocator_);
  if (!ai::comfy_list_parameters(allocator_, original_.view(), &parameters_, &error)) {
    problem_ = util::move(error);
    return false;
  }
  list_.clear_items();
  for (const ai::ComfyParameter& p : parameters_) {
    const StringView cells[] = {p.node.view(), p.name.view(), p.value.view()};
    if (list_.add_item(cells, 3, ItemIcon::File) < 0) break;
  }
  value_.set_enabled(parameters_.count() > 0);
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
    list_.select_item(parameters_.count() > 0 ? 0 : -1);
    win->set_focus(parameters_.count() > 0 ? static_cast<Control*>(&list_) : static_cast<Control*>(&cancel_));
  }
  return true;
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
  y -= 6 + editor_height;
  place(value_, rect(left, y, width, editor_height));
  value_.layout();
  y -= 4 + label_height;
  place(value_label_, rect(left, y, width, label_height));
  y -= 6;
  const int32_t list_top = top + label_height + 6;
  place(list_, rect(left, list_top, width, y - list_top));
  list_.layout();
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
}

void ComfyWorkflowEditor::commit_current() {
  if (shown_ < 0 || static_cast<uint64_t>(shown_) >= parameters_.count()) return;
  ai::ComfyParameter& p = parameters_[static_cast<uint64_t>(shown_)];
  const StringView text = value_.text();
  if (p.value == text) return;
  if (!p.value.assign(text)) return;
  (void)list_.set_item_text(static_cast<uint32_t>(shown_), 2, text);
}

void ComfyWorkflowEditor::load_current() {
  const int32_t i = list_.selected_item();
  shown_ = i >= 0 && static_cast<uint64_t>(i) < parameters_.count() ? i : -1;
  loading_ = true;
  if (shown_ >= 0) (void)value_.set_text(parameters_[static_cast<uint64_t>(shown_)].value.view());
  else (void)value_.set_text(StringView());
  loading_ = false;
  value_.set_enabled(shown_ >= 0);
  message_.set_text(StringView());
}

bool ComfyWorkflowEditor::save() {
  commit_current();
  if (!files_ || parameters_.count() == 0) return false;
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
