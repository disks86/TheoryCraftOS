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

// The trees of a database file. A table is a tree of rows sorted by their rowid, with the rows in the leaves; an index (and a table WITHOUT ROWID) is a tree of
// records sorted by their first fields, with records in all nodes. Pages that are not in a tree are in the free list, and in a database with auto-vacuum every page
// has an entry in a pointer map that says who points to it, so that pages can be moved.
#pragma once
#include "Database/Sqlite/Pager.hpp"
#include "Database/Sqlite/Record.hpp"

namespace database::sqlite {

// The numbers in the header of the database that the engine uses, by their place (a 32-bit number each).
enum class Meta : uint32_t {
  FreeTrunk = 32, FreeCount = 36, SchemaCookie = 40, SchemaFormat = 44, CacheSize = 48, LargestRoot = 52, Encoding = 56, UserVersion = 60, IncrementalVacuum = 64,
  ApplicationId = 68,
};

constexpr uint32_t kMaxDepth = 20;   // a tree that is deeper is broken

// The head of a page of a tree, taken apart and checked.
struct Node {
  uint32_t header = 0;         // where it starts: 100 on page 1, else 0
  bool leaf = false;
  bool table = false;          // a tree with rowids
  uint32_t cells = 0;
  uint32_t right_child = 0;    // of an inner node
  uint32_t pointers() const { return header + (leaf ? 8 : 12); }
};

// One cell of a node, taken apart.
struct Cell {
  uint32_t child = 0;          // of an inner node: the subtree with what comes before this cell
  int64_t rowid = 0;           // (tables)
  uint64_t payload = 0;        // the length of the record
  uint32_t offset = 0;         // where the part of it that is on the page begins
  uint32_t local = 0;          // and how long that is
  uint32_t overflow = 0;       // the page where it goes on, or 0
  uint32_t start = 0;          // the cell in the page
  uint32_t size = 0;
};

class BTree;

// A place in a tree. A cursor keeps the pages on its way pinned; when the tree is changed by somebody else it remembers its key, and finds its place again.
class Cursor final : private RecordReader::ISource {
 public:
  explicit Cursor(BTree& tree);
  ~Cursor();
  Cursor(const Cursor&) = delete;
  Cursor& operator=(const Cursor&) = delete;

  // `key` is nullptr for a table; it must stay valid.
  void open(uint32_t root, const KeyInfo* key);
  void close();
  uint32_t root() const { return root_; }
  bool valid() const { return state_ != State::Invalid; }   // at an entry

  [[nodiscard]] bool first();
  [[nodiscard]] bool last();
  [[nodiscard]] bool next();
  [[nodiscard]] bool previous();
  // Goes to the first entry that is not before the key, or with `after` to the first one behind it (and is not valid() if there is none).
  [[nodiscard]] bool seek_rowid(int64_t rowid, bool after = false);
  [[nodiscard]] bool seek_key(ArrayView<const Value> probe, bool after = false);
  // After a seek that found nothing at or behind the key: the last entry, otherwise the one before the current.
  [[nodiscard]] bool step_back() { return valid() ? previous() : last(); }
  [[nodiscard]] bool find_rowid(int64_t rowid, bool* found);

  // The entry. The cursor must be valid().
  [[nodiscard]] bool rowid(int64_t* out);
  [[nodiscard]] bool field(uint32_t index, bool copy, Value* out, bool* present);
  [[nodiscard]] bool field_count(uint32_t* out);
  // The whole record; valid until the cursor moves.
  [[nodiscard]] bool record(ConstByteView* out);
  // <0: the entry comes before the probe, 0: it begins with it.
  [[nodiscard]] bool compare(ArrayView<const Value> probe, int* result);

 private:
  friend class BTree;
  enum class State : uint8_t { Invalid, Valid, Saved };
  struct Level {
    PageRef page;
    Node node;
    uint32_t index = 0;
  };
  bool whole_record(ConstByteView* out) override;
  bool go_to_root();
  bool descend(uint32_t page);
  bool go_to_first_below();
  bool go_to_last_below();
  bool settle_forward();
  bool restore(bool* exact);
  bool load_cell();
  bool load_record();
  bool seek_leaf(int64_t rowid, ArrayView<const Value> probe, bool after);
  // Keeps the key instead of the place.
  bool save();
  void drop_pages();
  Level& top() { return levels_[depth_ - 1]; }

  BTree& tree_;
  uint32_t root_ = 0;
  const KeyInfo* key_ = nullptr;
  State state_ = State::Invalid;
  bool cell_loaded_ = false, record_open_ = false, whole_ = false;
  uint32_t depth_ = 0;
  uint64_t visits_ = 0;        // pages entered since the cursor was last placed: more than there are means that the tree goes in circles
  Level levels_[kMaxDepth];
  Cell cell_;
  RecordReader reader_;
  ByteBuffer payload_;         // a record that does not fit on its page
  int64_t saved_rowid_ = 0;
  List<Value> saved_key_;
  Cursor* next_cursor_ = nullptr;
  Cursor* previous_cursor_ = nullptr;
};

class BTree {
 public:
  BTree(allocators::IAllocator& allocator, Pager& pager, Fault& fault)
      : allocator_(allocator), pager_(pager), fault_(fault), cell_(allocator), image_(allocator), pending_(allocator), gathered_(allocator), parent_(allocator), other_(allocator) {}

  Pager& pager() { return pager_; }
  Fault& fault() { return fault_; }
  allocators::IAllocator& allocator() const { return allocator_; }

  // --- The header
  [[nodiscard]] bool get_meta(Meta which, uint32_t* out);
  [[nodiscard]] bool set_meta(Meta which, uint32_t value);
  // Makes page 1 of a database that has no pages. `vacuum`: 0 none, 1 full, 2 incremental.
  [[nodiscard]] bool create_database(TextEncoding encoding, uint32_t vacuum);
  [[nodiscard]] bool auto_vacuum(bool* on);

