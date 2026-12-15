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

#include "Desktop/DatabaseQueryPage.hpp"
#include "Desktop/Format.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;
using database::DbStatus;
using database::DbType;
using database::SqlSpan;

bool describe_error(const database::DbError& error, DbStatus status, String* out) {
  const StringView said = error.message.empty() ? StringView(database::db_status_name(status)) : error.message.view();
  if (!out->assign(said)) [[unlikely]] return false;
  if (!error.sqlstate.empty() && (!out->append(" (") || !out->append(error.sqlstate.view()) || !out->push_back(')'))) [[unlikely]] return false;
  return error.detail.empty() || (out->append(": ") && out->append(error.detail.view()));
}

// --- The table of an answer -----------------------------------------------------------------------------------------------------------------------------

namespace {

bool is_number_type(DbType t) { return t == DbType::Integer || t == DbType::Real || t == DbType::Decimal; }

// A column as wide as its name and what is in the first rows, within reason.
int32_t width_for(const database::IResultSet& result, uint32_t column) {
  constexpr int32_t kLeast = 60, kMost = 320;
  constexpr uint64_t kRowsLookedAt = 50;
  int32_t width = Painter::text_width(result.column_name(column)) + 28;   // (with room for the sort arrow)
  const uint64_t rows = result.row_count() < kRowsLookedAt ? result.row_count() : kRowsLookedAt;
  for (uint64_t r = 0; r < rows && width < kMost; ++r) {
    const StringView text = result.is_null(r, column) ? StringView("NULL") : result.text(r, column);
    const int32_t needed = text.size() > 100 ? kMost : Painter::text_width(text) + 14;
    width = needed > width ? needed : width;
  }
  return width < kLeast ? kLeast : width > kMost ? kMost : width;
}

bool append_csv_field(String* out, StringView v) {
  bool quote = false;
  for (const char c : v) quote |= (c == ',') | (c == '"') | (c == '\n') | (c == '\r');
  if (!quote) return out->append(v);
  bool ok = out->push_back('"');
  for (const char c : v) ok = ok && (c != '"' || out->push_back('"')) && out->push_back(c);
  return ok && out->push_back('"');
}

bool append_tabbed_field(String* out, StringView v) {
  bool ok = true;
  for (const char c : v) ok = ok && out->push_back(c == '\t' || c == '\n' || c == '\r' ? ' ' : c);
  return ok;
}

}  // namespace

uint32_t DatabaseResultPane::Model::row_count() const {
  const uint64_t n = result_.row_count();
  return n > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(n);
}

bool DatabaseResultPane::Model::cell_text(uint32_t row, uint32_t column, String* out) const {
  return out->assign(result_.is_null(row, column) ? StringView("NULL") : result_.text(row, column));
}

DatabaseResultPane::DatabaseResultPane(allocators::IAllocator& allocator, UniquePointer<database::IResultSet> result, uint64_t elapsed_ms)
    : Panel(allocator), result_(util::move(result)), model_(*result_), grid_(allocator), elapsed_ms_(elapsed_ms) {
  set_style(PanelStyle::Transparent);
  grid_.set_dock(DockStyle::Fill);
  for (uint32_t c = 0; c < result_->column_count(); ++c)
    grid_.add_column(result_->column_name(c), width_for(*result_, c), is_number_type(result_->column_type(c)) ? Align::Right : Align::Left);
  grid_.set_model(&model_);
  add(&grid_);
}

bool DatabaseResultPane::to_text(String* out) const {
  out->clear();
  bool ok = true;
  for (uint32_t c = 0; c < result_->column_count(); ++c) ok = ok && (c == 0 || out->push_back('\t')) && append_tabbed_field(out, result_->column_name(c));
  ok = ok && out->push_back('\n');
  for (uint64_t r = 0; ok && r < result_->row_count(); ++r) {
    for (uint32_t c = 0; c < result_->column_count(); ++c) ok = ok && (c == 0 || out->push_back('\t')) && append_tabbed_field(out, result_->text(r, c));
    ok = ok && out->push_back('\n');
  }
  return ok;
}

