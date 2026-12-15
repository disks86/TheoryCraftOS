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

#include "Desktop/DatabaseNavigator.hpp"
#include "Desktop/Format.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;
using database::DbObject;
using database::DbObjectKind;
using database::DbObjectList;
using database::DbScope;
using database::DbStatus;

namespace {

ItemIcon icon_of(DbObjectKind kind) {
  switch (kind) {
    case DbObjectKind::Database: return ItemIcon::Database;
    case DbObjectKind::Schema: return ItemIcon::Schema;
    case DbObjectKind::Table:
    case DbObjectKind::Collection: return ItemIcon::Table;
    case DbObjectKind::View:
    case DbObjectKind::MaterializedView: return ItemIcon::View;
    case DbObjectKind::Sequence: return ItemIcon::Sequence;
    case DbObjectKind::Function:
    case DbObjectKind::Procedure:
    case DbObjectKind::Trigger:
    case DbObjectKind::Event: return ItemIcon::Function;
    case DbObjectKind::Column:
    case DbObjectKind::Type: return ItemIcon::Column;
    case DbObjectKind::Key:
    case DbObjectKind::ForeignKey:
    case DbObjectKind::Entry: return ItemIcon::Key;
    case DbObjectKind::Index: return ItemIcon::Index;
  }
  return ItemIcon::File;
}

bool has_parts(DbObjectKind kind) {
  return kind == DbObjectKind::Table || kind == DbObjectKind::View || kind == DbObjectKind::MaterializedView || kind == DbObjectKind::Collection;
}

// The note after a name: one line, not longer than there is use for.
bool short_note(StringView text, String* out) {
  constexpr uint64_t kMost = 80;
  const uint64_t line = text.find('\n');
  StringView part = line == StringView::npos ? text : text.first(line);
  if (part.size() > kMost) part = part.first(kMost);
  while (part.size() == kMost && !part.empty() && (static_cast<uint8_t>(part[part.size() - 1]) & 0xC0) == 0x80) part = part.without_suffix(1);   // (not in the middle of a letter)
  return out->assign(part) && (part.size() == text.size() || out->append("..."));
}

}  // namespace

bool DatabaseNavigator::Place::has_rows() const { return kind == Kind::Object && (has_parts(object) || object == DbObjectKind::Entry); }

bool DatabaseNavigator::Place::copy_from(const Place& other) {
  serial = other.serial;
  kind = other.kind;
  source = other.source;
  object = other.object;
  return database.assign(other.database.view()) && schema.assign(other.schema.view()) && table.assign(other.table.view()) && name.assign(other.name.view());
}

DatabaseNavigator::DatabaseNavigator(allocators::IAllocator& allocator, IDatabaseWorkspace& workspace)
    : Panel(allocator), workspace_(workspace), tree_(allocator), places_(allocator), orders_(allocator), sessions_(allocator), worker_(allocator) {
  set_style(PanelStyle::Transparent);
  tree_.set_dock(DockStyle::Fill);
  tree_.on_opened(Handler::immediate(&DatabaseNavigator::on_opened, this));
  tree_.on_activated(Handler::immediate(&DatabaseNavigator::on_activated, this));
  add(&tree_);
}

DatabaseNavigator::~DatabaseNavigator() {
  interrupt();
  worker_.stop();
}

// --- The nodes --------------------------------------------------------------------------------------------------------------------------------------------

const DatabaseNavigator::Place* DatabaseNavigator::place_of(int32_t node) const {
  return node >= 0 && static_cast<uint64_t>(node) < places_.count() ? &places_[static_cast<uint64_t>(node)] : nullptr;
}

int32_t DatabaseNavigator::node_of_source(uint32_t source) const {
  for (uint32_t i = 0; i < tree_.child_count(-1); ++i) {
    const int32_t node = tree_.child_at(-1, i);
    if (tree_.node_tag(node) == source) return node;
  }
  return -1;
}