  void set_encoding(TextEncoding encoding) { encoding_ = encoding; }
  TextEncoding encoding() const { return encoding_; }

  // --- Trees
  [[nodiscard]] bool create_tree(bool table, uint32_t* root);
  // Removes the tree. With auto-vacuum the tree with the highest root takes its place: *moved is the root that one had (0: none was moved).
  [[nodiscard]] bool drop_tree(uint32_t root, uint32_t* moved);
  [[nodiscard]] bool clear_tree(uint32_t root, uint64_t* entries);
  [[nodiscard]] bool count_entries(uint32_t root, uint64_t* out);

  // --- Entries
  // Puts a row in a table; one with the same rowid is replaced.
  [[nodiscard]] bool insert_row(Cursor& cursor, int64_t rowid, ConstByteView record);
  // Puts a record in an index. `probe` is what it is sorted by; an entry that is equal in that is replaced.
  [[nodiscard]] bool insert_key(Cursor& cursor, ArrayView<const Value> probe, ConstByteView record);
  // Removes the entry the cursor is at. The cursor is not valid() after it.
  [[nodiscard]] bool remove(Cursor& cursor);

  // --- Space
  [[nodiscard]] bool free_pages(uint32_t* out) { return get_meta(Meta::FreeCount, out); }
  // Before a commit: a database with full auto-vacuum gives its free pages back.
  [[nodiscard]] bool vacuum_for_commit();
  [[nodiscard]] bool incremental_vacuum(uint32_t pages);

  // --- For those that look at pages themselves (the integrity check)
  [[nodiscard]] bool load_node(const PageRef& page, Node* out);
  [[nodiscard]] bool load_cell(const PageRef& page, const Node& node, uint32_t index, Cell* out);
  [[nodiscard]] bool read_payload(const PageRef& page, const Cell& cell, ByteBuffer* out);
  bool is_map_page(uint32_t page) const { return page >= 2 && map_page_of(page) == page; }
  [[nodiscard]] bool read_map(uint32_t page, uint8_t* type, uint32_t* parent);
  // Trees can no longer be walked by cursors that are open (a rollback): they are closed.
  void invalidate_cursors();

 private:
  friend class Cursor;
  enum MapType : uint8_t { kMapRoot = 1, kMapFree = 2, kMapOverflowFirst = 3, kMapOverflowNext = 4, kMapNode = 5 };

  // The cells of a node outside of any page, where there may be more of them than fit.
  struct Image {
    explicit Image(allocators::IAllocator& allocator) : cells(allocator), bytes(allocator) {}
    struct Span {
      uint32_t offset, size;
    };
    List<Span> cells;
    ByteBuffer bytes;
    uint32_t right_child = 0;
    bool leaf = true, table = true;

    void clear() {
      cells.clear();
      bytes.clear();
      right_child = 0;
    }
    ConstByteView cell(uint64_t i) const { return bytes.view().subview(cells[i].offset, cells[i].size); }
    [[nodiscard]] bool assign(const Image& other);
    [[nodiscard]] bool insert(uint64_t at, ConstByteView cell);
    uint64_t space() const;   // what the cells take on a page, with their pointers
  };
  struct PathStep {
    uint32_t page;
    uint32_t index;   // the cell on the way down (the number of cells: the right child)
  };
  struct Path {
    PathStep steps[kMaxDepth + 1];
    uint32_t depth = 0;
  };

  bool parse_cell(ConstByteView page, bool leaf, bool table, uint32_t start, Cell* out) const;
  uint32_t local_bytes(bool table, uint64_t payload) const;
  uint32_t map_page_of(uint32_t page) const;
  bool write_map(uint32_t page, uint8_t type, uint32_t parent);
  bool map_cell_targets(uint32_t page, ConstByteView cell, bool leaf, bool table);
  bool map_node_targets(uint32_t page);
  bool save_cursors(uint32_t root, const Cursor* except);

  // A page for something new, zeroed. `exact` != 0: that one, if it is free or the next at the end; if not, another one.
  bool allocate_page(uint32_t exact, PageRef* out);
  bool take_free_page(uint32_t exact, uint32_t* out);
  bool free_page(uint32_t page);
  bool free_overflow(const Cell& cell);
  bool build_cell(bool table, int64_t rowid, ConstByteView record, ByteBuffer* out);
  bool insert_at(Cursor& cursor, ConstByteView cell);
  bool replace_at(Cursor& cursor, int64_t rowid, ConstByteView record);

  bool load_image(const PageRef& page, Image* out);
  bool make_compact(PageRef& page);
  bool write_image(PageRef& page, const Image& image, uint64_t first, uint64_t count, uint32_t right_child);
  // Stores the node at the end of the path, splitting and joining nodes as needed. `pending_level`: a node further up whose new cells are in pending_.
  bool store_node(Path& path, bool appended, uint32_t pending_level);
  bool clear_pages(uint32_t root, uint64_t* entries);
  bool relocate(uint32_t from, uint8_t type, uint32_t parent, uint32_t to);
  bool vacuum_step(uint32_t final_pages, uint32_t last, bool commit);
  uint32_t final_size(uint32_t pages, uint32_t free) const;

  static constexpr uint32_t kNoLevel = ~uint32_t{0};

  allocators::IAllocator& allocator_;
  Pager& pager_;
  Fault& fault_;
  TextEncoding encoding_ = TextEncoding::Utf8;   // of the database
  Cursor* cursors_ = nullptr;
  ByteBuffer cell_;
  Image image_, pending_, gathered_, parent_, other_;
};

}  // namespace database::sqlite
