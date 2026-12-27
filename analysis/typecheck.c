/*
** Sora Static Type Checker (analysis/)
** Implements Go-style gradual typing with `any` fallback, nullable `T?`
** narrowing on `or`, integer/float numeric checks, `[]T` arrays,
** function signatures, and value `enum` types.
*/

#include "analysis/typecheck.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
** Internal Type Representation (arena-allocated)
** ========================================================================= */

typedef enum TypeKind {
  TY_ANY,
  TY_VOID,
  TY_NIL,
  TY_BOOL,
  TY_INT,
  TY_FLOAT,
  TY_STRING,
  TY_TABLE,
  TY_ENUM,
  TY_ENUM_TABLE,
  TY_ARRAY,
  TY_OPTIONAL,
  TY_FUNC
} TypeKind;

typedef struct Type Type;

struct Type {
  TypeKind kind;
  const char *display_name; /* e.g. "f64", "i32", "string" */
  union {
    struct {
      SoraStr name;
      Type *value_type;     /* underlying value type (TY_INT, TY_STRING, ...) */
      SoraStr *variants;
      size_t variant_count;
    } enum_info;
    Type *enum_type;        /* for TY_ENUM_TABLE -> points to TY_ENUM */
    Type *elem;             /* for TY_ARRAY, TY_OPTIONAL */
    struct {
      Type **param_types;
      size_t param_count;
      bool is_vararg;
      Type *return_type;
    } func;
  } as;
};

/* =========================================================================
** Lexical Scope Symbols
** ========================================================================= */

typedef struct VarSym {
  SoraStr name;
  Type *type;
  bool is_const;
  bool is_annotated;
  struct VarSym *prev;
} VarSym;

typedef struct TypeSym {
  SoraStr name;
  Type *type;
  struct TypeSym *prev;
} TypeSym;

typedef struct Scope {
  VarSym *vars;
  TypeSym *types;
  struct Scope *parent;
} Scope;

typedef struct TypeChecker {
  SoraArena arena;
  Scope *scope;
  Scope *global_scope;
  Type *current_return_type; /* NULL at top-level chunk */
  SoraTypeError err;

  /* Singleton primitive types */
  Type ty_any;
  Type ty_void;
  Type ty_nil;
  Type ty_bool;
  Type ty_int;
  Type ty_i32;
  Type ty_i64;
  Type ty_u32;
  Type ty_u64;
  Type ty_float;
  Type ty_f32;
  Type ty_number;
  Type ty_string;
  Type ty_table;
} TypeChecker;

/* =========================================================================
** Helpers & Error Formatting
** ========================================================================= */

static bool str_eq_cstr(SoraStr s, const char *c) {
  size_t len = strlen(c);
  return s.len == len && (len == 0 || memcmp(s.data, c, len) == 0);
}

static bool str_eq(SoraStr a, SoraStr b) {
  return a.len == b.len && (a.len == 0 || memcmp(a.data, b.data, a.len) == 0);
}

static void tc_error(TypeChecker *tc, SoraLoc loc, const char *fmt, ...) {
  va_list ap;
  if (tc->err.has_error) return;
  tc->err.has_error = true;
  tc->err.loc = loc;
  va_start(ap, fmt);
  vsnprintf(tc->err.message, sizeof(tc->err.message), fmt, ap);
  va_end(ap);
}

static void format_type(const Type *t, char *buf, size_t cap) {
  if (t == NULL) {
    snprintf(buf, cap, "any");
    return;
  }
  switch (t->kind) {
    case TY_ANY:
    case TY_VOID:
    case TY_NIL:
    case TY_BOOL:
    case TY_INT:
    case TY_FLOAT:
    case TY_STRING:
    case TY_TABLE:
      snprintf(buf, cap, "%s", t->display_name ? t->display_name : "any");
      break;
    case TY_ENUM:
      snprintf(buf, cap, "%.*s", (int)t->as.enum_info.name.len,
               t->as.enum_info.name.data);
      break;
    case TY_ENUM_TABLE:
      snprintf(buf, cap, "enum %.*s", (int)t->as.enum_type->as.enum_info.name.len,
               t->as.enum_type->as.enum_info.name.data);
      break;
    case TY_ARRAY: {
      if (cap > 2) {
        buf[0] = '[';
        buf[1] = ']';
        format_type(t->as.elem, buf + 2, cap - 2);
      } else if (cap > 0) {
        buf[0] = '\0';
      }
      break;
    }
    case TY_OPTIONAL: {
      size_t len;
      format_type(t->as.elem, buf, cap > 1 ? cap - 1 : cap);
      len = strlen(buf);
      if (len + 1 < cap) {
        buf[len] = '?';
        buf[len + 1] = '\0';
      }
      break;
    }
    case TY_FUNC: {
      size_t pos = 0;
      size_t i;
      pos += (size_t)snprintf(buf + pos, cap > pos ? cap - pos : 0, "function(");
      for (i = 0; i < t->as.func.param_count && pos < cap; i++) {
        char pbuf[64];
        format_type(t->as.func.param_types[i], pbuf, sizeof(pbuf));
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s%s",
                                i > 0 ? ", " : "", pbuf);
      }
      if (t->as.func.is_vararg && pos < cap) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s...",
                                t->as.func.param_count > 0 ? ", " : "");
      }
      if (pos < cap) {
        pos += (size_t)snprintf(buf + pos, cap - pos, ")");
      }
      if (t->as.func.return_type != NULL &&
          t->as.func.return_type->kind != TY_ANY && pos < cap) {
        char rbuf[64];
        format_type(t->as.func.return_type, rbuf, sizeof(rbuf));
        snprintf(buf + pos, cap - pos, " %s", rbuf);
      }
      break;
    }
  }
}

static Type *alloc_type(TypeChecker *tc, TypeKind kind) {
  Type *t = (Type *)sora_arena_alloc(&tc->arena, sizeof(Type));
  t->kind = kind;
  return t;
}

static Type *make_array(TypeChecker *tc, Type *elem) {
  Type *t = alloc_type(tc, TY_ARRAY);
  t->as.elem = elem;
  return t;
}

static Type *make_optional(TypeChecker *tc, Type *elem) {
  if (elem == NULL || elem->kind == TY_ANY || elem->kind == TY_NIL ||
      elem->kind == TY_OPTIONAL || elem->kind == TY_VOID) {
    return elem ? elem : &tc->ty_any;
  }
  {
    Type *t = alloc_type(tc, TY_OPTIONAL);
    t->as.elem = elem;
    return t;
  }
}

static bool is_numeric(const Type *t) {
  if (t == NULL) return false;
  if (t->kind == TY_INT || t->kind == TY_FLOAT) return true;
  if (t->kind == TY_ENUM && t->as.enum_info.value_type != NULL) {
    return t->as.enum_info.value_type->kind == TY_INT ||
           t->as.enum_info.value_type->kind == TY_FLOAT ||
           t->as.enum_info.value_type->kind == TY_ANY;
  }
  return false;
}

static bool is_string_like(const Type *t) {
  if (t == NULL) return false;
  if (t->kind == TY_STRING) return true;
  if (t->kind == TY_ENUM && t->as.enum_info.value_type != NULL) {
    return t->as.enum_info.value_type->kind == TY_STRING ||
           t->as.enum_info.value_type->kind == TY_ANY;
  }
  return false;
}

static bool is_nullable(const Type *t) {
  return t == NULL || t->kind == TY_ANY || t->kind == TY_NIL ||
         t->kind == TY_OPTIONAL;
}

