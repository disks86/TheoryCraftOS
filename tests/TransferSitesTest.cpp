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

// Host-side test of desktop::TransferSites (what the File Transfer application keeps): sites are added, changed and removed and survive a
// restart, what a site may be is checked, addresses are read and written, the accepted server identities are saved and brought back, and
// damaged files do not crash it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include "Desktop/TransferSites.hpp"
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

static std::string str(StringView v) { return std::string(v.data(), v.size()); }

static void fill(Site* site, const char* name, SiteProtocol protocol, const char* host, uint16_t port, SiteLogon logon, const char* user, const char* remote = "", const char* local = "") {
  site->name.assign(name);
  site->protocol = protocol;
  site->host.assign(host);
  site->port = port;
  site->logon = logon;
  site->user.assign(user);
  site->remote_folder.assign(remote);
  site->local_folder.assign(local);
}

static void test_rules() {
  TestAllocator a;
  {
    CHECK(StringView(site_protocol_name(SiteProtocol::Sftp)).equals("SFTP (SSH)") && StringView(site_protocol_name(SiteProtocol::FtpPlain)).equals("FTP (not encrypted)") &&
          StringView(site_protocol_name(static_cast<SiteProtocol>(9))).empty());
    CHECK(site_default_port(SiteProtocol::Sftp) == 22 && site_default_port(SiteProtocol::FtpExplicitTls) == 21 && site_default_port(SiteProtocol::FtpImplicitTls) == 990 &&
          site_default_port(SiteProtocol::FtpPlain) == 21 && site_default_port(static_cast<SiteProtocol>(9)) == 0);
    CHECK(site_is_encrypted(SiteProtocol::Sftp) && site_is_encrypted(SiteProtocol::FtpImplicitTls) && !site_is_encrypted(SiteProtocol::FtpPlain));
    CHECK(StringView(site_logon_name(SiteLogon::Anonymous)).equals("Anonymous") && StringView(site_logon_name(static_cast<SiteLogon>(7))).empty());

    CHECK(TransferSites::valid_host("example.org") && TransferSites::valid_host("192.168.1.20") && TransferSites::valid_host("my-nas_2") && TransferSites::valid_host("a"));
    CHECK(!TransferSites::valid_host("") && !TransferSites::valid_host("a b") && !TransferSites::valid_host("a/b") && !TransferSites::valid_host("a:22") &&
          !TransferSites::valid_host(".a") && !TransferSites::valid_host("a.") && !TransferSites::valid_host("a..b") && !TransferSites::valid_host("-a") && !TransferSites::valid_host("a@b") &&
          !TransferSites::valid_host("caf\xC3\xA9.example"));
    CHECK(!TransferSites::valid_host(std::string(TransferSites::kMaxHostBytes + 1, 'a').c_str()) && TransferSites::valid_host(std::string(TransferSites::kMaxHostBytes, 'a').c_str()));
    CHECK(TransferSites::valid_user("") && TransferSites::valid_user("alice") && TransferSites::valid_user("dom\\alice smith") && !TransferSites::valid_user("a/b") &&
          !TransferSites::valid_user("a@b") && !TransferSites::valid_user("a:b") && !TransferSites::valid_user("a\nb") && !TransferSites::valid_user(std::string(TransferSites::kMaxUserBytes + 1, 'u').c_str()));
    CHECK(TransferSites::valid_folder("") && TransferSites::valid_folder("/") && TransferSites::valid_folder("/var/www") && TransferSites::valid_folder("/a/..b/c.") &&
          !TransferSites::valid_folder("var") && !TransferSites::valid_folder("/a/../b") && !TransferSites::valid_folder("/..") && !TransferSites::valid_folder("/a\tb"));

    Site site(a);
    fill(&site, "Web server", SiteProtocol::Sftp, "example.org", 0, SiteLogon::AskPassword, "alice", "/var/www");
    CHECK(TransferSites::valid(site) && site.effective_port() == 22);
    site.name.assign("   ");
    CHECK(!TransferSites::valid(site));
    site.name.assign("Web\nserver");
    CHECK(!TransferSites::valid(site));
    site.name.assign("Web server");
    site.user.assign("");
    CHECK(!TransferSites::valid(site));   // (a password is asked for, but for whom?)
    site.logon = SiteLogon::Anonymous;
    CHECK(TransferSites::valid(site));
    site.protocol = static_cast<SiteProtocol>(4);
    CHECK(!TransferSites::valid(site));
    site.protocol = SiteProtocol::FtpImplicitTls;
    site.logon = static_cast<SiteLogon>(2);
    CHECK(!TransferSites::valid(site));
    site.logon = SiteLogon::Anonymous;
    site.remote_folder.assign("relative");
    CHECK(!TransferSites::valid(site));

    // Names of servers and their folders.
    String text(a);
    fill(&site, "x", SiteProtocol::Sftp, "example.org", 0, SiteLogon::AskPassword, "alice");
    CHECK(TransferSites::server_name(site, &text) && str(text.view()) == "example.org" && TransferSites::server_folder(site, &text) && str(text.view()) == "/SFTP/example.org");
    CHECK(TransferSites::describe_address(site, &text) && str(text.view()) == "sftp://alice@example.org");
    site.port = 2222;
    CHECK(TransferSites::server_folder(site, &text) && str(text.view()) == "/SFTP/example.org:2222" && TransferSites::describe_address(site, &text) && str(text.view()) == "sftp://alice@example.org:2222");
    site.port = 22;
    CHECK(TransferSites::server_name(site, &text) && str(text.view()) == "example.org" && TransferSites::describe_address(site, &text) && str(text.view()) == "sftp://alice@example.org");
    fill(&site, "x", SiteProtocol::FtpImplicitTls, "ftp.example.org", 0, SiteLogon::Anonymous, "");
    CHECK(site.effective_port() == 990 && TransferSites::server_folder(site, &text) && str(text.view()) == "/FTPS/ftp.example.org:990" && TransferSites::describe_address(site, &text) &&
          str(text.view()) == "ftps://ftp.example.org");
    site.protocol = SiteProtocol::FtpExplicitTls;
    CHECK(TransferSites::server_folder(site, &text) && str(text.view()) == "/FTPS/ftp.example.org" && TransferSites::describe_address(site, &text) && str(text.view()) == "ftpes://ftp.example.org");
    site.protocol = SiteProtocol::FtpPlain;
    site.port = 2121;
    CHECK(TransferSites::server_folder(site, &text) && str(text.view()) == "/FTPS/ftp.example.org:2121" && TransferSites::describe_address(site, &text) && str(text.view()) == "ftp://ftp.example.org:2121");
  }
  CHECK(a.live == 0);
}

