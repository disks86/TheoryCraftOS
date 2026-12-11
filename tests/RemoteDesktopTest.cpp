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

// Remote Desktop (docs/RemoteDesktop.md): the window against docs/UserInterfaceGuidelines.md, working a VNC server of the test (RFB 3.8 with VNC
// authentication) the way a user does: the connection row, the password question, the picture, keys, the mouse, the clipboard both ways,
// Ctrl+Alt+Del, giving the keyboard back, disconnecting, and the messages when something goes wrong. A test of its own rather than a group
// of UiGuideTest: the session runs on a thread, so it is built with tests/HostThreads.cpp (real threads) instead of the kernel stubs.
#include <unistd.h>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeNet.hpp"
#include "UiGuide/Harness.hpp"
#include "Crypto/Crypto.hpp"
#include "Desktop/RemoteDesktop.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"

namespace {

struct RemoteRandom final : crypto::IRandom {
  uint64_t s = 0x9E3779B97F4A7C15ull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      s ^= s << 13;
      s ^= s >> 7;
      s ^= s << 17;
      b = static_cast<uint8_t>(s >> 24);
    }
    return true;
  }
};

// What the server saw, shared between the session's thread (the server runs inside the client's send()) and the test.
struct RemoteLog {
  std::mutex m;
  std::vector<uint32_t> keys;       // keysym | 0x80000000 when pressed
  std::vector<uint32_t> pointer;    // mask << 24 | x << 12 | y
  std::vector<std::string> cut;     // ClientCutText
  std::string to_send;              // what the server says at the client's next message (ServerCutText, Bell)
  int connections = 0, refused = 0;
  std::string password = "secret";
  uint32_t width = 64, height = 48;   // the server's screen (a DesktopSize update in to_send changes it)
  uint8_t leds = 0;                   // QEMU's LED state, sent with every full update when the client takes it (1 scroll, 2 num, 4 caps)
  void clear() {
    std::lock_guard<std::mutex> hold(m);
    keys.clear();
    pointer.clear();
    cut.clear();
  }
  // The server's desktop becomes `w` x `h`: a DesktopSize update at the client's next message (the client then asks for all of it again).
  void resize(uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> hold(m);
    width = w;
    height = h;
    const int32_t desktop_size = -223;
    const uint32_t e = static_cast<uint32_t>(desktop_size);
    to_send = {0, 0, 0, 1, 0, 0, 0, 0, static_cast<char>(w >> 8), static_cast<char>(w), static_cast<char>(h >> 8), static_cast<char>(h),
               static_cast<char>(e >> 24), static_cast<char>(e >> 16), static_cast<char>(e >> 8), static_cast<char>(e)};
  }
};

constexpr uint32_t kRemoteWidth = 64, kRemoteHeight = 48, kRemoteColor = 0x3366CC;
constexpr int32_t kLedEncoding = -261;

// An RFB 3.8 server with VNC authentication and a screen of one colour.
struct RemoteVncPeer final : fakenet::IPeer {
  RemoteLog& log;
  std::vector<uint8_t> in;
  int phase = 0;   // 0 version, 1 security type, 2 response, 3 ClientInit, 4 messages
  bool led_offered = false;   // the client's SetEncodings has QEMU's LED state
  uint8_t challenge[16];
  explicit RemoteVncPeer(RemoteLog& l) : log(l) {
    for (int i = 0; i < 16; ++i) challenge[i] = static_cast<uint8_t>(i * 29 + 7);
  }
  static void be16(std::vector<uint8_t>& o, uint32_t v) { o.insert(o.end(), {uint8_t(v >> 8), uint8_t(v)}); }
  static void be32(std::vector<uint8_t>& o, uint32_t v) { o.insert(o.end(), {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}); }
  void on_connect(std::vector<uint8_t>& out) override {
    std::lock_guard<std::mutex> hold(log.m);
    ++log.connections;
    const char* version = "RFB 003.008\n";
    out.insert(out.end(), version, version + 12);
  }
  bool response_ok(const uint8_t* response) {
    static const uint8_t mirror[16] = {0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE, 0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF};
    uint8_t key[8] = {}, want[16];
    for (size_t i = 0; i < 8 && i < log.password.size(); ++i) {
      const uint8_t c = static_cast<uint8_t>(log.password[i]);
      key[i] = static_cast<uint8_t>((mirror[c & 15] << 4) | mirror[c >> 4]);
    }
    crypto::Des des;
    des.set_key(key);
    des.encrypt_block(challenge, want);
    des.encrypt_block(challenge + 8, want + 8);
    return memcmp(want, response, 16) == 0;
  }
  bool on_data(const std::vector<uint8_t>& data, std::vector<uint8_t>& out) override {
    in.insert(in.end(), data.begin(), data.end());
    std::lock_guard<std::mutex> hold(log.m);
    for (;;) {
      size_t used = 0;
      if (phase == 0) {
        if (in.size() < 12) break;
        used = 12;
        out.insert(out.end(), {1, 2});   // one security type: VNC authentication
        phase = 1;
      } else if (phase == 1) {
        if (in.empty()) break;
        used = 1;
        if (in[0] != 2) return false;
        out.insert(out.end(), challenge, challenge + 16);
        phase = 2;
      } else if (phase == 2) {
        if (in.size() < 16) break;
        used = 16;
        if (!response_ok(in.data())) {
          ++log.refused;
          const char* reason = "Authentication failed";
          be32(out, 1);
          be32(out, static_cast<uint32_t>(strlen(reason)));
          out.insert(out.end(), reason, reason + strlen(reason));
          return false;
        }
        be32(out, 0);
        phase = 3;
      } else if (phase == 3) {
        if (in.empty()) break;
        used = 1;
        be16(out, log.width);
        be16(out, log.height);
        out.insert(out.end(), {32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0});
        const char* name = "test desktop";
        be32(out, static_cast<uint32_t>(strlen(name)));
        out.insert(out.end(), name, name + strlen(name));
        phase = 4;
      } else {
        if (in.empty()) break;
        const uint8_t type = in[0];
        if (type == 0) {   // SetPixelFormat
          if (in.size() < 20) break;
          used = 20;
        } else if (type == 2) {   // SetEncodings
          if (in.size() < 4) break;
          const size_t n = (size_t{in[2]} << 8) | in[3];
          if (in.size() < 4 + 4 * n) break;
          used = 4 + 4 * n;
          for (size_t i = 0; i < n; ++i) {
            const uint32_t e = (uint32_t{in[4 + 4 * i]} << 24) | (uint32_t{in[5 + 4 * i]} << 16) | (uint32_t{in[6 + 4 * i]} << 8) | in[7 + 4 * i];
            led_offered = led_offered || static_cast<int32_t>(e) == kLedEncoding;
          }
        } else if (type == 3) {   // FramebufferUpdateRequest: the whole screen when not incremental
          if (in.size() < 10) break;
          used = 10;
          if (!in[1]) {
            out.insert(out.end(), {0, 0});
            be16(out, led_offered ? 2 : 1);
            if (led_offered) {   // QEMU's LED state: a pseudo-rectangle and one byte
              be16(out, 0);
              be16(out, 0);
              be16(out, 0);
              be16(out, 0);
              be32(out, static_cast<uint32_t>(kLedEncoding));
              out.push_back(log.leds);
            }
            be16(out, 0);
            be16(out, 0);
            be16(out, log.width);
            be16(out, log.height);
            be32(out, 0);   // Raw
            for (uint32_t i = 0; i < log.width * log.height; ++i)
              out.insert(out.end(), {uint8_t(kRemoteColor), uint8_t(kRemoteColor >> 8), uint8_t(kRemoteColor >> 16), 0});
          }
        } else if (type == 4) {   // KeyEvent
          if (in.size() < 8) break;
          used = 8;
          const uint32_t keysym = (uint32_t{in[4]} << 24) | (uint32_t{in[5]} << 16) | (uint32_t{in[6]} << 8) | in[7];
          log.keys.push_back(keysym | (in[1] ? 0x80000000u : 0));
          // As QEMU does: a press of a lock key toggles that lock (and its LED, reported with the next full update).
          if (in[1]) log.leds ^= keysym == 0xFFE5u ? 4 : keysym == 0xFF7Fu ? 2 : keysym == 0xFF14u ? 1 : 0;
        } else if (type == 5) {   // PointerEvent
          if (in.size() < 6) break;
          used = 6;
          const uint32_t x = (uint32_t{in[2]} << 8) | in[3], y = (uint32_t{in[4]} << 8) | in[5];
          log.pointer.push_back((uint32_t{in[1]} << 24) | (x << 12) | y);
        } else if (type == 6) {   // ClientCutText
          if (in.size() < 8) break;
          const size_t n = (size_t{in[4]} << 24) | (size_t{in[5]} << 16) | (size_t{in[6]} << 8) | in[7];
          if (in.size() < 8 + n) break;
          used = 8 + n;
          log.cut.emplace_back(reinterpret_cast<const char*>(in.data() + 8), n);
        } else {
          return false;   // (nothing else was offered)
        }
        out.insert(out.end(), log.to_send.begin(), log.to_send.end());
        log.to_send.clear();
      }
      in.erase(in.begin(), in.begin() + static_cast<long>(used));
    }
    return true;
  }
};

