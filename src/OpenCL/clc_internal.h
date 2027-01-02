/*
 * TheoryCraftOS - internal declarations shared by the OpenCL C compiler's parser (clc.c)
 * and SPIR-V emitter (clc_emit.c).
 */
#ifndef TCOS_CLC_INTERNAL_H
#define TCOS_CLC_INTERNAL_H

#include "clc.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
  B_VOID = CLC_BASE_VOID,
  B_BOOL = CLC_BASE_BOOL,
  B_CHAR = CLC_BASE_CHAR,
  B_UCHAR = CLC_BASE_UCHAR,
  B_SHORT = CLC_BASE_SHORT,
  B_USHORT = CLC_BASE_USHORT,
  B_INT = CLC_BASE_INT,
  B_UINT = CLC_BASE_UINT,
  B_LONG = CLC_BASE_LONG,
  B_ULONG = CLC_BASE_ULONG,
  B_FLOAT = CLC_BASE_FLOAT,
  B_DOUBLE = CLC_BASE_DOUBLE,
  B_HALF = CLC_BASE_HALF
};

enum { SP_PRIVATE = 0, SP_LOCAL = 1, SP_GLOBAL = 2, SP_CONST = 3 };

enum { TK_BASE = 1, TK_PTR, TK_ARRAY, TK_STRUCT, TK_IMAGE, TK_SAMPLER };

typedef struct Type Type;
typedef struct Field Field;

struct Field {
  char *name;
  Type *type;
  uint32_t offset;
  uint32_t size;
};

struct Type {
  int kind;
  int base;            /* TK_BASE: B_* */
  int vec;             /* TK_BASE: vector width */
  int is_const;
  uint32_t size, align;
  Type *elem;          /* TK_PTR: pointee; TK_ARRAY: element type */
  int space;           /* TK_PTR: SP_* */
  uint32_t array_len;  /* TK_ARRAY */
  Field *fields;
  int field_count;
  int image_dim;       /* TK_IMAGE: 1, 2 or 3 */
  int image_array;     /* TK_IMAGE: 1 for image arrays */
  char *tag;
};

/* ---- AST -------------------------------------------------------------------------------------------------------------- */
typedef struct Expr Expr;
typedef struct Stmt Stmt;

enum {
  EX_NUM = 1, EX_IDENT, EX_UNARY, EX_BINARY, EX_ASSIGN, EX_COND, EX_CALL, EX_CAST,
  EX_INDEX, EX_MEMBER, EX_SIZEOF_TYPE, EX_SIZEOF_EXPR, EX_POST, EX_INIT_LIST
};
enum {
  OP_NEG = 1, OP_POS, OP_NOT, OP_BITNOT, OP_ADDR, OP_DEREF, OP_PREINC, OP_PREDEC,
  OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_SHL, OP_SHR, OP_LT, OP_GT, OP_LE, OP_GE,
  OP_EQ, OP_NE, OP_BAND, OP_BOR, OP_BXOR, OP_LAND, OP_LOR, OP_COMMA
};

typedef struct InitItem {
  Expr *value;
  int count;
} InitItem;

struct Expr {
  int kind;
  int line;
  Type *type;
  union {
    struct { int64_t i; double f; int is_float; int is_unsigned; int is_long; } num;
    struct { char *name; } ident;
    struct { int op; Expr *a; Expr *b; } unary;
    struct { int op; Expr *a; Expr *b; } binary;
    struct { int op; Expr *a; Expr *b; } assign;
    struct { Expr *cond, *then_e, *else_e; } cond;
    struct { char *name; Expr **args; int nargs; Expr *callee; } call;
    struct { Type *type; Expr *e; } cast;
    struct { Expr *base, *index; } index;
    struct { Expr *base; char *name; int arrow; } member;
    struct { Type *type; Expr *e; } sizeof_e;
    struct { Expr **items; InitItem *meta; int count; } init;
  } u;
};

enum {
  ST_BLOCK = 1, ST_DECL, ST_EXPR, ST_IF, ST_FOR, ST_WHILE, ST_DO, ST_SWITCH, ST_CASE,
  ST_DEFAULT, ST_BREAK, ST_CONTINUE, ST_RETURN, ST_EMPTY
};

typedef struct VarDecl {
  char *name;
  Type *type;
  Expr *init;
  int space;
  int line;
} VarDecl;

struct Stmt {
  int kind;
  int line;
  union {
    struct { Stmt **items; int count; } block;
    struct { VarDecl **vars; int count; } decl;
    Expr *expr;
    struct { Expr *cond; Stmt *then_s, *else_s; } ifs;
    struct { Stmt *init_stmt; Expr *cond; Expr *step; Stmt *body; } fors;
    struct { Expr *cond; Stmt *body; } loop;
    struct { Expr *expr; Stmt *body; } sw;
    struct { Expr *value; } jump;
  } u;
};

typedef struct Param {
  char *name;
  Type *type;
  int space;
  int line;
} Param;

typedef struct Function {
  char *name;
  Type *ret;
  Param *params;
  int param_count;
  int is_kernel;
  Stmt *body;
  uint32_t local_hint[3];
  int line;
  struct Function *next;
} Function;

typedef struct ProgramAst {
  Function *functions;
  Type *void_t, *bool_t, *char_t, *uchar_t, *short_t, *ushort_t;
  Type *int_t, *uint_t, *float_t, *double_t, *half_t, *long_t, *ulong_t;
} ProgramAst;

typedef struct Arena {
  ClcAllocator alloc;
  void *blocks;
} Arena;

void *clc_arena_alloc(Arena *a, size_t bytes);
char *clc_strdup_n(Arena *a, const char *s, size_t n);
char *clc_strdup(Arena *a, const char *s);
void clc_logf(ClcProgram *p, const char *fmt, ...);
void arena_free(Arena *a);

Type *clc_type_base(Arena *a, int base, int vec);
uint32_t clc_type_size(Type *t);
uint32_t clc_type_align(Type *t);

int clc_parse(Arena *ast_arena, ClcProgram *prog, const char *source, size_t length, const char *options, ProgramAst *ast);
int clc_emit_all(Arena *ast_arena, ClcProgram *prog, ProgramAst *ast);

int clc_base_of_name(const char *s, size_t n, int *vec);
const char *clc_base_name(int base);
int clc_base_size(int base, int *is_signed);

#ifdef __cplusplus
}
#endif
#endif
