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

// A remote desktop session against a real server from the host, for tests/vnc_live.sh: connects through the host's sockets, waits for the
// picture to settle, types keys, asks for another desktop size, writes the picture as a PPM file and says what happened.
//
// Usage: RemoteLive vnc HOST PORT [--password P] [--user U] [--depth 32|16|8] [--encodings raw,copyrect,rre,hextile,zlib,zrle,tight,jpeg]
//                                 [--ca FILE.pem] [--accept-identity] [--keys TEXT] [--resize WxH] [--ppm FILE] [--settle MS] [--sound]
// In --keys, {ctrl-alt-N} presses Ctrl+Alt+N and \n is Enter. --sound plays the server's QEMU audio into a mixer over a device that counts
// what it is given.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "Audio/AudioMixer.hpp"
#include "PosixNetwork.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Network/RemoteDesktop/Vnc/VncSession.hpp"

using namespace network;
using namespace network::remote;

struct MallocAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return size ? aligned_alloc(alignment < 16 ? 16 : alignment, (size + alignment - 1) / alignment * alignment) : nullptr; }
  void deallocate(void* p) override { free(p); }
};

struct OsRandom final : crypto::IRandom {
  bool fill(ByteView out) override {
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return false;
    const bool ok = fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
  }
};

struct CountingAudioDevice final : hardware::IAudioDevice {
  std::atomic<uint64_t> written{0};
  const char* name() const override { return "counting"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t write(ConstByteView pcm) override {
    written += pcm.size();
    return uint32_t(pcm.size());
  }
  uint32_t queued_bytes() override { return 0; }
  uint32_t free_bytes() override { return 1 << 20; }
  void set_volume(uint8_t) override {}
  uint8_t volume() const override { return 100; }
  void set_muted(bool) override {}
  bool muted() const override { return false; }
  hardware::AudioStatistics statistics() override { return {}; }
};

static uint64_t now_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}
static uint64_t wall_seconds(void*) { return uint64_t(time(nullptr)); }

struct Host final : ISessionHost {
  std::atomic<uint64_t> last_change{0};
  std::string user, password;
  bool accept_identity = false;
  int asked = 0;
  void session_changed() override { last_change = now_ms(); }
  bool ask_credentials(CredentialFields fields, bool failed, Credentials* c) override {
    printf("asked for %s%s\n", fields == CredentialFields::Password ? "a password" : "a user and password", failed ? " (refused)" : "");
    if (failed || asked++ > 0) return false;   // (one answer: a refused one is not tried again)
    return c->user.assign(StringView(user.data(), user.size())) && c->password.assign(StringView(password.data(), password.size()));
  }
  bool ask_identity(const IdentityQuestion& q) override {
    printf("identity question: certificate status %d%s\n", int(q.status), accept_identity ? ", accepted" : ", refused");
    return accept_identity;
  }
};

// The HID usage (and whether Shift is needed) of a US-keyboard character.
static bool usage_of(char c, uint8_t* usage, bool* shift) {
  namespace k = hardware::key;
  *shift = false;
  if (c >= 'a' && c <= 'z') return *usage = uint8_t(k::kA + (c - 'a')), true;
  if (c >= 'A' && c <= 'Z') return *usage = uint8_t(k::kA + (c - 'A')), *shift = true, true;
  if (c >= '1' && c <= '9') return *usage = uint8_t(k::k1 + (c - '1')), true;
  if (c == '0') return *usage = 0x27, true;
  static const struct { char c; uint8_t usage; bool shift; } table[] = {
      {' ', 0x2C, false}, {'\n', 0x28, false}, {'-', 0x2D, false}, {'_', 0x2D, true}, {'=', 0x2E, false}, {'+', 0x2E, true}, {'.', 0x37, false},
      {',', 0x36, false}, {'/', 0x38, false}, {';', 0x33, false}, {':', 0x33, true}, {'\'', 0x34, false}, {'"', 0x34, true}};
  for (auto& t : table)
    if (t.c == c) return *usage = t.usage, *shift = t.shift, true;
  return false;
}

