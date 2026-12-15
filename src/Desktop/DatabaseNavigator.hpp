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

// The tree on the left of the Database window: the saved connections, and in each what its server holds - databases, schemas, tables and the rest,
// as far as that kind of server has them, down to the columns and indexes of a table. A branch is read when it is opened, on a thread of its own,
// so the window stays alive while a slow server answers; opening a connection is what connects to it. Reading the tree uses sessions of its own, one
// for each connection (and for each database, where a server does not let one session look into the others), so it never waits for a query.
#pragma once
#include "Desktop/DatabaseWorkspace.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/TreeView.hpp"

namespace desktop {

class DatabaseNavigator final : public gui::Panel, public IPasswordWaiter {
 public:
  static constexpr uint64_t kMaxChildren = 5000;   // objects listed in one folder
  static constexpr uint32_t kFirstRows = 200;      // how many rows View Rows reads

  enum class Kind : uint8_t {
    Source,     // a saved connection
    Database, Schema,
    Folder,     // all objects of one kind ("Tables")
    Object,     // a table, a view, a function...
    Part,       // a column, a key, an index of a table
    Note,       // "Loading...", "Only the first 5000 are shown"
  };
  // What a node stands for.
  struct Place {
    explicit Place(allocators::IAllocator& allocator) : database(allocator), schema(allocator), table(allocator), name(allocator) {}
    Place(Place&&) = default;
    Place& operator=(Place&&) = default;
    [[nodiscard]] bool copy_from(const Place& other);

    uint64_t serial = 0;    // tells a node from a later one that got the same number
    Kind kind = Kind::Note;
    uint32_t source = 0;
    database::DbObjectKind object = database::DbObjectKind::Table;   // Folder, Object, Part
    String database, schema;
    String table;           // the object the parts in a Folder (or a Part) belong to
    String name;            // Database, Schema, Object, Part: what it is called
    bool has_rows() const;  // an Object that View Rows works for
  };

  DatabaseNavigator(allocators::IAllocator& allocator, IDatabaseWorkspace& workspace);
  ~DatabaseNavigator();

  // The menus of a connection, of a database, schema or folder, and of an object or a part of one. They must outlive the tree.
  void set_menus(gui::ContextMenu* source, gui::ContextMenu* place, gui::ContextMenu* object) { source_menu_ = source; place_menu_ = place; object_menu_ = object; }
  void set_clock(const uint64_t* now_us) { tree_.set_clock(now_us); }
  gui::TreeView& tree() { return tree_; }

  // Shows the connections that are saved now: new ones are added, ones that are gone taken out, the rest stays as it is.
  void update_sources();
  // Whether the server's own databases, schemas and tables are listed (off at first).
  void set_show_system(bool show);
  bool show_system() const { return show_system_; }

  // The place of the selected node (nullptr: none). Valid under the UI lock until the tree changes.
  const Place* selected() const { return place_of(tree_.selected()); }
  const Place* place_of(int32_t node) const;
  int32_t node_of_source(uint32_t source) const;
  bool source_connected(uint32_t source) const;

  // --- The commands, for the selected node. Each returns at once.
  void connect_source();      // opens it
  void refresh();
  void view_rows() { command(Command::Rows); }
  void view_definition() { command(Command::Definition); }
  // Ends the sessions of a connection and closes its branch.
  void disconnect_source(uint32_t source);
  // Gives up on whatever is being read, and ends all sessions.
  void stop_all();
  // Only tells what is under way to end. For a tree that is about to be destroyed.
  void interrupt();
  bool idle() { return worker_.idle(); }

  void password_answered(uint32_t source, bool given) override;

 private:
  enum class Command : uint8_t { Rows, Definition, End, EndAll };
  struct Order {
    explicit Order(allocators::IAllocator& allocator) : place(allocator) {}
    Order(Order&&) = default;
    Order& operator=(Order&&) = default;
    Command command = Command::Rows;
    Place place;
  };
  struct Session {
    explicit Session(allocators::IAllocator& allocator) : database(allocator), actual(allocator) {}
    Session(Session&&) = default;
    Session& operator=(Session&&) = default;
    uint32_t source = 0;
    String database;   // the database that was asked for ("": where the connection starts)
    String actual;     // the one it is in
    UniquePointer<database::IConnection> connection;
  };
  // A node to be added.
  struct Child {
    explicit Child(allocators::IAllocator& allocator) : place(allocator), text(allocator), note(allocator) {}
    Child(Child&&) = default;
    Child& operator=(Child&&) = default;
    Place place;
    String text, note;
    gui::ItemIcon icon = gui::ItemIcon::File;
    bool branch = false;
  };

  static void on_opened(void* self, gui::Control&);
  static void on_activated(void* self, gui::Control&);
  static void on_work(void* self, gui::Control&);
  void work();
  bool next_order(Order* out);
  void command(Command command);
  void post_order(Command command, const Place& place);
  void carry_out(Order& order);
  bool gone() const;
  bool fill_next();
  // The session that can see `place` (made if need be). nullptr: `failed` is then what went wrong, with AuthFailed when the password is to be asked for.
  Session* session_for(uint32_t source, StringView database, database::DbStatus* status, String* problem);
  Session* find_session(uint32_t source, StringView database);
  Session* open_session(uint32_t source, StringView database, database::DbStatus* status, String* problem);
  void end_sessions(uint32_t source, bool all);
  database::DbStatus children_of(const Place& place, List<Child>* out, String* problem, String* source_note);
  bool add_objects(const Place& parent, database::IConnection& connection, database::DbObjectKind kind, Kind as, List<Child>* out, database::DbStatus* status);
  bool add_folders(const Place& parent, ArrayView<const database::DbObjectKind> kinds, List<Child>* out);
  int32_t add_child_node(int32_t parent, Child& child);
  bool set_place(int32_t node, Place&& place);
  // Runs `use` with `connection` known as the one stop_all() has to interrupt.
  void set_busy(database::IConnection* connection);

  IDatabaseWorkspace& workspace_;
  gui::TreeView tree_;
  gui::ContextMenu *source_menu_ = nullptr, *place_menu_ = nullptr, *object_menu_ = nullptr;
  List<Place> places_;         // by node number
  uint64_t next_serial_ = 1;
  uint64_t sources_version_ = 0;
  bool show_system_ = false;
  kernel::Mutex orders_mutex_;   // (not the UI lock: a window that is closed has none)
  List<Order> orders_;
  bool closing_ = false;       // (atomic) interrupt(): what is under way is not shown any more, and the worker keeps off the tree

  List<Session> sessions_;     // (the worker's own)
  kernel::Mutex busy_mutex_;
  database::IConnection* busy_ = nullptr;
  HandlerThread worker_;       // (last: it ends first)
};

}  // namespace desktop
