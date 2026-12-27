/*
** Sora AST - Standalone Abstract Syntax Tree & Arena Allocator
** Zero dependency on VM or GC.
*/

#ifndef SORA_AST_H
#define SORA_AST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Source location & span */
typedef struct SoraLoc {
  int line;
  int column;
} SoraLoc;

typedef struct SoraSpan {
  SoraLoc start;
  SoraLoc end;
} SoraSpan;

/* Immutable string slice (arena-backed or source-backed) */
typedef struct SoraStr {
  const char *data;
  size_t len;
} SoraStr;

/* Bump-pointer arena allocator for AST nodes */
typedef struct SoraArenaBlock {
  struct SoraArenaBlock *next;
  size_t used;
  size_t capacity;
  unsigned char data[1];
} SoraArenaBlock;

typedef struct SoraArena {
  SoraArenaBlock *head;
} SoraArena;

void sora_arena_init(SoraArena *arena);
void *sora_arena_alloc(SoraArena *arena, size_t size);
SoraStr sora_arena_copy_str(SoraArena *arena, const char *s, size_t len);
void sora_arena_free(SoraArena *arena);

/* Forward declarations */
typedef struct SoraAstType SoraAstType;
typedef struct SoraAstExpr SoraAstExpr;
typedef struct SoraAstStmt SoraAstStmt;
typedef struct SoraAstBlock SoraAstBlock;

/* Go-style gradual type annotation AST nodes */
typedef enum SoraAstTypeKind {
  SORA_TYPE_NAMED,     /* f64, i32, string, bool, any, void, table, EnumName */
  SORA_TYPE_NIL,       /* nil */
  SORA_TYPE_ARRAY,     /* []T */
  SORA_TYPE_OPTIONAL,  /* T? */
  SORA_TYPE_FUNC       /* function(T1, T2) R */
} SoraAstTypeKind;

struct SoraAstType {
  SoraAstTypeKind kind;
  SoraSpan span;
  union {
    SoraStr name;               /* SORA_TYPE_NAMED */
    SoraAstType *elem;          /* SORA_TYPE_ARRAY, SORA_TYPE_OPTIONAL */
    struct {
      SoraAstType **param_types;
      size_t param_count;
      bool is_vararg;
      SoraAstType *return_type; /* NULL if omitted */
    } func;                     /* SORA_TYPE_FUNC */
  } as;
};

typedef enum SoraUnaryOp {
  SORA_UNOP_NEG,  /* - */
  SORA_UNOP_NOT,  /* not */
  SORA_UNOP_LEN,  /* # */
  SORA_UNOP_BNOT  /* ~ */
} SoraUnaryOp;

typedef enum SoraBinaryOp {
  SORA_BINOP_ADD,
  SORA_BINOP_SUB,
  SORA_BINOP_MUL,
  SORA_BINOP_DIV,
  SORA_BINOP_MOD,
  SORA_BINOP_POW,     /* ** */
  SORA_BINOP_BAND,    /* & */
  SORA_BINOP_BOR,     /* | */
  SORA_BINOP_BXOR,    /* ^ */
  SORA_BINOP_SHL,     /* << */
  SORA_BINOP_SHR,     /* >> */
  SORA_BINOP_CONCAT,  /* .. */
  SORA_BINOP_EQ,      /* == */
  SORA_BINOP_NE,      /* != */
  SORA_BINOP_LT,      /* < */
  SORA_BINOP_LE,      /* <= */
  SORA_BINOP_GT,      /* > */
  SORA_BINOP_GE,      /* >= */
  SORA_BINOP_AND,
  SORA_BINOP_OR
} SoraBinaryOp;

typedef enum SoraTableFieldKind {
  SORA_FIELD_LIST,   /* expr */
  SORA_FIELD_NAME,   /* name = expr */
  SORA_FIELD_INDEX   /* [key] = expr */
} SoraTableFieldKind;

typedef struct SoraAstTableField {
  SoraTableFieldKind kind;
  SoraStr name;        /* for SORA_FIELD_NAME */
  SoraAstExpr *key;    /* for SORA_FIELD_INDEX */
  SoraAstExpr *value;
  SoraSpan span;
} SoraAstTableField;

typedef struct SoraAstFuncBody {
  SoraStr *params;
  SoraAstType **param_types;  /* parallel to params; NULL entries if omitted */
  size_t param_count;
  bool is_vararg;
  SoraAstType *return_type;   /* NULL if omitted */
  SoraAstBlock *body;
} SoraAstFuncBody;

typedef struct SoraAstMatchExprArm {
  bool is_wildcard;        /* true for `_ => expr` */
  SoraAstExpr **patterns;  /* NULL if wildcard */
  size_t pattern_count;
  SoraAstExpr *value;
  SoraSpan span;
} SoraAstMatchExprArm;

typedef enum SoraAstExprKind {
  SORA_EXPR_NIL,
  SORA_EXPR_BOOL,
  SORA_EXPR_NUMBER,
  SORA_EXPR_STRING,
  SORA_EXPR_VARARG,
  SORA_EXPR_IDENT,
  SORA_EXPR_UNARY,
  SORA_EXPR_BINARY,
  SORA_EXPR_TABLE,
  SORA_EXPR_FIELD,
  SORA_EXPR_INDEX,
  SORA_EXPR_CALL,
  SORA_EXPR_METHOD_CALL,
  SORA_EXPR_FUNCTION,
  SORA_EXPR_MATCH
} SoraAstExprKind;

