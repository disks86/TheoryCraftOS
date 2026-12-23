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
// The backdoor message channel (Svga.md 13.2) against a host model: OPEN with the RPCI protocol and cookies, a message in 4-byte LB pieces
// (little-endian, zero-padded tail) or one HB transfer, the reply by LB or HB, RECVSTATUS and CLOSE; checkpoint (CPT) restarts at most 3 times; the
// failures (no channel, a lost SUCCESS, a reply larger than the buffer); vmw_host_log and vmw_host_info_get; several threads with their own
// channels; and the CPU transport's detection on this host (which is no VMware guest: no backdoor, and no call made through it succeeds).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeVmwSvgaBackdoor.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView bytes(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

void test_lb_round_trip() {
  FakeVmwSvgaBackdoor host;
  host.info["guestinfo.mode"] = "desktop";
  for (size_t length : {0u, 1u, 3u, 4u, 5u, 8u, 9u, 200u}) {
    std::string message(length, 'x');
    for (size_t i = 0; i < length; ++i) message[i] = static_cast<char>('a' + i % 26);
    VmwSvgaRpc rpc(host);
    CHECK(rpc.open() && rpc.channel() != 0);
    CHECK(rpc.send(bytes(message)) == RpcStatus::Ok);
    CHECK(!host.messages.empty() && host.messages.back() == message);
    uint8_t reply[64];
    uint32_t n = 99;
    CHECK(rpc.receive(ByteView(reply, sizeof(reply)), &n) == RpcStatus::Ok && n == 17);
    CHECK(std::string(reinterpret_cast<char*>(reply), n) == "0 Unknown command");
    // A second receive: the reply was acknowledged, so there is none.
    CHECK(rpc.receive(ByteView(reply, sizeof(reply)), &n) == RpcStatus::Ok && n == 0);
    rpc.close();
    CHECK(!rpc.open());
  }
  CHECK(host.hb_transfers == 0 && host.bad_calls == 0 && host.open_channels() == 0 && host.opened == host.closed);
  CHECK(host.lb_pieces == 0 + 1 + 1 + 1 + 2 + 2 + 3 + 50);
}

void test_hb() {
  FakeVmwSvgaBackdoor host;
  host.hb = true;
  host.info["k"] = std::string(300, 'v');
  uint8_t reply[512];
  uint32_t n = 0;
  CHECK(vmw_host_info_get(host, StringView("k"), ByteView(reply, sizeof(reply)), &n) == RpcStatus::Ok && n == 302);
  CHECK(std::string(reinterpret_cast<char*>(reply), 2) == "1 " && reply[301] == 'v');
  CHECK(host.hb_transfers == 2 && host.lb_pieces == 0);
  // HB offered by the host but not by the transport: LB pieces.
  host.hb_transport = false;
  CHECK(vmw_host_info_get(host, StringView("k"), ByteView(reply, sizeof(reply)), &n) == RpcStatus::Ok && n == 302);
  CHECK(host.hb_transfers == 2 && host.lb_pieces == 3);
  // A checkpoint during the HB send restarts from SENDSIZE.
  host.hb_transport = true;
  host.hb_cpt_once = true;
  CHECK(vmw_host_log(host, StringView("after a checkpoint")));
  CHECK(host.logs.back() == "after a checkpoint" && host.open_channels() == 0 && host.bad_calls == 0);
}