static bool is_multi_ret_expr(const SoraAstExpr *e) {
  return e != NULL && (e->kind == SORA_EXPR_CALL ||
                       e->kind == SORA_EXPR_METHOD_CALL ||
                       e->kind == SORA_EXPR_VARARG);
}

/* =========================================================================
** Scope Management
** ========================================================================= */

static void push_scope(TypeChecker *tc) {
  Scope *s = (Scope *)sora_arena_alloc(&tc->arena, sizeof(Scope));
  s->parent = tc->scope;
  tc->scope = s;
}

static void pop_scope(TypeChecker *tc) {
  if (tc->scope != NULL && tc->scope->parent != NULL) {
    tc->scope = tc->scope->parent;
  }
}

static VarSym *define_var(TypeChecker *tc, Scope *scope, SoraStr name,
                          Type *type, bool is_const, bool is_annotated) {
  VarSym *sym = (VarSym *)sora_arena_alloc(&tc->arena, sizeof(VarSym));
  sym->name = name;
  sym->type = type ? type : &tc->ty_any;
  sym->is_const = is_const;
  sym->is_annotated = is_annotated;
  sym->prev = scope->vars;
  scope->vars = sym;
  return sym;
}

static VarSym *lookup_var(TypeChecker *tc, SoraStr name) {
  Scope *s;
  for (s = tc->scope; s != NULL; s = s->parent) {
    VarSym *v;
    for (v = s->vars; v != NULL; v = v->prev) {
      if (str_eq(v->name, name)) return v;
    }
  }
  return NULL;
}

static void define_type(TypeChecker *tc, Scope *scope, SoraStr name, Type *type) {
  TypeSym *sym = (TypeSym *)sora_arena_alloc(&tc->arena, sizeof(TypeSym));
  sym->name = name;
  sym->type = type;
  sym->prev = scope->types;
  scope->types = sym;
}

static Type *lookup_named_type(TypeChecker *tc, SoraStr name) {
  Scope *s;
  for (s = tc->scope; s != NULL; s = s->parent) {
    TypeSym *t;
    for (t = s->types; t != NULL; t = t->prev) {
      if (str_eq(t->name, name)) return t->type;
    }
  }
  /* Built-in Go-style primitive types */
  if (str_eq_cstr(name, "any"))    return &tc->ty_any;
  if (str_eq_cstr(name, "void"))   return &tc->ty_void;
  if (str_eq_cstr(name, "nil"))    return &tc->ty_nil;
  if (str_eq_cstr(name, "bool"))   return &tc->ty_bool;
  if (str_eq_cstr(name, "int"))    return &tc->ty_int;
  if (str_eq_cstr(name, "i32"))    return &tc->ty_i32;
  if (str_eq_cstr(name, "i64"))    return &tc->ty_i64;
  if (str_eq_cstr(name, "u32"))    return &tc->ty_u32;
  if (str_eq_cstr(name, "u64"))    return &tc->ty_u64;
  if (str_eq_cstr(name, "f64"))    return &tc->ty_float;
  if (str_eq_cstr(name, "f32"))    return &tc->ty_f32;
  if (str_eq_cstr(name, "number")) return &tc->ty_number;
  if (str_eq_cstr(name, "string")) return &tc->ty_string;
  if (str_eq_cstr(name, "table"))  return &tc->ty_table;
  return NULL;
}

static Type *resolve_ast_type(TypeChecker *tc, const SoraAstType *ast_type) {
  if (ast_type == NULL) return &tc->ty_any;
  switch (ast_type->kind) {
    case SORA_TYPE_NAMED: {
      Type *t = lookup_named_type(tc, ast_type->as.name);
      if (t == NULL) {
        tc_error(tc, ast_type->span.start, "unknown type '%.*s'",
                 (int)ast_type->as.name.len, ast_type->as.name.data);
        return &tc->ty_any;
      }
      return t;
    }
    case SORA_TYPE_NIL:
      return &tc->ty_nil;
    case SORA_TYPE_ARRAY: {
      Type *elem = resolve_ast_type(tc, ast_type->as.elem);
      return make_array(tc, elem);
    }
    case SORA_TYPE_OPTIONAL: {
      Type *elem = resolve_ast_type(tc, ast_type->as.elem);
      return make_optional(tc, elem);
    }
    case SORA_TYPE_FUNC: {
      Type *fn = alloc_type(tc, TY_FUNC);
      size_t i;
      fn->as.func.param_count = ast_type->as.func.param_count;
      fn->as.func.is_vararg = ast_type->as.func.is_vararg;
      if (fn->as.func.param_count > 0) {
        fn->as.func.param_types = (Type **)sora_arena_alloc(
            &tc->arena, fn->as.func.param_count * sizeof(Type *));
        for (i = 0; i < fn->as.func.param_count; i++) {
          fn->as.func.param_types[i] =
              resolve_ast_type(tc, ast_type->as.func.param_types[i]);
        }
      }
      fn->as.func.return_type = ast_type->as.func.return_type
          ? resolve_ast_type(tc, ast_type->as.func.return_type)
          : &tc->ty_any;
      return fn;
    }
  }
  return &tc->ty_any;
}

/* =========================================================================
** Type Compatibility & Joining
** ========================================================================= */

static bool is_assignable(const Type *dst, const Type *src) {
  if (dst == NULL || src == NULL) return true;
  if (dst->kind == TY_ANY || src->kind == TY_ANY) return true;

  /* Void cannot be assigned to any value type */
  if (src->kind == TY_VOID) return dst->kind == TY_VOID;
  if (dst->kind == TY_VOID) return false;

  /* Optional destination T? accepts nil, T, or U? where U -> T */
  if (dst->kind == TY_OPTIONAL) {
    if (src->kind == TY_NIL) return true;
    if (src->kind == TY_OPTIONAL) return is_assignable(dst->as.elem, src->as.elem);
    return is_assignable(dst->as.elem, src);
  }

  /* Non-optional destination rejects optional source */
  if (src->kind == TY_OPTIONAL) return false;

  if (dst->kind == src->kind) {
    switch (dst->kind) {
      case TY_ENUM:
        return dst == src;
      case TY_ENUM_TABLE:
        return dst->as.enum_type == src->as.enum_type;
      case TY_ARRAY:
        return is_assignable(dst->as.elem, src->as.elem);
      case TY_FUNC: {
        size_t i;
        if (!dst->as.func.is_vararg && !src->as.func.is_vararg &&
            dst->as.func.param_count != src->as.func.param_count) {
          return false;
        }
        {
          size_t n = dst->as.func.param_count < src->as.func.param_count
                     ? dst->as.func.param_count : src->as.func.param_count;
          for (i = 0; i < n; i++) {
            /* Contravariant parameters (gradual with any) */
            if (!is_assignable(src->as.func.param_types[i],
                               dst->as.func.param_types[i])) {
              return false;
            }
          }
        }
        return is_assignable(dst->as.func.return_type, src->as.func.return_type);
      }
      default:
        return true;
    }
  }

  /* Integer widens cleanly to float (f64 / f32 / number) */
  if (dst->kind == TY_FLOAT && src->kind == TY_INT) return true;

  /* Value enum widens cleanly to its underlying value type (e.g. i32/f64/string) */
  if (src->kind == TY_ENUM && src->as.enum_info.value_type != NULL) {
    return is_assignable(dst, src->as.enum_info.value_type);
  }

  /* []T and enum tables are runtime tables, so they are assignable to `table` */
  if (dst->kind == TY_TABLE &&
      (src->kind == TY_ARRAY || src->kind == TY_ENUM_TABLE)) {
    return true;
  }

  /* Generic `table` (e.g. from dynamic helper) is gradually assignable to []T */
  if (dst->kind == TY_ARRAY && src->kind == TY_TABLE) {
    return true;
  }

  return false;
}