bool DatabaseNavigator::source_connected(uint32_t source) const {
  const int32_t node = node_of_source(source);
  return node >= 0 && (!tree_.node_note(node).empty() || tree_.child_count(node) > 0);
}

bool DatabaseNavigator::set_place(int32_t node, Place&& place) {
  if (node < 0) return false;
  while (places_.count() <= static_cast<uint64_t>(node))
    if (!places_.push_back(Place(allocator()))) [[unlikely]] return false;
  place.serial = next_serial_++;
  places_[static_cast<uint64_t>(node)] = util::move(place);
  return true;
}

int32_t DatabaseNavigator::add_child_node(int32_t parent, Child& child) {
  const Kind kind = child.place.kind;
  const bool activatable = child.place.kind == Kind::Object;
  const int32_t node = tree_.add_node(parent, child.text.view(), child.place.source, child.icon);
  if (!set_place(node, util::move(child.place))) [[unlikely]] {
    tree_.remove_node(node);
    return -1;
  }
  if (!child.note.empty()) tree_.set_node_note(node, child.note.view());
  tree_.set_has_children(node, child.branch);
  tree_.set_activatable(node, activatable);
  ContextMenu* menu = nullptr;
  if (kind == Kind::Source) menu = source_menu_;
  else if (kind == Kind::Object || kind == Kind::Part) menu = object_menu_;
  else if (kind != Kind::Note) menu = place_menu_;
  tree_.set_node_menu(node, menu);
  if (menu && !tree_.context_menu()) tree_.set_context_menu(menu);   // (the tree puts the right one in its place when it opens)
  return node;
}

void DatabaseNavigator::update_sources() {
  UiGuard lock(this);
  const DatabaseSources* sources = workspace_.sources();
  if (!sources || sources->version() == sources_version_) return;
  sources_version_ = sources->version();
  DatabaseSource source(allocator());
  for (uint32_t i = tree_.child_count(-1); i > 0; --i) {
    const int32_t node = tree_.child_at(-1, i - 1);
    if (sources->find(tree_.node_tag(node), &source)) tree_.set_node_text(node, source.name.view());
    else tree_.remove_node(node);
  }
  for (uint32_t i = 0; i < sources->count(); ++i) {
    if (!sources->at(i, &source) || node_of_source(source.id) >= 0) continue;
    Child child(allocator());
    child.place.kind = Kind::Source;
    child.place.source = source.id;
    child.icon = ItemIcon::Server;
    child.branch = true;
    if (child.text.assign(source.name.view())) add_child_node(-1, child);
  }
  if (tree_.selected() < 0 && tree_.child_count(-1) > 0) tree_.select(tree_.child_at(-1, 0));
}

void DatabaseNavigator::set_show_system(bool show) {
  UiGuard lock(this);
  if (show == show_system_) return;
  show_system_ = show;
  for (uint32_t i = 0; i < tree_.child_count(-1); ++i) tree_.remove_children(tree_.child_at(-1, i));   // (what is open is read again)
  if (tree_.unfilled_node() >= 0) worker_.post({&DatabaseNavigator::on_work, this}, *this, true);
}

// --- Commands ---------------------------------------------------------------------------------------------------------------------------------------------

void DatabaseNavigator::on_opened(void* self, Control&) {
  auto* n = static_cast<DatabaseNavigator*>(self);
  __atomic_store_n(&n->closing_, false, __ATOMIC_RELEASE);
  n->worker_.post({&DatabaseNavigator::on_work, n}, *n, true);
}

void DatabaseNavigator::on_activated(void* self, Control&) {
  auto* n = static_cast<DatabaseNavigator*>(self);
  const Place* place = n->selected();
  if (place && place->kind == Kind::Object) n->command(place->has_rows() ? Command::Rows : Command::Definition);
}

void DatabaseNavigator::command(Command command) {
  UiGuard lock(this);
  const Place* place = selected();
  if (!place || place->kind != Kind::Object) return;   // (the menu items are disabled then)
  post_order(command, *place);
}

