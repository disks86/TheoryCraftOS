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

#include "Desktop/DatabaseConnectionDialog.hpp"
#include "Desktop/Format.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;
using database::DbStatus;
using database::LoginKind;
using database::TlsMode;

namespace {

constexpr FileDialog::Filter kDatabaseFilters[] = {{"Databases", "db;sqlite;sqlite3;db3"}, {"All Files", "*"}};

// The order of the encryption list. The last is there only for the kinds of server that have it.
constexpr TlsMode kTlsModes[] = {TlsMode::Prefer, TlsMode::Require, TlsMode::RequireUnverified, TlsMode::Disable, TlsMode::Strict};
constexpr const char* kTlsNames[] = {"When the server offers it", "Always, with a trusted certificate", "Always, with any certificate", "Never", "Strict, with a trusted certificate"};
static_assert(sizeof(kTlsModes) / sizeof(kTlsModes[0]) == sizeof(kTlsNames) / sizeof(kTlsNames[0]) && kTlsModes[4] == TlsMode::Strict);
// The order of the list of logins is that of LoginKind.
constexpr const char* kLoginNames[] = {"Database login", "Windows account"};

// A port as typed. False if it is none; 0 for an empty box.
bool parse_port(StringView text, uint16_t* out) {
  text = text.trimmed();
  uint32_t value = 0;
  if (text.size() > 5) return false;
  for (const char c : text) {
    if (static_cast<uint32_t>(c - '0') > 9) return false;
    value = value * 10 + static_cast<uint32_t>(c - '0');
  }
  if (value > 0xFFFF || (value == 0 && !text.empty())) return false;
  *out = static_cast<uint16_t>(value);
  return true;
}

// The kinds in the list: all but the databases of the system itself, which are always in the tree.
bool offered(const database::IDatabaseDriver& driver) { return !StringView(driver.name()).equals("system"); }
database::IDatabaseDriver* driver_at(database::DatabaseManager& databases, int32_t index) {
  for (uint32_t i = 0; index >= 0 && i < databases.driver_count(); ++i)
    if (offered(*databases.driver(i)) && index-- == 0) return databases.driver(i);
  return nullptr;
}

}  // namespace