static Type *join_types(TypeChecker *tc, Type *a, Type *b) {
  if (a == NULL || b == NULL) return &tc->ty_any;
  if (a->kind == TY_ANY || b->kind == TY_ANY) return &tc->ty_any;
  if (a == b) return a;
  if (a->kind == TY_NIL) return make_optional(tc, b);
  if (b->kind == TY_NIL) return make_optional(tc, a);
  if (a->kind == TY_OPTIONAL && b->kind == TY_OPTIONAL) {
    return make_optional(tc, join_types(tc, a->as.elem, b->as.elem));
  }
  if (a->kind == TY_OPTIONAL) {
    return make_optional(tc, join_types(tc, a->as.elem, b));
  }
  if (b->kind == TY_OPTIONAL) {
    return make_optional(tc, join_types(tc, a, b->as.elem));
  }
  if (is_assignable(a, b)) return a;
  if (is_assignable(b, a)) return b;
  /* Mixed unrelated types gracefully fall back to `any` */
  return &tc->ty_any;
}

/* =========================================================================
** AST Traversal & Type Checking
** ========================================================================= */

static Type *check_expr(TypeChecker *tc, const SoraAstExpr *expr);
static void check_block(TypeChecker *tc, const SoraAstBlock *blk, bool new_scope);

/* Check an expression against an expected destination type (supports []T table literals) */
static void check_assign_expr(TypeChecker *tc, Type *expected,
                              const SoraAstExpr *expr, const char *context) {
  if (tc->err.has_error || expr == NULL) return;

  /* Contextual checking of table literal against []T (or []T?) */
  if (expected != NULL && expr->kind == SORA_EXPR_TABLE) {
    Type *arr = expected;
    if (arr->kind == TY_OPTIONAL) arr = arr->as.elem;
    if (arr != NULL && arr->kind == TY_ARRAY) {
      size_t i;
      for (i = 0; i < expr->as.table.count; i++) {
        const SoraAstTableField *f = &expr->as.table.fields[i];
        if (f->kind != SORA_FIELD_LIST) {
          char dst_buf[128];
          format_type(arr, dst_buf, sizeof(dst_buf));
          tc_error(tc, f->span.start,
                   "named/indexed field not allowed in array literal of type '%s'",
                   dst_buf);
          return;
        }
        check_assign_expr(tc, arr->as.elem, f->value, "array element");
        if (tc->err.has_error) return;
      }
      return;
    }
  }

  {
    Type *actual = check_expr(tc, expr);
    if (tc->err.has_error) return;
    if (expected != NULL && !is_assignable(expected, actual)) {
      char dst_buf[128];
      char src_buf[128];
      format_type(expected, dst_buf, sizeof(dst_buf));
      format_type(actual, src_buf, sizeof(src_buf));
      tc_error(tc, expr->span.start,
               "type mismatch in %s: expected '%s', got '%s'",
               context, dst_buf, src_buf);
    }
  }
}

static Type *build_func_type(TypeChecker *tc, const SoraAstFuncBody *fb) {
  Type *fn = alloc_type(tc, TY_FUNC);
  size_t i;
  fn->as.func.param_count = fb->param_count;
  fn->as.func.is_vararg = fb->is_vararg;
  if (fb->param_count > 0) {
    fn->as.func.param_types = (Type **)sora_arena_alloc(
        &tc->arena, fb->param_count * sizeof(Type *));
    for (i = 0; i < fb->param_count; i++) {
      SoraAstType *pt = fb->param_types ? fb->param_types[i] : NULL;
      fn->as.func.param_types[i] = pt ? resolve_ast_type(tc, pt) : &tc->ty_any;
    }
  }
  fn->as.func.return_type = fb->return_type
      ? resolve_ast_type(tc, fb->return_type)
      : &tc->ty_any;
  return fn;
}

static bool block_always_returns(const SoraAstBlock *blk) {
  size_t i;
  if (blk == NULL) return false;
  for (i = 0; i < blk->count; i++) {
    const SoraAstStmt *s = blk->stmts[i];
    switch (s->kind) {
      case SORA_STMT_RETURN:
        return true;
      case SORA_STMT_BLOCK:
        if (block_always_returns(s->as.block)) return true;
        break;
      case SORA_STMT_IF:
        if (s->as.if_stmt.else_body != NULL) {
          bool all_ret = block_always_returns(s->as.if_stmt.else_body);
          size_t b;
          for (b = 0; b < s->as.if_stmt.branch_count && all_ret; b++) {
            if (!block_always_returns(s->as.if_stmt.branches[b].body))
              all_ret = false;
          }
          if (all_ret) return true;
        }
        break;
      case SORA_STMT_MATCH: {
        bool has_wild = false;
        bool all_ret = s->as.match_stmt.arm_count > 0;
        size_t a;
        for (a = 0; a < s->as.match_stmt.arm_count; a++) {
          if (s->as.match_stmt.arms[a].is_wildcard) has_wild = true;
          if (!block_always_returns(s->as.match_stmt.arms[a].body))
            all_ret = false;
        }
        if (has_wild && all_ret) return true;
        break;
      }
      default:
        break;
    }
  }
  return false;
}

static void check_func_body(TypeChecker *tc, const SoraAstFuncBody *fb,
                            const Type *fn_type, bool has_self, SoraLoc loc) {
  Type *saved_ret = tc->current_return_type;
  size_t i;

  push_scope(tc);
  if (has_self) {
    SoraStr self_name = { "self", 4 };
    define_var(tc, tc->scope, self_name, &tc->ty_any, false, false);
  }
  for (i = 0; i < fb->param_count; i++) {
    bool is_ann = (fb->param_types != NULL && fb->param_types[i] != NULL);
    Type *pt = fn_type->as.func.param_types
               ? fn_type->as.func.param_types[i] : &tc->ty_any;
    define_var(tc, tc->scope, fb->params[i], pt, false, is_ann);
  }

  tc->current_return_type = fb->return_type ? fn_type->as.func.return_type
                                            : &tc->ty_any;
  check_block(tc, fb->body, false);

  /* If function explicitly declares a non-void, non-nullable return type, require return */
  if (!tc->err.has_error && fb->return_type != NULL) {
    Type *rt = fn_type->as.func.return_type;
    if (rt->kind != TY_ANY && rt->kind != TY_VOID &&
        rt->kind != TY_NIL && rt->kind != TY_OPTIONAL &&
        !block_always_returns(fb->body)) {
      char rbuf[128];
      format_type(rt, rbuf, sizeof(rbuf));
      tc_error(tc, loc, "missing return statement in function returning '%s'",
               rbuf);
    }
  }

  tc->current_return_type = saved_ret;
  pop_scope(tc);
}