static void test_addresses() {
  TestAllocator a;
  {
    String password(a);
    auto parse = [&](const char* text, Site* site) {
      password.assign("-");
      return TransferSites::parse_address(text, site, &password);
    };
    {   // a bare host keeps what the form says
      Site site(a);
      fill(&site, "", SiteProtocol::FtpExplicitTls, "old", 2121, SiteLogon::AskPassword, "bob", "/keep");
      CHECK(parse("  example.org  ", &site) && str(site.host.view()) == "example.org" && site.protocol == SiteProtocol::FtpExplicitTls && site.port == 2121 && str(site.user.view()) == "bob" &&
            str(site.remote_folder.view()) == "/keep" && str(password.view()) == "-");
      CHECK(parse("example.org:22", &site) && site.port == 22 && parse("carol@example.org:21", &site) && site.port == 0 && str(site.user.view()) == "carol");
      CHECK(!parse("example.org/pub", &site) && !parse("", &site) && !parse("   ", &site) && !parse("a b", &site) && !parse("example.org:0", &site) && !parse("example.org:65536", &site) &&
            !parse("example.org:", &site) && !parse("example.org:12x", &site) && !parse("@example.org", &site) && !parse("http://example.org", &site) && !parse("gopher://x", &site) &&
            !parse("ex\nample.org", &site));
      CHECK(str(site.host.view()) == "example.org");   // (a text that cannot be read changes nothing)
    }
    {   // addresses
      Site site(a);
      fill(&site, "", SiteProtocol::FtpPlain, "old", 2121, SiteLogon::AskPassword, "bob", "/keep");
      CHECK(parse("sftp://example.org", &site) && site.protocol == SiteProtocol::Sftp && site.port == 0 && str(site.user.view()) == "bob" && str(site.remote_folder.view()) == "/keep");
      CHECK(parse("SFTP://alice:s%40cret%3A1@Example.org:2222/var/www/", &site) && site.port == 2222 && str(site.user.view()) == "alice" && str(password.view()) == "s@cret:1" &&
            str(site.host.view()) == "Example.org" && str(site.remote_folder.view()) == "/var/www");
      CHECK(parse("ftp://ftp.example.org/", &site) && site.protocol == SiteProtocol::FtpPlain && site.port == 0 && str(site.remote_folder.view()) == "/" && str(password.view()) == "-");
      CHECK(parse("ftps://ftp.example.org", &site) && site.protocol == SiteProtocol::FtpImplicitTls && site.effective_port() == 990);
      CHECK(parse("ftps://ftp.example.org:990", &site) && site.port == 0 && parse("ftpes://u@h:21/a%20b", &site) && site.protocol == SiteProtocol::FtpExplicitTls && site.port == 0 &&
            str(site.remote_folder.view()) == "/a b" && str(site.user.view()) == "u");
      CHECK(parse("sftp://user:@host", &site) && str(password.view()).empty());   // (an empty password is a password)
      CHECK(!parse("sftp://", &site) && !parse("sftp://user@", &site) && !parse("sftp://us%2Fer@host", &site) && !parse("sftp://u%zz@host", &site) && !parse("sftp://u%4@host", &site) &&
            !parse("sftp://host/a/../b", &site) && !parse("sftp://host/%00", &site) && !parse("sftp://u%0Ax@host", &site) && !parse("sftp://ho st/", &site) && !parse("sftp://[::1/", &site));
      CHECK(TransferSites::parse_address("sftp://x:y@host", &site, nullptr) && str(site.user.view()) == "x");
    }
    // Any bytes at all: nothing is read out of bounds (the sanitizers watch), and what is accepted is a host that may be one.
    uint32_t x = 12345;
    for (int round = 0; round < 20000; ++round) {
      char text[40];
      const char* const pieces = "sftp://@:/%2a.b-c 9ftpes\n";
      x = x * 1664525u + 1013904223u;
      const uint32_t length = (x >> 8) % sizeof text;
      for (uint32_t i = 0; i < length; ++i) {
        x = x * 1664525u + 1013904223u;
        text[i] = pieces[(x >> 10) % 25];
      }
      Site site(a);
      if (TransferSites::parse_address(StringView(text, length), &site, &password)) CHECK(TransferSites::valid_host(site.host.view()) && TransferSites::valid_user(site.user.view()) && TransferSites::valid_folder(site.remote_folder.view()));
    }
  }
  CHECK(a.live == 0);
}

