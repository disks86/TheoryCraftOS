/*
 * TheoryCraftOS - OpenCL C to SPIR-V compiler, part 1: preprocessor, lexer, parser (src/OpenCL/clc.c).
 * The SPIR-V emitter is clc_emit.c.
 */
#include "clc_internal.h"
#include <stdarg.h>

/* ---- arena ----------------------------------------------------------------------------------------------------------------- */
typedef struct Block {
  struct Block *next;
  size_t used, cap;
  unsigned char data[1];
} Block;

void *clc_arena_alloc(Arena *a, size_t bytes) {
  bytes = (bytes + 15) & ~(size_t)15;
  if (a->blocks) {
    Block *b = (Block *)a->blocks;
    if (b->used + bytes <= b->cap) {
      void *p = b->data + b->used;
      b->used += bytes;
      return p;
    }
  }
  size_t cap = bytes > 60000 ? bytes : 60000;
  Block *b = (Block *)a->alloc.alloc(a->alloc.user, sizeof(Block) + cap);
  if (!b) return 0;
  b->next = (Block *)a->blocks;
  b->used = 0;
  b->cap = cap;
  a->blocks = b;
  void *p = b->data;
  b->used = bytes;
  return p;
}

void arena_free(Arena *a) {
  Block *b = (Block *)a->blocks;
  while (b) {
    Block *next = b->next;
    a->alloc.free(a->alloc.user, b);
    b = next;
  }
  a->blocks = 0;
}

static size_t slen(const char *s) {
  size_t n = 0;
  while (s && s[n]) ++n;
  return n;
}

char *clc_strdup_n(Arena *a, const char *s, size_t n) {
  char *p = (char *)clc_arena_alloc(a, n + 1);
  if (!p) return 0;
  for (size_t i = 0; i < n; ++i) p[i] = s[i];
  p[n] = 0;
  return p;
}

char *clc_strdup(Arena *a, const char *s) {
  return clc_strdup_n(a, s ? s : "", slen(s ? s : ""));
}

void clc_logf(ClcProgram *p, const char *fmt, ...) {
  char buf[600];
  va_list ap;
  va_start(ap, fmt);
  int n = 0;
  for (const char *f = fmt; *f && n < (int)sizeof buf - 2; ++f) {
    if (*f != '%') { buf[n++] = *f; continue; }
    ++f;
    if (*f == '.' && f[1] == '*' && f[2] == 's') {
      int prec = va_arg(ap, int);
      const char *s = va_arg(ap, const char *);
      if (!s) s = "(null)";
      for (int i = 0; s[i] && i < prec && n < (int)sizeof buf - 2; ++i) buf[n++] = s[i];
      f += 2;
    } else if (*f == 's') {
      const char *s = va_arg(ap, const char *);
      if (!s) s = "(null)";
      while (*s && n < (int)sizeof buf - 2) buf[n++] = *s++;
    } else if (*f == 'd') {
      int v = va_arg(ap, int);
      if (v < 0) { buf[n++] = '-'; v = -v; }
      char t[16];
      int k = 0;
      do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
      while (k > 0 && n < (int)sizeof buf - 2) buf[n++] = t[--k];
    } else if (*f == 'c') {
      buf[n++] = (char)va_arg(ap, int);
    } else {
      buf[n++] = '%';
      if (*f) buf[n++] = *f;
    }
  }
  va_end(ap);
  buf[n] = 0;
  size_t old = p->log_len;
  size_t add = (size_t)n;
  char *nl = (char *)p->alloc.alloc(p->alloc.user, old + add + 1);
  if (!nl) return;
  for (size_t i = 0; i < old; ++i) nl[i] = p->log[i];
  for (size_t i = 0; i < add; ++i) nl[old + i] = buf[i];
  nl[old + add] = 0;
  if (p->log) p->alloc.free(p->alloc.user, p->log);
  p->log = nl;
  p->log_len = (uint32_t)(old + add);
}

/* ---- types --------------------------------------------------------------------------------------------------------------- */
int clc_base_size(int base, int *is_signed) {
  int sign = 1, size = 4;
  switch (base) {
    case B_BOOL: size = 1; sign = 0; break;
    case B_CHAR: size = 1; sign = 1; break;
    case B_UCHAR: size = 1; sign = 0; break;
    case B_SHORT: size = 2; sign = 1; break;
    case B_USHORT: size = 2; sign = 0; break;
    case B_INT: size = 4; sign = 1; break;
    case B_UINT: size = 4; sign = 0; break;
    case B_LONG: size = 8; sign = 1; break;
    case B_ULONG: size = 8; sign = 0; break;
    case B_FLOAT: size = 4; sign = 1; break;
    case B_DOUBLE: size = 8; sign = 1; break;
    case B_HALF: size = 2; sign = 1; break;
    default: size = 0; sign = 0; break;
  }
  if (is_signed) *is_signed = sign;
  return size;
}

const char *clc_base_name(int base) {
  switch (base) {
    case B_VOID: return "void";
    case B_BOOL: return "bool";
    case B_CHAR: return "char";
    case B_UCHAR: return "uchar";
    case B_SHORT: return "short";
    case B_USHORT: return "ushort";
    case B_INT: return "int";
    case B_UINT: return "uint";
    case B_LONG: return "long";
    case B_ULONG: return "ulong";
    case B_FLOAT: return "float";
    case B_DOUBLE: return "double";
    case B_HALF: return "half";
    default: return "?";
  }
}

int clc_base_of_name(const char *s, size_t n, int *vec) {
  static const struct { const char *name; int base; } names[] = {
    {"void", B_VOID}, {"bool", B_BOOL}, {"char", B_CHAR}, {"uchar", B_UCHAR}, {"short", B_SHORT}, {"ushort", B_USHORT},
    {"int", B_INT}, {"uint", B_UINT}, {"long", B_LONG}, {"ulong", B_ULONG}, {"float", B_FLOAT}, {"double", B_DOUBLE}, {"half", B_HALF},
    {"size_t", B_UINT}, {"ptrdiff_t", B_INT}, {"intptr_t", B_INT}, {"uintptr_t", B_UINT},
    {"cl_char", B_CHAR}, {"cl_uchar", B_UCHAR}, {"cl_short", B_SHORT}, {"cl_ushort", B_USHORT}, {"cl_int", B_INT}, {"cl_uint", B_UINT},
    {"cl_float", B_FLOAT}, {"cl_ulong", B_ULONG}, {"cl_long", B_LONG},
  };
  *vec = 1;
  for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
    size_t m = slen(names[i].name);
    if (m == n) {
      size_t k = 0;
      while (k < n && s[k] == names[i].name[k]) ++k;
      if (k == n) return names[i].base;
    }
  }
  if (n >= 2) {
    size_t blen = n;
    while (blen > 0 && s[blen - 1] >= '0' && s[blen - 1] <= '9') --blen;
    if (blen > 0 && blen < n) {
      int w = 0;
      for (size_t i = blen; i < n; ++i) w = w * 10 + (s[i] - '0');
      if (w == 2 || w == 3 || w == 4 || w == 8 || w == 16) {
        static const struct { const char *name; int base; } bases[] = {
          {"char", B_CHAR}, {"uchar", B_UCHAR}, {"short", B_SHORT}, {"ushort", B_USHORT}, {"int", B_INT}, {"uint", B_UINT},
          {"long", B_LONG}, {"ulong", B_ULONG}, {"float", B_FLOAT}, {"double", B_DOUBLE}, {"half", B_HALF}
        };
        for (size_t i = 0; i < sizeof bases / sizeof bases[0]; ++i) {
          size_t m = slen(bases[i].name);
          if (m == blen) {
            size_t k = 0;
            while (k < blen && s[k] == bases[i].name[k]) ++k;
            if (k == blen) { *vec = w; return bases[i].base; }
          }
        }
      }
    }
  }
  return -1;
}

static Type *type_new(Arena *a, int kind) {
  Type *t = (Type *)clc_arena_alloc(a, sizeof(Type));
  if (!t) return 0;
  for (size_t i = 0; i < sizeof *t; ++i) ((unsigned char *)t)[i] = 0;
  t->kind = kind;
  return t;
}

Type *clc_type_base(Arena *a, int base, int vec) {
  Type *t = type_new(a, TK_BASE);
  if (!t) return 0;
  t->base = base;
  t->vec = vec < 1 ? 1 : vec;
  int sgn;
  int es = clc_base_size(base, &sgn);
  t->size = (uint32_t)es;
  t->align = (uint32_t)es;
  if (t->vec > 1) {
    uint32_t n = (uint32_t)(t->vec == 3 ? 4 : t->vec);
    t->size = (uint32_t)es * n;
    t->align = t->size;
  }
  if (base == B_VOID) { t->size = 0; t->align = 1; }
  return t;
}

uint32_t clc_type_size(Type *t) { return t ? t->size : 0; }
uint32_t clc_type_align(Type *t) { return t && t->align ? t->align : 1; }

static Type *type_ptr(Arena *a, Type *pointee, int space) {
  Type *t = type_new(a, TK_PTR);
  t->elem = pointee;
  t->space = space;
  t->size = 4;
  t->align = 4;
  t->is_const = pointee && pointee->is_const;
  return t;
}

static Type *type_array(Arena *a, Type *elem, uint32_t len) {
  Type *t = type_new(a, TK_ARRAY);
  t->elem = elem;
  t->array_len = len;
  t->size = elem ? elem->size * len : 0;
  t->align = elem ? elem->align : 1;
  return t;
}

static Type *type_image(Arena *a, int dim, int array) {
  Type *t = type_new(a, TK_IMAGE);
  if (!t) return 0;
  t->image_dim = dim;
  t->image_array = array;
  t->size = 4;
  t->align = 4;
  return t;
}

static Type *type_sampler(Arena *a) {
  Type *t = type_new(a, TK_SAMPLER);
  if (!t) return 0;
  t->size = 4;
  t->align = 4;
  return t;
}

/* ---- lexer structures ---------------------------------------------------------------------------------------------------- */
enum { TK_EOF = 0, TK_IDENT, TK_NUM, TK_FLOAT, TK_STR, TK_CHAR, TK_PUNCT };

typedef struct Token {
  int kind;
  const char *s;
  int len;
  int line;
  int64_t i;
  double f;
  int is_unsigned;
  int is_long;
} Token;

typedef struct Macro {
  char *name;
  char *body;
  int is_func;
  char *params[16];
  int nparams;
  struct Macro *next;
} Macro;

typedef struct Parser {
  ClcProgram *prog;
  Arena *a;
  Token *toks;
  int ntoks, cap;
  int pos;
  int failed;
  Type *void_t, *bool_t, *char_t, *uchar_t, *short_t, *ushort_t, *int_t, *uint_t, *float_t, *double_t, *half_t, *long_t, *ulong_t;
  struct Scope {
    struct Scope *parent;
    struct { char *name; Type *type; } typedefs[128];
    int ntypedefs;
    struct { char *name; Type *type; } tags[32];
    int ntags;
  } *scope;
  Macro *macros;
  int macro_depth;
  const char *disabled[64];
  int ndisabled;
  Function *funcs_head, *funcs_tail;
} Parser;

typedef struct Buf {
  char *data;
  size_t len, cap;
} Buf;