DatabaseConnectionDialog::DatabaseConnectionDialog(allocators::IAllocator& allocator)
    : Frame(allocator), type_row_(allocator), name_row_(allocator), host_row_(allocator), port_row_(allocator), login_row_(allocator), user_row_(allocator), password_row_(allocator),
      tls_row_(allocator), spacer_(allocator), gap_(allocator), filler_(allocator), type_label_(allocator), name_label_(allocator), host_label_(allocator), port_label_(allocator),
      database_label_(allocator), login_label_(allocator), user_label_(allocator), password_label_(allocator), tls_label_(allocator), note_(allocator), lines_{Label(allocator), Label(allocator), Label(allocator)}, message_(allocator), wrapped_(allocator), type_(allocator), login_(allocator), tls_(allocator),
      name_(allocator), host_(allocator), port_(allocator), database_(allocator), user_(allocator), password_(allocator), browse_(allocator), test_(allocator), ok_(allocator),
      cancel_(allocator), column_(allocator), buttons_(allocator), database_row_(allocator), files_(allocator), ask_(allocator), worker_(allocator) {
  static_assert(sizeof(lines_) / sizeof(lines_[0]) == kMessageLines);
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_in_taskbar(false);
  set_padding(Insets::all(10));

  for (const char* name : kLoginNames) login_.add_item(name);
  type_.on_selection_changed(Handler::immediate(&call<&DatabaseConnectionDialog::type_changed>, this));
  tls_.on_selection_changed(Handler::immediate(&call<&DatabaseConnectionDialog::encryption_changed>, this));
  login_.on_selection_changed(Handler::immediate(&call<&DatabaseConnectionDialog::login_changed>, this));
  password_.set_password(true);
  TextBox* const boxes[] = {&name_, &host_, &database_, &user_, &password_};
  for (TextBox* box : boxes) box->set_max_length(static_cast<uint32_t>(DatabaseSources::kMaxTextBytes));
  port_.set_max_length(5);
  browse_.set_text("Browse...");
  browse_.set_size(96, 0);
  browse_.on_click(Handler::immediate(&call<&DatabaseConnectionDialog::browse_now>, this));

  column_.set_dock(DockStyle::Fill);
  add_row(type_row_, type_label_, "Type:", type_);
  add_row(name_row_, name_label_, "Name:", name_);
  add_row(host_row_, host_label_, "Host:", host_);
  add_row(port_row_, port_label_, "Port:", port_);
  add_row(database_row_, database_label_, "Database:", database_);
  database_row_.add(&browse_);
  add_row(login_row_, login_label_, "Sign in with:", login_);
  add_row(user_row_, user_label_, "User name:", user_);
  add_row(password_row_, password_label_, "Password:", password_);
  add_row(tls_row_, tls_label_, "Encryption:", tls_);
  note_.set_size(0, 22);
  column_.add(&note_);
  for (Label& line : lines_) {
    line.set_size(0, 22);
    column_.add(&line);
  }
  filler_.set_style(PanelStyle::Transparent);
  filler_.set_dock(DockStyle::Fill);
  column_.add(&filler_);

  // Along the bottom: Test Connection at the left, OK and Cancel at the right.
  test_.set_text("Test Connection");
  test_.set_size(Button::standard_size_for(test_.text()).width, 0);
  test_.on_click(Handler::immediate(&call<&DatabaseConnectionDialog::test_now>, this));
  spacer_.set_style(PanelStyle::Transparent);
  spacer_.set_dock(DockStyle::Fill);
  ok_.set_text("OK");
  ok_.set_size(96, 0);
  ok_.set_default(true);
  ok_.on_click(Handler::immediate(&call<&DatabaseConnectionDialog::ok_now>, this));
  gap_.set_style(PanelStyle::Transparent);
  gap_.set_size(10, 0);
  cancel_.set_text("Cancel");
  cancel_.set_size(96, 0);
  cancel_.on_click(Handler::immediate(&call<&DatabaseConnectionDialog::cancel_now>, this));
  buttons_.set_size(0, 28);
  buttons_.add(&test_);
  buttons_.add(&spacer_);
  buttons_.add(&ok_);
  buttons_.add(&gap_);
  buttons_.add(&cancel_);
  column_.add(&buttons_);
  add(&column_);
  ask_.on_result(Handler::immediate(&call<&DatabaseConnectionDialog::create_answered>, this));
}

void DatabaseConnectionDialog::add_row(Panel& row, Label& label, StringView text, Control& box) {
  constexpr int32_t kLabelWidth = 100, kRowHeight = 29;
  row.set_style(PanelStyle::Transparent);
  row.set_size(0, kRowHeight);
  row.set_padding({0, 2, 0, 3});
  label.set_text(text);
  label.set_dock(DockStyle::Left);
  label.set_size(kLabelWidth, 0);
  box.set_dock(DockStyle::Fill);
  row.add(&label);
  row.add(&box);
  column_.add(&row);
}

void DatabaseConnectionDialog::set_file_system(filesystem::IFileSystem* fs) {
  fs_ = fs;
  files_.set_file_system(fs);
}

database::IDatabaseDriver* DatabaseConnectionDialog::driver() const { return databases_ ? driver_at(*databases_, type_.selected_index()) : nullptr; }