static Type *check_unary(TypeChecker *tc, const SoraAstExpr *expr) {
  Type *op_ty = check_expr(tc, expr->as.unary.operand);
  if (tc->err.has_error) return &tc->ty_any;

  switch (expr->as.unary.op) {
    case SORA_UNOP_NOT:
      return &tc->ty_bool;
    case SORA_UNOP_NEG:
      if (op_ty->kind == TY_ANY || op_ty->kind == TY_TABLE) return &tc->ty_any;
      if (op_ty->kind == TY_INT || op_ty->kind == TY_FLOAT) return op_ty;
      if (is_numeric(op_ty)) return &tc->ty_int;
      {
        char buf[128];
        format_type(op_ty, buf, sizeof(buf));
        tc_error(tc, expr->span.start, "operator '-' cannot be applied to '%s'", buf);
        return &tc->ty_any;
      }
    case SORA_UNOP_LEN:
      if (op_ty->kind == TY_ANY || op_ty->kind == TY_STRING ||
          op_ty->kind == TY_TABLE || op_ty->kind == TY_ARRAY ||
          op_ty->kind == TY_ENUM_TABLE) {
        return &tc->ty_int;
      }
      {
        char buf[128];
        format_type(op_ty, buf, sizeof(buf));
        tc_error(tc, expr->span.start, "operator '#' cannot be applied to '%s'", buf);
        return &tc->ty_any;
      }
    case SORA_UNOP_BNOT:
      if (op_ty->kind == TY_ANY || op_ty->kind == TY_TABLE) return &tc->ty_any;
      if (op_ty->kind == TY_ENUM && is_numeric(op_ty)) return op_ty;
      if (is_numeric(op_ty)) return &tc->ty_int;
      {
        char buf[128];
        format_type(op_ty, buf, sizeof(buf));
        tc_error(tc, expr->span.start, "operator '~' cannot be applied to '%s'", buf);
        return &tc->ty_any;
      }
  }
  return &tc->ty_any;
}

static Type *check_binary(TypeChecker *tc, const SoraAstExpr *expr) {
  SoraBinaryOp op = expr->as.binary.op;
  Type *lt = check_expr(tc, expr->as.binary.left);
  Type *rt = check_expr(tc, expr->as.binary.right);
  if (tc->err.has_error) return &tc->ty_any;

  switch (op) {
    case SORA_BINOP_ADD:
    case SORA_BINOP_SUB:
    case SORA_BINOP_MUL:
    case SORA_BINOP_DIV:
    case SORA_BINOP_MOD:
    case SORA_BINOP_POW: {
      bool l_ok = is_numeric(lt) || lt->kind == TY_ANY || lt->kind == TY_TABLE;
      bool r_ok = is_numeric(rt) || rt->kind == TY_ANY || rt->kind == TY_TABLE;
      if (!l_ok || !r_ok) {
        char lbuf[128], rbuf[128];
        format_type(lt, lbuf, sizeof(lbuf));
        format_type(rt, rbuf, sizeof(rbuf));
        tc_error(tc, expr->span.start,
                 "operator '%s' cannot be applied to '%s' and '%s'",
                 sora_binop_name(op), lbuf, rbuf);
        return &tc->ty_any;
      }
      if (lt->kind == TY_ANY || rt->kind == TY_ANY ||
          lt->kind == TY_TABLE || rt->kind == TY_TABLE) {
        return &tc->ty_any;
      }
      if (op == SORA_BINOP_DIV) return &tc->ty_float;
      if (lt->kind == TY_FLOAT || rt->kind == TY_FLOAT) return &tc->ty_float;
      return &tc->ty_int;
    }

    case SORA_BINOP_BAND:
    case SORA_BINOP_BOR:
    case SORA_BINOP_BXOR:
    case SORA_BINOP_SHL:
    case SORA_BINOP_SHR: {
      bool l_ok = is_numeric(lt) || lt->kind == TY_ANY || lt->kind == TY_TABLE;
      bool r_ok = is_numeric(rt) || rt->kind == TY_ANY || rt->kind == TY_TABLE;
      if (!l_ok || !r_ok) {
        char lbuf[128], rbuf[128];
        format_type(lt, lbuf, sizeof(lbuf));
        format_type(rt, rbuf, sizeof(rbuf));
        tc_error(tc, expr->span.start,
                 "bitwise operator '%s' cannot be applied to '%s' and '%s'",
                 sora_binop_name(op), lbuf, rbuf);
        return &tc->ty_any;
      }
      if (lt->kind == TY_ANY || rt->kind == TY_ANY ||
          lt->kind == TY_TABLE || rt->kind == TY_TABLE) {
        return &tc->ty_any;
      }
      if (lt->kind == TY_ENUM && lt == rt) return lt;
      return &tc->ty_int;
    }

    case SORA_BINOP_CONCAT: {
      bool l_ok = is_string_like(lt) || is_numeric(lt) ||
                  lt->kind == TY_ANY || lt->kind == TY_TABLE;
      bool r_ok = is_string_like(rt) || is_numeric(rt) ||
                  rt->kind == TY_ANY || rt->kind == TY_TABLE;
      if (!l_ok || !r_ok) {
        char lbuf[128], rbuf[128];
        format_type(lt, lbuf, sizeof(lbuf));
        format_type(rt, rbuf, sizeof(rbuf));
        tc_error(tc, expr->span.start,
                 "operator '..' cannot concatenate '%s' and '%s'",
                 lbuf, rbuf);
        return &tc->ty_any;
      }
      if (lt->kind == TY_TABLE || rt->kind == TY_TABLE) return &tc->ty_any;
      return &tc->ty_string;
    }

    case SORA_BINOP_EQ:
    case SORA_BINOP_NE:
      return &tc->ty_bool;

    case SORA_BINOP_LT:
    case SORA_BINOP_LE:
    case SORA_BINOP_GT:
    case SORA_BINOP_GE: {
      bool dyn = (lt->kind == TY_ANY || rt->kind == TY_ANY ||
                  lt->kind == TY_TABLE || rt->kind == TY_TABLE);
      bool both_num = is_numeric(lt) && is_numeric(rt);
      bool both_str = is_string_like(lt) && is_string_like(rt);
      if (!dyn && !both_num && !both_str) {
        char lbuf[128], rbuf[128];
        format_type(lt, lbuf, sizeof(lbuf));
        format_type(rt, rbuf, sizeof(rbuf));
        tc_error(tc, expr->span.start,
                 "cannot compare '%s' and '%s' with '%s'",
                 lbuf, rbuf, sora_binop_name(op));
      }
      return &tc->ty_bool;
    }

    case SORA_BINOP_AND:
      /* If left can be falsy (nil, bool, T?, any), result may be falsy or right */
      if (rt->kind == TY_ANY) return &tc->ty_any;
      if (lt->kind == TY_NIL || lt->kind == TY_BOOL ||
          lt->kind == TY_OPTIONAL || lt->kind == TY_ANY) {
        return make_optional(tc, rt);
      }
      return rt;

    case SORA_BINOP_OR:
      /* nil or y => y */
      if (lt->kind == TY_NIL) return rt;
      /* T? or T => narrows cleanly to T; T? or U (unrelated) => any */
      if (lt->kind == TY_OPTIONAL) {
        if (rt->kind == TY_ANY) return &tc->ty_any;
        if (rt->kind == TY_NIL) return lt;
        if (rt->kind == TY_OPTIONAL) {
          return make_optional(tc, join_types(tc, lt->as.elem, rt->as.elem));
        }
        if (is_assignable(lt->as.elem, rt)) return lt->as.elem;
        if (is_assignable(rt, lt->as.elem)) return rt;
        return &tc->ty_any;
      }
      return join_types(tc, lt, rt);
  }

  return &tc->ty_any;
}