uint64_t remote_test_clock(void*) { return 1800000000ull; }

// Runs the window's tick (which carries out what the session reported: the test's window has no handler threads) until `done`, for up to
// five seconds.
template <class Done>
bool remote_wait(desktop::RemoteDesktop& c, Done done) {
  for (int i = 0; i < 5000; ++i) {
    c.tick();
    if (done()) return true;
    usleep(1000);
  }
  c.tick();
  return done();
}

uint8_t remote_leds(RemoteLog& log) {
  std::lock_guard<std::mutex> hold(log.m);
  return log.leds;
}

bool remote_has_key(RemoteLog& log, uint32_t value) {
  std::lock_guard<std::mutex> hold(log.m);
  for (uint32_t k : log.keys)
    if (k == value) return true;
  return false;
}

bool remote_pressed(RemoteLog& log, uint32_t value) {
  std::lock_guard<std::mutex> hold(log.m);
  for (uint32_t p : log.pointer)
    if (p == value) return true;
  return false;
}

// A pointer event with a button held: something was clicked.
bool remote_any_button(RemoteLog& log) {
  std::lock_guard<std::mutex> hold(log.m);
  for (uint32_t p : log.pointer)
    if (p >> 24) return true;
  return false;
}

std::string read_text(filesystem::IFileSystem& fs, const char* path) {
  UniquePointer<filesystem::IFile> file;
  if (fs.open_file(StringView(path), filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) return std::string();
  std::string out(static_cast<size_t>(file->size()), '\0');
  uint64_t got = 0;
  if (!out.empty() && file->read(0, ByteView(reinterpret_cast<uint8_t*>(&out[0]), out.size()), &got) != filesystem::Status::Ok) return std::string();
  out.resize(static_cast<size_t>(got));
  return out;
}

bool write_text(filesystem::IFileSystem& fs, const char* path, const std::string& text) {
  UniquePointer<filesystem::IFile> file;
  uint64_t put = 0;
  return fs.open_file(StringView(path), filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok &&
         file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()), &put) == filesystem::Status::Ok && put == text.size();
}

ConstByteView text_bytes(const std::string& text) { return ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()); }

// What every decoded entry must be, whatever the file held.
bool settings_sane(const desktop::RemoteDesktopSettings& settings) {
  using desktop::RemoteDesktopSettings;
  if (settings.recent_count() > RemoteDesktopSettings::kMaxRecent) return false;
  for (uint32_t i = 0; i < settings.recent_count(); ++i) {
    const desktop::RemoteRecent* r = settings.recent(i);
    if (!r || r->computer.empty() || !RemoteDesktopSettings::storable(r->computer.view(), RemoteDesktopSettings::kMaxComputerBytes) ||
        !RemoteDesktopSettings::storable(r->user.view(), RemoteDesktopSettings::kMaxUserBytes) ||
        !RemoteDesktopSettings::storable(r->program.view(), RemoteDesktopSettings::kMaxProgramBytes) ||
        !RemoteDesktopSettings::storable(r->arguments.view(), RemoteDesktopSettings::kMaxArgumentsBytes) || (r->program.empty() && !r->arguments.empty()) ||
        (!r->program.empty() && r->protocol != network::remote::Protocol::Rdp))
      return false;
    for (uint32_t k = 0; k < i; ++k)
      if (settings.recent(k)->protocol == r->protocol && settings.recent(k)->computer.view().equals_ignore_case(r->computer.view()) &&
          settings.recent(k)->program.view().equals_ignore_case(r->program.view()))
        return false;
  }
  return true;
}

}  // namespace