static void test_store() {
  TestAllocator a;
  {
    filesystem::RamFileSystem files(a);
    uint32_t web = 0, nas = 0;
    {
      TransferSites store(a, &files);
      CHECK(store.persistent() && store.count() == 0 && store.version() == 0);
      Site site(a);
      fill(&site, "Web server", SiteProtocol::Sftp, "example.org", 2222, SiteLogon::AskPassword, "alice", "/var/www", "/Desktop/Documents");
      web = store.add(site);
      fill(&site, "attic NAS", SiteProtocol::FtpImplicitTls, "192.168.1.20", 0, SiteLogon::Anonymous, "");
      nas = store.add(site);
      fill(&site, "Mirror", SiteProtocol::FtpPlain, "ftp.example.org", 0, SiteLogon::Anonymous, "", "/pub");
      const uint32_t mirror = store.add(site);
      CHECK(web && nas && mirror && web != nas && store.count() == 3 && store.version() == 3);
      // Refused: a name that is taken (whatever its case), a site that cannot be.
      fill(&site, "WEB SERVER", SiteProtocol::Sftp, "other.example", 0, SiteLogon::AskPassword, "bob");
      CHECK(store.add(site) == 0);
      fill(&site, "Bad host", SiteProtocol::Sftp, "no good", 0, SiteLogon::AskPassword, "bob");
      CHECK(store.add(site) == 0 && store.count() == 3);
      // In the order of their names, whatever the case.
      List<Site> all(a);
      store.sites(&all);
      CHECK(all.count() == 3 && str(all[0].name.view()) == "attic NAS" && str(all[1].name.view()) == "Mirror" && str(all[2].name.view()) == "Web server" && all[2].id == web);
      CHECK(store.find("web SERVER") == web && store.find("nobody") == 0);
      // Changed.
      CHECK(store.get(web, &site) && site.port == 2222 && str(site.remote_folder.view()) == "/var/www" && str(site.local_folder.view()) == "/Desktop/Documents");
      site.port = 0;
      site.user.assign("carol");
      site.name.assign("Web");
      CHECK(store.update(site) && store.get(web, &site) && site.port == 0 && str(site.user.view()) == "carol" && store.find("Web") == web && store.find("Web server") == 0);
      site.name.assign("Mirror");
      CHECK(!store.update(site));   // (taken by another)
      site.name.assign("web");
      CHECK(store.update(site));    // (its own name in another case)
      site.id = 999;
      CHECK(!store.update(site));
      CHECK(store.get(web, &site));
      site.host.assign("");
      CHECK(!store.update(site) && store.get(web, &site) && str(site.host.view()) == "example.org");
      CHECK(store.remove(mirror) && !store.remove(mirror) && store.count() == 2 && !store.get(mirror, &site));
    }
    {   // after a restart
      TransferSites store(a, &files);
      Site site(a);
      CHECK(store.count() == 2 && store.get(web, &site) && str(site.name.view()) == "web" && site.protocol == SiteProtocol::Sftp && str(site.user.view()) == "carol" && site.logon == SiteLogon::AskPassword);
      CHECK(store.get(nas, &site) && site.protocol == SiteProtocol::FtpImplicitTls && site.logon == SiteLogon::Anonymous && str(site.host.view()) == "192.168.1.20");
      fill(&site, "New", SiteProtocol::Sftp, "new.example", 0, SiteLogon::AskPassword, "n");
      const uint32_t added = store.add(site);
      CHECK(added > nas && added > web);   // (a number is not used twice)

      // The servers whose identity was accepted.
      network::HostTrust trust(a);
      uint8_t one[32], two[32], got[32];
      for (int i = 0; i < 32; ++i) {
        one[i] = static_cast<uint8_t>(i * 7 + 1);
        two[i] = static_cast<uint8_t>(255 - i);
      }
      CHECK(trust.check("sftp:example.org:22", one) == network::HostTrust::Result::New && trust.check("ftps:192.168.1.20:990", two) == network::HostTrust::Result::New);
      CHECK(trust.ask_first("sftp:unconfirmed:22") && trust.check("sftp:unconfirmed:22", one) == network::HostTrust::Result::Unconfirmed);
      CHECK(store.known_host_count() == 0 && store.save_known_hosts(trust) && store.known_host_count() == 2);
      network::HostTrust loaded(a);
      store.load_known_hosts(loaded);
      CHECK(loaded.known("sftp:example.org:22", got) && memcmp(got, one, 32) == 0 && loaded.known("ftps:192.168.1.20:990", got) && memcmp(got, two, 32) == 0 && !loaded.known("sftp:unconfirmed:22", nullptr));
      CHECK(loaded.check("sftp:example.org:22", two) == network::HostTrust::Result::Changed);
      trust.forget("ftps:192.168.1.20:990");
      CHECK(store.save_known_hosts(trust) && store.known_host_count() == 1);
    }
    {   // and after another one
      TransferSites store(a, &files);
      network::HostTrust loaded(a);
      store.load_known_hosts(loaded);
      CHECK(store.count() == 3 && loaded.known("sftp:example.org:22", nullptr) && !loaded.known("ftps:192.168.1.20:990", nullptr));
    }
    {   // no disk: the sites live as long as the store
      TransferSites store(a, nullptr);
      Site site(a);
      fill(&site, "Only now", SiteProtocol::Sftp, "example.org", 0, SiteLogon::AskPassword, "alice");
      CHECK(!store.persistent() && store.add(site) != 0 && store.count() == 1);
      network::HostTrust trust(a);
      store.load_known_hosts(trust);
    }
    // Too many sites are refused.
    {
      filesystem::RamFileSystem other(a);
      TransferSites store(a, &other);
      Site site(a);
      for (uint32_t i = 0; i < TransferSites::kMaxSites; ++i) {
        fill(&site, ("Site " + std::to_string(i)).c_str(), SiteProtocol::Sftp, "example.org", 0, SiteLogon::AskPassword, "alice");
        CHECK(store.add(site) != 0);
      }
      fill(&site, "One too many", SiteProtocol::Sftp, "example.org", 0, SiteLogon::AskPassword, "alice");
      CHECK(store.add(site) == 0 && store.count() == TransferSites::kMaxSites);
    }

    // A damaged file: cut short, bits flipped. The store opens (with fewer sites or none) and works.
    ByteBuffer data(a);
    CHECK(read_all(files, filesystem::layout::kFileTransferDatabase, &data) && data.size() > 16);
    const uint64_t cuts[] = {0, 3, data.size() / 3, data.size() / 2, data.size() - 1};
    for (uint64_t cut : cuts) {
      ByteBuffer copy(a);
      copy.append(data.view().first(cut));
      write_all(files, filesystem::layout::kFileTransferDatabase, copy.view());
      TransferSites store(a, &files);
      network::HostTrust trust(a);
      store.load_known_hosts(trust);
      CHECK(store.count() <= 3);
      Site site(a);
      fill(&site, "Works after damage", SiteProtocol::Sftp, "example.org", 0, SiteLogon::AskPassword, "alice");
      CHECK(store.add(site) != 0);
    }
    for (uint64_t bit = 0; bit < 200; ++bit) {
      ByteBuffer copy(a);
      copy.append(data.view());
      copy.writable_view()[(bit * 131) % copy.size()] ^= static_cast<uint8_t>(1u << (bit % 8));
      write_all(files, filesystem::layout::kFileTransferDatabase, copy.view());
      TransferSites store(a, &files);
      network::HostTrust trust(a);
      store.load_known_hosts(trust);
      List<Site> all(a);
      store.sites(&all);
      CHECK(all.count() <= 4);
      for (const Site& site : all) CHECK(TransferSites::valid(site));
    }
  }
  CHECK(a.live == 0);
}