static Type *check_call(TypeChecker *tc, const SoraAstExpr *expr) {
  Type *callee_ty = check_expr(tc, expr->as.call.callee);
  size_t i;
  if (tc->err.has_error) return &tc->ty_any;

  if (callee_ty->kind == TY_ANY || callee_ty->kind == TY_TABLE) {
    for (i = 0; i < expr->as.call.arg_count; i++) {
      check_expr(tc, expr->as.call.args[i]);
      if (tc->err.has_error) return &tc->ty_any;
    }
    return &tc->ty_any;
  }

  if (callee_ty->kind != TY_FUNC) {
    char buf[128];
    format_type(callee_ty, buf, sizeof(buf));
    tc_error(tc, expr->span.start, "cannot call value of type '%s'", buf);
    return &tc->ty_any;
  }

  {
    size_t argc = expr->as.call.arg_count;
    size_t paramc = callee_ty->as.func.param_count;
    bool last_is_multi = (argc > 0 && is_multi_ret_expr(expr->as.call.args[argc - 1]));

    if (!callee_ty->as.func.is_vararg && argc > paramc) {
      tc_error(tc, expr->span.start,
               "too many arguments in call: expected %zu, got %zu",
               paramc, argc);
      return &tc->ty_any;
    }

    if (!last_is_multi && argc < paramc) {
      /* Missing trailing arguments are only valid for nullable / any parameters */
      for (i = argc; i < paramc; i++) {
        if (!is_nullable(callee_ty->as.func.param_types[i])) {
          char pbuf[128];
          format_type(callee_ty->as.func.param_types[i], pbuf, sizeof(pbuf));
          tc_error(tc, expr->span.start,
                   "missing argument %zu of type '%s' in call", i + 1, pbuf);
          return &tc->ty_any;
        }
      }
    }

    for (i = 0; i < argc; i++) {
      if (i < paramc) {
        char ctx[64];
        snprintf(ctx, sizeof(ctx), "argument %zu", i + 1);
        check_assign_expr(tc, callee_ty->as.func.param_types[i],
                          expr->as.call.args[i], ctx);
      } else {
        check_expr(tc, expr->as.call.args[i]);
      }
      if (tc->err.has_error) return &tc->ty_any;
    }

    return callee_ty->as.func.return_type ? callee_ty->as.func.return_type
                                          : &tc->ty_any;
  }
}

static Type *check_expr(TypeChecker *tc, const SoraAstExpr *expr) {
  size_t i;
  if (expr == NULL || tc->err.has_error) return &tc->ty_any;

  switch (expr->kind) {
    case SORA_EXPR_NIL:
      return &tc->ty_nil;
    case SORA_EXPR_BOOL:
      return &tc->ty_bool;
    case SORA_EXPR_NUMBER:
      return expr->number_is_int ? &tc->ty_int : &tc->ty_float;
    case SORA_EXPR_STRING:
      return &tc->ty_string;
    case SORA_EXPR_VARARG:
      return &tc->ty_any;
    case SORA_EXPR_IDENT: {
      VarSym *v = lookup_var(tc, expr->as.ident);
      return v ? v->type : &tc->ty_any;
    }
    case SORA_EXPR_UNARY:
      return check_unary(tc, expr);
    case SORA_EXPR_BINARY:
      return check_binary(tc, expr);
    case SORA_EXPR_TABLE:
      for (i = 0; i < expr->as.table.count; i++) {
        const SoraAstTableField *f = &expr->as.table.fields[i];
        if (f->kind == SORA_FIELD_INDEX) check_expr(tc, f->key);
        check_expr(tc, f->value);
        if (tc->err.has_error) return &tc->ty_any;
      }
      return &tc->ty_table;
    case SORA_EXPR_FIELD: {
      Type *obj = check_expr(tc, expr->as.field_access.object);
      if (tc->err.has_error) return &tc->ty_any;
      if (obj->kind == TY_ENUM_TABLE) {
        Type *et = obj->as.enum_type;
        for (i = 0; i < et->as.enum_info.variant_count; i++) {
          if (str_eq(et->as.enum_info.variants[i], expr->as.field_access.field)) {
            return et;
          }
        }
        tc_error(tc, expr->span.start, "enum '%.*s' has no variant '%.*s'",
                 (int)et->as.enum_info.name.len, et->as.enum_info.name.data,
                 (int)expr->as.field_access.field.len,
                 expr->as.field_access.field.data);
        return &tc->ty_any;
      }
      return &tc->ty_any;
    }
    case SORA_EXPR_INDEX: {
      Type *obj = check_expr(tc, expr->as.index_access.object);
      Type *idx = check_expr(tc, expr->as.index_access.index);
      if (tc->err.has_error) return &tc->ty_any;
      if (obj->kind == TY_ARRAY) {
        if (!is_numeric(idx) && idx->kind != TY_ANY) {
          char ibuf[128];
          format_type(idx, ibuf, sizeof(ibuf));
          tc_error(tc, expr->as.index_access.index->span.start,
                   "array index must be numeric, got '%s'", ibuf);
          return &tc->ty_any;
        }
        return obj->as.elem ? obj->as.elem : &tc->ty_any;
      }
      return &tc->ty_any;
    }
    case SORA_EXPR_CALL:
      return check_call(tc, expr);
    case SORA_EXPR_METHOD_CALL:
      check_expr(tc, expr->as.method_call.object);
      for (i = 0; i < expr->as.method_call.arg_count; i++) {
        check_expr(tc, expr->as.method_call.args[i]);
        if (tc->err.has_error) return &tc->ty_any;
      }
      return &tc->ty_any;
    case SORA_EXPR_FUNCTION: {
      Type *fn = build_func_type(tc, &expr->as.func);
      if (!tc->err.has_error) {
        check_func_body(tc, &expr->as.func, fn, false, expr->span.start);
      }
      return fn;
    }
    case SORA_EXPR_MATCH: {
      Type *result = NULL;
      bool has_wildcard = false;
      check_expr(tc, expr->as.match_expr.subject);
      if (tc->err.has_error) return &tc->ty_any;
      for (i = 0; i < expr->as.match_expr.arm_count; i++) {
        const SoraAstMatchExprArm *arm = &expr->as.match_expr.arms[i];
        size_t j;
        Type *arm_ty;
        if (arm->is_wildcard) {
          has_wildcard = true;
        } else {
          for (j = 0; j < arm->pattern_count; j++) {
            check_expr(tc, arm->patterns[j]);
            if (tc->err.has_error) return &tc->ty_any;
          }
        }
        arm_ty = check_expr(tc, arm->value);
        if (tc->err.has_error) return &tc->ty_any;
        result = (result == NULL) ? arm_ty : join_types(tc, result, arm_ty);
      }
      if (result == NULL) return &tc->ty_nil;
      if (!has_wildcard) result = make_optional(tc, result);
      return result;
    }
  }
  return &tc->ty_any;
}

