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

// The email application's messages, kept in the application's own storage: one database file, /AppStore/Email/email.db
// (filesystem::layout::kEmailDatabase), so they are still there after a restart.
//
//   email_messages (message_id INTEGER PRIMARY KEY, folder INTEGER, sender TEXT, recipients TEXT, copies TEXT, subject TEXT, body TEXT,
//                   sent_at INTEGER, is_read INTEGER, is_starred INTEGER, task_id INTEGER, event_id INTEGER, remote_id TEXT)
//   email_account (account_id INTEGER PRIMARY KEY, address TEXT, user_name TEXT, smtp_host TEXT, smtp_port INTEGER,
//                  smtp_security INTEGER, imap_host TEXT, imap_port INTEGER, imap_security INTEGER)
//   email_account_protocol (account_id INTEGER PRIMARY KEY, incoming_protocol INTEGER)   -- IMAP, POP3 or Exchange; a missing row is IMAP
//
// `imap_host`, `imap_port` and `imap_security` hold the incoming server of the chosen protocol (IMAP, POP3 or the Exchange EWS server).
// A message belongs to one MailFolder (Inbox, Drafts, Sent, Archive, Trash or Junk). `sent_at` is a local time in minutes since 1970-01-01 00:00
// (see CalendarStore.hpp), 0 when it is not known. A message can be linked to one item of the to-do list (`task_id`) and one appointment of the
// calendar (`event_id`), so that the Email window can say that a task or a meeting was made from it; the linked item itself stays in its own
// application's database. Every change is on disk when the call returns. Safe to use from any thread.
#pragma once
#include "Database/Local/LocalDatabase.hpp"
#include "Network/Mail/MailTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace desktop {

enum class MailFolder : uint8_t { Inbox, Drafts, Sent, Archive, Trash, Junk };
constexpr uint32_t kMailFolderCount = 6;
// The name of a folder as the Email window shows it.
const char* folder_name(MailFolder folder);

class EmailStore {
 public:
  static constexpr uint32_t kMaxMessages = 20000, kMaxSubjectBytes = 500, kMaxAddressBytes = 1000, kMaxBodyBytes = 256 * 1024,
                        kMaxRemoteIdBytes = 2048;

  struct Message {
    explicit Message(allocators::IAllocator& allocator)
        : from(allocator), to(allocator), cc(allocator), subject(allocator), body(allocator), remote_id(allocator) {}
    uint32_t id = 0;
    MailFolder folder = MailFolder::Inbox;
    String from, to, cc, subject, body;   // `to` and `cc` hold comma-separated addresses
    String remote_id;                     // the IMAP UID the message was received with (empty: written here)
    int64_t sent_at = 0;                  // local minutes since 1970-01-01 00:00; 0: not known
    bool read = false, starred = false;
    uint32_t task_id = 0;    // the to-do item made from it (0: none)
    uint32_t event_id = 0;   // the calendar appointment made from it (0: none)
  };

  // `files` is the filesystem the database lives on (nullptr: the messages are only kept in memory). It must outlive the store.
  EmailStore(allocators::IAllocator& allocator, filesystem::IFileSystem* files);

  // True while the messages are kept in the file.
  bool persistent() const { return database_.persistent(); }
  uint32_t count() const;                     // all messages
  uint32_t count(MailFolder folder) const;
  uint32_t unread_count() const;              // all inbox messages that were not read
  uint32_t unread_count(MailFolder folder) const;
  uint64_t version() const;

  // Adds a message to a folder; returns its number, 0 if it was refused (too many messages, or the database could not be written). Long fields
  // are cut at their limits. A new message is unread unless `read` is true.
  uint32_t add(MailFolder folder, StringView from, StringView to, StringView cc, StringView subject, StringView body, int64_t sent_at = 0, bool read = false);
  // Adds a message read from a mail server. 0 when a message with the same `remote_id` is already kept.
  uint32_t add_received(MailFolder folder, StringView from, StringView to, StringView cc, StringView subject, StringView body, int64_t sent_at, bool read, StringView remote_id);
  bool has_remote_id(StringView remote_id) const;
  // The mail server settings (the password and the Exchange OAuth2 token are kept in memory only, and are empty after a restart until set again).
  bool account(network::mail::MailAccount* out) const;
  bool set_account(const network::mail::MailAccount& account);
  // Changes the writer, recipients, subject and body of a message (a draft, say). False if there is none with that number or on failure.
  bool update(uint32_t id, StringView from, StringView to, StringView cc, StringView subject, StringView body);
  bool set_folder(uint32_t id, MailFolder folder);
  // Moves a draft to Sent, marks it read and gives it the time it was sent.
  bool mark_sent(uint32_t id, int64_t sent_at);
  bool set_read(uint32_t id, bool read);
  bool set_starred(uint32_t id, bool starred);
  bool remove(uint32_t id);
  // Deletes every message in Trash; returns how many.
  uint32_t empty_trash();
  // Links the message to a to-do item or a calendar appointment (0: no link). False if there is no such message or on failure.
  bool set_task(uint32_t id, uint32_t task_id);
  bool set_event(uint32_t id, uint32_t event_id);
  bool get(uint32_t id, Message* out) const;

  // The messages of one folder, the newest first (those with no time last, in the order added). `out` is cleared first.
  void messages(MailFolder folder, List<Message>* out) const;
  // Every message whose writer, recipients, subject or body contains `text` (without regard to letter case), the newest first.
  void search(StringView text, List<Message>* out) const;

 private:
  static bool valid(MailFolder folder);
  bool add_rows(const Message& message);
  bool run(StringView sql, ArrayView<const database::DbParam> params);
  void migrate_remote_id();
  void load_account();
  void load();
  Message* find(uint32_t id);
  const Message* find(uint32_t id) const;
  static bool copy(allocators::IAllocator& allocator, const Message& from, Message* to);

  allocators::IAllocator& allocator_;
  database::local::LocalDatabase database_;
  database::local::LocalConnection connection_;
  mutable kernel::Mutex mutex_;
  List<Message> messages_;   // in order of number
  network::mail::MailAccount account_;
  uint32_t next_id_ = 1;
  uint64_t version_ = 0;
};

}  // namespace desktop