struct SoraAstExpr {
  SoraAstExprKind kind;
  SoraSpan span;
  bool number_is_int;  /* for SORA_EXPR_NUMBER: true if integer literal */
  union {
    bool bool_val;
    double number_val;
    SoraStr str_val;
    SoraStr ident;
    struct {
      SoraUnaryOp op;
      SoraAstExpr *operand;
    } unary;
    struct {
      SoraBinaryOp op;
      SoraAstExpr *left;
      SoraAstExpr *right;
    } binary;
    struct {
      SoraAstTableField *fields;
      size_t count;
    } table;
    struct {
      SoraAstExpr *object;
      SoraStr field;
    } field_access;
    struct {
      SoraAstExpr *object;
      SoraAstExpr *index;
    } index_access;
    struct {
      SoraAstExpr *callee;
      SoraAstExpr **args;
      size_t arg_count;
    } call;
    struct {
      SoraAstExpr *object;
      SoraStr method;
      SoraAstExpr **args;
      size_t arg_count;
    } method_call;
    SoraAstFuncBody func;
    struct {
      SoraAstExpr *subject;
      SoraAstMatchExprArm *arms;
      size_t arm_count;
    } match_expr;
  } as;
};

typedef struct SoraAstIfBranch {
  SoraAstExpr *cond;
  SoraAstBlock *body;
  SoraSpan span;
} SoraAstIfBranch;

typedef struct SoraAstEnumItem {
  SoraStr name;
  SoraAstExpr *value;  /* NULL if auto-assigned */
  SoraSpan span;
} SoraAstEnumItem;

typedef struct SoraAstMatchArm {
  bool is_wildcard;        /* true for `_ => { ... }` */
  SoraAstExpr **patterns;  /* NULL if wildcard */
  size_t pattern_count;
  SoraAstBlock *body;
  SoraSpan span;
} SoraAstMatchArm;

typedef enum SoraCompoundOp {
  SORA_COMP_ADD,     /* += */
  SORA_COMP_SUB,     /* -= */
  SORA_COMP_MUL,     /* *= */
  SORA_COMP_DIV,     /* /= */
  SORA_COMP_MOD,     /* %= */
  SORA_COMP_POW,     /* **= */
  SORA_COMP_BAND,    /* &= */
  SORA_COMP_BOR,     /* |= */
  SORA_COMP_BXOR,    /* ^= */
  SORA_COMP_SHL,     /* <<= */
  SORA_COMP_SHR,     /* >>= */
  SORA_COMP_CONCAT   /* ..= */
} SoraCompoundOp;

typedef enum SoraAstStmtKind {
  SORA_STMT_BLOCK,
  SORA_STMT_IF,
  SORA_STMT_WHILE,
  SORA_STMT_FOR_NUM,
  SORA_STMT_FOR_IN,
  SORA_STMT_VAR_DECL,
  SORA_STMT_FUNC_DECL,
  SORA_STMT_ENUM,
  SORA_STMT_MATCH,
  SORA_STMT_ASSIGN,
  SORA_STMT_COMPOUND_ASSIGN,
  SORA_STMT_CALL,
  SORA_STMT_RETURN,
  SORA_STMT_BREAK,
  SORA_STMT_CONTINUE
} SoraAstStmtKind;

struct SoraAstStmt {
  SoraAstStmtKind kind;
  SoraSpan span;
  union {
    SoraAstBlock *block;
    struct {
      SoraAstIfBranch *branches;
      size_t branch_count;
      SoraAstBlock *else_body;  /* NULL if no else */
    } if_stmt;
    struct {
      SoraAstExpr *cond;
      SoraAstBlock *body;
    } while_stmt;
    struct {
      SoraStr var;
      SoraAstExpr *start;
      SoraAstExpr *limit;
      SoraAstExpr *step;  /* NULL if omitted */
      SoraAstBlock *body;
    } for_num;
    struct {
      SoraStr *vars;
      size_t var_count;
      SoraAstExpr **iters;
      size_t iter_count;
      SoraAstBlock *body;
    } for_in;
    struct {
      bool is_const;
      bool is_public;
      SoraStr *names;
      SoraAstType **types;  /* parallel to names; NULL entries if omitted */
      size_t name_count;
      SoraAstExpr **values;
      size_t value_count;
    } var_decl;
    struct {
      bool is_local;
      bool is_const;
      bool is_public;
      bool is_method;
      SoraStr *name_parts;  /* e.g. ["Counter", "add"] */
      size_t name_count;
      SoraAstFuncBody func;
    } func_decl;
    struct {
      bool is_public;
      SoraStr name;
      SoraAstEnumItem *items;
      size_t item_count;
    } enum_decl;
    struct {
      SoraAstExpr *subject;
      SoraAstMatchArm *arms;
      size_t arm_count;
    } match_stmt;
    struct {
      SoraAstExpr **targets;
      size_t target_count;
      SoraAstExpr **values;
      size_t value_count;
    } assign;
    struct {
      SoraCompoundOp op;
      SoraAstExpr *target;
      SoraAstExpr *value;
    } compound_assign;
    struct {
      SoraAstExpr *expr;  /* SORA_EXPR_CALL or SORA_EXPR_METHOD_CALL */
    } call_stmt;
    struct {
      SoraAstExpr **values;
      size_t value_count;
    } ret;
  } as;
};

struct SoraAstBlock {
  SoraAstStmt **stmts;
  size_t count;
  SoraSpan span;
};

typedef struct SoraAstProgram {
  SoraStr source_name;
  SoraAstBlock *body;
  SoraArena arena;
} SoraAstProgram;

/* Pretty-print AST tree and type annotations to output stream */
void sora_ast_type_dump(const SoraAstType *type, FILE *out);
void sora_ast_dump(const SoraAstProgram *program, FILE *out);
void sora_ast_program_free(SoraAstProgram *program);

const char *sora_unop_name(SoraUnaryOp op);
const char *sora_binop_name(SoraBinaryOp op);
const char *sora_compound_op_name(SoraCompoundOp op);

#endif /* SORA_AST_H */