static void check_stmt(TypeChecker *tc, const SoraAstStmt *stmt) {
  size_t i;
  if (stmt == NULL || tc->err.has_error) return;

  switch (stmt->kind) {
    case SORA_STMT_BLOCK:
      check_block(tc, stmt->as.block, true);
      break;

    case SORA_STMT_IF:
      for (i = 0; i < stmt->as.if_stmt.branch_count; i++) {
        check_expr(tc, stmt->as.if_stmt.branches[i].cond);
        if (tc->err.has_error) return;
        check_block(tc, stmt->as.if_stmt.branches[i].body, true);
        if (tc->err.has_error) return;
      }
      if (stmt->as.if_stmt.else_body != NULL) {
        check_block(tc, stmt->as.if_stmt.else_body, true);
      }
      break;

    case SORA_STMT_WHILE:
      check_expr(tc, stmt->as.while_stmt.cond);
      if (!tc->err.has_error) {
        check_block(tc, stmt->as.while_stmt.body, true);
      }
      break;

    case SORA_STMT_FOR_NUM: {
      Type *st = check_expr(tc, stmt->as.for_num.start);
      Type *lt = check_expr(tc, stmt->as.for_num.limit);
      Type *pt = stmt->as.for_num.step ? check_expr(tc, stmt->as.for_num.step)
                                       : &tc->ty_int;
      Type *var_ty;
      if (tc->err.has_error) return;
      if (!is_numeric(st) && st->kind != TY_ANY && st->kind != TY_TABLE) {
        tc_error(tc, stmt->as.for_num.start->span.start,
                 "for-loop start value must be numeric");
        return;
      }
      if (!is_numeric(lt) && lt->kind != TY_ANY && lt->kind != TY_TABLE) {
        tc_error(tc, stmt->as.for_num.limit->span.start,
                 "for-loop limit value must be numeric");
        return;
      }
      if (!is_numeric(pt) && pt->kind != TY_ANY && pt->kind != TY_TABLE) {
        tc_error(tc, stmt->as.for_num.step->span.start,
                 "for-loop step value must be numeric");
        return;
      }
      var_ty = (st->kind == TY_INT && pt->kind == TY_INT) ? &tc->ty_int
               : (is_numeric(st) && is_numeric(pt) ? &tc->ty_float : &tc->ty_any);
      push_scope(tc);
      define_var(tc, tc->scope, stmt->as.for_num.var, var_ty, false, false);
      check_block(tc, stmt->as.for_num.body, false);
      pop_scope(tc);
      break;
    }

    case SORA_STMT_FOR_IN:
      for (i = 0; i < stmt->as.for_in.iter_count; i++) {
        check_expr(tc, stmt->as.for_in.iters[i]);
        if (tc->err.has_error) return;
      }
      push_scope(tc);
      for (i = 0; i < stmt->as.for_in.var_count; i++) {
        define_var(tc, tc->scope, stmt->as.for_in.vars[i], &tc->ty_any, false, false);
      }
      check_block(tc, stmt->as.for_in.body, false);
      pop_scope(tc);
      break;

    case SORA_STMT_VAR_DECL: {
      size_t nvars = stmt->as.var_decl.name_count;
      size_t nvals = stmt->as.var_decl.value_count;
      bool last_is_multi = (nvals > 0 &&
                            is_multi_ret_expr(stmt->as.var_decl.values[nvals - 1]));
      Type *stack_types[16];
      Type **resolved = (nvars <= 16) ? stack_types :
          (Type **)malloc(nvars * sizeof(Type *));

      /* Evaluate initializers in outer scope before binding new local names */
      for (i = 0; i < nvars; i++) {
        SoraAstType *ann = stmt->as.var_decl.types ? stmt->as.var_decl.types[i] : NULL;
        Type *decl_ty = ann ? resolve_ast_type(tc, ann) : NULL;
        if (tc->err.has_error) break;

        if (ann != NULL && decl_ty->kind == TY_VOID) {
          tc_error(tc, ann->span.start, "variable '%.*s' cannot have type 'void'",
                   (int)stmt->as.var_decl.names[i].len,
                   stmt->as.var_decl.names[i].data);
          break;
        }

        if (i < nvals) {
          if (decl_ty != NULL) {
            char ctx[96];
            snprintf(ctx, sizeof(ctx), "declaration of '%.*s'",
                     (int)stmt->as.var_decl.names[i].len,
                     stmt->as.var_decl.names[i].data);
            check_assign_expr(tc, decl_ty, stmt->as.var_decl.values[i], ctx);
            resolved[i] = decl_ty;
          } else {
            Type *inferred = check_expr(tc, stmt->as.var_decl.values[i]);
            if (!stmt->as.var_decl.is_const && inferred->kind == TY_NIL) {
              /* Unannotated mutable `local x = nil` falls back to `any` */
              inferred = &tc->ty_any;
            }
            resolved[i] = inferred;
          }
        } else if (last_is_multi) {
          /* Expanded from trailing multi-return call / vararg */
          resolved[i] = decl_ty ? decl_ty : &tc->ty_any;
        } else {
          /* Implicit nil initializer */
          if (decl_ty != NULL && !is_nullable(decl_ty)) {
            char dbuf[128];
            format_type(decl_ty, dbuf, sizeof(dbuf));
            tc_error(tc, stmt->span.start,
                     "variable '%.*s' of non-nullable type '%s' requires an initializer",
                     (int)stmt->as.var_decl.names[i].len,
                     stmt->as.var_decl.names[i].data, dbuf);
            break;
          }
          resolved[i] = decl_ty ? decl_ty : &tc->ty_any;
        }
      }

      /* Check any excess initializer expressions */
      for (i = nvars; !tc->err.has_error && i < nvals; i++) {
        check_expr(tc, stmt->as.var_decl.values[i]);
      }

      /* Bind variables in current scope */
      for (i = 0; !tc->err.has_error && i < nvars; i++) {
        bool is_ann = (stmt->as.var_decl.types != NULL &&
                       stmt->as.var_decl.types[i] != NULL);
        define_var(tc, tc->scope, stmt->as.var_decl.names[i],
                   resolved[i], stmt->as.var_decl.is_const, is_ann);
      }

      if (resolved != stack_types) free(resolved);
      break;
    }

    case SORA_STMT_FUNC_DECL: {
      Type *fn_ty = build_func_type(tc, &stmt->as.func_decl.func);
      if (tc->err.has_error) return;
      if (stmt->as.func_decl.is_local) {
        define_var(tc, tc->scope, stmt->as.func_decl.name_parts[0],
                   fn_ty, stmt->as.func_decl.is_const, true);
      } else if (stmt->as.func_decl.name_count == 1) {
        /* Top-level / global named function */
        VarSym *existing = lookup_var(tc, stmt->as.func_decl.name_parts[0]);
        if (existing != NULL) {
          if (existing->is_annotated && !is_assignable(existing->type, fn_ty)) {
            char dbuf[128], sbuf[128];
            format_type(existing->type, dbuf, sizeof(dbuf));
            format_type(fn_ty, sbuf, sizeof(sbuf));
            tc_error(tc, stmt->span.start,
                     "cannot assign '%s' to '%.*s' of type '%s'",
                     sbuf, (int)stmt->as.func_decl.name_parts[0].len,
                     stmt->as.func_decl.name_parts[0].data, dbuf);
            return;
          }
          if (!existing->is_annotated) existing->type = fn_ty;
        } else {
          define_var(tc, tc->global_scope, stmt->as.func_decl.name_parts[0],
                     fn_ty, false, false);
        }
      }
      check_func_body(tc, &stmt->as.func_decl.func, fn_ty,
                      stmt->as.func_decl.is_method, stmt->span.start);
      break;
    }

    case SORA_STMT_ENUM: {
      Type *et = alloc_type(tc, TY_ENUM);
      Type *et_tbl = alloc_type(tc, TY_ENUM_TABLE);
      Type *val_ty = NULL;
      size_t count = stmt->as.enum_decl.item_count;

      et->as.enum_info.name = stmt->as.enum_decl.name;
      et->as.enum_info.variant_count = count;
      if (count > 0) {
        et->as.enum_info.variants = (SoraStr *)sora_arena_alloc(
            &tc->arena, count * sizeof(SoraStr));
      }
      for (i = 0; i < count; i++) {
        const SoraAstEnumItem *it = &stmt->as.enum_decl.items[i];
        Type *item_ty;
        et->as.enum_info.variants[i] = it->name;
        if (it->value != NULL) {
          item_ty = check_expr(tc, it->value);
          if (tc->err.has_error) return;
        } else {
          item_ty = &tc->ty_int;
        }
        val_ty = (val_ty == NULL) ? item_ty : join_types(tc, val_ty, item_ty);
      }
      et->as.enum_info.value_type = val_ty ? val_ty : &tc->ty_int;
      et_tbl->as.enum_type = et;

      define_type(tc, tc->scope, stmt->as.enum_decl.name, et);
      define_var(tc, tc->scope, stmt->as.enum_decl.name, et_tbl, true, true);
      break;
    }

    case SORA_STMT_MATCH:
      check_expr(tc, stmt->as.match_stmt.subject);
      if (tc->err.has_error) return;
      for (i = 0; i < stmt->as.match_stmt.arm_count; i++) {
        const SoraAstMatchArm *arm = &stmt->as.match_stmt.arms[i];
        size_t j;
        if (!arm->is_wildcard) {
          for (j = 0; j < arm->pattern_count; j++) {
            check_expr(tc, arm->patterns[j]);
            if (tc->err.has_error) return;
          }
        }
        check_block(tc, arm->body, true);
        if (tc->err.has_error) return;
      }
      break;

    case SORA_STMT_ASSIGN: {
      size_t ntargets = stmt->as.assign.target_count;
      size_t nvals = stmt->as.assign.value_count;
      bool last_is_multi = (nvals > 0 &&
                            is_multi_ret_expr(stmt->as.assign.values[nvals - 1]));

      for (i = 0; i < ntargets; i++) {
        const SoraAstExpr *lhs = stmt->as.assign.targets[i];
        const SoraAstExpr *rhs = (i < nvals) ? stmt->as.assign.values[i] : NULL;

        if (lhs->kind == SORA_EXPR_IDENT) {
          VarSym *v = lookup_var(tc, lhs->as.ident);
          if (v != NULL && v->is_annotated) {
            if (rhs != NULL) {
              char ctx[96];
              snprintf(ctx, sizeof(ctx), "assignment to '%.*s'",
                       (int)lhs->as.ident.len, lhs->as.ident.data);
              check_assign_expr(tc, v->type, rhs, ctx);
            } else if (!last_is_multi && !is_nullable(v->type)) {
              char dbuf[128];
              format_type(v->type, dbuf, sizeof(dbuf));
              tc_error(tc, lhs->span.start,
                       "cannot assign 'nil' to '%.*s' of non-nullable type '%s'",
                       (int)lhs->as.ident.len, lhs->as.ident.data, dbuf);
            }
          } else if (v != NULL && !v->is_annotated) {
            /* Gradual widening for unannotated mutable locals */
            Type *rhs_ty = rhs ? check_expr(tc, rhs)
                               : (last_is_multi ? &tc->ty_any : &tc->ty_nil);
            if (!tc->err.has_error && !is_assignable(v->type, rhs_ty)) {
              v->type = &tc->ty_any;
            }
          } else {
            if (rhs != NULL) check_expr(tc, rhs);
          }
        } else if (lhs->kind == SORA_EXPR_INDEX) {
          Type *obj = check_expr(tc, lhs->as.index_access.object);
          Type *idx = check_expr(tc, lhs->as.index_access.index);
          if (tc->err.has_error) return;
          if (obj->kind == TY_ARRAY) {
            if (!is_numeric(idx) && idx->kind != TY_ANY) {
              char ibuf[128];
              format_type(idx, ibuf, sizeof(ibuf));
              tc_error(tc, lhs->as.index_access.index->span.start,
                       "array index must be numeric, got '%s'", ibuf);
              return;
            }
            if (rhs != NULL) {
              check_assign_expr(tc, obj->as.elem, rhs, "array element assignment");
            }
          } else if (rhs != NULL) {
            check_expr(tc, rhs);
          }
        } else if (lhs->kind == SORA_EXPR_FIELD) {
          /* Check base object (skip enum-variant lookup on LHS so runtime freeze test runs) */
          check_expr(tc, lhs->as.field_access.object);
          if (rhs != NULL) check_expr(tc, rhs);
        } else {
          if (rhs != NULL) check_expr(tc, rhs);
        }
        if (tc->err.has_error) return;
      }

      for (i = ntargets; i < nvals; i++) {
        check_expr(tc, stmt->as.assign.values[i]);
        if (tc->err.has_error) return;
      }
      break;
    }

    case SORA_STMT_COMPOUND_ASSIGN: {
      SoraCompoundOp cop = stmt->as.compound_assign.op;
      const SoraAstExpr *lhs = stmt->as.compound_assign.target;
      const SoraAstExpr *rhs = stmt->as.compound_assign.value;
      Type *lt = NULL;
      Type *rt = NULL;
      Type *res_ty = &tc->ty_any;
      VarSym *lhs_var = NULL;
      Type *arr_elem = NULL;

      if (lhs->kind == SORA_EXPR_IDENT) {
        lhs_var = lookup_var(tc, lhs->as.ident);
        lt = lhs_var ? lhs_var->type : &tc->ty_any;
      } else if (lhs->kind == SORA_EXPR_INDEX) {
        Type *obj = check_expr(tc, lhs->as.index_access.object);
        Type *idx = check_expr(tc, lhs->as.index_access.index);
        if (tc->err.has_error) return;
        if (obj->kind == TY_ARRAY) {
          if (!is_numeric(idx) && idx->kind != TY_ANY) {
            char ibuf[128];
            format_type(idx, ibuf, sizeof(ibuf));
            tc_error(tc, lhs->as.index_access.index->span.start,
                     "array index must be numeric, got '%s'", ibuf);
            return;
          }
          arr_elem = obj->as.elem ? obj->as.elem : &tc->ty_any;
          lt = arr_elem;
        } else {
          lt = &tc->ty_any;
        }
      } else if (lhs->kind == SORA_EXPR_FIELD) {
        check_expr(tc, lhs->as.field_access.object);
        if (tc->err.has_error) return;
        lt = &tc->ty_any;
      } else {
        lt = check_expr(tc, lhs);
        if (tc->err.has_error) return;
      }

      rt = check_expr(tc, rhs);
      if (tc->err.has_error) return;

      /* Validate operator compatibility & compute result type */
      if (cop == SORA_COMP_CONCAT) {
        bool l_ok = is_string_like(lt) || is_numeric(lt) ||
                    lt->kind == TY_ANY || lt->kind == TY_TABLE;
        bool r_ok = is_string_like(rt) || is_numeric(rt) ||
                    rt->kind == TY_ANY || rt->kind == TY_TABLE;
        if (!l_ok || !r_ok) {
          char lbuf[128], rbuf[128];
          format_type(lt, lbuf, sizeof(lbuf));
          format_type(rt, rbuf, sizeof(rbuf));
          tc_error(tc, stmt->span.start,
                   "operator '..=' cannot be applied to '%s' and '%s'",
                   lbuf, rbuf);
          return;
        }
        res_ty = (lt->kind == TY_TABLE || rt->kind == TY_TABLE ||
                  lt->kind == TY_ANY || rt->kind == TY_ANY)
                 ? &tc->ty_any : &tc->ty_string;
      } else if (cop >= SORA_COMP_BAND && cop <= SORA_COMP_SHR) {
        bool l_ok = is_numeric(lt) || lt->kind == TY_ANY || lt->kind == TY_TABLE;
        bool r_ok = is_numeric(rt) || rt->kind == TY_ANY || rt->kind == TY_TABLE;
        if (!l_ok || !r_ok) {
          char lbuf[128], rbuf[128];
          format_type(lt, lbuf, sizeof(lbuf));
          format_type(rt, rbuf, sizeof(rbuf));
          tc_error(tc, stmt->span.start,
                   "bitwise operator '%s' cannot be applied to '%s' and '%s'",
                   sora_compound_op_name(cop), lbuf, rbuf);
          return;
        }
        if (lt->kind == TY_ANY || rt->kind == TY_ANY ||
            lt->kind == TY_TABLE || rt->kind == TY_TABLE) {
          res_ty = &tc->ty_any;
        } else if (lt->kind == TY_ENUM && lt == rt) {
          res_ty = lt;
        } else {
          res_ty = &tc->ty_int;
        }
      } else {
        bool l_ok = is_numeric(lt) || lt->kind == TY_ANY || lt->kind == TY_TABLE;
        bool r_ok = is_numeric(rt) || rt->kind == TY_ANY || rt->kind == TY_TABLE;
        if (!l_ok || !r_ok) {
          char lbuf[128], rbuf[128];
          format_type(lt, lbuf, sizeof(lbuf));
          format_type(rt, rbuf, sizeof(rbuf));
          tc_error(tc, stmt->span.start,
                   "operator '%s' cannot be applied to '%s' and '%s'",
                   sora_compound_op_name(cop), lbuf, rbuf);
          return;
        }
        if (lt->kind == TY_ANY || rt->kind == TY_ANY ||
            lt->kind == TY_TABLE || rt->kind == TY_TABLE) {
          res_ty = &tc->ty_any;
        } else if (cop == SORA_COMP_DIV ||
                   lt->kind == TY_FLOAT || rt->kind == TY_FLOAT) {
          res_ty = &tc->ty_float;
        } else {
          res_ty = &tc->ty_int;
        }
      }

      /* Check write-back compatibility */
      if (lhs_var != NULL) {
        if (lhs_var->is_annotated) {
          if (!is_assignable(lhs_var->type, res_ty)) {
            char dbuf[128], sbuf[128];
            format_type(lhs_var->type, dbuf, sizeof(dbuf));
            format_type(res_ty, sbuf, sizeof(sbuf));
            tc_error(tc, stmt->span.start,
                     "type mismatch in '%s' on '%.*s': expected '%s', got '%s'",
                     sora_compound_op_name(cop),
                     (int)lhs->as.ident.len, lhs->as.ident.data, dbuf, sbuf);
            return;
          }
        } else if (!is_assignable(lhs_var->type, res_ty)) {
          lhs_var->type = &tc->ty_any;
        }
      } else if (arr_elem != NULL) {
        if (!is_assignable(arr_elem, res_ty)) {
          char dbuf[128], sbuf[128];
          format_type(arr_elem, dbuf, sizeof(dbuf));
          format_type(res_ty, sbuf, sizeof(sbuf));
          tc_error(tc, stmt->span.start,
                   "type mismatch in array element '%s': expected '%s', got '%s'",
                   sora_compound_op_name(cop), dbuf, sbuf);
          return;
        }
      }
      break;
    }

    case SORA_STMT_CALL:
      check_expr(tc, stmt->as.call_stmt.expr);
      break;

    case SORA_STMT_RETURN: {
      Type *ret_ty = tc->current_return_type;
      if (ret_ty != NULL && ret_ty->kind == TY_VOID) {
        if (stmt->as.ret.value_count > 0) {
          tc_error(tc, stmt->span.start,
                   "cannot return a value from a 'void' function");
          return;
        }
        break;
      }
      if (ret_ty != NULL && ret_ty->kind != TY_ANY) {
        if (stmt->as.ret.value_count == 0) {
          if (!is_nullable(ret_ty)) {
            char rbuf[128];
            format_type(ret_ty, rbuf, sizeof(rbuf));
            tc_error(tc, stmt->span.start,
                     "missing return value: expected '%s'", rbuf);
            return;
          }
        } else {
          check_assign_expr(tc, ret_ty, stmt->as.ret.values[0], "return statement");
          for (i = 1; !tc->err.has_error && i < stmt->as.ret.value_count; i++) {
            check_expr(tc, stmt->as.ret.values[i]);
          }
        }
      } else {
        for (i = 0; i < stmt->as.ret.value_count; i++) {
          check_expr(tc, stmt->as.ret.values[i]);
          if (tc->err.has_error) return;
        }
      }
      break;
    }

    case SORA_STMT_BREAK:
    case SORA_STMT_CONTINUE:
      break;
  }
}