void DatabaseNavigator::post_order(Command command, const Place& place) {
  Order order(allocator());
  order.command = command;
  if (!order.place.copy_from(place)) [[unlikely]] return;
  {
    kernel::ScopedMutex lock(orders_mutex_);
    if (!orders_.push_back(util::move(order))) [[unlikely]] return;
  }
  if (command != Command::EndAll) __atomic_store_n(&closing_, false, __ATOMIC_RELEASE);
  worker_.post({&DatabaseNavigator::on_work, this}, *this, true);
}

void DatabaseNavigator::connect_source() {
  UiGuard lock(this);
  int32_t node = tree_.selected();
  while (tree_.parent_of(node) >= 0) node = tree_.parent_of(node);
  if (node < 0) return;
  tree_.set_has_children(node, true);
  tree_.set_expanded(node, true);
}

void DatabaseNavigator::refresh() {
  UiGuard lock(this);
  int32_t node = tree_.selected();
  const Place* place = place_of(node);
  // What has nothing below it is refreshed with the folder it is in.
  while (place && (place->kind == Kind::Part || place->kind == Kind::Note || (place->kind == Kind::Object && !has_parts(place->object)))) {
    node = tree_.parent_of(node);
    place = place_of(node);
  }
  if (!place) return;
  const bool open = tree_.expanded(node);
  tree_.remove_children(node);
  tree_.set_has_children(node, true);
  if (open && tree_.expanded(node)) on_opened(this, *this);
}

void DatabaseNavigator::disconnect_source(uint32_t source) {
  UiGuard lock(this);
  const int32_t node = node_of_source(source);
  if (node >= 0) {
    tree_.set_expanded(node, false);
    tree_.remove_children(node);
    tree_.set_has_children(node, true);
    tree_.set_node_note(node, StringView());
  }
  Place place(allocator());
  place.source = source;
  post_order(Command::End, place);
}

void DatabaseNavigator::interrupt() {
  __atomic_store_n(&closing_, true, __ATOMIC_RELEASE);
  {
    kernel::ScopedMutex lock(orders_mutex_);
    orders_.clear();
  }
  kernel::ScopedMutex busy(busy_mutex_);
  if (busy_) busy_->request_cancel();
}

void DatabaseNavigator::stop_all() {
  UiGuard lock(this);
  interrupt();
  for (uint32_t i = 0; i < tree_.child_count(-1); ++i) {   // (closed, so that nothing is read again)
    const int32_t node = tree_.child_at(-1, i);
    tree_.set_expanded(node, false);
    tree_.remove_children(node);
    tree_.set_has_children(node, true);
    tree_.set_node_note(node, StringView());
  }
  post_order(Command::EndAll, Place(allocator()));
}

void DatabaseNavigator::password_answered(uint32_t source, bool given) {
  UiGuard lock(this);
  if (given) {
    on_opened(this, *this);
    return;
  }
  const int32_t node = node_of_source(source);
  if (node < 0) return;
  if (tree_.child_count(node) == 0) tree_.set_expanded(node, false);   // (not wanted after all)
  kernel::ScopedMutex orders(orders_mutex_);
  for (uint64_t i = orders_.count(); i > 0; --i)
    if (orders_[i - 1].place.source == source && (orders_[i - 1].command == Command::Rows || orders_[i - 1].command == Command::Definition)) orders_.remove_at(i - 1);
}

// --- The worker -------------------------------------------------------------------------------------------------------------------------------------------

void DatabaseNavigator::on_work(void* self, Control&) { static_cast<DatabaseNavigator*>(self)->work(); }

void DatabaseNavigator::set_busy(database::IConnection* connection) {
  kernel::ScopedMutex lock(busy_mutex_);
  busy_ = connection;
}

bool DatabaseNavigator::next_order(Order* out) {
  kernel::ScopedMutex lock(orders_mutex_);
  if (orders_.empty()) return false;
  *out = util::move(orders_[0]);
  orders_.remove_at(0);
  return true;
}

