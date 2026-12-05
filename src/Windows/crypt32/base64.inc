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

/* crypt32.dll: CryptBinaryToStringA/W and CryptStringToBinaryA/W, every format of Windows 10/11 (base64 with and without PEM headers, base64url, hex with and without
 * addresses and the ASCII column, raw hex, the binary copy, the "any" formats) and the flags NOCR, NOCRLF, PERCENTESCAPE and STRICT. Checked byte for byte against
 * Windows 11's crypt32.dll, including what the A function leaves in a buffer that is too small: Windows writes the text in pieces, a piece only if it fits, and most
 * pieces are followed by a NUL. Included by crypt32.c. */

/* ---- the text that is made, with where its pieces end ---- */

enum { PIECE_UNIT, PIECE_STREAM, PIECE_TAIL, PIECE_ATOMIC };      /* written whole with a NUL after it (else the length is the buffer's); one character at a time; like a unit, but a
                                                     * failure there reports the whole length; whole or not at all, without a NUL */
typedef struct { DWORD end; DWORD kind; } Piece;
typedef struct {
  WCHAR *text;
  DWORD length, capacity;
  Piece *pieces;
  DWORD piece_count, piece_capacity;
  BOOL failed;      /* (out of memory, or longer than a DWORD can count) */
} Text;

static BOOL text_reserve(void **data, DWORD *capacity, DWORD needed, DWORD element) {
  if (needed <= *capacity) return TRUE;
  DWORD grown = *capacity < 64 ? 64 : *capacity;
  while (grown < needed) {
    if (grown > 0x7FFFFFFFu / 2) { grown = needed; break; }
    grown *= 2;
  }
  if ((ULONGLONG)grown * element > 0x7FFFFFFFu) return FALSE;
  void *bigger = heap_alloc((SIZE_T)grown * element);
  if (!bigger) return FALSE;
  if (*data) { mem_copy(bigger, *data, (SIZE_T)*capacity * element); heap_free(*data); }
  *data = bigger;
  *capacity = grown;
  return TRUE;
}
static void text_put(Text *t, const char *s, DWORD n) {
  if (t->failed) return;
  if (n > 0xFFFFFFF0u - t->length || !text_reserve((void **)&t->text, &t->capacity, t->length + n + 1, sizeof(WCHAR))) { t->failed = TRUE; return; }
  for (DWORD i = 0; i < n; ++i) t->text[t->length + i] = (BYTE)s[i];
  t->length += n;
}
static void text_puts(Text *t, const char *s) { DWORD n = 0; while (s[n]) ++n; text_put(t, s, n); }
static void text_char(Text *t, char c) { text_put(t, &c, 1); }
static void text_mark(Text *t, DWORD kind) {
  if (t->failed) return;
  if (!text_reserve((void **)&t->pieces, &t->piece_capacity, t->piece_count + 1, sizeof(Piece))) { t->failed = TRUE; return; }
  t->pieces[t->piece_count].end = t->length;
  t->pieces[t->piece_count].kind = kind;
  ++t->piece_count;
}
static void text_free(Text *t) { heap_free(t->text); heap_free(t->pieces); }

static const char hex_digits[] = "0123456789abcdef";
static void text_hex_byte(Text *t, BYTE b) { char d[2] = {hex_digits[b >> 4], hex_digits[b & 15]}; text_put(t, d, 2); }

/* ---- encoding ---- */

#define STRING_FORMAT_MASK 0xFFu
#define STRING_FLAGS_ENCODE (CRYPT_STRING_NOCR | CRYPT_STRING_NOCRLF | 0x08000000u /* CRYPT_STRING_PERCENTESCAPE */)

