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

// A tree of items: nodes with text, an icon and a number the program can put in them (the tag), nested to any depth. A node with children has a
// small box before it that shows "+" when it is closed and "-" when it is open; clicking the box (or Right / Left, Enter or Space on the selected node)
// opens and closes it. One node is selected: click it, or use Up / Down (through the nodes that are shown), Left (close it, or go to its parent),
// Right (open it, or go to its first child), Home, End, Page Up and Page Down. The mouse wheel scrolls, and a scroll bar shows when the tree is
// taller than the control. A right click selects the node under the pointer and opens the context menu of that node - set with set_node_menu();
// a node without one has no menu, so one tree can carry different commands for different places. (The control's own context menu, if any, is
// what the window finds first and must be set to something - any of the node menus will do - for right clicks to get here.)
//
// A tree whose branches are fetched when they are wanted (folders of a server, the tables of a database) marks a node with set_has_children(): it has
// its box though nothing is in it yet. When the user opens such a node on_opened() fires; the program asks unfilled_node() which nodes are open
// and still empty, adds their children, and clears the mark of one that turned out to have none. remove_children() empties a node again.
// A node that stands for something to open (set_activatable) fires on_activated() for a double click or Enter instead of opening and closing.
#pragma once
#include "Gui/Control.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace gui {

class TreeView : public Control {
 public:
  static constexpr int32_t kBorder = 2, kRowHeight = 18, kIndent = 18, kBox = 9, kIconSize = 16;

  explicit TreeView(allocators::IAllocator& allocator);

  static constexpr uint64_t kDoubleClickUs = 500000;

  // --- Building the tree. Nodes are numbered from 0 in the order they were added; a node keeps its number until it is removed or clear() is
  // called. (The number of a removed node is used again.)
  void clear();
  // Adds a node as the last child of `parent` (-1: at the top). Returns its number, or -1 if `parent` does not exist or memory ran out.
  int32_t add_node(int32_t parent, StringView text, uint32_t tag = 0, ItemIcon icon = ItemIcon::File);
  // Takes away everything below a node (-1: all nodes), or the node as well. A selection that was in it goes to the nearest node that is left.
  void remove_children(int32_t node);
  void remove_node(int32_t node);
  // Many changes in a row: the rows are worked out once, at the end_update() that matches the first begin_update().
  void begin_update() { UiGuard lock(this); ++updating_; }
  void end_update();
  uint32_t node_count() const { return static_cast<uint32_t>(nodes_.count() - free_.count()); }
  StringView node_text(int32_t node) const { return valid(node) ? nodes_[static_cast<uint64_t>(node)].text.view() : StringView(); }
  void set_node_text(int32_t node, StringView text);
  uint32_t node_tag(int32_t node) const { return valid(node) ? nodes_[static_cast<uint64_t>(node)].tag : 0; }
  void set_node_tag(int32_t node, uint32_t tag) { UiGuard lock(this); if (valid(node)) nodes_[static_cast<uint64_t>(node)].tag = tag; }
  // A few quiet words after the text of a node (the type of a column).
  void set_node_note(int32_t node, StringView note);
  StringView node_note(int32_t node) const { return valid(node) ? nodes_[static_cast<uint64_t>(node)].note.view() : StringView(); }
  void set_node_icon(int32_t node, ItemIcon icon) { UiGuard lock(this); if (valid(node)) nodes_[static_cast<uint64_t>(node)].icon = icon; invalidate(); }
  int32_t parent_of(int32_t node) const { return valid(node) ? nodes_[static_cast<uint64_t>(node)].parent : -1; }
  // The number of children of a node (-1: of the top level) and the child at `index`.
  uint32_t child_count(int32_t node) const;
  int32_t child_at(int32_t node, uint32_t index) const;