// The settings file (desktop::RemoteDesktopSettings): what is kept and in what order, the texts that are refused, the file read back, a save
// cut short, and every truncation and bit flip of a file read without harm.
static void settings_file() {
  using desktop::RemoteDesktopSettings;
  using network::remote::Protocol;
  TestAllocator a;
  {
    RemoteDesktopSettings s(a);
    CHECK(s.recent_count() == 0 && !s.scaled());
    CHECK(s.add_recent(Protocol::Rdp, "server.test:3390", "CORP\\alice") && s.add_recent(Protocol::Vnc, "[::1]:5901", "") &&
          s.add_recent(Protocol::Rdp, "\xC3\xBCnic\xC3\xB6" "de.test", "bob"));
    CHECK(s.recent_count() == 3 && s.recent(0)->computer.equals("\xC3\xBCnic\xC3\xB6" "de.test") && s.recent(2)->computer.equals("server.test:3390") && !s.recent(3));
    // The same computer again (whatever the case) moves to the front with what was given now; another protocol is another entry.
    CHECK(s.add_recent(Protocol::Rdp, "SERVER.test:3390", "carol") && s.recent_count() == 3 && s.recent(0)->computer.equals("SERVER.test:3390") &&
          s.recent(0)->user.equals("carol"));
    CHECK(s.add_recent(Protocol::Vnc, "server.test:3390", "") && s.recent_count() == 4);
    // What cannot be kept: nothing changes.
    const char* bad[] = {"", "tab\there", "new\nline", "bell\x07", "over\xC0\x80long", "surrogate\xED\xA0\x80", "cut\xE2\x82", "c1\xC2\x85", "past\xF4\x90\x80\x80"};
    for (const char* text : bad) CHECK(!s.add_recent(Protocol::Vnc, text, ""));
    CHECK(!s.add_recent(Protocol::Vnc, "fine.test", "user\tname"));
    CHECK(!s.add_recent(Protocol::Vnc, StringView(std::string(301, 'x').c_str()), "") && s.add_recent(Protocol::Vnc, StringView(std::string(300, 'x').c_str()), ""));
    CHECK(s.recent_count() == 5);
    // At most ten, the oldest dropped.
    for (int i = 0; i < 12; ++i) CHECK(s.add_recent(Protocol::Vnc, StringView(("host" + std::to_string(i) + ".test").c_str()), ""));
    CHECK(s.recent_count() == RemoteDesktopSettings::kMaxRecent && s.recent(0)->computer.equals("host11.test") && s.recent(9)->computer.equals("host2.test"));
    s.set_scaled(true);

    // Round trip.
    ByteBuffer text(a);
    CHECK(s.encode(&text));
    const std::string encoded(reinterpret_cast<const char*>(text.view().data()), text.size());
    CHECK(encoded.rfind("TheoryCraftOS Remote Desktop settings 1\nview\tscaled\nrecent\tVNC\thost11.test\t\n", 0) == 0);
    RemoteDesktopSettings back(a);
    CHECK(back.decode(text.view()) && back.scaled() && back.recent_count() == 10);
    for (uint32_t i = 0; i < 10; ++i)
      CHECK(back.recent(i)->protocol == s.recent(i)->protocol && back.recent(i)->computer.equals(s.recent(i)->computer.view()) &&
            back.recent(i)->user.equals(s.recent(i)->user.view()));

    // Lines that are damaged are left out; the others count. Unknown keys are ignored, and so is a header that is not this one.
    const std::string mixed = std::string("TheoryCraftOS Remote Desktop settings 1\r\n") +
                              "recent\tRDP\tgood.test\talice\r\n"
                              "recent\tSSH\tbad-protocol.test\t\n"
                              "recent\tVNC\t\tempty-computer\n"
                              "recent\tVNC\ttoo.many\tfields\there\n"
                              "recent\tVNC\ttoo-few.test\n"
                              "recent\tVNC\tbad\x01" "char.test\t\n"
                              "recent\tRDP\tGOOD.test\tsecond\n"
                              "colour\tblue\n"
                              "view\tsideways\n"
                              "recent\tVNC\tvnc.test\t\n"
                              "view\tactual\n" +
                              std::string(700, 'z') + "\n";
    CHECK(back.decode(text_bytes(mixed)) && !back.scaled() && back.recent_count() == 2 && back.recent(0)->computer.equals("good.test") &&
          back.recent(0)->user.equals("alice") && back.recent(1)->computer.equals("vnc.test"));
    CHECK(!back.decode(text_bytes("TheoryCraftOS Remote Desktop settings 2\nrecent\tVNC\tvnc.test\t\n")) && back.recent_count() == 0);
    CHECK(!back.decode(text_bytes("")) && !back.decode(text_bytes(std::string(RemoteDesktopSettings::kMaxFileBytes + 1, '\n'))));
    std::string many = "TheoryCraftOS Remote Desktop settings 1\n";
    for (int i = 0; i < 40; ++i) many += "recent\tVNC\tm" + std::to_string(i) + ".test\t\n";
    CHECK(back.decode(text_bytes(many)) && back.recent_count() == 10 && back.recent(9)->computer.equals("m9.test"));

    // RemoteApp programs: an entry of their own for each program on a computer (the desktop of the same computer is another), RDP only, arguments
    // only with a program; kept on a "program" line with five fields.
    {
      RemoteDesktopSettings p(a);
      CHECK(p.add_recent(Protocol::Rdp, "apps.test", "alice") && p.add_recent(Protocol::Rdp, "apps.test", "alice", "||notepad", "C:\\notes.txt") &&
            p.add_recent(Protocol::Rdp, "apps.test", "alice", "C:\\Windows\\System32\\calc.exe", ""));
      CHECK(p.recent_count() == 3 && p.recent(0)->program.equals("C:\\Windows\\System32\\calc.exe") && p.recent(1)->arguments.equals("C:\\notes.txt") &&
            p.recent(2)->program.empty());
      CHECK(p.add_recent(Protocol::Rdp, "APPS.test", "bob", "||NOTEPAD", "") && p.recent_count() == 3 && p.recent(0)->user.equals("bob") &&
            p.recent(0)->arguments.empty());   // (the same program again: to the front, with what was given now)
      CHECK(!p.add_recent(Protocol::Vnc, "apps.test", "", "||notepad", "") && !p.add_recent(Protocol::Rdp, "apps.test", "", "", "args") &&
            !p.add_recent(Protocol::Rdp, "apps.test", "", "tab\there", "") && !p.add_recent(Protocol::Rdp, "apps.test", "", "||notepad", "new\nline") &&
            !p.add_recent(Protocol::Rdp, "apps.test", "", StringView(std::string(781, 'p').c_str()), "") && p.recent_count() == 3);
      ByteBuffer program_text(a);
      CHECK(p.encode(&program_text));
      const std::string program_encoded(reinterpret_cast<const char*>(program_text.view().data()), program_text.size());
      CHECK(program_encoded == "TheoryCraftOS Remote Desktop settings 1\nview\tactual\nprogram\tRDP\tAPPS.test\tbob\t||NOTEPAD\t\n"
                              "program\tRDP\tapps.test\talice\tC:\\Windows\\System32\\calc.exe\t\nrecent\tRDP\tapps.test\talice\n");
      RemoteDesktopSettings p2(a);
      CHECK(p2.decode(program_text.view()) && p2.recent_count() == 3 && p2.recent(0)->program.equals("||NOTEPAD") && p2.recent(2)->program.empty());
      const std::string damaged_programs = std::string("TheoryCraftOS Remote Desktop settings 1\n") +
                                           "program\tVNC\tvnc.test\t\t||x\t\n"            // (not RDP)
                                           "program\tRDP\tfew.test\talice\t||x\n"           // (four fields)
                                           "program\tRDP\tempty.test\talice\t\targs\n"     // (no program)
                                           "program\tRDP\tmany.test\talice\t||x\ta\tb\n"  // (six fields)
                                           "program\tRDP\tgood.test\t\t||word\t/n\n";
      CHECK(p2.decode(text_bytes(damaged_programs)) && p2.recent_count() == 1 && p2.recent(0)->computer.equals("good.test") && p2.recent(0)->program.equals("||word") &&
            p2.recent(0)->arguments.equals("/n"));
      bool program_sane = true;
      for (size_t n = 0; n <= program_encoded.size(); ++n) {
        RemoteDesktopSettings cut(a);
        (void)cut.decode(text_bytes(program_encoded.substr(0, n)));
        program_sane &= settings_sane(cut);
      }
      std::string flipped_programs = program_encoded;
      for (size_t i = 0; i < flipped_programs.size(); ++i) {
        for (int bit = 0; bit < 8; ++bit) {
          flipped_programs[i] = static_cast<char>(program_encoded[i] ^ (1 << bit));
          RemoteDesktopSettings damaged(a);
          (void)damaged.decode(text_bytes(flipped_programs));
          program_sane &= settings_sane(damaged);
        }
        flipped_programs[i] = program_encoded[i];
      }
      CHECK(program_sane);
    }

    // Cut short anywhere, and every bit of it flipped: read without harm, and what is read is something that could have been saved.
    bool sane = true;
    for (size_t n = 0; n <= encoded.size(); ++n) {
      RemoteDesktopSettings cut(a);
      (void)cut.decode(text_bytes(encoded.substr(0, n)));
      sane &= settings_sane(cut);
    }
    CHECK(sane);
    std::string flipped = encoded;
    for (size_t i = 0; i < flipped.size(); ++i) {
      for (int bit = 0; bit < 8; ++bit) {
        flipped[i] = static_cast<char>(encoded[i] ^ (1 << bit));
        RemoteDesktopSettings damaged(a);
        (void)damaged.decode(text_bytes(flipped));
        sane &= settings_sane(damaged);
      }
      flipped[i] = encoded[i];
    }
    CHECK(sane);

    // The file: saved and read back; saved again over it; a save cut short before the new file took the old one's place is read from the
    // new one; nothing there is no settings.
    filesystem::RamFileSystem files(a);
    RemoteDesktopSettings loaded(a);
    CHECK(!loaded.load(files) && loaded.recent_count() == 0);
    CHECK(s.save(files) && loaded.load(files) && loaded.recent_count() == 10 && loaded.scaled());
    s.clear_recent();
    s.set_scaled(false);
    CHECK(s.add_recent(Protocol::Rdp, "only.test", "") && s.save(files) && loaded.load(files) && loaded.recent_count() == 1 && !loaded.scaled());
    CHECK(read_text(files, filesystem::layout::kRemoteDesktopSettings) == "TheoryCraftOS Remote Desktop settings 1\nview\tactual\nrecent\tRDP\tonly.test\t\n");
    CHECK(read_text(files, filesystem::layout::kRemoteDesktopSettingsNew).empty());
    CHECK(files.remove(filesystem::layout::kRemoteDesktopSettings) == filesystem::Status::Ok);
    CHECK(write_text(files, filesystem::layout::kRemoteDesktopSettingsNew, "TheoryCraftOS Remote Desktop settings 1\nrecent\tVNC\tleft.test\tme\n"));
    CHECK(loaded.load(files) && loaded.recent_count() == 1 && loaded.recent(0)->computer.equals("left.test"));
    CHECK(s.save(files) && loaded.load(files) && loaded.recent(0)->computer.equals("only.test"));   // (the leftover is replaced)
    CHECK(write_text(files, filesystem::layout::kRemoteDesktopSettings, std::string("TheoryCraftOS Remote Desktop settings 1\n") + std::string(RemoteDesktopSettings::kMaxFileBytes, ' ')));
    CHECK(!loaded.load(files) && loaded.recent_count() == 0);   // (too large: not read)
  }
  CHECK(a.live == 0);
}

