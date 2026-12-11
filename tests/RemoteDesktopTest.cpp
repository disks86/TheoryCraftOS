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
#include <vector>
#include "FakeNet.hpp"
#include "UiGuide/Harness.hpp"
#include "Crypto/Crypto.hpp"
#include "Desktop/RemoteDesktop.hpp"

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
  void clear() {
    std::lock_guard<std::mutex> hold(m);
    keys.clear();
    pointer.clear();
    cut.clear();
  }
};

constexpr uint32_t kRemoteWidth = 64, kRemoteHeight = 48, kRemoteColor = 0x3366CC;

// An RFB 3.8 server with VNC authentication and a screen of one colour.
struct RemoteVncPeer final : fakenet::IPeer {
  RemoteLog& log;
  std::vector<uint8_t> in;
  int phase = 0;   // 0 version, 1 security type, 2 response, 3 ClientInit, 4 messages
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
        be16(out, kRemoteWidth);
        be16(out, kRemoteHeight);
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
        } else if (type == 3) {   // FramebufferUpdateRequest: the whole screen when not incremental
          if (in.size() < 10) break;
          used = 10;
          if (!in[1]) {
            out.insert(out.end(), {0, 0});
            be16(out, 1);
            be16(out, 0);
            be16(out, 0);
            be16(out, kRemoteWidth);
            be16(out, kRemoteHeight);
            be32(out, 0);   // Raw
            for (uint32_t i = 0; i < kRemoteWidth * kRemoteHeight; ++i)
              out.insert(out.end(), {uint8_t(kRemoteColor), uint8_t(kRemoteColor >> 8), uint8_t(kRemoteColor >> 16), 0});
          }
        } else if (type == 4) {   // KeyEvent
          if (in.size() < 8) break;
          used = 8;
          const uint32_t keysym = (uint32_t{in[4]} << 24) | (uint32_t{in[5]} << 16) | (uint32_t{in[6]} << 8) | in[7];
          log.keys.push_back(keysym | (in[1] ? 0x80000000u : 0));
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

bool remote_has_key(RemoteLog& log, uint32_t value) {
  std::lock_guard<std::mutex> hold(log.m);
  for (uint32_t k : log.keys)
    if (k == value) return true;
  return false;
}

}  // namespace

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
    RemoteDesktop c(a);
    c.set_notices(&notices);
    c.set_system_clipboard(&clipboard);
    c.set_environment(&env);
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
    CHECK(choose(w, bar, "Options", "Play Remote Sound") && c.sound_played());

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
    CHECK(w.focus() == &c.screen());   // (the keyboard goes to the remote computer at once)
    CHECK(c.security_label().text().contains("Security:"));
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

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  ui_guide_remote();
  if (g_failed) {
    printf("RemoteDesktopTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RemoteDesktopTest: all passed\n");
  return 0;
}