  // --- Opening and closing
  bool expanded(int32_t node) const { return valid(node) && nodes_[static_cast<uint64_t>(node)].expanded; }
  void set_expanded(int32_t node, bool expanded);
  void expand_all();
  // The node has children that are not there yet (see above), or no longer does.
  void set_has_children(int32_t node, bool has);
  bool has_children(int32_t node) const { return valid(node) && openable(nodes_[static_cast<uint64_t>(node)]); }
  // Fires when a node with set_has_children() and no children was opened.
  void on_opened(Handler handler) { UiGuard lock(this); opened_ = handler; }
  // The first node that is shown open, has set_has_children() and no children; -1 for none.
  int32_t unfilled_node() const;
  // A double click on the node, or Enter, fires on_activated() (the node is then the selected one). Double clicks need the clock (microseconds of uptime).
  void set_activatable(int32_t node, bool activatable) { UiGuard lock(this); if (valid(node)) nodes_[static_cast<uint64_t>(node)].activatable = activatable; }
  void on_activated(Handler handler) { UiGuard lock(this); activated_ = handler; }
  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }

  // --- Selection (-1: none). select() opens the parents of the node and scrolls to it; the handler fires when the selection changes.
  int32_t selected() const { return selected_; }
  void select(int32_t node);
  void on_selection_changed(Handler handler) { UiGuard lock(this); selection_changed_ = handler; }

  // --- Context menu
  // The menu a right click on the node opens (nullptr: none). The menu must outlive the tree.
  void set_node_menu(int32_t node, ContextMenu* menu);
  ContextMenu* node_menu(int32_t node) const { return valid(node) ? nodes_[static_cast<uint64_t>(node)].menu : nullptr; }
  bool accepts_context_menu(int32_t x, int32_t y) const override;
  void prepare_context_menu(int32_t x, int32_t y) override;

  // --- Geometry (for painting and tests): the nodes that are shown, from the top.
  uint32_t visible_count() const { return static_cast<uint32_t>(rows_.count()); }
  int32_t node_at_row(uint32_t row) const { return row < rows_.count() ? rows_[row] : -1; }
  // Where a node is (this control's coordinates); false if it is not shown (inside a closed node, or scrolled out) or does not exist.
  bool node_rect(int32_t node, Rect2D* out) const;
  // The box that opens and closes a node (false: it has no children or is not shown).
  bool box_rect(int32_t node, Rect2D* out) const;
  int32_t node_at(int32_t x, int32_t y) const;   // -1 for none

  bool focusable() const override { return true; }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;
  void describe(ControlDescription* out) const override;
  void reveal_part(uint32_t key) override { ensure_visible(static_cast<int32_t>(key)); }

 private:
  struct Node {
    explicit Node(allocators::IAllocator& allocator) : text(allocator), note(allocator) {}
    String text, note;
    int32_t parent = -1;
    uint32_t tag = 0;
    bool expanded = false;
    bool used = true;          // (false: removed, its number waits in free_)
    bool lazy = false;         // set_has_children()
    bool activatable = false;
    ContextMenu* menu = nullptr;
    ItemIcon icon = ItemIcon::File;
    int32_t depth = 0;
    int32_t first_child = -1, last_child = -1, next_sibling = -1;   // the children are a chain
    uint32_t child_total = 0;
  };

  bool valid(int32_t node) const { return node >= 0 && static_cast<uint64_t>(node) < nodes_.count() && nodes_[static_cast<uint64_t>(node)].used; }
  static bool openable(const Node& node) { return node.child_total > 0 || node.lazy; }
  void release_below(int32_t node);
  void rebuild_rows();
  void add_rows(int32_t node);
  int32_t row_of(int32_t node) const;
  int32_t page_rows() const;
  void update_scroll_bar();
  void ensure_visible(int32_t node);
  void set_selected(int32_t node);
  static void scroll_changed(void* self, Control&);

  List<Node> nodes_;
  List<int32_t> free_;     // the numbers of removed nodes
  uint32_t updating_ = 0;
  int32_t first_root_ = -1, last_root_ = -1;
  uint32_t root_total_ = 0;
  List<int32_t> rows_;     // the nodes shown, top to bottom
  int32_t selected_ = -1;
  int32_t top_row_ = 0;
  bool syncing_ = false;
  ScrollBar scroll_bar_;
  Handler selection_changed_, opened_, activated_;
  const uint64_t* clock_ = nullptr;
  int32_t last_click_ = -1;
  uint64_t last_click_us_ = 0;
};

}  // namespace gui