bool DatabaseConnectionDialog::show(WindowManager& manager, database::DatabaseManager& databases, DatabaseSources& sources, uint32_t id, Handler result) {
  UiGuard lock(&manager);
  if (showing() || !driver_at(databases, 0)) return false;
  DatabaseSource source(allocator());
  if (id && !sources.find(id, &source)) return false;
  databases_ = &databases;
  sources_ = &sources;
  id_ = id;
  accepted_ = false;
  on_closed(result);
  set_title(id ? "Edit Connection" : "New Connection");
  type_.clear_items();
  int32_t chosen = 0;
  for (int32_t i = 0; const database::IDatabaseDriver* kind = driver_at(databases, i); ++i) {
    type_.add_item(kind->display_name());
    if (id && source.driver.view().equals(kind->name())) chosen = i;
  }
  name_.set_text(source.name.view());
  host_.set_text(source.host.view());
  database_.set_text(source.database.view());
  password_.set_text(StringView());
  password_kept_ = id && sources.has_password(id);
  String port(allocator());
  if (source.port) port.append_uint(source.port);
  port_.set_text(port.view());
  login_.set_selected_index(static_cast<int32_t>(source.login));
  type_.set_selected_index(chosen);
  type_changed();
  fill_encryption(source.tls);
  if (id) user_.set_text(source.user.view());
  say_what_follows();
  if (password_kept_) set_message("Leave the password empty to keep the one you typed before.");
  const Rect2D area = manager.dialog_area();
  const int32_t left = (static_cast<int32_t>(area.width) - kWidth) / 2, top = (static_cast<int32_t>(area.height) - kHeight) / 3;
  set_bounds({area.x + (left > 0 ? left : 0), area.y + (top > 0 ? top : 0), static_cast<uint32_t>(kWidth), static_cast<uint32_t>(kHeight)});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* w = window()) {
    w->layout();
    w->set_focus(id ? static_cast<Control*>(&name_) : static_cast<Control*>(&type_));
  }
  return true;
}

// The boxes follow the kind of database: what it does not have is disabled.
void DatabaseConnectionDialog::type_changed() {
  const database::IDatabaseDriver* d = driver();
  if (!d) return;
  const database::DbLoginFields fields = d->login_fields();
  host_.set_enabled(fields.host && !fields.file);
  port_.set_enabled(fields.host && !fields.file);
  database_.set_enabled(fields.database || fields.file);
  String label(allocator());
  label.assign(fields.file ? "File" : fields.database_label);
  label.push_back(':');
  database_label_.set_text(label.view());
  browse_.set_enabled(fields.file && fs_);
  login_.set_enabled(fields.windows_login && !fields.file);
  if (!login_.enabled()) login_.set_selected_index(static_cast<int32_t>(LoginKind::Database));
  user_.set_enabled(fields.login && !fields.file);
  password_.set_enabled(fields.login && !fields.file);
  tls_.set_enabled(fields.tls && !fields.file);
  note_.set_text(password_.enabled() ? "The password is not saved, only kept until a restart." : "");
  if (id_ == 0) user_.set_text(fields.login && !fields.file ? StringView(fields.usual_user) : StringView());
  fill_encryption(encryption());
  say_what_follows();
}

// The list has the strict mode only where it is something of its own; what was chosen stays chosen, or becomes the next best.
void DatabaseConnectionDialog::fill_encryption(TlsMode chosen) {
  const database::IDatabaseDriver* d = driver();
  const bool strict = d && d->login_fields().tls_strict;
  if (chosen == TlsMode::Strict && !strict) chosen = TlsMode::Require;
  tls_.clear_items();
  int32_t index = 0;
  for (uint32_t i = 0; i < sizeof(kTlsModes) / sizeof(kTlsModes[0]); ++i) {
    if (kTlsModes[i] == TlsMode::Strict && !strict) continue;
    tls_.add_item(kTlsNames[i]);
    if (kTlsModes[i] == chosen) index = static_cast<int32_t>(i);
  }
  tls_.set_selected_index(index);
}

TlsMode DatabaseConnectionDialog::encryption() const {
  const int32_t i = tls_.selected_index();
  return i >= 0 && static_cast<uint32_t>(i) < sizeof(kTlsModes) / sizeof(kTlsModes[0]) ? kTlsModes[i] : TlsMode::Prefer;
}

void DatabaseConnectionDialog::encryption_changed() { say_what_follows(); }

// The usual name ("sa") is none of Windows: it goes when a Windows account is chosen, and comes back for an empty box.
void DatabaseConnectionDialog::login_changed() {
  if (const database::IDatabaseDriver* d = driver()) {
    const StringView usual(d->login_fields().usual_user);
    const bool windows = login_.selected_index() == static_cast<int32_t>(LoginKind::Windows);
    if (windows && user_.text().equals(usual)) user_.set_text(StringView());
    else if (!windows && user_.text().empty() && user_.enabled()) user_.set_text(usual);
  }
  say_what_follows();
}

