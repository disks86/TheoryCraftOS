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
#include <chrono>
#include <stdlib.h>
#include <string.h>
#include "FakeSshServer.hpp"
#include "SoftSecurityKey.hpp"
#include "Network/Ftp/FtpFileSystem.hpp"
#include "Network/HostPort.hpp"
#include "Network/HostTrust.hpp"
#include "Network/Sftp/SftpFileSystem.hpp"
#include "Network/Ssh/SshAgent.hpp"
#include "Network/Ssh/SshKey.hpp"
#include "Network/Ssh/SshSecurityKey.hpp"
#include "Network/Ssh/SshWire.hpp"
#include "SshKeyVectors.inc"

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
  split_host_port("[2001:db8::1]:2222", 22, &name, &port);
  CHECK(name.equals("[2001:db8::1]") && port == 2222);
  split_host_port("[2001:db8::1]", 22, &name, &port);
  CHECK(name.equals("[2001:db8::1]") && port == 22);
  split_host_port("2001:db8::1", 22, &name, &port);   // (not port 1 of "2001:db8:")
  CHECK(name.equals("2001:db8::1") && port == 22);
  split_host_port("::1", 22, &name, &port);
  CHECK(name.equals("::1") && port == 22);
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

// ---------------------------------------------------------------------------------------------------------------------------------------- key files

struct CountingRandom final : crypto::IRandom {
  uint64_t state = 0x9E3779B97F4A7C15ull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      b = static_cast<uint8_t>(state >> 24);
    }
    return true;
  }
};

static fakessh::Bytes bytes_from(ConstByteView v) { return fakessh::Bytes(v.data(), v.data() + v.size()); }

// The software authenticator that signs for the security keys among the vectors (their key handles are in kSshSkVectors).
static softkey::Authenticator g_authenticator;
static softkey::DirectDevice g_direct_device(g_authenticator);
static void enroll_security_keys() {
  for (const SshSkVector& v : kSshSkVectors) g_authenticator.enroll(softkey::Bytes(v.handle, v.handle + v.handle_size), strstr(v.key, "ed25519") != nullptr);
}

// Every signature the key can make is one a server accepts. (The server's check is the fake server's own; ssh_signature_valid() must agree.)
static bool signs_well(const SshPrivateKey& key, TestAllocator& a) {
  CountingRandom random;
  static const char* const kAlgorithms[] = {"ssh-ed25519", "ssh-rsa", "rsa-sha2-256", "rsa-sha2-512", "ecdsa-sha2-nistp256", "ecdsa-sha2-nistp384", "ecdsa-sha2-nistp521",
                                            "ssh-dss", "sk-ssh-ed25519@openssh.com", "sk-ecdsa-sha2-nistp256@openssh.com"};
  const fakessh::Bytes data = {1, 2, 3, 4, 5, 6, 7, 8, 9};
  ByteBuffer blob(a);
  if (!key.plain_public_blob(&blob)) return false;
  if (key.is_security_key() && (key.sk_flags() & SshPrivateKey::kSkUserVerification)) {   // a key that wants a PIN: said so, not faked
    ByteBuffer signature(a);
    return key.try_sign(key.plain_algorithm(), fakessh::view(data), random, &signature) == Status::Unsupported && signature.size() == 0;
  }
  int made = 0;
  for (const char* algorithm : kAlgorithms) {
    ByteBuffer signature(a);
    if (!key.can_sign(algorithm)) {
      if (key.sign(algorithm, fakessh::view(data), random, &signature)) return false;
      continue;
    }
    if (!key.sign(algorithm, fakessh::view(data), random, &signature)) return false;
    if (!fakessh::verify_user_signature(algorithm, bytes_from(blob.view()), bytes_from(signature.view()), data)) return false;
    if (!ssh_signature_valid(blob.view(), signature.view(), fakessh::view(data))) return false;
    fakessh::Bytes other = data;
    other[0] ^= 1;
    if (fakessh::verify_user_signature(algorithm, bytes_from(blob.view()), bytes_from(signature.view()), other)) return false;
    if (ssh_signature_valid(blob.view(), signature.view(), fakessh::view(other))) return false;
    ++made;
  }
  return made == (key.kind() == SshPrivateKey::Kind::Rsa ? 3 : 1);
}

// The bcrypt rounds an OpenSSH key file asks for (0: it is not such a file, or not a protected one). A bit wrong in that number can ask
// for a million rounds, which the reader does (the limit is there for memory and patience, not for tests): the tests leave such files out.
static uint32_t openssh_rounds(const std::string& file) {
  static const char kBegin[] = "-----BEGIN OPENSSH PRIVATE KEY-----";
  const size_t begin = file.find(kBegin), end = file.find("-----END");
  if (begin == std::string::npos || end == std::string::npos || end < begin) return 0;
  fakessh::Bytes raw;
  uint32_t bits = 0, have = 0;
  for (size_t i = begin + sizeof kBegin - 1; i < end; ++i) {
    const char c = file[i];
    const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (v < 0) continue;
    bits = (bits << 6) | static_cast<uint32_t>(v);
    have += 6;
    if (have >= 8) {
      have -= 8;
      raw.push_back(static_cast<uint8_t>(bits >> have));
    }
  }
  if (raw.size() < 15) return 0;
  fakessh::Reader r(raw, 15);
  r.text();   // the cipher
  if (r.text() != "bcrypt") return 0;
  const fakessh::Bytes kdf_options = r.str();
  fakessh::Reader options(kdf_options);
  options.str();   // the salt
  return options.u32();
}

