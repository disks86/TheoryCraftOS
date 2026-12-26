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

// Host-side test of the email application's storage: messages go into folders, are read, starred, moved, linked to a task and an appointment and
// deleted, are searched without regard to letter case, and survive a restart (a new store on the same filesystem). Damaged files do not crash it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Database/Local/LocalDatabase.hpp"
#include "Desktop/EmailStore.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"

using namespace desktop;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static bool read_all(filesystem::IFileSystem& fs, const char* path, ByteBuffer* data) {
  UniquePointer<filesystem::IFile> file;
  if (fs.open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok) return false;
  data->clear();
  uint8_t chunk[4096];
  for (uint64_t offset = 0;;) {
    uint64_t got = 0;
    if (file->read(offset, ByteView(chunk, sizeof chunk), &got) != filesystem::Status::Ok) return false;
    if (got == 0) return true;
    data->append(ConstByteView(chunk, got));
    offset += got;
  }
}

static bool write_all(filesystem::IFileSystem& fs, const char* path, ConstByteView data) {
  UniquePointer<filesystem::IFile> file;
  uint64_t put = 0;
  return fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok && file->write(0, data, &put) == filesystem::Status::Ok && put == data.size();
}

int main() {
  TestAllocator a;
  CHECK(StringView(folder_name(MailFolder::Inbox)).equals("Inbox") && StringView(folder_name(MailFolder::Trash)).equals("Trash"));
  {
    filesystem::RamFileSystem files(a);
    uint32_t first = 0, second = 0, draft = 0, trashed = 0;
    {
      EmailStore store(a, &files);
      CHECK(store.persistent() && store.count() == 0 && store.unread_count() == 0);
      first = store.add(MailFolder::Inbox, "alice@example.com", "me@example.com", "", "Meeting tomorrow", "Can we meet at 10?", 600, false);
      second = store.add(MailFolder::Inbox, "bob@example.com", "me@example.com", "carol@example.com", "Invoice", "See the attached details.", 900, false);
      draft = store.add(MailFolder::Drafts, "me@example.com", "dave@example.com", "", "Draft subject", "Not finished yet.", 1200, true);
      trashed = store.add(MailFolder::Junk, "spam@example.com", "me@example.com", "", "Buy now", "Cheap things.", 300, false);
      CHECK(first && second && draft && trashed && first != second && store.count() == 4 && store.count(MailFolder::Inbox) == 2);
      CHECK(store.unread_count() == 2 && store.unread_count(MailFolder::Inbox) == 2 && store.unread_count(MailFolder::Drafts) == 0);
      CHECK(store.add(static_cast<MailFolder>(9), "", "me@example.com", "", "Bad", "x") == 0);
      CHECK(store.count() == 4);

      // The messages of a folder come newest first.
      List<EmailStore::Message> messages(a);
      store.messages(MailFolder::Inbox, &messages);
      CHECK(messages.count() == 2 && messages[0].id == second && messages[1].id == first);
      CHECK(messages[0].subject.view().equals("Invoice") && messages[0].cc.view().equals("carol@example.com") && messages[0].sent_at == 900);
      messages.clear();
      store.messages(MailFolder::Drafts, &messages);
      CHECK(messages.count() == 1 && messages[0].id == draft && messages[0].folder == MailFolder::Drafts);
      EmailStore::Message message(a);
      CHECK(!store.get(999, &message) && store.get(first, &message) && message.folder == MailFolder::Inbox && !message.read);

      // Read and star.
      const uint64_t before = store.version();
      CHECK(store.set_read(first, true) && store.version() > before && store.unread_count() == 1);
      CHECK(store.set_starred(first, true) && store.get(first, &message) && message.starred && message.read);
      CHECK(!store.set_read(999, true) && !store.set_starred(999, true));

      // The draft is changed and sent; it leaves Drafts and goes to Sent, marked read, with the time it was sent.
      CHECK(store.update(draft, "me@example.com", "dave@example.com", "erin@example.com", "Final subject", "Finished."));
      CHECK(store.mark_sent(draft, 1500));
      CHECK(store.get(draft, &message) && message.folder == MailFolder::Sent && message.read && message.sent_at == 1500 &&
            message.subject.view().equals("Final subject") && message.cc.view().equals("erin@example.com"));
      CHECK(store.count(MailFolder::Drafts) == 0 && store.count(MailFolder::Sent) == 1);
      CHECK(!store.update(999, "", "", "", "", "") && !store.mark_sent(999, 0));

      // Folder changes and the task and appointment links.
      CHECK(store.set_folder(trashed, MailFolder::Trash) && store.count(MailFolder::Trash) == 1 && store.count(MailFolder::Junk) == 0);
      CHECK(store.set_task(first, 7) && store.get(first, &message) && message.task_id == 7);
      CHECK(store.set_event(first, 11) && store.get(first, &message) && message.event_id == 11);
      CHECK(!store.set_task(999, 1) && !store.set_event(999, 1));
      CHECK(store.set_folder(trashed, MailFolder::Trash));

      // Search finds words in any field without regard to letter case.
      store.search("INVOICE", &messages);
      CHECK(messages.count() == 1 && messages[0].id == second);
      messages.clear();
      store.search("meet at", &messages);
      CHECK(messages.count() == 1 && messages[0].id == first);
      messages.clear();
      store.search("carol", &messages);
      CHECK(messages.count() == 1 && messages[0].id == second);
      messages.clear();
      store.search("no such words", &messages);
      CHECK(messages.count() == 0);

      // A long field is cut.
      String long_subject(a), long_body(a);
      for (uint32_t i = 0; i < EmailStore::kMaxSubjectBytes + 40; ++i) long_subject.push_back('s');
      for (uint32_t i = 0; i < EmailStore::kMaxBodyBytes + 40; ++i) long_body.push_back('b');
      uint32_t cut = store.add(MailFolder::Archive, "a@b", "c@d", "", long_subject.view(), long_body.view());
      CHECK(cut && store.get(cut, &message) && message.subject.size() == EmailStore::kMaxSubjectBytes && message.body.size() == EmailStore::kMaxBodyBytes);
      CHECK(store.remove(cut) && !store.remove(cut));

      // Emptying Trash deletes every message there and nothing else.
      const uint32_t more = store.add(MailFolder::Trash, "x@y", "me@example.com", "", "Second junk", "x");
      CHECK(more && store.empty_trash() == 2 && store.count(MailFolder::Trash) == 0 && store.count() == 3);
      CHECK(store.empty_trash() == 0);
    }
    {
      // After a restart everything is as it was, and new numbers do not reuse old ones.
      EmailStore store(a, &files);
      CHECK(store.count() == 3 && store.count(MailFolder::Inbox) == 2 && store.count(MailFolder::Sent) == 1 && store.unread_count() == 1);
      EmailStore::Message message(a);
      CHECK(store.get(first, &message) && message.read && message.starred && message.task_id == 7 && message.event_id == 11);
      CHECK(store.get(draft, &message) && message.folder == MailFolder::Sent && message.subject.view().equals("Final subject") && message.sent_at == 1500);
      const uint32_t fresh = store.add(MailFolder::Inbox, "z@y", "me@example.com", "", "New", "x");
      CHECK(fresh > second && store.count() == 4);
    }
    {
      // The database is a file in the application's own folder.
      filesystem::DirectoryEntry entry;
      CHECK(files.stat(filesystem::layout::kEmailDatabase, &entry) == filesystem::Status::Ok && entry.size > 16);
    }
  }
  {
    // Messages read from IMAP are kept once per UID; the account settings are kept, but the password is not written to the disk.
    filesystem::RamFileSystem files(a);
    {
      EmailStore store(a, &files);
      const uint32_t received = store.add_received(MailFolder::Inbox, "alice@example.com", "me@example.com", "", "Server mail", "Body", 600, true, "uid-7");
      CHECK(received != 0 && store.has_remote_id("uid-7") && !store.has_remote_id("uid-8"));
      CHECK(store.add_received(MailFolder::Inbox, "alice@example.com", "me@example.com", "", "Server mail", "Body", 600, true, "uid-7") == 0);
      CHECK(store.count() == 1);
      network::mail::MailAccount account(a);
      account.address.assign("me@example.com");
      account.user.assign("me");
      account.password.assign("secret");
      account.oauth_token.assign("token-123");
      account.smtp_host.assign("smtp.example.com");
      account.smtp_port = 2525;
      account.smtp_security = network::mail::MailSecurity::StartTls;
      account.imap_host.assign("imap.example.com");
      account.imap_port = 1143;
      account.imap_security = network::mail::MailSecurity::Plain;
      account.incoming_protocol = network::mail::MailProtocol::Pop3;
      CHECK(store.set_account(account));
      network::mail::MailAccount kept(a);
      CHECK(store.account(&kept) && kept.smtp_host.view().equals("smtp.example.com") && kept.password.view().equals("secret") &&
            kept.oauth_token.view().equals("token-123") && kept.incoming_protocol == network::mail::MailProtocol::Pop3);
    }
    {
      EmailStore store(a, &files);
      CHECK(store.count() == 1 && store.has_remote_id("uid-7"));
      EmailStore::Message message(a);
      CHECK(store.get(1, &message) && message.remote_id.view().equals("uid-7") && message.read);
      network::mail::MailAccount kept(a);
      CHECK(store.account(&kept) && kept.address.view().equals("me@example.com") && kept.user.view().equals("me") && kept.smtp_host.view().equals("smtp.example.com") &&
            kept.smtp_port == 2525 && kept.smtp_security == network::mail::MailSecurity::StartTls && kept.imap_host.view().equals("imap.example.com") &&
            kept.imap_port == 1143 && kept.imap_security == network::mail::MailSecurity::Plain && kept.password.empty() && kept.oauth_token.empty() &&
            kept.incoming_protocol == network::mail::MailProtocol::Pop3);
    }
  }
  {
    // Without a file system the messages live in memory only.
    EmailStore store(a, nullptr);
    CHECK(!store.persistent());
    CHECK(store.add(MailFolder::Inbox, "a@b", "c@d", "", "In memory", "Body") != 0 && store.count() == 1);
  }
  {
    // A damaged file is set aside and the messages start empty; truncated files or flipped bits never crash the store.
    filesystem::RamFileSystem files(a);
    files.create_directory("/AppStore");
    files.create_directory("/AppStore/Email");
    {
      EmailStore store(a, &files);
      store.add(MailFolder::Inbox, "a@b", "c@d", "", "Kept", "Body");
      store.add(MailFolder::Sent, "me@example.com", "e@f", "", "Reply", "Body");
    }
    ByteBuffer data(a);
    CHECK(read_all(files, filesystem::layout::kEmailDatabase, &data) && data.size() > 16);
    const uint64_t cuts[] = {3, data.size() / 2, data.size() - 1};
    for (uint64_t cut : cuts) {
      ByteBuffer copy(a);
      copy.append(data.view().first(cut));
      write_all(files, filesystem::layout::kEmailDatabase, copy.view());
      EmailStore store(a, &files);
      CHECK(store.count() <= 2);
      CHECK(store.add(MailFolder::Inbox, "b@c", "d@e", "", "Works after damage", "Body") != 0);
    }
    for (uint64_t bit = 0; bit < 64; ++bit) {
      ByteBuffer copy(a);
      copy.append(data.view());
      copy.writable_view()[(bit * 7) % copy.size()] ^= static_cast<uint8_t>(1u << (bit % 8));
      write_all(files, filesystem::layout::kEmailDatabase, copy.view());
      EmailStore store(a, &files);
      CHECK(store.count() <= 3);
    }
  }
  CHECK(a.live == 0);
  if (g_failed) {
    printf("EmailStoreTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("EmailStoreTest: all passed\n");
  return 0;
}
