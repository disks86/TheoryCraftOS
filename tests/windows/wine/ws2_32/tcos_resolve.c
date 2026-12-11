/* Tests of TheoryCraftOS's ws2_32.dll: IPv4 addresses in the standard in_addr layout (the first octet first in memory) on every path, address text (inet_pton / inet_ntop),
 * and name resolution without DNS (numeric addresses, localhost, this machine's name), as Godot's IP layer uses them.
 * Copyright (C) 2026 Christopher Schaefer. Licensed under the GNU Affero General Public License, version 3 or later. */

#include <stdarg.h>
#include <stdio.h>

#include "winsock2.h"
#include "ws2tcpip.h"
#include "windef.h"
#include "winbase.h"
#include "iphlpapi.h"
#include "wine/test.h"

static void test_byte_order(void)
{
    struct in_addr in;
    const BYTE *b = (const BYTE *)&in;

    in.s_addr = inet_addr("10.0.2.5");
    ok(in.s_addr == htonl(0x0A000205), "inet_addr %#lx\n", in.s_addr);
    ok(b[0] == 10 && b[1] == 0 && b[2] == 2 && b[3] == 5, "the first octet comes first in memory: %u.%u.%u.%u\n", b[0], b[1], b[2], b[3]);
    ok(!strcmp(inet_ntoa(in), "10.0.2.5"), "inet_ntoa %s\n", inet_ntoa(in));
    in.s_addr = htonl(INADDR_LOOPBACK);
    ok(!strcmp(inet_ntoa(in), "127.0.0.1"), "htonl(INADDR_LOOPBACK) is %s\n", inet_ntoa(in));
}

static void test_text(void)
{
    static const struct { const char *text; BYTE bytes[16]; const char *canonical; } v6[] =
    {
        {"::1", {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1}, "::1"},
        {"::", {0}, "::"},
        {"2001:DB8::1", {0x20,0x01,0x0d,0xb8,0,0,0,0,0,0,0,0,0,0,0,1}, "2001:db8::1"},
        {"fe80:0:0:0:1:2:3:4", {0xfe,0x80,0,0,0,0,0,0,0,1,0,2,0,3,0,4}, "fe80::1:2:3:4"},
        {"::ffff:1.2.3.4", {0,0,0,0,0,0,0,0,0,0,0xff,0xff,1,2,3,4}, "::ffff:1.2.3.4"},
        {"1:0:0:2:0:0:0:3", {0,1,0,0,0,0,0,2,0,0,0,0,0,0,0,3}, "1:0:0:2::3"},
    };
    static const char *bad6[] = {":::", "1::2::3", "12345::", "1:2:3:4:5:6:7:8:9", "g::1", ":1", "1:2:3:4:5:6:7"};
    static const char *bad4[] = {"1.2.3", "1.2.3.4.5", "256.1.1.1", "1.2.3.", " 1.2.3.4", "1.2.3.4x", "0x1.2.3.4"};
    BYTE out[16];
    char text[64];
    WCHAR wtext[64];
    unsigned i;

    ok(inet_pton(AF_INET, "192.168.1.200", out) == 1 && out[0] == 192 && out[3] == 200, "inet_pton IPv4\n");
    for (i = 0; i < ARRAY_SIZE(bad4); i++) ok(inet_pton(AF_INET, bad4[i], out) == 0, "inet_pton accepted %s\n", bad4[i]);
    for (i = 0; i < ARRAY_SIZE(v6); i++)
    {
        ok(inet_pton(AF_INET6, v6[i].text, out) == 1 && !memcmp(out, v6[i].bytes, 16), "inet_pton %s\n", v6[i].text);
        ok(inet_ntop(AF_INET6, v6[i].bytes, text, sizeof(text)) && !strcmp(text, v6[i].canonical), "inet_ntop %s: %s\n", v6[i].canonical, text);
    }
    for (i = 0; i < ARRAY_SIZE(bad6); i++) ok(inet_pton(AF_INET6, bad6[i], out) == 0, "inet_pton accepted %s\n", bad6[i]);
    ok(inet_pton(AF_APPLETALK, "1.2.3.4", out) == -1 && WSAGetLastError() == WSAEAFNOSUPPORT, "an unknown family\n");
    out[0] = 10; out[1] = 0; out[2] = 2; out[3] = 15;
    ok(inet_ntop(AF_INET, out, text, sizeof(text)) && !strcmp(text, "10.0.2.15"), "inet_ntop IPv4 %s\n", text);
    ok(inet_ntop(AF_INET, out, text, 9) == NULL, "a buffer one short\n");
    ok(InetPtonW(AF_INET, L"8.8.4.4", out) == 1 && out[0] == 8 && out[2] == 4, "InetPtonW\n");
    ok(InetNtopW(AF_INET, out, wtext, ARRAY_SIZE(wtext)) && !lstrcmpW(wtext, L"8.8.4.4"), "InetNtopW %s\n", wine_dbgstr_w(wtext));
}