static void test_ssh_key_files() {
  TestAllocator a;
  enroll_security_keys();
  set_security_key_device(&g_direct_device);
  {
    int ok = 0;
    for (const SshKeyVector& v : kSshKeyVectors) {
      const ConstByteView file(reinterpret_cast<const uint8_t*>(v.file), v.file_size);
      SharedPointer<SshPrivateKey> key;
      const Status s = SshPrivateKey::parse(file, v.passphrase, a, &key);
      if (s != v.status) printf("key vector \"%s\": %s\n", v.name, filesystem::status_name(s));
      CHECK(s == v.status);
      CHECK((s == Status::Ok) == static_cast<bool>(key));
      const bool wants_passphrase = v.passphrase[0] != 0 || v.status == Status::LoginRequired;
      if (v.status == Status::Ok || v.status == Status::LoginRequired || v.status == Status::LoginFailed) CHECK(SshPrivateKey::is_encrypted(file) == wants_passphrase);
      if (s != Status::Ok || !key) continue;
      ++ok;
      ByteBuffer blob(a);
      CHECK(key->public_blob(&blob));
      CHECK(blob.size() == v.public_size && memcmp(blob.view().data(), v.public_blob, v.public_size) == 0);
      CHECK(key->algorithm().equals(v.algorithm) && key->bits() == v.bits);
      uint8_t print[32], expect[32];
      crypto::hash(crypto::HashKind::Sha256, blob.view(), expect);
      CHECK(key->fingerprint(print) && memcmp(print, expect, 32) == 0);
      CHECK(signs_well(*key, a));
      // A protected file without its passphrase, and with another.
      if (v.passphrase[0] != 0) {
        SharedPointer<SshPrivateKey> none;
        CHECK(SshPrivateKey::parse(file, "", a, &none) == Status::LoginRequired && !none);
        CHECK(SshPrivateKey::parse(file, "not it", a, &none) == Status::LoginFailed && !none);
      }
    }
    CHECK(ok >= 90);
    // Cut short anywhere before its last line, a key file is not a key. With one bit wrong it is refused, or (the bit was in the comment, the
    // padding or the text around the key) still the same key that signs correctly: never another one.
    static const char* const kDamaged[] = {"ed25519 openssh", "ed25519 openssh aes256-ctr", "ed25519 chacha20-poly1305@openssh.com", "ed25519 aes256-gcm@openssh.com",
                                           "ed25519 aes128-cbc", "rsa1024 openssh", "rsa2048 pkcs1", "rsa2048 pkcs8", "p256 sec1", "p384 pkcs8", "p521 openssh", "ed25519 pkcs8",
                                           "ed25519 3des-cbc", "dsa openssh", "dsa openssh aes256-ctr", "dsa pem", "dsa pkcs8", "rsa legacy pem -aes128", "rsa legacy pem -des",
                                           "p521 legacy pem -des3", "dsa legacy pem -aes256", "pkcs8 pbes2 aes-128-cbc hmacWithSHA1", "pkcs8 pbes2 aes-192-cbc hmacWithSHA256",
                                           "pkcs8 pbes2 des3 hmacWithSHA224", "pkcs8 scrypt aes-256-cbc", "pkcs8 PBE-SHA1-2DES", "pkcs8 PBE-MD5-DES", "pkcs8 PBE-SHA1-3DES",
                                           "ppk3 ed25519", "ppk3 ed25519 encrypted", "ppk3 p256", "ppk3 p521 encrypted", "ppk2 dsa", "ppk2 rsa2048 encrypted", "ppk2 ed25519 encrypted",
                                           "ppk1 rsa2048", "ppk3 ed25519 argon2i", "sk-ed25519 openssh", "sk-ecdsa openssh", "sk-ecdsa openssh chacha20"};
    for (const char* name : kDamaged) {
      const SshKeyVector* v = nullptr;
      for (const SshKeyVector& candidate : kSshKeyVectors)
        if (strcmp(candidate.name, name) == 0) v = &candidate;
      CHECK(v != nullptr);
      if (!v) continue;
      const std::string whole(v->file, v->file_size);
      // (A PuTTY file ends with its MAC line: only the line end may go.)
      const size_t last_line = strncmp(name, "ppk", 3) == 0 ? whole.size() - 1 : whole.find("-----END");
      CHECK(last_line != std::string::npos);
      int bad = 0;
      // Every byte of a file that is read quickly; of one that takes its time (a large RSA key, a slow key derivation) as many bytes as
      // about two seconds allow, evenly spread.
      const auto started = std::chrono::steady_clock::now();
      {
        SharedPointer<SshPrivateKey> key;
        CHECK(SshPrivateKey::parse(ConstByteView(reinterpret_cast<const uint8_t*>(whole.data()), whole.size()), v->passphrase, a, &key) == Status::Ok);
      }
      const double once = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
      const size_t step = 1 + static_cast<size_t>(once * static_cast<double>(whole.size()) / 2.0);
      // PKCS #8 keeps nothing but the seed of an Ed25519 key, and nothing but x of a DSA key: a bit wrong in it is another key, and
      // nothing in the file can tell. (Encrypted in CBC mode too: a bit wrong in one block changes all of it and one bit of the next.)
      const bool unchecked = strcmp(name, "ed25519 pkcs8") == 0 || strcmp(name, "dsa pkcs8") == 0 || strcmp(name, "pkcs8 pbes2 aes-128-cbc hmacWithSHA1") == 0 ||
                             strcmp(name, "pkcs8 scrypt aes-256-cbc") == 0 || strcmp(name, "pkcs8 PBE-MD5-DES") == 0;
      // A security key file holds a handle and nothing to check it against: with a bit wrong it is the same public key, and one the
      // authenticator does not know.
      const bool handle_only = strncmp(name, "sk-", 3) == 0;
      for (size_t n = 0; n < last_line; n += step) {
        SharedPointer<SshPrivateKey> key;
        const Status s = SshPrivateKey::parse(ConstByteView(reinterpret_cast<const uint8_t*>(whole.data()), n), v->passphrase, a, &key);
        bad += s == Status::Ok || key;
      }
      CHECK(bad == 0);
      int wrong = 0, refused = 0, signed_with = 0;
      for (size_t at = 0; at < whole.size(); at += step) {
        std::string flipped = whole;
        flipped[at] = static_cast<char>(flipped[at] ^ (1 << (at % 7)));
        if (openssh_rounds(flipped) > 256) continue;
        SharedPointer<SshPrivateKey> key;
        const Status s = SshPrivateKey::parse(ConstByteView(reinterpret_cast<const uint8_t*>(flipped.data()), flipped.size()), v->passphrase, a, &key);
        if (s != Status::Ok) {
          ++refused;
          wrong += static_cast<bool>(key);
          continue;
        }
        ByteBuffer blob(a);
        const bool same = key && key->public_blob(&blob) && blob.size() == v->public_size && memcmp(blob.view().data(), v->public_blob, v->public_size) == 0;
        if ((!same && !unchecked) || (++signed_with % 8 == 0 && !handle_only && !signs_well(*key, a))) {
          printf("key \"%s\": bit flipped in byte %zu gives another key\n", name, at);
          ++wrong;
        }
      }
      CHECK(wrong == 0);
      CHECK(refused > 0);
    }
  }
  set_security_key_device(nullptr);
  CHECK(a.live == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------- SFTP against the fake server

static SharedPointer<SshPrivateKey> vector_key(const char* name, TestAllocator& a, fakessh::Bytes* blob) {
  for (const SshKeyVector& v : kSshKeyVectors) {
    if (strcmp(v.name, name) != 0) continue;
    SharedPointer<SshPrivateKey> key;
    if (SshPrivateKey::parse(ConstByteView(reinterpret_cast<const uint8_t*>(v.file), v.file_size), v.passphrase, a, &key) != Status::Ok) break;
    if (blob) blob->assign(v.public_blob, v.public_blob + v.public_size);
    return key;
  }
  printf("FAILED: no key vector \"%s\"\n", name);
  ++g_failed;
  return SharedPointer<SshPrivateKey>();
}

struct ScriptedPrompter final : ISshPrompter {
  explicit ScriptedPrompter(allocators::IAllocator& a) : allocator(a) {}
  allocators::IAllocator& allocator;
  std::vector<std::vector<std::string>> replies;   // one list of answers per call
  size_t calls = 0;
  bool give_up = false;
  std::vector<std::string> seen;                   // "name|instruction|prompt:echo|..."
  std::vector<std::string> banners;
  bool answer(StringView host, StringView name, StringView instruction, const List<SshPrompt>& prompts, List<String>* answers) override {
    std::string line = std::string(host.data(), host.size()) + "|" + std::string(name.data(), name.size()) + "|" + std::string(instruction.data(), instruction.size());
    for (const SshPrompt& p : prompts.view()) line += "|" + std::string(p.text.view().data(), p.text.size()) + (p.echo ? ":1" : ":0");
    seen.push_back(line);
    if (give_up) return false;
    const std::vector<std::string> mine = calls < replies.size() ? replies[calls] : std::vector<std::string>();
    ++calls;
    for (uint64_t i = 0; i < prompts.count(); ++i) {
      String text(allocator);
      if (i < mine.size() && !text.assign(StringView(mine[i].data(), mine[i].size()))) return false;
      if (!answers->push_back(util::move(text))) return false;
    }
    return true;
  }
  void banner(StringView host, StringView text) override { banners.push_back(std::string(host.data(), host.size()) + ": " + std::string(text.data(), text.size())); }
};

// A fake server at sftp.test:22 and a filesystem to reach it with.
struct SftpRig {
  explicit SftpRig(TestAllocator& a) : net(a), trust(a), fs(net, a, random, trust), store(std::make_shared<fakessh::Store>()) {
    auto shared = store;
    net.serve("sftp.test:22", [shared]() { return std::make_unique<fakessh::Server>(shared); });
  }
  fakenet::FakeNetwork net;
  CountingRandom random;
  HostTrust trust;
  SftpFileSystem fs;
  std::shared_ptr<fakessh::Store> store;
  Status touch() {   // any operation that needs the login
    DirectoryEntry e;
    return fs.stat("/sftp.test/home", &e);
  }
};

static std::string read_whole(filesystem::IFile& f) {
  std::string out(f.size() + 16, '\0');
  uint64_t got = 0;
  if (f.read(0, ByteView(reinterpret_cast<uint8_t*>(out.data()), out.size()), &got) != Status::Ok) return "<read failed>";
  out.resize(got);
  return out;
}

static void test_sftp_files() {
  TestAllocator a;
  {
    SftpRig rig(a);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(rig.fs.login_detail("sftp.test") == SshLoginDetail::None);
    CHECK(rig.fs.create_directory("/sftp.test/home/alice/docs") == Status::Ok);
    CHECK(rig.fs.login_detail("sftp.test") == SshLoginDetail::Success);
    CHECK(rig.store->happened("none") && rig.store->happened("login password") && rig.store->happened("ext-info sent"));
    CHECK(rig.fs.create_directory("/sftp.test/home/alice/docs") == Status::AlreadyExists);
    // A file larger than one request and than the pipeline's depth.
    std::string big(700000, 'x');
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>('a' + (i * 7 + i / 1000) % 26);
    {
      UniquePointer<filesystem::IFile> f;
      CHECK(rig.fs.open_file("/sftp.test/home/alice/docs/big.txt", filesystem::OpenMode::CreateTruncate, &f) == Status::Ok);
      uint64_t wrote = 0;
      CHECK(f && f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(big.data()), big.size()), &wrote) == Status::Ok && wrote == big.size());
      CHECK(f && f->size() == big.size());
    }
    {
      UniquePointer<filesystem::IFile> f;
      CHECK(rig.fs.open_file("/sftp.test/home/alice/docs/big.txt", filesystem::OpenMode::Read, &f) == Status::Ok);
      CHECK(f && f->size() == big.size() && read_whole(*f) == big);
      uint8_t tail[100];
      uint64_t got = 0;
      CHECK(f && f->read(big.size() - 10, ByteView(tail, sizeof tail), &got) == Status::Ok && got == 10 && memcmp(tail, big.data() + big.size() - 10, 10) == 0);
      CHECK(f && f->write(0, ConstByteView(tail, 1), &got) == Status::ReadOnly);
    }
    DirectoryEntry e;
    CHECK(rig.fs.stat("/sftp.test/home/alice/docs/big.txt", &e) == Status::Ok && e.size == big.size() && e.type == NodeType::File);
    CHECK(e.unix_mode_known && e.unix_mode == 0644 && !e.read_only);
    CHECK(rig.fs.stat("/sftp.test/home/alice/docs", &e) == Status::Ok && e.type == NodeType::Directory && e.unix_mode_known && e.unix_mode == 0755);
    CHECK(rig.fs.stat("/sftp.test/home/alice/none", &e) == Status::NotFound);
    // Permissions: one SETSTAT with the mode, with the mode and the time, and with the write bits taken off the mode that is given.
    filesystem::MetadataChange change;
    change.set_unix_mode = true;
    change.unix_mode = 0640;
    CHECK(rig.fs.set_metadata("/sftp.test/home/alice/docs/big.txt", change) == Status::Ok);
    CHECK(rig.store->count("setstat /home/alice/docs/big.txt") == 1 && rig.store->happened("setstat /home/alice/docs/big.txt flags 4"));
    CHECK(rig.fs.stat("/sftp.test/home/alice/docs/big.txt", &e) == Status::Ok && e.unix_mode_known && e.unix_mode == 0640);
    change.unix_mode = 04751;
    change.set_modified = true;
    change.modified = 1234567890;
    CHECK(rig.fs.set_metadata("/sftp.test/home/alice/docs/big.txt", change) == Status::Ok);
    CHECK(rig.store->count("setstat /home/alice/docs/big.txt") == 2 && rig.store->happened("setstat /home/alice/docs/big.txt flags 12"));
    CHECK(rig.fs.stat("/sftp.test/home/alice/docs/big.txt", &e) == Status::Ok && e.unix_mode == 04751 && e.modified == 1234567890);
    change = filesystem::MetadataChange();
    change.set_unix_mode = true;
    change.unix_mode = 0666;
    change.set_read_only = true;
    change.read_only = true;
    change.set_created = true;   // (left out next to the others)
    change.created = 5;
    CHECK(rig.fs.set_metadata("/sftp.test/home/alice/docs/big.txt", change) == Status::Ok);
    CHECK(rig.fs.stat("/sftp.test/home/alice/docs/big.txt", &e) == Status::Ok && e.unix_mode == 0444 && e.read_only);
    change = filesystem::MetadataChange();
    change.set_read_only = true;
    change.read_only = false;
    CHECK(rig.fs.set_metadata("/sftp.test/home/alice/docs/big.txt", change) == Status::Ok);
    CHECK(rig.fs.stat("/sftp.test/home/alice/docs/big.txt", &e) == Status::Ok && e.unix_mode == 0644 && !e.read_only);
    change = filesystem::MetadataChange();
    change.set_created = true;
    const int before = rig.store->count("setstat");
    CHECK(rig.fs.set_metadata("/sftp.test/home/alice/docs/big.txt", change) == Status::Unsupported && rig.store->count("setstat") == before);
    change = filesystem::MetadataChange();
    change.set_unix_mode = true;
    change.unix_mode = 0600;
    CHECK(rig.fs.set_metadata("/sftp.test/home/alice/none", change) == Status::NotFound);
    // The folder the login lands in.
    String home(a);
    CHECK(rig.fs.home_folder("sftp.test", &home) == Status::Ok && home.view().equals("/home/alice"));
    CHECK(rig.store->happened("realpath /home/alice"));
    CHECK(rig.fs.home_folder("", &home) == Status::InvalidPath);
    // Listing: modes, and a link is what it points to.
    {
      std::lock_guard<std::mutex> hold(rig.store->m);
      fakessh::Node link;
      link.link = "big.txt";
      link.mode = 0777;
      rig.store->nodes["/home/alice/docs/link"] = link;
      rig.store->nodes["/home/alice/docs/big.txt"].with_owner = true;
    }
    {
      UniquePointer<filesystem::IDirectory> dir;
      CHECK(rig.fs.open_directory("/sftp.test/home/alice/docs", &dir) == Status::Ok);
      int files = 0;
      for (int pass = 0; pass < 2 && dir; ++pass) {
        while (dir->next(&e) == Status::Ok) {
          ++files;
          CHECK(e.type == NodeType::File && e.size == big.size() && e.unix_mode_known && e.unix_mode == 0644);
          CHECK(e.name.view().equals("big.txt") || e.name.view().equals("link"));
        }
        dir->rewind();
      }
      CHECK(files == 4);
    }
    // Renaming and removing.
    CHECK(rig.fs.rename("/sftp.test/home/alice/docs/big.txt", "/sftp.test/home/alice/docs/link") == Status::AlreadyExists);
    CHECK(rig.fs.remove("/sftp.test/home/alice/docs") == Status::NotEmpty);
    CHECK(rig.fs.remove("/sftp.test/home/alice/docs/link") == Status::Ok);
    CHECK(rig.fs.rename("/sftp.test/home/alice/docs/big.txt", "/sftp.test/home/alice/docs/b") == Status::Ok);
    CHECK(rig.fs.remove("/sftp.test/home/alice/docs/b") == Status::Ok && rig.fs.remove("/sftp.test/home/alice/docs") == Status::Ok);
    CHECK(rig.fs.remove("/sftp.test/home/alice/docs") == Status::NotFound);
    UniquePointer<filesystem::IFile> f;
    CHECK(rig.fs.open_file("/sftp.test/home/alice", filesystem::OpenMode::Read, &f) == Status::IsADirectory);
    CHECK(rig.fs.open_file("/sftp.test/home/alice/none", filesystem::OpenMode::Read, &f) == Status::NotFound);
    CHECK(rig.store->connections == 1 && rig.fs.connection_count("sftp.test") == 1);
    // A server whose attributes carry no permissions: the mode is not known.
    rig.store->put_file("/home/alice/plain", fakenet::octets_of("abc"));
    rig.store->no_permissions = true;
    CHECK(rig.fs.stat("/sftp.test/home/alice/plain", &e) == Status::Ok && !e.unix_mode_known && e.unix_mode == 0 && e.size == 3);
    rig.store->no_permissions = false;
    // In pieces and with waits in between.
    rig.fs.forget("sftp.test");
    CHECK(rig.fs.connection_count("sftp.test") == 0 && rig.touch() == Status::LoginRequired);
    rig.net.piece = 5;
    rig.net.stutter = true;
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(rig.fs.open_file("/sftp.test/home/alice/plain", filesystem::OpenMode::Read, &f) == Status::Ok && f && read_whole(*f) == "abc");
    f = UniquePointer<filesystem::IFile>();
    CHECK(rig.store->connections == 2);
  }
  CHECK(a.live == 0);
}