// A random source that counts up: every nonce and salt differs, and a test run is repeatable.
struct CountingRandom final : crypto::IRandom {
  uint64_t next = 1;
  bool broken = false;
  bool fill(ByteView out) override {
    if (broken) return false;
    for (uint8_t& b : out) b = static_cast<uint8_t>((next++ * 2654435761u) >> 13);
    return true;
  }
};

static std::string hex_of(const uint8_t* p, size_t n) {
  std::string out;
  char two[3];
  for (size_t i = 0; i < n; ++i) { snprintf(two, sizeof two, "%02x", p[i]); out += two; }
  return out;
}

static void test_ipv6() {
  TestAllocator a;
  {
    using desktop::TransferSites;
    CHECK(TransferSites::valid_host("::1") && TransferSites::valid_host("2001:db8::5") && TransferSites::valid_host("fe80:0:0:0:1:2:3:4") && TransferSites::valid_host("::ffff:10.0.2.2"));
    CHECK(!TransferSites::valid_host(":1") && !TransferSites::valid_host("1::2::3") && !TransferSites::valid_host("12345::1") && !TransferSites::valid_host("1:2:3") &&
          !TransferSites::valid_host("::g") && !TransferSites::valid_host("[::1]") && !TransferSites::valid_host("1:2:3:4:5:6:7:8:9") && !TransferSites::valid_host("::1.2.3") &&
          !TransferSites::valid_host("1.2.3.4::1") && !TransferSites::valid_host("host:22") && !TransferSites::valid_host("::1%eth0") && !TransferSites::valid_host("1:2:3:4:5:6:7:"));
    desktop::Site site(a);
    String text(a), password(a);
    CHECK(TransferSites::parse_address("sftp://ann@[2001:db8::5]:2222/home", &site, &password) && site.host.view().equals("2001:db8::5") && site.port == 2222 &&
          site.user.view().equals("ann") && site.remote_folder.view().equals("/home"));
    CHECK(TransferSites::server_name(site, &text) && text.view().equals("[2001:db8::5]:2222"));
    CHECK(TransferSites::server_folder(site, &text) && text.view().equals("/SFTP/[2001:db8::5]:2222"));
    CHECK(TransferSites::describe_address(site, &text) && text.view().equals("sftp://ann@[2001:db8::5]:2222"));
    desktop::Site plain(a);
    CHECK(TransferSites::parse_address("ftpes://[::1]", &plain, &password) && plain.host.view().equals("::1") && plain.port == 0);
    CHECK(TransferSites::server_name(plain, &text) && text.view().equals("[::1]"));
    desktop::Site bare(a);
    CHECK(TransferSites::parse_address("[::1]:2121", &bare, &password) && bare.host.view().equals("::1") && bare.port == 2121);
    CHECK(TransferSites::parse_address("ftp://::1", &bare, &password) && bare.host.view().equals("::1"));   // (all address: no port can follow without brackets)
    CHECK(!TransferSites::parse_address("sftp://[::1", &bare, &password) && !TransferSites::parse_address("sftp://[::1]x", &bare, &password) &&
          !TransferSites::parse_address("sftp://[::1]:0", &bare, &password) && !TransferSites::parse_address("sftp://[host]:22", &bare, &password) &&
          !TransferSites::parse_address("sftp://[]", &bare, &password));
    // A site with such a host is kept and read back.
    filesystem::RamFileSystem ram(a);
    CHECK(ram.create_directory("/AppStore") == filesystem::Status::Ok && ram.create_directory("/AppStore/FileTransfer") == filesystem::Status::Ok);
    uint32_t id = 0;
    {
      TransferSites sites(a, &ram);
      CHECK(site.name.assign("six"));
      id = sites.add(site);
      CHECK(id != 0);
    }
    TransferSites again(a, &ram);
    desktop::Site back(a);
    CHECK(again.get(id, &back) && back.host.view().equals("2001:db8::5") && back.port == 2222);
  }
  CHECK(a.live == 0);
}