static int buf_reserve(ClcProgram *prog, Buf *b, size_t extra) {
  if (b->len + extra + 1 <= b->cap) return 1;
  size_t cap = b->cap ? b->cap * 2 : 4096;
  while (cap < b->len + extra + 1) cap *= 2;
  char *n = (char *)prog->alloc.alloc(prog->alloc.user, cap);
  if (!n) return 0;
  for (size_t i = 0; i < b->len; ++i) n[i] = b->data[i];
  if (b->data) prog->alloc.free(prog->alloc.user, b->data);
  b->data = n;
  b->cap = cap;
  return 1;
}
static void buf_add(ClcProgram *prog, Buf *b, const char *s, size_t n) {
  if (!buf_reserve(prog, b, n)) return;
  for (size_t i = 0; i < n; ++i) b->data[b->len + i] = s[i];
  b->len += n;
  b->data[b->len] = 0;
}
static void buf_ch(ClcProgram *prog, Buf *b, char c) { buf_add(prog, b, &c, 1); }
static void buf_str(ClcProgram *prog, Buf *b, const char *s) {
  if (s) buf_add(prog, b, s, slen(s));
}
static void buf_free(ClcProgram *prog, Buf *b) {
  if (b->data) prog->alloc.free(prog->alloc.user, b->data);
  b->data = 0;
  b->len = b->cap = 0;
}

static int is_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$'; }
static int is_ident_char(char c) { return is_ident_start(c) || (c >= '0' && c <= '9'); }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f'; }

static int slice_eq(const char *s, int len, const char *lit) {
  int n = (int)slen(lit);
  if (n != len) return 0;
  for (int i = 0; i < len; ++i) if (s[i] != lit[i]) return 0;
  return 1;
}

/* ---- comments ------------------------------------------------------------------------------------------------------------ */
static char *strip_comments(ClcProgram *prog, const char *src, size_t len, size_t *out_len) {
  char *out = (char *)prog->alloc.alloc(prog->alloc.user, len + 2);
  if (!out) return 0;
  size_t o = 0;
  int line = 1;
  for (size_t i = 0; i < len;) {
    char c = src[i];
    if (c == '/' && i + 1 < len && src[i + 1] == '/') {
      i += 2;
      while (i < len && src[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < len && src[i + 1] == '*') {
      int start_line = line;
      i += 2;
      int closed = 0;
      while (i + 1 < len) {
        if (src[i] == '*' && src[i + 1] == '/') { i += 2; closed = 1; break; }
        if (src[i] == '\n') { out[o++] = '\n'; ++line; }
        ++i;
      }
      if (!closed) {
        clc_logf(prog, "error: line %d: unterminated comment\n", start_line);
        prog->failed = 1;
        break;
      }
      out[o++] = ' ';
      continue;
    }
    if (c == '\n') ++line;
    if (c == '\r') { ++i; continue; }
    out[o++] = c;
    ++i;
  }
  out[o] = 0;
  *out_len = o;
  return out;
}

/* ---- macros -------------------------------------------------------------------------------------------------------------- */
static Macro *find_macro(Parser *p, const char *name, size_t n) {
  for (Macro *m = p->macros; m; m = m->next) {
    size_t k = 0;
    while (k < n && m->name[k] && m->name[k] == name[k]) ++k;
    if (k == n && m->name[k] == 0) return m;
  }
  return 0;
}

static void define_macro(ClcProgram *prog, Arena *a, Macro **head, const char *name, size_t nlen, const char *body, size_t blen, int is_func,
                         char **params, int nparams) {
  (void)prog;
  if (!name || nlen == 0) return;
  for (Macro *m = *head; m; m = m->next) {
    size_t k = 0;
    while (k < nlen && m->name[k] && m->name[k] == name[k]) ++k;
    if (k == nlen && m->name[k] == 0) {
      m->body = clc_strdup_n(a, body, blen);
      m->is_func = is_func;
      m->nparams = nparams;
      for (int i = 0; i < nparams && i < 16; ++i) m->params[i] = params[i];
      return;
    }
  }
  Macro *m = (Macro *)clc_arena_alloc(a, sizeof(Macro));
  if (!m) return;
  m->name = clc_strdup_n(a, name, nlen);
  m->body = clc_strdup_n(a, body, blen);
  m->is_func = is_func;
  m->nparams = nparams;
  for (int i = 0; i < nparams && i < 16; ++i) m->params[i] = params[i];
  m->next = *head;
  *head = m;
}

static int macro_disabled(Parser *p, const char *name, size_t n) {
  for (int i = 0; i < p->ndisabled; ++i) {
    const char *d = p->disabled[i];
    size_t k = 0;
    while (k < n && d[k] && d[k] == name[k]) ++k;
    if (k == n && d[k] == 0) return 1;
  }
  return 0;
}

static void expand_text(Parser *p, const char *text, size_t len, Buf *out);

static void expand_macro_call(Parser *p, Macro *m, char **args, int nargs, Buf *out) {
  if (p->macro_depth > 24 || p->ndisabled >= 64) {
    buf_str(p->prog, out, m->body);
    return;
  }
  Buf subst = {0};
  const char *b = m->body ? m->body : "";
  size_t bl = slen(b);
  for (size_t i = 0; i < bl;) {
    if (is_ident_start(b[i])) {
      size_t j = i + 1;
      while (j < bl && is_ident_char(b[j])) ++j;
      int replaced = 0;
      for (int k = 0; k < m->nparams && k < 16; ++k) {
        const char *pn = m->params[k];
        if (!pn) continue;
        if (slice_eq(b + i, (int)(j - i), pn)) {
          if (k < nargs && args[k]) buf_str(p->prog, &subst, args[k]);
          replaced = 1;
          break;
        }
      }
      if (!replaced) buf_add(p->prog, &subst, b + i, j - i);
      i = j;
    } else {
      buf_ch(p->prog, &subst, b[i++]);
    }
  }
  p->disabled[p->ndisabled++] = m->name;
  ++p->macro_depth;
  expand_text(p, subst.data ? subst.data : "", subst.len, out);
  --p->macro_depth;
  --p->ndisabled;
  buf_free(p->prog, &subst);
}

static void expand_text(Parser *p, const char *text, size_t len, Buf *out) {
  for (size_t i = 0; i < len;) {
    char c = text[i];
    if (c == '"' || c == '\'') {
      char q = c;
      buf_ch(p->prog, out, c);
      ++i;
      while (i < len) {
        char d = text[i];
        buf_ch(p->prog, out, d);
        ++i;
        if (d == '\\' && i < len) { buf_ch(p->prog, out, text[i++]); continue; }
        if (d == q) break;
      }
      continue;
    }
    if (is_ident_start(c)) {
      size_t j = i + 1;
      while (j < len && is_ident_char(text[j])) ++j;
      Macro *m = 0;
      if (!macro_disabled(p, text + i, j - i)) {
        for (Macro *mm = p->macros; mm; mm = mm->next) {
          size_t ml = slen(mm->name);
          if (ml == j - i && slice_eq(text + i, (int)ml, mm->name)) { m = mm; break; }
        }
      }
      if (m && !m->is_func) {
        p->disabled[p->ndisabled++] = m->name;
        ++p->macro_depth;
        expand_text(p, m->body ? m->body : "", slen(m->body ? m->body : ""), out);
        --p->macro_depth;
        --p->ndisabled;
        i = j;
        continue;
      }
      if (m && m->is_func) {
        size_t k2 = j;
        while (k2 < len && is_space(text[k2])) ++k2;
        if (k2 < len && text[k2] == '(') {
          char *args[16];
          int nargs = 0;
          size_t a = k2 + 1;
          int depth = 1;
          size_t arg_start = a;
          while (a < len && depth > 0) {
            char d = text[a];
            if (d == '(') ++depth;
            else if (d == ')') { --depth; if (depth == 0) break; }
            else if (d == ',' && depth == 1) {
              if (nargs < 16) args[nargs++] = clc_strdup_n(p->a, text + arg_start, a - arg_start);
              arg_start = a + 1;
            }
            ++a;
          }
          if (depth == 0 && nargs < 16) args[nargs++] = clc_strdup_n(p->a, text + arg_start, a - arg_start);
          expand_macro_call(p, m, args, nargs, out);
          i = a < len ? a + 1 : a;
          continue;
        }
      }
      buf_add(p->prog, out, text + i, j - i);
      i = j;
      continue;
    }
    buf_ch(p->prog, out, c);
    ++i;
  }
}

/* ---- #if expression evaluator -------------------------------------------------------------------------------------------- */
typedef struct Eval {
  const char *s;
  Parser *p;
  int ok;
} Eval;

static void ev_ws(Eval *e) { while (*e->s == ' ' || *e->s == '\t') ++e->s; }
static int64_t ev_expr(Eval *e);

static int64_t ev_primary(Eval *e) {
  ev_ws(e);
  if (*e->s == '(') {
    ++e->s;
    int64_t v = ev_expr(e);
    ev_ws(e);
    if (*e->s == ')') ++e->s;
    return v;
  }
  if (*e->s == '!') { ++e->s; return !ev_primary(e); }
  if (*e->s == '~') { ++e->s; return ~ev_primary(e); }
  if (*e->s == '-') { ++e->s; return -ev_primary(e); }
  if (*e->s == '+') { ++e->s; return ev_primary(e); }
  if (is_digit(*e->s)) {
    int base = 10;
    const char *q = e->s;
    if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) { base = 16; q += 2; }
    int64_t v = 0;
    while (*q) {
      int d = -1;
      char c = *q;
      if (c >= '0' && c <= '9') d = c - '0';
      else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
      if (d < 0 || d >= base) break;
      v = v * base + d;
      ++q;
    }
    while (*q == 'u' || *q == 'U' || *q == 'l' || *q == 'L') ++q;
    e->s = q;
    return v;
  }
  if (is_ident_start(*e->s)) {
    const char *q = e->s;
    while (is_ident_char(*q)) ++q;
    size_t n = (size_t)(q - e->s);
    if (slice_eq(e->s, (int)n, "defined")) {
      e->s = q;
      ev_ws(e);
      int paren = 0;
      if (*e->s == '(') { paren = 1; ++e->s; ev_ws(e); }
      const char *id = e->s;
      while (is_ident_char(*e->s)) ++e->s;
      int val = find_macro(e->p, id, (size_t)(e->s - id)) ? 1 : 0;
      if (paren) { ev_ws(e); if (*e->s == ')') ++e->s; }
      return val;
    }
    e->s = q;
    return 0;
  }
  e->ok = 0;
  return 0;
}
static int64_t ev_mul(Eval *e) {
  int64_t v = ev_primary(e);
  for (;;) {
    ev_ws(e);
    char c = *e->s;
    if (c == '*') { ++e->s; v *= ev_primary(e); }
    else if (c == '/') { ++e->s; int64_t r = ev_primary(e); v = r ? v / r : 0; }
    else if (c == '%') { ++e->s; int64_t r = ev_primary(e); v = r ? v % r : 0; }
    else break;
  }
  return v;
}
static int64_t ev_add(Eval *e) {
  int64_t v = ev_mul(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '+') { ++e->s; v += ev_mul(e); }
    else if (e->s[0] == '-') { ++e->s; v -= ev_mul(e); }
    else break;
  }
  return v;
}
static int64_t ev_shift(Eval *e) {
  int64_t v = ev_add(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '<' && e->s[1] == '<') { e->s += 2; v <<= ev_add(e); }
    else if (e->s[0] == '>' && e->s[1] == '>') { e->s += 2; v >>= ev_add(e); }
    else break;
  }
  return v;
}
static int64_t ev_rel(Eval *e) {
  int64_t v = ev_shift(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '<' && e->s[1] == '=') { e->s += 2; v = v <= ev_shift(e); }
    else if (e->s[0] == '>' && e->s[1] == '=') { e->s += 2; v = v >= ev_shift(e); }
    else if (e->s[0] == '<' && e->s[1] != '<') { ++e->s; v = v < ev_shift(e); }
    else if (e->s[0] == '>' && e->s[1] != '>') { ++e->s; v = v > ev_shift(e); }
    else break;
  }
  return v;
}
static int64_t ev_eq(Eval *e) {
  int64_t v = ev_rel(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '=' && e->s[1] == '=') { e->s += 2; v = v == ev_rel(e); }
    else if (e->s[0] == '!' && e->s[1] == '=') { e->s += 2; v = v != ev_rel(e); }
    else break;
  }
  return v;
}
static int64_t ev_band(Eval *e) {
  int64_t v = ev_eq(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '&' && e->s[1] != '&') { ++e->s; v &= ev_eq(e); }
    else break;
  }
  return v;
}
static int64_t ev_bxor(Eval *e) {
  int64_t v = ev_band(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '^') { ++e->s; v ^= ev_band(e); }
    else break;
  }
  return v;
}
static int64_t ev_bor(Eval *e) {
  int64_t v = ev_bxor(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '|' && e->s[1] != '|') { ++e->s; v |= ev_bxor(e); }
    else break;
  }
  return v;
}
static int64_t ev_land(Eval *e) {
  int64_t v = ev_bor(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '&' && e->s[1] == '&') { e->s += 2; int64_t r = ev_bor(e); v = v && r; }
    else break;
  }
  return v;
}
static int64_t ev_lor(Eval *e) {
  int64_t v = ev_land(e);
  for (;;) {
    ev_ws(e);
    if (e->s[0] == '|' && e->s[1] == '|') { e->s += 2; int64_t r = ev_land(e); v = v || r; }
    else break;
  }
  return v;
}
static int64_t ev_cond(Eval *e) {
  int64_t v = ev_lor(e);
  ev_ws(e);
  if (*e->s == '?') {
    ++e->s;
    int64_t a = ev_cond(e);
    ev_ws(e);
    if (*e->s == ':') ++e->s;
    int64_t b = ev_cond(e);
    return v ? a : b;
  }
  return v;
}
static int64_t ev_expr(Eval *e) { return ev_cond(e); }