static void test_sftp_logins() {
  TestAllocator a;
  // A key of every kind: asked about first, then signed with.
  static const struct { const char* key; const char* algorithm; } kKinds[] = {
      {"ed25519 openssh", "ssh-ed25519"},          {"ed25519 openssh aes256-ctr", "ssh-ed25519"}, {"rsa2048 openssh", "rsa-sha2-512"},
      {"rsa1024 openssh", "rsa-sha2-512"},         {"rsa3072 e=3 openssh", "rsa-sha2-512"},       {"rsa2048 pkcs8", "rsa-sha2-512"},
      {"p256 openssh", "ecdsa-sha2-nistp256"},     {"p384 pkcs8", "ecdsa-sha2-nistp384"},         {"p521 sec1", "ecdsa-sha2-nistp521"}};
  for (const auto& kind : kKinds) {
    SftpRig rig(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key(kind.key, a, &blob);
    rig.store->keys.push_back(blob);
    rig.store->password.clear();
    rig.fs.set_credentials("sftp.test", "alice", "");
    rig.fs.set_identity("sftp.test", key);
    const Status s = rig.touch();
    if (s != Status::Ok) printf("publickey with \"%s\": %s\n", kind.key, filesystem::status_name(s));
    CHECK(s == Status::Ok && rig.fs.login_detail("sftp.test") == SshLoginDetail::Success);
    CHECK(rig.store->happened(std::string("publickey-query ") + kind.algorithm) && rig.store->happened(std::string("publickey-signed ") + kind.algorithm + " ok"));
    CHECK(rig.store->happened("login publickey") && rig.store->count("publickey-signed") == 1 && rig.store->count("password") == 0);
  }
  // Which RSA signature: the best the server lists; SHA-256 when it lists nothing; SHA-1 only when it says that is all it has.
  static const struct { bool ext; const char* algs; const char* expect; } kRsa[] = {
      {true, "rsa-sha2-256,ssh-rsa", "rsa-sha2-256"}, {true, "ssh-rsa,rsa-sha2-256,rsa-sha2-512", "rsa-sha2-512"}, {true, "ssh-rsa", "ssh-rsa"},
      {false, "rsa-sha2-512,rsa-sha2-256,ssh-rsa", "rsa-sha2-256"}};
  for (const auto& c : kRsa) {
    SftpRig rig(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key("rsa2048 pkcs1", a, &blob);
    rig.store->keys.push_back(blob);
    rig.store->ext_info = c.ext;
    rig.store->sig_algs = c.algs;
    rig.fs.set_credentials("sftp.test", "alice", "");
    rig.fs.set_identity("sftp.test", key);
    CHECK(rig.touch() == Status::Ok && rig.store->happened(std::string("publickey-signed ") + c.expect + " ok"));
    CHECK(rig.store->count("publickey-signed") == 1);
  }
  {   // a server without the extension list that only takes SHA-1: tried after SHA-256 was turned down
    SftpRig rig(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key("rsa2048 pkcs1", a, &blob);
    rig.store->keys.push_back(blob);
    rig.store->ext_info = false;
    rig.store->sig_algs = "ssh-rsa";
    rig.store->password.clear();
    rig.fs.set_credentials("sftp.test", "alice", "");
    rig.fs.set_identity("sftp.test", key);
    CHECK(rig.touch() == Status::Ok && rig.store->happened("publickey-query rsa-sha2-256") && rig.store->happened("publickey-signed ssh-rsa ok"));
  }
  {   // a key the server does not know: the password is next
    SftpRig rig(a);
    fakessh::Bytes blob, other;
    SharedPointer<SshPrivateKey> key = vector_key("ed25519 openssh", a, &blob);
    vector_key("p256 openssh", a, &other);
    rig.store->keys.push_back(other);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_identity("sftp.test", key);
    CHECK(rig.touch() == Status::Ok && rig.store->happened("publickey-query ssh-ed25519") && rig.store->count("publickey-signed") == 0);
    CHECK(rig.store->happened("login password"));
    // ... and without a password that is right, the login fails.
    rig.fs.set_credentials("sftp.test", "alice", "wrong");
    CHECK(rig.touch() == Status::LoginFailed && rig.fs.login_detail("sftp.test") == SshLoginDetail::Refused);
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() == Status::LoginFailed);   // (the key was offered and refused)
    rig.fs.set_identity("sftp.test", SharedPointer<SshPrivateKey>());
    CHECK(rig.touch() == Status::LoginRequired && rig.fs.login_detail("sftp.test") == SshLoginDetail::NothingToOffer);
  }
  {   // a signature the server finds bad
    SftpRig rig(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key("ed25519 openssh", a, &blob);
    rig.store->keys.push_back(blob);
    rig.store->password.clear();
    rig.store->flip_session_id = true;
    rig.fs.set_credentials("sftp.test", "alice", "");
    rig.fs.set_identity("sftp.test", key);
    CHECK(rig.touch() == Status::LoginFailed && rig.store->happened("publickey-signed ssh-ed25519 bad") && rig.store->logins == 0);
    CHECK(rig.fs.login_detail("sftp.test") == SshLoginDetail::Refused);
    // The server answers the question about one key with another: nothing is signed.
    rig.store->flip_session_id = false;
    rig.store->pk_ok_wrong_key = true;
    rig.fs.set_identity("sftp.test", key);
    CHECK(rig.touch() != Status::Ok && rig.store->count("publickey-signed") == 1 && rig.store->logins == 0);
  }
  {   // keyboard-interactive: two rounds, asked of the user
    SftpRig rig(a);
    ScriptedPrompter prompter(a);
    rig.store->password.clear();
    rig.store->interactive.push_back({"Login", "Who are you", {{"Password: ", false}, {"Favourite colour: ", true}}, {"pw1", "green"}});
    rig.store->interactive.push_back({"Second factor", "", {{"Code: ", true}}, {"123456"}});
    rig.store->banner = "Authorized use only.\n";
    prompter.replies = {{"pw1", "green"}, {"123456"}};
    rig.fs.set_prompter(&prompter);
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() == Status::Ok && rig.store->happened("login keyboard-interactive"));
    CHECK(prompter.seen.size() == 2 && prompter.seen[0] == "sftp.test|Login|Who are you|Password: :0|Favourite colour: :1" && prompter.seen[1] == "sftp.test|Second factor||Code: :1");
    CHECK(prompter.banners.size() == 1 && prompter.banners[0] == "sftp.test: Authorized use only.\n");
    String banner(a);
    CHECK(rig.fs.banner("sftp.test", &banner) && banner.view().equals("Authorized use only.\n"));
    CHECK(!rig.fs.banner("other.test", &banner));
    // A wrong answer: asked again (a new exchange), then right.
    rig.fs.forget("sftp.test");
    prompter.replies = {{"pw1", "red"}, {"123456"}, {"pw1", "green"}, {"123456"}};
    prompter.calls = 0;
    prompter.seen.clear();
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() == Status::Ok && prompter.seen.size() == 4 && rig.store->count("keyboard-interactive") == 3);
    // The user gives up.
    rig.fs.forget("sftp.test");
    prompter.give_up = true;
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() == Status::LoginRequired && rig.fs.login_detail("sftp.test") == SshLoginDetail::Cancelled);
    rig.fs.set_prompter(nullptr);
  }
  {   // keyboard-interactive without anybody to ask: one hidden prompt is answered with the password; anything else cannot be
    SftpRig rig(a);
    rig.store->password.clear();
    rig.store->interactive.push_back({"", "", {{"Password: ", false}}, {"pam-secret"}});
    rig.fs.set_credentials("sftp.test", "alice", "pam-secret");
    CHECK(rig.touch() == Status::Ok && rig.store->happened("answer pam-secret") && rig.store->happened("login keyboard-interactive"));
    rig.fs.set_credentials("sftp.test", "alice", "wrong");
    CHECK(rig.touch() == Status::LoginFailed && rig.store->count("answer wrong") == 1);   // (not tried again and again)
    rig.store->interactive[0].prompts = {{"Code: ", true}};
    rig.fs.set_credentials("sftp.test", "alice", "pam-secret");
    CHECK(rig.touch() == Status::LoginRequired && rig.store->count("answer pam-secret") == 1);
    rig.store->interactive[0].prompts = {{"Password: ", false}, {"Again: ", false}};
    rig.fs.set_credentials("sftp.test", "alice", "pam-secret");
    CHECK(rig.touch() == Status::LoginRequired && rig.store->count("answer pam-secret") == 1);
  }
  {   // several methods in a row: the key, then the questions
    SftpRig rig(a);
    ScriptedPrompter prompter(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key("p256 openssh", a, &blob);
    rig.store->keys.push_back(blob);
    rig.store->interactive.push_back({"", "", {{"Code: ", true}}, {"42"}});
    rig.store->sequence = {"publickey", "keyboard-interactive"};
    prompter.replies = {{"42"}};
    rig.fs.set_prompter(&prompter);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_identity("sftp.test", key);
    CHECK(rig.touch() == Status::Ok && rig.store->happened("partial publickey") && rig.store->happened("login keyboard-interactive"));
    CHECK(rig.store->count("password") == 0 && rig.store->count("publickey-signed") == 1);
    // ... the key, then the password
    rig.store->sequence = {"publickey", "password"};
    rig.fs.forget("sftp.test");
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_identity("sftp.test", key);
    CHECK(rig.touch() == Status::Ok && rig.store->happened("login password") && rig.store->count("publickey-signed") == 2);
    // ... and with the second one missing: the key was taken, but there is no password
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() == Status::LoginRequired && rig.store->count("partial publickey") == 3);
    // ... or wrong
    rig.fs.set_credentials("sftp.test", "alice", "nope");
    CHECK(rig.touch() == Status::LoginFailed);
    rig.fs.set_prompter(nullptr);
  }
  {   // "none" is enough (a server without logins), and a server with only methods that are not there
    SftpRig rig(a);
    rig.store->none_ok = true;
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() == Status::Ok && rig.store->happened("login none"));
    rig.store->none_ok = false;
    rig.store->methods_override = "hostbased,gssapi-with-mic";
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(rig.touch() == Status::Unsupported && rig.fs.login_detail("sftp.test") == SshLoginDetail::NoCommonMethod && rig.store->count("password") == 0);
  }
  {   // the password has run out
    SftpRig rig(a);
    rig.store->password_expired = true;
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(rig.touch() == Status::LoginFailed && rig.fs.login_detail("sftp.test") == SshLoginDetail::PasswordExpired);   // nobody to ask
    CHECK(rig.store->count("password-change") == 0);
    ScriptedPrompter prompter(a);
    rig.fs.set_prompter(&prompter);
    prompter.replies = {{"short", "short"}, {"long enough", "long enuogh"}, {"long enough", "long enough"}};
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    const Status s = rig.touch();
    CHECK(s == Status::Ok && rig.store->happened("password-change too short") && rig.store->happened("password-change ok"));
    CHECK(rig.store->count("password-change") == 2);   // (two new passwords that differ are not sent)
    CHECK(prompter.seen.size() == 3 && rig.store->password == "long enough");
    for (const std::string& line : prompter.seen) CHECK(line.find(":1") == std::string::npos);   // (none of it is shown as typed)
    // The new password is the login from now on: the next connection is made with it.
    rig.store->drop_countdown = 0;
    CHECK(rig.touch() == Status::Ok && rig.store->connections == 3 && rig.store->count("password ok") == 1);
    // The user gives up on the change.
    rig.store->password_expired = true;
    prompter.give_up = true;
    rig.fs.set_credentials("sftp.test", "alice", "long enough");
    CHECK(rig.touch() == Status::LoginRequired && rig.fs.login_detail("sftp.test") == SshLoginDetail::Cancelled);
    // A server that asks for a change and then refuses it.
    prompter.give_up = false;
    prompter.calls = 0;
    prompter.replies = {{"another one", "another one"}};
    rig.store->change_unsupported = true;
    rig.fs.set_credentials("sftp.test", "alice", "long enough");
    CHECK(rig.touch() == Status::LoginFailed && rig.store->password == "long enough");
    rig.fs.set_prompter(nullptr);
  }
  // Messages of the login that are cut short or absurd end it; none is read past its end.
  static const char* const kFaults[] = {"failure-truncated", "info-truncated", "info-huge", "pkok-truncated", "banner-truncated", "changereq-truncated", "success-to-query"};
  for (const char* fault : kFaults) {
    SftpRig rig(a);
    ScriptedPrompter prompter(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key("ed25519 openssh", a, &blob);
    rig.store->keys.push_back(blob);
    rig.store->banner = "Hello";
    rig.store->fault = fault;
    const std::string which = fault;
    if (which.rfind("info", 0) == 0) {
      rig.store->keys.clear();
      rig.store->password.clear();
      rig.store->interactive.push_back({"", "", {{"Code: ", true}}, {"1"}});
    }
    if (which == "changereq-truncated") {
      rig.store->keys.clear();
      rig.store->password_expired = true;
    }
    prompter.replies = {{"1"}, {"1"}, {"1"}};
    rig.fs.set_prompter(&prompter);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_identity("sftp.test", key);
    const Status s = rig.touch();
    if (s == Status::Ok) printf("fault %s: the login went through\n", fault);
    CHECK(s != Status::Ok && rig.store->logins == 0);
    rig.fs.set_prompter(nullptr);
  }
  {   // a server that never stops asking
    SftpRig rig(a);
    rig.store->password.clear();
    rig.store->interactive.push_back({"", "", {{"Password: ", false}}, {"x"}});
    rig.store->endless_interactive = true;
    rig.fs.set_credentials("sftp.test", "alice", "x");
    CHECK(rig.touch() != Status::Ok && rig.store->logins == 0);
  }
  // One bit wrong in any message of a login (banner, key question, key answer, questions, the channel and the SFTP greeting): the
  // operation ends one way or the other, and nothing is read out of bounds (the sanitizers watch).
  {
    int ok = 0, failed = 0;
    for (int packet = 0; packet < 12; ++packet) {
      for (size_t byte = 0; byte < 40; byte += (byte < 12 ? 1 : 5)) {
        SftpRig rig(a);
        ScriptedPrompter prompter(a);
        fakessh::Bytes blob;
        SharedPointer<SshPrivateKey> key = vector_key("ed25519 openssh", a, &blob);
        rig.store->keys.push_back(blob);
        rig.store->banner = "Hello";
        rig.store->interactive.push_back({"Title", "Text", {{"Code: ", true}, {"Pin: ", false}}, {"1", "2"}});
        rig.store->sequence = {"publickey", "keyboard-interactive"};
        rig.store->flip_packet = packet;
        rig.store->flip_byte = byte;
        rig.store->flip_bit = static_cast<uint8_t>((packet + byte) % 8);
        prompter.replies = {{"1", "2"}, {"1", "2"}, {"1", "2"}, {"1", "2"}};
        rig.fs.set_prompter(&prompter);
        rig.fs.set_credentials("sftp.test", "alice", "secret");
        rig.fs.set_identity("sftp.test", key);
        String home(a);
        const Status s = rig.fs.home_folder("sftp.test", &home);
        if (s == Status::Ok) {
          ++ok;
          CHECK(!home.empty() && home.view()[0] == '/');
        } else {
          ++failed;
        }
        rig.fs.set_prompter(nullptr);
      }
    }
    CHECK(failed > 50 && ok + failed > 100);
  }
  CHECK(a.live == 0);
}