// What is worth knowing about what was chosen.
// Some servers cannot be asked whether they encrypt, so "when the server offers it" comes to no encryption: that is said, for the password goes that way.
void DatabaseConnectionDialog::say_what_follows() {
  const database::IDatabaseDriver* d = driver();
  const bool plain = d && d->login_fields().tls && !d->login_fields().tls_negotiated && encryption() == TlsMode::Prefer;
  if (login_.selected_index() == static_cast<int32_t>(LoginKind::Windows)) return set_message("Type the user name as DOMAIN\\name or name@domain.");
  set_message(plain ? StringView("This kind of server cannot say whether it encrypts: the connection will not be encrypted. Choose \"Always\" if the server is set up for it.") : StringView());
}

// The message under the boxes, broken between words into lines that fit; what is too long even for all of them ends in dots.
void DatabaseConnectionDialog::set_message(StringView text) {
  UiGuard lock(this);
  const uint64_t fits = static_cast<uint64_t>(kWidth - 2 * kBorder - 20 - 8) / static_cast<uint64_t>(Painter::kGlyphWidth);
  static_cast<void>(message_.assign(text));
  StringView rest = message_.view().trimmed();
  for (int32_t i = 0; i < kMessageLines; ++i) {
    uint64_t length = rest.size();
    if (length > fits) {
      length = fits;
      while (length > 0 && rest[length] != ' ') --length;
      if (length == 0) length = fits;   // (one word wider than the line)
    }
    const bool cut = i + 1 == kMessageLines && length < rest.size();
    if (cut && length + 3 > fits) length = fits - 3;
    static_cast<void>(wrapped_.assign(rest.first(length)) && (!cut || wrapped_.append("...")));
    lines_[i].set_text(wrapped_.view());
    rest = rest.substr(length).trimmed();
  }
}

bool DatabaseConnectionDialog::fault(Control& box, StringView text) {
  set_message(text);
  if (Window* w = window()) w->set_focus(&box);
  return false;
}

bool DatabaseConnectionDialog::collect(DatabaseSource* out) {
  const database::IDatabaseDriver* d = driver();
  if (!d) return fault(type_, "Choose the type of the database.");
  const database::DbLoginFields fields = d->login_fields();
  const StringView host = host_.text().trimmed(), database = database_.text().trimmed(), user = user_.text().trimmed(), name = name_.text().trimmed();
  out->id = id_;
  const bool server = fields.host && !fields.file;
  if (server && host.empty()) return fault(host_, "Type the name or the address of the server.");
  if (server && !parse_port(port_.text(), &out->port)) return fault(port_, "The port is a number from 1 to 65535. Leave it empty for the usual one.");
  if (fields.file && (database.empty() || database[0] != '/')) return fault(database_, "Choose the file of the database.");
  if (fields.login && !fields.file && fields.user_required && user.empty()) return fault(user_, "Type the user name to sign in with.");
  out->tls = fields.tls ? encryption() : TlsMode::Prefer;
  out->login = fields.windows_login && login_.selected_index() == static_cast<int32_t>(LoginKind::Windows) ? LoginKind::Windows : LoginKind::Database;
  bool ok = out->driver.assign(d->name()) && out->host.assign(server ? host : fields.file ? StringView() : StringView("localhost")) && out->database.assign(database) &&
            out->user.assign(fields.login && !fields.file ? user : StringView()) && out->name.assign(name);
  if (ok && name.empty()) {   // (the host and the database, or the name of the file, say enough)
    if (fields.file) {
      const uint64_t slash = database.rfind('/');
      ok = out->name.assign(database.substr(slash + 1));
    } else {
      ok = out->name.assign(server ? host : StringView(d->display_name())) && (database.empty() || (out->name.push_back('/') && out->name.append(database)));
    }
  }
  return ok || fault(name_, "There is not enough memory.");
}

// --- Buttons ----------------------------------------------------------------------------------------------------------------------------------------------

void DatabaseConnectionDialog::browse_now() {
  if (!fs_ || !manager()) return;
  const StringView typed = database_.text().trimmed();
  static_cast<void>(files_.show(*manager(), FileDialog::Mode::Open, "Choose the Database File", kDatabaseFilters, 2, typed.empty() ? StringView(filesystem::layout::kDocuments) : typed,
                                Handler::immediate(&call<&DatabaseConnectionDialog::file_picked>, this)));
}