bool DatabaseResultPane::to_csv(String* out) const {
  out->clear();
  bool ok = true;
  for (uint32_t c = 0; c < result_->column_count(); ++c) ok = ok && (c == 0 || out->push_back(',')) && append_csv_field(out, result_->column_name(c));
  ok = ok && out->push_back('\n');
  for (uint64_t r = 0; ok && r < result_->row_count(); ++r) {
    for (uint32_t c = 0; c < result_->column_count(); ++c) ok = ok && (c == 0 || out->push_back(',')) && append_csv_field(out, result_->text(r, c));   // (NULL is an empty field)
    ok = ok && out->push_back('\n');
  }
  return ok;
}

// --- The page ---------------------------------------------------------------------------------------------------------------------------------------------

DatabaseQueryPage::DatabaseQueryPage(allocators::IAllocator& allocator, IDatabaseWorkspace& workspace, ContextMenu* results_menu)
    : Panel(allocator), workspace_(workspace), results_menu_(results_menu), split_(allocator, Orientation::Vertical), editor_(allocator), results_(allocator), log_(allocator), panes_(allocator),
      path_(allocator), name_(allocator), status_(allocator), info_(allocator), database_(allocator), script_(allocator), worker_(allocator) {
  set_style(PanelStyle::Transparent);
  editor_.set_enter_command(true);   // (Ctrl+Enter runs the statement)
  editor_.on_changed(Handler::immediate(&DatabaseQueryPage::on_edited, this));
  log_.set_read_only(true);
  results_.add_page("Messages", &log_);
  results_.on_selection_changed(Handler::immediate(&DatabaseQueryPage::on_result_chosen, this));
  split_.set_dock(DockStyle::Fill);
  split_.set_proportional(true);
  split_.set_position(160);
  split_.set_minimums(60, 80);
  split_.set_panes(&editor_, &results_);
  add(&split_);
}

DatabaseQueryPage::~DatabaseQueryPage() {
  stop();
  worker_.stop();
}

void DatabaseQueryPage::set_document(StringView path, StringView name) {
  UiGuard lock(this);
  path_.assign(path);
  name_.assign(name);
}

void DatabaseQueryPage::bind(uint32_t source, StringView database) {
  UiGuard lock(this);
  if (source == source_ && database_.view().equals(database)) return;
  disconnect();
  source_ = source;
  database_.assign(database);
  workspace_.query_changed();
}

void DatabaseQueryPage::on_edited(void* self, Control&) { static_cast<DatabaseQueryPage*>(self)->workspace_.query_changed(); }

// --- The answers

DatabaseResultPane* DatabaseQueryPage::shown_result() {
  const int32_t index = results_.selected_page();
  return index >= 0 && static_cast<uint64_t>(index) < panes_.count() ? panes_[static_cast<uint64_t>(index)].get() : nullptr;   // (Messages is the last tab)
}

void DatabaseQueryPage::clear_results() {
  UiGuard lock(this);
  if (!on_screen()) return;
  while (results_.page_count() > 1) results_.remove_page(0);
  panes_.clear();
  update_info();
}

void DatabaseQueryPage::on_result_chosen(void* self, Control&) {
  auto* p = static_cast<DatabaseQueryPage*>(self);
  p->update_info();
  p->workspace_.query_changed();
}

// Beside the status: how many rows the shown table has and how long they took, as "name: value" pairs (which read the same for one row and many).
void DatabaseQueryPage::update_info() {
  const DatabaseResultPane* pane = shown_result();
  info_.clear();
  if (!pane) return;
  String rows(allocator()), time(allocator());
  rows.append_uint(pane->result().row_count());
  time.append_uint(pane->elapsed_ms());
  format_message(&info_, "Rows: %1   Time: %2 ms", rows.view(), time.view());
}

void DatabaseQueryPage::log_line(StringView text) {
  UiGuard lock(this);
  if (!on_screen()) return;
  const StringView before = log_.text();
  // (the oldest lines go when the log has grown long)
  uint64_t from = 0;
  if (before.size() + text.size() + 1 > kMaxLogBytes) {
    const uint64_t half = before.size() / 2;
    const uint64_t line = before.substr(half).find('\n');
    from = line == StringView::npos ? before.size() : half + line + 1;
  }
  String all(allocator());
  if (!all.append(before.substr(from)) || !all.append(text) || !all.push_back('\n')) [[unlikely]] return;
  log_.set_text(all.view());
  log_.set_caret(static_cast<uint32_t>(all.size()));
}

