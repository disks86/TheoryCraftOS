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

#include "Desktop/EmailStore.hpp"
#include "FileSystem/SystemLayout.hpp"

namespace desktop {

using database::DbParam;
using database::DbStatus;

namespace {

char fold_letter(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool contains_ignore_case(StringView text, StringView needle) {
  if (needle.empty()) return true;
  if (needle.size() > text.size()) return false;
  for (uint64_t i = 0; i + needle.size() <= text.size(); ++i) {
    bool same = true;
    for (uint64_t j = 0; j < needle.size(); ++j) {
      if (fold_letter(text[i + j]) != fold_letter(needle[j])) {
        same = false;
        break;
      }
    }
    if (same) return true;
  }
  return false;
}

// The newest first; messages with no time come after those with one.
bool newer_first(const EmailStore::Message& a, const EmailStore::Message& b) {
  if (a.sent_at != b.sent_at) {
    if (a.sent_at == 0) return false;
    if (b.sent_at == 0) return true;
    return a.sent_at > b.sent_at;
  }
  return a.id > b.id;
}

}  // namespace

const char* folder_name(MailFolder folder) {
  static const char* const kNames[kMailFolderCount] = {"Inbox", "Drafts", "Sent", "Archive", "Trash", "Junk"};
  const uint8_t index = static_cast<uint8_t>(folder);
  return index < kMailFolderCount ? kNames[index] : "";
}

namespace {
constexpr const char* kCreateMessages =
    "CREATE TABLE IF NOT EXISTS email_messages (message_id INTEGER PRIMARY KEY, folder INTEGER, sender TEXT, recipients TEXT, copies TEXT, "
    "subject TEXT, body TEXT, sent_at INTEGER, is_read INTEGER, is_starred INTEGER, task_id INTEGER, event_id INTEGER, remote_id TEXT)";
constexpr const char* kCreateAccount =
    "CREATE TABLE IF NOT EXISTS email_account (account_id INTEGER PRIMARY KEY, address TEXT, user_name TEXT, smtp_host TEXT, smtp_port INTEGER, "
    "smtp_security INTEGER, imap_host TEXT, imap_port INTEGER, imap_security INTEGER)";
constexpr const char* kCreateAccountProtocol =
    "CREATE TABLE IF NOT EXISTS email_account_protocol (account_id INTEGER PRIMARY KEY, incoming_protocol INTEGER)";
}  // namespace

EmailStore::EmailStore(allocators::IAllocator& allocator, filesystem::IFileSystem* files)
    : allocator_(allocator), database_(allocator, files, filesystem::layout::kEmailDatabase), connection_(allocator, database_), messages_(allocator),
      account_(allocator) {
  database_.open();   // (memory only if the file cannot be used: the mail still works for this session)
  if (run(kCreateMessages, ArrayView<const DbParam>()) && run(kCreateAccount, ArrayView<const DbParam>()) &&
      run(kCreateAccountProtocol, ArrayView<const DbParam>())) {
    migrate_remote_id();
    load_account();
    load();
  }
}

// The table of the first version has no remote_id column. It is made again with one and the rows are put back, all in one transaction.
void EmailStore::migrate_remote_id() {
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT remote_id FROM email_messages LIMIT 1", &rows) == DbStatus::Ok) return;
  if (connection_.execute("SELECT message_id, folder, sender, recipients, copies, subject, body, sent_at, is_read, is_starred, task_id, event_id "
                          "FROM email_messages ORDER BY message_id",
                          &rows) != DbStatus::Ok ||
      !rows || connection_.begin() != DbStatus::Ok)
    return;
  bool ok = run("DROP TABLE email_messages", ArrayView<const DbParam>()) && run(kCreateMessages, ArrayView<const DbParam>());
  for (uint64_t r = 0; ok && r < rows->row_count(); ++r) {
    int64_t id = 0, folder = 0, sent_at = 0, is_read = 0, is_starred = 0, task_id = 0, event_id = 0;
    const bool fields_ok = rows->get_int(r, 0, &id) && rows->get_int(r, 1, &folder) && rows->get_int(r, 7, &sent_at) &&
                           rows->get_int(r, 8, &is_read) && rows->get_int(r, 9, &is_starred) && rows->get_int(r, 10, &task_id) &&
                           rows->get_int(r, 11, &event_id);
    if (!fields_ok) {
      ok = false;
      break;
    }
    const DbParam params[] = {DbParam::from_int(id), DbParam::from_int(folder), DbParam::from_text(rows->text(r, 2)),
                              DbParam::from_text(rows->text(r, 3)), DbParam::from_text(rows->text(r, 4)), DbParam::from_text(rows->text(r, 5)),
                              DbParam::from_text(rows->text(r, 6)), DbParam::from_int(sent_at), DbParam::from_int(is_read),
                              DbParam::from_int(is_starred), DbParam::from_int(task_id), DbParam::from_int(event_id), DbParam::from_text(StringView())};
    ok = run("INSERT INTO email_messages VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(params, 13));
  }
  if (ok && connection_.commit() == DbStatus::Ok) return;
  static_cast<void>(connection_.rollback());
}

void EmailStore::load_account() {
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT address, user_name, smtp_host, smtp_port, smtp_security, imap_host, imap_port, imap_security "
                          "FROM email_account WHERE account_id = 1",
                          &rows) != DbStatus::Ok ||
      !rows || rows->row_count() == 0)
    return;
  int64_t smtp_port = 587, smtp_security = static_cast<int64_t>(network::mail::MailSecurity::StartTls), imap_port = 993,
          imap_security = static_cast<int64_t>(network::mail::MailSecurity::ImplicitTls);
  rows->get_int(0, 3, &smtp_port);
  rows->get_int(0, 4, &smtp_security);
  rows->get_int(0, 6, &imap_port);
  rows->get_int(0, 7, &imap_security);
  account_.address.assign(rows->text(0, 0));
  account_.user.assign(rows->text(0, 1));
  account_.password.clear();
  account_.oauth_token.clear();
  account_.smtp_host.assign(rows->text(0, 2));
  account_.smtp_port = smtp_port > 0 && smtp_port <= 0xFFFF ? static_cast<uint16_t>(smtp_port) : 587;
  account_.smtp_security = smtp_security >= 0 && smtp_security <= static_cast<int64_t>(network::mail::MailSecurity::ImplicitTls)
                               ? static_cast<network::mail::MailSecurity>(smtp_security) : network::mail::MailSecurity::StartTls;
  account_.imap_host.assign(rows->text(0, 5));
  account_.imap_port = imap_port > 0 && imap_port <= 0xFFFF ? static_cast<uint16_t>(imap_port) : 993;
  account_.imap_security = imap_security >= 0 && imap_security <= static_cast<int64_t>(network::mail::MailSecurity::ImplicitTls)
                               ? static_cast<network::mail::MailSecurity>(imap_security) : network::mail::MailSecurity::ImplicitTls;
  // A database from before POP3 and Exchange has no protocol row: it is an IMAP account.
  account_.incoming_protocol = network::mail::MailProtocol::Imap;
  UniquePointer<database::IResultSet> protocol_rows;
  if (connection_.execute("SELECT incoming_protocol FROM email_account_protocol WHERE account_id = 1", &protocol_rows) == DbStatus::Ok && protocol_rows &&
      protocol_rows->row_count() > 0) {
    int64_t protocol = 0;
    if (protocol_rows->get_int(0, 0, &protocol) && protocol >= 0 && protocol <= static_cast<int64_t>(network::mail::MailProtocol::Exchange))
      account_.incoming_protocol = static_cast<network::mail::MailProtocol>(protocol);
  }
}

bool EmailStore::run(StringView sql, ArrayView<const DbParam> params) { return connection_.execute(sql, params, nullptr) == DbStatus::Ok; }

bool EmailStore::valid(MailFolder folder) { return static_cast<uint8_t>(folder) < kMailFolderCount; }

void EmailStore::load() {
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT message_id, folder, sender, recipients, copies, subject, body, sent_at, is_read, is_starred, task_id, event_id, remote_id "
                          "FROM email_messages ORDER BY message_id",
                          &rows) != DbStatus::Ok ||
      !rows)
    return;
  for (uint64_t r = 0; r < rows->row_count() && messages_.count() < kMaxMessages; ++r) {
    int64_t id = 0, folder = 0, sent_at = 0, is_read = 0, is_starred = 0, task_id = 0, event_id = 0;
    if (!rows->get_int(r, 0, &id) || id <= 0 || id > 0x7FFFFFFF) continue;
    rows->get_int(r, 1, &folder);
    rows->get_int(r, 7, &sent_at);
    rows->get_int(r, 8, &is_read);
    rows->get_int(r, 9, &is_starred);
    rows->get_int(r, 10, &task_id);
    rows->get_int(r, 11, &event_id);
    if (folder < 0 || folder >= static_cast<int64_t>(kMailFolderCount)) continue;   // (a damaged row)
    if (messages_.count() > 0 && messages_[messages_.count() - 1].id >= id) continue;   // (numbers are unique and ascending)
    Message message(allocator_);
    message.id = static_cast<uint32_t>(id);
    message.folder = static_cast<MailFolder>(folder);
    message.sent_at = sent_at > 0 ? sent_at : 0;
    message.read = is_read != 0;
    message.starred = is_starred != 0;
    message.task_id = task_id > 0 && task_id <= 0x7FFFFFFF ? static_cast<uint32_t>(task_id) : 0;
    message.event_id = event_id > 0 && event_id <= 0x7FFFFFFF ? static_cast<uint32_t>(event_id) : 0;
    StringView from = rows->text(r, 2), to = rows->text(r, 3), cc = rows->text(r, 4), subject = rows->text(r, 5), body = rows->text(r, 6),
               remote_id = rows->text(r, 12);
    if (from.size() > kMaxAddressBytes) from = from.first(kMaxAddressBytes);
    if (to.size() > kMaxAddressBytes) to = to.first(kMaxAddressBytes);
    if (cc.size() > kMaxAddressBytes) cc = cc.first(kMaxAddressBytes);
    if (subject.size() > kMaxSubjectBytes) subject = subject.first(kMaxSubjectBytes);
    if (body.size() > kMaxBodyBytes) body = body.first(kMaxBodyBytes);
    if (remote_id.size() > kMaxRemoteIdBytes) remote_id = remote_id.first(kMaxRemoteIdBytes);
    if (!message.from.assign(from) || !message.to.assign(to) || !message.cc.assign(cc) || !message.subject.assign(subject) ||
        !message.body.assign(body) || !message.remote_id.assign(remote_id)) continue;
    if (!messages_.push_back(static_cast<Message&&>(message))) continue;
    next_id_ = static_cast<uint32_t>(id) + 1;
  }
}