static const BYTE *address_of(const ADDRINFOA *ai) { return (const BYTE *)&((const SOCKADDR_IN *)ai->ai_addr)->sin_addr; }
static USHORT port_of(const ADDRINFOA *ai) { return ntohs(((const SOCKADDR_IN *)ai->ai_addr)->sin_port); }

static void test_getaddrinfo(void)
{
    ADDRINFOA hints, *ai = (ADDRINFOA *)0xdeadbeef;
    ADDRINFOW whints, *wai = NULL;
    char host[64], service[16];
    SOCKADDR_IN sin;
    int ret;

    ret = getaddrinfo("127.0.0.1", "80", NULL, &ai);
    ok(!ret && ai, "numeric address: %d\n", ret);
    if (ai && ai != (ADDRINFOA *)0xdeadbeef)
    {
        ok(ai->ai_family == AF_INET && ai->ai_addrlen == sizeof(SOCKADDR_IN) && !ai->ai_next, "family %d length %Iu\n", ai->ai_family, ai->ai_addrlen);
        ok(address_of(ai)[0] == 127 && address_of(ai)[3] == 1 && port_of(ai) == 80, "127.0.0.1:80 -> %u...%u:%u\n", address_of(ai)[0], address_of(ai)[3], port_of(ai));
        freeaddrinfo(ai);
    }
    ai = NULL;
    /* localhost is ::1 and then 127.0.0.1, as on Windows */
    ok(!getaddrinfo("localhost", NULL, NULL, &ai) && ai && ai->ai_family == AF_INET6 && ai->ai_next && ai->ai_next->ai_family == AF_INET &&
       address_of(ai->ai_next)[0] == 127 && address_of(ai->ai_next)[3] == 1, "localhost\n");
    freeaddrinfo(ai);
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    ai = NULL;
    ok(!getaddrinfo("localhost", NULL, &hints, &ai) && ai && ai->ai_family == AF_INET && !ai->ai_next && address_of(ai)[0] == 127, "localhost for AF_INET\n");
    freeaddrinfo(ai);
    memset(&hints, 0, sizeof(hints));
    hints.ai_flags = AI_PASSIVE;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    ai = NULL;
    ok(!getaddrinfo(NULL, "8080", &hints, &ai) && ai, "passive\n");
    if (ai)
    {
        ok(!*(const DWORD *)address_of(ai) && port_of(ai) == 8080 && ai->ai_socktype == SOCK_STREAM, "the wildcard\n");
        freeaddrinfo(ai);
    }
    ai = (ADDRINFOA *)0xdeadbeef;
    ret = getaddrinfo("no-such-host.invalid", NULL, NULL, &ai);
    ok(ret == WSAHOST_NOT_FOUND && ai == NULL, "an unknown name: %d %p\n", ret, ai);
    hints.ai_flags = AI_NUMERICHOST;
    hints.ai_family = AF_UNSPEC;
    ok(getaddrinfo("localhost", NULL, &hints, &ai) == WSAHOST_NOT_FOUND, "AI_NUMERICHOST with a name\n");
    hints.ai_flags = 0;
    hints.ai_family = AF_INET6;
    ok(getaddrinfo("127.0.0.1", NULL, &hints, &ai) == WSAHOST_NOT_FOUND, "an IPv4 address for AF_INET6\n");
    ai = NULL;
    ok(!getaddrinfo("::1", "443", NULL, &ai) && ai && ai->ai_family == AF_INET6 && ai->ai_addrlen == sizeof(SOCKADDR_IN6), "::1\n");
    freeaddrinfo(ai);
    ai = NULL;
    ok(!getaddrinfo("127.0.0.1", "https", NULL, &ai) && ai && port_of(ai) == 443, "a named service\n");
    freeaddrinfo(ai);
    ok(getaddrinfo("127.0.0.1", "no-such-service", NULL, &ai) == WSATYPE_NOT_FOUND, "an unknown service\n");
    ok(getaddrinfo(NULL, NULL, NULL, &ai) == WSAHOST_NOT_FOUND, "neither node nor service\n");

    memset(&whints, 0, sizeof(whints));
    whints.ai_flags = AI_CANONNAME;
    ok(!GetAddrInfoW(L"localhost", L"21", &whints, &wai) && wai, "GetAddrInfoW\n");
    if (wai)
    {
        ok(wai->ai_canonname && !lstrcmpW(wai->ai_canonname, L"localhost"), "canonical name %s\n", wine_dbgstr_w(wai->ai_canonname));
        ok(ntohs(((SOCKADDR_IN *)wai->ai_addr)->sin_port) == 21, "port\n");
        FreeAddrInfoW(wai);
    }

    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(6007);
    sin.sin_addr.s_addr = inet_addr("10.0.2.2");
    ok(!getnameinfo((SOCKADDR *)&sin, sizeof(sin), host, sizeof(host), service, sizeof(service), NI_NUMERICHOST | NI_NUMERICSERV), "getnameinfo\n");
    ok(!strcmp(host, "10.0.2.2") && !strcmp(service, "6007"), "getnameinfo %s %s\n", host, service);
    ok(getnameinfo((SOCKADDR *)&sin, sizeof(sin), host, sizeof(host), NULL, 0, NI_NAMEREQD) == WSAHOST_NOT_FOUND, "NI_NAMEREQD without DNS\n");
}