/* Base64 (or base64url: no padding), 64 characters to a line, each line ended by sep; with the PEM header and trailer around it. */
static void encode_base64(Text *t, const BYTE *in, DWORD n, const char *label, const char *sep, BOOL url, BOOL percent) {
  static const char standard[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  static const char url_safe[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  const char *alphabet = url ? url_safe : standard;
  if (label) {
    text_puts(t, "-----BEGIN ");
    text_puts(t, label);
    text_puts(t, "-----");
    text_mark(t, PIECE_UNIT);
    text_puts(t, sep);
  }
  DWORD column = 0, line_start = t->length;
  for (DWORD i = 0; i < n; i += 3) {
    const DWORD left = n - i;
    const BYTE b0 = in[i], b1 = left > 1 ? in[i + 1] : 0, b2 = left > 2 ? in[i + 2] : 0;
    char quad[4] = {alphabet[b0 >> 2], alphabet[((b0 & 3) << 4) | (b1 >> 4)], alphabet[((b1 & 15) << 2) | (b2 >> 6)], alphabet[b2 & 63]};
    const DWORD real = left >= 3 ? 4 : left + 1;
    for (DWORD k = 0; k < 4; ++k) {
      if (k >= real) {
        if (url) break;
        if (percent) text_puts(t, "%3D"); else text_char(t, '=');
      } else if (percent && quad[k] == '+') {
        text_puts(t, "%2B");
      } else if (percent && quad[k] == '/') {
        text_puts(t, "%2F");
      } else {
        text_char(t, quad[k]);
      }
      if (label && i == 0 && k == 0) text_mark(t, PIECE_ATOMIC);      /* (the line break after the header goes with the first character) */
      column = t->length - line_start;      /* (a line is 64 characters of text, escapes counted whole) */
      if (column >= 64) { text_puts(t, sep); line_start = t->length; column = 0; }
    }
  }
  if (column) text_puts(t, sep);
  if (label) {
    text_mark(t, PIECE_STREAM);
    text_puts(t, "-----END ");
    text_puts(t, label);
    text_puts(t, "-----");
    text_mark(t, PIECE_TAIL);
    text_puts(t, sep);
  } else {
    text_mark(t, PIECE_STREAM);
  }
  text_mark(t, PIECE_TAIL);
}

/* Hex: 16 bytes to a line ("xx xx ... xx  xx ..."), with the offset before it (HEXADDR) and the characters after it (HEXASCII). Plain HEX without line breaks is one line of
 * single spaces. HEXRAW is the digits alone. */
static void encode_hex(Text *t, const BYTE *in, DWORD n, DWORD format, const char *sep, BOOL no_breaks) {
  if (format == CRYPT_STRING_HEXRAW) {
    for (DWORD i = 0; i < n; ++i) { text_hex_byte(t, in[i]); text_mark(t, PIECE_UNIT); }
    text_puts(t, sep);
    text_mark(t, PIECE_UNIT);
    return;
  }
  const BOOL address = format == CRYPT_STRING_HEXADDR || format == CRYPT_STRING_HEXASCIIADDR;
  const BOOL ascii = format == CRYPT_STRING_HEXASCII || format == CRYPT_STRING_HEXASCIIADDR;
  const BOOL flat = no_breaks && format == CRYPT_STRING_HEX;      /* (one line, every byte after a single space) */
  for (DWORD line = 0; line < n; line += 16) {
    const DWORD count = n - line < 16 ? n - line : 16;
    if (line) text_puts(t, flat ? " " : sep);
    if (address) {
      char number[9];
      DWORD digits = 0;
      for (DWORD v = line; v || digits < 4; v >>= 4) number[digits++] = hex_digits[v & 15];
      while (digits) text_char(t, number[--digits]);
      text_char(t, '\t');
    }
    for (DWORD j = 0; j < count; ++j) {
      if (j) text_puts(t, j == 8 && !flat ? "  " : " ");
      text_hex_byte(t, in[line + j]);
      text_mark(t, PIECE_UNIT);
    }
    if (ascii) {
      const DWORD written = count * 3 - 1 + (count > 8);
      for (DWORD k = written; k < 48 + 3; ++k) text_char(t, ' ');
      text_mark(t, PIECE_UNIT);
      for (DWORD j = 0; j < count; ++j) {
        const BYTE c = in[line + j];
        text_char(t, c >= 0x20 && c < 0x7F ? (char)c : '.');
      }
      text_mark(t, PIECE_UNIT);
    }
  }
  if (n) text_puts(t, sep);
  text_mark(t, PIECE_UNIT);
}

/* The text of the data in the format, or an error. */
static DWORD binary_to_text(const BYTE *in, DWORD n, DWORD flags, Text *t) {
  const DWORD format = flags & STRING_FORMAT_MASK;
  if (flags & ~(STRING_FLAGS_ENCODE | STRING_FORMAT_MASK)) return ERROR_INVALID_PARAMETER;
  const BOOL percent = (flags & 0x08000000u) != 0;
  const BOOL no_breaks = (flags & CRYPT_STRING_NOCRLF) != 0;
  const char *sep = no_breaks ? "" : (flags & CRYPT_STRING_NOCR) ? "\n" : "\r\n";
  switch (format) {
    case CRYPT_STRING_BASE64HEADER: encode_base64(t, in, n, "CERTIFICATE", sep, FALSE, percent); break;
    case CRYPT_STRING_BASE64: encode_base64(t, in, n, NULL, sep, FALSE, percent); break;
    case CRYPT_STRING_BASE64_ANY: case CRYPT_STRING_ANY: encode_base64(t, in, n, NULL, sep, FALSE, FALSE); break;      /* (these escape nothing) */
    case CRYPT_STRING_BASE64REQUESTHEADER: encode_base64(t, in, n, "NEW CERTIFICATE REQUEST", sep, FALSE, percent); break;
    case CRYPT_STRING_BASE64X509CRLHEADER: encode_base64(t, in, n, "X509 CRL", sep, FALSE, percent); break;
    case CRYPT_STRING_BASE64URI: encode_base64(t, in, n, NULL, sep, TRUE, percent); break;
    case CRYPT_STRING_HEX: case CRYPT_STRING_HEX_ANY: case CRYPT_STRING_HEXASCII: case CRYPT_STRING_HEXADDR: case CRYPT_STRING_HEXASCIIADDR: case CRYPT_STRING_HEXRAW:
      if (percent && format != CRYPT_STRING_HEX_ANY) return ERROR_INVALID_DATA;
      encode_hex(t, in, n, format == CRYPT_STRING_HEX_ANY ? CRYPT_STRING_HEX : format, sep, no_breaks);
      break;
    default: return ERROR_INVALID_PARAMETER;
  }
  return t->failed ? ERROR_NOT_ENOUGH_MEMORY : ERROR_SUCCESS;
}

/* What the A function leaves in a buffer that is too small (see the top): the pieces that fit. The length it reports. */
static DWORD write_pieces_a(const Text *t, char *out, DWORD size) {
  DWORD done = 0;
  for (DWORD p = 0; p < t->piece_count; ++p) {
    const Piece *piece = &t->pieces[p];
    if (piece->kind == PIECE_STREAM) {
      for (; done < piece->end; ++done) {
        if (done >= size) return size;
        if (out) out[done] = (char)t->text[done];
      }
      continue;
    }
    if (piece->kind == PIECE_ATOMIC) {      /* (whole, without a NUL) */
      if (piece->end > size) return size;
      for (; done < piece->end; ++done) if (out) out[done] = (char)t->text[done];
      continue;
    }
    if (piece->end >= size) return piece->kind == PIECE_TAIL ? t->length + 1 : size;
    for (; done < piece->end; ++done) if (out) out[done] = (char)t->text[done];
    if (out) out[done] = 0;
  }
  return t->length + 1;      /* (not reached: the whole text did not fit) */
}

static BOOL binary_to_string(const BYTE *in, DWORD n, DWORD flags, void *out, DWORD *length, BOOL wide) {
  if (!in || !n || !length) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
  if (flags & ~(STRING_FLAGS_ENCODE | STRING_FORMAT_MASK)) { *length = 0; SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
  if ((flags & STRING_FORMAT_MASK) == CRYPT_STRING_BINARY) {      /* the bytes themselves (counted in bytes for the W function too) */
    if (out) {
      if (wide && !*length) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
      if (*length < n) { SetLastError(ERROR_MORE_DATA); return FALSE; }      /* (the length stays the buffer's) */
      if (wide && (flags & 0x08000000u)) { SetLastError(ERROR_ARITHMETIC_OVERFLOW); return FALSE; }      /* (what Windows 11 does with PERCENTESCAPE here) */
      mem_copy(out, in, n);
    }
    *length = n;
    return TRUE;
  }
  Text t;
  mem_zero(&t, sizeof(t));
  const DWORD error = binary_to_text(in, n, flags, &t);
  if (error != ERROR_SUCCESS) {
    text_free(&t);
    if (error == ERROR_INVALID_PARAMETER || error == ERROR_INVALID_DATA) *length = 0;
    SetLastError(error);
    return FALSE;
  }
  const DWORD needed = t.length + 1;
  BOOL ok = TRUE;
  if (!out) {
    *length = needed;
  } else if (*length < needed) {
    *length = write_pieces_a(&t, wide ? NULL : out, *length);      /* (the W function writes nothing, but says the same length) */
    SetLastError(ERROR_MORE_DATA);
    ok = FALSE;
  } else {
    if (wide) {
      mem_copy(out, t.text, (SIZE_T)t.length * sizeof(WCHAR));
      ((WCHAR *)out)[t.length] = 0;
    } else {
      char *narrow = out;
      for (DWORD i = 0; i < t.length; ++i) narrow[i] = (char)t.text[i];
      narrow[t.length] = 0;
    }
    *length = t.length;
  }
  text_free(&t);
  return ok;
}
EXPORT BOOL WINAPI CryptBinaryToStringA(const BYTE *binary, DWORD size, DWORD flags, LPSTR string, DWORD *length) { return binary_to_string(binary, size, flags, string, length, FALSE); }
EXPORT BOOL WINAPI CryptBinaryToStringW(const BYTE *binary, DWORD size, DWORD flags, LPWSTR string, DWORD *length) { return binary_to_string(binary, size, flags, string, length, TRUE); }

/* ---- decoding ---- */

typedef struct {
  const WCHAR *s;
  DWORD n;
  BYTE *out;        /* (null: only count) */
  DWORD capacity;   /* (of out) */
  DWORD count;      /* bytes made */
} Decode;
static void decode_put(Decode *d, BYTE b) {
  if (d->out && d->count < d->capacity) d->out[d->count] = b;
  ++d->count;
}

/* The value of a base64 character of either alphabet (62: '+' or '-', 63: '/' or '_'), or -1. */
static int base64_value(WCHAR c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}
static BOOL base64_space(WCHAR c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int hex_value(WCHAR c);

/* Base64 the way Windows reads it. Either alphabet, but not both; white space anywhere; padding completes a group (after a whole group it ends the data). Without STRICT
 * an invalid character after a whole group ends the data, and a group of one character is a byte of its own ((value << 2) | 4). With STRICT: only the alphabet of the
 * format, no invalid characters, no padding for base64url, no padded group of one character, nothing after the padding. PERCENTESCAPE: %XX is the character XX, an
 * escape that is cut short ends the data. *used: base64url if its own characters are there, base64 if '+', '/' or padding are, else the format asked for. */
static DWORD decode_base64_as(const WCHAR *s, DWORD n, DWORD format, DWORD asked, BOOL strict, BOOL percent, BOOL standard_only, BYTE *out, DWORD *size, DWORD *used);
/* Text with '-' or '_' that cannot be read (the alphabets mixed, padding after base64url, a buffer too small): Windows reads it again in the standard alphabet alone,
 * where the first '-' or '_' ends the data, and keeps that when it is good ("AAAA-+" is three bytes). Not with STRICT. */
static DWORD decode_base64(const WCHAR *s, DWORD n, DWORD format, DWORD asked, BOOL strict, BOOL percent, BYTE *out, DWORD *size, DWORD *used) {
  const DWORD error = decode_base64_as(s, n, format, asked, strict, percent, FALSE, out, size, used);
  if (error == ERROR_SUCCESS || strict) return error;
  BOOL url = FALSE;
  for (DWORD k = 0; k < n; ++k) url |= s[k] == '-' || s[k] == '_';
  DWORD again = 0, kind = 0;
  if (!url || decode_base64_as(s, n, format, asked, strict, percent, TRUE, NULL, &again, &kind) != ERROR_SUCCESS) return error;
  if (out && again > *size) return ERROR_MORE_DATA;
  return decode_base64_as(s, n, format, asked, strict, percent, TRUE, out, size, used);
}
static DWORD decode_base64_as(const WCHAR *s, DWORD n, DWORD format, DWORD asked, BOOL strict, BOOL percent, BOOL standard_only, BYTE *out, DWORD *size, DWORD *used) {
  BYTE *values = heap_alloc(n);
  if (!values) return ERROR_NOT_ENOUGH_MEMORY;
  DWORD count = 0, pads = 0;
  BOOL standard = FALSE, url = FALSE, padded = FALSE, ended = FALSE, stopped = FALSE;
  DWORD error = ERROR_SUCCESS;
  for (DWORD i = 0; i < n && !ended && error == ERROR_SUCCESS; ++i) {
    WCHAR c = s[i];
    BOOL escaped = FALSE;
    if (percent && c == '%') {
      escaped = TRUE;
      if (i + 2 >= n || hex_value(s[i + 1]) < 0 || hex_value(s[i + 2]) < 0) break;      /* (an escape cut short: the end) */
      c = (WCHAR)(hex_value(s[i + 1]) << 4 | hex_value(s[i + 2]));
      i += 2;
    }
    if (base64_space(c)) continue;
    if (c == '=') {
      if ((strict && format == CRYPT_STRING_BASE64URI) || url) { error = ERROR_INVALID_DATA; break; }      /* (base64url has no padding) */
      if (pads == 0 && (count & 3) == 0) {      /* after a whole group: the end */
        padded = TRUE;
        if (strict && escaped) { error = ERROR_INVALID_DATA; break; }
        DWORD more = 0;      /* (STRICT: at most two '=' in all, and nothing else after them) */
        if (strict) for (DWORD k = i + 1; k < n; ++k) if (!base64_space(s[k]) && (s[k] != '=' || ++more > 1)) { error = ERROR_INVALID_DATA; break; }
        ended = TRUE;
        break;
      }
      ++pads;
      padded = TRUE;
      if (((count + pads) & 3) == 0) {
        if (strict && (count & 3) == 1) { error = ERROR_INVALID_DATA; break; }
        if (strict) for (DWORD k = i + 1; k < n; ++k) if (!base64_space(s[k])) { error = ERROR_INVALID_DATA; break; }
        ended = TRUE;
      }
      continue;
    }
    const int v = standard_only && (c == '-' || c == '_') ? -1 : base64_value(c);
    if (v < 0 || pads) {      /* an invalid character, or data after padding */
      if (strict || pads || (count & 3) || !count) error = ERROR_INVALID_DATA;
      ended = stopped = TRUE;
      break;
    }
    const BOOL url_char = c == '-' || c == '_', standard_char = c == '+' || c == '/';
    const BOOL any = asked == CRYPT_STRING_BASE64_ANY || asked == CRYPT_STRING_ANY;      /* (these take either alphabet, STRICT or not) */
    if (strict && !any && ((url_char && format != CRYPT_STRING_BASE64URI) || (standard_char && format == CRYPT_STRING_BASE64URI))) { error = ERROR_INVALID_DATA; break; }
    if ((url && standard_char) || (standard && url_char)) { error = ERROR_INVALID_DATA; break; }      /* (the two alphabets mixed) */
    url |= url_char;
    standard |= standard_char;
    values[count++] = (BYTE)v;
  }
  if (error == ERROR_SUCCESS && pads && ((count + pads) & 3)) error = ERROR_INVALID_DATA;      /* (padding that does not complete its group) */
  const DWORD whole = count / 4, rest = count & 3;
  const DWORD made = whole * 3 + (rest == 3 ? 2 : rest ? 1 : 0);
  const DWORD kind = url ? CRYPT_STRING_BASE64URI : standard || padded || stopped ? CRYPT_STRING_BASE64 : format;
  if (error == ERROR_SUCCESS && out && made > *size) {      /* nothing is written; which error Windows 11 gives (asked: the format the caller named) */
    BOOL has_pad = padded, has_standard = FALSE, has_url = FALSE;      /* (Windows looks at the whole text, also past where the data ended; escaped padding counts) */
    for (DWORD k = 0; k < n; ++k) {
      has_pad |= s[k] == '=';
      has_standard |= s[k] == '+' || s[k] == '/';
      has_url |= s[k] == '-' || s[k] == '_';
    }
    BOOL more;
    if (strict && asked != CRYPT_STRING_BASE64_ANY) more = TRUE;
    else if (has_pad || has_standard) more = FALSE;
    else if (stopped) more = asked == CRYPT_STRING_BASE64URI && !has_url;
    else if (has_url) more = asked == CRYPT_STRING_BASE64_ANY;
    else more = TRUE;
    error = more ? ERROR_MORE_DATA : ERROR_INVALID_DATA;
  }
  if (error == ERROR_SUCCESS && out) {
    DWORD w = 0;
    for (DWORD g = 0; g < whole; ++g) {
      const BYTE *v = values + g * 4;
      out[w++] = (BYTE)(v[0] << 2 | v[1] >> 4);
      out[w++] = (BYTE)(v[1] << 4 | v[2] >> 2);
      out[w++] = (BYTE)(v[2] << 6 | v[3]);
    }
    const BYTE *v = values + whole * 4;
    if (rest == 1) out[w++] = (BYTE)(v[0] << 2 | 4);
    if (rest >= 2) out[w++] = (BYTE)(v[0] << 2 | v[1] >> 4);
    if (rest == 3) out[w++] = (BYTE)(v[1] << 4 | v[2] >> 2);
  }
  heap_free(values);
  if (error != ERROR_SUCCESS) return error;
  *size = made;
  *used = kind;
  return ERROR_SUCCESS;
}

static BOOL text_at(const WCHAR *s, DWORD n, DWORD at, const char *what) {
  for (DWORD i = 0; what[i]; ++i) if (at + i >= n || s[at + i] != (BYTE)what[i]) return FALSE;
  return TRUE;
}
static BOOL text_find(const WCHAR *s, DWORD n, DWORD from, const char *what, DWORD *found) {
  for (DWORD at = from; at < n; ++at) if (text_at(s, n, at, what)) { *found = at; return TRUE; }
  return FALSE;
}
/* "-----BEGIN <anything>-----" base64 "-----END <anything>-----": the base64 between them. skip: where the header begins. */
static DWORD decode_pem(const WCHAR *s, DWORD n, BOOL strict, BOOL percent, BYTE *out, DWORD *size, DWORD *skip) {
  DWORD begin, label_end, body, trailer;
  if (!text_find(s, n, 0, "-----BEGIN ", &begin)) return ERROR_INVALID_DATA;
  if (!text_find(s, n, begin + 11, "-----", &label_end)) return ERROR_INVALID_DATA;
  body = label_end + 5;
  while (body < n && (s[body] == '\r' || s[body] == '\n')) ++body;
  if (!text_find(s, n, body, "-----END ", &trailer)) return ERROR_INVALID_DATA;
  DWORD trailer_end;
  if (!text_find(s, n, trailer + 9, "-----", &trailer_end)) return ERROR_INVALID_DATA;
  DWORD inner = 0, need = 0;
  *skip = begin;      /* (said even when the buffer is too small) */
  DWORD error = decode_base64(s + body, trailer - body, CRYPT_STRING_BASE64, CRYPT_STRING_BASE64, strict, percent, NULL, &need, &inner);
  if (error == ERROR_SUCCESS && out && need > *size) return ERROR_MORE_DATA;
  if (error == ERROR_SUCCESS && out) error = decode_base64(s + body, trailer - body, CRYPT_STRING_BASE64, CRYPT_STRING_BASE64, strict, percent, out, size, &inner);
  if (error == ERROR_SUCCESS) *size = need;
  return error;
}

static int hex_value(WCHAR c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
static BOOL hex_separator(WCHAR c) { return c == '-' || c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
/* HEX and HEXRAW: pairs of digits, with white space, '-' and ',' between and around them. */
static DWORD decode_hex(Decode *d) {
  DWORD i = 0;
  while (i < d->n && hex_separator(d->s[i])) ++i;
  while (i < d->n && hex_value(d->s[i]) >= 0) {
    if (i + 1 >= d->n || hex_value(d->s[i + 1]) < 0) return ERROR_INVALID_DATA;
    decode_put(d, (BYTE)(hex_value(d->s[i]) << 4 | hex_value(d->s[i + 1])));
    i += 2;
    while (i < d->n && hex_separator(d->s[i])) ++i;
  }
  if (i < d->n) return ERROR_INVALID_DATA;
  return ERROR_SUCCESS;
}
/* A dump of lines: [offset of at least four digits, white space] up to 16 bytes ["xx" each, white space or '-' or ',' between them] [the characters of the line
 * (HEXASCII)]. The characters begin where no byte can be read (or after the 16th); they are printable and no more than the bytes of their line, and a line of fewer
 * than 16 bytes that has them must be the last. A digit right after a byte is an error, and so is a line without bytes. */
static DWORD decode_hex_lines(Decode *d, BOOL address, BOOL ascii) {
  DWORD i = 0, lines = 0;
  BOOL closed = FALSE;      /* (a short line with characters was seen: nothing may follow) */
  while (i < d->n) {
    DWORD end = i;
    while (end < d->n && d->s[end] != '\n') ++end;
    DWORD stop = end;
    while (stop > i && (d->s[stop - 1] == '\r' || d->s[stop - 1] == ' ' || d->s[stop - 1] == '\t')) --stop;
    DWORD p = i;
    if (p < stop) {
      if (closed) return ERROR_INVALID_DATA;
      if (address) {
        DWORD digits = 0;
        ULONGLONG offset = 0;
        while (p < stop && hex_value(d->s[p]) >= 0) { offset = offset << 4 | (ULONGLONG)hex_value(d->s[p]); ++p; ++digits; }
        if (digits < 4 || digits > 16 || p >= stop || (d->s[p] != ' ' && d->s[p] != '\t')) return ERROR_INVALID_DATA;
        if (offset < d->count) return ERROR_INVALID_DATA;      /* (an offset before the bytes already read) */
        while (p < stop && (d->s[p] == ' ' || d->s[p] == '\t')) ++p;
      }
      DWORD bytes = 0;
      while (p < stop && bytes < 16) {
        while (p < stop && hex_separator(d->s[p])) ++p;
        if (p >= stop) break;
        const BOOL whole = p + 1 < stop && hex_value(d->s[p]) >= 0 && hex_value(d->s[p + 1]) >= 0;
        if (!whole) break;      /* (the characters begin) */
        if (p + 2 < stop && hex_value(d->s[p + 2]) >= 0) {      /* (a third digit: the characters begin here, if this can be them) */
          if (!ascii || !bytes) return ERROR_INVALID_DATA;
          break;
        }
        if (p + 2 < stop && !hex_separator(d->s[p + 2])) {      /* (a byte, then the characters at once) */
          decode_put(d, (BYTE)(hex_value(d->s[p]) << 4 | hex_value(d->s[p + 1])));
          ++bytes;
          p += 2;
          break;
        }
        decode_put(d, (BYTE)(hex_value(d->s[p]) << 4 | hex_value(d->s[p + 1])));
        ++bytes;
        p += 2;
      }
      while (p < stop && hex_separator(d->s[p])) ++p;
      if (!bytes) return ERROR_INVALID_DATA;
      if (p < stop) {      /* the characters of the line */
        if (!ascii) return ERROR_INVALID_DATA;
        if (stop - p > bytes) return ERROR_INVALID_DATA;
        for (DWORD k = p; k < stop; ++k) if (d->s[k] < 0x20 || d->s[k] > 0x7E) return ERROR_INVALID_DATA;
        closed = bytes < 16;
      }
      ++lines;
    }
    i = end + 1;
  }
  return lines ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

/* One format. *used: the format the text was in (the "any" formats try several). */
static DWORD decode_format(const WCHAR *s, DWORD n, DWORD format, DWORD asked, BOOL strict, BOOL percent, BYTE *out, DWORD *size, DWORD *skip, DWORD *used) {
  DWORD error = ERROR_INVALID_DATA;
  *skip = 0;
  *used = format;
  switch (format) {
    case CRYPT_STRING_BASE64HEADER: case CRYPT_STRING_BASE64REQUESTHEADER: case CRYPT_STRING_BASE64X509CRLHEADER:
      return decode_pem(s, n, strict, percent, out, size, skip);
    case CRYPT_STRING_BASE64: case CRYPT_STRING_BASE64URI: return decode_base64(s, n, format, asked, strict, percent, out, size, used);
    case CRYPT_STRING_BASE64_ANY:
      error = decode_format(s, n, CRYPT_STRING_BASE64HEADER, asked, strict, percent, out, size, skip, used);
      if (error != ERROR_SUCCESS) error = decode_format(s, n, CRYPT_STRING_BASE64, asked, strict, percent, out, size, skip, used);
      return error;
    case CRYPT_STRING_HEX: case CRYPT_STRING_HEXRAW: case CRYPT_STRING_HEXASCII: case CRYPT_STRING_HEXADDR: case CRYPT_STRING_HEXASCIIADDR: {
      Decode d = {s, n, out, out ? *size : 0, 0};
      error = format == CRYPT_STRING_HEX || format == CRYPT_STRING_HEXRAW ? decode_hex(&d)
                                                                          : decode_hex_lines(&d, format != CRYPT_STRING_HEXASCII, format != CRYPT_STRING_HEXADDR);
      if (error == ERROR_SUCCESS && out && d.count > *size) error = ERROR_MORE_DATA;
      else if (error == ERROR_SUCCESS || !out) *size = error == ERROR_SUCCESS ? d.count : 0;
      return error;
    }
    case CRYPT_STRING_HEX_ANY: {
      static const DWORD order[] = {CRYPT_STRING_HEXADDR, CRYPT_STRING_HEXASCIIADDR, CRYPT_STRING_HEX, CRYPT_STRING_HEXASCII};
      for (DWORD k = 0; k < 4; ++k) {      /* (the first that works; else the last one's error) */
        DWORD trial = *size;
        error = decode_format(s, n, order[k], asked, strict, percent, out, &trial, skip, used);
        if (error == ERROR_SUCCESS) { *size = trial; return error; }
      }
      return error;
    }
    default: return ERROR_INVALID_DATA;
  }
}

/* BINARY: the bytes of the text as they are (of a W string too: an explicit length counts bytes, and without one Windows takes the length of the bytes up to the first
 * zero byte, so L"AB" is one byte; with other flags the W characters are cut to bytes). A buffer that is too small takes what fits. */
static void decode_binary(const void *string, DWORD length, BOOL wide, BOOL raw_bytes, BYTE *out, DWORD *size) {
  const BYTE *raw = string;
  DWORD bytes = length;
  if (wide && raw_bytes && !length) while (raw[bytes]) ++bytes;
  if (out && *size < bytes) bytes = *size;
  for (DWORD i = 0; out && i < bytes; ++i) out[i] = wide && !raw_bytes ? (BYTE)((const WCHAR *)string)[i] : raw[i];
  *size = bytes;
}
static BOOL string_to_binary(const void *string, DWORD length, DWORD flags, BYTE *out, DWORD *size, DWORD *skip, DWORD *used, BOOL wide) {
  if (!string || !size) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
  const DWORD format = flags & STRING_FORMAT_MASK;
  const BOOL valid_flags = !(flags & ~(STRING_FORMAT_MASK | CRYPT_STRING_STRICT | 0x08000000u));
  DWORD chars = length;
  if (!chars) {
    if (wide) { const WCHAR *w = string; while (w[chars]) ++chars; }
    else { const char *a = string; while (a[chars]) ++chars; }
  }
  const BOOL plain_binary = flags == CRYPT_STRING_BINARY;      /* (with STRICT or PERCENTESCAPE a W string is read as characters) */
  if (wide && !chars && !plain_binary) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }      /* (an empty W string) */
  if (skip) *skip = 0;
  if (used) *used = 0;
  if (!valid_flags) { *size = 0; SetLastError(ERROR_INVALID_DATA); return FALSE; }      /* (NOCR and the others are not for decoding) */
  if (format == CRYPT_STRING_BINARY) {
    decode_binary(string, wide && plain_binary ? length : chars, wide, plain_binary, out, size);
    if (used) *used = CRYPT_STRING_BINARY;
    return TRUE;
  }
  WCHAR *copy = chars <= 0x7FFFFFFFu / sizeof(WCHAR) ? heap_alloc((SIZE_T)chars * sizeof(WCHAR)) : NULL;      /* (no size that wraps on a 32-bit system) */
  if (!copy) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
  for (DWORD i = 0; i < chars; ++i) copy[i] = wide ? ((const WCHAR *)string)[i] : (BYTE)((const char *)string)[i];
  const BOOL strict = (flags & CRYPT_STRING_STRICT) != 0, percent = (flags & 0x08000000u) != 0;
  DWORD s = 0, u = 0, made = *size;
  DWORD error = decode_format(copy, chars, format == CRYPT_STRING_ANY ? CRYPT_STRING_BASE64_ANY : format, format, strict, percent, out, &made, &s, &u);
  heap_free(copy);
  if (error != ERROR_SUCCESS && format == CRYPT_STRING_ANY) {      /* (ANY: the PEM header, base64, then the bytes themselves; for a W string only with STRICT or PERCENTESCAPE) */
    if (wide && flags == CRYPT_STRING_ANY) { *size = 0; SetLastError(ERROR_INVALID_USER_BUFFER); return FALSE; }
    decode_binary(string, chars, wide, FALSE, out, size);
    if (used) *used = CRYPT_STRING_BINARY;
    return TRUE;
  }
  if (error != ERROR_SUCCESS) {
    if (!out) *size = 0;
    if (skip) *skip = s;
    SetLastError(error);
    return FALSE;
  }
  *size = made;
  if (skip) *skip = s;
  if (used) *used = u;
  return TRUE;
}
EXPORT BOOL WINAPI CryptStringToBinaryA(LPCSTR string, DWORD length, DWORD flags, BYTE *binary, DWORD *size, DWORD *skip, DWORD *used) {
  return string_to_binary(string, length, flags, binary, size, skip, used, FALSE);
}
EXPORT BOOL WINAPI CryptStringToBinaryW(LPCWSTR string, DWORD length, DWORD flags, BYTE *binary, DWORD *size, DWORD *skip, DWORD *used) {
  return string_to_binary(string, length, flags, binary, size, skip, used, TRUE);
}
