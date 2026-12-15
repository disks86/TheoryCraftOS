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
#include "Database/Sqlite/Sort.hpp"

namespace database::sqlite {

namespace {
constexpr uint8_t kInnerIndex = 2, kInnerTable = 5, kLeafIndex = 10, kLeafTable = 13;
constexpr uint32_t kMinCellBytes = 4;

constexpr uint8_t node_type(bool leaf, bool table) { return leaf ? (table ? kLeafTable : kLeafIndex) : (table ? kInnerTable : kInnerIndex); }
constexpr uint32_t cell_room(uint64_t size) { return size < kMinCellBytes ? kMinCellBytes : static_cast<uint32_t>(size); }
}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The header

bool BTree::get_meta(Meta which, uint32_t* out) {
  *out = 0;
  if (pager_.page_count() == 0) return true;
  PageRef first;
  if (!pager_.get(1, &first)) return false;
  *out = get32(first.data(), static_cast<uint32_t>(which));
  return true;
}

bool BTree::set_meta(Meta which, uint32_t value) {
  PageRef first;
  if (!pager_.get(1, &first) || !pager_.make_writable(first)) return false;
  put32(first.writable(), static_cast<uint32_t>(which), value);
  return true;
}

bool BTree::auto_vacuum(bool* on) {
  uint32_t largest;
  if (!get_meta(Meta::LargestRoot, &largest)) return false;
  *on = largest != 0;
  return true;
}

bool BTree::create_database(TextEncoding encoding, uint32_t vacuum) {
  if (pager_.page_count()) return true;
  PageRef first;
  if (!pager_.get_fresh(1, &first)) return false;
  const ByteView page = first.writable();
  (void)page.copy_from(ConstByteView(reinterpret_cast<const uint8_t*>("SQLite format 3"), 16));
  const uint32_t size = pager_.page_size();
  put16(page, 16, size == 65536 ? 1 : size);
  page[18] = page[19] = pager_.journal_mode() == JournalMode::Wal ? 2 : 1;
  page[20] = static_cast<uint8_t>(size - pager_.usable_size());
  page[21] = 64;
  page[22] = page[23] = 32;
  put32(page, static_cast<uint32_t>(Meta::SchemaFormat), 4);
  put32(page, static_cast<uint32_t>(Meta::Encoding), static_cast<uint32_t>(encoding));
  put32(page, static_cast<uint32_t>(Meta::LargestRoot), vacuum ? 1 : 0);
  put32(page, static_cast<uint32_t>(Meta::IncrementalVacuum), vacuum == 2 ? 1 : 0);
  page[100] = kLeafTable;
  put16(page, 105, pager_.usable_size() & 0xFFFF);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Pages taken apart

bool BTree::load_node(const PageRef& page, Node* out) {
  const ConstByteView data = page.data();
  out->header = page.number() == 1 ? 100 : 0;
  const uint8_t type = data[out->header];
  if (type != kInnerIndex && type != kInnerTable && type != kLeafIndex && type != kLeafTable) [[unlikely]] return fault_.corrupt();
  out->leaf = type >= kLeafIndex;
  out->table = type == kInnerTable || type == kLeafTable;
  out->cells = get16(data, out->header + 3);
  out->right_child = out->leaf ? 0 : get32(data, out->header + 8);
  if (out->pointers() + 2 * out->cells > pager_.usable_size()) [[unlikely]] return fault_.corrupt();
  return true;
}

// How much of a record of this length is kept on the page.
uint32_t BTree::local_bytes(bool table, uint64_t payload) const {
  const uint32_t usable = pager_.usable_size();
  const uint32_t most = table ? usable - 35 : (usable - 12) * 64 / 255 - 23;
  if (payload <= most) return static_cast<uint32_t>(payload);
  const uint32_t least = (usable - 12) * 32 / 255 - 23;
  const uint32_t wanted = least + static_cast<uint32_t>((payload - least) % (usable - 4));
  return wanted <= most ? wanted : least;
}

bool BTree::parse_cell(ConstByteView page, bool leaf, bool table, uint32_t start, Cell* out) const {
  uint64_t at = start;
  *out = Cell();
  out->start = start;
  if (!leaf) {
    if (page.size() < 4 || at > page.size() - 4) [[unlikely]] return false;
    out->child = get32(page, at);
    at += 4;
  }
  if (leaf || !table) {
    const uint32_t n = get_varint(page, at, &out->payload);
    if (n == 0) [[unlikely]] return false;
    at += n;
  }
  if (table) {
    uint64_t rowid;
    const uint32_t n = get_varint(page, at, &rowid);
    if (n == 0) [[unlikely]] return false;
    out->rowid = static_cast<int64_t>(rowid);
    at += n;
  }
  if (leaf || !table) {
    if (out->payload > kMaxValueBytes) [[unlikely]] return false;
    out->offset = static_cast<uint32_t>(at);
    out->local = local_bytes(table, out->payload);
    const bool more = out->local < out->payload;
    if (at + out->local + (more ? 4 : 0) > page.size()) [[unlikely]] return false;
    at += out->local;
    if (more) {
      out->overflow = get32(page, at);
      at += 4;
    }
  }
  out->size = static_cast<uint32_t>(at - start);
  return true;
}

bool BTree::load_cell(const PageRef& page, const Node& node, uint32_t index, Cell* out) {
  const ConstByteView data = page.data().first(pager_.usable_size());
  const uint32_t start = get16(data, node.pointers() + uint64_t{2} * index);
  return (start >= node.pointers() + 2 * node.cells && parse_cell(data, node.leaf, node.table, start, out)) || fault_.corrupt();
}

bool BTree::read_payload(const PageRef& page, const Cell& cell, ByteBuffer* out) {
  out->clear();
  const uint32_t part = pager_.usable_size() - 4;
  if (cell.payload > cell.local + uint64_t{pager_.page_count()} * part) [[unlikely]] return fault_.corrupt();   // (more than there is, so nothing is reserved for it)
  if (!out->reserve_more(cell.payload) || !out->append(page.data().subview(cell.offset, cell.local))) [[unlikely]] return false;
  uint32_t next = cell.overflow;
  while (out->size() < cell.payload) {
    PageRef overflow;
    if (next < 2 || !pager_.get(next, &overflow)) return fault_.corrupt();
    const uint64_t left = cell.payload - out->size();
    if (!out->append(overflow.data().subview(4, left < part ? left : part))) [[unlikely]] return false;
    next = get32(overflow.data(), 0);
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The pointer map of databases with auto-vacuum

uint32_t BTree::map_page_of(uint32_t page) const {
  if (page < 2) return 0;
  const uint32_t per_map = pager_.usable_size() / 5 + 1;
  const uint32_t map = (page - 2) / per_map * per_map + 2;
  return map == pager_.lock_page() ? map + 1 : map;
}

bool BTree::write_map(uint32_t page, uint8_t type, uint32_t parent) {
  const uint32_t map = map_page_of(page);
  if (page <= map) [[unlikely]] return fault_.corrupt();
  const uint64_t at = uint64_t{5} * (page - map - 1);
  PageRef ref;
  if (!pager_.get(map, &ref)) return false;
  if (at + 5 > pager_.usable_size()) [[unlikely]] return fault_.corrupt();
  if (ref.data()[at] == type && get32(ref.data(), at + 1) == parent) return true;
  if (!pager_.make_writable(ref)) return false;
  ref.writable()[at] = type;
  put32(ref.writable(), at + 1, parent);
  return true;
}

bool BTree::read_map(uint32_t page, uint8_t* type, uint32_t* parent) {
  const uint32_t map = map_page_of(page);
  if (page <= map) [[unlikely]] return fault_.corrupt();
  const uint64_t at = uint64_t{5} * (page - map - 1);
  PageRef ref;
  if (!pager_.get(map, &ref)) return false;
  if (at + 5 > pager_.usable_size()) [[unlikely]] return fault_.corrupt();
  *type = ref.data()[at];
  *parent = get32(ref.data(), at + 1);
  return (*type >= kMapRoot && *type <= kMapNode) || fault_.corrupt();
}

// Says of everything a cell points to that `page` is where it hangs now.
bool BTree::map_cell_targets(uint32_t page, ConstByteView cell, bool leaf, bool table) {
  Cell c;
  if (!parse_cell(cell, leaf, table, 0, &c)) [[unlikely]] return fault_.corrupt();
  return (!c.overflow || write_map(c.overflow, kMapOverflowFirst, page)) && (leaf || write_map(c.child, kMapNode, page));
}

bool BTree::map_node_targets(uint32_t page) {
  PageRef ref;
  Node node;
  if (!pager_.get(page, &ref) || !load_node(ref, &node)) return false;
  for (uint32_t i = 0; i < node.cells; ++i) {
    Cell c;
    if (!load_cell(ref, node, i, &c)) return false;
    if ((c.overflow && !write_map(c.overflow, kMapOverflowFirst, page)) || (!node.leaf && !write_map(c.child, kMapNode, page))) return false;
  }
  return node.leaf || write_map(node.right_child, kMapNode, page);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Free pages: a list of trunk pages, each with the numbers of many free ones

bool BTree::take_free_page(uint32_t exact, uint32_t* out) {
  *out = 0;
  PageRef first;
  if (!pager_.get(1, &first)) return false;
  const uint32_t free = get32(first.data(), static_cast<uint32_t>(Meta::FreeCount));
  if (free == 0) return true;
  if (free >= pager_.page_count()) [[unlikely]] return fault_.corrupt();
  PageRef before;   // the trunk in front of `trunk`
  uint32_t trunk_page = get32(first.data(), static_cast<uint32_t>(Meta::FreeTrunk));
  for (uint32_t steps = 0; trunk_page && steps <= free; ++steps) {
    PageRef trunk;
    if (trunk_page < 2 || !pager_.get(trunk_page, &trunk)) return fault_.corrupt();
    const uint32_t leaves = get32(trunk.data(), 4), next = get32(trunk.data(), 0);
    if (leaves > pager_.usable_size() / 4 - 2) [[unlikely]] return fault_.corrupt();
    uint32_t slot = leaves;
    if (exact == 0 && leaves) slot = leaves - 1;
    for (uint32_t i = 0; exact && i < leaves; ++i)
      if (get32(trunk.data(), 8 + 4 * uint64_t{i}) == exact) slot = i;
    if (slot < leaves) {
      if (!pager_.make_writable(trunk) || !pager_.make_writable(first)) return false;
      *out = get32(trunk.data(), 8 + 4 * uint64_t{slot});
      put32(trunk.writable(), 8 + 4 * uint64_t{slot}, get32(trunk.data(), 8 + 4 * uint64_t{leaves - 1}));
      put32(trunk.writable(), 4, leaves - 1);
    } else if ((exact == 0 && leaves == 0) || exact == trunk_page) {
      // The trunk itself is taken. If it has leaves, the first of them becomes the trunk.
      if (!pager_.make_writable(first)) return false;
      uint32_t replacement = next;
      if (leaves) {
        replacement = get32(trunk.data(), 8);
        PageRef heir;
        if (replacement < 2 || !pager_.get(replacement, &heir) || !pager_.make_writable(heir)) return fault_.corrupt();
        put32(heir.writable(), 0, next);
        put32(heir.writable(), 4, leaves - 1);
        (void)heir.writable().dropped(8).copy_from(trunk.data().subview(12, 4 * uint64_t{leaves - 1}));
      }
      if (before) {
        if (!pager_.make_writable(before)) return false;
        put32(before.writable(), 0, replacement);
      } else {
        put32(first.writable(), static_cast<uint32_t>(Meta::FreeTrunk), replacement);
      }
      *out = trunk_page;
    }
    if (*out) {
      if (*out < 2 || *out > pager_.page_count()) [[unlikely]] return fault_.corrupt();
      put32(first.writable(), static_cast<uint32_t>(Meta::FreeCount), free - 1);
      return true;
    }
    before = util::move(trunk);
    trunk_page = next;
  }
  return exact != 0 || fault_.corrupt();
}

bool BTree::allocate_page(uint32_t exact, PageRef* out) {
  uint32_t page = 0;
  if (!take_free_page(exact, &page)) return false;
  if (page == 0 && exact && !take_free_page(0, &page)) return false;
  if (page == 0) {
    bool vacuum;
    if (!auto_vacuum(&vacuum)) return false;
    page = pager_.page_count() + 1;
    if (page == pager_.lock_page()) ++page;
    if (vacuum && is_map_page(page)) {
      PageRef map;
      if (!pager_.get_fresh(page, &map)) return false;
      ++page;
      if (page == pager_.lock_page()) ++page;
    }
  }
  return pager_.get_fresh(page, out);
}

bool BTree::free_page(uint32_t page) {
  if (page < 2 || page > pager_.page_count()) [[unlikely]] return fault_.corrupt();
  PageRef first;
  bool vacuum;
  if (!pager_.get(1, &first) || !pager_.make_writable(first) || !auto_vacuum(&vacuum)) return false;
  if (vacuum && !write_map(page, kMapFree, 0)) return false;
  const uint32_t free = get32(first.data(), static_cast<uint32_t>(Meta::FreeCount)), trunk_page = get32(first.data(), static_cast<uint32_t>(Meta::FreeTrunk));
  put32(first.writable(), static_cast<uint32_t>(Meta::FreeCount), free + 1);
  if (free) {
    PageRef trunk;
    if (trunk_page < 2 || !pager_.get(trunk_page, &trunk)) return fault_.corrupt();
    const uint32_t leaves = get32(trunk.data(), 4);
    if (leaves > pager_.usable_size() / 4 - 2) [[unlikely]] return fault_.corrupt();
    if (leaves < pager_.usable_size() / 4 - 8) {   // (old versions of SQLite could not use the last six places)
      if (!pager_.make_writable(trunk)) return false;
      put32(trunk.writable(), 4, leaves + 1);
      put32(trunk.writable(), 8 + 4 * uint64_t{leaves}, page);
      return true;
    }
  }
  PageRef made;
  if (!pager_.get(page, &made) || !pager_.make_writable(made)) return false;
  made.page()->compact = false;
  made.writable().fill(0);
  put32(made.writable(), 0, trunk_page);
  put32(first.writable(), static_cast<uint32_t>(Meta::FreeTrunk), page);
  return true;
}

bool BTree::free_overflow(const Cell& cell) {
  uint32_t next = cell.overflow;
  const uint32_t part = pager_.usable_size() - 4;
  uint64_t count = cell.overflow ? (cell.payload - cell.local + part - 1) / part : 0;
  for (; count; --count) {
    if (next < 2 || next > pager_.page_count()) [[unlikely]] return fault_.corrupt();
    const uint32_t page = next;
    if (count > 1) {
      PageRef ref;
      if (!pager_.get(page, &ref)) return false;
      next = get32(ref.data(), 0);
    }
    if (!free_page(page)) return false;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Nodes outside of pages

bool BTree::Image::assign(const Image& other) {
  clear();
  right_child = other.right_child;
  leaf = other.leaf;
  table = other.table;
  return bytes.append(other.bytes.view()) && (other.cells.count() == 0 || cells.append(other.cells.view()));
}

bool BTree::Image::insert(uint64_t at, ConstByteView cell) {
  const Span span{static_cast<uint32_t>(bytes.size()), static_cast<uint32_t>(cell.size())};
  return bytes.append(cell) && cells.insert(at, span);
}

uint64_t BTree::Image::space() const {
  uint64_t n = 0;
  for (const Span& cell : cells) n += 2 + cell_room(cell.size);
  return n;
}

bool BTree::load_image(const PageRef& page, Image* out) {
  Node node;
  if (!load_node(page, &node)) return false;
  out->clear();
  out->leaf = node.leaf;
  out->table = node.table;
  out->right_child = node.right_child;
  for (uint32_t i = 0; i < node.cells; ++i) {
    Cell cell;
    if (!load_cell(page, node, i, &cell)) return false;
    if (!out->insert(i, page.data().subview(cell.start, cell.size))) [[unlikely]] return false;
  }
  return true;
}

// Writes cells [first, first + count) of the image as the whole content of the page, without gaps. They must fit.
bool BTree::write_image(PageRef& page, const Image& image, uint64_t first, uint64_t count, uint32_t right_child) {
  if (!pager_.make_writable(page)) return false;
  const uint32_t header = page.number() == 1 ? 100 : 0, usable = pager_.usable_size(), pointers = header + (image.leaf ? 8 : 12);
  const ByteView data = page.writable().first(usable);
  data.dropped(header).fill(0);
  data[header] = node_type(image.leaf, image.table);
  uint32_t content = usable;
  for (uint64_t i = 0; i < count; ++i) {
    const ConstByteView cell = image.cell(first + i);
    const uint32_t room = cell_room(cell.size());
    if (content < pointers + 2 * count + room) [[unlikely]] return fault_.corrupt();
    content -= room;
    (void)data.subview(content, room).copy_from(cell);
    put16(data, pointers + 2 * i, content);
  }
  put16(data, header + 3, static_cast<uint32_t>(count));
  put16(data, header + 5, content & 0xFFFF);
  if (!image.leaf) put32(data, header + 8, right_child);
  page.page()->compact = true;
  bool vacuum;
  if (!auto_vacuum(&vacuum)) return false;
  if (!vacuum) return true;
  for (uint64_t i = 0; i < count; ++i)
    if (!map_cell_targets(page.number(), image.cell(first + i), image.leaf, image.table)) return false;
  return image.leaf || write_map(right_child, kMapNode, page.number());
}

// Closes the gaps between the cells of a page. The page must be writable.
bool BTree::make_compact(PageRef& page) {
  if (page.page()->compact) return true;
  Node node;
  if (!load_node(page, &node)) return false;
  const uint32_t content = get16(page.data(), node.header + 5);
  if (get16(page.data(), node.header + 1) || page.data()[node.header + 7] || (content ? content : 65536) < node.pointers() + 2 * node.cells || (node.cells == 0)) {
    if (!load_image(page, &other_) || !write_image(page, other_, 0, other_.cells.count(), other_.right_child)) return false;
  }
  page.page()->compact = true;
  return true;
}

// The cells of image_ are what the node at the end of the path has now. They are stored there if they fit and are not too few; otherwise it and its neighbours share
// their cells again, on as many pages as it takes, which changes their parent, and so on up.
bool BTree::store_node(Path& path, bool appended, uint32_t pending_level) {
  const uint32_t usable = pager_.usable_size();
  uint32_t level = path.depth - 1;
  for (;;) {
    const uint32_t page_number = path.steps[level].page;
    const uint32_t capacity = usable - (page_number == 1 ? 100 : 0) - (image_.leaf ? 8 : 12);
    const uint64_t space = image_.space();
    const bool fits = space <= capacity;
    if (fits && (level == 0 || space * 3 >= usable)) {
      PageRef page;
      if (!pager_.get(page_number, &page)) return false;
      if (level == 0 && !image_.leaf && image_.cells.count() == 0) {
        // Only one child is left: the root takes its content, if there is room for it (there is less on page 1).
        PageRef child;
        const uint32_t child_number = image_.right_child;
        if (!pager_.get(child_number, &child) || !load_image(child, &other_)) return false;
        if (other_.space() <= usable - (page_number == 1 ? 100 : 0) - (other_.leaf ? 8 : 12)) {
          child.release();
          if (!write_image(page, other_, 0, other_.cells.count(), other_.right_child)) return false;
          return free_page(child_number);
        }
      }
      if (!write_image(page, image_, 0, image_.cells.count(), image_.right_child)) return false;
      if (pending_level == kNoLevel || pending_level >= level) return true;
      level = pending_level;   // the change further up has not been stored yet
      pending_level = kNoLevel;
      if (!image_.assign(pending_)) [[unlikely]] return false;
      appended = false;
      continue;
    }

    if (level == 0) {
      // The root stays where it is: its cells go to a new page below it.
      PageRef root, child;
      if (path.depth >= kMaxDepth) [[unlikely]] return fault_.corrupt();
      if (!allocate_page(0, &child) || !pager_.get(page_number, &root)) return false;
      other_.clear();
      other_.leaf = false;
      other_.table = image_.table;
      // (the new page gets a valid, empty form first: it may be read before it is filled)
      const Image& empty = other_;
      if (!pager_.make_writable(child)) return false;
      child.writable()[0] = node_type(image_.leaf, image_.table);
      put16(child.writable(), 5, usable & 0xFFFF);
      if (!write_image(root, empty, 0, 0, child.number())) return false;
      for (uint32_t i = path.depth; i > 1; --i) path.steps[i] = path.steps[i - 1];
      path.steps[1] = PathStep{child.number(), path.steps[0].index};
      path.steps[0].index = 0;
      ++path.depth;
      level = 1;
    }

    // The parent, and which of its children take part.
    const uint32_t parent_number = path.steps[level - 1].page;
    if (pending_level == level - 1) {
      if (!parent_.assign(pending_)) [[unlikely]] return false;
      pending_level = kNoLevel;
    } else {
      PageRef parent;
      if (!pager_.get(parent_number, &parent) || !load_image(parent, &parent_)) return false;
    }
    const uint32_t children = static_cast<uint32_t>(parent_.cells.count());   // and the right one
    const uint32_t index = path.steps[level - 1].index;
    if (index > children || parent_.leaf) [[unlikely]] return fault_.corrupt();
    uint32_t from = index ? index - 1 : 0, to;
    if (index == children && children >= 2) from = index - 2;
    to = from + 2 < children ? from + 2 : children;
    const bool at_end = appended && index == children;
    if (at_end) from = to = index;   // rows that come in order fill one page after the other: leave the full ones alone
    if (!fits && children == 0) from = to = 0;

    // All cells of them in one row. Between two neighbours is the cell of the parent that divides them (in a table it is only a copy of the last key).
    const bool leaf = image_.leaf, table = image_.table;
    const bool dividers = !(leaf && table);
    gathered_.clear();
    gathered_.leaf = leaf;
    gathered_.table = table;
    uint32_t old_pages[3] = {};
    uint32_t right = 0;
    for (uint32_t i = from; i <= to; ++i) {
      uint32_t child = parent_.right_child;
      if (i < children) child = get32(parent_.cell(i), 0);
      old_pages[i - from] = child;
      const Image* cells = &image_;
      if (i != index) {
        PageRef page;
        if (!pager_.get(child, &page) || !load_image(page, &other_)) return false;
        if (other_.leaf != leaf || other_.table != table) [[unlikely]] return fault_.corrupt();
        cells = &other_;
      } else if (child != path.steps[level].page) [[unlikely]] {
        return fault_.corrupt();
      }
      for (uint64_t k = 0; k < cells->cells.count(); ++k)
        if (!gathered_.insert(gathered_.cells.count(), cells->cell(k))) [[unlikely]] return false;
      right = cells->right_child;
      if (i < to && dividers) {
        cell_.clear();
        const ConstByteView divider = parent_.cell(i);
        if (!leaf) {
          if (!cell_.put_zeros(4)) [[unlikely]] return false;
          put32(cell_.writable_view(), 0, right);
        }
        if (!cell_.append(divider.dropped(4)) || !gathered_.insert(gathered_.cells.count(), cell_.view())) [[unlikely]] return false;
      }
    }

    // Where each new page ends. Page p has the cells from ends[p - 1] (behind the divider) to ends[p].
    constexpr uint32_t kMost = 6;
    uint64_t ends[kMost];
    uint64_t sizes[kMost];
    const uint64_t total = gathered_.cells.count();
    const uint32_t room = usable - (leaf ? 8 : 12);
    const uint64_t gap = dividers ? 1 : 0;
    const auto cost = [&](uint64_t i) -> uint64_t { return 2 + cell_room(gathered_.cells[i].size); };
    uint32_t pages = 0;
    uint64_t at = 0;
    for (;;) {
      if (pages >= kMost) [[unlikely]] return fault_.corrupt();
      uint64_t size = 0;
      while (at < total && size + cost(at) <= room) size += cost(at++);
      ends[pages] = at;
      sizes[pages++] = size;
      if (at >= total) break;
      at += gap;   // this one goes up to the parent
      if (gap && at == total) {   // ... which must not leave the last page empty
        sizes[pages] = 0;
        ends[pages++] = at;
        break;
      }
    }
    // Evens out from the right: the last page has got only what was left over.
    const auto start_of = [&](uint32_t p) -> uint64_t { return p ? ends[p - 1] + gap : 0; };
    for (uint32_t p = pages - 1; p > 0; --p) {
      for (;;) {
        const uint64_t left_start = start_of(p - 1);
        if (ends[p - 1] <= left_start + 1) break;   // (the left one keeps at least one)
        const uint64_t moved = ends[p - 1] - 1;                  // leaves the left page
        const uint64_t joins = dividers ? ends[p - 1] : moved;   // enters the right one
        const bool needed = sizes[p] == 0;
        if (!needed && (at_end || sizes[p] + cost(joins) > sizes[p - 1] - cost(moved))) break;
        if (sizes[p] + cost(joins) > room) break;
        sizes[p] += cost(joins);
        sizes[p - 1] -= cost(moved);
        --ends[p - 1];
      }
    }

    // The pages: the old ones in the order of their numbers, then new ones.
    const uint32_t old_count = to - from + 1;
    sort(ArrayView<uint32_t>(old_pages, old_count), [](uint32_t a, uint32_t b) { return a < b; });
    uint32_t numbers[kMost];
    for (uint32_t p = 0; p < pages; ++p) {
      if (p < old_count) {
        numbers[p] = old_pages[p];
        continue;
      }
      PageRef page;
      if (!allocate_page(0, &page)) return false;
      numbers[p] = page.number();
    }
    for (uint32_t p = pages; p < old_count; ++p)
      if (!free_page(old_pages[p])) return false;

    // The parent: the old dividers go, the new ones come.
    if (to < children) put32(parent_.bytes.writable_view(), parent_.cells[to].offset, numbers[pages - 1]);
    else parent_.right_child = numbers[pages - 1];
    for (uint32_t i = from; i < to; ++i) (void)parent_.cells.remove_at(from);
    for (uint32_t p = 0; p < pages; ++p) {
      const uint64_t start = start_of(p), count = ends[p] - start;
      uint32_t page_right = right;
      if (p + 1 < pages) {
        cell_.clear();
        if (!cell_.put_zeros(4)) [[unlikely]] return false;
        if (dividers) {
          const ConstByteView divider = gathered_.cell(ends[p]);
          if (!leaf) page_right = get32(divider, 0);
          // (a short cell may have been padded in its leaf, which an inner node does not do)
          Cell parsed;
          if (!parse_cell(divider, leaf, table, 0, &parsed)) [[unlikely]] return fault_.corrupt();
          if (!cell_.append(leaf ? divider.first(parsed.size) : divider.subview(4, parsed.size - 4))) [[unlikely]] return false;
        } else {
          Cell last;
          if (!parse_cell(gathered_.cell(ends[p] - 1), true, true, 0, &last)) [[unlikely]] return fault_.corrupt();
          uint8_t key[kMaxVarint];
          const uint32_t n = put_varint(ByteView(key), 0, static_cast<uint64_t>(last.rowid));
          if (!cell_.append(ConstByteView(key, n))) [[unlikely]] return false;
        }
        put32(cell_.writable_view(), 0, numbers[p]);
        if (!parent_.insert(from + p, cell_.view())) [[unlikely]] return false;
      }
      PageRef page;
      if (!pager_.get(numbers[p], &page) || !write_image(page, gathered_, start, count, page_right)) return false;
    }
    bool vacuum;
    if (!auto_vacuum(&vacuum)) return false;
    for (uint32_t p = 0; vacuum && p < pages; ++p)
      if (!write_map(numbers[p], kMapNode, parent_number)) return false;

    if (!image_.assign(parent_)) [[unlikely]] return false;
    --level;
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Changing entries

bool BTree::save_cursors(uint32_t root, const Cursor* except) {
  for (Cursor* c = cursors_; c; c = c->next_cursor_)
    if (c != except && c->root_ == root && !c->save()) return false;
  return true;
}

void BTree::invalidate_cursors() {
  for (Cursor* c = cursors_; c; c = c->next_cursor_) c->close();
}

// The cell of a leaf for a row or a key; what does not fit on a page goes to overflow pages at once.
bool BTree::build_cell(bool table, int64_t rowid, ConstByteView record, ByteBuffer* out) {
  if (record.size() > kMaxValueBytes) [[unlikely]] return fault_.set(Code::TooBig);
  out->clear();
  uint8_t head[2 * kMaxVarint];
  uint32_t n = put_varint(ByteView(head), 0, record.size());
  if (table) n += put_varint(ByteView(head), n, static_cast<uint64_t>(rowid));
  const uint32_t local = local_bytes(table, record.size());
  if (!out->append(ConstByteView(head, n)) || !out->append(record.first(local))) [[unlikely]] return false;
  if (local == record.size()) return true;
  bool vacuum;
  if (!auto_vacuum(&vacuum)) return false;
  const uint32_t part = pager_.usable_size() - 4;
  PageRef previous;
  for (ConstByteView rest = record.dropped(local); !rest.empty();) {
    PageRef page;
    if (!allocate_page(0, &page)) return false;
    if (previous) {
      put32(previous.writable(), 0, page.number());
      if (vacuum && !write_map(page.number(), kMapOverflowNext, previous.number())) return false;
    } else {
      uint8_t number[4];
      put32(ByteView(number), 0, page.number());
      if (!out->append(ConstByteView(number))) [[unlikely]] return false;
    }
    const uint64_t size = rest.size() < part ? rest.size() : part;
    (void)page.writable().dropped(4).copy_from(rest.first(size));
    rest = rest.dropped(size);
    previous = util::move(page);
  }
  return true;
}

// Puts a new cell in front of the one the cursor is at, in its leaf.
bool BTree::insert_at(Cursor& cursor, ConstByteView cell) {
  if (!save_cursors(cursor.root_, &cursor)) return false;
  Cursor::Level& level = cursor.top();
  if (!pager_.make_writable(level.page) || !make_compact(level.page) || !load_node(level.page, &level.node)) return false;
  const uint32_t header = level.node.header, pointers = level.node.pointers(), cells = level.node.cells, index = level.index;
  const ByteView data = level.page.writable().first(pager_.usable_size());
  uint32_t content = get16(data, header + 5);
  if (content == 0) content = 65536;
  const uint32_t room = cell_room(cell.size());
  if (content > data.size()) [[unlikely]] return fault_.corrupt();
  if (pointers + 2 * cells + 2 + room <= content) {
    content -= room;
    data.subview(content, room).fill(0);
    (void)data.subview(content, room).copy_from(cell);
    const ByteView table = data.subview(pointers, 2 * uint64_t{cells} + 2);
    (void)table.dropped(2 * uint64_t{index} + 2).copy_from(table.subview(2 * uint64_t{index}, 2 * uint64_t{cells - index}));
    put16(table, 2 * uint64_t{index}, content);
    put16(data, header + 3, cells + 1);
    put16(data, header + 5, content & 0xFFFF);
    bool vacuum;
    const uint32_t page = level.page.number();
    if (!auto_vacuum(&vacuum) || (vacuum && !map_cell_targets(page, cell, level.node.leaf, level.node.table))) return false;
    cursor.close();
    return true;
  }
  if (!load_image(level.page, &image_) || !image_.insert(index, cell)) return false;
  Path path;
  path.depth = cursor.depth_;
  bool appended = index == cells;
  for (uint32_t i = 0; i < cursor.depth_; ++i) {
    path.steps[i] = PathStep{cursor.levels_[i].page.number(), cursor.levels_[i].index};
    if (i + 1 < cursor.depth_) appended &= cursor.levels_[i].index == cursor.levels_[i].node.cells;
  }
  cursor.close();
  return store_node(path, appended, kNoLevel);
}

bool BTree::insert_row(Cursor& cursor, int64_t rowid, ConstByteView record) {
  if (!cursor.seek_leaf(rowid, ArrayView<const Value>(), false)) return false;
  if (cursor.top().index < cursor.top().node.cells) {
    Cell old;
    if (!load_cell(cursor.top().page, cursor.top().node, cursor.top().index, &old)) return false;
    if (old.rowid == rowid) {
      cursor.state_ = Cursor::State::Valid;
      cursor.cell_loaded_ = cursor.record_open_ = cursor.whole_ = false;
      return replace_at(cursor, rowid, record);
    }
  }
  ByteBuffer cell(allocator_);
  return build_cell(true, rowid, record, &cell) && insert_at(cursor, cell.view());
}

// A new record for the entry at the cursor: in place when the cell keeps its size, which most updates do.
bool BTree::replace_at(Cursor& cursor, int64_t rowid, ConstByteView record) {
  Cursor::Level& level = cursor.top();
  Cell old;
  if (!load_cell(level.page, level.node, level.index, &old)) return false;
  if (old.overflow == 0 && old.payload == record.size()) {
    if (level.page.data().subview(old.offset, old.local).equals(record)) {   // (nothing changed: the page stays clean)
      cursor.close();
      return true;
    }
    if (!save_cursors(cursor.root_, &cursor) || !pager_.make_writable(level.page)) return false;
    (void)level.page.writable().subview(old.offset, old.local).copy_from(record);
    cursor.close();
    return true;
  }
  if (!remove(cursor)) return false;
  ByteBuffer cell(allocator_);
  return cursor.seek_leaf(rowid, ArrayView<const Value>(), false) && build_cell(true, rowid, record, &cell) && insert_at(cursor, cell.view());
}

bool BTree::insert_key(Cursor& cursor, ArrayView<const Value> probe, ConstByteView record) {
  if (!cursor.seek_key(probe)) return false;
  int c = 1;
  if (cursor.valid() && !cursor.compare(probe, &c)) return false;
  if (c == 0 && !remove(cursor)) return false;
  ByteBuffer cell(allocator_);
  return cursor.seek_leaf(0, probe, false) && build_cell(false, 0, record, &cell) && insert_at(cursor, cell.view());
}

bool BTree::remove(Cursor& cursor) {
  if (cursor.state_ == Cursor::State::Saved) {
    bool exact;
    if (!cursor.restore(&exact)) return false;
    if (!exact) return true;
  }
  if (cursor.state_ != Cursor::State::Valid) [[unlikely]] return fault_.corrupt();
  if (!save_cursors(cursor.root_, &cursor)) return false;
  Cell cell;
  const uint32_t depth = cursor.depth_;
  Cursor::Level& level = cursor.top();
  // (closing the gaps says in the map whose overflow pages are whose: they are freed after that)
  if (level.node.leaf && (!pager_.make_writable(level.page) || !make_compact(level.page) || !load_node(level.page, &level.node))) return false;
  if (!load_cell(level.page, level.node, level.index, &cell) || !free_overflow(cell)) return false;
  if (level.node.leaf) {
    const uint32_t header = level.node.header, pointers = level.node.pointers(), cells = level.node.cells, room = cell_room(cell.size);
    const ByteView data = level.page.writable().first(pager_.usable_size());
    uint32_t content = get16(data, header + 5);
    if (content == 0) content = 65536;
    if (cell.start < content || cell.start + room > data.size()) [[unlikely]] return fault_.corrupt();
    const uint32_t free = content - (pointers + 2 * cells) + room + 2;
    if (depth == 1 || uint64_t{free} * 3 <= uint64_t{pager_.usable_size()} * 2) {
      // The cells in front of it move up, so that the page stays without gaps.
      (void)data.subview(content + room, cell.start - content).copy_from(data.subview(content, cell.start - content));
      data.subview(content, room).fill(0);
      const ByteView table = data.subview(pointers, 2 * uint64_t{cells});
      (void)table.dropped(2 * uint64_t{level.index}).copy_from(table.dropped(2 * uint64_t{level.index} + 2));
      put16(table, 2 * uint64_t{cells - 1}, 0);
      for (uint32_t i = 0; i + 1 < cells; ++i) {
        const uint32_t start = get16(table, 2 * uint64_t{i});
        if (start < cell.start) put16(table, 2 * uint64_t{i}, start + room);
      }
      put16(data, header + 3, cells - 1);
      put16(data, header + 5, (content + room) & 0xFFFF);
      cursor.close();
      return true;
    }
    if (!load_image(level.page, &image_)) return false;
    (void)image_.cells.remove_at(level.index);
    Path path;
    path.depth = depth;
    for (uint32_t i = 0; i < depth; ++i) path.steps[i] = PathStep{cursor.levels_[i].page.number(), cursor.levels_[i].index};
    cursor.close();
    return store_node(path, false, kNoLevel);
  }

  // An entry of an inner node: the last one of the leaf before it takes its place.
  if (!load_image(level.page, &pending_)) return false;
  const uint32_t index = level.index;
  if (!cursor.descend(cell.child) || !cursor.go_to_last_below()) return false;
  Cursor::Level& bottom = cursor.top();
  if (bottom.node.cells == 0) [[unlikely]] return fault_.corrupt();
  Cell last;
  if (!load_cell(bottom.page, bottom.node, bottom.node.cells - 1, &last) || !load_image(bottom.page, &image_)) return false;
  cell_.clear();
  if (!cell_.put_zeros(4) || !cell_.append(bottom.page.data().subview(last.start, last.size))) [[unlikely]] return false;
  put32(cell_.writable_view(), 0, cell.child);
  (void)pending_.cells.remove_at(index);
  if (!pending_.insert(index, cell_.view())) [[unlikely]] return false;
  (void)image_.cells.remove_at(image_.cells.count() - 1);
  Path path;
  path.depth = cursor.depth_;
  for (uint32_t i = 0; i < cursor.depth_; ++i) path.steps[i] = PathStep{cursor.levels_[i].page.number(), cursor.levels_[i].index};
  cursor.close();
  return store_node(path, false, depth - 1);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Whole trees

bool BTree::create_tree(bool table, uint32_t* root) {
  bool vacuum;
  if (!auto_vacuum(&vacuum)) return false;
  PageRef page;
  if (!vacuum) {
    if (!allocate_page(0, &page)) return false;
  } else {
    // The roots are the first pages of such a database: whatever is at the next place for one has to go elsewhere.
    uint32_t largest;
    if (!save_cursors(0, nullptr) || !get_meta(Meta::LargestRoot, &largest)) return false;
    invalidate_cursors();
    if (largest > pager_.page_count()) [[unlikely]] return fault_.corrupt();
    uint32_t wanted = largest + 1;
    while (is_map_page(wanted) || wanted == pager_.lock_page()) ++wanted;
    if (!allocate_page(wanted, &page)) return false;
    if (page.number() != wanted) {
      const uint32_t spare = page.number();
      page.release();
      uint8_t type;
      uint32_t parent;
      if (!read_map(wanted, &type, &parent)) return false;
      if (type == kMapRoot || type == kMapFree) [[unlikely]] return fault_.corrupt();
      if (!relocate(wanted, type, parent, spare) || !pager_.get_fresh(wanted, &page)) return false;
    }
    if (!write_map(wanted, kMapRoot, 0) || !set_meta(Meta::LargestRoot, wanted)) return false;
  }
  page.writable()[0] = node_type(true, table);
  put16(page.writable(), 5, pager_.usable_size() & 0xFFFF);
  *root = page.number();
  return true;
}

// Frees everything below and including the pages of the tree except its root.
bool BTree::clear_pages(uint32_t root, uint64_t* entries) {
  struct Step {
    uint32_t page, index;
  };
  Step path[kMaxDepth];
  uint32_t depth = 1;
  uint64_t visits = 0;
  path[0] = Step{root, 0};
  while (depth) {
    Step& step = path[depth - 1];
    PageRef page;
    Node node;
    if (!pager_.get(step.page, &page) || !load_node(page, &node)) return false;
    if (step.index == 0) {
      if (++visits > pager_.page_count()) [[unlikely]] return fault_.corrupt();
      if (entries && (node.leaf || !node.table)) *entries += node.cells;
    }
    bool down = false;
    while (step.index < node.cells) {
      Cell cell;
      if (!load_cell(page, node, step.index++, &cell) || !free_overflow(cell)) return false;
      if (node.leaf) continue;
      if (depth >= kMaxDepth) [[unlikely]] return fault_.corrupt();
      path[depth++] = Step{cell.child, 0};
      down = true;
      break;
    }
    if (down) continue;
    if (!node.leaf && step.index == node.cells) {
      ++step.index;
      if (depth >= kMaxDepth) [[unlikely]] return fault_.corrupt();
      path[depth++] = Step{node.right_child, 0};
      continue;
    }
    const uint32_t done = step.page;
    page.release();
    --depth;
    if (depth && !free_page(done)) return false;
  }
  return true;
}

bool BTree::clear_tree(uint32_t root, uint64_t* entries) {
  if (entries) *entries = 0;
  for (Cursor* c = cursors_; c; c = c->next_cursor_)
    if (c->root_ == root) c->close();
  PageRef page;
  Node node;
  if (!pager_.get(root, &page) || !load_node(page, &node) || !clear_pages(root, entries)) return false;
  other_.clear();
  other_.leaf = true;
  other_.table = node.table;
  return write_image(page, other_, 0, 0, 0);
}

bool BTree::drop_tree(uint32_t root, uint32_t* moved) {
  *moved = 0;
  if (root < 2 || root > pager_.page_count()) [[unlikely]] return fault_.corrupt();
  if (!clear_tree(root, nullptr)) return false;
  bool vacuum;
  if (!auto_vacuum(&vacuum)) return false;
  if (!vacuum) return free_page(root);
  invalidate_cursors();
  uint32_t largest;
  if (!get_meta(Meta::LargestRoot, &largest)) return false;
  if (root > largest) [[unlikely]] return fault_.corrupt();
  if (root != largest) {
    uint8_t type;
    uint32_t parent;
    if (!read_map(largest, &type, &parent)) return false;
    if (type != kMapRoot) [[unlikely]] return fault_.corrupt();
    if (!relocate(largest, kMapRoot, 0, root)) return false;
    *moved = largest;
  }
  if (!free_page(largest)) return false;
  --largest;
  while (largest > 1 && (largest == pager_.lock_page() || is_map_page(largest))) --largest;
  return set_meta(Meta::LargestRoot, largest);
}

bool BTree::count_entries(uint32_t root, uint64_t* out) {
  struct Step {
    uint32_t page, index;
  };
  Step path[kMaxDepth];
  uint32_t depth = 1;
  uint64_t visits = 0;
  *out = 0;
  path[0] = Step{root, 0};
  while (depth) {
    Step& step = path[depth - 1];
    PageRef page;
    Node node;
    if (!pager_.get(step.page, &page) || !load_node(page, &node)) return false;
    if (step.index == 0) {
      if (++visits > pager_.page_count()) [[unlikely]] return fault_.corrupt();
      if (node.leaf || !node.table) *out += node.cells;
    }
    if (node.leaf || step.index > node.cells) {
      --depth;
      continue;
    }
    uint32_t child = node.right_child;
    if (step.index < node.cells) {
      Cell cell;
      if (!load_cell(page, node, step.index, &cell)) return false;
      child = cell.child;
    }
    ++step.index;
    if (depth >= kMaxDepth) [[unlikely]] return fault_.corrupt();
    path[depth++] = Step{child, 0};
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Auto-vacuum

// Moves a page to another (free) place and tells everyone who points to it or is pointed to by it.
bool BTree::relocate(uint32_t from, uint8_t type, uint32_t parent, uint32_t to) {
  PageRef source, target;
  if (from < 3) [[unlikely]] return fault_.corrupt();
  if (!pager_.get(from, &source) || !pager_.get(to, &target) || !pager_.make_writable(target)) return false;
  target.page()->compact = false;
  (void)target.writable().copy_from(source.data());
  source.release();
  if (type == kMapNode || type == kMapRoot) {
    if (!map_node_targets(to)) return false;
  } else {
    const uint32_t next = get32(target.data(), 0);
    if (next && !write_map(next, kMapOverflowNext, to)) return false;
  }
  if (type == kMapRoot) return write_map(to, kMapRoot, 0);
  PageRef owner;
  if (!pager_.get(parent, &owner) || !pager_.make_writable(owner)) return false;
  if (type == kMapOverflowNext) {
    if (get32(owner.data(), 0) != from) [[unlikely]] return fault_.corrupt();
    put32(owner.writable(), 0, to);
  } else {
    Node node;
    if (!load_node(owner, &node)) return false;
    bool found = false;
    for (uint32_t i = 0; i < node.cells && !found; ++i) {
      Cell cell;
      if (!load_cell(owner, node, i, &cell)) return false;
      if (type == kMapOverflowFirst && cell.overflow == from) {
        put32(owner.writable(), cell.start + uint64_t{cell.size} - 4, to);
        found = true;
      } else if (type == kMapNode && !node.leaf && cell.child == from) {
        put32(owner.writable(), cell.start, to);
        found = true;
      }
    }
    if (!found) {
      if (type != kMapNode || node.leaf || node.right_child != from) [[unlikely]] return fault_.corrupt();
      put32(owner.writable(), node.header + 8, to);
    }
  }
  return write_map(to, type, parent);
}

// How many pages a database has when `free` of its `pages` are given back (and the map pages that are then not needed).
uint32_t BTree::final_size(uint32_t pages, uint32_t free) const {
  const uint32_t per_map = pager_.usable_size() / 5;
  const uint32_t maps = (free - pages + map_page_of(pages) + per_map) / per_map;
  uint32_t size = pages - free - maps;
  if (pages > pager_.lock_page() && size < pager_.lock_page()) --size;
  while (is_map_page(size) || size == pager_.lock_page()) --size;
  return size;
}

// Empties the last page `last`, by moving what is in it to a free page in front of `final_pages`.
bool BTree::vacuum_step(uint32_t final_pages, uint32_t last, bool commit) {
  if (is_map_page(last) || last == pager_.lock_page()) return true;
  uint8_t type;
  uint32_t parent, free;
  if (!free_pages(&free) || !read_map(last, &type, &parent)) return false;
  if (type == kMapRoot) [[unlikely]] return fault_.corrupt();
  if (free == 0) return type == kMapFree || fault_.corrupt();   // (all that are left have been emptied already)
  if (type == kMapFree) {
    uint32_t taken;
    return commit || (take_free_page(last, &taken) && (taken == last || fault_.corrupt()));
  }
  uint32_t target = 0;
  do {
    if (!take_free_page(0, &target)) return false;
    if (target == 0) [[unlikely]] return fault_.corrupt();
  } while (commit && target > final_pages);
  return relocate(last, type, parent, target);
}

bool BTree::vacuum_for_commit() {
  bool vacuum;
  uint32_t incremental, free;
  if (!pager_.changed() || pager_.page_count() == 0) return true;
  if (!auto_vacuum(&vacuum) || !get_meta(Meta::IncrementalVacuum, &incremental) || !free_pages(&free)) return false;
  if (!vacuum || incremental || free == 0) return true;
  invalidate_cursors();
  const uint32_t pages = pager_.page_count();
  if (is_map_page(pages) || pages == pager_.lock_page() || free >= pages) [[unlikely]] return fault_.corrupt();
  const uint32_t size = final_size(pages, free);
  if (size > pages) [[unlikely]] return fault_.corrupt();
  for (uint32_t last = pages; last > size; --last)
    if (!vacuum_step(size, last, true)) return false;
  if (!set_meta(Meta::FreeTrunk, 0) || !set_meta(Meta::FreeCount, 0)) return false;
  pager_.truncate(size);
  return true;
}

bool BTree::incremental_vacuum(uint32_t count) {
  bool vacuum;
  if (!auto_vacuum(&vacuum)) return false;
  if (!vacuum) return true;
  invalidate_cursors();
  for (uint32_t n = 0; count == 0 || n < count; ++n) {
    uint32_t free;
    if (!free_pages(&free)) return false;
    if (free == 0) return true;
    uint32_t last = pager_.page_count();
    const uint32_t size = final_size(last, free);
    if (free >= last || size > last) [[unlikely]] return fault_.corrupt();
    if (size >= last) return true;
    if (!vacuum_step(size, last, false)) return false;
    do --last; while (last == pager_.lock_page() || is_map_page(last));
    pager_.truncate(last);
  }
  return true;
}

}  // namespace database::sqlite