static int eval_if_expression(Parser *p, const char *text) {
  Eval e;
  e.s = text;
  e.p = p;
  e.ok = 1;
  int64_t v = ev_expr(&e);
  return e.ok ? (int)(v != 0) : 0;
}

/* ---- preprocessor -------------------------------------------------------------------------------------------------------- */
static int preprocess(Parser *p, const char *src, size_t len, const char *options, Buf *out) {
  size_t clean_len = 0;
  char *clean = strip_comments(p->prog, src, len, &clean_len);
  if (!clean) return 0;
  define_macro(p->prog, p->a, &p->macros, "__OPENCL_VERSION__", 17, "120", 3, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "__OPENCL_C_VERSION__", 19, "120", 3, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "__ENDIAN_LITTLE__", 17, "1", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_LOCAL_MEM_FENCE", 19, "1", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_GLOBAL_MEM_FENCE", 20, "2", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_IMAGE_MEM_FENCE", 19, "4", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_ADDRESS_NONE", 16, "0", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_ADDRESS_CLAMP_TO_EDGE", 25, "1", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_ADDRESS_CLAMP", 17, "2", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_ADDRESS_REPEAT", 18, "3", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_ADDRESS_MIRRORED_REPEAT", 27, "4", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_NORMALIZED_COORDS_FALSE", 27, "0", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_NORMALIZED_COORDS_TRUE", 26, "8", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_FILTER_NEAREST", 18, "0", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "CLK_FILTER_LINEAR", 17, "16", 2, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "cl_khr_mipmap_image", 19, "1", 1, 0, 0, 0);
  define_macro(p->prog, p->a, &p->macros, "cl_khr_mipmap_image_writes", 26, "1", 1, 0, 0, 0);
  if (options) {
    const char *o = options;
    while (*o) {
      while (*o == ' ' || *o == '\t') ++o;
      if (!*o) break;
      const char *start = o;
      while (*o && *o != ' ' && *o != '\t') ++o;
      size_t n = (size_t)(o - start);
      if (n > 2 && start[0] == '-' && start[1] == 'D') {
        const char *def = start + 2;
        size_t dn = n - 2;
        size_t eq = 0;
        while (eq < dn && def[eq] != '=') ++eq;
        if (eq > 0) {
          if (eq < dn) define_macro(p->prog, p->a, &p->macros, def, eq, def + eq + 1, dn - eq - 1, 0, 0, 0);
          else define_macro(p->prog, p->a, &p->macros, def, eq, "1", 1, 0, 0, 0);
        }
      }
    }
  }
  struct Cond { int parent_active; int active; int taken; int else_seen; } stack[64];
  int nstack = 0;
  int active = 1;

  size_t pos = 0;
  Buf logical = {0};
  while (pos < clean_len) {
    buf_free(p->prog, &logical);
    int nlines = 0;
    for (;;) {
      size_t s = pos;
      while (pos < clean_len && clean[pos] != '\n') ++pos;
      size_t e = pos;
      int had_nl = pos < clean_len && clean[pos] == '\n';
      if (had_nl) { ++pos; ++nlines; if (nlines == 0) nlines = 1; }
      int cont = e > s && clean[e - 1] == '\\';
      if (cont) --e;
      for (size_t i = s; i < e; ++i) buf_ch(p->prog, &logical, clean[i]);
      if (!cont) break;
      if (pos >= clean_len) break;
    }
    const char *ls = logical.data ? logical.data : "";
    size_t ll = logical.len;
    size_t lead = 0;
    while (lead < ll && (ls[lead] == ' ' || ls[lead] == '\t')) ++lead;
    if (lead < ll && ls[lead] == '#') {
      size_t i = lead + 1;
      while (i < ll && (ls[i] == ' ' || ls[i] == '\t')) ++i;
      size_t ks = i;
      while (i < ll && is_ident_char(ls[i])) ++i;
      int klen = (int)(i - ks);
      while (i < ll && (ls[i] == ' ' || ls[i] == '\t')) ++i;
      const char *kw = ls + ks;
      const char *rest = ls + i;
      size_t rest_len = ll - i;
      if (slice_eq(kw, klen, "ifdef") || slice_eq(kw, klen, "ifndef")) {
        int is_ifndef = kw[0] == 'i' && kw[2] == 'n';
        size_t a = 0;
        while (a < rest_len && is_space(rest[a])) ++a;
        size_t b = a;
        while (b < rest_len && is_ident_char(rest[b])) ++b;
        int defined = find_macro(p, rest + a, b - a) != 0;
        int cond = is_ifndef ? !defined : defined;
        if (nstack < 64) {
          stack[nstack].parent_active = active;
          stack[nstack].active = active && cond;
          stack[nstack].taken = active && cond;
          stack[nstack].else_seen = 0;
          active = stack[nstack++].active;
        }
      } else if (slice_eq(kw, klen, "if")) {
        int cond = active ? eval_if_expression(p, clc_strdup_n(p->a, rest, rest_len)) : 0;
        if (nstack < 64) {
          stack[nstack].parent_active = active;
          stack[nstack].active = active && cond;
          stack[nstack].taken = active && cond;
          stack[nstack].else_seen = 0;
          active = stack[nstack++].active;
        }
      } else if (slice_eq(kw, klen, "elif")) {
        if (nstack > 0) {
          struct Cond *c = &stack[nstack - 1];
          if (!c->taken && c->parent_active && !c->else_seen) {
            int cond = eval_if_expression(p, clc_strdup_n(p->a, rest, rest_len));
            c->active = cond;
            if (cond) c->taken = 1;
          } else c->active = 0;
          active = c->active;
        }
      } else if (slice_eq(kw, klen, "else")) {
        if (nstack > 0) {
          struct Cond *c = &stack[nstack - 1];
          c->else_seen = 1;
          c->active = c->parent_active && !c->taken;
          if (c->active) c->taken = 1;
          active = c->active;
        }
      } else if (slice_eq(kw, klen, "endif")) {
        if (nstack > 0) active = stack[--nstack].parent_active;
      } else if (active && slice_eq(kw, klen, "define")) {
        size_t a = 0;
        while (a < rest_len && is_space(rest[a])) ++a;
        size_t b = a;
        while (b < rest_len && is_ident_char(rest[b])) ++b;
        if (b > a) {
          int is_func = 0;
          char *params[16];
          int nparams = 0;
          size_t j = b;
          if (j < rest_len && rest[j] == '(') {
            is_func = 1;
            ++j;
            while (j < rest_len) {
              while (j < rest_len && is_space(rest[j])) ++j;
              if (j < rest_len && rest[j] == ')') { ++j; break; }
              size_t ps = j;
              while (j < rest_len && is_ident_char(rest[j])) ++j;
              if (j > ps && nparams < 16) params[nparams++] = clc_strdup_n(p->a, rest + ps, j - ps);
              while (j < rest_len && is_space(rest[j])) ++j;
              if (j < rest_len && rest[j] == ',') ++j;
              else if (j < rest_len && rest[j] == ')') { ++j; break; }
              else break;
            }
          }
          while (j < rest_len && is_space(rest[j])) ++j;
          define_macro(p->prog, p->a, &p->macros, rest + a, b - a, rest + j, rest_len - j, is_func, params, nparams);
        }
      } else if (active && slice_eq(kw, klen, "undef")) {
        size_t a = 0;
        while (a < rest_len && is_space(rest[a])) ++a;
        size_t b = a;
        while (b < rest_len && is_ident_char(rest[b])) ++b;
        Macro **link = &p->macros;
        while (*link) {
          Macro *m = *link;
          if (slice_eq(rest + a, (int)(b - a), m->name)) { *link = m->next; break; }
          link = &m->next;
        }
      }
      for (int k = 0; k < (nlines ? nlines : 1); ++k) buf_ch(p->prog, out, '\n');
      continue;
    }
    if (active && ll) {
      Buf expanded = {0};
      expand_text(p, ls, ll, &expanded);
      if (expanded.data) buf_str(p->prog, out, expanded.data);
      buf_free(p->prog, &expanded);
    }
    for (int k = 0; k < (nlines ? nlines : 1); ++k) buf_ch(p->prog, out, '\n');
  }
  buf_free(p->prog, &logical);
  p->prog->alloc.free(p->prog->alloc.user, clean);
  return 1;
}

/* ---- tokenizer ----------------------------------------------------------------------------------------------------------- */
static int add_token(Parser *p, Token t) {
  if (p->ntoks + 2 > p->cap) {
    int cap = p->cap ? p->cap * 2 : 1024;
    Token *arr = (Token *)clc_arena_alloc(p->a, (size_t)cap * sizeof(Token));
    if (!arr) return 0;
    for (int i = 0; i < p->ntoks; ++i) arr[i] = p->toks[i];
    p->toks = arr;
    p->cap = cap;
  }
  p->toks[p->ntoks++] = t;
  return 1;
}

static int tokenize(Parser *p, const char *src, size_t len) {
  int line = 1;
  size_t i = 0;
  while (i < len) {
    char c = src[i];
    if (c == '\n') { ++line; ++i; continue; }
    if (is_space(c)) { ++i; continue; }
    Token t;
    for (size_t k = 0; k < sizeof t; ++k) ((unsigned char *)&t)[k] = 0;
    t.line = line;
    t.s = src + i;
    if (is_ident_start(c)) {
      size_t j = i + 1;
      while (j < len && is_ident_char(src[j])) ++j;
      t.kind = TK_IDENT;
      t.len = (int)(j - i);
      add_token(p, t);
      i = j;
      continue;
    }
    if (is_digit(c) || (c == '.' && i + 1 < len && is_digit(src[i + 1]))) {
      size_t j = i;
      int is_float = 0;
      if (c == '0' && j + 1 < len && (src[j + 1] == 'x' || src[j + 1] == 'X')) {
        j += 2;
        while (j < len && ((src[j] >= '0' && src[j] <= '9') || (src[j] >= 'a' && src[j] <= 'f') || (src[j] >= 'A' && src[j] <= 'F'))) ++j;
      } else {
        while (j < len && is_digit(src[j])) ++j;
        if (j < len && src[j] == '.') { is_float = 1; ++j; while (j < len && is_digit(src[j])) ++j; }
        if (j < len && (src[j] == 'e' || src[j] == 'E')) {
          is_float = 1;
          ++j;
          if (j < len && (src[j] == '+' || src[j] == '-')) ++j;
          while (j < len && is_digit(src[j])) ++j;
        }
      }
      size_t num_end = j;
      int is_unsigned = 0, is_long = 0;
      while (j < len && (src[j] == 'u' || src[j] == 'U' || src[j] == 'l' || src[j] == 'L' || src[j] == 'f' || src[j] == 'F' || src[j] == 'h' || src[j] == 'H')) {
        if (src[j] == 'u' || src[j] == 'U') is_unsigned = 1;
        if (src[j] == 'l' || src[j] == 'L') is_long = 1;
        if (src[j] == 'f' || src[j] == 'F' || src[j] == 'h' || src[j] == 'H') is_float = 1;
        ++j;
      }
      t.len = (int)(j - i);
      if (is_float) {
        t.kind = TK_FLOAT;
        double v = 0;
        size_t q = i;
        while (q < num_end && is_digit(src[q])) { v = v * 10 + (src[q] - '0'); ++q; }
        if (q < num_end && src[q] == '.') { ++q; double frac = 0.1; while (q < num_end && is_digit(src[q])) { v += (src[q] - '0') * frac; frac *= 0.1; ++q; } }
        if (q < num_end && (src[q] == 'e' || src[q] == 'E')) {
          ++q;
          int eneg = 0;
          if (q < num_end && (src[q] == '+' || src[q] == '-')) { eneg = src[q] == '-'; ++q; }
          int ex = 0;
          while (q < num_end && is_digit(src[q])) { ex = ex * 10 + (src[q] - '0'); ++q; }
          for (int k = 0; k < ex; ++k) v = eneg ? v / 10.0 : v * 10.0;
        }
        t.f = v;
      } else {
        t.kind = TK_NUM;
        uint64_t v = 0;
        int base = 10;
        size_t q = i;
        if (src[q] == '0' && q + 1 < num_end && (src[q + 1] == 'x' || src[q + 1] == 'X')) { base = 16; q += 2; }
        else if (src[q] == '0' && num_end - q > 1) { base = 8; ++q; }
        while (q < num_end) {
          int d = -1;
          char ch = src[q];
          if (ch >= '0' && ch <= '9') d = ch - '0';
          else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
          else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
          if (d < 0 || d >= base) break;
          v = v * (uint64_t)base + (uint64_t)d;
          ++q;
        }
        t.i = (int64_t)v;
      }
      t.is_unsigned = is_unsigned;
      t.is_long = is_long;
      add_token(p, t);
      i = j;
      continue;
    }
    if (c == '\'') {
      size_t j = i + 1;
      int value = 0;
      if (j < len && src[j] == '\\') {
        ++j;
        char e = j < len ? src[j++] : 0;
        switch (e) {
          case 'n': value = '\n'; break;
          case 't': value = '\t'; break;
          case 'r': value = '\r'; break;
          case '0': value = 0; break;
          case '\\': value = '\\'; break;
          case '\'': value = '\''; break;
          case '"': value = '"'; break;
          case 'x': {
            int v = 0;
            while (j < len && ((src[j] >= '0' && src[j] <= '9') || (src[j] >= 'a' && src[j] <= 'f') || (src[j] >= 'A' && src[j] <= 'F'))) {
              char ch = src[j++];
              v = v * 16 + (ch <= '9' ? ch - '0' : (ch <= 'F' ? ch - 'A' + 10 : ch - 'a' + 10));
            }
            value = v;
            break;
          }
          default: value = (unsigned char)e; break;
        }
      } else if (j < len) {
        value = (unsigned char)src[j++];
      }
      while (j < len && src[j] != '\'') ++j;
      if (j < len) ++j;
      t.kind = TK_CHAR;
      t.i = value;
      t.len = (int)(j - i);
      add_token(p, t);
      i = j;
      continue;
    }
    if (c == '"') {
      size_t j = i + 1;
      while (j < len) {
        if (src[j] == '\\' && j + 1 < len) { j += 2; continue; }
        if (src[j] == '"') { ++j; break; }
        ++j;
      }
      t.kind = TK_STR;
      t.len = (int)(j - i);
      add_token(p, t);
      i = j;
      continue;
    }
    static const char *ops[] = {
      "<<=", ">>=", "...", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
      "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^="
    };
    int matched = 0;
    for (size_t k = 0; k < sizeof ops / sizeof ops[0]; ++k) {
      int ol = (int)slen(ops[k]);
      if (i + (size_t)ol <= len && slice_eq(src + i, ol, ops[k])) {
        t.kind = TK_PUNCT;
        t.len = ol;
        add_token(p, t);
        i += (size_t)ol;
        matched = 1;
        break;
      }
    }
    if (matched) continue;
    t.kind = TK_PUNCT;
    t.len = 1;
    add_token(p, t);
    ++i;
  }
  Token eof;
  for (size_t k = 0; k < sizeof eof; ++k) ((unsigned char *)&eof)[k] = 0;
  eof.kind = TK_EOF;
  eof.line = line;
  eof.s = "";
  add_token(p, eof);
  return !p->failed;
}

/* ---- parser utilities ---------------------------------------------------------------------------------------------------- */
static Token *cur(Parser *p) { return &p->toks[p->pos < p->ntoks ? p->pos : p->ntoks - 1]; }
static Token *peek(Parser *p, int n) {
  int i = p->pos + n;
  if (i < 0) i = 0;
  if (i >= p->ntoks) i = p->ntoks - 1;
  return &p->toks[i];
}
static int tok_is(Token *t, const char *s) {
  if (t->kind != TK_PUNCT && t->kind != TK_IDENT) return 0;
  return slice_eq(t->s, t->len, s);
}
static int accept(Parser *p, const char *s) {
  if (tok_is(cur(p), s)) { ++p->pos; return 1; }
  return 0;
}
static int expect(Parser *p, const char *s) {
  if (accept(p, s)) return 1;
  if (!p->failed) {
    clc_logf(p->prog, "error: line %d: expected '%s', got '%.*s'\n", cur(p)->line, s, cur(p)->len, cur(p)->s);
    p->failed = 1;
  }
  return 0;
}
static int parse_error(Parser *p, const char *msg) {
  if (!p->failed) {
    clc_logf(p->prog, "error: line %d: %s near '%.*s'\n", cur(p)->line, msg, cur(p)->len, cur(p)->s);
    p->failed = 1;
  }
  return 0;
}
static int is_punct(Token *t, char c) { return t->kind == TK_PUNCT && t->len == 1 && t->s[0] == c; }

static void scope_push(Parser *p) {
  struct Scope *s = (struct Scope *)clc_arena_alloc(p->a, sizeof(struct Scope));
  if (!s) return;
  for (size_t i = 0; i < sizeof *s; ++i) ((unsigned char *)s)[i] = 0;
  s->parent = p->scope;
  p->scope = s;
}
static void scope_pop(Parser *p) { if (p->scope) p->scope = p->scope->parent; }

static Type *find_typedef(Parser *p, const char *name, int len) {
  for (struct Scope *s = p->scope; s; s = s->parent) {
    for (int i = s->ntypedefs - 1; i >= 0; --i) {
      if (slice_eq(name, len, s->typedefs[i].name)) return s->typedefs[i].type;
    }
  }
  return 0;
}
static void add_typedef(Parser *p, const char *name, int len, Type *t) {
  if (!p->scope || p->scope->ntypedefs >= 128) return;
  p->scope->typedefs[p->scope->ntypedefs].name = clc_strdup_n(p->a, name, (size_t)len);
  p->scope->typedefs[p->scope->ntypedefs].type = t;
  p->scope->ntypedefs++;
}
static Type *find_tag(Parser *p, const char *name, int len) {
  for (struct Scope *s = p->scope; s; s = s->parent) {
    for (int i = s->ntags - 1; i >= 0; --i) {
      if (slice_eq(name, len, s->tags[i].name)) return s->tags[i].type;
    }
  }
  return 0;
}
static void add_tag(Parser *p, const char *name, int len, Type *t) {
  if (!p->scope || p->scope->ntags >= 32) return;
  p->scope->tags[p->scope->ntags].name = clc_strdup_n(p->a, name, (size_t)len);
  p->scope->tags[p->scope->ntags].type = t;
  p->scope->ntags++;
}

typedef struct DeclSpec {
  Type *type;
  int is_typedef, is_static, is_extern, is_kernel, is_const;
  int space, has_space;
  int line;
  uint32_t req_wg[3];
  int has_req_wg;
} DeclSpec;

static int parse_attributes(Parser *p, DeclSpec *ds);
static int parse_declarator(Parser *p, DeclSpec ds, char **name_out, Type **type_out, Param **params_out, int *nparams_out);

static int mc_is_keyword(Token *t) {
  static const char *kw[] = {
    "typedef", "static", "extern", "inline", "const", "volatile", "restrict", "return", "if", "else", "for", "while",
    "do", "switch", "case", "default", "break", "continue", "goto", "sizeof", "struct", "union", "enum",
    "__kernel", "kernel", "__global", "global", "__local", "local", "__constant", "constant", "__private", "private",
    "__attribute__", "unsigned", "signed", "long", "short", "int", "char", "float", "double", "half", "void", "bool",
    "uchar", "ushort", "uint", "ulong", "size_t", "__inline"
  };
  for (size_t i = 0; i < sizeof kw / sizeof kw[0]; ++i) if (tok_is(t, kw[i])) return 1;
  return 0;
}

static int is_type_start(Parser *p, int pos) {
  Token *t = &p->toks[pos < p->ntoks ? pos : p->ntoks - 1];
  if (t->kind != TK_IDENT) return 0;
  static const char *kw[] = {
    "typedef", "static", "extern", "inline", "const", "volatile", "restrict",
    "__kernel", "kernel", "__global", "global", "__local", "local", "__constant", "constant",
    "__private", "private", "__read_only", "read_only", "__attribute__", "unsigned", "signed",
    "long", "short", "struct", "union", "enum", "void", "bool", "char", "uchar", "short", "ushort",
    "int", "uint", "float", "double", "half", "size_t", "ptrdiff_t", "intptr_t", "uintptr_t",
    "__inline", "__volatile", "__const", "__restrict", "__func__", "pipe", "__generic", "generic"
  };
  for (size_t i = 0; i < sizeof kw / sizeof kw[0]; ++i) if (tok_is(t, kw[i])) return 1;
  if (find_typedef(p, t->s, t->len)) return 1;
  int vec;
  return clc_base_of_name(t->s, (size_t)t->len, &vec) >= 0;
}

static int parse_declspec(Parser *p, DeclSpec *ds) {
  for (size_t i = 0; i < sizeof *ds; ++i) ((unsigned char *)ds)[i] = 0;
  ds->line = cur(p)->line;
  ds->space = SP_PRIVATE;
  int sign = 0;        /* 0 none, 1 signed, 2 unsigned */
  int is_long = 0, is_short = 0, is_char = 0, is_int_word = 0, is_float = 0, is_double = 0, is_half = 0, is_void = 0, is_bool = 0;
  int chosen = -1, chosen_vec = 1;
  Type *type = 0;
  int const_flag = 0;
  for (;;) {
    Token *t = cur(p);
    if (t->kind != TK_IDENT) break;
    if (tok_is(t, "typedef")) { ds->is_typedef = 1; ++p->pos; continue; }
    if (tok_is(t, "static")) { ds->is_static = 1; ++p->pos; continue; }
    if (tok_is(t, "extern")) { ds->is_extern = 1; ++p->pos; continue; }
    if (tok_is(t, "inline") || tok_is(t, "__inline")) { ++p->pos; continue; }
    if (tok_is(t, "const") || tok_is(t, "__const")) { const_flag = 1; ds->is_const = 1; ++p->pos; continue; }
    if (tok_is(t, "volatile") || tok_is(t, "__volatile") || tok_is(t, "restrict") || tok_is(t, "__restrict")) { ++p->pos; continue; }
    if (tok_is(t, "__kernel") || tok_is(t, "kernel")) { ds->is_kernel = 1; ++p->pos; continue; }
    if (tok_is(t, "__global") || tok_is(t, "global")) { ds->space = SP_GLOBAL; ds->has_space = 1; ++p->pos; continue; }
    if (tok_is(t, "__local") || tok_is(t, "local")) { ds->space = SP_LOCAL; ds->has_space = 1; ++p->pos; continue; }
    if (tok_is(t, "__constant") || tok_is(t, "constant")) { ds->space = SP_CONST; ds->has_space = 1; ++p->pos; continue; }
    if (tok_is(t, "__private") || tok_is(t, "private")) { ds->space = SP_PRIVATE; ds->has_space = 1; ++p->pos; continue; }
    if (tok_is(t, "__read_only") || tok_is(t, "read_only") || tok_is(t, "__write_only") || tok_is(t, "write_only") ||
        tok_is(t, "__read_write") || tok_is(t, "read_write") || tok_is(t, "pipe") || tok_is(t, "__generic") || tok_is(t, "generic")) {
      ++p->pos; continue;
    }
    if (tok_is(t, "__attribute__")) { if (!parse_attributes(p, ds)) return 0; continue; }
    if (tok_is(t, "unsigned")) { sign = 2; ++p->pos; continue; }
    if (tok_is(t, "signed")) { sign = 1; ++p->pos; continue; }
    if (tok_is(t, "long")) { is_long = 1; ++p->pos; continue; }
    if (tok_is(t, "short")) { is_short = 1; ++p->pos; continue; }
    if (tok_is(t, "int")) { is_int_word = 1; ++p->pos; continue; }
    if (tok_is(t, "char")) { is_char = 1; ++p->pos; continue; }
    if (tok_is(t, "float")) { is_float = 1; is_int_word = 0; chosen = B_FLOAT; ++p->pos; continue; }
    if (tok_is(t, "double")) { is_double = 1; chosen = B_DOUBLE; ++p->pos; continue; }
    if (tok_is(t, "half")) { is_half = 1; chosen = B_HALF; ++p->pos; continue; }
    if (tok_is(t, "void")) { is_void = 1; chosen = B_VOID; ++p->pos; continue; }
    if (tok_is(t, "bool")) { is_bool = 1; chosen = B_BOOL; ++p->pos; continue; }
    if (tok_is(t, "struct") || tok_is(t, "union")) {
      int is_union = tok_is(t, "union");
      ++p->pos;
      char *tag_name = 0;
      int tag_len = 0;
      if (cur(p)->kind == TK_IDENT) { tag_name = clc_strdup_n(p->a, cur(p)->s, (size_t)cur(p)->len); tag_len = cur(p)->len; ++p->pos; }
      Type *st = 0;
      if (cur(p)->kind == TK_PUNCT && is_punct(cur(p), '{')) {
        ++p->pos;
        st = type_new(p->a, TK_STRUCT);
        st->tag = tag_name;
        Field *fields = (Field *)clc_arena_alloc(p->a, sizeof(Field) * 64);
        int nf = 0;
        while (cur(p)->kind != TK_EOF && !is_punct(cur(p), '}')) {
          DeclSpec fds;
          if (!parse_declspec(p, &fds)) return 0;
          if (!fds.type) { parse_error(p, "struct member without a type"); return 0; }
          for (;;) {
            char *mname = 0;
            Type *mtype = 0;
            if (!parse_declarator(p, fds, &mname, &mtype, 0, 0)) return 0;
            if (nf < 64 && mtype) {
              fields[nf].name = mname ? mname : clc_strdup(p->a, "");
              fields[nf].type = mtype;
              fields[nf].offset = 0;
              fields[nf].size = mtype->size;
              nf++;
            }
            if (!accept(p, ",")) break;
          }
          expect(p, ";");
        }
        expect(p, "}");
        uint32_t off = 0, align = 1;
        for (int i = 0; i < nf; ++i) {
          uint32_t fa = clc_type_align(fields[i].type);
          if (fa > align) align = fa;
          if (is_union) { fields[i].offset = 0; if (fields[i].size > off) off = fields[i].size; }
          else {
            off = (off + fa - 1) & ~(fa - 1);
            fields[i].offset = off;
            off += fields[i].size;
          }
        }
        off = (off + align - 1) & ~(align - 1);
        st->size = off;
        st->align = align;
        st->field_count = nf;
        st->fields = fields;
        if (tag_name) add_tag(p, tag_name, tag_len, st);
        type = st;
        chosen = -2;
        break;
      } else {
        st = tag_name ? find_tag(p, tag_name, tag_len) : 0;
        if (!st) { parse_error(p, "unknown struct type"); return 0; }
        type = st;
        chosen = -2;
        break;
      }
    }
    if (tok_is(t, "enum")) {
      ++p->pos;
      if (cur(p)->kind == TK_IDENT) ++p->pos;
      if (cur(p)->kind == TK_PUNCT && is_punct(cur(p), '{')) {
        ++p->pos;
        int depth = 1;
        while (cur(p)->kind != TK_EOF && depth > 0) {
          if (is_punct(cur(p), '{')) ++depth;
          else if (is_punct(cur(p), '}')) { --depth; if (!depth) break; }
          ++p->pos;
        }
        accept(p, "}");
      }
      type = p->int_t;
      chosen = -2;
      break;
    }
    if (chosen == -1 && !is_char && !is_short && !is_long && !is_int_word && !sign) {
      int v = 1;
      int b = clc_base_of_name(t->s, (size_t)t->len, &v);
      if (b >= 0) {
        int basic = slice_eq(t->s, t->len, "void") || slice_eq(t->s, t->len, "bool") || slice_eq(t->s, t->len, "char") ||
                    slice_eq(t->s, t->len, "uchar") || slice_eq(t->s, t->len, "short") || slice_eq(t->s, t->len, "ushort") ||
                    slice_eq(t->s, t->len, "int") || slice_eq(t->s, t->len, "uint") || slice_eq(t->s, t->len, "long") ||
                    slice_eq(t->s, t->len, "ulong") || slice_eq(t->s, t->len, "float") || slice_eq(t->s, t->len, "double") ||
                    slice_eq(t->s, t->len, "half");
        if (!basic) {
          Type *td = find_typedef(p, t->s, t->len);
          if (td) { type = td; chosen = -2; ++p->pos; break; }
          chosen = b;
          chosen_vec = v;
          ++p->pos;
          break;
        }
        if (v > 1) { chosen = b; chosen_vec = v; ++p->pos; break; }
        if (b == B_INT || b == B_UINT) { is_int_word = 1; if (b == B_UINT) sign = 2; ++p->pos; continue; }
        if (b == B_LONG || b == B_ULONG) { is_long = 1; if (b == B_ULONG) sign = 2; ++p->pos; continue; }
        if (b == B_SHORT || b == B_USHORT) { is_short = 1; if (b == B_USHORT) sign = 2; ++p->pos; continue; }
        if (b == B_CHAR || b == B_UCHAR) { is_char = 1; if (b == B_UCHAR) sign = 2; ++p->pos; continue; }
        chosen = b;
        ++p->pos;
        break;
      }
    }
    break;
  }
  if (chosen == -2) {
    ds->type = type;
    if (const_flag && type) type->is_const = 1;
    return 1;
  }
  if (chosen == -1 && !is_char && !is_short && !is_long && !is_int_word && !is_float && !is_double && !is_half && !is_void && !is_bool && !sign) {
    /* maybe a typedef name we missed */
    Token *t = cur(p);
    if (t->kind == TK_IDENT) {
      Type *td = find_typedef(p, t->s, t->len);
      if (td) { ++p->pos; ds->type = td; return 1; }
    }
    parse_error(p, "expected a type");
    return 0;
  }
  int base = chosen;
  if (base < 0) {
    if (is_float) base = B_FLOAT;
    else if (is_double) base = B_DOUBLE;
    else if (is_half) base = B_HALF;
    else if (is_void) base = B_VOID;
    else if (is_bool) base = B_BOOL;
    else if (is_char) base = sign == 2 ? B_UCHAR : B_CHAR;
    else if (is_short) base = sign == 2 ? B_USHORT : B_SHORT;
    else if (is_long) base = sign == 2 ? B_ULONG : B_LONG;
    else base = sign == 2 ? B_UINT : B_INT;
  }
  if ((base == B_INT || base == B_UINT) && sign != 0) base = sign == 2 ? B_UINT : B_INT;
  ds->type = clc_type_base(p->a, base, chosen_vec);
  if (const_flag && ds->type) ds->type->is_const = 1;
  return 1;
}

static int parse_attributes(Parser *p, DeclSpec *ds) {
  if (!accept(p, "__attribute__")) return 0;
  if (!expect(p, "(")) return 0;
  if (!expect(p, "(")) return 0;
  int depth = 2;
  while (cur(p)->kind != TK_EOF && depth > 0) {
    if (tok_is(cur(p), "reqd_work_group_size")) {
      ++p->pos;
      if (accept(p, "(")) {
        for (int k = 0; k < 3; ++k) {
          if (cur(p)->kind == TK_NUM) { ds->req_wg[k] = (uint32_t)cur(p)->i; ++p->pos; }
          if (k < 2) accept(p, ",");
        }
        expect(p, ")");
        ds->has_req_wg = 1;
        continue;
      }
    }
    if (is_punct(cur(p), '(')) ++depth;
    else if (is_punct(cur(p), ')')) --depth;
    ++p->pos;
  }
  return !p->failed;
}

/* Forward declaration: declarator. */
static int parse_declarator(Parser *p, DeclSpec ds, char **name_out, Type **type_out, Param **params_out, int *nparams_out);

static int parse_param_list(Parser *p, Param **params_out, int *nparams_out) {
  if (!expect(p, "(")) return 0;
  Param *params = 0;
  int nparams = 0;
  if (tok_is(cur(p), "void") && is_punct(peek(p, 1), ')')) {
    ++p->pos;
  } else if (!is_punct(cur(p), ')')) {
    params = (Param *)clc_arena_alloc(p->a, sizeof(Param) * 32);
    for (;;) {
      DeclSpec pds;
      if (!parse_declspec(p, &pds)) return 0;
      if (!pds.type) { parse_error(p, "parameter without a type"); return 0; }
      char *pname = 0;
      Type *ptype = 0;
      if (!parse_declarator(p, pds, &pname, &ptype, 0, 0)) return 0;
      if (ptype && ptype->kind == TK_ARRAY) ptype = type_ptr(p->a, ptype->elem, pds.has_space ? pds.space : SP_PRIVATE);
      if (ptype && ptype->kind == TK_PTR && pds.has_space && pds.space != SP_PRIVATE) ptype->space = pds.space;
      if (nparams < 32) {
        params[nparams].name = pname ? pname : clc_strdup_n(p->a, "_p", 2);
        params[nparams].type = ptype;
        params[nparams].space = pds.space;
        params[nparams].line = pds.line;
        nparams++;
      }
      if (!accept(p, ",")) break;
    }
  }
  if (!expect(p, ")")) return 0;
  *params_out = params;
  *nparams_out = nparams;
  return 1;
}

static int parse_declarator(Parser *p, DeclSpec ds, char **name_out, Type **type_out, Param **params_out, int *nparams_out) {
  Type *t = ds.type;
  int stars = 0;
  int ptr_space = ds.has_space && ds.space != SP_PRIVATE ? ds.space : SP_PRIVATE;
  int space_set = ds.has_space && ds.space != SP_PRIVATE;
  int const_flag = ds.is_const;
  while (accept(p, "*")) {
    ++stars;
    for (;;) {
      if (accept(p, "const") || accept(p, "__const")) { const_flag = 1; continue; }
      if (accept(p, "volatile") || accept(p, "__volatile") || accept(p, "restrict") || accept(p, "__restrict")) continue;
      if (accept(p, "__global") || accept(p, "global")) { ptr_space = SP_GLOBAL; space_set = 1; continue; }
      if (accept(p, "__local") || accept(p, "local")) { ptr_space = SP_LOCAL; space_set = 1; continue; }
      if (accept(p, "__constant") || accept(p, "constant")) { ptr_space = SP_CONST; space_set = 1; continue; }
      if (accept(p, "__private") || accept(p, "private")) { ptr_space = SP_PRIVATE; space_set = 1; continue; }
      break;
    }
  }
  if (const_flag && stars > 0) t->is_const = 1;
  for (int i = 0; i < stars; ++i) {
    int sp = (space_set && i == stars - 1) ? ptr_space : SP_PRIVATE;
    if (const_flag && i == stars - 1) t->is_const = 1;
    t = type_ptr(p->a, t, sp);
  }
  /* function returning pointer? skip: if '(' here and not '(' for declarator, treat as function */
  if (is_punct(cur(p), '(')) {
    /* parenthesized declarator like (*name)[N]: limited handling */
    ++p->pos;
    int extra = 0;
    while (accept(p, "*")) ++extra;
    char *inner_name = 0;
    if (cur(p)->kind == TK_IDENT) { inner_name = clc_strdup_n(p->a, cur(p)->s, (size_t)cur(p)->len); ++p->pos; }
    expect(p, ")");
    Type *nt = t;
    while (accept(p, "[")) {
      uint32_t len = 0;
      if (cur(p)->kind == TK_NUM) { len = (uint32_t)cur(p)->i; ++p->pos; }
      expect(p, "]");
      nt = type_array(p->a, nt, len);
    }
    for (int i = 0; i < extra; ++i) nt = type_ptr(p->a, nt, ptr_space);
    *name_out = inner_name;
    *type_out = nt;
    return 1;
  }
  char *name = 0;
  if (cur(p)->kind == TK_IDENT && !mc_is_keyword(cur(p))) {
    name = clc_strdup_n(p->a, cur(p)->s, (size_t)cur(p)->len);
    ++p->pos;
  }
  if (is_punct(cur(p), '(')) {
    /* function declarator (should normally be handled by the caller) */
    Param *params = 0;
    int nparams = 0;
    if (!parse_param_list(p, &params, &nparams)) return 0;
    if (params_out) { *params_out = params; *nparams_out = nparams; }
    *name_out = name;
    *type_out = t;
    return 1;
  }
  while (accept(p, "[")) {
    uint32_t len = 0;
    if (cur(p)->kind == TK_NUM) { len = (uint32_t)cur(p)->i; ++p->pos; }
    else if (cur(p)->kind != TK_PUNCT) {
      /* constant expression size: try parse and fold? not supported */
      parse_error(p, "array size must be a constant");
      return 0;
    }
    expect(p, "]");
    t = type_array(p->a, t, len);
  }
  for (;;) {
    if (accept(p, "const") || accept(p, "__const")) continue;
    if (accept(p, "volatile") || accept(p, "__volatile") || accept(p, "restrict") || accept(p, "__restrict")) continue;
    break;
  }
  *name_out = name;
  *type_out = t;
  return 1;
}

/* ---- expressions --------------------------------------------------------------------------------------------------------- */
static Expr *expr_new(Parser *p, int kind, int line) {
  Expr *e = (Expr *)clc_arena_alloc(p->a, sizeof(Expr));
  if (!e) return 0;
  for (size_t i = 0; i < sizeof *e; ++i) ((unsigned char *)e)[i] = 0;
  e->kind = kind;
  e->line = line;
  return e;
}
static Stmt *stmt_new(Parser *p, int kind, int line) {
  Stmt *s = (Stmt *)clc_arena_alloc(p->a, sizeof(Stmt));
  if (!s) return 0;
  for (size_t i = 0; i < sizeof *s; ++i) ((unsigned char *)s)[i] = 0;
  s->kind = kind;
  s->line = line;
  return s;
}

static Expr *parse_expr_assign(Parser *p);
static Expr *parse_expr_comma(Parser *p);

static Expr *parse_primary(Parser *p) {
  Token *t = cur(p);
  int line = t->line;
  if (t->kind == TK_NUM) {
    Expr *e = expr_new(p, EX_NUM, line);
    e->u.num.i = t->i;
    e->u.num.is_unsigned = t->is_unsigned;
    e->u.num.is_long = t->is_long;
    ++p->pos;
    return e;
  }
  if (t->kind == TK_FLOAT) {
    Expr *e = expr_new(p, EX_NUM, line);
    e->u.num.f = t->f;
    e->u.num.is_float = 1;
    ++p->pos;
    return e;
  }
  if (t->kind == TK_CHAR) {
    Expr *e = expr_new(p, EX_NUM, line);
    e->u.num.i = t->i;
    ++p->pos;
    return e;
  }
  if (t->kind == TK_IDENT) {
    Expr *e = expr_new(p, EX_IDENT, line);
    e->u.ident.name = clc_strdup_n(p->a, t->s, (size_t)t->len);
    ++p->pos;
    return e;
  }
  if (t->kind == TK_PUNCT && is_punct(t, '(')) {
    ++p->pos;
    if (is_type_start(p, p->pos)) {
      DeclSpec ds;
      if (!parse_declspec(p, &ds)) return 0;
      Type *ty = ds.type;
      while (accept(p, "*")) ty = type_ptr(p->a, ty, ds.has_space ? ds.space : SP_PRIVATE);
      if (!expect(p, ")")) return 0;
      Expr *operand = 0;
      if (is_punct(cur(p), '(')) {
        /* vector literal: (float4)(a, b, c, d) */
        ++p->pos;
        Expr *list = expr_new(p, EX_INIT_LIST, line);
        Expr **items = 0;
        int count = 0, cap = 0;
        if (!is_punct(cur(p), ')')) {
          for (;;) {
            Expr *item = parse_expr_assign(p);
            if (!item) return 0;
            if (count + 1 > cap) {
              int ncap = cap ? cap * 2 : 8;
              Expr **ni = (Expr **)clc_arena_alloc(p->a, sizeof(Expr *) * (size_t)ncap);
              if (!ni) return 0;
              for (int i = 0; i < count; ++i) ni[i] = items[i];
              items = ni;
              cap = ncap;
            }
            items[count++] = item;
            if (!accept(p, ",")) break;
          }
        }
        if (!expect(p, ")")) return 0;
        list->u.init.items = items;
        list->u.init.count = count;
        operand = list;
      } else {
        operand = parse_expr_assign(p);
      }
      if (!operand) return 0;
      Expr *e = expr_new(p, EX_CAST, line);
      e->u.cast.type = ty;
      e->u.cast.e = operand;
      return e;
    }
    Expr *e = parse_expr_comma(p);
    if (!e) return 0;
    if (!expect(p, ")")) return 0;
    return e;
  }
  if (t->kind == TK_PUNCT && is_punct(t, '{')) {
    ++p->pos;
    Expr *e = expr_new(p, EX_INIT_LIST, line);
    Expr **items = 0;
    int count = 0, cap = 0;
    while (cur(p)->kind != TK_EOF && !is_punct(cur(p), '}')) {
      Expr *item = 0;
      if (is_punct(cur(p), '{')) item = parse_primary(p);
      else item = parse_expr_assign(p);
      if (!item) return 0;
      if (count + 1 > cap) {
        int ncap = cap ? cap * 2 : 16;
        Expr **ni = (Expr **)clc_arena_alloc(p->a, sizeof(Expr *) * (size_t)ncap);
        if (!ni) return 0;
        for (int i = 0; i < count; ++i) ni[i] = items[i];
        items = ni;
        cap = ncap;
      }
      items[count++] = item;
      if (!accept(p, ",")) break;
    }
    if (!expect(p, "}")) return 0;
    e->u.init.items = items;
    e->u.init.count = count;
    return e;
  }
  parse_error(p, "expected an expression");
  return 0;
}

static Expr *parse_postfix(Parser *p) {
  Expr *e = parse_primary(p);
  if (!e) return 0;
  for (;;) {
    Token *t = cur(p);
    int line = t->line;
    if (is_punct(t, '(')) {
      ++p->pos;
      Expr **args = 0;
      int nargs = 0, cap = 0;
      if (!is_punct(cur(p), ')')) {
        for (;;) {
          Expr *arg = parse_expr_assign(p);
          if (!arg) return 0;
          if (nargs + 1 > cap) {
            int ncap = cap ? cap * 2 : 8;
            Expr **na = (Expr **)clc_arena_alloc(p->a, sizeof(Expr *) * (size_t)ncap);
            if (!na) return 0;
            for (int i = 0; i < nargs; ++i) na[i] = args[i];
            args = na;
            cap = ncap;
          }
          args[nargs++] = arg;
          if (!accept(p, ",")) break;
        }
      }
      if (!expect(p, ")")) return 0;
      Expr *c = expr_new(p, EX_CALL, line);
      if (e->kind == EX_IDENT) c->u.call.name = e->u.ident.name;
      else c->u.call.callee = e;
      c->u.call.args = args;
      c->u.call.nargs = nargs;
      e = c;
      continue;
    }
    if (is_punct(t, '[')) {
      ++p->pos;
      Expr *idx = parse_expr_comma(p);
      if (!idx) return 0;
      if (!expect(p, "]")) return 0;
      Expr *x = expr_new(p, EX_INDEX, line);
      x->u.index.base = e;
      x->u.index.index = idx;
      e = x;
      continue;
    }
    if (tok_is(t, ".") || tok_is(t, "->")) {
      int arrow = tok_is(t, "->");
      ++p->pos;
      if (cur(p)->kind != TK_IDENT) { parse_error(p, "expected a field name"); return 0; }
      Expr *x = expr_new(p, EX_MEMBER, line);
      x->u.member.base = e;
      x->u.member.name = clc_strdup_n(p->a, cur(p)->s, (size_t)cur(p)->len);
      x->u.member.arrow = arrow;
      ++p->pos;
      e = x;
      continue;
    }
    if (tok_is(t, "++") || tok_is(t, "--")) {
      int op = tok_is(t, "++") ? OP_PREINC : OP_PREDEC;
      ++p->pos;
      Expr *x = expr_new(p, EX_POST, line);
      x->u.unary.op = op;
      x->u.unary.a = e;
      e = x;
      continue;
    }
    break;
  }
  return e;
}

static Expr *parse_unary(Parser *p) {
  Token *t = cur(p);
  int line = t->line;
  if (tok_is(t, "sizeof")) {
    ++p->pos;
    if (is_punct(cur(p), '(') && is_type_start(p, p->pos + 1)) {
      ++p->pos;
      DeclSpec ds;
      if (!parse_declspec(p, &ds)) return 0;
      Type *ty = ds.type;
      while (accept(p, "*")) ty = type_ptr(p->a, ty, SP_PRIVATE);
      if (!expect(p, ")")) return 0;
      Expr *e = expr_new(p, EX_SIZEOF_TYPE, line);
      e->u.sizeof_e.type = ty;
      return e;
    }
    Expr *inner = parse_unary(p);
    if (!inner) return 0;
    Expr *e = expr_new(p, EX_SIZEOF_EXPR, line);
    e->u.sizeof_e.e = inner;
    return e;
  }
  int op = 0;
  if (tok_is(t, "++")) op = OP_PREINC;
  else if (tok_is(t, "--")) op = OP_PREDEC;
  else if (tok_is(t, "+")) op = OP_POS;
  else if (tok_is(t, "-")) op = OP_NEG;
  else if (tok_is(t, "!")) op = OP_NOT;
  else if (tok_is(t, "~")) op = OP_BITNOT;
  else if (tok_is(t, "*")) op = OP_DEREF;
  else if (tok_is(t, "&")) op = OP_ADDR;
  if (op) {
    ++p->pos;
    Expr *a = parse_unary(p);
    if (!a) return 0;
    Expr *e = expr_new(p, EX_UNARY, line);
    e->u.unary.op = op;
    e->u.unary.a = a;
    return e;
  }
  return parse_postfix(p);
}

static Expr *mk_bin(Parser *p, int op, Expr *a, Expr *b, int line) {
  Expr *e = expr_new(p, EX_BINARY, line);
  if (!e) return 0;
  e->u.binary.op = op;
  e->u.binary.a = a;
  e->u.binary.b = b;
  return e;
}

static Expr *parse_expr_mul(Parser *p) {
  Expr *a = parse_unary(p);
  if (!a) return 0;
  for (;;) {
    Token *t = cur(p);
    int op = 0;
    if (tok_is(t, "*")) op = OP_MUL;
    else if (tok_is(t, "/")) op = OP_DIV;
    else if (tok_is(t, "%")) op = OP_MOD;
    else break;
    int line = t->line;
    ++p->pos;
    Expr *b = parse_unary(p);
    if (!b) return 0;
    a = mk_bin(p, op, a, b, line);
  }
  return a;
}
static Expr *parse_expr_add(Parser *p) {
  Expr *a = parse_expr_mul(p);
  if (!a) return 0;
  for (;;) {
    Token *t = cur(p);
    int op = 0;
    if (tok_is(t, "+")) op = OP_ADD;
    else if (tok_is(t, "-")) op = OP_SUB;
    else break;
    int line = t->line;
    ++p->pos;
    Expr *b = parse_expr_mul(p);
    if (!b) return 0;
    a = mk_bin(p, op, a, b, line);
  }
  return a;
}
static Expr *parse_expr_shift(Parser *p) {
  Expr *a = parse_expr_add(p);
  if (!a) return 0;
  for (;;) {
    Token *t = cur(p);
    int op = 0;
    if (tok_is(t, "<<")) op = OP_SHL;
    else if (tok_is(t, ">>")) op = OP_SHR;
    else break;
    int line = t->line;
    ++p->pos;
    Expr *b = parse_expr_add(p);
    if (!b) return 0;
    a = mk_bin(p, op, a, b, line);
  }
  return a;
}
static Expr *parse_expr_rel(Parser *p) {
  Expr *a = parse_expr_shift(p);
  if (!a) return 0;
  for (;;) {
    Token *t = cur(p);
    int op = 0;
    if (tok_is(t, "<")) op = OP_LT;
    else if (tok_is(t, ">")) op = OP_GT;
    else if (tok_is(t, "<=")) op = OP_LE;
    else if (tok_is(t, ">=")) op = OP_GE;
    else break;
    int line = t->line;
    ++p->pos;
    Expr *b = parse_expr_shift(p);
    if (!b) return 0;
    a = mk_bin(p, op, a, b, line);
  }
  return a;
}
static Expr *parse_expr_eq(Parser *p) {
  Expr *a = parse_expr_rel(p);
  if (!a) return 0;
  for (;;) {
    Token *t = cur(p);
    int op = 0;
    if (tok_is(t, "==")) op = OP_EQ;
    else if (tok_is(t, "!=")) op = OP_NE;
    else break;
    int line = t->line;
    ++p->pos;
    Expr *b = parse_expr_rel(p);
    if (!b) return 0;
    a = mk_bin(p, op, a, b, line);
  }
  return a;
}
static Expr *parse_expr_band(Parser *p) {
  Expr *a = parse_expr_eq(p);
  if (!a) return 0;
  for (;;) {
    if (!tok_is(cur(p), "&")) break;
    int line = cur(p)->line;
    ++p->pos;
    Expr *b = parse_expr_eq(p);
    if (!b) return 0;
    a = mk_bin(p, OP_BAND, a, b, line);
  }
  return a;
}
static Expr *parse_expr_bxor(Parser *p) {
  Expr *a = parse_expr_band(p);
  if (!a) return 0;
  for (;;) {
    if (!tok_is(cur(p), "^")) break;
    int line = cur(p)->line;
    ++p->pos;
    Expr *b = parse_expr_band(p);
    if (!b) return 0;
    a = mk_bin(p, OP_BXOR, a, b, line);
  }
  return a;
}
static Expr *parse_expr_bor(Parser *p) {
  Expr *a = parse_expr_bxor(p);
  if (!a) return 0;
  for (;;) {
    if (!tok_is(cur(p), "|")) break;
    int line = cur(p)->line;
    ++p->pos;
    Expr *b = parse_expr_bxor(p);
    if (!b) return 0;
    a = mk_bin(p, OP_BOR, a, b, line);
  }
  return a;
}
static Expr *parse_expr_land(Parser *p) {
  Expr *a = parse_expr_bor(p);
  if (!a) return 0;
  for (;;) {
    if (!tok_is(cur(p), "&&")) break;
    int line = cur(p)->line;
    ++p->pos;
    Expr *b = parse_expr_bor(p);
    if (!b) return 0;
    a = mk_bin(p, OP_LAND, a, b, line);
  }
  return a;
}
static Expr *parse_expr_lor(Parser *p) {
  Expr *a = parse_expr_land(p);
  if (!a) return 0;
  for (;;) {
    if (!tok_is(cur(p), "||")) break;
    int line = cur(p)->line;
    ++p->pos;
    Expr *b = parse_expr_land(p);
    if (!b) return 0;
    a = mk_bin(p, OP_LOR, a, b, line);
  }
  return a;
}
static Expr *parse_expr_cond(Parser *p) {
  Expr *a = parse_expr_lor(p);
  if (!a) return 0;
  if (tok_is(cur(p), "?")) {
    int line = cur(p)->line;
    ++p->pos;
    Expr *then_e = parse_expr_comma(p);
    if (!then_e) return 0;
    if (!expect(p, ":")) return 0;
    Expr *else_e = parse_expr_cond(p);
    if (!else_e) return 0;
    Expr *e = expr_new(p, EX_COND, line);
    e->u.cond.cond = a;
    e->u.cond.then_e = then_e;
    e->u.cond.else_e = else_e;
    return e;
  }
  return a;
}
static Expr *parse_expr_assign(Parser *p) {
  Expr *a = parse_expr_cond(p);
  if (!a) return 0;
  Token *t = cur(p);
  int op = 0;
  if (tok_is(t, "=")) op = 0;
  else if (tok_is(t, "+=")) op = OP_ADD;
  else if (tok_is(t, "-=")) op = OP_SUB;
  else if (tok_is(t, "*=")) op = OP_MUL;
  else if (tok_is(t, "/=")) op = OP_DIV;
  else if (tok_is(t, "%=")) op = OP_MOD;
  else if (tok_is(t, "&=")) op = OP_BAND;
  else if (tok_is(t, "|=")) op = OP_BOR;
  else if (tok_is(t, "^=")) op = OP_BXOR;
  else if (tok_is(t, "<<=")) op = OP_SHL;
  else if (tok_is(t, ">>=")) op = OP_SHR;
  else return a;
  int line = t->line;
  ++p->pos;
  Expr *b = parse_expr_assign(p);
  if (!b) return 0;
  Expr *e = expr_new(p, EX_ASSIGN, line);
  e->u.assign.op = op;
  e->u.assign.a = a;
  e->u.assign.b = b;
  return e;
}
static Expr *parse_expr_comma(Parser *p) {
  Expr *a = parse_expr_assign(p);
  if (!a) return 0;
  while (tok_is(cur(p), ",")) {
    int line = cur(p)->line;
    ++p->pos;
    Expr *b = parse_expr_assign(p);
    if (!b) return 0;
    a = mk_bin(p, OP_COMMA, a, b, line);
  }
  return a;
}

/* ---- declarations and statements ---------------------------------------------------------------------------------------- */
static Stmt *parse_statement(Parser *p);

static Stmt *parse_declaration_stmt(Parser *p) {
  DeclSpec ds;
  int line = cur(p)->line;
  if (!parse_declspec(p, &ds)) return 0;
  if (!ds.type) { parse_error(p, "declaration without a type"); return 0; }
  if (ds.is_typedef) {
    for (;;) {
      char *name = 0;
      Type *ty = 0;
      if (!parse_declarator(p, ds, &name, &ty, 0, 0)) return 0;
      if (name && ty) add_typedef(p, name, (int)slen(name), ty);
      if (!accept(p, ",")) break;
    }
    if (!expect(p, ";")) return 0;
    return stmt_new(p, ST_EMPTY, line);
  }
  VarDecl **vars = 0;
  int count = 0, cap = 0;
  for (;;) {
    char *name = 0;
    Type *ty = 0;
    if (!parse_declarator(p, ds, &name, &ty, 0, 0)) return 0;
    Expr *init = 0;
    if (accept(p, "=")) {
      if (is_punct(cur(p), '{')) init = parse_primary(p);
      else init = parse_expr_assign(p);
      if (!init) return 0;
    }
    (void)parse_attributes(p, &ds);
    if (!name) { parse_error(p, "declaration without a name"); return 0; }
    VarDecl *v = (VarDecl *)clc_arena_alloc(p->a, sizeof(VarDecl));
    if (!v) return 0;
    v->name = name;
    v->type = ty;
    v->init = init;
    v->space = ds.space;
    if (v->space == SP_LOCAL && !ds.has_space) v->space = SP_PRIVATE;
    v->line = line;
    (void)parse_attributes(p, &ds);
    if (count + 1 > cap) {
      int ncap = cap ? cap * 2 : 8;
      VarDecl **nv = (VarDecl **)clc_arena_alloc(p->a, sizeof(VarDecl *) * (size_t)ncap);
      if (!nv) return 0;
      for (int i = 0; i < count; ++i) nv[i] = vars[i];
      vars = nv;
      cap = ncap;
    }
    vars[count++] = v;
    if (!accept(p, ",")) break;
  }
  if (!expect(p, ";")) return 0;
  Stmt *s = stmt_new(p, ST_DECL, line);
  s->u.decl.vars = vars;
  s->u.decl.count = count;
  return s;
}

static Stmt *parse_block_stmt(Parser *p) {
  int line = cur(p)->line;
  if (!expect(p, "{")) return 0;
  scope_push(p);
  Stmt **items = 0;
  int count = 0, cap = 0;
  while (cur(p)->kind != TK_EOF && !is_punct(cur(p), '}')) {
    Stmt *s = parse_statement(p);
    if (!s) break;
    if (count + 1 > cap) {
      int ncap = cap ? cap * 2 : 16;
      Stmt **ni = (Stmt **)clc_arena_alloc(p->a, sizeof(Stmt *) * (size_t)ncap);
      if (!ni) return 0;
      for (int i = 0; i < count; ++i) ni[i] = items[i];
      items = ni;
      cap = ncap;
    }
    items[count++] = s;
  }
  if (!expect(p, "}")) return 0;
  scope_pop(p);
  Stmt *s = stmt_new(p, ST_BLOCK, line);
  s->u.block.items = items;
  s->u.block.count = count;
  return s;
}

static Expr *parse_paren_expr(Parser *p) {
  if (!expect(p, "(")) return 0;
  Expr *e = parse_expr_comma(p);
  if (!e) return 0;
  if (!expect(p, ")")) return 0;
  return e;
}

static Stmt *parse_statement(Parser *p) {
  Token *t = cur(p);
  int line = t->line;
  if (is_punct(t, '{')) return parse_block_stmt(p);
  if (is_punct(t, ';')) { ++p->pos; return stmt_new(p, ST_EMPTY, line); }
  if (tok_is(t, "return")) {
    ++p->pos;
    Expr *value = 0;
    if (!is_punct(cur(p), ';')) {
      value = parse_expr_comma(p);
      if (!value) return 0;
    }
    if (!expect(p, ";")) return 0;
    Stmt *s = stmt_new(p, ST_RETURN, line);
    s->u.jump.value = value;
    return s;
  }
  if (tok_is(t, "if")) {
    ++p->pos;
    Expr *cond = parse_paren_expr(p);
    if (!cond) return 0;
    Stmt *then_s = parse_statement(p);
    if (!then_s) return 0;
    Stmt *else_s = 0;
    if (tok_is(cur(p), "else")) {
      ++p->pos;
      else_s = parse_statement(p);
      if (!else_s) return 0;
    }
    Stmt *s = stmt_new(p, ST_IF, line);
    s->u.ifs.cond = cond;
    s->u.ifs.then_s = then_s;
    s->u.ifs.else_s = else_s;
    return s;
  }
  if (tok_is(t, "while")) {
    ++p->pos;
    Expr *cond = parse_paren_expr(p);
    if (!cond) return 0;
    Stmt *body = parse_statement(p);
    if (!body) return 0;
    Stmt *s = stmt_new(p, ST_WHILE, line);
    s->u.loop.cond = cond;
    s->u.loop.body = body;
    return s;
  }
  if (tok_is(t, "do")) {
    ++p->pos;
    Stmt *body = parse_statement(p);
    if (!body) return 0;
    if (!tok_is(cur(p), "while")) { parse_error(p, "expected 'while' after 'do'"); return 0; }
    ++p->pos;
    Expr *cond = parse_paren_expr(p);
    if (!cond) return 0;
    if (!expect(p, ";")) return 0;
    Stmt *s = stmt_new(p, ST_DO, line);
    s->u.loop.cond = cond;
    s->u.loop.body = body;
    return s;
  }
  if (tok_is(t, "for")) {
    ++p->pos;
    if (!expect(p, "(")) return 0;
    scope_push(p);
    Stmt *init_stmt = 0;
    if (!is_punct(cur(p), ';')) {
      if (is_type_start(p, p->pos)) init_stmt = parse_declaration_stmt(p);
      else {
        Expr *ie = parse_expr_comma(p);
        if (!ie) { scope_pop(p); return 0; }
        init_stmt = stmt_new(p, ST_EXPR, line);
        init_stmt->u.expr = ie;
        if (!expect(p, ";")) { scope_pop(p); return 0; }
      }
    } else ++p->pos;
    if (!init_stmt) { init_stmt = stmt_new(p, ST_EMPTY, line); }
    if (p->failed) { scope_pop(p); return 0; }
    Expr *cond = 0;
    if (!is_punct(cur(p), ';')) {
      cond = parse_expr_comma(p);
      if (!cond) { scope_pop(p); return 0; }
    }
    if (!expect(p, ";")) { scope_pop(p); return 0; }
    Expr *step = 0;
    if (!is_punct(cur(p), ')')) {
      step = parse_expr_comma(p);
      if (!step) { scope_pop(p); return 0; }
    }
    if (!expect(p, ")")) { scope_pop(p); return 0; }
    Stmt *body = parse_statement(p);
    scope_pop(p);
    if (!body) return 0;
    Stmt *s = stmt_new(p, ST_FOR, line);
    s->u.fors.init_stmt = init_stmt;
    s->u.fors.cond = cond;
    s->u.fors.step = step;
    s->u.fors.body = body;
    return s;
  }
  if (tok_is(t, "break")) {
    ++p->pos;
    if (!expect(p, ";")) return 0;
    return stmt_new(p, ST_BREAK, line);
  }
  if (tok_is(t, "continue")) {
    ++p->pos;
    if (!expect(p, ";")) return 0;
    return stmt_new(p, ST_CONTINUE, line);
  }
  if (tok_is(t, "switch") || tok_is(t, "goto")) {
    parse_error(p, "switch/goto are not supported by this OpenCL compiler");
    return 0;
  }
  if (is_type_start(p, p->pos)) return parse_declaration_stmt(p);
  Expr *e = parse_expr_comma(p);
  if (!e) return 0;
  if (!expect(p, ";")) return 0;
  Stmt *s = stmt_new(p, ST_EXPR, line);
  s->u.expr = e;
  return s;
}

/* ---- top level ----------------------------------------------------------------------------------------------------------- */
static int parse_top_level(Parser *p) {
  while (cur(p)->kind != TK_EOF && !p->failed) {
    if (accept(p, ";")) continue;
    DeclSpec ds;
    if (!parse_declspec(p, &ds)) break;
    if (!ds.type) { parse_error(p, "declaration without a type"); break; }
    if (is_punct(cur(p), ';') && ds.type->kind == TK_STRUCT) { ++p->pos; continue; }
    if (ds.is_typedef) {
      for (;;) {
        char *name = 0;
        Type *ty = 0;
        if (!parse_declarator(p, ds, &name, &ty, 0, 0)) break;
        if (name && ty) add_typedef(p, name, (int)slen(name), ty);
        if (!accept(p, ",")) break;
      }
      if (!expect(p, ";")) break;
      continue;
    }
    int save = p->pos;
    int stars = 0;
    while (accept(p, "*")) ++stars;
    (void)parse_attributes(p, &ds);
    if (cur(p)->kind == TK_IDENT && !mc_is_keyword(cur(p)) && is_punct(peek(p, 1), '(')) {
      char *name = clc_strdup_n(p->a, cur(p)->s, (size_t)cur(p)->len);
      int fline = cur(p)->line;
      ++p->pos;
      Param *params = 0;
      int nparams = 0;
      if (!parse_param_list(p, &params, &nparams)) break;
      while (tok_is(cur(p), "__attribute__")) {
        if (!parse_attributes(p, &ds)) break;
      }
      if (p->failed) break;
      Type *ret = ds.type;
      for (int i = 0; i < stars; ++i) ret = type_ptr(p->a, ret, SP_PRIVATE);
      Function *fn = (Function *)clc_arena_alloc(p->a, sizeof(Function));
      if (!fn) break;
      for (size_t i = 0; i < sizeof *fn; ++i) ((unsigned char *)fn)[i] = 0;
      fn->name = name;
      fn->ret = ret;
      fn->params = params;
      fn->param_count = nparams;
      fn->is_kernel = ds.is_kernel;
      fn->line = fline;
      fn->local_hint[0] = ds.req_wg[0];
      fn->local_hint[1] = ds.req_wg[1];
      fn->local_hint[2] = ds.req_wg[2];
      if (is_punct(cur(p), '{')) {
        Stmt *body = parse_block_stmt(p);
        if (!body) break;
        fn->body = body;
      } else {
        if (!expect(p, ";")) break;
        fn->body = 0;
      }
      if (p->failed) break;
      if (p->funcs_tail) p->funcs_tail->next = fn;
      else p->funcs_head = fn;
      p->funcs_tail = fn;
      continue;
    }
    p->pos = save;
    parse_error(p, "program-scope variables are not supported; pass arrays as kernel arguments");
    break;
  }
  return !p->failed;
}

int clc_parse(Arena *ast_arena, ClcProgram *prog, const char *source, size_t length, const char *options, ProgramAst *ast) {
  Parser p;
  for (size_t i = 0; i < sizeof p; ++i) ((unsigned char *)&p)[i] = 0;
  p.prog = prog;
  p.a = ast_arena;
  p.void_t = clc_type_base(ast_arena, B_VOID, 1);
  p.bool_t = clc_type_base(ast_arena, B_BOOL, 1);
  p.char_t = clc_type_base(ast_arena, B_CHAR, 1);
  p.uchar_t = clc_type_base(ast_arena, B_UCHAR, 1);
  p.short_t = clc_type_base(ast_arena, B_SHORT, 1);
  p.ushort_t = clc_type_base(ast_arena, B_USHORT, 1);
  p.int_t = clc_type_base(ast_arena, B_INT, 1);
  p.uint_t = clc_type_base(ast_arena, B_UINT, 1);
  p.float_t = clc_type_base(ast_arena, B_FLOAT, 1);
  p.double_t = clc_type_base(ast_arena, B_DOUBLE, 1);
  p.half_t = clc_type_base(ast_arena, B_HALF, 1);
  p.long_t = clc_type_base(ast_arena, B_LONG, 1);
  p.ulong_t = clc_type_base(ast_arena, B_ULONG, 1);
  ast->void_t = p.void_t;
  ast->bool_t = p.bool_t;
  ast->char_t = p.char_t;
  ast->uchar_t = p.uchar_t;
  ast->short_t = p.short_t;
  ast->ushort_t = p.ushort_t;
  ast->int_t = p.int_t;
  ast->uint_t = p.uint_t;
  ast->float_t = p.float_t;
  ast->double_t = p.double_t;
  ast->half_t = p.half_t;
  ast->long_t = p.long_t;
  ast->ulong_t = p.ulong_t;
  scope_push(&p);
  add_typedef(&p, "image1d_t", 9, type_image(p.a, 1, 0));
  add_typedef(&p, "image2d_t", 9, type_image(p.a, 2, 0));
  add_typedef(&p, "image3d_t", 9, type_image(p.a, 3, 0));
  add_typedef(&p, "image1d_array_t", 15, type_image(p.a, 1, 1));
  add_typedef(&p, "image2d_array_t", 15, type_image(p.a, 2, 1));
  add_typedef(&p, "sampler_t", 9, type_sampler(p.a));
  Buf pre = {0};
  if (!preprocess(&p, source ? source : "", source ? length : 0, options, &pre)) {
    buf_free(prog, &pre);
    return 0;
  }
  if (!tokenize(&p, pre.data ? pre.data : "", pre.len)) {
    buf_free(prog, &pre);
    return 0;
  }
  int ok = parse_top_level(&p);
  buf_free(prog, &pre);
  ast->functions = p.funcs_head;
  scope_pop(&p);
  return ok;
}

/* ---- public entry points ------------------------------------------------------------------------------------------------- */
int clc_compile(const ClcAllocator *alloc, const char *source, size_t length, const char *options, ClcProgram **out) {
  *out = 0;
  if (!alloc || !alloc->alloc || !alloc->free) return -1;
  ClcProgram *prog = (ClcProgram *)alloc->alloc(alloc->user, sizeof(ClcProgram));
  if (!prog) return -1;
  for (size_t i = 0; i < sizeof *prog; ++i) ((unsigned char *)prog)[i] = 0;
  prog->alloc = *alloc;
  Arena ast_arena;
  ast_arena.alloc = *alloc;
  ast_arena.blocks = 0;
  ProgramAst pa;
  for (size_t i = 0; i < sizeof pa; ++i) ((unsigned char *)&pa)[i] = 0;
  int ok = clc_parse(&ast_arena, prog, source, length, options, &pa);
  if (ok) ok = clc_emit_all(&ast_arena, prog, &pa);
  arena_free(&ast_arena);
  if (!ok && !prog->log) clc_logf(prog, "error: compilation failed\n");
  *out = prog;
  return ok && !prog->failed ? 0 : -1;
}

void clc_free(ClcProgram *program) {
  if (!program) return;
  Arena a;
  a.alloc = program->alloc;
  a.blocks = program->blocks;
  arena_free(&a);
  if (program->kernels) program->alloc.free(program->alloc.user, program->kernels);
  if (program->words) program->alloc.free(program->alloc.user, program->words);
  if (program->log) program->alloc.free(program->alloc.user, program->log);
  program->alloc.free(program->alloc.user, program);
}