EmailStore::Message* EmailStore::find(uint32_t id) {
  for (Message& message : messages_)
    if (message.id == id) return &message;
  return nullptr;
}
const EmailStore::Message* EmailStore::find(uint32_t id) const {
  for (const Message& message : messages_)
    if (message.id == id) return &message;
  return nullptr;
}

bool EmailStore::copy(allocators::IAllocator&, const Message& from, Message* to) {
  to->id = from.id;
  to->folder = from.folder;
  to->sent_at = from.sent_at;
  to->read = from.read;
  to->starred = from.starred;
  to->task_id = from.task_id;
  to->event_id = from.event_id;
  return to->from.assign(from.from.view()) && to->to.assign(from.to.view()) && to->cc.assign(from.cc.view()) &&
         to->subject.assign(from.subject.view()) && to->body.assign(from.body.view()) && to->remote_id.assign(from.remote_id.view());
}

bool EmailStore::add_rows(const Message& message) {
  const DbParam params[] = {DbParam::from_int(message.id), DbParam::from_int(static_cast<int64_t>(message.folder)),
                            DbParam::from_text(message.from.view()), DbParam::from_text(message.to.view()), DbParam::from_text(message.cc.view()),
                            DbParam::from_text(message.subject.view()), DbParam::from_text(message.body.view()), DbParam::from_int(message.sent_at),
                            DbParam::from_int(message.read ? 1 : 0), DbParam::from_int(message.starred ? 1 : 0),
                            DbParam::from_int(message.task_id), DbParam::from_int(message.event_id), DbParam::from_text(message.remote_id.view())};
  return run("INSERT INTO email_messages VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(params, 13));
}

uint32_t EmailStore::count() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(messages_.count());
}

