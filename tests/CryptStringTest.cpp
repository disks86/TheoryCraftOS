// TheoryCraftOS - a minimal UEFI x86_64 operating system.
// Copyright (C) 2026 Christopher Schaefer
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// Host test of crypt32.dll's CryptBinaryToString / CryptStringToBinary (src/Windows/crypt32/base64.inc, built by tests/crypt32_strings_host.c): answers recorded
// from Windows 11's crypt32.dll (the whole behaviour was compared with it under Wine, 13602 probe lines, and Wine's base64 test runs in full under QEMU), then a
// truncation and single-byte mutation sweep of both functions for the sanitizers.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
int CryptBinaryToStringA(const uint8_t *binary, uint32_t size, uint32_t flags, char *string, uint32_t *length);
int CryptBinaryToStringW(const uint8_t *binary, uint32_t size, uint32_t flags, uint16_t *string, uint32_t *length);
int CryptStringToBinaryA(const char *string, uint32_t length, uint32_t flags, uint8_t *binary, uint32_t *size, uint32_t *skip, uint32_t *used);
int CryptStringToBinaryW(const uint16_t *string, uint32_t length, uint32_t flags, uint8_t *binary, uint32_t *size, uint32_t *skip, uint32_t *used);
uint32_t crypt_string_last_error(void);
}

