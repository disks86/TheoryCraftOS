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

#include "Ai/HttpModelNetwork.hpp"
#include "Kernel/Thread.hpp"
#include "Network/Http/HttpClient.hpp"
#include "Network/NetworkStackSet.hpp"

namespace ai {

namespace {

constexpr uint32_t kFetchTimeoutMs = 30000, kConnectTimeoutMs = 20000, kStallTimeoutMs = 60000;

// The stack requests start on; the requests follow the machine's routing from there.
network::INetworkStack* connected_stack() {
  network::NetworkStackSet* stacks = network::system_network_stacks();
  return stacks ? stacks->default_stack() : nullptr;
}

struct Transfer {
  const network::HttpClient& http;
  IModelNetwork::Sink sink;
  void* context;
  uint64_t* start;
  bool begun = false;
};

// Where a partial answer starts: "Content-Range: bytes 100-199/2000".
bool range_start(StringView header, uint64_t* start) {
  StringView unit, rest, first, last;
  return header.trimmed().split_once(' ', &unit, &rest) && unit.equals_ignore_case("bytes") && rest.trimmed().split_once('-', &first, &last) && first.parse_uint(start);
}

bool forward(void* context, ConstByteView bytes) {
  Transfer& t = *static_cast<Transfer*>(context);
  if (!t.begun) {      // (the head of the answer is in)
    const uint32_t status = t.http.status();
    if (status == 200) *t.start = 0;
    else if (status != 206 || !range_start(t.http.header("content-range"), t.start)) return false;      // (an error page must not get into the file)
    t.begun = true;
  }
  return t.sink(t.context, bytes);
}

}  // namespace

bool HttpModelNetwork::fail(StringView why) {
  (void)error_.assign(why);
  return false;
}

bool HttpModelNetwork::fail_status(uint32_t status) {
  (void)(error_.assign("the server answered ") && error_.append_uint(status));
  return false;
}

bool HttpModelNetwork::prepare(network::HttpClient& http) {
  http.set_router(network::system_network_stacks());
  if (tls_) http.set_tls(tls_);
  http.set_max_redirects(10);      // (a download goes through two or three, to the server that really has the file)
  http.set_timeouts(kConnectTimeoutMs, kStallTimeoutMs);
  if (!http.add_header("User-Agent", agent_)) [[unlikely]] return false;
  if (!referer_.empty() && !http.add_header("Referer", referer_)) [[unlikely]] return false;
  return true;
}

bool HttpModelNetwork::fetch(StringView url, StringView accept, uint64_t max_bytes, String* body, uint32_t* status) {
  *status = 0;
  body->clear();
  network::INetworkStack* stack = connected_stack();
  if (!stack) return fail("no network connection");
  network::HttpClient http(*stack, allocator_);
  http.set_max_body(max_bytes);
  if (!prepare(http) || !http.add_header("Accept", accept)) [[unlikely]] return fail("out of memory");
  if (!http.start(network::HttpMethod::Get, url) || !http.run(kFetchTimeoutMs)) {
    // (an answer that was too long or made no sense is an answer: only without one was there no connection)
    const network::HttpError e = http.error();
    if (e == network::HttpError::TooLarge || e == network::HttpError::Protocol) *status = http.status();
    return fail(network::http_error_name(e));
  }
  *status = http.status();
  error_.clear();
  return body->assign(StringView(http.body())) || fail("out of memory");
}

bool HttpModelNetwork::post(StringView url, StringView content_type, ConstByteView body, uint64_t max_bytes, String* answer, uint32_t* status) {
  *status = 0;
  answer->clear();
  network::INetworkStack* stack = connected_stack();
  if (!stack) return fail("no network connection");
  network::HttpClient http(*stack, allocator_);
  http.set_max_body(max_bytes);
  if (!prepare(http)) [[unlikely]] return fail("out of memory");
  if (!http.start(network::HttpMethod::Post, url, body, content_type) || !http.run(kFetchTimeoutMs)) {
    const network::HttpError e = http.error();
    if (e == network::HttpError::TooLarge || e == network::HttpError::Protocol) *status = http.status();
    return fail(network::http_error_name(e));
  }
  *status = http.status();
  error_.clear();
  return answer->assign(StringView(http.body())) || fail("out of memory");
}

bool HttpModelNetwork::download_part(StringView url, uint64_t offset, uint64_t bytes, uint64_t* start, Sink sink, void* context, const bool* cancel) {
  *start = 0;
  network::INetworkStack* stack = connected_stack();
  if (!stack) return fail("no network connection");
  network::HttpClient http(*stack, allocator_);
  Transfer transfer{http, sink, context, start};
  http.set_body_sink(&forward, &transfer);
  if (!prepare(http)) [[unlikely]] return fail("out of memory");
  if (offset || bytes) {
    String range(allocator_);
    if (bytes > UINT64_MAX - offset) [[unlikely]] return fail("no such part");
    if (!range.append("bytes=") || !range.append_uint(offset) || !range.push_back('-') || (bytes && !range.append_uint(offset + bytes - 1)) || !http.add_header("Range", range)) [[unlikely]] return fail("out of memory");
  }
  if (!http.start(network::HttpMethod::Get, url)) return fail(network::http_error_name(http.error()));
  // HttpClient::run() without its time limit (a model takes as long as it takes; a connection that stalls ends by itself) and with an eye on `cancel`.
  while (http.busy()) {
    if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) {
      http.cancel();
      break;
    }
    const uint64_t seen = stack->progress();      // (before this pass: what arrives during it ends the wait below at once)
    if (!stack->serviced()) stack->poll();
    http.poll();
    if (!http.busy()) break;
    if (!stack->serviced() || !stack->wait_for_progress(seen, 1000)) kernel::sleep_us(100);
  }
  const uint32_t status = http.status();
  if (status >= 300) return fail_status(status);      // (also when forward() refused its body)
  if (http.state() != network::HttpState::Done) return fail(network::http_error_name(http.error()));
  error_.clear();
  return true;
}

}  // namespace ai