uint32_t EmailStore::count(MailFolder folder) const {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(folder)) return 0;
  uint32_t n = 0;
  for (const Message& message : messages_) n += message.folder == folder ? 1 : 0;
  return n;
}

uint32_t EmailStore::unread_count() const { return unread_count(MailFolder::Inbox); }

uint32_t EmailStore::unread_count(MailFolder folder) const {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(folder)) return 0;
  uint32_t n = 0;
  for (const Message& message : messages_) n += message.folder == folder && !message.read ? 1 : 0;
  return n;
}

uint64_t EmailStore::version() const {
  kernel::ScopedMutex lock(mutex_);
  return version_;
}

uint32_t EmailStore::add(MailFolder folder, StringView from, StringView to, StringView cc, StringView subject, StringView body, int64_t sent_at, bool read) {
  return add_received(folder, from, to, cc, subject, body, sent_at, read, StringView());
}

uint32_t EmailStore::add_received(MailFolder folder, StringView from, StringView to, StringView cc, StringView subject, StringView body,
                                  int64_t sent_at, bool read, StringView remote_id) {
  if (from.size() > kMaxAddressBytes) from = from.first(kMaxAddressBytes);
  if (to.size() > kMaxAddressBytes) to = to.first(kMaxAddressBytes);
  if (cc.size() > kMaxAddressBytes) cc = cc.first(kMaxAddressBytes);
  if (subject.size() > kMaxSubjectBytes) subject = subject.first(kMaxSubjectBytes);
  if (body.size() > kMaxBodyBytes) body = body.first(kMaxBodyBytes);
  if (remote_id.size() > kMaxRemoteIdBytes) remote_id = remote_id.first(kMaxRemoteIdBytes);
  kernel::ScopedMutex lock(mutex_);
  if (!valid(folder) || messages_.count() >= kMaxMessages || next_id_ == 0x7FFFFFFF) return 0;
  if (!remote_id.empty())
    for (const Message& existing : messages_)
      if (!existing.remote_id.empty() && existing.remote_id.view().equals(remote_id)) return 0;
  Message message(allocator_);
  message.id = next_id_;
  message.folder = folder;
  message.sent_at = sent_at > 0 ? sent_at : 0;
  message.read = read;
  if (!message.from.assign(from) || !message.to.assign(to) || !message.cc.assign(cc) || !message.subject.assign(subject) ||
      !message.body.assign(body) || !message.remote_id.assign(remote_id))
    return 0;
  if (!add_rows(message)) return 0;
  if (!messages_.push_back(static_cast<Message&&>(message))) {
    const DbParam gone[] = {DbParam::from_int(next_id_)};
    run("DELETE FROM email_messages WHERE message_id = ?", ArrayView<const DbParam>(gone, 1));
    return 0;
  }
  ++version_;
  return next_id_++;
}