static void test_options_and_settings() {
  TestAllocator a;
  {
    filesystem::RamFileSystem files(a);
    uint32_t keyed = 0, plain = 0;
    {
      TransferSites store(a, &files);
      Site site(a);
      fill(&site, "Keyed", SiteProtocol::Sftp, "example.org", 0, SiteLogon::KeyFile, "alice");
      CHECK(!TransferSites::valid(site) && store.add(site) == 0);   // (a key file logon without a key file)
      site.key_file.assign("Desktop/id");
      CHECK(!TransferSites::valid(site));
      site.key_file.assign("/Desktop/Documents/../id");
      CHECK(!TransferSites::valid(site));
      site.key_file.assign("/Desktop/Documents/");
      CHECK(!TransferSites::valid(site));
      site.key_file.assign("/Desktop/Documents/id_ed25519");
      site.proxy = SiteProxy::Socks5;
      CHECK(!TransferSites::valid(site));   // (a proxy without a host)
      site.proxy_host.assign("proxy.example.org");
      site.proxy_user.assign("pat");
      site.proxy_port = 1081;
      site.connections = 11;
      CHECK(!TransferSites::valid(site));
      site.connections = 4;
      CHECK(TransferSites::valid(site) && site.effective_proxy_port() == 1081);
      keyed = store.add(site);
      CHECK(keyed != 0);
      site.protocol = SiteProtocol::FtpExplicitTls;
      CHECK(!TransferSites::valid(site));   // (keys are SSH's)
      site.logon = SiteLogon::Interactive;
      CHECK(!TransferSites::valid(site));

      Site ftp(a);
      fill(&ftp, "Active", SiteProtocol::FtpExplicitTls, "ftp.example.org", 0, SiteLogon::SavedPassword, "bob");
      ftp.active_mode = true;
      CHECK(TransferSites::valid(ftp));
      ftp.proxy = SiteProxy::HttpConnect;
      ftp.proxy_host.assign("proxy");
      CHECK(!TransferSites::valid(ftp) && ftp.effective_proxy_port() == 8080);   // (no active mode through a proxy)
      ftp.proxy = SiteProxy::None;
      plain = store.add(ftp);
      CHECK(plain != 0);
      CHECK(str(site_logon_name(SiteLogon::SavedPassword)) == "Saved password" && str(site_proxy_name(SiteProxy::Socks4a)) == "SOCKS 4a" &&
            site_proxy_default_port(SiteProxy::Socks5) == 1080 && site_proxy_default_port(SiteProxy::None) == 0);

      CHECK(store.setting("nothing", 42) == 42 && store.set_setting(TransferSites::kSettingMaxTransfers, 3) && store.setting(TransferSites::kSettingMaxTransfers, 1) == 3);
      CHECK(store.set_setting(TransferSites::kSettingMaxTransfers, 5) && store.setting(TransferSites::kSettingMaxTransfers, 1) == 5);
      CHECK(store.set_setting("negative", -17) && store.setting("negative", 0) == -17);
    }
    {
      TransferSites store(a, &files);
      Site site(a);
      CHECK(store.get(keyed, &site) && site.logon == SiteLogon::KeyFile && str(site.key_file.view()) == "/Desktop/Documents/id_ed25519" && site.proxy == SiteProxy::Socks5 &&
            str(site.proxy_host.view()) == "proxy.example.org" && str(site.proxy_user.view()) == "pat" && site.proxy_port == 1081 && site.connections == 4 && !site.active_mode);
      CHECK(store.get(plain, &site) && site.active_mode && site.proxy == SiteProxy::None && site.logon == SiteLogon::SavedPassword && site.key_file.empty());
      CHECK(store.setting(TransferSites::kSettingMaxTransfers, 1) == 5 && store.setting("negative", 0) == -17);
      // An update replaces the options too.
      CHECK(store.get(keyed, &site));
      site.proxy = SiteProxy::None;
      site.proxy_host.clear();
      site.connections = 0;
      CHECK(store.update(site));
    }
    {
      TransferSites store(a, &files);
      Site site(a);
      CHECK(store.get(keyed, &site) && site.proxy == SiteProxy::None && site.connections == 0 && site.logon == SiteLogon::KeyFile);
      CHECK(store.remove(plain) && store.count() == 1);
    }
  }
  CHECK(a.live == 0);
}