static void test_own_name(void)
{
    char name[256];
    ADDRINFOA *ai = NULL;

    ok(!gethostname(name, sizeof(name)) && name[0], "gethostname %s\n", name);
    ok(gethostname(name, 1) == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT, "a short buffer\n");
    /* its IPv6 address first when it has a global one (as on Windows), and its IPv4 address */
    ok(!getaddrinfo(name, NULL, NULL, &ai) && ai, "this machine's name resolves\n");
    {
        const ADDRINFOA *p;
        BOOL ipv4 = FALSE;
        for (p = ai; p; p = p->ai_next) ipv4 |= p->ai_family == AF_INET;
        ok(ipv4, "this machine's name has its IPv4 address\n");
    }
    freeaddrinfo(ai);
}

/* The address getsockname gives (the socket service's path) is the one the adapter list has (iphlpapi's path): both in the in_addr layout. */
static void test_socket_address(void)
{
    IP_ADAPTER_ADDRESSES *list, *aa;
    SOCKADDR_IN sin;
    ULONG size = 0;
    int length = sizeof(sin);
    SOCKET s;
    DWORD expected = 0;

    GetAdaptersAddresses(AF_INET, 0, NULL, NULL, &size);
    list = HeapAlloc(GetProcessHeap(), 0, size);
    if (!GetAdaptersAddresses(AF_INET, 0, NULL, list, &size))
        for (aa = list; aa && !expected; aa = aa->Next)
            if (aa->IfType != IF_TYPE_SOFTWARE_LOOPBACK && aa->FirstUnicastAddress)
                expected = ((SOCKADDR_IN *)aa->FirstUnicastAddress->Address.lpSockaddr)->sin_addr.s_addr;
    HeapFree(GetProcessHeap(), 0, list);
    if (!expected)
    {
        skip("no configured network interface\n");
        return;
    }
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(s != INVALID_SOCKET, "socket %d\n", WSAGetLastError());
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    ok(!bind(s, (SOCKADDR *)&sin, sizeof(sin)), "bind %d\n", WSAGetLastError());
    ok(!getsockname(s, (SOCKADDR *)&sin, &length), "getsockname %d\n", WSAGetLastError());
    ok(sin.sin_addr.s_addr == expected, "getsockname %s, adapter %#lx\n", inet_ntoa(sin.sin_addr), expected);
    ok(sin.sin_port != 0, "a port was picked\n");
    closesocket(s);
}