bool EmailStore::has_remote_id(StringView remote_id) const {
  if (remote_id.empty()) return false;
  kernel::ScopedMutex lock(mutex_);
  for (const Message& message : messages_)
    if (!message.remote_id.empty() && message.remote_id.view().equals(remote_id)) return true;
  return false;
}

bool EmailStore::account(network::mail::MailAccount* out) const {
  if (!out) return false;
  kernel::ScopedMutex lock(mutex_);
  return out->copy_from(account_);
}

bool EmailStore::set_account(const network::mail::MailAccount& account) {
  kernel::ScopedMutex lock(mutex_);
  if (!account_.copy_from(account)) return false;
  uint16_t smtp_port = account.smtp_port ? account.smtp_port : 587, imap_port = account.imap_port ? account.imap_port : 993;
  const DbParam params[] = {DbParam::from_text(account.address.view()), DbParam::from_text(account.user.view()),
                            DbParam::from_text(account.smtp_host.view()), DbParam::from_int(smtp_port),
                            DbParam::from_int(static_cast<int64_t>(account.smtp_security)), DbParam::from_text(account.imap_host.view()),
                            DbParam::from_int(imap_port), DbParam::from_int(static_cast<int64_t>(account.imap_security))};
  const DbParam protocol[] = {DbParam::from_int(static_cast<int64_t>(account.incoming_protocol))};
  (void)(run("DELETE FROM email_account WHERE account_id = 1", ArrayView<const DbParam>()) &&
         run("INSERT INTO email_account (account_id, address, user_name, smtp_host, smtp_port, smtp_security, imap_host, imap_port, imap_security) "
             "VALUES (1, ?, ?, ?, ?, ?, ?, ?, ?)",
             ArrayView<const DbParam>(params, 8)) &&
         run("DELETE FROM email_account_protocol WHERE account_id = 1", ArrayView<const DbParam>()) &&
         run("INSERT INTO email_account_protocol (account_id, incoming_protocol) VALUES (1, ?)", ArrayView<const DbParam>(protocol, 1)));
  // The password and OAuth2 token are not written to disk. The settings stay in memory and work for this session when the disk cannot be written.
  ++version_;
  return true;
}