void DatabaseNavigator::work() {
  Order order(allocator());
  for (;;) {
    if (next_order(&order)) carry_out(order);
    else if (!fill_next()) return;
  }
}

void DatabaseNavigator::end_sessions(uint32_t source, bool all) {
  for (uint64_t i = sessions_.count(); i > 0; --i)
    if (all || sessions_[i - 1].source == source) sessions_.remove_at(i - 1);
}

DatabaseNavigator::Session* DatabaseNavigator::find_session(uint32_t source, StringView database) {
  for (uint64_t i = sessions_.count(); i > 0; --i) {
    Session& s = sessions_[i - 1];
    if (!s.connection->is_open()) {   // (it broke: another one takes its place)
      sessions_.remove_at(i - 1);
      continue;
    }
    if (s.source == source && s.database.view().equals(database)) return &s;
  }
  return nullptr;
}

DatabaseNavigator::Session* DatabaseNavigator::open_session(uint32_t source, StringView database, DbStatus* status, String* problem) {
  if (Session* known = find_session(source, database)) return known;
  database::DatabaseManager* databases = workspace_.databases();
  DatabaseSources* sources = workspace_.sources();
  database::ConnectionOptions options(allocator());
  *status = DbStatus::InvalidArgument;
  if (!databases || !sources || !sources->options(source, database, &options)) {
    problem->assign("the connection is no longer there");
    return nullptr;
  }
  Session fresh(allocator());
  database::DbError error(allocator());
  fresh.source = source;
  *status = databases->connect(options, &fresh.connection, &error);
  options.password.wipe();
  if (*status != DbStatus::Ok || !fresh.connection) {
    static_cast<void>(describe_error(error, *status, problem));
    const database::IDatabaseDriver* driver = databases->find_driver(options.driver.view());
    if (*status == DbStatus::AuthFailed && !(driver && driver->login_fields().login)) *status = DbStatus::ConnectFailed;   // (no password would help)
    return nullptr;
  }
  String schema(allocator());
  static_cast<void>(fresh.connection->current_scope(&fresh.actual, &schema));
  if (!fresh.database.assign(database) || !sessions_.push_back(util::move(fresh))) [[unlikely]] {
    *status = DbStatus::OutOfMemory;
    problem->assign("out of memory");
    return nullptr;
  }
  return &sessions_[sessions_.count() - 1];
}

DatabaseNavigator::Session* DatabaseNavigator::session_for(uint32_t source, StringView database, DbStatus* status, String* problem) {
  Session* first = open_session(source, StringView(), status, problem);
  if (!first || database.empty() || first->connection->catalog_shape().cross_database || first->actual.view().equals(database)) return first;
  return open_session(source, database, status, problem);   // (this kind of server needs a session in each database)
}

// The objects of one kind as nodes. False if memory ran out or the server refused (*status says so).
bool DatabaseNavigator::add_objects(const Place& parent, database::IConnection& connection, DbObjectKind kind, Kind as, List<Child>* out, DbStatus* status) {
  DbObjectList list(allocator());
  DbScope scope;
  scope.database = parent.database.view();
  scope.schema = parent.schema.view();
  scope.object = parent.table.view();
  set_busy(&connection);
  *status = connection.list_objects(kind, scope, &list);
  set_busy(nullptr);
  if (*status != DbStatus::Ok) return false;
  bool show_system;
  {
    UiGuard lock(this);
    show_system = show_system_;
  }
  bool ok = true;
  for (const DbObject& object : list) {
    if (object.system && !show_system) continue;
    Child child(allocator());
    ok = child.place.copy_from(parent) && child.place.name.assign(object.name.view()) && child.text.assign(object.name.view()) && short_note(object.detail.view(), &child.note);
    if (out->count() >= kMaxChildren) {
      child.place.kind = Kind::Note;
      child.note.clear();
      String most(allocator());
      ok = ok && most.append_uint(kMaxChildren) && format_message(&child.text, "Only the first %1 are shown.", most.view()) && out->push_back(util::move(child));
      break;
    }
    child.place.kind = as;
    child.place.object = kind;
    if (as == Kind::Database) ok = ok && child.place.database.assign(object.name.view());
    if (as == Kind::Schema) ok = ok && child.place.schema.assign(object.name.view());
    child.icon = kind == DbObjectKind::Column && object.primary_key ? ItemIcon::Key : icon_of(kind);
    if (kind == DbObjectKind::Column && !object.nullable) ok = ok && child.note.append(child.note.empty() ? "not null" : ", not null");
    child.branch = as == Kind::Database || as == Kind::Schema || (as == Kind::Object && has_parts(kind) && !connection.catalog_shape().table_parts.empty());
    ok = ok && out->push_back(util::move(child));
    if (!ok) [[unlikely]] break;
  }
  if (!ok) [[unlikely]] *status = DbStatus::OutOfMemory;
  return ok;
}