void test_cpt_and_failures() {
  {  // CPT on SENDSIZE (call 2: OPEN is call 1), then on the first payload piece
    for (uint32_t at : {2u, 3u, 4u}) {
      FakeVmwSvgaBackdoor host;
      host.cpt_on_call = at;
      CHECK(vmw_host_log(host, StringView("checkpointed")));
      CHECK(host.logs.size() == 1 && host.logs[0] == "checkpointed" && host.cpts == 1);
    }
  }
  {  // CPT during the reply
    FakeVmwSvgaBackdoor host;
    host.info["a"] = "bcdefgh";
    // OPEN, SENDSIZE, 3 pieces ("info-get a" is 10 bytes), RECVSIZE, then the first RECVPAYLOAD is call 7.
    host.cpt_on_call = 7;
    uint8_t reply[32];
    uint32_t n = 0;
    CHECK(vmw_host_info_get(host, StringView("a"), ByteView(reply, sizeof(reply)), &n) == RpcStatus::Ok);
    CHECK(std::string(reinterpret_cast<char*>(reply), n) == "1 bcdefgh" && host.cpts == 1);
  }
  {  // no channel
    FakeVmwSvgaBackdoor host;
    host.no_channels = true;
    CHECK(!vmw_host_log(host, StringView("lost")));
    VmwSvgaRpc rpc(host);
    uint32_t n = 1;
    uint8_t reply[4];
    CHECK(!rpc.open() && rpc.send(bytes("x")) == RpcStatus::OpenFailed && rpc.receive(ByteView(reply, 4), &n) == RpcStatus::OpenFailed && n == 0);
    CHECK(host.calls == 2);   // (only the two OPENs: nothing else is sent on a channel that is not open)
  }
  {  // SUCCESS lost on a payload piece: no retry, the channel still closed
    FakeVmwSvgaBackdoor host;
    host.fail_on_call = 3;
    CHECK(!vmw_host_log(host, StringView("half")));
    CHECK(host.logs.empty() && host.open_channels() == 0);
  }
  {  // a reply larger than the buffer
    FakeVmwSvgaBackdoor host;
    host.info["big"] = std::string(100, 'z');
    uint8_t reply[16];
    uint32_t n = 5;
    CHECK(vmw_host_info_get(host, StringView("big"), ByteView(reply, sizeof(reply)), &n) == RpcStatus::TooLarge && n == 0);
    CHECK(host.open_channels() == 0);
    CHECK(std::string(rpc_status_name(RpcStatus::TooLarge)) == "reply too large");
  }
  {  // CPT on every attempt: gives up after the retries
    struct AlwaysCpt final : IVmwSvgaBackdoor {
      void low_bandwidth(BackdoorCall& c) override {
        ++calls;
        const uint32_t sub = c.cx >> 16;
        c.cx = (sub == 0 || sub == 6 ? kMessageSuccess : kMessageCpt) << 16;
      }
      bool high_bandwidth() const override { return false; }
      uint32_t send_high(uint16_t, uint32_t, uint32_t, ConstByteView) override { return 0; }
      uint32_t receive_high(uint16_t, uint32_t, uint32_t, ByteView) override { return 0; }
      int calls = 0;
    } host;
    CHECK(!vmw_host_log(host, StringView("never")));
    CHECK(host.calls == 1 + 4 + 1);   // OPEN, SENDSIZE four times (the first and 3 retries), CLOSE
  }
  {  // a log longer than the message buffer is cut, not refused
    FakeVmwSvgaBackdoor host;
    CHECK(vmw_host_log(host, StringView(std::string(2000, 'q').c_str())));
    CHECK(host.logs.size() == 1 && host.logs[0].size() == 508);
  }
}

void test_threads() {
  FakeVmwSvgaBackdoor host;
  host.info["x"] = "y";
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&host, t] {
      for (int i = 0; i < 25; ++i) {
        const std::string text = "thread " + std::to_string(t) + " line " + std::to_string(i);
        if (!vmw_host_log(host, StringView(text.c_str()))) ++g_failed;
        uint8_t reply[8];
        uint32_t n = 0;
        if (vmw_host_info_get(host, StringView("x"), ByteView(reply, sizeof(reply)), &n) != RpcStatus::Ok || n != 3) ++g_failed;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(host.logs.size() == 100 && host.open_channels() == 0 && host.bad_calls == 0);
}

void test_host_transport() {
  // This host is not a VMware guest (the build machine): detection says so, and a transport without a method answers nothing.
  const BackdoorMethod method = VmwSvgaHostBackdoor::detect();
  printf("  host backdoor method: %d\n", static_cast<int>(method));
  VmwSvgaHostBackdoor none(BackdoorMethod::None);
  CHECK(!none.high_bandwidth() && none.method() == BackdoorMethod::None);
  CHECK(!vmw_host_log(none, StringView("nobody")));
  uint8_t buffer[4] = {};
  CHECK(none.send_high(1, 2, 3, ConstByteView(buffer, 4)) == 0 && none.receive_high(1, 2, 3, ByteView(buffer, 4)) == 0);
}

}  // namespace

int main() {
  test_lb_round_trip();
  test_hb();
  test_cpt_and_failures();
  test_threads();
  test_host_transport();
  if (g_failed) {
    printf("VmwSvgaBackdoorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaBackdoorTest: all passed\n");
  return 0;
}