/* A server and a client in this process over 127.0.0.1, as Godot's game connects to its editor's debugger. */
static void test_loopback(void)
{
    SOCKADDR_IN address, peer;
    SOCKET listener, client, server, udp_a, udp_b;
    int length;
    char buffer[64];

    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(6007);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok(!bind(listener, (SOCKADDR *)&address, sizeof(address)), "bind %d\n", WSAGetLastError());
    ok(!listen(listener, 4), "listen %d\n", WSAGetLastError());
    client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(!connect(client, (SOCKADDR *)&address, sizeof(address)), "connect to 127.0.0.1: %d\n", WSAGetLastError());
    length = sizeof(peer);
    server = accept(listener, (SOCKADDR *)&peer, &length);
    ok(server != INVALID_SOCKET, "accept %d\n", WSAGetLastError());
    ok(peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "the client is at %s\n", inet_ntoa(peer.sin_addr));
    ok(send(client, "hello editor", 13, 0) == 13, "send %d\n", WSAGetLastError());
    memset(buffer, 0, sizeof(buffer));
    ok(recv(server, buffer, sizeof(buffer), 0) == 13 && !strcmp(buffer, "hello editor"), "recv %s\n", buffer);
    ok(send(server, "hello game", 11, 0) == 11, "send back %d\n", WSAGetLastError());
    memset(buffer, 0, sizeof(buffer));
    ok(recv(client, buffer, sizeof(buffer), 0) == 11 && !strcmp(buffer, "hello game"), "recv back %s\n", buffer);
    length = sizeof(peer);
    ok(!getsockname(client, (SOCKADDR *)&peer, &length) && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "client end %s\n", inet_ntoa(peer.sin_addr));
    length = sizeof(peer);
    ok(!getpeername(client, (SOCKADDR *)&peer, &length) && peer.sin_port == htons(6007), "server end port %u\n", ntohs(peer.sin_port));
    closesocket(client);
    ok(recv(server, buffer, sizeof(buffer), 0) == 0, "the close reaches the server\n");
    closesocket(server);
    closesocket(listener);

    udp_a = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    udp_b = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    address.sin_port = htons(6008);
    ok(!bind(udp_a, (SOCKADDR *)&address, sizeof(address)), "udp bind %d\n", WSAGetLastError());
    ok(sendto(udp_b, "datagram", 9, 0, (SOCKADDR *)&address, sizeof(address)) == 9, "sendto %d\n", WSAGetLastError());
    length = sizeof(peer);
    memset(buffer, 0, sizeof(buffer));
    ok(recvfrom(udp_a, buffer, sizeof(buffer), 0, (SOCKADDR *)&peer, &length) == 9 && !strcmp(buffer, "datagram"), "recvfrom %s\n", buffer);
    ok(peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "from %s\n", inet_ntoa(peer.sin_addr));
    closesocket(udp_a);
    closesocket(udp_b);
}

/* Reverse lookups: loopback and this machine's own addresses are its name (as on Windows, which asks no DNS server for them); the flags and
 * the argument errors of getnameinfo, GetNameInfoW and gethostbyaddr as Windows has them. */