bool DatabaseNavigator::add_folders(const Place& parent, ArrayView<const DbObjectKind> kinds, List<Child>* out) {
  for (const DbObjectKind kind : kinds) {
    Child child(allocator());
    if (!child.place.copy_from(parent) || !child.text.assign(database::db_object_kind_plural(kind))) [[unlikely]] return false;
    if (parent.kind == Kind::Object && !child.place.table.assign(parent.name.view())) [[unlikely]] return false;
    child.place.kind = Kind::Folder;
    child.place.object = kind;
    child.icon = ItemIcon::Folder;
    child.branch = true;
    if (!out->push_back(util::move(child))) [[unlikely]] return false;
  }
  return true;
}

// What is below a place. On a failure `problem` says what the server answered.
DbStatus DatabaseNavigator::children_of(const Place& place, List<Child>* out, String* problem, String* source_note) {
  DbStatus status = DbStatus::Ok;
  Session* session = session_for(place.source, place.database.view(), &status, problem);
  if (!session) return status;
  database::IConnection& connection = *session->connection;
  const database::DbCatalogShape shape = connection.catalog_shape();
  bool ok = true;
  switch (place.kind) {
    case Kind::Source: {
      const database::IDatabaseDriver* driver = workspace_.databases()->find_driver(connection.driver_name());
      ok = source_note->assign(driver ? driver->display_name() : connection.driver_name()) &&
           (connection.server_version().empty() || (source_note->push_back(' ') && short_note(connection.server_version(), problem) && source_note->append(problem->view())));
      problem->clear();
      ok = ok && (shape.databases ? add_objects(place, connection, DbObjectKind::Database, Kind::Database, out, &status)
                  : shape.schemas ? add_objects(place, connection, DbObjectKind::Schema, Kind::Schema, out, &status)
                                  : add_folders(place, shape.objects, out));
      break;
    }
    case Kind::Database: ok = shape.schemas ? add_objects(place, connection, DbObjectKind::Schema, Kind::Schema, out, &status) : add_folders(place, shape.objects, out); break;
    case Kind::Schema: ok = add_folders(place, shape.objects, out); break;
    case Kind::Object: ok = add_folders(place, shape.table_parts, out); break;
    case Kind::Folder: ok = add_objects(place, connection, place.object, place.table.empty() ? Kind::Object : Kind::Part, out, &status); break;
    default: break;
  }
  if (ok) return DbStatus::Ok;
  if (status == DbStatus::Ok) [[unlikely]] status = DbStatus::OutOfMemory;
  if (status == DbStatus::OutOfMemory) problem->assign("out of memory");
  else static_cast<void>(describe_error(connection.last_error(), status, problem));
  return status;
}

// The window is closed (or about to be). Without a window there is no UI lock either, so the tree is left alone.
bool DatabaseNavigator::gone() const { return __atomic_load_n(&closing_, __ATOMIC_ACQUIRE) || !window(); }