bool EmailStore::update(uint32_t id, StringView from, StringView to, StringView cc, StringView subject, StringView body) {
  if (from.size() > kMaxAddressBytes) from = from.first(kMaxAddressBytes);
  if (to.size() > kMaxAddressBytes) to = to.first(kMaxAddressBytes);
  if (cc.size() > kMaxAddressBytes) cc = cc.first(kMaxAddressBytes);
  if (subject.size() > kMaxSubjectBytes) subject = subject.first(kMaxSubjectBytes);
  if (body.size() > kMaxBodyBytes) body = body.first(kMaxBodyBytes);
  kernel::ScopedMutex lock(mutex_);
  Message* message = find(id);
  if (!message) return false;
  String f(allocator_), t(allocator_), c(allocator_), s(allocator_), b(allocator_);
  if (!f.assign(from) || !t.assign(to) || !c.assign(cc) || !s.assign(subject) || !b.assign(body)) return false;
  const DbParam params[] = {DbParam::from_text(from), DbParam::from_text(to), DbParam::from_text(cc), DbParam::from_text(subject),
                            DbParam::from_text(body), DbParam::from_int(id)};
  if (!run("UPDATE email_messages SET sender = ?, recipients = ?, copies = ?, subject = ?, body = ? WHERE message_id = ?", ArrayView<const DbParam>(params, 6)))
    return false;
  message->from.assign(f.view());
  message->to.assign(t.view());
  message->cc.assign(c.view());
  message->subject.assign(s.view());
  message->body.assign(b.view());
  ++version_;
  return true;
}

bool EmailStore::set_folder(uint32_t id, MailFolder folder) {
  kernel::ScopedMutex lock(mutex_);
  Message* message = find(id);
  if (!message || !valid(folder)) return false;
  const DbParam params[] = {DbParam::from_int(static_cast<int64_t>(folder)), DbParam::from_int(id)};
  if (!run("UPDATE email_messages SET folder = ? WHERE message_id = ?", ArrayView<const DbParam>(params, 2))) return false;
  message->folder = folder;
  ++version_;
  return true;
}

bool EmailStore::mark_sent(uint32_t id, int64_t sent_at) {
  kernel::ScopedMutex lock(mutex_);
  Message* message = find(id);
  if (!message) return false;
  if (sent_at < 0) sent_at = 0;
  const DbParam params[] = {DbParam::from_int(static_cast<int64_t>(MailFolder::Sent)), DbParam::from_int(sent_at), DbParam::from_int(id)};
  if (!run("UPDATE email_messages SET folder = ?, is_read = 1, sent_at = ? WHERE message_id = ?", ArrayView<const DbParam>(params, 3))) return false;
  message->folder = MailFolder::Sent;
  message->read = true;
  message->sent_at = sent_at;
  ++version_;
  return true;
}

bool EmailStore::set_read(uint32_t id, bool read) {
  kernel::ScopedMutex lock(mutex_);
  Message* message = find(id);
  if (!message) return false;
  if (message->read == read) return true;
  const DbParam params[] = {DbParam::from_int(read ? 1 : 0), DbParam::from_int(id)};
  if (!run("UPDATE email_messages SET is_read = ? WHERE message_id = ?", ArrayView<const DbParam>(params, 2))) return false;
  message->read = read;
  ++version_;
  return true;
}

