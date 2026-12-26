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

// MailTransport against scripted SMTP, IMAP, POP3 and Exchange EWS servers on a network of its own: a message is sent with EHLO, AUTH PLAIN,
// MAIL FROM, RCPT TO, DATA (dot-stuffed, CRLF), and is reported sent only after the server's 250; a server that refuses the final reply makes
// send() fail. IMAP receives INBOX with LOGIN, SELECT and UID FETCH, decodes a multipart quoted-printable message and an RFC 2047 subject,
// reads the \Seen flag, and reports a refused LOGIN as a failure. POP3 receives with USER/PASS, UIDL and RETR (dot-unstuffing included).
// Exchange sends and receives through EWS SOAP requests over HTTP, with Basic auth or an OAuth2 Bearer token, FindItem and GetItem
// (Content-Length and chunked replies).
#include <atomic>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <stdio.h>
#include "Network/Mail/MailTransport.hpp"

using namespace network;
using filesystem::Status;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
static std::string str(StringView s) { return std::string(s.data(), s.size()); }

struct DummyDhcp final : IDhcpClient {
  DhcpState state() const override { return DhcpState::Stopped; }
  IpConfiguration lease() const override { return IpConfiguration(); }
  uint32_t lease_seconds() const override { return 0; }
  Ipv4Address server() const override { return Ipv4Address(); }
};
struct DummyDns final : IDnsResolver {
  SharedPointer<IDnsQuery> query(StringView) override { return SharedPointer<IDnsQuery>(); }
  void clear_cache() override {}
  uint32_t cache_size() const override { return 0; }
};
struct FakeStack final : INetworkStack {
  kernel::RecursiveMutex mutex_;
  DummyDhcp dhcp_;
  DummyDns dns_;
  kernel::RecursiveMutex& mutex() override { return mutex_; }
  void poll() override {}
  uint64_t now_ms() const override { return 1000; }
  IpConfiguration configuration() const override { return IpConfiguration(); }
  void configure(const IpConfiguration&) override {}
  void start_dhcp() override {}
  const IDhcpClient& dhcp() const override { return dhcp_; }
  bool wait_for_address(uint32_t) override { return false; }
  bool resolve(StringView, uint32_t, Ipv4Address*) override { return false; }
  IDnsResolver& dns() override { return dns_; }
  bool ping(Ipv4Address, uint32_t, uint32_t*) override { return false; }
  SharedPointer<IUdpSocket> udp_open(uint16_t) override { return SharedPointer<IUdpSocket>(); }
  SharedPointer<ITcpSocket> tcp_open() override { return SharedPointer<ITcpSocket>(); }
};