static void ui_guide_remote() {
  using desktop::RemoteDesktop;
  using network::remote::SessionState;
  TestAllocator a;
  {
    RemoteLog log;
    fakenet::FakeNetwork net(a);
    net.serve("vnc.test:5900", [&log] { return std::make_unique<RemoteVncPeer>(log); });
    RemoteRandom random;
    network::remote::SessionEnvironment env;
    env.network = &net;
    env.random = &random;
    env.unix_seconds = remote_test_clock;

    Screen screen(a, 1200, 800);
    Theme theme;
    Window w(a, screen.renderer, theme, {1200, 800});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    kernel::Clipboard clipboard(a);
    filesystem::RamFileSystem files(a);
    RemoteDesktop c(a);
    c.set_notices(&notices);
    c.set_system_clipboard(&clipboard);
    c.set_environment(&env);
    c.set_file_system(&files);   // (nothing saved yet: no recent connections, the actual size)
    CHECK(mgr.add_window(&c));
    w.layout();
    w.render();
    MenuBar& bar = c.menu_bar();

    // The menu bar (section 8): the standard order, access keys, About last. Nothing connected: what needs a session is disabled (5.4).
    CHECK(standard_menu_order(bar) && menus_have_access_keys(c, bar) && help_menu_ends_in_about(bar, "Remote Desktop"));
    CHECK(c.title().equals("Remote Desktop") && c.status_label().text().equals("Not connected."));
    bar.open_menu(0);
    w.close_popup();
    CHECK(!c.disconnect_button().enabled() && !bar.find_item("File", "Disconnect")->enabled() && !bar.find_item("File", "Reconnect")->enabled());
    CHECK(!bar.find_item("Keyboard", "Send Ctrl+Alt+Del")->enabled() && !bar.find_item("Keyboard", "Release Keyboard")->enabled() &&
          !bar.find_item("View", "Refresh Screen")->enabled());
    CHECK(bar.find_item("Options", "Share Clipboard")->checked() && !bar.find_item("Options", "View Only")->checked());
    CHECK(!bar.find_item("File", "Clear Recent Connections")->enabled() && bar.find_item("View", "Actual Size")->checked() &&
          bar.find_item("View", "Actual Size")->radio && !bar.find_item("View", "Scale to Window")->checked() && !c.scaled());
    CHECK(c.horizontal_scroll_bar().visible() && c.vertical_scroll_bar().visible());
    CHECK(choose(w, bar, "Help", "About Remote Desktop") && notices.showing());
    press(w, key::kEnter);
    CHECK(!notices.showing());

    // The devices the remote computer may use: its sound plays here and the printers are offered; the microphone and the Desktop folder only
    // when asked for (privacy). A change applies at the next connection, and the status bar says so.
    CHECK(bar.find_item("Options", "Play Remote Sound")->checked() && bar.find_item("Options", "Share Printers")->checked());
    CHECK(!bar.find_item("Options", "Use Microphone")->checked() && !bar.find_item("Options", "Share Desktop Folder")->checked());
    CHECK(c.sound_played() && c.printers_shared() && !c.microphone_used() && !c.desktop_shared());
    CHECK(choose(w, bar, "Options", "Share Desktop Folder") && c.desktop_shared() && bar.find_item("Options", "Share Desktop Folder")->checked());
    CHECK(c.status_label().text().contains("Desktop folder") && c.status_label().text().contains("next connection"));
    CHECK(choose(w, bar, "Options", "Use Microphone") && c.microphone_used() && c.status_label().text().contains("microphone"));
    CHECK(choose(w, bar, "Options", "Play Remote Sound") && !c.sound_played() && !bar.find_item("Options", "Play Remote Sound")->checked());
    CHECK(c.status_label().text().contains("does not play") && c.status_label().text().contains("next connection"));
    CHECK(choose(w, bar, "Options", "Share Printers") && !c.printers_shared() && c.status_label().text().contains("not offered"));
    CHECK(bar.find_item("Options", "Share Smart Cards")->checked() && c.smart_cards_shared());
    CHECK(choose(w, bar, "Options", "Share Smart Cards") && !c.smart_cards_shared() && !bar.find_item("Options", "Share Smart Cards")->checked());
    CHECK(choose(w, bar, "Options", "Share Smart Cards") && c.smart_cards_shared());
    CHECK(choose(w, bar, "Options", "Play Remote Sound") && c.sound_played());
    // The serial and parallel ports only when asked for (off by default), and off again.
    CHECK(!c.ports_shared() && !bar.find_item("Options", "Share Serial Ports")->checked());
    CHECK(choose(w, bar, "Options", "Share Serial Ports") && c.ports_shared() && bar.find_item("Options", "Share Serial Ports")->checked());
    CHECK(c.status_label().text().contains("serial and parallel ports") && c.status_label().text().contains("next connection"));
    CHECK(choose(w, bar, "Options", "Share Serial Ports") && !c.ports_shared() && c.status_label().text().contains("not offered"));

    // The labels of the connection row carry access keys (Alt+C: the Computer box). Enter there with nothing typed says what is missing; so
    // does a port that cannot be (an error message, and the status bar).
    alt(w, 'c');
    CHECK(w.focus() == &c.computer_box());
    press(w, key::kEnter);
    CHECK(notices.showing() && !c.session() && net.connect_count() == 0);
    press(w, key::kEnter);
    CHECK(!notices.showing());
    c.computer_box().set_text("vnc.test:99999");
    w.set_focus(&c.computer_box());
    press(w, key::kEnter);
    CHECK(notices.showing() && c.status_label().text().contains("65535") && net.connect_count() == 0);
    press(w, key::kEnter);

    // VNC to vnc.test. The server asks for its password: the question is a dialog, and the session waits for it.
    c.protocol_box().set_selected_index(1);
    c.computer_box().set_text("vnc.test");
    w.set_focus(&c.computer_box());
    press(w, key::kEnter);
    desktop::CredentialsDialog& ask = c.credentials_dialog();
    if (!remote_wait(c, [&] { return ask.showing(); })) {
      CHECK(!"the password question was not shown");
      String status(a);
      (void)status.assign(c.status_label().text());
      printf("  status: %.*s; session %d, state %d, error %d, notice %d, connects:", static_cast<int>(status.size()), status.data(), c.session() != nullptr,
             c.session() ? static_cast<int>(c.session()->state()) : -1, c.session() ? static_cast<int>(c.session()->error()) : -1, notices.showing());
      for (const std::string& where : net.connects) printf(" %s", where.c_str());
      printf("\n");
    }
    CHECK(c.disconnect_button().enabled() && c.status_label().text().contains("vnc.test"));
    ask.password_box().set_text("wrong");
    click_center(w, ask.ok_button());
    // A refused password closes the connection; the session asks again, saying the last one was not accepted.
    auto report = [&](const char* where) {
      String status(a);
      (void)status.assign(c.status_label().text());
      printf("  %s: status \"%.*s\"; session %d, state %d, error %d, notice %d, question %d, refused %d, connections %d\n", where, static_cast<int>(status.size()),
             status.data(), c.session() != nullptr, c.session() ? static_cast<int>(c.session()->state()) : -1,
             c.session() ? static_cast<int>(c.session()->error()) : -1, notices.showing(), ask.showing(), log.refused, log.connections);
    };
    if (!remote_wait(c, [&] { return log.refused == 1 && ask.showing(); })) {
      CHECK(!"the password question was not asked again");
      report("after a wrong password");
    }
    ask.password_box().set_text("secret");
    click_center(w, ask.ok_button());
    CHECK(remote_wait(c, [&] { return c.session() && c.session()->state() == SessionState::Connected && c.status_label().text().equals("Connected to vnc.test."); }));
    CHECK(c.title().equals("vnc.test - Remote Desktop"));
    // (the options chosen above are kept for the connections that follow)
    CHECK(c.sound_played() && c.microphone_used() && c.desktop_shared() && !c.printers_shared());
    // The connection is remembered (the protocol, the computer, the user name - never the password).
    CHECK(c.settings().recent_count() == 1 && c.settings().recent(0)->computer.equals("vnc.test") &&
          c.settings().recent(0)->protocol == network::remote::Protocol::Vnc && c.settings().recent(0)->user.empty());
    {
      const std::string saved = read_text(files, filesystem::layout::kRemoteDesktopSettings);
      CHECK(saved.find("recent\tVNC\tvnc.test\t\n") != std::string::npos && saved.find("secret") == std::string::npos);
    }
    CHECK(w.focus() == &c.screen());   // (the keyboard goes to the remote computer at once)
    CHECK(c.security_label().text().contains("Security:"));
    // An expired password (RDP's NLA, the domain can change it), asked while a session is open: the sign-in dialog as Change Password. Two
    // different passwords are refused in the dialog itself; the domain's refusal comes back in its note; a good one is the answer; Cancel gives none.
    {
      desktop::CredentialsDialog& ask = c.credentials_dialog();
      std::string refusal;
      auto question = [&](const char* why, bool* answered, std::string* got) {
        return std::thread([&c, why, answered, got, &a] {
          String out(a);
          const network::remote::PasswordChangeQuestion q{StringView("alice"), StringView("CORP"), StringView(why)};
          *answered = c.session_questions().ask_new_password(q, &out);
          got->assign(out.view().data(), out.size());
        });
      };
      bool answered = false;
      std::string got;
      const std::string user_before(c.user_box().text().data(), c.user_box().text().size());
      std::thread t = question("", &answered, &got);
      CHECK(remote_wait(c, [&] { return ask.showing(); }));
      CHECK(ask.title().equals("Change Password") && ask.heading_label().text().contains("CORP\\alice") && ask.note().contains("twice"));
      CHECK(w.focus() == &ask.user_box() && ask.user_box().password() && ask.password_box().password());
      type_text(w, "Sh0rt!");
      press(w, key::kTab);
      type_text(w, "Sh0rt?");
      press(w, key::kEnter);
      CHECK(ask.showing() && ask.note().contains("not the same") && ask.user_box().text().empty());
      type_text(w, "Sh0rt!");
      press(w, key::kTab);
      type_text(w, "Sh0rt!");
      press(w, key::kEnter);
      t.join();
      CHECK(answered && got == "Sh0rt!" && !ask.showing() && ask.user_box().text().empty() && ask.password_box().text().empty());
      CHECK(c.user_box().text().equals(StringView(user_before.data(), user_before.size())));   // (the answer is not a user name)
      // The domain refused it: asked again, saying why.
      const char* why = "The domain did not accept the new password. Use at least 8 characters. Mix three of: capital letters, small letters, digits, symbols; leave out your name.";
      t = question(why, &answered, &got);
      CHECK(remote_wait(c, [&] { return ask.showing(); }));
      CHECK(ask.note().equals(why) && ask.note_lines() >= 2 && ask.note_label().text().starts_with("The domain"));
      type_text(w, "L0nger-Passw0rd");
      press(w, key::kTab);
      type_text(w, "L0nger-Passw0rd");
      click_center(w, ask.ok_button());
      t.join();
      CHECK(answered && got == "L0nger-Passw0rd");
      // Cancelled: no answer.
      t = question("", &answered, &got);
      CHECK(remote_wait(c, [&] { return ask.showing(); }));
      press(w, key::kEscape);
      t.join();
      CHECK(!answered && !ask.showing());
      w.set_focus(&c.screen());
    }

    bar.open_menu(0);
    w.close_popup();
    CHECK(bar.find_item("File", "Disconnect")->enabled() && bar.find_item("Keyboard", "Send Ctrl+Alt+Del")->enabled() && bar.find_item("View", "Refresh Screen")->enabled());

    // The picture: the server's colour at the top left of the screen view, the dark backdrop beyond it.
    CHECK(remote_wait(c, [&] {
      w.render();
      const Point o = c.screen().window_origin();
      return (screen.px(o.x + 5, o.y + 5) & 0xFFFFFF) == kRemoteColor;
    }));
    {
      const Point o = c.screen().window_origin();
      CHECK((screen.px(o.x + static_cast<int32_t>(kRemoteWidth) + 20, o.y + 5) & 0xFFFFFF) != kRemoteColor);
    }

    // Keys while the screen has the focus: presses and releases, Tab included (it does not move the focus here).
    log.clear();
    auto raw = [&](uint8_t usage, bool pressed, uint8_t modifiers = 0) {
      KeyArgs k;
      k.usage = usage;
      k.modifiers = modifiers;
      k.character = hardware::key_to_ascii(usage, modifiers);
      return w.raw_key(k, pressed);
    };
    CHECK(raw(key::kA, true) && raw(key::kA, false) && raw(key::kTab, true) && raw(key::kTab, false));
    CHECK(w.focus() == &c.screen());
    CHECK(remote_wait(c, [&] { return remote_has_key(log, 'a' | 0x80000000u) && remote_has_key(log, 'a') && remote_has_key(log, 0xFF09u | 0x80000000u) && remote_has_key(log, 0xFF09u); }));

    // The mouse: a click on the screen is a press and a release at that pixel of the remote screen.
    {
      const Point o = c.screen().window_origin();
      click(w, o.x + 10, o.y + 7);
      CHECK(remote_wait(c, [&] {
        std::lock_guard<std::mutex> hold(log.m);
        bool down = false, up = false;
        for (uint32_t p : log.pointer) {
          down = down || p == ((1u << 24) | (10u << 12) | 7u);
          up = up || (down && p == ((10u << 12) | 7u));
        }
        return down && up;
      }));
    }

    // Scale to Window, by its shortcut while the screen has the keyboard (the key is not sent): the picture as large as fits with its shape
    // kept, centred, the letterbox in the theme's backdrop, no scroll bars.
    log.clear();
    const uint8_t ctrl_alt = modifier::kLeftControl | modifier::kLeftAlt;
    CHECK(raw(key::kPageDown, true, ctrl_alt) && raw(key::kPageDown, false, ctrl_alt));
    CHECK(c.scaled() && !c.horizontal_scroll_bar().visible() && !c.vertical_scroll_bar().visible());
    CHECK(!remote_has_key(log, 0xFF56u | 0x80000000u) && !remote_has_key(log, 0xFF56u));
    bar.open_menu(1);
    w.close_popup();
    CHECK(bar.find_item("View", "Scale to Window")->checked() && !bar.find_item("View", "Actual Size")->checked());
    w.render();
    const Rect2D view = c.screen().bounds();
    Rect2D pic = c.screen().picture_rect();
    const Point so = c.screen().window_origin();
    CHECK(pic.width > kRemoteWidth && pic.height > kRemoteHeight && (pic.width == view.width || pic.height == view.height));
    CHECK(pic.width * kRemoteHeight <= (pic.height + 1) * kRemoteWidth && pic.height * kRemoteWidth <= (pic.width + 1) * kRemoteHeight);   // (4:3)
    CHECK(pic.x == static_cast<int32_t>(view.width - pic.width) / 2 && pic.y == static_cast<int32_t>(view.height - pic.height) / 2);
    CHECK((screen.px(so.x + pic.x + static_cast<int32_t>(pic.width) / 2, so.y + pic.y + static_cast<int32_t>(pic.height) / 2) & 0xFFFFFF) == kRemoteColor);
    // (corners inside the focus frame drawn around the screen)
    CHECK((screen.px(so.x + pic.x + 4, so.y + pic.y + 4) & 0xFFFFFF) == kRemoteColor &&
          (screen.px(so.x + pic.x + static_cast<int32_t>(pic.width) - 5, so.y + pic.y + 4) & 0xFFFFFF) == kRemoteColor);
    CHECK(pic.x > 2);   // (a 4:3 screen in this wider view: bars left and right)
    CHECK((screen.px(so.x + pic.x / 2, so.y + pic.y + static_cast<int32_t>(pic.height) / 2) & 0xFFFFFF) == (theme.shadow & 0xFFFFFF));
    // The mouse maps back to the remote screen's pixels: a click on what shows remote pixel (10, 7) is a click at (10, 7).
    {
      const int32_t vx = pic.x + static_cast<int32_t>((2 * 10 + 1) * pic.width / (2 * kRemoteWidth));
      const int32_t vy = pic.y + static_cast<int32_t>((2 * 7 + 1) * pic.height / (2 * kRemoteHeight));
      int32_t rx = -1, ry = -1;
      CHECK(c.screen().to_remote(vx, vy, &rx, &ry) && rx == 10 && ry == 7);
      CHECK(c.screen().to_remote(pic.x + static_cast<int32_t>(pic.width) - 1, pic.y + static_cast<int32_t>(pic.height) - 1, &rx, &ry) &&
            rx == static_cast<int32_t>(kRemoteWidth) - 1 && ry == static_cast<int32_t>(kRemoteHeight) - 1);
      CHECK(!c.screen().to_remote(pic.x - 1, vy, &rx, &ry) && rx == 0 && ry == 7);   // (the letterbox: the nearest edge)
      click(w, so.x + vx, so.y + vy);
      CHECK(remote_wait(c, [&] { return remote_pressed(log, (1u << 24) | (10u << 12) | 7u) && remote_pressed(log, (10u << 12) | 7u); }));
      // A click in the letterbox goes nowhere.
      for (int i = 0; i < 20; ++i) c.tick();
      log.clear();
      click(w, so.x + 1, so.y + vy);
      w.mouse_wheel(so.x + 1, so.y + vy, 1);
      for (int i = 0; i < 50; ++i) {
        c.tick();
        usleep(1000);
      }
      CHECK(!remote_any_button(log));
    }
    // The view is remembered: another window (or the next run) starts scaled.
    CHECK(read_text(files, filesystem::layout::kRemoteDesktopSettings).find("view\tscaled\n") != std::string::npos);
    {
      RemoteDesktop other(a);
      other.set_file_system(&files);
      CHECK(other.scaled() && other.settings().recent_count() == 1);
    }

    // The lock keys: when the screen gets the keyboard, the remote computer's are brought in line with this keyboard's (QEMU's LED state
    // tells the client what the server's locks are; here Caps Lock and Num Lock are on, so Caps Lock at least is pressed: Num Lock may
    // already be on from the sync when the connection was made).
    w.set_lock_keys(hardware::lock_key::kCapsLock | hardware::lock_key::kNumLock);
    CHECK(raw(0x4A, true, ctrl_alt) && w.focus() == &c.computer_box());   // (Ctrl+Alt+Home: the keyboard back)
    log.clear();
    CHECK(choose(w, bar, "View", "Remote Screen") && w.focus() == &c.screen());
    CHECK(remote_wait(c, [&] { return remote_has_key(log, 0xFFE5u | 0x80000000u) && remote_has_key(log, 0xFFE5u) && remote_leds(log) == (4 | 2); }));
    CHECK(!remote_has_key(log, 0xFF14u | 0x80000000u));   // (Scroll Lock is off on both)
    w.set_lock_keys(hardware::lock_key::kInitial);

    // By the keyboard alone through the View menu (from the Computer box): Alt+V, then A (Actual Size) or S (Scale to Window); and the
    // shortcuts from there too.
    CHECK(raw(0x4A, true, ctrl_alt) && w.focus() == &c.computer_box());
    alt(w, 'v');
    CHECK(bar.open_menu_index() == 1);
    press(w, key::kA);
    CHECK(!c.scaled() && c.horizontal_scroll_bar().visible() && w.popup() == nullptr);
    alt(w, 'v');
    press(w, static_cast<uint8_t>(key::kA + ('s' - 'a')));
    CHECK(c.scaled() && !c.horizontal_scroll_bar().visible());
    press(w, key::kPageUp, ctrl_alt);
    CHECK(!c.scaled());
    press(w, key::kPageDown, ctrl_alt);
    CHECK(c.scaled() && w.focus() == &c.computer_box());
    CHECK(choose(w, bar, "View", "Remote Screen") && w.focus() == &c.screen());

    // The remote desktop changes its size while scaled: the picture takes the new shape (128 x 48, wider than the view's).
    log.resize(128, 48);
    w.mouse_move(so.x + pic.x + 5, so.y + pic.y + 5);   // (the server answers when the client says something)
    CHECK(remote_wait(c, [&] {
      w.render();
      const Rect2D p = c.screen().picture_rect();
      network::remote::RemoteFramebuffer& fb = c.session()->framebuffer();
      uint32_t fw = 0;
      {
        kernel::ScopedMutex hold(fb.mutex());
        fw = fb.width();
      }
      return fw == 128 && p.width == view.width && p.height < view.height && p.y > 0 &&
             (screen.px(so.x + p.x + static_cast<int32_t>(p.width) / 2, so.y + p.y + static_cast<int32_t>(p.height) / 2) & 0xFFFFFF) == kRemoteColor;
    }));
    pic = c.screen().picture_rect();
    CHECK(pic.height * 128 <= (pic.width + 1) * 48 && pic.width * 48 <= (pic.height + 1) * 128 && pic.x == 0);
    CHECK((screen.px(so.x + 5, so.y + pic.y / 2) & 0xFFFFFF) == (theme.shadow & 0xFFFFFF));   // (now the bars are above and below)
    // Back to the actual size, by the shortcut.
    CHECK(raw(key::kPageUp, true, ctrl_alt) && !c.scaled() && c.vertical_scroll_bar().visible());
    CHECK(read_text(files, filesystem::layout::kRemoteDesktopSettings).find("view\tactual\n") != std::string::npos);

    // Ctrl+Alt+Del from the Keyboard menu.
    log.clear();
    CHECK(choose(w, bar, "Keyboard", "Send Ctrl+Alt+Del"));
    CHECK(remote_wait(c, [&] { return remote_has_key(log, 0xFFFFu | 0x80000000u) && remote_has_key(log, 0xFFFFu) && remote_has_key(log, 0xFFE3u | 0x80000000u); }));

    // The clipboard both ways: text copied here goes to the server; text the server sends lands on this computer's clipboard (and is not
    // sent back).
    CHECK(clipboard.set_text("copied here"));
    CHECK(remote_wait(c, [&] {
      std::lock_guard<std::mutex> hold(log.m);
      return log.cut.size() == 1 && log.cut[0] == "copied here";
    }));
    {
      std::lock_guard<std::mutex> hold(log.m);
      const char* text = "from the server";
      log.to_send = {3, 0, 0, 0, 0, 0, 0, static_cast<char>(strlen(text))};
      log.to_send += text;
      log.to_send.push_back(2);   // and the bell
    }
    {
      const Point o = c.screen().window_origin();
      w.mouse_move(o.x + 3, o.y + 3);   // (the server answers when the client says something)
    }
    String text(a);
    CHECK(remote_wait(c, [&] { return clipboard.get_text(&text) && text.view().equals("from the server"); }));
    CHECK(remote_wait(c, [&] { return c.status_label().text().contains("bell"); }));
    for (int i = 0; i < 20; ++i) c.tick();
    {
      std::lock_guard<std::mutex> hold(log.m);
      CHECK(log.cut.size() == 1);
    }

    // Ctrl+Alt+Home gives the keyboard back: the focus goes to the Computer box, and the keys held there are let go on the remote computer.
    log.clear();
    CHECK(raw(key::kLeftShift, true, modifier::kLeftShift));
    CHECK(raw(0x4A, true, modifier::kLeftControl | modifier::kLeftAlt | modifier::kLeftShift));
    CHECK(w.focus() == &c.computer_box() && c.status_label().text().contains("keyboard"));
    CHECK(remote_wait(c, [&] { return remote_has_key(log, 0xFFE1u | 0x80000000u) && remote_has_key(log, 0xFFE1u); }));
    CHECK(!raw(static_cast<uint8_t>(key::kA + 1), true));   // (the Computer box does not take raw keys)
    CHECK(choose(w, bar, "View", "Remote Screen") && w.focus() == &c.screen());

    // Disconnect: the status says so; it is no error, so no message.
    click_center(w, c.disconnect_button());
    CHECK(remote_wait(c, [&] { return c.status_label().text().equals("Disconnected from vnc.test."); }));
    CHECK(!notices.showing() && !c.disconnect_button().enabled() && w.focus() != &c.screen());
    bar.open_menu(0);
    w.close_popup();
    CHECK(bar.find_item("File", "Reconnect")->enabled() && !bar.find_item("File", "Disconnect")->enabled());

    // Reconnect (to the computer last connected to); saying no to the password question ends it without a message.
    const int before = log.connections;
    CHECK(choose(w, bar, "File", "Reconnect"));
    CHECK(remote_wait(c, [&] { return ask.showing(); }));
    CHECK(log.connections == before + 1);
    click_center(w, ask.cancel_button());
    CHECK(remote_wait(c, [&] { return c.session() && c.session()->state() == SessionState::Disconnected; }));
    for (int i = 0; i < 5; ++i) c.tick();
    CHECK(!notices.showing());

    // The recent connections on the File menu, numbered: its digit (by the keyboard alone: Alt+F, 1) fills the row and connects.
    bar.open_menu(0);
    w.close_popup();
    CHECK(bar.find_item("File", "1 vnc.test (VNC)") && bar.find_item("File", "Clear Recent Connections")->enabled());
    CHECK(menus_have_access_keys(c, bar));
    {
      const int connections = log.connections;
      c.computer_box().set_text("elsewhere.test");
      c.protocol_box().set_selected_index(0);
      w.set_focus(&c.computer_box());
      alt(w, 'f');
      CHECK(bar.open_menu_index() == 0);
      press(w, key::k1);
      CHECK(remote_wait(c, [&] { return ask.showing(); }));
      CHECK(log.connections == connections + 1 && c.computer_box().text().equals("vnc.test") && c.protocol_box().selected_index() == 1);
      ask.password_box().set_text("secret");
      click_center(w, ask.ok_button());
      CHECK(remote_wait(c, [&] { return c.session() && c.session()->state() == SessionState::Connected; }));
      CHECK(c.settings().recent_count() == 1);   // (the same computer: still one)
      click_center(w, c.disconnect_button());
      CHECK(remote_wait(c, [&] { return c.session()->state() == SessionState::Disconnected; }));
    }
    // Clear Recent Connections asks first, and its default (Enter) keeps them; Clear empties the list (and the file).
    {
      MessageDialog& q = c.clear_recent_question();
      CHECK(choose(w, bar, "File", "Clear Recent Connections") && q.showing() && q.default_choice() == MessageDialog::Choice::Decline);
      press(w, key::kEnter);
      CHECK(!q.showing() && c.settings().recent_count() == 1);
      CHECK(choose(w, bar, "File", "Clear Recent Connections") && q.showing());
      click_center(w, q.accept_button());
      CHECK(!q.showing() && c.settings().recent_count() == 0);
      bar.open_menu(0);
      w.close_popup();
      CHECK(!bar.find_item("File", "1 vnc.test (VNC)") && !bar.find_item("File", "Clear Recent Connections")->enabled());
      CHECK(read_text(files, filesystem::layout::kRemoteDesktopSettings).find("recent") == std::string::npos);
    }

    // A computer that cannot be reached: an error message that says what happened and what to do.
    c.computer_box().set_text("nowhere.test");
    w.set_focus(&c.computer_box());
    press(w, key::kEnter);
    CHECK(remote_wait(c, [&] { return notices.showing(); }));
    CHECK(c.status_label().text().contains("Could not connect to nowhere.test") && c.status_label().text().contains("Check"));
    press(w, key::kEnter);

    // Closing the window ends the session.
    CHECK(c.close_requested() && !c.session());
    mgr.remove_window(&c);
  }
  CHECK(a.live == 0);
}