// Reads the first node that is open and has nothing in it yet. False when there is none.
bool DatabaseNavigator::fill_next() {
  Place place(allocator());
  int32_t node;
  {
    UiGuard lock(this);
    if (gone()) return false;
    node = tree_.unfilled_node();
    const Place* at = place_of(node);
    if (!at || !place.copy_from(*at)) return false;
    Child loading(allocator());
    loading.place.source = place.source;
    if (!loading.text.assign("Loading...") || add_child_node(node, loading) < 0) [[unlikely]] return false;
  }
  if (place.kind == Kind::Source) workspace_.report("Connecting...");
  List<Child> children(allocator());
  String problem(allocator()), source_note(allocator());
  const DbStatus status = children_of(place, &children, &problem, &source_note);

  UiGuard lock(this);
  if (gone()) return false;
  const Place* at = place_of(node);
  if (!at || at->serial != place.serial || at->kind != place.kind) return true;   // (it is gone from the tree)
  tree_.begin_update();
  tree_.remove_children(node);
  if (status == DbStatus::Ok) {
    for (Child& child : children)
      if (add_child_node(node, child) < 0) [[unlikely]] break;
    if (tree_.child_count(node) == 0) tree_.set_has_children(node, false);
    if (place.kind == Kind::Source) tree_.set_node_note(node, source_note.view());
  } else if (status != DbStatus::AuthFailed) {
    tree_.set_expanded(node, false);   // (opening it again tries again)
  }
  tree_.end_update();
  if (status == DbStatus::Ok) {
    if (place.kind == Kind::Source) workspace_.report("Connected.");
    workspace_.query_changed();   // (what can be done with the selected place may be something else now)
    return true;
  }
  if (status == DbStatus::AuthFailed) {   // the node stays open: password_answered() goes on with it, or closes it
    workspace_.ask_password(place.source, workspace_.sources()->has_password(place.source) ? StringView("The user name or the password was not accepted.") : StringView(), *this);
    return false;
  }
  if (status == DbStatus::Cancelled) return true;
  String message(allocator()), name(allocator());
  name.assign(tree_.node_text(node));
  if (place.kind == Kind::Source) format_message(&message, "\"%1\" could not be connected. Check the connection and try again. The answer was: %2", name.view(), problem.view());
  else format_message(&message, "\"%1\" could not be read. The answer was: %2", name.view(), problem.view());
  workspace_.report(place.kind == Kind::Source ? "Not connected." : "Not read.");
  workspace_.report_problem(message.view());
  return true;
}

void DatabaseNavigator::carry_out(Order& order) {
  const Place& place = order.place;
  if (order.command == Command::End || order.command == Command::EndAll) {
    end_sessions(place.source, order.command == Command::EndAll);
    return;
  }
  DbStatus status = DbStatus::Ok;
  String problem(allocator()), text(allocator()), message(allocator());
  Session* session = session_for(place.source, place.database.view(), &status, &problem);
  if (session) {
    database::IConnection& connection = *session->connection;
    DbScope scope;
    scope.database = place.database.view();
    scope.schema = place.schema.view();
    scope.object = place.name.view();
    if (order.command == Command::Rows) {
      if (connection.select_statement(place.object, scope, kFirstRows, &text)) {
        workspace_.open_query(place.source, place.database.view(), text.view(), true);
        return;
      }
      status = DbStatus::NotSupported;
      problem.assign("it has no rows to show");
    } else {
      set_busy(&connection);
      status = connection.object_definition(place.object, scope, &text);
      set_busy(nullptr);
      if (status == DbStatus::Ok) {
        workspace_.open_query(place.source, place.database.view(), text.view(), false);
        return;
      }
      static_cast<void>(describe_error(connection.last_error(), status, &problem));
      if (status == DbStatus::NotSupported && connection.last_error().status == DbStatus::Ok) problem.assign("this kind of object has no definition");
    }
  }
  if (status == DbStatus::Cancelled) return;
  format_message(&message, order.command == Command::Rows ? "The rows of \"%1\" could not be shown. The answer was: %2" : "The definition of \"%1\" could not be shown. The answer was: %2", place.name.view(),
                 problem.view());
  workspace_.report_problem(message.view());
}

}  // namespace desktop