struct FakeSocket final : ITcpSocket {
  std::string rx;
  std::shared_ptr<std::string> sent;
  bool open = true;
  bool failure = false;
  FakeSocket(std::string reply, std::shared_ptr<std::string> out) : rx(std::move(reply)), sent(std::move(out)) {}
  TcpState state() const override { return failure ? TcpState::Closed : open ? TcpState::Established : TcpState::Closed; }
  bool connect(Ipv4Address, uint16_t) override { return true; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override {
    if (!open || failure) return 0;
    sent->append(reinterpret_cast<const char*>(data.data()), data.size());
    return static_cast<uint32_t>(data.size());
  }
  uint32_t receive(ByteView buffer) override {
    if (rx.empty()) return 0;
    const uint64_t n = rx.size() < buffer.size() ? rx.size() : buffer.size();
    for (uint64_t i = 0; i < n; ++i) buffer[i] = static_cast<uint8_t>(rx[i]);
    rx.erase(0, static_cast<size_t>(n));
    return static_cast<uint32_t>(n);
  }
  uint32_t available() const override { return static_cast<uint32_t>(rx.size()); }
  uint32_t unsent_or_unacknowledged() const override { return 0; }
  bool is_connected() const override { return open && !failure; }
  bool peer_closed() const override { return !open || failure; }
  bool failed() const override { return failure; }
  void close() override { open = false; }
  void abort() override { open = false; failure = true; }
  uint16_t local_port() const override { return 12345; }
  Ipv4Address remote_address() const override { return Ipv4Address::make(10, 0, 0, 5); }
  uint16_t remote_port() const override { return 25; }
};

struct FakeNetwork final : IServerNetwork {
  TestAllocator& allocator;
  FakeStack stack;
  std::string reply;
  std::string host;
  uint16_t port = 0;
  bool fail_connect = false, block_connect = false, accumulate_sent = false;
  std::vector<std::string> replies;
  size_t next_reply = 0;
  std::shared_ptr<std::string> sent = std::make_shared<std::string>();
  explicit FakeNetwork(TestAllocator& a) : allocator(a) {}
  Status connect(StringView name, uint16_t p, uint32_t, SharedPointer<ITcpSocket>* socket, INetworkStack** out_stack) override {
    host = str(name);
    port = p;
    if (fail_connect) return Status::Network;
    if (!accumulate_sent) sent->clear();
    std::string next = reply;
    if (!replies.empty()) {
      next = replies[next_reply < replies.size() ? next_reply++ : replies.size() - 1];
    }
    *socket = SharedPointer<ITcpSocket>::make_as<FakeSocket>(allocator, next, sent);
    *out_stack = &stack;
    return *socket ? Status::Ok : Status::OutOfMemory;
  }
  Status connect(StringView name, uint16_t p, uint32_t timeout, SharedPointer<ITcpSocket>* socket, INetworkStack** out_stack,
                 network::mail::MailCancelCheck cancelled, void* cancel_context) override {
    if (block_connect) {
      while (!(cancelled && cancelled(cancel_context))) {}
      return Status::Network;
    }
    return connect(name, p, timeout, socket, out_stack);
  }
};

struct CancelAfter {
  int calls = 0, limit = 0;
};

static bool cancel_check(void* context) {
  auto* state = static_cast<CancelAfter*>(context);
  return ++state->calls > state->limit;
}

static network::mail::MailAccount plain_account(TestAllocator& a) {
  network::mail::MailAccount account(a);
  account.address.assign("me@example.com");
  account.user.assign("me");
  account.password.assign("secret");
  account.smtp_host.assign("smtp.example.com");
  account.smtp_port = 2525;
  account.smtp_security = network::mail::MailSecurity::Plain;
  account.imap_host.assign("imap.example.com");
  account.imap_port = 1143;
  account.imap_security = network::mail::MailSecurity::Plain;
  return account;
}

static void test_smtp_send() {
  TestAllocator a;
  {
    FakeNetwork net(a);
    net.reply =
        "220 smtp.example.com ESMTP ready\r\n"
        "250-smtp.example.com\r\n"
        "250-AUTH PLAIN LOGIN\r\n"
        "250 SIZE 100000\r\n"
        "235 Authenticated\r\n"
        "250 Sender accepted\r\n"
        "250 Recipient accepted\r\n"
        "250 Recipient accepted\r\n"
        "250 Recipient accepted\r\n"
        "354 End data with <CR><LF>.<CR><LF>\r\n"
        "250 Queued\r\n"
        "221 Bye\r\n";
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    network::mail::OutgoingMail message(a);
    message.from.assign("Me <me@example.com>");
    message.to.assign("a@example.com, B <b@example.com>");
    message.cc.assign("c@example.com");
    message.subject.assign("Hello");
    message.body.assign("Line one.\n.Dot line");
    String error(a);
    CHECK(transport.send(account, message, &error));
    CHECK(error.empty());
    CHECK(net.host == "smtp.example.com" && net.port == 2525);
    const std::string tx = *net.sent;
    CHECK(tx.find("EHLO localhost\r\n") != std::string::npos);
    CHECK(tx.find("AUTH PLAIN ") != std::string::npos);
    CHECK(tx.find("MAIL FROM:<me@example.com>\r\n") != std::string::npos);
    CHECK(tx.find("RCPT TO:<a@example.com>\r\n") != std::string::npos);
    CHECK(tx.find("RCPT TO:<b@example.com>\r\n") != std::string::npos);
    CHECK(tx.find("RCPT TO:<c@example.com>\r\n") != std::string::npos);
    CHECK(tx.find("DATA\r\n") != std::string::npos);
    CHECK(tx.find("Subject: Hello\r\n") != std::string::npos);
    CHECK(tx.find("Line one.\r\n..Dot line\r\n.\r\n") != std::string::npos);
    CHECK(tx.find("QUIT\r\n") != std::string::npos);
  }
  // The server refuses the message at the last reply: send() must fail and say why.
  {
    FakeNetwork net(a);
    net.reply =
        "220 ready\r\n"
        "250-smtp.example.com\r\n"
        "250 AUTH PLAIN\r\n"
        "235 Authenticated\r\n"
        "250 Sender accepted\r\n"
        "250 Recipient accepted\r\n"
        "354 End data\r\n"
        "554 Message refused\r\n";
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    network::mail::OutgoingMail message(a);
    message.to.assign("a@example.com");
    message.body.assign("Hi");
    String error(a);
    CHECK(!transport.send(account, message, &error));
    CHECK(error.view().find("refused") != StringView::npos && error.view().find("Message refused") != StringView::npos);
  }
  // No recipient: no connection is made.
  {
    FakeNetwork net(a);
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    network::mail::OutgoingMail message(a);
    String error(a);
    CHECK(!transport.send(account, message, &error));
    CHECK(net.host.empty() && !error.empty());
  }
  CHECK(a.live == 0);
}

static void test_imap_receive() {
  TestAllocator a;
  {
    const std::string raw =
        "From: Alice <alice@example.com>\r\n"
        "To: me@example.com\r\n"
        "Cc: bob@example.com\r\n"
        "Subject: =?UTF-8?Q?Hello_world?=\r\n"
        "Message-ID: <msg-42@example.com>\r\n"
        "MIME-Version: 1.0\r\n"
        "Content-Type: multipart/alternative; boundary=\"xyz\"\r\n"
        "\r\n"
        "--xyz\r\n"
        "Content-Type: text/plain; charset=UTF-8\r\n"
        "Content-Transfer-Encoding: quoted-printable\r\n"
        "\r\n"
        "Hi there=21\r\n"
        "--xyz\r\n"
        "Content-Type: text/html; charset=UTF-8\r\n"
        "\r\n"
        "<b>Hi there!</b>\r\n"
        "--xyz--\r\n";
    FakeNetwork net(a);
    net.reply =
        "* OK [CAPABILITY IMAP4rev1] ready\r\n"
        "* CAPABILITY IMAP4rev1\r\n"
        "a01 OK CAPABILITY done\r\n"
        "a02 OK LOGIN done\r\n"
        "* 1 EXISTS\r\n"
        "a03 OK [READ-WRITE] SELECT done\r\n"
        "* 1 FETCH (UID 42 FLAGS (\\Seen) BODY[] {" + std::to_string(raw.size()) + "}\r\n" + raw + ")\r\n"
        "a04 OK FETCH done\r\n"
        "* BYE closing\r\n"
        "a05 OK LOGOUT done\r\n";
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(transport.receive(account, &received, &error));
    CHECK(error.empty());
    CHECK(net.host == "imap.example.com" && net.port == 1143);
    CHECK(received.count() == 1);
    if (received.count() == 1) {
      CHECK(received[0].remote_id.view().equals("42"));
      CHECK(received[0].from.view().equals("Alice <alice@example.com>"));
      CHECK(received[0].to.view().equals("me@example.com"));
      CHECK(received[0].cc.view().equals("bob@example.com"));
      CHECK(received[0].subject.view().equals("Hello world"));
      CHECK(received[0].body.view().equals("Hi there!"));
      CHECK(received[0].message_id.view().equals("<msg-42@example.com>"));
      CHECK(received[0].read);
    }
    const std::string tx = *net.sent;
    CHECK(tx.find("a01 CAPABILITY\r\n") != std::string::npos);
    CHECK(tx.find("a02 LOGIN \"me\" \"secret\"\r\n") != std::string::npos);
    CHECK(tx.find("a03 SELECT \"INBOX\"\r\n") != std::string::npos);
    CHECK(tx.find("a04 UID FETCH 1:* (UID FLAGS BODY.PEEK[])\r\n") != std::string::npos);
  }
  // A refused login is a failed receive.
  {
    FakeNetwork net(a);
    net.reply =
        "* OK ready\r\n"
        "* CAPABILITY IMAP4rev1\r\n"
        "a01 OK CAPABILITY done\r\n"
        "a02 NO Invalid credentials\r\n";
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(!transport.receive(account, &received, &error));
    CHECK(received.count() == 0 && error.view().find("Invalid credentials") != StringView::npos);
  }
  // An unreachable server is a failed receive.
  {
    FakeNetwork net(a);
    net.fail_connect = true;
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(!transport.receive(account, &received, &error));
    CHECK(error.view().find("reached") != StringView::npos);
  }
  CHECK(a.live == 0);
}

static void test_pop3_receive() {
  TestAllocator a;
  {
    FakeNetwork net(a);
    net.reply =
        "+OK pop.example.com ready\r\n"
        "+OK Capability list follows\r\n"
        "USER\r\n"
        "UIDL\r\n"
        "STLS\r\n"
        ".\r\n"
        "+OK user accepted\r\n"
        "+OK password accepted\r\n"
        "+OK unique-id listing follows\r\n"
        "1 uid-one\r\n"
        ".\r\n"
        "+OK message follows\r\n"
        "From: Alice <alice@example.com>\r\n"
        "To: me@example.com\r\n"
        "Subject: POP hello\r\n"
        "Message-ID: <pop-1@example.com>\r\n"
        "\r\n"
        "Pop body\r\n"
        "..Dot line\r\n"
        ".\r\n"
        "+OK bye\r\n";
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    account.incoming_protocol = network::mail::MailProtocol::Pop3;
    account.imap_host.assign("pop.example.com");
    account.imap_port = 1110;
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(transport.receive(account, &received, &error));
    CHECK(error.empty());
    CHECK(net.host == "pop.example.com" && net.port == 1110);
    CHECK(received.count() == 1);
    if (received.count() == 1) {
      CHECK(received[0].remote_id.view().equals("pop3:uid-one"));
      CHECK(received[0].from.view().equals("Alice <alice@example.com>"));
      CHECK(received[0].to.view().equals("me@example.com"));
      CHECK(received[0].subject.view().equals("POP hello"));
      CHECK(received[0].message_id.view().equals("<pop-1@example.com>"));
      CHECK(received[0].body.view().find("Pop body") != StringView::npos);
      CHECK(received[0].body.view().find("\r\n.Dot line") != StringView::npos);
    }
    const std::string tx = *net.sent;
    CHECK(tx.find("CAPA\r\n") != std::string::npos);
    CHECK(tx.find("USER me\r\n") != std::string::npos && tx.find("PASS secret\r\n") != std::string::npos);
    CHECK(tx.find("UIDL\r\n") != std::string::npos && tx.find("RETR 1\r\n") != std::string::npos);
    CHECK(tx.find("QUIT\r\n") != std::string::npos);
  }
  // A refused login is a failed receive and returns no messages.
  {
    FakeNetwork net(a);
    net.reply =
        "+OK ready\r\n"
        "+OK Capability list follows\r\n"
        "USER\r\n"
        ".\r\n"
        "-ERR bad login\r\n";
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    account.incoming_protocol = network::mail::MailProtocol::Pop3;
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(!transport.receive(account, &received, &error));
    CHECK(received.count() == 0 && error.view().find("bad login") != StringView::npos);
  }
  CHECK(a.live == 0);
}

static std::string http_response(const std::string& body) {
  return "HTTP/1.1 200 OK\r\nContent-Type: text/xml; charset=utf-8\r\nContent-Length: " + std::to_string(body.size()) +
         "\r\nConnection: close\r\n\r\n" + body;
}

static std::string http_chunked_response(const std::string& body) {
  const size_t cut = body.size() > 24 ? body.size() / 2 : body.size();
  auto hex = [](size_t value) {
    char buffer[32];
    snprintf(buffer, sizeof buffer, "%zx", value);
    return std::string(buffer);
  };
  return "HTTP/1.1 200 OK\r\nContent-Type: text/xml; charset=utf-8\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n" +
         hex(cut) + "\r\n" + body.substr(0, cut) + "\r\n" + hex(body.size() - cut) + "\r\n" + body.substr(cut) + "\r\n0\r\n\r\n";
}

static const char* const kSoapOpen =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
    "xmlns:m=\"http://schemas.microsoft.com/exchange/services/2006/messages\" "
    "xmlns:t=\"http://schemas.microsoft.com/exchange/services/2006/types\"><s:Body>";
static const char* const kSoapClose = "</s:Body></s:Envelope>";

static void test_exchange() {
  TestAllocator a;
  {
    // Send: CreateItem with MessageDisposition SendOnly, XML escaping and Basic auth.
    FakeNetwork net(a);
    const std::string response = std::string(kSoapOpen) +
                                 "<m:CreateItemResponse><m:ResponseMessages><m:CreateItemResponseMessage ResponseClass=\"Success\">"
                                 "<m:ResponseCode>NoError</m:ResponseCode><m:Items><t:Message><t:ItemId Id=\"sent-1\"/></t:Message></m:Items>"
                                 "</m:CreateItemResponseMessage></m:ResponseMessages></m:CreateItemResponse>" +
                                 kSoapClose;
    net.reply = http_response(response);
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    account.incoming_protocol = network::mail::MailProtocol::Exchange;
    account.imap_host.assign("exchange.example.com/EWS/Exchange.asmx");
    account.imap_port = 8080;
    account.imap_security = network::mail::MailSecurity::Plain;
    network::mail::OutgoingMail message(a);
    message.from.assign("Me <me@example.com>");
    message.to.assign("a@example.com, B <b@example.com>");
    message.cc.assign("c@example.com");
    message.subject.assign("Exchange & test");
    message.body.assign("Hi <there>\nLine two");
    String error(a);
    CHECK(transport.send(account, message, &error));
    CHECK(error.empty());
    CHECK(net.host == "exchange.example.com" && net.port == 8080);
    const std::string tx = *net.sent;
    CHECK(tx.find("POST /EWS/Exchange.asmx HTTP/1.1\r\n") != std::string::npos);
    CHECK(tx.find("Host: exchange.example.com:8080\r\n") != std::string::npos);
    CHECK(tx.find("Authorization: Basic bWU6c2VjcmV0\r\n") != std::string::npos);
    CHECK(tx.find("CreateItem MessageDisposition=\"SendOnly\"") != std::string::npos);
    CHECK(tx.find("<t:Subject>Exchange &amp; test</t:Subject>") != std::string::npos);
    CHECK(tx.find("<t:Body BodyType=\"Text\">Hi &lt;there&gt;\nLine two</t:Body>") != std::string::npos);
    CHECK(tx.find("<t:EmailAddress>a@example.com</t:EmailAddress>") != std::string::npos);
    CHECK(tx.find("<t:EmailAddress>b@example.com</t:EmailAddress>") != std::string::npos);
    CHECK(tx.find("<t:CcRecipients><t:Mailbox><t:EmailAddress>c@example.com</t:EmailAddress>") != std::string::npos);
  }
  {
    // An EWS error response makes send() fail with the server's message.
    FakeNetwork net(a);
    const std::string response = std::string(kSoapOpen) +
                                 "<m:CreateItemResponse><m:ResponseMessages><m:CreateItemResponseMessage ResponseClass=\"Error\">"
                                 "<m:ResponseCode>ErrorMailboxNotFound</m:ResponseCode><m:MessageText>Mailbox not found</m:MessageText>"
                                 "</m:CreateItemResponseMessage></m:ResponseMessages></m:CreateItemResponse>" +
                                 kSoapClose;
    net.reply = http_response(response);
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    account.incoming_protocol = network::mail::MailProtocol::Exchange;
    account.imap_host.assign("exchange.example.com");
    account.imap_port = 8080;
    account.imap_security = network::mail::MailSecurity::Plain;
    network::mail::OutgoingMail message(a);
    message.to.assign("a@example.com");
    message.body.assign("Hi");
    String error(a);
    CHECK(!transport.send(account, message, &error));
    CHECK(error.view().find("Mailbox not found") != StringView::npos);
  }
  {
    // Receive: FindItem gives the Inbox ids, GetItem gives the fields; the GetItem reply is chunked.
    FakeNetwork net(a);
    net.accumulate_sent = true;
    const std::string find_response = std::string(kSoapOpen) +
                                      "<m:FindItemResponse><m:ResponseMessages><m:FindItemResponseMessage ResponseClass=\"Success\">"
                                      "<m:ResponseCode>NoError</m:ResponseCode><m:RootFolder TotalItemsInView=\"1\" IncludesLastItemInRange=\"true\"><t:Items>"
                                      "<t:Message><t:ItemId Id=\"AAMkAGI=\"/></t:Message></t:Items></m:RootFolder></m:FindItemResponseMessage>"
                                      "</m:ResponseMessages></m:FindItemResponse>" +
                                      kSoapClose;
    const std::string get_response = std::string(kSoapOpen) +
                                     "<m:GetItemResponse><m:ResponseMessages><m:GetItemResponseMessage ResponseClass=\"Success\">"
                                     "<m:ResponseCode>NoError</m:ResponseCode><m:Items><t:Message><t:ItemId Id=\"AAMkAGI=\"/>"
                                     "<t:Subject>Exchange hello &amp; more</t:Subject><t:Body BodyType=\"Text\">Body from Exchange</t:Body>"
                                     "<t:From><t:Mailbox><t:Name>Alice</t:Name><t:EmailAddress>alice@example.com</t:EmailAddress></t:Mailbox></t:From>"
                                     "<t:ToRecipients><t:Mailbox><t:EmailAddress>me@example.com</t:EmailAddress></t:Mailbox></t:ToRecipients>"
                                     "<t:CcRecipients><t:Mailbox><t:EmailAddress>bob@example.com</t:EmailAddress></t:Mailbox></t:CcRecipients>"
                                     "<t:IsRead>true</t:IsRead><t:InternetMessageId>&lt;ex-1@example.com&gt;</t:InternetMessageId>"
                                     "</t:Message></m:Items></m:GetItemResponseMessage></m:ResponseMessages></m:GetItemResponse>" +
                                     kSoapClose;
    net.replies.push_back(http_response(find_response));
    net.replies.push_back(http_chunked_response(get_response));
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    account.incoming_protocol = network::mail::MailProtocol::Exchange;
    account.imap_host.assign("exchange.example.com");
    account.imap_port = 8080;
    account.imap_security = network::mail::MailSecurity::Plain;
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(transport.receive(account, &received, &error));
    CHECK(error.empty());
    CHECK(received.count() == 1);
    if (received.count() == 1) {
      CHECK(received[0].remote_id.view().equals("AAMkAGI="));
      CHECK(received[0].from.view().equals("Alice <alice@example.com>"));
      CHECK(received[0].to.view().equals("me@example.com"));
      CHECK(received[0].cc.view().equals("bob@example.com"));
      CHECK(received[0].subject.view().equals("Exchange hello & more"));
      CHECK(received[0].body.view().equals("Body from Exchange"));
      CHECK(received[0].message_id.view().equals("<ex-1@example.com>"));
      CHECK(received[0].read);
    }
    const std::string tx = *net.sent;
    CHECK(tx.find("<m:FindItem Traversal=\"Shallow\">") != std::string::npos);
    CHECK(tx.find("MaxEntriesReturned=\"100\" Offset=\"0\" BasePoint=\"Beginning\"") != std::string::npos);
    CHECK(tx.find("<m:ParentFolderIds><t:DistinguishedFolderId Id=\"inbox\"/></m:ParentFolderIds>") != std::string::npos);
    CHECK(tx.find("<m:GetItem>") != std::string::npos);
    CHECK(tx.find("<t:ItemId Id=\"AAMkAGI=\"/>") != std::string::npos);
  }
  {
    // OAuth2: Exchange uses the access token as a Bearer token instead of Basic auth, for Send and Receive.
    FakeNetwork net(a);
    net.accumulate_sent = true;
    const std::string send_response = std::string(kSoapOpen) +
                                      "<m:CreateItemResponse><m:ResponseMessages><m:CreateItemResponseMessage ResponseClass=\"Success\">"
                                      "<m:ResponseCode>NoError</m:ResponseCode><m:Items><t:Message><t:ItemId Id=\"sent-2\"/></t:Message></m:Items>"
                                      "</m:CreateItemResponseMessage></m:ResponseMessages></m:CreateItemResponse>" +
                                      kSoapClose;
    const std::string find_response = std::string(kSoapOpen) +
                                      "<m:FindItemResponse><m:ResponseMessages><m:FindItemResponseMessage ResponseClass=\"Success\">"
                                      "<m:ResponseCode>NoError</m:ResponseCode><m:RootFolder TotalItemsInView=\"0\" IncludesLastItemInRange=\"true\"><t:Items/></m:RootFolder>"
                                      "</m:FindItemResponseMessage></m:ResponseMessages></m:FindItemResponse>" +
                                      kSoapClose;
    net.replies.push_back(http_response(send_response));
    net.replies.push_back(http_response(find_response));
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    account.incoming_protocol = network::mail::MailProtocol::Exchange;
    account.imap_host.assign("exchange.example.com");
    account.imap_port = 8080;
    account.imap_security = network::mail::MailSecurity::Plain;
    account.oauth_token.assign("eyJ0b2tlbi1leGFtcGxl");
    network::mail::OutgoingMail message(a);
    message.to.assign("a@example.com");
    message.subject.assign("OAuth test");
    message.body.assign("Hello");
    String error(a);
    CHECK(transport.send(account, message, &error));
    CHECK(error.empty());
    List<network::mail::IncomingMail> received(a);
    CHECK(transport.receive(account, &received, &error));
    CHECK(error.empty() && received.count() == 0);
    const std::string tx = *net.sent;
    const size_t auth = tx.find("Authorization: Bearer eyJ0b2tlbi1leGFtcGxl\r\n");
    CHECK(auth != std::string::npos);
    CHECK(tx.find("Authorization: Bearer eyJ0b2tlbi1leGFtcGxl\r\n", auth + 1) != std::string::npos);
    CHECK(tx.find("Authorization: Basic ") == std::string::npos);
  }
  {
    // A token with a line break is refused before a connection is made.
    FakeNetwork net(a);
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    account.incoming_protocol = network::mail::MailProtocol::Exchange;
    account.imap_host.assign("exchange.example.com");
    account.imap_port = 8080;
    account.imap_security = network::mail::MailSecurity::Plain;
    account.oauth_token.assign("bad\ntoken");
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(!transport.receive(account, &received, &error));
    CHECK(net.host.empty() && error.view().find("OAuth2 token") != StringView::npos);
  }
  // HTTP 401 is a refused login.
  {
    FakeNetwork net(a);
    net.reply = "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    network::mail::MailEnvironment environment;
    network::mail::MailTransport transport(net, a, environment);
    network::mail::MailAccount account = plain_account(a);
    account.incoming_protocol = network::mail::MailProtocol::Exchange;
    account.imap_host.assign("exchange.example.com");
    account.imap_port = 8080;
    account.imap_security = network::mail::MailSecurity::Plain;
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(!transport.receive(account, &received, &error));
    CHECK(error.view().find("401") != StringView::npos);
  }
  CHECK(a.live == 0);
}

static void test_cancel() {
  TestAllocator a;
  {
    network::mail::MailEnvironment environment;
    network::mail::MailAccount account = plain_account(a);
    network::mail::OutgoingMail message(a);
    message.to.assign("a@example.com");
    message.body.assign("Hi");
  // A server that stops after its greeting: SMTP send waits for the EHLO reply and cancellation ends the wait.
  {
    FakeNetwork net(a);
    net.reply = "220 ready\r\n";
    network::mail::MailTransport transport(net, a, environment);
    CancelAfter cancel;
    cancel.limit = 30;
    String error(a);
    CHECK(!transport.send(account, message, &error, &cancel_check, &cancel));
    CHECK(error.view().find("cancelled") != StringView::npos);
    CHECK(net.sent->find("EHLO") != std::string::npos && net.sent->find("DATA") == std::string::npos);
  }
  // A server that stops after its IMAP greeting: receive waits for the CAPABILITY reply and cancellation ends the wait.
  {
    FakeNetwork net(a);
    net.reply = "* OK ready\r\n";
    network::mail::MailTransport transport(net, a, environment);
    CancelAfter cancel;
    cancel.limit = 30;
    List<network::mail::IncomingMail> received(a);
    String error(a);
    CHECK(!transport.receive(account, &received, &error, &cancel_check, &cancel));
    CHECK(error.view().find("cancelled") != StringView::npos && received.count() == 0);
  }
  // A connection that never completes: cancellation stops the connect wait too.
  {
    FakeNetwork net(a);
    net.block_connect = true;
    network::mail::MailTransport transport(net, a, environment);
    CancelAfter cancel;
    cancel.limit = 5;
    String error(a);
    CHECK(!transport.send(account, message, &error, &cancel_check, &cancel));
    CHECK(error.view().find("cancelled") != StringView::npos);
    }
  }
  CHECK(a.live == 0);
}

int main() {
  test_smtp_send();
  test_imap_receive();
  test_pop3_receive();
  test_exchange();
  test_cancel();
  if (g_failed.load()) {
    printf("%d checks failed\n", g_failed.load());
    return 1;
  }
  printf("mail transport: all checks passed\n");
  return 0;
}