static void test_reverse(void)
{
    char own[256], host[256], service[32], first[256];
    WCHAR whost[256], wservice[32];
    SOCKADDR_IN sin;
    SOCKADDR_IN6 sin6;
    struct in_addr loop;
    HOSTENT *he;
    char *dot;

    ok(!gethostname(own, sizeof(own)), "gethostname\n");
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(80);
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok(!getnameinfo((SOCKADDR *)&sin, sizeof(sin), host, sizeof(host), service, sizeof(service), NI_NAMEREQD), "loopback by name\n");
    ok(!_stricmp(host, own), "loopback is this machine: %s (%s)\n", host, own);
    ok(!strcmp(service, "http"), "port 80 is %s\n", service);
    ok(!getnameinfo((SOCKADDR *)&sin, sizeof(sin), host, sizeof(host), service, sizeof(service), NI_NUMERICSERV), "NI_NUMERICSERV\n");
    ok(!strcmp(service, "80"), "port 80 by number %s\n", service);
    sin.sin_port = htons(53);
    ok(!getnameinfo((SOCKADDR *)&sin, sizeof(sin), NULL, 0, service, sizeof(service), NI_DGRAM), "NI_DGRAM\n");
    ok(!strcmp(service, "domain"), "UDP 53 is %s\n", service);
    sin.sin_port = htons(80);
    strcpy(first, own);
    dot = strchr(first, '.');
    if (dot) *dot = 0;
    ok(!getnameinfo((SOCKADDR *)&sin, sizeof(sin), host, sizeof(host), NULL, 0, NI_NOFQDN), "NI_NOFQDN\n");
    ok(!_stricmp(host, first) && !strchr(host, '.'), "NI_NOFQDN gives %s\n", host);

    /* the errors */
    ok(getnameinfo((SOCKADDR *)&sin, sizeof(sin), host, sizeof(host), NULL, 0, NI_NUMERICHOST | NI_NAMEREQD) == WSAEINVAL, "NUMERICHOST with NAMEREQD\n");
    ok(getnameinfo((SOCKADDR *)&sin, sizeof(sin), NULL, 0, NULL, 0, 0) == WSAHOST_NOT_FOUND, "neither buffer\n");
    ok(getnameinfo((SOCKADDR *)&sin, sizeof(sin) - 1, host, sizeof(host), NULL, 0, 0) == WSAEFAULT, "a short address\n");
    ok(getnameinfo(NULL, sizeof(sin), host, sizeof(host), NULL, 0, 0) == WSAEFAULT, "no address\n");
    ok(getnameinfo((SOCKADDR *)&sin, sizeof(sin), host, 3, NULL, 0, NI_NUMERICHOST) == WSAEFAULT, "a host buffer too small\n");
    sin.sin_family = AF_UNIX;
    ok(getnameinfo((SOCKADDR *)&sin, sizeof(sin), host, sizeof(host), NULL, 0, 0) == WSAEAFNOSUPPORT, "another family\n");
    sin.sin_family = AF_INET;

    /* IPv6 loopback, numerically with its scope */
    memset(&sin6, 0, sizeof(sin6));
    sin6.sin6_family = AF_INET6;
    sin6.sin6_addr.s6_addr[15] = 1;
    ok(!getnameinfo((SOCKADDR *)&sin6, sizeof(sin6), host, sizeof(host), NULL, 0, NI_NAMEREQD), "::1 by name\n");
    ok(!_stricmp(host, own), "::1 is this machine: %s\n", host);
    sin6.sin6_addr.s6_addr[0] = 0xfe;
    sin6.sin6_addr.s6_addr[1] = 0x80;
    sin6.sin6_scope_id = 3;
    ok(!getnameinfo((SOCKADDR *)&sin6, sizeof(sin6), host, sizeof(host), NULL, 0, NI_NUMERICHOST), "fe80::1 numerically\n");
    ok(!strcmp(host, "fe80::1%3"), "fe80::1 with its scope: %s\n", host);

    /* GetNameInfoW: the same in UTF-16, the sizes in characters */
    ok(!GetNameInfoW((SOCKADDR *)&sin, sizeof(sin), whost, ARRAY_SIZE(whost), wservice, ARRAY_SIZE(wservice), NI_NUMERICHOST | NI_NUMERICSERV), "GetNameInfoW\n");
    ok(!lstrcmpW(whost, L"127.0.0.1") && !lstrcmpW(wservice, L"80"), "GetNameInfoW %s %s\n", wine_dbgstr_w(whost), wine_dbgstr_w(wservice));
    ok(GetNameInfoW((SOCKADDR *)&sin, sizeof(sin), whost, 3, NULL, 0, NI_NUMERICHOST) == WSAEFAULT, "GetNameInfoW: too small\n");

    /* gethostbyaddr */
    loop.s_addr = htonl(INADDR_LOOPBACK);
    he = gethostbyaddr((const char *)&loop, sizeof(loop), AF_INET);
    ok(he != NULL, "gethostbyaddr(127.0.0.1) %d\n", WSAGetLastError());
    if (he)
    {
        ok(!_stricmp(he->h_name, own), "gethostbyaddr names %s\n", he->h_name);
        ok(he->h_addrtype == AF_INET && he->h_length == 4, "type %d length %d\n", he->h_addrtype, he->h_length);
        ok(he->h_addr_list[0] && !memcmp(he->h_addr_list[0], &loop, 4) && !he->h_addr_list[1], "the address list\n");
        ok(he->h_aliases && !he->h_aliases[0], "no aliases\n");
    }
    WSASetLastError(0);
    ok(!gethostbyaddr((const char *)&loop, 3, AF_INET) && WSAGetLastError() == WSAEFAULT, "a short address: %d\n", WSAGetLastError());
    WSASetLastError(0);
    ok(!gethostbyaddr((const char *)&loop, sizeof(loop), AF_IPX) && WSAGetLastError() == WSAEAFNOSUPPORT, "another family: %d\n", WSAGetLastError());
}

START_TEST(tcos_resolve)
{
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
    test_byte_order();
    test_text();
    test_getaddrinfo();
    test_own_name();
    test_socket_address();
    test_loopback();
    test_reverse();
    WSACleanup();
}