// File > Start Remote Program... (RemoteApp): disabled where no desktop takes the program's windows; the dialog's Tab order, its checks (the computer,
// then the program, each with the focus put in its box), Escape; a start hands the connection's model to the desktop, which gets it back when the
// connection ends (here a computer that cannot be reached); a desktop with no room left refuses it with a message.
struct FakeAppDesktop final : desktop::IRemoteAppDesktop {
  int shown = 0, hidden = 0;
  bool room = true;
  network::remote::rdp::RemoteApps* apps = nullptr;
  bool show_remote_apps(network::remote::rdp::RemoteApps& a) override {
    if (!room) return false;
    ++shown, apps = &a;
    return true;
  }
  void hide_remote_apps(network::remote::rdp::RemoteApps& a) override {
    if (&a == apps) ++hidden, apps = nullptr;
  }
  void remote_apps_area(uint32_t* width, uint32_t* height) override { *width = 1024, *height = 700; }
};

static void remote_program() {
  using desktop::RemoteDesktop;
  using network::remote::SessionState;
  TestAllocator a;
  {
    fakenet::FakeNetwork net(a);   // (nothing listens: the computer cannot be reached)
    RemoteRandom random;
    network::remote::SessionEnvironment env;
    env.network = &net;
    env.random = &random;
    env.unix_seconds = remote_test_clock;
    Screen screen(a, 1200, 800);
    Theme theme;
    Window w(a, screen.renderer, theme, {1200, 800});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    filesystem::RamFileSystem files(a);
    RemoteDesktop c(a);
    c.set_notices(&notices);
    c.set_environment(&env);
    c.set_file_system(&files);
    CHECK(mgr.add_window(&c));
    w.layout();
    w.render();
    MenuBar& bar = c.menu_bar();
    bar.open_menu(0);
    w.close_popup();
    CHECK(bar.find_item("File", "Start Remote Program...") && !bar.find_item("File", "Start Remote Program...")->enabled());
    CHECK(!c.connect_program("apps.test", "alice", "||notepad", "", "") && notices.showing() && !c.session());
    press(w, key::kEnter);

    FakeAppDesktop fake;
    c.set_remote_app_desktop(&fake);
    bar.open_menu(0);
    w.close_popup();
    CHECK(bar.find_item("File", "Start Remote Program...")->enabled());
    desktop::RemoteProgramDialog& d = c.program_dialog();
    CHECK(choose(w, bar, "File", "Start Remote Program...") && d.showing() && w.focus() == &d.computer_box());
    // Tab: computer, user, program, arguments, folder, Start, Cancel.
    press(w, key::kTab);
    CHECK(w.focus() == &d.user_box());
    press(w, key::kTab);
    CHECK(w.focus() == &d.program_box());
    press(w, key::kTab);
    CHECK(w.focus() == &d.arguments_box());
    press(w, key::kTab);
    CHECK(w.focus() == &d.folder_box());
    press(w, key::kTab);
    CHECK(w.focus() == &d.start_button());
    press(w, key::kTab);
    CHECK(w.focus() == &d.cancel_button());
    // Enter with nothing typed: what is missing is said, the focus in its box.
    press(w, key::kEnter);   // (on Cancel: closes)
    CHECK(!d.showing() && !c.session());
    CHECK(choose(w, bar, "File", "Start Remote Program...") && d.showing());
    press(w, key::kEnter);
    CHECK(d.showing() && w.focus() == &d.computer_box() && d.note_label().text().contains("computer"));
    d.computer_box().set_text("apps.test");
    press(w, key::kEnter);
    CHECK(d.showing() && w.focus() == &d.program_box() && d.note_label().text().contains("program"));
    press(w, key::kEscape);
    CHECK(!d.showing() && !c.session() && fake.shown == 0);
    // Started: the model goes to the desktop while the connection lasts.
    CHECK(choose(w, bar, "File", "Start Remote Program...") && d.showing());
    d.computer_box().set_text("apps.test");
    d.user_box().set_text("alice");
    d.program_box().set_text("||notepad");
    d.arguments_box().set_text("C:\\notes.txt");
    w.set_focus(&d.program_box());
    press(w, key::kEnter);
    CHECK(!d.showing() && c.session() && c.running_program() && c.remote_apps() == fake.apps && fake.shown == 1);
    CHECK(c.computer_box().text().equals("apps.test") && c.protocol_box().selected_index() == 0);
    CHECK(remote_wait(c, [&] { return c.session()->state() == SessionState::Disconnected; }));
    c.process_events();
    CHECK(fake.hidden == 1 && !fake.apps && c.settings().recent_count() == 0);   // (never connected: not remembered)
    CHECK(c.status_label().text().contains("Could not connect to apps.test"));
    if (notices.showing()) press(w, key::kEnter);
    // The dialog opens with what was used last.
    CHECK(choose(w, bar, "File", "Start Remote Program...") && d.showing() && d.program().equals("||notepad") && d.arguments().equals("C:\\notes.txt") &&
          d.computer().equals("apps.test") && w.focus() == &d.program_box());
    press(w, key::kEscape);
    // No room on the desktop: said, and nothing started.
    fake.room = false;
    CHECK(!c.connect_program("apps.test", "alice", "||notepad", "", "") && !c.session() && !c.running_program());
    CHECK(c.status_label().text().contains("No more RemoteApp connections") && notices.showing());
    press(w, key::kEnter);
    CHECK(c.close_requested() && !c.session());
    mgr.remove_window(&c);
  }
  CHECK(a.live == 0);
}


