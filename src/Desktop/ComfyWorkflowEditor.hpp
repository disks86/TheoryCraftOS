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

// Edit Workflow: the values of a ComfyUI workflow file, changed beside the workflow's node diagram. The diagram shows the nodes the way ComfyUI
// does (colored group panels, node boxes with their values, wires between them); a node is chosen there (or with the arrow keys), and the list at
// the right shows that node's values. All values (with the All Values button or a click on empty canvas) shows every value of the workflow,
// including the nodes inside subgraphs. The box below the list shows the chosen value, to change. Save writes the workflow file and closes the
// dialog; Cancel, Escape or the close button leave the file as it was. A value that does not fit the place it is to take (a word for a number,
// a number for true or false) is not saved: the dialog stays open and says what is wrong. show() is given the handler to run once the dialog
// has closed.
#pragma once
#include "Ai/ComfyUI.hpp"
#include "Desktop/ComfyWorkflowDiagram.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/TextEditor.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Utility/String.hpp"

namespace desktop {

class ComfyWorkflowEditor : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 920, kHeight = 600;

  explicit ComfyWorkflowEditor(allocators::IAllocator& allocator);

  // Reads the workflow at `path` and opens the dialog modally. False if it is showing already, or if the file cannot be read as a workflow
  // (problem() says why).
  bool show(gui::WindowManager& manager, filesystem::IFileSystem& files, StringView path, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return accepted_; }
  StringView problem() const { return problem_.view(); }
  StringView path() const { return path_.view(); }

  ComfyWorkflowDiagram& diagram() { return diagram_; }
  const ComfyWorkflowDiagram& diagram() const { return diagram_; }
  gui::ListView& parameter_list() { return list_; }
  gui::TextEditor& value_editor() { return value_; }
  gui::Button& all_values_button() { return all_; }
  gui::Button& save_button() { return save_; }
  gui::Button& cancel_button() { return cancel_; }
  // What is shown above the list: the chosen node's name, or "All values".
  StringView values_title() const { return node_label_.text(); }
  // What is wrong with the value that was typed; empty if nothing is.
  StringView message() const { return message_.text(); }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_node(void* self, gui::Control&);
  static void on_all(void* self, gui::Control&);
  static void on_diagram_edit_started(void* self, gui::Control&);
  static void on_diagram_edit_changed(void* self, gui::Control&);
  static void on_row(void* self, gui::Control&);
  static void on_value(void* self, gui::Control&);
  static void on_save(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  void show_values(int32_t node, bool keep_selection);
  void sync_parameter_to_diagram(int32_t parameter);
  void select_parameter_row(int32_t parameter);
  void commit_current();
  void load_current();
  bool save();

  allocators::IAllocator& allocator_;
  filesystem::IFileSystem* files_ = nullptr;
  gui::Label about_, node_label_, value_label_, message_;
  ComfyWorkflowDiagram diagram_;
  gui::ListView list_;
  gui::TextEditor value_;
  gui::Button all_, save_, cancel_;
  String path_, original_, problem_;
  ai::ComfyDiagram graph_;
  List<ai::ComfyParameter> parameters_;
  List<int32_t> visible_;      // the parameter of each row of list_
  int32_t viewing_ = -1;      // the node whose values are listed, or -1 for all
  int32_t shown_ = -1;         // the parameter whose value is in value_
  bool accepted_ = false, loading_ = false;
};

}  // namespace desktop