// Logins with the keys of the authentication agent (SftpFileSystem::set_agent).
struct AgentClock {
  uint64_t ms = 5000;
  static uint64_t read(void* self) { return static_cast<AgentClock*>(self)->ms; }
};
struct AgentConfirmer final : ISshAgentConfirmer {
  bool say = false;
  int asked = 0;
  bool confirm(StringView, StringView) override {
    ++asked;
    return say;
  }
};
// A fake server, a filesystem, and an agent the filesystem logs in with. The server takes keys only (no password) unless a test says otherwise.
struct AgentRig : SftpRig {
  explicit AgentRig(TestAllocator& a) : SftpRig(a), agent(a, agent_random, &AgentClock::read, &clock) {
    store->password.clear();
    fs.set_credentials("sftp.test", "alice", "");
    fs.set_agent(&agent);
  }
  CountingRandom agent_random;
  AgentClock clock;
  SshAgent agent;
};

static void test_sftp_agent_logins() {
  TestAllocator a;
  // One key of every kind, held by the agent alone: the filesystem has no identity.
  static const struct { const char* key; const char* algorithm; } kKinds[] = {
      {"ed25519 openssh", "ssh-ed25519"}, {"rsa2048 openssh", "rsa-sha2-512"}, {"p256 openssh", "ecdsa-sha2-nistp256"}, {"p384 pkcs8", "ecdsa-sha2-nistp384"}, {"p521 sec1", "ecdsa-sha2-nistp521"}};
  for (const auto& kind : kKinds) {
    AgentRig rig(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key(kind.key, a, &blob);
    rig.store->keys.push_back(blob);
    CHECK(rig.agent.add(key, "in the agent") == SshAgentResult::Ok);
    key = SharedPointer<SshPrivateKey>();   // (the agent's now)
    const Status s = rig.touch();
    if (s != Status::Ok) printf("agent login with \"%s\": %s\n", kind.key, filesystem::status_name(s));
    CHECK(s == Status::Ok && rig.fs.login_detail("sftp.test") == SshLoginDetail::Success);
    CHECK(rig.store->count("publickey-query") == 1 && rig.store->happened(std::string("publickey-query ") + kind.algorithm));
    CHECK(rig.store->count("publickey-signed") == 1 && rig.store->happened(std::string("publickey-signed ") + kind.algorithm + " ok") && rig.store->happened("login publickey"));
  }
  // An RSA key's signature is chosen as for a key of our own, and asked of the agent with the matching flag.
  static const struct { bool ext; const char* algs; const char* expect; int queries; } kRsa[] = {
      {true, "rsa-sha2-256,ssh-rsa", "rsa-sha2-256", 1}, {true, "ssh-rsa,rsa-sha2-256,rsa-sha2-512", "rsa-sha2-512", 1}, {true, "ssh-rsa", "ssh-rsa", 1},
      {false, "rsa-sha2-512,rsa-sha2-256,ssh-rsa", "rsa-sha2-256", 1}, {false, "ssh-rsa", "ssh-rsa", 2}};
  for (const auto& c : kRsa) {
    AgentRig rig(a);
    fakessh::Bytes blob;
    CHECK(rig.agent.add(vector_key("rsa2048 pkcs1", a, &blob), "rsa") == SshAgentResult::Ok);
    rig.store->keys.push_back(blob);
    rig.store->ext_info = c.ext;
    rig.store->sig_algs = c.algs;
    CHECK(rig.touch() == Status::Ok && rig.store->happened(std::string("publickey-signed ") + c.expect + " ok"));
    CHECK(rig.store->count("publickey-signed") == 1 && rig.store->count("publickey-query") == c.queries);
  }
  {   // several keys, of which the server takes only the third: each is asked about in the agent's order, only that one signs
    AgentRig rig(a);
    fakessh::Bytes first, second, third, fourth;
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, &first), "first") == SshAgentResult::Ok);
    CHECK(rig.agent.add(vector_key("p256 openssh", a, &second), "second") == SshAgentResult::Ok);
    CHECK(rig.agent.add(vector_key("p384 openssh", a, &third), "third") == SshAgentResult::Ok);
    CHECK(rig.agent.add(vector_key("p521 openssh", a, &fourth), "fourth") == SshAgentResult::Ok);
    rig.store->keys.push_back(third);
    CHECK(rig.touch() == Status::Ok && rig.fs.login_detail("sftp.test") == SshLoginDetail::Success);
    {
      std::lock_guard<std::mutex> hold(rig.store->m);
      std::vector<std::string> keys_seen;
      for (const std::string& e : rig.store->journal)
        if (e.compare(0, 9, "publickey") == 0) keys_seen.push_back(e);
      CHECK(keys_seen == (std::vector<std::string>{"publickey-query ssh-ed25519", "publickey-query ecdsa-sha2-nistp256", "publickey-query ecdsa-sha2-nistp384",
                                                   "publickey-signed ecdsa-sha2-nistp384 ok"}));
    }
    // None of them: the login fails as with a key of our own that is refused - and the password is next when there is one.
    rig.store->keys.clear();
    rig.store->keys.push_back(fakessh::Bytes{0, 0, 0, 1, 'x'});
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() == Status::LoginFailed && rig.fs.login_detail("sftp.test") == SshLoginDetail::Refused);
    rig.store->password = "secret";
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(rig.touch() == Status::Ok && rig.store->happened("login password"));
  }
  {   // a locked agent has no keys: the server wants one and there is none; unlocked, the same call logs in
    AgentRig rig(a);
    fakessh::Bytes blob;
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, &blob), "k") == SshAgentResult::Ok);
    rig.store->keys.push_back(blob);
    CHECK(rig.agent.lock("closed") == SshAgentResult::Ok);
    CHECK(rig.touch() == Status::LoginRequired && rig.fs.login_detail("sftp.test") == SshLoginDetail::NothingToOffer);
    CHECK(rig.store->count("publickey") == 0 && rig.store->logins == 0);
    CHECK(rig.agent.unlock("closed") == SshAgentResult::Ok);
    CHECK(rig.touch() == Status::Ok && rig.store->happened("login publickey"));
  }
  {   // ... and with a password next to the locked agent, the password logs in
    AgentRig rig(a);
    fakessh::Bytes blob;
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, &blob), "k") == SshAgentResult::Ok);
    rig.store->keys.push_back(blob);
    rig.store->password = "secret";
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(rig.agent.lock("closed") == SshAgentResult::Ok);
    CHECK(rig.touch() == Status::Ok && rig.store->happened("login password") && rig.store->count("publickey") == 0);
  }
  {   // a key whose lifetime is over is not there any more
    AgentRig rig(a);
    fakessh::Bytes blob;
    SshAgentConstraints brief;
    brief.lifetime_seconds = 30;
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, &blob), "brief", brief) == SshAgentResult::Ok);
    rig.store->keys.push_back(blob);
    rig.clock.ms += 30000;
    CHECK(rig.touch() == Status::LoginRequired && rig.fs.login_detail("sftp.test") == SshLoginDetail::NothingToOffer && rig.store->count("publickey") == 0);
    // In time, it logs in.
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, nullptr), "brief", brief) == SshAgentResult::Ok);
    rig.clock.ms += 29999;
    CHECK(rig.touch() == Status::Ok && rig.store->happened("login publickey"));
  }
  {   // a key that asks first: refused by the user (or with nobody to ask), nothing is signed; the next key gets its turn
    AgentRig rig(a);
    fakessh::Bytes asking, plain;
    SshAgentConstraints confirm;
    confirm.confirm = true;
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, &asking), "asks", confirm) == SshAgentResult::Ok);
    rig.store->keys.push_back(asking);
    CHECK(rig.touch() == Status::LoginRequired && rig.fs.login_detail("sftp.test") == SshLoginDetail::NothingToOffer);   // nobody to ask
    CHECK(rig.store->count("publickey-query") == 1 && rig.store->count("publickey-signed") == 0 && rig.store->logins == 0);
    AgentConfirmer user;
    rig.agent.set_confirmer(&user);
    CHECK(rig.touch() == Status::LoginRequired && user.asked == 1 && rig.store->count("publickey-signed") == 0 && rig.store->logins == 0);
    // (the server was asked about the key before the user was: a key the server does not take costs the user no question)
    rig.store->keys.clear();
    rig.store->keys.push_back(fakessh::Bytes{0, 0, 0, 1, 'x'});
    CHECK(rig.touch() == Status::LoginFailed && user.asked == 1);
    rig.store->keys.clear();
    rig.store->keys.push_back(asking);
    // A second key the server takes too: the refusal of the first does not end the login.
    CHECK(rig.agent.add(vector_key("p256 openssh", a, &plain), "plain") == SshAgentResult::Ok);
    rig.store->keys.push_back(plain);
    CHECK(rig.touch() == Status::Ok && user.asked == 2 && rig.store->happened("publickey-signed ecdsa-sha2-nistp256 ok"));
    CHECK(rig.store->count("publickey-signed ssh-ed25519") == 0);
    // Allowed, the first key signs.
    rig.fs.forget("sftp.test");
    rig.fs.set_credentials("sftp.test", "alice", "");
    user.say = true;
    CHECK(rig.touch() == Status::Ok && user.asked == 3 && rig.store->happened("publickey-signed ssh-ed25519 ok"));
    rig.agent.set_confirmer(nullptr);
  }
  {   // the agent next to an identity: the identity first, then the agent's keys - but not the identity's own key a second time
    AgentRig rig(a);
    fakessh::Bytes own, held;
    SharedPointer<SshPrivateKey> identity = vector_key("ed25519 openssh", a, &own);
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, nullptr), "the same key") == SshAgentResult::Ok);
    CHECK(rig.agent.add(vector_key("p256 openssh", a, &held), "another") == SshAgentResult::Ok);
    rig.fs.set_identity("sftp.test", identity);
    rig.store->keys.push_back(held);
    CHECK(rig.touch() == Status::Ok);
    {
      std::lock_guard<std::mutex> hold(rig.store->m);
      std::vector<std::string> keys_seen;
      for (const std::string& e : rig.store->journal)
        if (e.compare(0, 9, "publickey") == 0) keys_seen.push_back(e);
      CHECK(keys_seen == (std::vector<std::string>{"publickey-query ssh-ed25519", "publickey-query ecdsa-sha2-nistp256", "publickey-signed ecdsa-sha2-nistp256 ok"}));
    }
    // The identity is what the server takes: the agent is not needed.
    AgentRig second(a);
    second.fs.set_identity("sftp.test", identity);
    CHECK(second.agent.add(vector_key("p256 openssh", a, nullptr), "another") == SshAgentResult::Ok);
    second.store->keys.push_back(own);
    CHECK(second.touch() == Status::Ok && second.store->count("publickey-query") == 1 && second.store->happened("publickey-signed ssh-ed25519 ok"));
    // The identity alone, the agent empty: as without an agent.
    AgentRig third(a);
    third.fs.set_identity("sftp.test", identity);
    third.store->keys.push_back(held);
    CHECK(third.touch() == Status::LoginFailed && third.store->count("publickey-query") == 1);
  }
  {   // a host that is told not to use the agent does not
    AgentRig rig(a);
    fakessh::Bytes blob;
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, &blob), "k") == SshAgentResult::Ok);
    rig.store->keys.push_back(blob);
    rig.fs.set_agent_use("sftp.test", false);
    CHECK(rig.touch() == Status::LoginRequired && rig.store->count("publickey") == 0);
    rig.fs.set_agent_use("sftp.test", true);
    CHECK(rig.touch() == Status::Ok);
    // ... and without an agent at all, neither.
    AgentRig none(a);
    none.store->keys.push_back(blob);
    CHECK(none.agent.add(vector_key("ed25519 openssh", a, nullptr), "k") == SshAgentResult::Ok);
    none.fs.set_agent(nullptr);
    CHECK(none.touch() == Status::LoginRequired && none.store->count("publickey") == 0);
  }
  {   // more keys than a server puts up with: after SshSession::kMaxKeyRefusals refusals no more are offered, and the password still gets its turn
    AgentRig rig(a);
    static const char* const kMany[] = {"ed25519 openssh", "p256 openssh", "p384 openssh", "p521 openssh", "rsa1024 openssh", "rsa2048 openssh", "rsa3072 e=3 openssh"};
    fakessh::Bytes last;
    for (const char* name : kMany) CHECK(rig.agent.add(vector_key(name, a, &last), name) == SshAgentResult::Ok);
    rig.store->keys.push_back(last);   // the server would take the seventh
    rig.store->password = "secret";
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(rig.touch() == Status::Ok && rig.store->happened("login password"));
    CHECK(rig.store->count("publickey-query") == static_cast<int>(SshSession::kMaxKeyRefusals) && rig.store->count("publickey-signed") == 0);
    // A key the server takes among the first few is found.
    AgentRig near(a);
    for (const char* name : kMany) CHECK(near.agent.add(vector_key(name, a, &last), name) == SshAgentResult::Ok);
    fakessh::Bytes fifth;
    vector_key(kMany[4], a, &fifth);
    near.store->keys.push_back(fifth);
    CHECK(near.touch() == Status::Ok && near.store->happened("login publickey") && near.store->count("publickey-query") == 5);
  }
  {   // a signature the server finds bad is a refusal; a server that wants a key and then the password gets both
    AgentRig rig(a);
    fakessh::Bytes blob;
    CHECK(rig.agent.add(vector_key("ed25519 openssh", a, &blob), "k") == SshAgentResult::Ok);
    rig.store->keys.push_back(blob);
    rig.store->flip_session_id = true;
    CHECK(rig.touch() == Status::LoginFailed && rig.store->happened("publickey-signed ssh-ed25519 bad") && rig.fs.login_detail("sftp.test") == SshLoginDetail::Refused);
    rig.store->flip_session_id = false;
    rig.store->pk_ok_wrong_key = true;   // the server answers the question about one key with another: nothing is signed
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() != Status::Ok && rig.store->count("publickey-signed") == 1 && rig.store->logins == 0);
    AgentRig both(a);
    CHECK(both.agent.add(vector_key("ed25519 openssh", a, nullptr), "k") == SshAgentResult::Ok);
    both.store->keys.push_back(blob);
    both.store->password = "secret";
    both.store->sequence = {"publickey", "password"};
    both.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(both.touch() == Status::Ok && both.store->happened("partial publickey") && both.store->happened("login password"));
  }
  CHECK(a.live == 0);
}