void DatabaseConnectionDialog::file_picked() {
  if (files_.accepted()) database_.set_text(files_.selected_path());
}

void DatabaseConnectionDialog::test_now() {
  DatabaseSource source(allocator());
  if (!worker_.idle() || !collect(&source)) return;
  auto options = UniquePointer<database::ConnectionOptions>::make(allocator(), allocator());
  bool ok = static_cast<bool>(options);
  if (ok && password_kept_ && password_.text().empty()) ok = sources_->options(id_, StringView(), options.get());   // (for its password)
  if (!ok || !options->driver.assign(source.driver.view()) || !options->host.assign(source.host.view()) || !options->database.assign(source.database.view()) || !options->user.assign(source.user.view()) ||
      (!password_.text().empty() && !options->password.assign(password_.text()))) [[unlikely]] {
    set_message("There is not enough memory.");
    return;
  }
  options->port = source.port;
  options->tls = source.tls;
  options->login = source.login;
  options->connect_timeout_ms = options->query_timeout_ms = kTestTimeoutMs;
  trial_ = util::move(options);
  test_.set_enabled(false);
  set_message("Connecting...");
  worker_.post({&call<&DatabaseConnectionDialog::run_test>, this}, *this, true);
}

void DatabaseConnectionDialog::run_test() {
  UniquePointer<database::IConnection> connection;
  database::DbError error(allocator());
  const DbStatus status = databases_->connect(*trial_, &connection, &error);
  trial_->password.wipe();
  String text(allocator()), reason(allocator());
  if (status == DbStatus::Ok && connection) {
    if (connection->server_version().empty()) text.assign("The connection works.");
    else format_message(&text, connection->encrypted() ? "The connection works (version %1, encrypted)." : "The connection works (version %1).", connection->server_version());
  } else {
    static_cast<void>(describe_error(error, status, &reason));
    format_message(&text, "It does not work: %1", reason.view());
  }
  connection.reset();
  UiGuard lock(this);
  set_message(text.view());
  test_.set_enabled(true);
}

void DatabaseConnectionDialog::ok_now() {
  DatabaseSource source(allocator());
  if (!collect(&source)) return;
  const database::IDatabaseDriver* d = driver();
  filesystem::DirectoryEntry entry;
  if (d->login_fields().file && fs_ && fs_->stat(source.database.view(), &entry) == filesystem::Status::NotFound) {
    String question(allocator());
    const StringView path = source.database.view();
    format_message(&question, "\"%1\" does not exist.", path.substr(path.rfind('/') + 1));
    ask_.set_texts("New Connection", question.view(), "Make a new, empty database there?", "Create", "Cancel");
    static_cast<void>(ask_.show(*manager()));
    return;
  }
  finish();
}

void DatabaseConnectionDialog::create_answered() {
  if (!ask_.accepted() || !showing()) return;
  database::IDatabaseDriver* d = driver();
  database::DbError error(allocator());
  const DbStatus status = d ? d->create_database(database_.text().trimmed(), &error) : DbStatus::NotSupported;
  if (status != DbStatus::Ok) {
    String reason(allocator()), text(allocator());
    static_cast<void>(describe_error(error, status, &reason));
    format_message(&text, "The file could not be made: %1", reason.view());
    static_cast<void>(fault(database_, text.view()));
    return;
  }
  finish();
}

void DatabaseConnectionDialog::finish() {
  DatabaseSource source(allocator());
  if (!collect(&source)) return;
  const uint32_t saved = sources_->save(source);
  if (saved == 0) {
    static_cast<void>(fault(name_, "The connection could not be saved. Try again when no transaction is open in the system database."));
    return;
  }
  id_ = saved;
  if (!password_.text().empty()) sources_->set_password(saved, password_.text());
  password_.set_text(StringView());
  accepted_ = true;
  close();
}

void DatabaseConnectionDialog::cancel_now() {
  password_.set_text(StringView());
  close();
}

bool DatabaseConnectionDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter) {   // (in a text box too: Enter is OK)
    ok_.click();
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