// Easy Print (MS-RDPEXPS): a remote program's printing preferences come up here as a dialog on the local printer, and the answer goes back.
static void remote_print_prompts() {
  using desktop::RemoteDesktop;
  using network::remote::PrintPrompts;
  TestAllocator a;
  {
    Screen screen(a, 1200, 800);
    Theme theme;
    Window w(a, screen.renderer, theme, {1200, 800});
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    RemoteDesktop c(a);
    CHECK(mgr.add_window(&c));
    w.layout();
    w.render();
    PrintPrompts& prompts = c.print_prompts();
    desktop::RemotePrintDialog& d = c.print_dialog();

    PrintPrompts::Prompt p;
    p.kind = PrintPrompts::Kind::Document;
    p.printer.color = false;
    p.printer.duplex = true;
    p.printer.max_dpi = 1200;
    p.printer.paper_sizes = (1u << uint8_t(hardware::PaperSize::A4)) | (1u << uint8_t(hardware::PaperSize::Letter));
    const char name[] = "Office Laser";
    for (size_t i = 0; i < sizeof(name); ++i) p.printer_name[i] = name[i];
    p.settings.paper = hardware::PaperSize::Letter;
    p.settings.copies = 2;
    p.settings.duplex = hardware::Duplex::LongEdge;
    p.settings.dpi = 600;
    const uint32_t first = prompts.ask(p);
    const uint32_t second = prompts.ask(p);
    CHECK(first && second);
    c.process_events();
    w.render();
    // The dialog (11.1, 11.5): its title names the printer; it shows the settings asked about; what the printer cannot do is unavailable.
    CHECK(d.showing() && d.prompt_id() == first && d.title().equals("Office Laser Printing Preferences"));
    CHECK(d.paper_box().item_count() == 2 && d.paper_box().selected_index() == 1 && d.copies_box().value() == 2 && d.portrait_button().checked());
    CHECK(d.sides_box().item_count() == 3 && d.sides_box().selected_index() == 1 && !d.color_box().enabled() && d.quality_box().item_count() == 3 &&
          d.quality_box().selected_index() == 1);
    CHECK(d.ok_button().is_default() && d.ok_button().enabled() && d.cancel_button().visible());
    // OK with five copies, landscape: the answer; the second question comes up next.
    d.copies_box().set_value(5);
    d.landscape_button().set_checked(true);
    press(w, key::kEnter);
    c.process_events();
    bool accepted = false;
    document::xps::DriverSettings answer;
    CHECK(prompts.take_answer(first, &accepted, &answer) && accepted && answer.copies == 5 && answer.landscape && answer.paper == hardware::PaperSize::Letter &&
          answer.duplex == hardware::Duplex::LongEdge);
    CHECK(d.showing() && d.prompt_id() == second);
    // Escape cancels (11.2).
    press(w, key::kEscape);
    c.process_events();
    CHECK(!d.showing() && prompts.take_answer(second, &accepted, &answer) && !accepted);
    // The server moves it, then withdraws it: the dialog follows, then closes.
    const uint32_t third = prompts.ask(p);
    c.process_events();
    CHECK(d.showing() && d.prompt_id() == third);
    prompts.move(third, 300, 200);
    c.process_events();
    CHECK(d.bounds().x == 300 && d.bounds().y == 200);
    prompts.move(third, 5000, 5000);   // (kept on the screen)
    c.process_events();
    CHECK(d.bounds().x + int32_t(d.bounds().width) <= 1200 && d.bounds().y + int32_t(d.bounds().height) <= 800);
    prompts.withdraw(third);
    c.process_events();
    CHECK(!d.showing() && prompts.take_answer(third, &accepted, &answer) && !accepted && prompts.open_count() == 0);
    // A printer's properties without permission to change it: everything unavailable, Close alone.
    p.kind = PrintPrompts::Kind::Printer;
    p.read_only = true;
    const uint32_t fourth = prompts.ask(p);
    c.process_events();
    CHECK(d.showing() && d.title().equals("Office Laser Properties") && !d.paper_box().enabled() && !d.copies_box().enabled() &&
          !d.cancel_button().visible() && d.ok_button().text().equals("Close"));
    press(w, key::kEnter);
    c.process_events();
    CHECK(!d.showing() && prompts.take_answer(fourth, &accepted, &answer) && accepted && prompts.open_count() == 0);
    mgr.close_window(&c);
  }
  CHECK(a.live == 0);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  settings_file();
  ui_guide_remote();
  remote_program();
  remote_print_prompts();
  if (g_failed) {
    printf("RemoteDesktopTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RemoteDesktopTest: all passed\n");
  return 0;
}