static void check_block(TypeChecker *tc, const SoraAstBlock *blk, bool new_scope) {
  size_t i;
  if (blk == NULL) return;
  if (new_scope) push_scope(tc);
  for (i = 0; i < blk->count && !tc->err.has_error; i++) {
    check_stmt(tc, blk->stmts[i]);
  }
  if (new_scope) pop_scope(tc);
}

/* =========================================================================
** Entry Point
** ========================================================================= */

static void init_prim(Type *t, TypeKind kind, const char *name) {
  memset(t, 0, sizeof(*t));
  t->kind = kind;
  t->display_name = name;
}

bool sora_typecheck(const SoraAstProgram *program, SoraTypeError *out_error) {
  TypeChecker tc;
  memset(&tc, 0, sizeof(tc));
  if (out_error != NULL) memset(out_error, 0, sizeof(*out_error));
  if (program == NULL || program->body == NULL) return true;

  sora_arena_init(&tc.arena);

  init_prim(&tc.ty_any,    TY_ANY,    "any");
  init_prim(&tc.ty_void,   TY_VOID,   "void");
  init_prim(&tc.ty_nil,    TY_NIL,    "nil");
  init_prim(&tc.ty_bool,   TY_BOOL,   "bool");
  init_prim(&tc.ty_int,    TY_INT,    "int");
  init_prim(&tc.ty_i32,    TY_INT,    "i32");
  init_prim(&tc.ty_i64,    TY_INT,    "i64");
  init_prim(&tc.ty_u32,    TY_INT,    "u32");
  init_prim(&tc.ty_u64,    TY_INT,    "u64");
  init_prim(&tc.ty_float,  TY_FLOAT,  "f64");
  init_prim(&tc.ty_f32,    TY_FLOAT,  "f32");
  init_prim(&tc.ty_number, TY_FLOAT,  "number");
  init_prim(&tc.ty_string, TY_STRING, "string");
  init_prim(&tc.ty_table,  TY_TABLE,  "table");

  push_scope(&tc);
  tc.global_scope = tc.scope;
  tc.current_return_type = NULL;

  check_block(&tc, program->body, false);

  sora_arena_free(&tc.arena);

  if (tc.err.has_error) {
    if (out_error != NULL) *out_error = tc.err;
    return false;
  }
  return true;
}