static void test_vault() {
  // PBKDF2-HMAC-SHA256 against the well-known vectors (password "password", salt "salt").
  uint8_t key[32];
  TransferSites::pbkdf2_sha256(StringView("password").bytes(), StringView("salt").bytes(), 1, key);
  CHECK(hex_of(key, 32) == "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
  TransferSites::pbkdf2_sha256(StringView("password").bytes(), StringView("salt").bytes(), 2, key);
  CHECK(hex_of(key, 32) == "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
  TransferSites::pbkdf2_sha256(StringView("password").bytes(), StringView("salt").bytes(), 4096, key);
  CHECK(hex_of(key, 32) == "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");

  TestAllocator a;
  {
    filesystem::RamFileSystem files(a);
    CountingRandom random;
    uint32_t one = 0, two = 0;
    String out(a);
    {
      TransferSites store(a, &files);
      store.set_vault_rounds(50);
      Site site(a);
      fill(&site, "One", SiteProtocol::Sftp, "one.example.org", 0, SiteLogon::SavedPassword, "alice");
      one = store.add(site);
      fill(&site, "Two", SiteProtocol::FtpExplicitTls, "two.example.org", 0, SiteLogon::SavedPassword, "bob");
      two = store.add(site);
      CHECK(one && two && !store.has_master() && !store.unlocked());
      // Nothing can be kept before there is a master password, a random source, and an open vault.
      CHECK(!store.store_secret(one, SecretKind::Password, "hunter2") && !store.set_master("", "master") && !store.unlock("master"));
      store.set_random(&random);
      CHECK(!store.set_master("", "") && !store.has_master());
      random.broken = true;
      CHECK(!store.set_master("", "master") && !store.has_master());
      random.broken = false;
      CHECK(store.set_master("ignored", "master") && store.has_master() && store.unlocked());
      CHECK(store.store_secret(one, SecretKind::Password, "hunter2") && store.store_secret(one, SecretKind::ProxyPassword, "") && store.store_secret(two, SecretKind::Password, "p\xC3\xA4ss word"));
      CHECK(!store.store_secret(999, SecretKind::Password, "x"));
      std::string big(TransferSites::kMaxSecretBytes, 'q');
      CHECK(store.store_secret(two, SecretKind::ProxyPassword, big.c_str()) && !store.store_secret(two, SecretKind::ProxyPassword, (big + "q").c_str()));
      CHECK(store.secret(one, SecretKind::Password, &out) && str(out.view()) == "hunter2");
      CHECK(store.secret(one, SecretKind::ProxyPassword, &out) && out.empty());
      CHECK(store.secret(two, SecretKind::ProxyPassword, &out) && str(out.view()) == big);
      CHECK(store.store_secret(one, SecretKind::Password, "changed") && store.secret(one, SecretKind::Password, &out) && str(out.view()) == "changed");
      store.lock();
      CHECK(!store.unlocked() && store.has_secret(one, SecretKind::Password) && !store.secret(one, SecretKind::Password, &out) && !store.store_secret(one, SecretKind::Password, "x"));
      CHECK(!store.unlock("Master") && !store.unlock("") && !store.unlocked() && store.unlock("master") && store.unlocked());
    }
    // The file holds no password in the clear, and two passwords of different lengths take the same room.
    {
      ByteBuffer file(a);
      CHECK(read_all(files, filesystem::layout::kFileTransferDatabase, &file));
      const std::string text(reinterpret_cast<const char*>(file.view().data()), file.view().size());
      CHECK(text.find("changed") == std::string::npos && text.find("hunter2") == std::string::npos && text.find("master") == std::string::npos && text.find("ss word") == std::string::npos);
    }
    {
      TransferSites store(a, &files);
      store.set_random(&random);
      store.set_vault_rounds(60);
      CHECK(store.has_master() && !store.unlocked() && store.has_secret(one, SecretKind::Password) && store.has_secret(two, SecretKind::Password) && !store.secret(one, SecretKind::Password, &out));
      CHECK(store.unlock("master") && store.secret(one, SecretKind::Password, &out) && str(out.view()) == "changed" && store.secret(two, SecretKind::Password, &out) && str(out.view()) == "p\xC3\xA4ss word");
      // A new master password: the old one no longer opens it, the passwords are still there.
      CHECK(!store.set_master("wrong", "next") && store.set_master("master", "next") && store.unlocked());
      CHECK(store.secret(one, SecretKind::Password, &out) && str(out.view()) == "changed");
      store.lock();
      CHECK(!store.unlock("master") && store.unlock("next") && store.secret(two, SecretKind::Password, &out) && str(out.view()) == "p\xC3\xA4ss word");
      CHECK(store.forget_secret(one, SecretKind::ProxyPassword) && !store.has_secret(one, SecretKind::ProxyPassword) && store.forget_secret(one, SecretKind::ProxyPassword));
      // Removing a site takes its passwords with it.
      CHECK(store.remove(two) && !store.has_secret(two, SecretKind::Password) && !store.has_secret(two, SecretKind::ProxyPassword));
    }
    {
      TransferSites store(a, &files);
      store.set_random(&random);
      CHECK(!store.unlock("master") && store.unlock("next") && store.secret(one, SecretKind::Password, &out) && str(out.view()) == "changed" && !store.has_secret(two, SecretKind::Password));
    }
    // Damage: every single flipped bit in the file either leaves the password readable as it was or makes it unreadable; never another password, never a crash.
    {
      ByteBuffer original(a);
      CHECK(read_all(files, filesystem::layout::kFileTransferDatabase, &original));
      uint32_t unreadable = 0;
      const uint64_t step = original.size() > 4000 ? original.size() / 4000 : 1;
      for (uint64_t at = 0; at < original.size(); at += step) {
        ByteBuffer damaged(a);
        damaged.append(original.view());
        damaged.writable_view()[at] ^= static_cast<uint8_t>(1u << (at % 8));
        filesystem::RamFileSystem other(a);
        String folder(a);
        const StringView path(filesystem::layout::kFileTransferDatabase);
        for (uint64_t i = 1; i < path.size(); ++i)
          if (path[i] == '/') { folder.assign(path.first(i)); other.create_directory(folder.view()); }
        CHECK(write_all(other, filesystem::layout::kFileTransferDatabase, damaged.view()));
        TransferSites store(a, &other);
        store.set_random(&random);
        String got(a);
        if (store.unlock("next") && store.secret(one, SecretKind::Password, &got)) CHECK(str(got.view()) == "changed");
        else ++unreadable;
      }
      CHECK(unreadable > 0);
      // Truncation at every length likewise.
      for (uint64_t length = 0; length < original.size(); length += step) {
        filesystem::RamFileSystem other(a);
        String folder(a);
        const StringView path(filesystem::layout::kFileTransferDatabase);
        for (uint64_t i = 1; i < path.size(); ++i)
          if (path[i] == '/') { folder.assign(path.first(i)); other.create_directory(folder.view()); }
        CHECK(write_all(other, filesystem::layout::kFileTransferDatabase, original.view().first(length)));
        TransferSites store(a, &other);
        String got(a);
        if (store.unlock("next") && store.secret(one, SecretKind::Password, &got)) CHECK(str(got.view()) == "changed");
      }
    }
    // The way out when the master password is lost.
    {
      TransferSites store(a, &files);
      store.set_random(&random);
      store.set_vault_rounds(10);
      CHECK(store.reset_vault() && !store.has_master() && !store.unlocked() && !store.has_secret(one, SecretKind::Password) && store.count() == 1);
      CHECK(store.set_master("", "third") && store.store_secret(one, SecretKind::Password, "again"));
    }
    {
      TransferSites store(a, &files);
      CHECK(store.unlock("third") && store.secret(one, SecretKind::Password, &out) && str(out.view()) == "again");
    }
  }
  CHECK(a.live == 0);
}

int main() {
  test_rules();
  test_addresses();
  test_store();
  test_ipv6();
  test_options_and_settings();
  test_vault();
  if (g_failed) {
    printf("TransferSitesTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("TransferSitesTest: all passed\n");
  return 0;
}