// The statement in the log: its first line, cut short.
void DatabaseQueryPage::log_run(StringView statement) {
  constexpr uint64_t kMost = 120;
  const uint64_t end = statement.find('\n');
  StringView first = end == StringView::npos ? statement : statement.first(end);
  const bool cut = first.size() > kMost || end != StringView::npos;
  if (first.size() > kMost) first = first.first(kMost);
  while (!first.empty() && (first[first.size() - 1] == '\r' || (static_cast<uint8_t>(first[first.size() - 1]) & 0xC0) == 0x80)) first = first.without_suffix(1);   // (not in the middle of a letter)
  String line(allocator());
  if (!line.assign("> ") || !line.append(first) || (cut && !line.append(" ..."))) [[unlikely]] return;
  log_line(line.view());
}

void DatabaseQueryPage::say(StringView text) {
  {
    UiGuard lock(this);
    if (!on_screen()) return;
    status_.assign(text);
  }
  workspace_.query_changed();
}

// --- Running ----------------------------------------------------------------------------------------------------------------------------------------------

bool DatabaseQueryPage::start(Job job) {
  UiGuard lock(this);
  if (running()) {
    say("A statement is still running. Wait for it, or choose Stop.");
    return false;
  }
  DatabaseSource source(allocator());
  if (!workspace_.databases() || !workspace_.sources() || !workspace_.sources()->find(source_, &source)) {
    say("Choose the connection to run this query on first.");
    return false;
  }
  const StringView text = editor_.text();
  selection_ = editor_.has_selection();
  from_ = selection_ ? editor_.selection_start() : 0;
  to_ = selection_ ? editor_.selection_end() : text.size();
  caret_ = editor_.caret();
  if ((job == Job::Statement || job == Job::Script) && text.substr(from_, to_ - from_).trimmed().empty()) {
    say("There is no statement to run. Type one first.");
    return false;
  }
  if (!script_.assign(text)) [[unlikely]] {
    say("There is not enough memory to run the query.");
    return false;
  }
  job_ = job;
  __atomic_store_n(&stop_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  say(connected() ? "Running..." : "Connecting...");
  worker_.post({&DatabaseQueryPage::on_work, this}, *this, false);
  return true;
}

void DatabaseQueryPage::stop() {
  if (!running()) return;
  __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
  kernel::ScopedMutex lock(session_mutex_);
  if (session_) session_->request_cancel();
}

void DatabaseQueryPage::disconnect() {
  stop();
  worker_.post({&DatabaseQueryPage::on_end_session, this}, *this, true);
}

void DatabaseQueryPage::on_work(void* self, Control&) { static_cast<DatabaseQueryPage*>(self)->work(); }
void DatabaseQueryPage::on_end_session(void* self, Control&) { static_cast<DatabaseQueryPage*>(self)->end_session(); }

void DatabaseQueryPage::end_session() {
  UniquePointer<database::IConnection> ended;
  {
    kernel::ScopedMutex lock(session_mutex_);
    ended = util::move(session_);
  }
  const bool was = __atomic_exchange_n(&connected_, false, __ATOMIC_ACQ_REL);
  __atomic_store_n(&in_transaction_, false, __ATOMIC_RELEASE);
  if (!was) return;
  ended.reset();
  log_line("Disconnected.");
  say("Disconnected.");
}

void DatabaseQueryPage::finish(StringView status) {
  bool open = false;
  {
    kernel::ScopedMutex lock(session_mutex_);
    open = session_ && session_->is_open();
    __atomic_store_n(&in_transaction_, open && session_->in_transaction(), __ATOMIC_RELEASE);
    if (!open) session_.reset();   // (the connection broke: the next run makes a new one)
  }
  __atomic_store_n(&connected_, open, __ATOMIC_RELEASE);
  job_ = Job::None;
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  say(status);
}

bool DatabaseQueryPage::ensure_connected() {
  if (session_ && session_->is_open()) return true;
  DatabaseSources& sources = *workspace_.sources();
  database::DatabaseManager& databases = *workspace_.databases();
  database::ConnectionOptions options(allocator());
  DatabaseSource source(allocator());
  String wanted(allocator());   // the database the query is for ("": the one the connection starts in)
  uint32_t id;
  bool ok;
  {
    UiGuard lock(this);
    id = source_;
    ok = on_screen() && sources.options(id, StringView(), &options) && sources.find(id, &source) && wanted.assign(database_.view());
  }
  if (!ok) {
    finish("The connection of this query is no longer there. Choose another one.");
    return false;
  }
  options.query_timeout_ms = kStatementTimeoutMs;
  UniquePointer<database::IConnection> fresh;
  database::DbError error(allocator());
  DbStatus status = databases.connect(options, &fresh, &error);
  // Signing in is done the way the connection says (the user may belong to its database); then the session goes to the database that is wanted. Where one
  // session cannot do that, it takes another one that starts there.
  if (status == DbStatus::Ok && fresh && !wanted.empty()) {
    String actual(allocator()), schema(allocator());
    static_cast<void>(fresh->current_scope(&actual, &schema));
    if (!actual.view().equals(wanted.view())) status = fresh->use_database(wanted.view());
    if (status == DbStatus::NotSupported) {
      fresh.reset();
      status = options.database.assign(wanted.view()) ? databases.connect(options, &fresh, &error) : DbStatus::OutOfMemory;
    } else if (status != DbStatus::Ok) {
      error.set(status, fresh->last_error().message.view());
      fresh.reset();
    }
  }
  options.password.wipe();
  String line(allocator());
  if (status != DbStatus::Ok || !fresh) {
    const database::IDatabaseDriver* driver = databases.find_driver(source.driver.view());
    if (status == DbStatus::AuthFailed && driver && driver->login_fields().login && !stopping()) {
      say("Waiting for the password...");
      workspace_.ask_password(id, sources.has_password(id) ? StringView("The user name or the password was not accepted.") : StringView(), *this);   // (password_answered() goes on)
      return false;
    }
    String reason(allocator());
    static_cast<void>(describe_error(error, status, &reason));
    format_message(&line, "\"%1\" could not be connected. The answer was: %2", source.name.view(), reason.view());
    log_line(line.view());
    finish("Not connected.");
    return false;
  }
  const char* pattern = fresh->server_version().empty() ? "Connected to \"%1\"." : fresh->encrypted() ? "Connected to \"%1\" (version %2, encrypted)." : "Connected to \"%1\" (version %2).";
  format_message(&line, pattern, source.name.view(), fresh->server_version());
  {
    kernel::ScopedMutex lock(session_mutex_);
    session_ = util::move(fresh);
  }
  __atomic_store_n(&connected_, true, __ATOMIC_RELEASE);
  log_line(line.view());
  return true;
}

void DatabaseQueryPage::password_answered(uint32_t, bool given) {
  if (!running()) return;
  if (given) {
    say("Connecting...");
    worker_.post({&DatabaseQueryPage::on_work, this}, *this, false);
  } else {
    finish("Not connected.");
  }
}

void DatabaseQueryPage::work() {
  if (job_ == Job::None || !ensure_connected()) return;
  if (stopping()) {
    finish("Stopped.");
    return;
  }
  if (job_ == Job::Statement || job_ == Job::Script) {
    run_statements();
    return;
  }
  const bool commit = job_ == Job::Commit;
  const DbStatus status = commit ? session_->commit() : session_->rollback();
  if (status != DbStatus::Ok) {
    String reason(allocator());
    static_cast<void>(describe_error(session_->last_error(), status, &reason));
    log_line(reason.view());
    finish(commit ? "The changes were not committed. See the messages." : "The changes were not rolled back. See the messages.");
    return;
  }
  log_line(commit ? "Committed." : "Rolled back.");
  finish(commit ? "Committed." : "Rolled back.");
}

void DatabaseQueryPage::run_statements() {
  clear_results();
  List<SqlSpan> all(allocator()), chosen(allocator());
  const StringView part = script_.view().substr(from_, to_ - from_);
  bool ok = database::split_script(part, session_->dialect(), &all);
  if (ok && job_ == Job::Statement && !selection_) {
    SqlSpan one;
    if (database::statement_at(all, caret_, &one)) ok = chosen.push_back(one);
  } else {
    for (const SqlSpan& span : all) ok = ok && chosen.push_back(span);
  }
  if (!ok) [[unlikely]] {
    finish("There is not enough memory to run the query.");
    return;
  }
  if (chosen.empty()) {
    finish("There is no statement to run. Type one first.");
    return;
  }
  say("Running...");
  uint32_t tables = 0;
  uint64_t done = 0, total_ms = 0;
  DbStatus status = DbStatus::Ok;
  String last(allocator()), line(allocator());
  for (const SqlSpan& span : chosen) {
    const StringView sql = part.substr(span.begin, span.end - span.begin);
    for (uint32_t turn = 0; turn < span.repeat && status == DbStatus::Ok; ++turn) {
      if (stopping()) {
        status = DbStatus::Cancelled;
        break;
      }
      log_run(sql);
      database::DbResultList answers(allocator());
      const uint64_t started = workspace_.now_us();
      status = session_->execute_all(sql, &answers);
      const uint64_t elapsed = (workspace_.now_us() - started) / 1000;
      total_ms += elapsed;
      if (!session_->messages().empty()) log_line(session_->messages());
      String time(allocator()), count(allocator());
      time.append_uint(elapsed);
      for (auto& answer : answers) {
        if (!answer) continue;
        last.assign(answer->command());
        count.clear();
        if (answer->column_count() == 0) {
          count.append_uint(answer->rows_affected());
          format_message(&line, "%1   Rows changed: %2   Time: %3 ms", last.empty() ? StringView("Done.") : last.view(), count.view(), time.view());
          log_line(line.view());
          continue;
        }
        count.append_uint(answer->row_count());
        format_message(&line, "%1   Rows: %2   Time: %3 ms", last.empty() ? StringView("Done.") : last.view(), count.view(), time.view());
        log_line(line.view());
        if (++tables > kMaxResults) continue;
        auto pane = UniquePointer<DatabaseResultPane>::make(allocator(), allocator(), util::move(answer), elapsed);
        if (!pane) [[unlikely]] continue;
        if (results_menu_) pane->grid().set_context_menu(results_menu_);
        // The tables come before the tab "Messages", which stays the last.
        UiGuard lock(this);
        if (!on_screen()) continue;
        String title(allocator());
        if (!title.assign("Result ") || !title.append_uint(tables)) [[unlikely]] continue;
        DatabaseResultPane* shown = pane.get();
        if (!panes_.push_back(util::move(pane))) [[unlikely]] continue;
        results_.insert_page(results_.page_count() - 1, title.view(), shown);
      }
      if (status != DbStatus::Ok) break;
      if (answers.empty()) log_line("Done.");
      ++done;
    }
    if (status == DbStatus::Ok) continue;
    if (status == DbStatus::Cancelled) {
      log_line("Stopped.");
      break;
    }
    String reason(allocator());
    static_cast<void>(describe_error(session_->last_error(), status, &reason));
    format_message(&line, "Error: %1", reason.view());
    log_line(line.view());
    // The caret goes to the statement at fault, when there was more than one to choose from and the text is still the same. (It is not selected: running
    // the script again would then run that statement alone.)
    UiGuard lock(this);
    if (on_screen() && chosen.count() > 1 && !selection_ && editor_.text().equals(script_.view())) editor_.set_caret(static_cast<uint32_t>(from_ + span.begin));
    break;
  }
  if (tables > kMaxResults) {
    String most(allocator());
    most.append_uint(kMaxResults);
    format_message(&line, "Only the first %1 tables are shown.", most.view());
    log_line(line.view());
  }
  {
    UiGuard lock(this);
    // The first table is what one wants to see; what went wrong is in the messages.
    if (on_screen()) {
      results_.select_page(status == DbStatus::Ok && panes_.count() ? 0 : static_cast<int32_t>(results_.page_count()) - 1);
      update_info();
    }
  }
  if (status == DbStatus::Cancelled) finish("Stopped.");
  else if (status != DbStatus::Ok) finish(session_->is_open() ? "The statement failed. See the messages." : "The connection was lost. See the messages.");
  else if (done > 1) {
    String count(allocator()), time(allocator());
    count.append_uint(done);
    time.append_uint(total_ms);
    format_message(&line, "Statements run: %1   Time: %2 ms", count.view(), time.view());
    finish(line.view());
  } else {
    finish(last.empty() ? StringView("Done.") : last.view());
  }
}

}  // namespace desktop