static void type_keys(RemoteSession& s, const std::string& text) {
  namespace k = hardware::key;
  namespace m = hardware::modifier;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text.compare(i, 10, "{ctrl-alt-") == 0 && i + 11 < text.size() && text[i + 11] == '}') {
      uint8_t usage;
      bool shift;
      if (!usage_of(text[i + 10], &usage, &shift)) continue;
      s.key(0xE0, true, m::kLeftControl);
      s.key(0xE2, true, m::kLeftControl | m::kLeftAlt);
      s.key(usage, true, m::kLeftControl | m::kLeftAlt);
      s.key(usage, false, m::kLeftControl | m::kLeftAlt);
      s.key(0xE2, false, m::kLeftControl);
      s.key(0xE0, false, 0);
      i += 11;
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      continue;
    }
    char c = text[i];
    if (c == '\\' && i + 1 < text.size() && text[i + 1] == 'n') c = '\n', ++i;
    uint8_t usage;
    bool shift;
    if (!usage_of(c, &usage, &shift)) continue;
    if (shift) s.key(k::kLeftShift, true, m::kLeftShift);
    s.key(usage, true, shift ? m::kLeftShift : 0);
    s.key(usage, false, shift ? m::kLeftShift : 0);
    if (shift) s.key(k::kLeftShift, false, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

static bool write_ppm(RemoteSession& s, const char* path) {
  RemoteFramebuffer& fb = s.framebuffer();
  kernel::ScopedMutex lock(fb.mutex());
  FILE* f = fopen(path, "wb");
  if (!f) return false;
  fprintf(f, "P6\n%u %u\n255\n", fb.width(), fb.height());
  std::vector<uint8_t> row(size_t{fb.width()} * 3);
  for (uint32_t y = 0; y < fb.height(); ++y) {
    ArrayView<const uint32_t> px = static_cast<const RemoteFramebuffer&>(fb).span(0, y, fb.width());
    for (uint32_t x = 0; x < fb.width(); ++x) row[x * 3] = uint8_t(px[x] >> 16), row[x * 3 + 1] = uint8_t(px[x] >> 8), row[x * 3 + 2] = uint8_t(px[x]);
    fwrite(row.data(), 1, row.size(), f);
  }
  return fclose(f) == 0;
}

static std::string text_of(bool (RemoteSession::*get)(String*) const, const RemoteSession& s, allocators::IAllocator& a) {
  String t(a);
  if (!(s.*get)(&t)) return std::string();
  return std::string(t.view().data(), t.view().size());
}

int main(int argc, char** argv) {
  if (argc < 4 || strcmp(argv[1], "vnc") != 0) {
    fprintf(stderr, "usage: RemoteLive vnc HOST PORT [options]\n");
    return 2;
  }
  MallocAllocator a;
  OsRandom random;
  PosixNetworkStack stack(a);
  SingleStackNetwork net(stack);
  Host host;
  crypto::TrustStore roots(a);
  SessionEnvironment env;
  env.network = &net;
  env.random = &random;
  env.unix_seconds = wall_seconds;
  SessionSettings settings;
  const std::string host_name = argv[2];
  settings.host = StringView(host_name.data(), host_name.size());
  settings.port = uint16_t(atoi(argv[3]));
  settings.width = settings.height = 0;
  std::string keys, ppm, encodings_list, ca_text;
  CountingAudioDevice audio_device;
  audio::AudioMixer mixer(audio_device, a);
  settings.sound = false;
  uint32_t resize_w = 0, resize_h = 0, settle = 800;
  for (int i = 4; i < argc; ++i) {
    const std::string o = argv[i];
    const char* v = i + 1 < argc ? argv[i + 1] : "";
    if (o == "--password") host.password = v, ++i;
    else if (o == "--user") host.user = v, ++i;
    else if (o == "--depth") settings.color_depth = uint8_t(atoi(v)), ++i;
    else if (o == "--encodings") encodings_list = v, ++i;
    else if (o == "--keys") keys = v, ++i;
    else if (o == "--ppm") ppm = v, ++i;
    else if (o == "--settle") settle = uint32_t(atoi(v)), ++i;
    else if (o == "--accept-identity") host.accept_identity = true;
    else if (o == "--sound") {
      if (!mixer.initialize()) return 2;
      env.mixer = &mixer;
      settings.sound = true;
    }
    else if (o == "--resize") {
      if (sscanf(v, "%ux%u", &resize_w, &resize_h) != 2) return 2;
      ++i;
    } else if (o == "--ca") {
      FILE* f = fopen(v, "rb");
      if (!f) return 2;
      char buffer[65536];
      const size_t n = fread(buffer, 1, sizeof buffer, f);
      fclose(f);
      if (!roots.add_pem(buffer, n)) {
        fprintf(stderr, "no certificate in %s\n", v);
        return 2;
      }
      env.roots = &roots;
      ++i;
    } else {
      fprintf(stderr, "unknown option %s\n", o.c_str());
      return 2;
    }
  }
  settings.user = StringView(host.user.data(), host.user.size());
  settings.password = StringView(host.password.data(), host.password.size());

  UniquePointer<RemoteSession> session = make_vnc_session(a, env, host);
  VncSession& vnc = static_cast<VncSession&>(*session);
  if (!encodings_list.empty()) {
    std::vector<int32_t> list;
    size_t at = 0;
    while (at <= encodings_list.size()) {
      const size_t comma = encodings_list.find(',', at);
      const std::string name = encodings_list.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
      at = comma == std::string::npos ? encodings_list.size() + 1 : comma + 1;
      if (name == "raw") list.push_back(vnc::kRaw);
      else if (name == "copyrect") list.push_back(vnc::kCopyRect);
      else if (name == "rre") list.push_back(vnc::kRre);
      else if (name == "hextile") list.push_back(vnc::kHextile);
      else if (name == "zlib") list.push_back(vnc::kZlib);
      else if (name == "zrle") list.push_back(vnc::kZrle);
      else if (name == "tight") list.push_back(vnc::kTight);
      else if (name == "jpeg") list.push_back(vnc::kQualityLevel0 + 7);
    }
    for (int32_t pseudo : {vnc::kCursor, vnc::kDesktopSize, vnc::kExtendedDesktopSize, vnc::kLastRect, vnc::kQemuExtendedKey, vnc::kQemuLedState, vnc::kCompressLevel0 + 6})
      list.push_back(pseudo);
    vnc.set_encodings(ArrayView<const int32_t>(list.data(), list.size()));
  }

  // The session runs here; a second thread watches it and drives it.
  std::atomic<bool> over{false};
  std::thread control([&] {
    auto wait_for = [&](auto done, uint64_t limit_ms) {
      const uint64_t until = now_ms() + limit_ms;
      while (!over && !done() && now_ms() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      return done();
    };
    auto settled = [&] { return vnc.statistics().updates > 0 && now_ms() - host.last_change > settle; };
    if (!wait_for([&] { return session->state() == SessionState::Connected; }, 20000)) return session->disconnect();
    printf("connected: %s; %s; desktop \"%s\"\n", vnc.minor_version() == 3 ? "RFB 3.3" : vnc.minor_version() == 7 ? "RFB 3.7" : "RFB 3.8",
           text_of(&RemoteSession::copy_security, *session, a).c_str(), text_of(&RemoteSession::copy_title, *session, a).c_str());
    wait_for(settled, 15000);
    if (!keys.empty()) {
      type_keys(*session, keys);
      host.last_change = now_ms();
      wait_for(settled, 15000);
      printf("typed %zu characters\n", keys.size());
    }
    if (resize_w) {
      const bool can = wait_for([&] { return session->can_resize(); }, 3000);
      const bool asked = can && session->request_size(resize_w, resize_h);
      const bool done = asked && wait_for([&] {
        kernel::ScopedMutex lock(session->framebuffer().mutex());
        return session->framebuffer().width() == resize_w && session->framebuffer().height() == resize_h;
      }, 10000);
      printf("resize to %ux%u: %s\n", resize_w, resize_h, !can ? "the server cannot" : done ? "done" : "not done");
      host.last_change = now_ms();
      wait_for(settled, 15000);
    }
    {
      kernel::ScopedMutex lock(session->framebuffer().mutex());
      printf("size %ux%u\n", session->framebuffer().width(), session->framebuffer().height());
    }
    const VncSession::Statistics st = vnc.statistics();
    printf("updates %llu rectangles %llu encodings", (unsigned long long)st.updates, (unsigned long long)st.rectangles);
    static const char* names[] = {"raw", "copyrect", "rre", "hextile", "zlib", "tight", "zrle", "cursor", "desktopsize", "extdesktopsize", "lastrect", "qemukeys", "qemuleds",
                                  "extmouse", "qemuaudio"};
    for (uint32_t i = 0; i < sizeof names / sizeof names[0]; ++i)
      if (st.encodings_seen & (1u << i)) printf(" %s", names[i]);
    printf("\n");
    printf("extensions:%s%s%s%s%s%s\n", vnc.extended_clipboard() ? " extclipboard" : "", vnc.extended_mouse_buttons() ? " extmouse" : "",
           vnc.fence_supported() ? " fence" : "", vnc.continuous_updates_supported() ? " continuousupdates" : "", vnc.continuous_updates() ? " (on)" : "",
           vnc.audio_enabled() ? " audio" : "");
    printf("fences answered %llu, round trips %llu (last %u ms), audio streams %u, audio bytes %llu\n", (unsigned long long)st.fences_answered,
           (unsigned long long)st.fence_round_trips, st.round_trip_ms, st.audio_streams, (unsigned long long)st.audio_bytes);
    if (!ppm.empty()) printf("picture %s\n", write_ppm(*session, ppm.c_str()) ? "written" : "NOT written");
    session->disconnect();
  });
  session->run(settings);
  over = true;
  control.join();
  const SessionError e = session->error();
  if (e != SessionError::Cancelled) {
    printf("ended: %s (%s)\n", session_error_text(e), text_of(&RemoteSession::copy_detail, *session, a).c_str());
    return 1;
  }
  printf("ended by the viewer\n");
  return 0;
}