bool EmailStore::set_starred(uint32_t id, bool starred) {
  kernel::ScopedMutex lock(mutex_);
  Message* message = find(id);
  if (!message) return false;
  if (message->starred == starred) return true;
  const DbParam params[] = {DbParam::from_int(starred ? 1 : 0), DbParam::from_int(id)};
  if (!run("UPDATE email_messages SET is_starred = ? WHERE message_id = ?", ArrayView<const DbParam>(params, 2))) return false;
  message->starred = starred;
  ++version_;
  return true;
}

bool EmailStore::remove(uint32_t id) {
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = 0; i < messages_.count(); ++i) {
    if (messages_[i].id != id) continue;
    const DbParam params[] = {DbParam::from_int(id)};
    if (!run("DELETE FROM email_messages WHERE message_id = ?", ArrayView<const DbParam>(params, 1))) return false;
    messages_.remove_at(i);
    ++version_;
    return true;
  }
  return false;
}

uint32_t EmailStore::empty_trash() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const Message& message : messages_) n += message.folder == MailFolder::Trash ? 1 : 0;
  if (n == 0) return 0;
  const DbParam folder[] = {DbParam::from_int(static_cast<int64_t>(MailFolder::Trash))};
  if (!run("DELETE FROM email_messages WHERE folder = ?", ArrayView<const DbParam>(folder, 1))) return 0;
  for (uint64_t i = messages_.count(); i > 0; --i)
    if (messages_[i - 1].folder == MailFolder::Trash) messages_.remove_at(i - 1);
  ++version_;
  return n;
}

bool EmailStore::set_task(uint32_t id, uint32_t task_id) {
  kernel::ScopedMutex lock(mutex_);
  Message* message = find(id);
  if (!message) return false;
  const DbParam params[] = {DbParam::from_int(task_id), DbParam::from_int(id)};
  if (!run("UPDATE email_messages SET task_id = ? WHERE message_id = ?", ArrayView<const DbParam>(params, 2))) return false;
  message->task_id = task_id;
  ++version_;
  return true;
}

bool EmailStore::set_event(uint32_t id, uint32_t event_id) {
  kernel::ScopedMutex lock(mutex_);
  Message* message = find(id);
  if (!message) return false;
  const DbParam params[] = {DbParam::from_int(event_id), DbParam::from_int(id)};
  if (!run("UPDATE email_messages SET event_id = ? WHERE message_id = ?", ArrayView<const DbParam>(params, 2))) return false;
  message->event_id = event_id;
  ++version_;
  return true;
}

bool EmailStore::get(uint32_t id, Message* out) const {
  kernel::ScopedMutex lock(mutex_);
  const Message* message = find(id);
  return message && copy(allocator_, *message, out);
}

void EmailStore::messages(MailFolder folder, List<Message>* out) const {
  kernel::ScopedMutex lock(mutex_);
  out->clear();
  if (!valid(folder)) return;
  List<Message> matching(allocator_);
  for (const Message& message : messages_) {
    if (message.folder != folder) continue;
    Message item(allocator_);
    if (!copy(allocator_, message, &item) || !matching.push_back(static_cast<Message&&>(item))) return;
  }
  // Newest first: insert each message before the first one that is older (a small list; the folder is shown whole).
  for (const Message& message : matching) {
    uint64_t at = 0;
    while (at < out->count() && !newer_first(message, (*out)[at])) ++at;
    Message item(allocator_);
    if (!copy(allocator_, message, &item) || !out->insert(at, static_cast<Message&&>(item))) return;
  }
}

void EmailStore::search(StringView text, List<Message>* out) const {
  kernel::ScopedMutex lock(mutex_);
  out->clear();
  List<Message> matching(allocator_);
  for (const Message& message : messages_) {
    if (!contains_ignore_case(message.from.view(), text) && !contains_ignore_case(message.to.view(), text) &&
        !contains_ignore_case(message.cc.view(), text) && !contains_ignore_case(message.subject.view(), text) &&
        !contains_ignore_case(message.body.view(), text))
      continue;
    Message item(allocator_);
    if (!copy(allocator_, message, &item) || !matching.push_back(static_cast<Message&&>(item))) return;
  }
  for (const Message& message : matching) {
    uint64_t at = 0;
    while (at < out->count() && !newer_first(message, (*out)[at])) ++at;
    Message item(allocator_);
    if (!copy(allocator_, message, &item) || !out->insert(at, static_cast<Message&&>(item))) return;
  }
}

}  // namespace desktop