static void test_sftp_connections() {
  TestAllocator a;
  {   // One connection (as it is unless asked otherwise): a file is open for writing, its folder is listed meanwhile, then it is written
    SftpRig rig(a);   // and closed - nothing waits, everything shares the one connection.
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    UniquePointer<filesystem::IFile> f, g;
    CHECK(rig.fs.open_file("/sftp.test/home/alice/up.bin", filesystem::OpenMode::CreateTruncate, &f) == Status::Ok && f);
    UniquePointer<filesystem::IDirectory> dir;
    CHECK(rig.fs.open_directory("/sftp.test/home/alice", &dir) == Status::Ok);
    DirectoryEntry e;
    int seen = 0;
    while (dir && dir->next(&e) == Status::Ok) seen += e.name.view().equals("up.bin");
    CHECK(seen == 1);
    uint64_t wrote = 0;
    CHECK(f && f->write(0, StringView("first ").bytes(), &wrote) == Status::Ok && wrote == 6);
    CHECK(rig.fs.stat("/sftp.test/home/alice/up.bin", &e) == Status::Ok && e.size == 6);
    String home(a);
    CHECK(rig.fs.home_folder("sftp.test", &home) == Status::Ok);
    CHECK(rig.fs.open_file("/sftp.test/home/alice/second.bin", filesystem::OpenMode::CreateTruncate, &g) == Status::Ok && g);   // a second file: the same connection
    CHECK(g && g->write(0, StringView("other").bytes(), &wrote) == Status::Ok);
    CHECK(f && f->write(6, StringView("second").bytes(), &wrote) == Status::Ok && wrote == 6);
    dir->rewind();
    seen = 0;
    while (dir && dir->next(&e) == Status::Ok) ++seen;
    CHECK(seen == 2);
    f = UniquePointer<filesystem::IFile>();
    g = UniquePointer<filesystem::IFile>();
    dir = UniquePointer<filesystem::IDirectory>();
    CHECK(rig.store->connections == 1 && rig.store->logins == 1 && rig.fs.connection_count("sftp.test") == 1);
    CHECK(rig.fs.open_file("/sftp.test/home/alice/up.bin", filesystem::OpenMode::Read, &f) == Status::Ok && f && read_whole(*f) == "first second");
  }
  {   // Three connections: each open file gets its own while there are any; the fourth file and everything else share
    SftpRig rig(a);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_connection_limit("sftp.test", 3);
    for (int i = 0; i < 4; ++i) rig.store->put_file("/home/alice/f" + std::to_string(i), fakenet::octets_of("file " + std::to_string(i)));
    UniquePointer<filesystem::IFile> files[4];
    for (int i = 0; i < 4; ++i) {
      const std::string path = "/sftp.test/home/alice/f" + std::to_string(i);
      CHECK(rig.fs.open_file(StringView(path.data(), path.size()), filesystem::OpenMode::Read, &files[i]) == Status::Ok);
      CHECK(rig.store->connections == (i < 3 ? i + 1 : 3));
    }
    {
      std::lock_guard<std::mutex> hold(rig.store->m);
      CHECK(rig.store->opens_by_connection[1] + rig.store->opens_by_connection[2] + rig.store->opens_by_connection[3] == 4);
      CHECK(rig.store->opens_by_connection[1] >= 1 && rig.store->opens_by_connection[2] >= 1 && rig.store->opens_by_connection[3] >= 1);
    }
    DirectoryEntry e;
    CHECK(rig.fs.stat("/sftp.test/home/alice/f0", &e) == Status::Ok && rig.store->connections == 3 && rig.fs.connection_count("sftp.test") == 3);
    for (int i = 3; i >= 0; --i) CHECK(files[i] && read_whole(*files[i]) == "file " + std::to_string(i));
    // The limit is lowered: connections go as their files are closed.
    rig.fs.set_connection_limit("sftp.test", 1);
    for (auto& f : files) f = UniquePointer<filesystem::IFile>();
    CHECK(rig.fs.stat("/sftp.test/home/alice/f0", &e) == Status::Ok);
    CHECK(rig.fs.connection_count("sftp.test") == 1 && rig.store->connections == 3);
    // A connection over the limit stays while a file is open on it.
    rig.fs.set_connection_limit("sftp.test", 2);
    CHECK(rig.fs.open_file("/sftp.test/home/alice/f0", filesystem::OpenMode::Read, &files[0]) == Status::Ok);
    CHECK(rig.fs.open_file("/sftp.test/home/alice/f1", filesystem::OpenMode::Read, &files[1]) == Status::Ok && rig.fs.connection_count("sftp.test") == 2);
    rig.fs.set_connection_limit("sftp.test", 1);
    CHECK(rig.fs.connection_count("sftp.test") == 2 && files[1] && read_whole(*files[1]) == "file 1" && files[0] && read_whole(*files[0]) == "file 0");
    files[1] = UniquePointer<filesystem::IFile>();
    CHECK(rig.fs.connection_count("sftp.test") == 1 && files[0] && read_whole(*files[0]) == "file 0");
    files[0] = UniquePointer<filesystem::IFile>();
    // Out of range: 1 to 10.
    rig.fs.set_connection_limit("sftp.test", 0);
    CHECK(rig.fs.open_file("/sftp.test/home/alice/f0", filesystem::OpenMode::Read, &files[0]) == Status::Ok);
    CHECK(rig.fs.open_file("/sftp.test/home/alice/f1", filesystem::OpenMode::Read, &files[1]) == Status::Ok && rig.fs.connection_count("sftp.test") == 1);
    rig.fs.set_connection_limit("sftp.test", 1000);
    UniquePointer<filesystem::IFile> many[12];
    for (auto& f : many) CHECK(rig.fs.open_file("/sftp.test/home/alice/f2", filesystem::OpenMode::Read, &f) == Status::Ok);
    CHECK(rig.fs.connection_count("sftp.test") == 10);
    // Forgetting the server closes all of them; files that were open answer that the connection is gone.
    rig.fs.forget("sftp.test");
    CHECK(rig.fs.connection_count("sftp.test") == 0);
    uint8_t buffer[8];
    uint64_t got = 0;
    CHECK(many[0] && many[0]->read(0, ByteView(buffer, 8), &got) == Status::Network);
    CHECK(rig.touch() == Status::LoginRequired);
  }
  {   // A connection that dropped while it was idle: what is asked next is done on a new one. One that drops again says so.
    SftpRig rig(a);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    CHECK(rig.touch() == Status::Ok && rig.store->connections == 1);
    rig.store->drop_countdown = 0;
    CHECK(rig.touch() == Status::Ok && rig.store->connections == 2 && rig.fs.connection_count("sftp.test") == 1);
    // A changed login is used for the next operation, on a new connection.
    rig.fs.set_credentials("sftp.test", "alice", "wrong");
    CHECK(rig.touch() == Status::LoginFailed && rig.store->connections == 3);
  }
  {   // Through a proxy: the only address connected to is the proxy's.
    SftpRig rig(a);
    auto shared = rig.store;
    bool mismatch = false;
    rig.net.serve("proxy.test:1080", [shared, &mismatch]() {
      auto peer = std::make_unique<fakenet::ScriptedPeer>();
      peer->mismatch = &mismatch;
      std::vector<uint8_t> request = {5, 1, 0, 3, 9};
      for (char c : std::string("sftp.test")) request.push_back(static_cast<uint8_t>(c));
      request.push_back(0);
      request.push_back(22);
      peer->steps.push_back({{5, 1, 0}, {5, 0}});
      peer->steps.push_back({request, {5, 0, 0, 1, 10, 0, 0, 9, 0, 22}});
      peer->then = std::make_unique<fakessh::Server>(shared);
      return peer;
    });
    ProxySettings proxy(a);
    proxy.kind = ProxyKind::Socks5;
    CHECK(proxy.host.assign("proxy.test"));
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_proxy("sftp.test", proxy);
    String home(a);
    CHECK(rig.fs.home_folder("sftp.test", &home) == Status::Ok && home.view().equals("/home/alice") && !mismatch);
    CHECK(rig.net.connects.size() == 1 && rig.net.connects[0] == "proxy.test:1080");
    // A proxy that is not there: no connection around it.
    CHECK(proxy.host.assign("gone.test"));
    rig.fs.set_proxy("sftp.test", proxy);
    CHECK(rig.touch() == Status::Network && rig.net.connects.size() == 2 && rig.net.connects[1] == "gone.test:1080");
    // Without a proxy again.
    proxy.kind = ProxyKind::None;
    rig.fs.set_proxy("sftp.test", proxy);
    CHECK(rig.touch() == Status::Ok && rig.net.connects.back() == "sftp.test:22");
  }
  {   // A server named by its IPv6 address: in square brackets with a port, or bare. Through a proxy it is sent as an address.
    SftpRig rig(a);
    auto shared = rig.store;
    bool mismatch = false;
    rig.net.serve("[fd00::5]:2222", [shared]() { return std::make_unique<fakessh::Server>(shared); });
    rig.net.serve("fd00::5:22", [shared]() { return std::make_unique<fakessh::Server>(shared); });   // (the fake network's name for "fd00::5", port 22)
    rig.net.serve("proxy.test:1080", [shared, &mismatch]() {
      auto peer = std::make_unique<fakenet::ScriptedPeer>();
      peer->mismatch = &mismatch;
      peer->steps.push_back({{5, 1, 0}, {5, 0}});
      peer->steps.push_back({{5, 1, 0, 4, 0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 0x08, 0xAE}, {5, 0, 0, 1, 10, 0, 0, 9, 0, 22}});
      peer->then = std::make_unique<fakessh::Server>(shared);
      return peer;
    });
    rig.fs.set_credentials("[fd00::5]:2222", "alice", "secret");
    rig.fs.set_credentials("fd00::5", "alice", "secret");
    DirectoryEntry e;
    CHECK(rig.fs.stat("/[fd00::5]:2222/home/alice", &e) == Status::Ok && rig.net.connects.back() == "[fd00::5]:2222");
    CHECK(rig.fs.stat("/fd00::5/home/alice", &e) == Status::Ok && rig.net.connects.back() == "fd00::5:22");
    String key(a);
    CHECK(SftpFileSystem::trust_key("[FD00::5]:2222", &key) && key.view().equals("sftp:[fd00::5]:2222"));
    ProxySettings proxy(a);
    proxy.kind = ProxyKind::Socks5;
    CHECK(proxy.host.assign("proxy.test"));
    rig.fs.set_proxy("[fd00::5]:2222", proxy);
    CHECK(rig.fs.stat("/[fd00::5]:2222/home/alice", &e) == Status::Ok && rig.net.connects.back() == "proxy.test:1080" && !mismatch);
  }
  CHECK(a.live == 0);
}

#include "SshKeyMoreTests.inc"

int main() {
  test_ssh_wire();
  test_host_trust();
  test_ftp_parsing();
  test_sftp_attributes();
  test_sftp_status();
  test_filesystems_without_servers();
  test_ssh_key_files();
  test_ssh_agent_form();
  test_ssh_certificates();
  test_security_keys();
  test_sftp_key_kind_logins();
  test_sftp_files();
  test_sftp_logins();
  test_sftp_agent_logins();
  test_sftp_connections();
  if (g_failed) {
    printf("%d checks failed\n", g_failed);
    return 1;
  }
  printf("SshFtpTest: all passed\n");
  return 0;
}
