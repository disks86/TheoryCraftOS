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

#include "Database/Sqlite/BTree.hpp"

namespace database::sqlite {

Cursor::Cursor(BTree& tree) : tree_(tree), reader_(tree.allocator()), payload_(tree.allocator()), saved_key_(tree.allocator()) {
  next_cursor_ = tree_.cursors_;
  if (next_cursor_) next_cursor_->previous_cursor_ = this;
  tree_.cursors_ = this;
}

Cursor::~Cursor() {
  if (next_cursor_) next_cursor_->previous_cursor_ = previous_cursor_;
  if (previous_cursor_) previous_cursor_->next_cursor_ = next_cursor_;
  else tree_.cursors_ = next_cursor_;
}

void Cursor::open(uint32_t root, const KeyInfo* key) {
  close();
  root_ = root;
  key_ = key;
}

void Cursor::drop_pages() {
  for (uint32_t i = 0; i < depth_; ++i) levels_[i].page.release();
  depth_ = 0;
  cell_loaded_ = record_open_ = whole_ = false;
}

void Cursor::close() {
  drop_pages();
  reader_.close();
  state_ = State::Invalid;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Moving

bool Cursor::descend(uint32_t page) {
  // A whole walk enters every page once; a little more is allowed for, and for a seek from the root.
  if (depth_ >= kMaxDepth || ++visits_ > uint64_t{tree_.pager_.page_count()} * 2 + 2 * kMaxDepth) [[unlikely]] return tree_.fault_.corrupt();
  Level& level = levels_[depth_];
  if (!tree_.pager_.get(page, &level.page)) return false;
  ++depth_;
  if (!tree_.load_node(level.page, &level.node)) return false;
  if (level.node.table != (key_ == nullptr)) [[unlikely]] return tree_.fault_.corrupt();
  level.index = 0;
  return true;
}

bool Cursor::go_to_root() {
  drop_pages();
  state_ = State::Invalid;
  visits_ = 0;
  return descend(root_);
}

bool Cursor::go_to_first_below() {
  while (!top().node.leaf) {
    Level& level = top();
    uint32_t child = level.node.right_child;
    if (level.index < level.node.cells) {
      Cell cell;
      if (!tree_.load_cell(level.page, level.node, level.index, &cell)) return false;
      child = cell.child;
    }
    if (!descend(child)) return false;
  }
  return true;
}

bool Cursor::go_to_last_below() {
  while (!top().node.leaf) {
    Level& level = top();
    level.index = level.node.cells;
    if (!descend(level.node.right_child)) return false;
  }
  return true;
}

// When the cursor is behind the last cell of its leaf: goes on to the entry that follows, if any.
bool Cursor::settle_forward() {
  cell_loaded_ = record_open_ = whole_ = false;
  for (;;) {
    while (depth_ && top().index >= top().node.cells) {
      if (depth_ == 1) {
        drop_pages();
        state_ = State::Invalid;
        return true;
      }
      top().page.release();
      --depth_;
      // In a table the inner cells only lead the way: go down behind this one.
      if (key_ == nullptr && top().index < top().node.cells) {
        ++top().index;
        if (!go_to_first_below()) return false;
      }
    }
    state_ = State::Valid;
    return true;
  }
}

bool Cursor::first() {
  if (!go_to_root() || !go_to_first_below()) return false;
  return settle_forward();
}

bool Cursor::last() {
  if (!go_to_root() || !go_to_last_below()) return false;
  if (top().node.cells == 0) {   // only the root of an empty tree may be empty; others are passed over
    state_ = State::Valid;
    return previous();
  }
  top().index = top().node.cells - 1;
  state_ = State::Valid;
  return true;
}

bool Cursor::next() {
  if (state_ == State::Saved) {
    bool exact;
    if (!restore(&exact)) return false;
    if (!exact) return true;   // it is already at the one that follows
  }
  if (state_ != State::Valid) return true;
  Level& level = top();
  ++level.index;
  if (!level.node.leaf && !go_to_first_below()) return false;   // an entry of an inner node of an index: what comes next is below
  return settle_forward();
}

bool Cursor::previous() {
  if (state_ == State::Saved) {
    bool exact;
    if (!restore(&exact)) return false;
    if (state_ == State::Invalid) return last();   // everything that is left comes before it
  }
  if (state_ != State::Valid) return true;
  cell_loaded_ = record_open_ = whole_ = false;
  if (!top().node.leaf) {   // an entry of an inner node: what comes before it is in the subtree to its left
    Cell cell;
    if (!tree_.load_cell(top().page, top().node, top().index, &cell) || !descend(cell.child) || !go_to_last_below()) return false;
    if (top().node.cells) {
      top().index = top().node.cells - 1;
      return true;
    }
    top().index = 0;
  }
  while (top().index == 0) {
    if (depth_ == 1) {
      close();
      return true;
    }
    top().page.release();
    --depth_;
    if (key_ == nullptr && top().index > 0) {
      --top().index;
      Cell cell;
      if (!tree_.load_cell(top().page, top().node, top().index, &cell) || !descend(cell.child) || !go_to_last_below()) return false;
      if (top().node.cells) {
        top().index = top().node.cells - 1;
        return true;
      }
      top().index = 0;
    }
  }
  --top().index;
  return true;
}

// Goes down to the leaf where the key belongs, to the first cell that is not before it.
bool Cursor::seek_leaf(int64_t rowid, ArrayView<const Value> probe, bool after) {
  if (!go_to_root()) return false;
  ByteBuffer whole(tree_.allocator_);
  for (;;) {
    Level& level = top();
    uint32_t low = 0, high = level.node.cells, child = level.node.right_child;
    while (low < high) {
      const uint32_t middle = (low + high) / 2;
      Cell cell;
      if (!tree_.load_cell(level.page, level.node, middle, &cell)) return false;
      int c;
      if (!key_) {
        c = cell.rowid < rowid ? -1 : cell.rowid > rowid;
      } else {
        ConstByteView bytes = level.page.data().subview(cell.offset, cell.local);
        if (cell.overflow) {
          if (!tree_.read_payload(level.page, cell, &whole)) return false;
          bytes = whole.view();
        }
        bool fine = true;
        c = compare_record(tree_.allocator_, bytes, probe, *key_, &fine);
        if (!fine) [[unlikely]] return tree_.fault_.corrupt();
      }
      if (c < 0 || (after && c == 0)) {
        low = middle + 1;
      } else {
        high = middle;
        child = cell.child;
      }
    }
    level.index = low;
    if (level.node.leaf) return true;
    if (!descend(child)) return false;
  }
}

bool Cursor::seek_rowid(int64_t rowid, bool after) { return seek_leaf(rowid, ArrayView<const Value>(), after) && settle_forward(); }
bool Cursor::seek_key(ArrayView<const Value> probe, bool after) { return seek_leaf(0, probe, after) && settle_forward(); }

bool Cursor::find_rowid(int64_t wanted, bool* found) {
  *found = false;
  if (!seek_rowid(wanted)) return false;
  if (!valid()) return true;
  int64_t here;
  if (!rowid(&here)) return false;
  *found = here == wanted;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Reading

bool Cursor::load_cell() {
  if (cell_loaded_) return true;
  if (state_ == State::Saved) {
    bool exact;
    if (!restore(&exact)) return false;
  }
  if (state_ != State::Valid) [[unlikely]] return tree_.fault_.corrupt();
  if (!tree_.load_cell(top().page, top().node, top().index, &cell_)) return false;
  cell_loaded_ = true;
  record_open_ = whole_ = false;
  return true;
}

bool Cursor::load_record() {
  if (record_open_ && cell_loaded_) return true;
  if (!load_cell()) return false;
  const TextEncoding encoding = key_ ? key_->encoding : tree_.encoding_;
  if (!reader_.open(top().page.data().subview(cell_.offset, cell_.local), cell_.payload, encoding, this)) [[unlikely]] return tree_.fault_.corrupt();
  record_open_ = true;
  return true;
}

bool Cursor::whole_record(ConstByteView* out) {
  if (!whole_ && cell_.overflow && !tree_.read_payload(top().page, cell_, &payload_)) return false;
  whole_ = true;
  *out = cell_.overflow ? payload_.view() : top().page.data().subview(cell_.offset, cell_.local);
  return true;
}

bool Cursor::rowid(int64_t* out) {
  if (!load_cell()) return false;
  *out = cell_.rowid;
  return true;
}

// (a record that cannot be read although memory did not run out is a broken one; the fault says so unless it knows better)
bool Cursor::field(uint32_t index, bool copy, Value* out, bool* present) {
  if (!load_record()) return false;
  return reader_.field(index, copy, out, present) || tree_.fault_.corrupt();
}

bool Cursor::field_count(uint32_t* out) {
  if (!load_record()) return false;
  return reader_.count(out) || tree_.fault_.corrupt();
}

bool Cursor::record(ConstByteView* out) { return load_cell() && whole_record(out); }

bool Cursor::compare(ArrayView<const Value> probe, int* result) {
  ConstByteView bytes;
  if (!record(&bytes)) return false;
  bool fine = true;
  *result = compare_record(tree_.allocator_, bytes, probe, *key_, &fine);
  return fine || tree_.fault_.corrupt();
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Keeping the place while the tree changes

bool Cursor::save() {
  if (state_ != State::Valid) return true;
  if (!key_) {
    if (!rowid(&saved_rowid_)) return false;
  } else {
    saved_key_.clear();
    const uint64_t n = key_->own ? key_->own : key_->columns.size();
    for (uint64_t i = 0; i < n; ++i) {
      Value v;
      bool present;
      if (!field(static_cast<uint32_t>(i), true, &v, &present)) return false;
      if (present && !saved_key_.push_back(util::move(v))) [[unlikely]] return false;
    }
  }
  drop_pages();
  state_ = State::Saved;
  return true;
}

bool Cursor::restore(bool* exact) {
  *exact = false;
  state_ = State::Invalid;
  if (!key_) return find_rowid(saved_rowid_, exact);
  if (!seek_key(saved_key_.view())) return false;
  int c = 1;
  if (valid() && !compare(saved_key_.view(), &c)) return false;
  *exact = c == 0;
  return true;
}

}  // namespace database::sqlite
