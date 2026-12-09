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

// Host-side tests for the SFTP and FTPS clients: the SSH data types, trust on first use, the parsing of FTP listings and replies, the status
// mappings, and how the filesystems treat paths and unreachable servers. Against servers: tests/sftp_live.sh and tests/ftps_live.sh.
#include <initializer_list>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Network/Ftp/FtpFileSystem.hpp"
#include "Network/HostPort.hpp"
#include "Network/HostTrust.hpp"
#include "Network/Sftp/SftpFileSystem.hpp"
#include "Network/Ssh/SshWire.hpp"

using namespace network;
using filesystem::DirectoryEntry;
using filesystem::NodeType;
using filesystem::Status;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static TestAllocator g_test_allocator;
static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct FixedRandom final : crypto::IRandom {
  bool fill(ByteView out) override { for (uint8_t& b : out) b = 7; return true; }
};

static void test_ssh_wire() {
  TestAllocator a;
  {
    ByteBuffer b(a);
    SshWriter w(&b);
    w.u8(94);
    w.u32(0x01020304);
    w.u64(0x1112131415161718ull);
    w.boolean(true);
    w.string("abcde");
    w.mpint(ConstByteView());                                                    // zero: no bytes
    const uint8_t high[] = {0x00, 0x00, 0x80, 0x01};
    w.mpint(ConstByteView(high, 4));                                             // leading zeros dropped, one put back for the top bit
    const uint8_t low[] = {0x7F, 0xFF};
    w.mpint(ConstByteView(low, 2));
    CHECK(w.ok());
    static const uint8_t expect[] = {94, 1, 2, 3, 4, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 1, 0, 0, 0, 5, 'a', 'b', 'c', 'd', 'e', 0, 0, 0, 0,
                                     0, 0, 0, 3, 0, 0x80, 0x01, 0, 0, 0, 2, 0x7F, 0xFF};
    CHECK(b.size() == sizeof expect && memcmp(b.view().data(), expect, sizeof expect) == 0);
    SshReader r(b.view());
    CHECK(r.u8() == 94 && r.u32() == 0x01020304 && r.u64() == 0x1112131415161718ull && r.boolean());
    CHECK(r.text().equals("abcde"));
    CHECK(r.mpint().empty());
    const ConstByteView m = r.mpint();
    CHECK(m.size() == 2 && m[0] == 0x80 && m[1] == 0x01);
    CHECK(r.mpint().size() == 2 && r.ok() && r.remaining() == 0);
    r.u8();
    CHECK(!r.ok());
  }
  {   // lying lengths and negative numbers are errors
    static const uint8_t lie[] = {0, 0, 0, 100, 1, 2};
    SshReader r((ConstByteView(lie, sizeof lie)));
    r.string();
    CHECK(!r.ok());
    static const uint8_t negative[] = {0, 0, 0, 1, 0x80};
    SshReader n((ConstByteView(negative, sizeof negative)));
    n.mpint();
    CHECK(!n.ok());
    static const uint8_t big[] = {0, 0, 0, 9, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    SshReader l((ConstByteView(big, sizeof big)));
    l.string(8);
    CHECK(!l.ok());
  }
  CHECK(ssh_list_has("a,b,c", "a") && ssh_list_has("a,b,c", "c") && ssh_list_has("a,bb,c", "bb") && !ssh_list_has("a,bb,c", "b") && !ssh_list_has("", "a") && !ssh_list_has("abc", "ab"));
  CHECK(a.live == 0);
}

static void test_host_trust() {
  TestAllocator a;
  {
    HostTrust trust(a);
    uint8_t one[32], two[32];
    memset(one, 1, 32);
    memset(two, 2, 32);
    CHECK(trust.check("sftp:host:22", one) == HostTrust::Result::New);
    CHECK(trust.check("sftp:host:22", one) == HostTrust::Result::Match);
    CHECK(trust.check("sftp:host:22", two) == HostTrust::Result::Changed);
    CHECK(trust.check("sftp:host:22", one) == HostTrust::Result::Match);   // (a change is not trusted)
    CHECK(trust.check("sftp:other:22", two) == HostTrust::Result::New);
    trust.forget("sftp:host:22");
    CHECK(trust.check("sftp:host:22", two) == HostTrust::Result::New);
  }
  {   // a changed identity waits to be confirmed
    HostTrust trust(a);
    uint8_t one[32], two[32], three[32], got[32];
    memset(one, 1, 32);
    memset(two, 2, 32);
    memset(three, 3, 32);
    three[31] = 2;   // (differs from `two` in every byte but the last)
    bool changed = false;
    CHECK(trust.version() == 0 && !trust.known("k", nullptr) && !trust.pending("k", got, &changed) && !trust.confirm("k"));
    CHECK(trust.check("k", one) == HostTrust::Result::New && trust.version() == 1);
    CHECK(trust.known("k", nullptr) && trust.known("k", got) && memcmp(got, one, 32) == 0);
    CHECK(!trust.pending("k", got, &changed) && !trust.confirm("k") && trust.version() == 1);
    CHECK(trust.check("k", two) == HostTrust::Result::Changed && trust.version() == 1);
    CHECK(trust.pending("k", got, &changed) && changed && memcmp(got, two, 32) == 0);
    CHECK(trust.known("k", got) && memcmp(got, one, 32) == 0);                      // (still the old one)
    CHECK(trust.check("k", three) == HostTrust::Result::Changed);                   // the last one offered is the pending one
    CHECK(trust.pending("k", got, &changed) && changed && memcmp(got, three, 32) == 0);
    CHECK(trust.confirm("k") && trust.version() == 2);
    CHECK(!trust.pending("k", got, &changed) && !trust.confirm("k"));
    CHECK(trust.known("k", got) && memcmp(got, three, 32) == 0);
    CHECK(trust.check("k", three) == HostTrust::Result::Match && trust.check("k", one) == HostTrust::Result::Changed && trust.check("k", two) == HostTrust::Result::Changed);
    // The trusted one showing again ends the question about the other.
    CHECK(trust.pending("k", got, &changed) && trust.check("k", three) == HostTrust::Result::Match && !trust.pending("k", got, &changed) && !trust.confirm("k"));
    CHECK(trust.version() == 2);
    trust.forget("k");
    CHECK(trust.version() == 3 && !trust.known("k", nullptr) && !trust.pending("k", got, &changed));
    trust.forget("k");
    trust.forget("never");
    CHECK(trust.version() == 3);
  }
  {   // a key marked to ask first
    HostTrust trust(a);
    uint8_t one[32], two[32], got[32];
    memset(one, 1, 32);
    memset(two, 2, 32);
    bool changed = true;
    CHECK(trust.ask_first("k") && trust.version() == 0 && !trust.known("k", nullptr) && !trust.pending("k", got, &changed) && !trust.confirm("k"));
    CHECK(trust.check("k", one) == HostTrust::Result::Unconfirmed && trust.check("k", one) == HostTrust::Result::Unconfirmed);
    CHECK(trust.version() == 0 && !trust.known("k", nullptr));
    CHECK(trust.pending("k", got, &changed) && !changed && memcmp(got, one, 32) == 0);
    CHECK(trust.check("k", two) == HostTrust::Result::Unconfirmed && trust.pending("k", got, &changed) && !changed && memcmp(got, two, 32) == 0);
    CHECK(trust.check("other", one) == HostTrust::Result::New && trust.version() == 1);   // (keys nobody marked are trusted at once)
    CHECK(trust.confirm("k") && trust.version() == 2 && trust.known("k", got) && memcmp(got, two, 32) == 0);
    CHECK(trust.check("k", two) == HostTrust::Result::Match && trust.check("k", one) == HostTrust::Result::Changed);
    CHECK(trust.pending("k", got, &changed) && changed && memcmp(got, one, 32) == 0);
    CHECK(trust.ask_first("k") && trust.known("k", got) && memcmp(got, two, 32) == 0 && trust.check("k", two) == HostTrust::Result::Match);   // (a trusted one is kept)
    // forget() takes the mark too: the next identity is a first one, trusted as it comes.
    trust.forget("k");
    CHECK(trust.version() == 3 && !trust.known("k", nullptr) && !trust.pending("k", got, &changed));
    CHECK(trust.check("k", one) == HostTrust::Result::New && trust.version() == 4);
    // Forgetting a key that was only marked, or only has a pending identity, changes nothing that is saved.
    CHECK(trust.ask_first("m") && trust.check("m", one) == HostTrust::Result::Unconfirmed);
    trust.forget("m");
    CHECK(trust.version() == 4 && !trust.pending("m", got, &changed) && trust.check("m", one) == HostTrust::Result::New && trust.version() == 5);
  }
  {   // saving and loading
    HostTrust trust(a);
    uint8_t one[32], two[32], got[32];
    memset(one, 1, 32);
    memset(two, 2, 32);
    bool changed = false;
    CHECK(trust.restore("a", one) && trust.version() == 1 && trust.known("a", got) && memcmp(got, one, 32) == 0);
    CHECK(trust.restore("a", one) && trust.version() == 1);                          // (the same again: nothing new to save)
    CHECK(trust.check("a", one) == HostTrust::Result::Match && trust.check("a", two) == HostTrust::Result::Changed);
    CHECK(trust.restore("a", two) && trust.version() == 2 && !trust.pending("a", got, &changed) && trust.check("a", two) == HostTrust::Result::Match);
    CHECK(trust.ask_first("b") && trust.check("b", one) == HostTrust::Result::Unconfirmed);
    CHECK(trust.restore("b", two) && trust.version() == 3 && !trust.pending("b", got, &changed));   // a marked key takes a loaded identity
    CHECK(trust.check("b", two) == HostTrust::Result::Match && trust.check("b", one) == HostTrust::Result::Changed);
    CHECK(trust.ask_first("c") && trust.check("c", one) == HostTrust::Result::Unconfirmed);   // (pending only: not one of the trusted)
    int seen = 0, right = 0;
    trust.for_each_trusted([&](StringView key, const uint8_t* fingerprint) {
      ++seen;
      right += (key.equals("a") || key.equals("b")) && memcmp(fingerprint, two, 32) == 0;
    });
    CHECK(seen == 2 && right == 2);
    // What one object saved, another loads.
    HostTrust copy(a);
    bool loaded = true;
    trust.for_each_trusted([&](StringView key, const uint8_t* fingerprint) { loaded = copy.restore(key, fingerprint) && loaded; });
    CHECK(loaded && copy.version() == 2 && copy.check("a", two) == HostTrust::Result::Match && copy.check("b", one) == HostTrust::Result::Changed &&
          copy.check("c", one) == HostTrust::Result::New);
  }
  CHECK(a.live == 0);
  StringView name;
  uint16_t port = 0;
  split_host_port("example.org", 22, &name, &port);
  CHECK(name.equals("example.org") && port == 22);
  split_host_port("example.org:2222", 22, &name, &port);
  CHECK(name.equals("example.org") && port == 2222);
  split_host_port("example.org:0", 22, &name, &port);
  CHECK(name.equals("example.org:0") && port == 22);
  split_host_port("example.org:70000", 22, &name, &port);
  CHECK(port == 22);
  split_host_port("10.0.0.1:21", 22, &name, &port);
  CHECK(name.equals("10.0.0.1") && port == 21);
}

static uint64_t g_now = 0;
static uint64_t fixed_clock(void*) { return g_now; }
static constexpr uint64_t at(int64_t year, int64_t month, int64_t day, uint64_t hour = 0, uint64_t minute = 0, uint64_t second = 0) {
  return static_cast<uint64_t>(filesystem::days_from_civil(year, month, day)) * 86400 + hour * 3600 + minute * 60 + second;
}
static uint64_t list_time(const char* line) {
  DirectoryEntry e;
  return FtpFileSystem::parse_list_line(line, &e) ? e.modified : ~0ull;
}
static uint64_t mlsx_time(const char* line) {
  DirectoryEntry e;
  return FtpFileSystem::parse_mlsx_line(line, &e) ? e.modified : ~0ull;
}

// The modification times in listings.
static void test_ftp_times() {
  static_assert(at(1970, 1, 1) == 0 && at(2020, 1, 1) == 1577836800ull);
  DirectoryEntry e;
  // MLSD / MLST: the "modify" fact, UTC.
  CHECK(mlsx_time("type=file;size=1;modify=20240102123456; a") == at(2024, 1, 2, 12, 34, 56));
  CHECK(mlsx_time("type=file;size=1;Modify=20240102123456.789; a") == at(2024, 1, 2, 12, 34, 56));
  CHECK(mlsx_time("modify=19700101000000;type=dir; a") == 0 && mlsx_time("type=dir;modify=20240229235959; a") == at(2024, 2, 29, 23, 59, 59));
  CHECK(mlsx_time("type=file;modify=20161231235960; a") == at(2016, 12, 31, 23, 59, 59));   // (a leap second)
  CHECK(mlsx_time("type=file; a") == 0 && mlsx_time("type=file;modify=; a") == 0 && mlsx_time("type=file;modify; a") == 0);
  for (const char* bad : {"2024010212345", "202401021234567", "20240102123456.", "20240102123456.x", "20240102123456x", "2024010212345x", "20241301000000", "20240230000000",
                          "20230229000000", "20240100000000", "20240101240000", "20240101006000", "20240101000061", "19691231235959", "00000000000000", "-0240102123456",
                          "99999999999999999999999999", "yesterday"}) {
    String line(g_test_allocator);
    line.assign("type=file;size=3;modify=");
    line.append(bad);
    line.append("; name");
    CHECK(FtpFileSystem::parse_mlsx_line(line.view(), &e) && e.modified == 0 && e.size == 3 && e.name.view().equals("name"));   // (the entry is there, without a time)
    uint64_t seconds = 0;
    CHECK(!FtpFileSystem::parse_time_value(bad, &seconds));
  }
  uint64_t seconds = 1;
  CHECK(!FtpFileSystem::parse_time_value("", &seconds) && FtpFileSystem::parse_time_value("99991231235959", &seconds) && seconds == 253402300799ull);
  {
    String out(g_test_allocator);
    CHECK(FtpFileSystem::append_time_value(&out, 0) && out.view().equals("19700101000000"));
    out.assign("MFMT ");
    CHECK(FtpFileSystem::append_time_value(&out, at(2024, 2, 29, 23, 5, 9)) && out.view().equals("MFMT 20240229230509"));
    out.clear();
    CHECK(FtpFileSystem::append_time_value(&out, 253402300799ull) && out.view().equals("99991231235959"));
    CHECK(!FtpFileSystem::append_time_value(&out, 253402300800ull) && !FtpFileSystem::append_time_value(&out, ~0ull) && out.view().equals("99991231235959"));
    for (uint64_t t : {uint64_t{1}, uint64_t{951782400}, uint64_t{1709251199}, uint64_t{4102444800}}) {
      out.clear();
      CHECK(FtpFileSystem::append_time_value(&out, t) && FtpFileSystem::parse_time_value(out.view(), &seconds) && seconds == t);
    }
  }

  // LIST, Unix style, with a year: midnight of that day.
  CHECK(list_time("drwxr-xr-x   2 root     root         4096 Jan  1  2020 sub") == at(2020, 1, 1));
  CHECK(list_time("-rw-r--r--   1 owner       777 dec 31 1999 nogroup.txt") == at(1999, 12, 31));
  CHECK(list_time("-rw-r--r-- 1 o g 1 Feb 29 2024 a") == at(2024, 2, 29) && list_time("-rw-r--r-- 1 o g 1 Feb 29 2023 a") == 0);
  for (const char* bad : {"-rw-r--r-- 1 o g 1 Foo 02 2020 a", "-rw-r--r-- 1 o g 1 Janu 02 2020 a", "-rw-r--r-- 1 o g 1 Jan 32 2020 a", "-rw-r--r-- 1 o g 1 Jan 0 2020 a",
                          "-rw-r--r-- 1 o g 1 Jan 2 1969 a", "-rw-r--r-- 1 o g 1 Jan 2 20200 a", "-rw-r--r-- 1 o g 1 Jan 2 202 a", "-rw-r--r-- 1 o g 1 Jan x 2020 a",
                          "-rw-r--r-- 1 o g 1 Apr 31 2020 a", "-rw-r--r-- 1 o g 1 Jan 123 2020 a", "-rw-r--r-- 1 o g 1 2020-01-02 12:34 x a"}) {
    CHECK(FtpFileSystem::parse_list_line(bad, &e) && e.modified == 0 && e.size == 1);
  }
  // Without a year, and no clock to tell it by: unknown.
  filesystem::set_unix_clock(nullptr, nullptr);
  CHECK(list_time("-rw-r--r--   1 ftp      ftp          1234 Jan 02 12:34 report final.txt") == 0);
  // With a clock: the latest such date that is not in the future (a day is allowed for servers that list local time).
  filesystem::set_unix_clock(fixed_clock, nullptr);
  g_now = at(2024, 3, 15, 12, 0);
  CHECK(list_time("-rw-r--r--   1 ftp      ftp          1234 Jan 02 12:34 report final.txt") == at(2024, 1, 2, 12, 34));
  CHECK(list_time("-rw-r--r-- 1 owner 777 Mar 15 12:00 nogroup") == at(2024, 3, 15, 12, 0) && list_time("-rw-r--r-- 1 o g 1 Mar 15 9:05 a") == at(2024, 3, 15, 9, 5));
  CHECK(list_time("-rw-r--r-- 1 o g 1 Dec 25 08:00 a") == at(2023, 12, 25, 8, 0) && list_time("-rw-r--r-- 1 o g 1 Mar 16 12:00 a") == at(2024, 3, 16, 12, 0));
  CHECK(list_time("-rw-r--r-- 1 o g 1 Mar 16 12:01 a") == at(2023, 3, 16, 12, 1) && list_time("-rw-r--r-- 1 o g 1 Feb 29 10:00 a") == at(2024, 2, 29, 10, 0));
  g_now = at(2023, 6, 1);
  CHECK(list_time("-rw-r--r-- 1 o g 1 Feb 29 10:00 a") == at(2020, 2, 29, 10, 0) && list_time("lrwxrwxrwx 1 o g 9 Jun 01 00:00 link -> target") == at(2023, 6, 1));
  g_now = at(2024, 12, 31, 23, 30);   // (the allowance reaches into the next year)
  CHECK(list_time("-rw-r--r-- 1 o g 1 Jan 01 10:00 a") == at(2025, 1, 1, 10, 0) && list_time("-rw-r--r-- 1 o g 1 Jan 02 10:00 a") == at(2024, 1, 2, 10, 0));
  g_now = at(1970, 1, 1, 0, 0, 5);    // (a clock that was never set right: nothing before 1970)
  CHECK(list_time("-rw-r--r-- 1 o g 1 Jun 01 10:00 a") == 0 && list_time("-rw-r--r-- 1 o g 1 Jan 01 00:00 a") == 0);
  g_now = at(2024, 3, 15, 12, 0);
  for (const char* bad : {"-rw-r--r-- 1 o g 1 Jan 02 24:00 a", "-rw-r--r-- 1 o g 1 Jan 02 12:60 a", "-rw-r--r-- 1 o g 1 Jan 02 12: a", "-rw-r--r-- 1 o g 1 Jan 02 :30 a",
                          "-rw-r--r-- 1 o g 1 Jan 02 12:345 a", "-rw-r--r-- 1 o g 1 Jan 02 1:2:3 a", "-rw-r--r-- 1 o g 1 Jan 02 123:00 a", "-rw-r--r-- 1 o g 1 Feb 30 12:00 a",
                          "-rw-r--r-- 1 o g 1 Xyz 02 12:00 a", "-rw-r--r-- 1 o g 1 Jan 02 ab:cd a"}) {
    CHECK(FtpFileSystem::parse_list_line(bad, &e) && e.modified == 0 && e.size == 1);
  }
  // LIST, Windows style: month-day-year, a 12 hour clock (or a 24 hour one), two digits of the year or four.
  CHECK(list_time("10-02-24  09:15AM       <DIR>          Documents") == at(2024, 10, 2, 9, 15));
  CHECK(list_time("10-02-24  09:15PM              123456 my file.bin") == at(2024, 10, 2, 21, 15));
  CHECK(list_time("01-31-99  12:05AM  1 a") == at(1999, 1, 31, 0, 5) && list_time("01-31-70  12:05pm  1 a") == at(1970, 1, 31, 12, 5));
  CHECK(list_time("02-29-2024  21:15  1 a") == at(2024, 2, 29, 21, 15) && list_time("12-31-69  11:59PM  1 a") == at(2069, 12, 31, 23, 59));
  for (const char* bad : {"13-02-24  09:15AM  1 a", "10-32-24  09:15AM  1 a", "10-02-24  13:15AM  1 a", "10-02-24  00:15PM  1 a", "10-02-24  09:60AM  1 a", "10-02-24  0915AM  1 a",
                          "10-02-24  09:15XM  1 a", "10-02-24  M  1 a", "10-02-24  AM  1 a", "10-02-124  09:15AM  1 a", "10-02x24  09:15AM  1 a",
                          "10-0x-24  09:15AM  1 a", "02-29-23  09:15AM  1 a", "10-02-24  24:00  1 a", "10-02-1969  10:00  1 a"}) {
    CHECK(FtpFileSystem::parse_list_line(bad, &e) && e.modified == 0 && e.size == 1 && e.name.view().equals("a"));
  }
  // Lines cut short at every length, and with every bit flipped in turn: never a read outside the line, and a time only from a date that exists.
  for (const char* sample : {"-rw-r--r--   1 ftp      ftp          1234 Jan 02 12:34 report final.txt", "drwxr-xr-x   2 root     root         4096 Feb 29  2024 sub",
                             "10-02-24  09:15AM       <DIR>          Documents", "02-29-2024  11:59PM              123456 my file.bin",
                             "type=file;size=1234;modify=20240102123456.123;perm=adfrw; some name.txt"}) {
    const size_t length = strlen(sample);
    for (size_t cut = 0; cut <= length; ++cut) {
      char* copy = static_cast<char*>(malloc(cut ? cut : 1));   // (exactly as long as the line: the sanitizer sees a read past it)
      memcpy(copy, sample, cut);
      FtpFileSystem::parse_list_line(StringView(copy, cut), &e);
      FtpFileSystem::parse_mlsx_line(StringView(copy, cut), &e);
      uint64_t t = 0;
      FtpFileSystem::parse_time_value(StringView(copy, cut), &t);
      free(copy);
    }
    char* copy = static_cast<char*>(malloc(length));
    for (size_t bit = 0; bit < length * 8; ++bit) {
      memcpy(copy, sample, length);
      copy[bit / 8] = static_cast<char>(copy[bit / 8] ^ (1 << (bit % 8)));
      for (int which = 0; which < 2; ++which) {
        const bool parsed = which ? FtpFileSystem::parse_mlsx_line(StringView(copy, length), &e) : FtpFileSystem::parse_list_line(StringView(copy, length), &e);
        if (!parsed || e.modified == 0) continue;
        const filesystem::CivilTime c = filesystem::civil_from_unix(e.modified);
        CHECK(c.year >= 1970 && c.year <= 9999 && at(c.year, c.month, c.day, c.hour, c.minute, c.second) == e.modified);
      }
    }
    free(copy);
  }
  filesystem::set_unix_clock(nullptr, nullptr);
}

static void test_ftp_parsing() {
  filesystem::set_unix_clock(nullptr, nullptr);
  DirectoryEntry e;
  CHECK(FtpFileSystem::parse_list_line("-rw-r--r--   1 ftp      ftp          1234 Jan 02 12:34 report final.txt", &e) && e.name.view().equals("report final.txt") &&
        e.type == NodeType::File && e.size == 1234 && !e.read_only);
  CHECK(FtpFileSystem::parse_list_line("drwxr-xr-x   2 root     root         4096 Jan  1  2020 sub", &e) && e.name.view().equals("sub") && e.type == NodeType::Directory && e.size == 0);
  CHECK(FtpFileSystem::parse_list_line("-r--r--r--   1 ftp      ftp             5 Mar 03 03:03 locked", &e) && e.read_only);
  CHECK(FtpFileSystem::parse_list_line("lrwxrwxrwx   1 ftp      ftp             9 Jan 01 00:00 link -> target", &e) && e.name.view().equals("link") && e.type == NodeType::File);
  CHECK(FtpFileSystem::parse_list_line("-rw-r--r--   1 owner       777 Jan 02 12:34 nogroup.txt", &e) && e.name.view().equals("nogroup.txt") && e.size == 777);   // (no group column)
  CHECK(FtpFileSystem::parse_list_line("10-02-24  09:15AM       <DIR>          Documents", &e) && e.name.view().equals("Documents") && e.type == NodeType::Directory);
  CHECK(FtpFileSystem::parse_list_line("10-02-24  09:15AM              123456 my file.bin", &e) && e.name.view().equals("my file.bin") && e.size == 123456);
  CHECK(!FtpFileSystem::parse_list_line("total 12", &e));
  CHECK(!FtpFileSystem::parse_list_line("drwxr-xr-x   2 root     root         4096 Jan  1  2020 .", &e));
  CHECK(!FtpFileSystem::parse_list_line("drwxr-xr-x   2 root     root         4096 Jan  1  2020 ..", &e));
  CHECK(!FtpFileSystem::parse_list_line("", &e));

  CHECK(FtpFileSystem::parse_mlsx_line("type=file;size=1234;modify=20240102123456;perm=adfrw; some name.txt", &e) && e.name.view().equals("some name.txt") &&
        e.type == NodeType::File && e.size == 1234 && !e.read_only && e.modified == 1704198896ull);
  CHECK(FtpFileSystem::parse_mlsx_line("Type=DIR;Size=4096;perm=flcdmpe; folder", &e) && e.type == NodeType::Directory && e.size == 0 && e.name.view().equals("folder"));
  CHECK(FtpFileSystem::parse_mlsx_line("type=file;size=5;perm=r; locked", &e) && e.read_only);
  CHECK(!FtpFileSystem::parse_mlsx_line("type=cdir;perm=el; .", &e));
  CHECK(!FtpFileSystem::parse_mlsx_line("type=pdir;perm=el; ..", &e));
  CHECK(!FtpFileSystem::parse_mlsx_line("size=5; no-type", &e));
  CHECK(!FtpFileSystem::parse_mlsx_line("type=file;size=5;", &e));

  test_ftp_times();

  uint16_t port = 0;
  CHECK(FtpFileSystem::parse_passive_reply(229, "Entering Extended Passive Mode (|||6446|)", &port) && port == 6446);
  CHECK(FtpFileSystem::parse_passive_reply(229, "(!!!2121!)", &port) && port == 2121);
  CHECK(!FtpFileSystem::parse_passive_reply(229, "(|||0|)", &port) && !FtpFileSystem::parse_passive_reply(229, "(|||70000|)", &port) && !FtpFileSystem::parse_passive_reply(229, "(|||x|)", &port));
  CHECK(FtpFileSystem::parse_passive_reply(227, "Entering Passive Mode (192,168,1,2,19,137)", &port) && port == 19 * 256 + 137);
  CHECK(!FtpFileSystem::parse_passive_reply(227, "Entering Passive Mode (192,168,1,2,19)", &port) && !FtpFileSystem::parse_passive_reply(227, "(1,2,3,4,5,300)", &port));
  CHECK(!FtpFileSystem::parse_passive_reply(227, "no brackets", &port));

  CHECK(FtpFileSystem::map_reply(550) == Status::NotFound && FtpFileSystem::map_reply(530) == Status::LoginRequired && FtpFileSystem::map_reply(421) == Status::Network &&
        FtpFileSystem::map_reply(552) == Status::NoSpace && FtpFileSystem::map_reply(553) == Status::AccessDenied && FtpFileSystem::map_reply(502) == Status::Unsupported &&
        FtpFileSystem::map_reply(450) == Status::Busy && FtpFileSystem::map_reply(999) == Status::IoError);
}

// The ATTRS structure of SFTP version 3: flags, then size, owner and group, permissions, the two times and extensions as the flags say.
static void test_sftp_attributes() {
  TestAllocator a;
  {
    ByteBuffer b(a);
    SshWriter w(&b);
    w.u32(1 | 2 | 4 | 8 | 0x80000000u);
    w.u64(123456789012ull);
    w.u32(1000);
    w.u32(100);
    w.u32(0100644);
    w.u32(1700000001u);   // accessed
    w.u32(1700000000u);   // modified
    w.u32(1);
    w.string("name@example");
    w.string("value");
    w.u32(0xAABBCCDDu);   // (what follows the structure)
    CHECK(w.ok());
    SshReader r(b.view());
    SftpFileSystem::Attributes at;
    CHECK(SftpFileSystem::read_attributes(r, &at) && at.has_size() && at.size == 123456789012ull && at.has_permissions() && at.permissions == 0100644 && at.has_times() &&
          at.accessed == 1700000001u && at.modified == 1700000000u && !at.directory() && !at.link() && !at.read_only());
    CHECK(r.u32() == 0xAABBCCDDu && r.ok() && r.remaining() == 0);
    DirectoryEntry e;
    e.name.assign("kept");
    at.fill(&e);
    CHECK(e.type == NodeType::File && e.size == 123456789012ull && !e.read_only && e.modified == 1700000000ull && e.name.view().equals("kept"));
    // Cut short anywhere inside the structure: refused. (The whole structure is all but the last four bytes.)
    const uint64_t whole = b.size() - 4;
    for (uint64_t cut = 0; cut < whole; ++cut) {
      uint8_t* copy = static_cast<uint8_t*>(malloc(cut ? cut : 1));
      memcpy(copy, b.view().data(), cut);
      SshReader t(ConstByteView(copy, cut));
      SftpFileSystem::Attributes x;
      CHECK(!SftpFileSystem::read_attributes(t, &x));
      free(copy);
    }
    // Any bit flipped: read without stepping outside, whatever it then says.
    uint8_t* copy = static_cast<uint8_t*>(malloc(whole));
    for (uint64_t bit = 0; bit < whole * 8; ++bit) {
      memcpy(copy, b.view().data(), whole);
      copy[bit / 8] = static_cast<uint8_t>(copy[bit / 8] ^ (1u << (bit % 8)));
      SshReader t(ConstByteView(copy, whole));
      SftpFileSystem::Attributes x;
      DirectoryEntry d;
      if (SftpFileSystem::read_attributes(t, &x)) x.fill(&d);
    }
    free(copy);
  }
  {   // a folder with times only after the permissions; a read-only file without times; nothing at all
    ByteBuffer b(a);
    SshWriter w(&b);
    w.u32(4 | 8);
    w.u32(040755);
    w.u32(5);
    w.u32(0xFFFFFFFFu);   // (the year 2106: the times are unsigned)
    w.u32(1 | 4);
    w.u64(9);
    w.u32(0100444);
    w.u32(0);
    w.u32(8);
    w.u32(7);
    SshReader r(b.view());
    SftpFileSystem::Attributes at;
    DirectoryEntry e;
    CHECK(SftpFileSystem::read_attributes(r, &at) && at.directory() && !at.has_size() && at.modified == 0xFFFFFFFFu);
    at.fill(&e);
    CHECK(e.type == NodeType::Directory && e.size == 0 && e.modified == 0xFFFFFFFFull);
    at = SftpFileSystem::Attributes();
    CHECK(SftpFileSystem::read_attributes(r, &at) && !at.has_times() && at.read_only() && at.size == 9);
    e.modified = 77;
    at.fill(&e);
    CHECK(e.type == NodeType::File && e.size == 9 && e.read_only && e.modified == 0);
    at = SftpFileSystem::Attributes();
    CHECK(SftpFileSystem::read_attributes(r, &at) && at.flags == 0 && !at.has_times() && !at.has_permissions() && !at.read_only());
    at = SftpFileSystem::Attributes();
    CHECK(!SftpFileSystem::read_attributes(r, &at));   // times promised, one given
  }
  CHECK(a.live == 0);
}

static void test_sftp_status() {
  CHECK(SftpFileSystem::map_status(0) == Status::Ok && SftpFileSystem::map_status(1) == Status::EndOfDirectory && SftpFileSystem::map_status(2) == Status::NotFound &&
        SftpFileSystem::map_status(3) == Status::AccessDenied && SftpFileSystem::map_status(4) == Status::IoError && SftpFileSystem::map_status(5) == Status::InvalidArgument &&
        SftpFileSystem::map_status(7) == Status::Network && SftpFileSystem::map_status(8) == Status::Unsupported && SftpFileSystem::map_status(99) == Status::IoError);
}

// A network where no server can be reached.
struct DeadNetwork final : IServerNetwork {
  int attempts = 0;
  Status connect(StringView, uint16_t, uint32_t, SharedPointer<ITcpSocket>*, INetworkStack**) override {
    ++attempts;
    return Status::Network;
  }
};

template <class Fs>
static void check_unreachable(Fs& fs, DeadNetwork& net, TestAllocator& a) {
  fs.set_credentials("10.1.2.3", "alice", "secret");
  UniquePointer<filesystem::IDirectory> dir;
  CHECK(fs.open_directory("/", &dir) == Status::Ok && dir);
  DirectoryEntry e;
  CHECK(dir->next(&e) == Status::Ok && e.name.view().equals("10.1.2.3") && e.type == NodeType::Directory);   // (the server given a login)
  CHECK(dir->next(&e) == Status::EndOfDirectory);
  dir = UniquePointer<filesystem::IDirectory>();
  CHECK(fs.stat("/", &e) == Status::Ok && e.type == NodeType::Directory);
  CHECK(fs.open_directory("/10.1.2.3", &dir) == Status::Network && net.attempts >= 1);
  CHECK(fs.stat("/10.1.2.3/a/b", &e) == Status::Network);
  UniquePointer<filesystem::IFile> file;
  CHECK(fs.open_file("/10.1.2.3/a", filesystem::OpenMode::Read, &file) == Status::Network);
  CHECK(fs.create_directory("/10.1.2.3/new") == Status::Network);
  CHECK(fs.remove("/10.1.2.3/new") == Status::Network);
  CHECK(fs.rename("/10.1.2.3/a", "/10.1.2.3/b") == Status::Network);
  CHECK(fs.open_directory("/server/../x", &dir) != Status::Ok);
  CHECK(fs.open_directory("/10.1.2.3", &dir) == Status::Network);   // (the login does not change the unreachable)
  filesystem::MetadataChange change;
  CHECK(fs.set_metadata("/10.1.2.3/a", change) == Status::Ok);        // (nothing asked for)
  change.set_modified = true;
  change.modified = 1700000000;
  CHECK(fs.set_metadata("/10.1.2.3/a", change) == Status::Network);
  CHECK(fs.set_metadata("/", change) == Status::Unsupported && fs.set_metadata("/10.1.2.3/../a", change) == Status::InvalidPath);
  fs.forget("10.1.2.3");
  fs.forget("never-seen");
  (void)a;
}

static void test_filesystems_without_servers() {
  TestAllocator a;
  {
    DeadNetwork net;
    FixedRandom random;
    HostTrust trust(a);
    SftpFileSystem sftp(net, a, random, trust);
    check_unreachable(sftp, net, a);
    // Without a login the answer is "login required" before any connection is tried.
    DeadNetwork net2;
    SftpFileSystem sftp2(net2, a, random, trust);
    UniquePointer<filesystem::IDirectory> dir;
    CHECK(sftp2.open_directory("/10.1.2.3/", &dir) == Status::Network || sftp2.open_directory("/10.1.2.3/", &dir) == Status::LoginRequired);
    CHECK(sftp2.open_directory("/host/home", &dir) == Status::LoginRequired && net2.attempts == 0);
  }
  {
    DeadNetwork net;
    FixedRandom random;
    HostTrust trust(a);
    FtpEnvironment environment;
    environment.random = &random;
    environment.trust = &trust;
    FtpFileSystem ftps(net, a, environment);
    check_unreachable(ftps, net, a);
    // FTP has nothing for the read-only flag or the time of creation, and no time to give the root: said before any connection is tried.
    const int before = net.attempts;
    filesystem::MetadataChange change;
    change.set_read_only = true;
    change.set_created = true;
    CHECK(ftps.set_metadata("/10.1.2.3/a", change) == Status::Unsupported);
    change.set_modified = true;
    CHECK(ftps.set_metadata("/10.1.2.3", change) == Status::Unsupported && net.attempts == before);
    // The security choice of a server: Auto until set, kept with the server, gone when the server is forgotten.
    CHECK(ftps.security("10.4.5.6:2121") == FtpSecurity::Auto);
    UniquePointer<filesystem::IDirectory> dir;
    DirectoryEntry e;
    CHECK(ftps.open_directory("/", &dir) == Status::Ok && dir->next(&e) == Status::EndOfDirectory);   // (asking does not make a server)
    ftps.set_security("10.4.5.6:2121", FtpSecurity::Plain);
    CHECK(ftps.security("10.4.5.6:2121") == FtpSecurity::Plain && ftps.security("10.4.5.6") == FtpSecurity::Auto);
    CHECK(ftps.open_directory("/", &dir) == Status::Ok && dir->next(&e) == Status::Ok && e.name.view().equals("10.4.5.6:2121") && dir->next(&e) == Status::EndOfDirectory);
    ftps.set_credentials("10.4.5.6:2121", "alice", "secret");
    CHECK(ftps.security("10.4.5.6:2121") == FtpSecurity::Plain);      // (the login leaves it)
    for (FtpSecurity security : {FtpSecurity::ExplicitTls, FtpSecurity::ImplicitTls, FtpSecurity::Plain, FtpSecurity::Auto}) {
      ftps.set_security("10.4.5.6:2121", security);
      const int attempts = net.attempts;
      CHECK(ftps.security("10.4.5.6:2121") == security && ftps.open_directory("/10.4.5.6:2121", &dir) == Status::Network && net.attempts > attempts);
    }
    ftps.set_security("10.4.5.6:2121", FtpSecurity::ImplicitTls);
    ftps.forget("10.4.5.6:2121");
    CHECK(ftps.security("10.4.5.6:2121") == FtpSecurity::Auto);
    CHECK(ftps.open_directory("/", &dir) == Status::Ok && dir->next(&e) == Status::EndOfDirectory);
  }
  {   // a host key nobody agreed to is not in the way of "login required", and SFTP cannot keep a time past 2106
    DeadNetwork net;
    FixedRandom random;
    HostTrust trust(a);
    SftpFileSystem sftp(net, a, random, trust);
    sftp.set_credentials("10.1.2.3", "alice", "secret");
    filesystem::MetadataChange change;
    change.set_modified = true;
    change.modified = 0x100000000ull;
    CHECK(sftp.set_metadata("/10.1.2.3/a", change) == Status::InvalidArgument && net.attempts == 0);
    change = filesystem::MetadataChange();
    change.set_created = true;
    CHECK(sftp.set_metadata("/10.1.2.3/a", change) == Status::Unsupported && net.attempts == 0);   // (the protocol has no time of creation)
  }
  CHECK(a.live == 0);
  String key(a);
  CHECK(SftpFileSystem::trust_key("Example.ORG", &key) && key.view().equals("sftp:example.org:22"));
  CHECK(SftpFileSystem::trust_key("example.org:2222", &key) && key.view().equals("sftp:example.org:2222"));
  CHECK(FtpFileSystem::trust_key("Example.ORG", &key) && key.view().equals("ftps:example.org:21"));
}

int main() {
  test_ssh_wire();
  test_host_trust();
  test_ftp_parsing();
  test_sftp_attributes();
  test_sftp_status();
  test_filesystems_without_servers();
  if (g_failed) {
    printf("%d checks failed\n", g_failed);
    return 1;
  }
  printf("SshFtpTest: all passed\n");
  return 0;
}