namespace {

int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::printf("CryptStringTest:%d: check failed: %s\n", __LINE__, #cond); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

std::vector<uint8_t> sample(size_t n) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(i * 37 + 11);
  static const char hello[] = "Hello, world! ~\x7f";
  for (size_t i = 0; i < 16 && 3 + i < n; ++i) v[3 + i] = static_cast<uint8_t>(hello[i]);
  return v;
}

// The text of the data in the format, or "" with the error in *error.
std::string encode(const std::vector<uint8_t> &data, uint32_t flags, uint32_t *error = nullptr) {
  uint32_t need = 0;
  if (!CryptBinaryToStringA(data.data(), static_cast<uint32_t>(data.size()), flags, nullptr, &need)) {
    if (error) *error = crypt_string_last_error();
    return "";
  }
  std::string text(need, '\0');
  uint32_t got = need;
  CHECK(CryptBinaryToStringA(data.data(), static_cast<uint32_t>(data.size()), flags, text.data(), &got));
  CHECK(got == need - 1);
  text.resize(got);
  if (error) *error = 0;
  return text;
}

struct Decoded {
  bool ok = false;
  uint32_t error = 0, used = 0, skip = 0;
  std::vector<uint8_t> bytes;
};
Decoded decode(const std::string &text, uint32_t flags, uint32_t length = 0) {
  Decoded d;
  uint32_t need = 0;
  if (!CryptStringToBinaryA(text.c_str(), length, flags, nullptr, &need, &d.skip, &d.used)) {
    d.error = crypt_string_last_error();
    return d;
  }
  d.bytes.resize(need ? need : 1);
  uint32_t got = need;
  d.ok = CryptStringToBinaryA(text.c_str(), length, flags, d.bytes.data(), &got, &d.skip, &d.used) != 0;
  if (!d.ok) d.error = crypt_string_last_error();
  d.bytes.resize(got);
  return d;
}
std::vector<uint8_t> bytes(const char *s) { return std::vector<uint8_t>(s, s + std::strlen(s)); }

void test_encodings() {
  const std::vector<uint8_t> d = sample(17);
  CHECK(encode(d, 1) == "CzBVSGVsbG8sIHdvcmxkISA=\r\n");
  CHECK(encode(d, 0) == "-----BEGIN CERTIFICATE-----\r\nCzBVSGVsbG8sIHdvcmxkISA=\r\n-----END CERTIFICATE-----\r\n");
  CHECK(encode(d, 3) == "-----BEGIN NEW CERTIFICATE REQUEST-----\r\nCzBVSGVsbG8sIHdvcmxkISA=\r\n-----END NEW CERTIFICATE REQUEST-----\r\n");
  CHECK(encode(d, 9) == "-----BEGIN X509 CRL-----\r\nCzBVSGVsbG8sIHdvcmxkISA=\r\n-----END X509 CRL-----\r\n");
  CHECK(encode(d, 4) == "0b 30 55 48 65 6c 6c 6f  2c 20 77 6f 72 6c 64 21\r\n20\r\n");
  CHECK(encode(d, 5) == "0b 30 55 48 65 6c 6c 6f  2c 20 77 6f 72 6c 64 21   .0UHello, world!\r\n20                                                  \r\n");
  CHECK(encode(d, 0xa) == "0000\t0b 30 55 48 65 6c 6c 6f  2c 20 77 6f 72 6c 64 21\r\n0010\t20\r\n");
  CHECK(encode(d, 0xb) == "0000\t0b 30 55 48 65 6c 6c 6f  2c 20 77 6f 72 6c 64 21   .0UHello, world!\r\n0010\t20                                                  \r\n");
  CHECK(encode(d, 0xc) == "0b305548656c6c6f2c20776f726c642120\r\n");
  CHECK(encode(d, 0xd) == "CzBVSGVsbG8sIHdvcmxkISA\r\n");
  // flags
  CHECK(encode(d, 0x40000004) == "0b 30 55 48 65 6c 6c 6f 2c 20 77 6f 72 6c 64 21 20");
  CHECK(encode(d, 0x80000001) == "CzBVSGVsbG8sIHdvcmxkISA=\n");
  CHECK(encode(d, 0x4000000a) == "0000\t0b 30 55 48 65 6c 6c 6f  2c 20 77 6f 72 6c 64 210010\t20");
  CHECK(encode(d, 0x08000001) == "CzBVSGVsbG8sIHdvcmxkISA%3D\r\n");
  uint32_t error = 0;
  CHECK(encode(d, 0x08000004, &error).empty() && error == 13);      // no escapes for hex
  CHECK(encode(d, 0x20000001, &error).empty() && error == 87);      // STRICT is for decoding
  CHECK(encode(d, 0xe, &error).empty() && error == 87);
  CHECK(encode({}, 1, &error).empty() && error == 87);              // nothing to encode
  // offsets of more than four digits
  const std::string big = encode(sample(70000), 0xa);
  CHECK(big.find("\r\n11160\t") != std::string::npos && big.find("\r\n11170\t") == std::string::npos);
  // escapes count in the 64 characters of a line
  const std::string escaped = encode(sample(48), 0x08000001);
  CHECK(escaped.find("%2B") != std::string::npos && escaped.find("\r\n") == 64);
}

void test_short_buffers() {
  const std::vector<uint8_t> d = bytes("abcde");
  char out[80];
  // the A function writes what Windows writes: whole pieces with a NUL after them, base64 one character at a time
  std::memset(out, 0x7e, sizeof(out));
  uint32_t length = 30;
  CHECK(!CryptBinaryToStringA(d.data(), 5, 0, out, &length) && crypt_string_last_error() == 234 && length == 30);
  CHECK(std::memcmp(out, "-----BEGIN CERTIFICATE-----\r\nY", 30) == 0 && out[30] == 0x7e);
  std::memset(out, 0x7e, sizeof(out));
  length = 39;
  CHECK(!CryptBinaryToStringA(d.data(), 5, 0, out, &length) && length == 67);      // (the body is whole: the whole length)
  std::memset(out, 0x7e, sizeof(out));
  length = 9;
  CHECK(!CryptBinaryToStringA(d.data(), 5, 4, out, &length) && length == 9 && std::strcmp(out, "61 62 63") == 0 && out[9] == 0x7e);
  length = 2;
  std::memset(out, 0x7e, sizeof(out));
  CHECK(!CryptBinaryToStringA(d.data(), 5, 0xc, out, &length) && out[0] == 0x7e);      // (not even a byte fits)
  // the W function writes nothing, and says the same length
  uint16_t wide[80];
  std::memset(wide, 0x7e, sizeof(wide));
  length = 30;
  CHECK(!CryptBinaryToStringW(d.data(), 5, 0, wide, &length) && length == 30 && wide[0] == 0x7e7e);
}

void test_decoding() {
  // base64, the way Windows reads it
  Decoded r = decode("A", 1);
  CHECK(r.ok && r.bytes == std::vector<uint8_t>{0x04} && r.used == 1);      // a group of one character
  r = decode("V", 1);
  CHECK(r.ok && r.bytes == bytes("T"));
  r = decode("QUJD!RA==", 1);
  CHECK(r.ok && r.bytes == bytes("ABC") && r.used == 1);      // an invalid character after a whole group ends the data
  r = decode("QU!", 1);
  CHECK(!r.ok && r.error == 13);
  r = decode("-_8", 1);
  CHECK(r.ok && r.bytes == (std::vector<uint8_t>{0xfb, 0xff}) && r.used == 0xd);      // base64url in plain base64
  r = decode("A-B+", 1);
  CHECK(!r.ok && r.error == 13);      // the two alphabets mixed
  r = decode("AA-A==", 1);
  CHECK(!r.ok && r.error == 13);      // base64url has no padding
  r = decode("AAAA-+", 1);
  CHECK(r.ok && r.bytes.size() == 3 && r.used == 1);      // (read again in the standard alphabet, where '-' ends the data)
  r = decode("AA=", 1);
  CHECK(!r.ok && r.error == 13);
  r = decode("AAAA====", 1);
  CHECK(r.ok && r.bytes.size() == 3);
  r = decode("AAAA====", 0x20000001);
  CHECK(!r.ok && r.error == 13);      // STRICT: nothing after the padding
  r = decode("-", 0x20000001);
  CHECK(!r.ok && r.error == 13);      // STRICT: the format's alphabet only
  r = decode("AA%3D%3D", 0x08000001);
  CHECK(r.ok && r.bytes == std::vector<uint8_t>{0x00});
  r = decode("QU%4A", 0x08000001);
  CHECK(r.ok && r.bytes == bytes("AB"));
  r = decode("AA", 0x80000001);
  CHECK(!r.ok && r.error == 13);      // NOCR is not for decoding
  // PEM
  r = decode("junk\r\n-----BEGIN CERTIFICATE-----\r\nQUJD\r\n-----END CERTIFICATE-----\r\n", 0);
  CHECK(r.ok && r.bytes == bytes("ABC") && r.skip == 6 && r.used == 0);
  r = decode("-----BEGIN-----VVVV-----END-----", 0);
  CHECK(!r.ok && r.error == 13);
  r = decode("-----BEGIN X509 CRL-----\r\nQUJD\r\n-----END X509 CRL-----\r\n", 6);
  CHECK(r.ok && r.used == 0);
  // hex
  r = decode("0a 0B", 4);
  CHECK(r.ok && r.bytes == (std::vector<uint8_t>{0x0a, 0x0b}));
  r = decode("41-42,43", 4);
  CHECK(r.ok && r.bytes == bytes("ABC"));
  r = decode("1122q", 4);
  CHECK(!r.ok && r.error == 13);
  r = decode("41 42   AB", 5);
  CHECK(r.ok && r.bytes == (std::vector<uint8_t>{0x41, 0x42, 0xab}));
  r = decode("41 42   ABC", 5);
  CHECK(!r.ok);      // (more characters than bytes)
  r = decode("41   A\r\n42   B", 5);
  CHECK(!r.ok);      // (a short line with characters must be the last)
  r = decode("0000  41 42 43", 8);
  CHECK(r.ok && r.used == 0xa && r.bytes == bytes("ABC"));
  r = decode("0010\t41\r\n0000\t42", 0xa);
  CHECK(!r.ok);      // (an offset that goes back)
  r = decode("0a 0B", 0xa);
  CHECK(!r.ok);      // (an offset has four digits at least)
  // binary and any
  r = decode("AA=", 7);
  CHECK(r.ok && r.used == 2 && r.bytes == bytes("AA="));
  uint16_t wide_ab[] = {'A', 'B', 0};
  uint8_t out[8];
  uint32_t size = sizeof(out), skip = 9, used = 9;
  CHECK(CryptStringToBinaryW(wide_ab, 0, 2, out, &size, &skip, &used) && size == 1 && out[0] == 'A');      // (Windows: the bytes up to the first zero byte)
  uint16_t empty[] = {0};
  size = sizeof(out), skip = 9, used = 9;
  CHECK(!CryptStringToBinaryW(empty, 0, 1, out, &size, &skip, &used) && crypt_string_last_error() == 87 && skip == 9 && used == 9);
  // the buffer that is too small
  size = 1;
  CHECK(!CryptStringToBinaryA("AAA", 0, 1, out, &size, nullptr, nullptr) && crypt_string_last_error() == 234);
  size = 1;
  CHECK(!CryptStringToBinaryA("AAA=", 0, 1, out, &size, nullptr, nullptr) && crypt_string_last_error() == 13);
  size = 1;
  out[0] = 0xcc;
  CHECK(!CryptStringToBinaryA("0102", 0, 4, out, &size, nullptr, nullptr) && crypt_string_last_error() == 234 && out[0] == 1);
}

// Every format, every flag: what is encoded decodes to the same bytes.
void test_round_trips() {
  static const uint32_t formats[] = {0, 1, 3, 4, 5, 9, 0xa, 0xb, 0xc, 0xd};
  static const uint32_t flags[] = {0, 0x80000000u, 0x40000000u};
  for (size_t n : {1, 2, 3, 15, 16, 17, 31, 32, 33, 48, 100, 300}) {
    const std::vector<uint8_t> d = sample(n);
    for (uint32_t format : formats) {
      for (uint32_t flag : flags) {
        if (flag == 0x40000000u && (format == 5 || format == 0xa || format == 0xb)) continue;      // (lines run together: Windows cannot read those back either)
        const std::string text = encode(d, format | flag);
        const Decoded r = decode(text, format);
        CHECK(r.ok);
        CHECK(r.bytes == d);
        if (!r.ok || r.bytes != d) std::printf("  n=%zu format=%x flags=%x\n", n, format, flag);
      }
    }
  }
}

// Cut short and changed texts and data, every format and flag, both functions, A and W: nothing is read or written outside the buffers (the sanitizers watch), and
// what is said agrees with what is written.
void test_mutations() {
  std::vector<std::string> texts;
  const std::vector<uint8_t> d = sample(40);
  for (uint32_t format : {0u, 1u, 3u, 4u, 5u, 9u, 0xau, 0xbu, 0xcu, 0xdu}) texts.push_back(encode(d, format));
  texts.push_back("-----BEGIN X-----\nQUJD\n-----END Y-----\n");
  texts.push_back("YWJj%3D%2B%2F%41");
  unsigned seed = 12345;
  auto next = [&]() { seed = seed * 1103515245u + 12345u; return seed >> 16; };
  static const uint32_t decode_flags[] = {0, 0x20000000u, 0x08000000u, 0x28000000u};
  for (const std::string &original : texts) {
    std::vector<std::string> cases;
    for (size_t cut = 0; cut <= original.size(); cut += 1 + original.size() / 40) cases.push_back(original.substr(0, cut));
    for (int k = 0; k < 60; ++k) {
      std::string changed = original;
      changed[next() % changed.size()] = static_cast<char>(next() & 0xff);
      cases.push_back(changed);
    }
    for (const std::string &text : cases) {
      for (uint32_t format = 0; format <= 0xe; ++format) {
        for (uint32_t flag : decode_flags) {
          for (uint32_t capacity : {0u, 1u, 7u, 64u}) {
            std::vector<uint8_t> out(capacity + 16, 0xcc);
            uint32_t size = capacity, skip = 0, used = 0;
            const bool ok = CryptStringToBinaryA(text.c_str(), static_cast<uint32_t>(text.size()), format | flag, capacity ? out.data() : nullptr, &size, &skip, &used);
            if (ok && capacity) CHECK(size <= capacity);
            for (size_t i = capacity; i < out.size(); ++i) CHECK(out[i] == 0xcc);
            std::vector<uint16_t> wide(text.begin(), text.end());
            wide.push_back(0);
            size = capacity;
            CryptStringToBinaryW(wide.data(), static_cast<uint32_t>(text.size()), format | flag, capacity ? out.data() : nullptr, &size, &skip, &used);
            for (size_t i = capacity; i < out.size(); ++i) CHECK(out[i] == 0xcc);
          }
        }
      }
    }
  }
  // the encoder with every buffer size
  for (uint32_t format = 0; format <= 0xd; ++format) {
    for (uint32_t flag : {0u, 0x80000000u, 0x40000000u, 0x08000000u}) {
      const std::vector<uint8_t> data = sample(1 + next() % 70);
      uint32_t need = 0;
      if (!CryptBinaryToStringA(data.data(), static_cast<uint32_t>(data.size()), format | flag, nullptr, &need)) continue;
      for (uint32_t size = 0; size <= need + 1; ++size) {
        std::vector<char> text(size + 8, 0x7e);
        uint32_t length = size;
        CryptBinaryToStringA(data.data(), static_cast<uint32_t>(data.size()), format | flag, text.data(), &length);
        for (size_t i = size; i < text.size(); ++i) CHECK(text[i] == 0x7e);
        std::vector<uint16_t> wide(size + 8, 0x7e7e);
        length = size;
        CryptBinaryToStringW(data.data(), static_cast<uint32_t>(data.size()), format | flag, wide.data(), &length);
        for (size_t i = size; i < wide.size(); ++i) CHECK(wide[i] == 0x7e7e);
      }
    }
  }
}

}  // namespace

int main() {
  test_encodings();
  test_short_buffers();
  test_decoding();
  test_round_trips();
  test_mutations();
  if (g_failures) {
    std::printf("CryptStringTest: %d checks failed\n", g_failures);
    return 1;
  }
  std::printf("CryptStringTest: all passed\n");
  return 0;
}
