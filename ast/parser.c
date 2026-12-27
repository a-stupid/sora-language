/*
** Sora AST Parser - Recursive-descent & Pratt expression parser
*/

#include "ast/parser.h"
#include "ast/lexer.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SORA_AST_MAX_DEPTH 200

typedef struct Parser {
  SoraLexer lex;
  SoraArena *arena;
  SoraToken cur;
  SoraToken next;
  bool has_next;
  int depth;
  int func_depth;
  int block_depth;
  int loop_depth;
  SoraAstError err;
} Parser;

static void set_error(Parser *p, SoraLoc loc, const char *fmt, ...) {
  va_list ap;
  if (p->err.has_error) return;
  p->err.has_error = true;
  p->err.loc = loc;
  va_start(ap, fmt);
  vsnprintf(p->err.message, sizeof(p->err.message), fmt, ap);
  va_end(ap);
}

static void advance_tok(Parser *p) {
  if (p->has_next) {
    p->cur = p->next;
    p->has_next = false;
  } else {
    p->cur = sora_lexer_next(&p->lex);
  }
  if (p->cur.kind == SORA_TOK_ERROR) {
    set_error(p, p->cur.span.start, "%.*s",
              (int)p->cur.lexeme.len, p->cur.lexeme.data);
  }
}

static SoraToken peek_next(Parser *p) {
  if (!p->has_next) {
    p->next = sora_lexer_next(&p->lex);
    p->has_next = true;
  }
  return p->next;
}

static bool match_tok(Parser *p, SoraTokenKind kind) {
  if (p->cur.kind == kind) {
    advance_tok(p);
    return true;
  }
  return false;
}

static bool expect_tok(Parser *p, SoraTokenKind kind) {
  if (p->cur.kind == kind) {
    advance_tok(p);
    return true;
  }
  set_error(p, p->cur.span.start, "'%s' expected near '%s'",
            sora_token_kind_name(kind), sora_token_kind_name(p->cur.kind));
  return false;
}

static SoraStr expect_ident(Parser *p) {
  SoraStr empty = { "", 0 };
  if (p->cur.kind == SORA_TOK_IDENT) {
    SoraStr s = p->cur.lexeme;
    advance_tok(p);
    return s;
  }
  set_error(p, p->cur.span.start, "<ident> expected near '%s'",
            sora_token_kind_name(p->cur.kind));
  return empty;
}

/* Temporary growable buffer copied into arena at end */
typedef struct TempVec {
  void **items;
  size_t count;
  size_t cap;
} TempVec;

static void vec_push(TempVec *v, void *item) {
  if (v->count == v->cap) {
    v->cap = v->cap ? v->cap * 2 : 8;
    v->items = (void **)realloc(v->items, v->cap * sizeof(void *));
  }
  v->items[v->count++] = item;
}

static void **vec_commit_ptrs(Parser *p, TempVec *v) {
  void **out = NULL;
  if (v->count > 0) {
    out = (void **)sora_arena_alloc(p->arena, v->count * sizeof(void *));
    memcpy(out, v->items, v->count * sizeof(void *));
  }
  free(v->items);
  v->items = NULL;
  return out;
}

typedef struct StrVec {
  SoraStr *items;
  size_t count;
  size_t cap;
} StrVec;

static void strvec_push(StrVec *v, SoraStr s) {
  if (v->count == v->cap) {
    v->cap = v->cap ? v->cap * 2 : 8;
    v->items = (SoraStr *)realloc(v->items, v->cap * sizeof(SoraStr));
  }
  v->items[v->count++] = s;
}

static SoraStr *strvec_commit(Parser *p, StrVec *v) {
  SoraStr *out = NULL;
  if (v->count > 0) {
    out = (SoraStr *)sora_arena_alloc(p->arena, v->count * sizeof(SoraStr));
    memcpy(out, v->items, v->count * sizeof(SoraStr));
  }
  free(v->items);
  v->items = NULL;
  return out;
}

/* Forward declarations */
static SoraAstType *parse_type(Parser *p);
static SoraAstExpr *parse_expr(Parser *p);
static SoraAstBlock *parse_brace_block(Parser *p);
static SoraAstBlock *parse_chunk(Parser *p, SoraLoc start);
static SoraAstStmt *parse_stmt(Parser *p, bool *is_last);

static SoraAstType *alloc_type(Parser *p, SoraAstTypeKind kind, SoraLoc start) {
  SoraAstType *t = (SoraAstType *)sora_arena_alloc(p->arena, sizeof(SoraAstType));
  t->kind = kind;
  t->span.start = start;
  t->span.end = p->cur.span.end;
  return t;
}

static SoraAstExpr *alloc_expr(Parser *p, SoraAstExprKind kind, SoraLoc start) {
  SoraAstExpr *e = (SoraAstExpr *)sora_arena_alloc(p->arena, sizeof(SoraAstExpr));
  e->kind = kind;
  e->span.start = start;
  e->span.end = p->cur.span.end;
  return e;
}

static SoraAstStmt *alloc_stmt(Parser *p, SoraAstStmtKind kind, SoraLoc start) {
  SoraAstStmt *s = (SoraAstStmt *)sora_arena_alloc(p->arena, sizeof(SoraAstStmt));
  s->kind = kind;
  s->span.start = start;
  s->span.end = p->cur.span.end;
  return s;
}

static bool can_start_type(SoraTokenKind kind) {
  return kind == SORA_TOK_IDENT ||
         kind == SORA_TOK_NIL ||
         kind == SORA_TOK_LBRACKET ||
         kind == SORA_TOK_FUNCTION;
}

static SoraAstType *parse_type(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstType *t = NULL;

  if (++p->depth > SORA_AST_MAX_DEPTH) {
    set_error(p, start, "type nesting depth limit exceeded");
    return NULL;
  }

  if (p->cur.kind == SORA_TOK_IDENT) {
    t = alloc_type(p, SORA_TYPE_NAMED, start);
    t->as.name = p->cur.lexeme;
    t->span = p->cur.span;
    advance_tok(p);
  } else if (p->cur.kind == SORA_TOK_NIL) {
    t = alloc_type(p, SORA_TYPE_NIL, start);
    t->span = p->cur.span;
    advance_tok(p);
  } else if (match_tok(p, SORA_TOK_LBRACKET)) {
    expect_tok(p, SORA_TOK_RBRACKET);
    if (!p->err.has_error) {
      SoraAstType *elem = parse_type(p);
      t = alloc_type(p, SORA_TYPE_ARRAY, start);
      t->as.elem = elem;
      t->span.end = elem ? elem->span.end : p->cur.span.end;
    }
  } else if (match_tok(p, SORA_TOK_FUNCTION)) {
    TempVec ptypes = { NULL, 0, 0 };
    bool is_vararg = false;
    int rparen_line = start.line;
    SoraAstType *ret = NULL;
    expect_tok(p, SORA_TOK_LPAREN);
    if (!p->err.has_error && p->cur.kind != SORA_TOK_RPAREN) {
      do {
        if (match_tok(p, SORA_TOK_DOTS)) {
          is_vararg = true;
          break;
        }
        /* Support both `function(f64, string)` and `function(x f64, y string)` */
        if (p->cur.kind == SORA_TOK_IDENT && can_start_type(peek_next(p).kind)) {
          advance_tok(p); /* skip optional parameter name */
        }
        {
          SoraAstType *pt = parse_type(p);
          if (p->err.has_error) break;
          vec_push(&ptypes, pt);
        }
      } while (!p->err.has_error && match_tok(p, SORA_TOK_COMMA));
    }
    if (p->cur.kind == SORA_TOK_RPAREN) {
      rparen_line = p->cur.span.end.line;
    }
    expect_tok(p, SORA_TOK_RPAREN);
    if (!p->err.has_error &&
        p->cur.span.start.line == rparen_line &&
        can_start_type(p->cur.kind)) {
      ret = parse_type(p);
    }
    t = alloc_type(p, SORA_TYPE_FUNC, start);
    t->as.func.param_count = ptypes.count;
    t->as.func.param_types = (SoraAstType **)vec_commit_ptrs(p, &ptypes);
    t->as.func.is_vararg = is_vararg;
    t->as.func.return_type = ret;
    t->span.end = ret ? ret->span.end : p->cur.span.end;
  } else {
    set_error(p, start, "type name expected near '%s'",
              sora_token_kind_name(p->cur.kind));
  }

  /* Optional postfix '?' for nullable type T? */
  if (!p->err.has_error && t != NULL && p->cur.kind == SORA_TOK_QUESTION) {
    SoraLoc qend = p->cur.span.end;
    advance_tok(p);
    if (t->kind != SORA_TYPE_OPTIONAL) {
      SoraAstType *opt = alloc_type(p, SORA_TYPE_OPTIONAL, start);
      opt->as.elem = t;
      opt->span.end = qend;
      t = opt;
    }
  }

  p->depth--;
  return t;
}

static void parse_expr_list(Parser *p, SoraAstExpr ***out_items, size_t *out_count) {
  TempVec vec = { NULL, 0, 0 };
  do {
    SoraAstExpr *e = parse_expr(p);
    if (p->err.has_error) break;
    vec_push(&vec, e);
  } while (match_tok(p, SORA_TOK_COMMA));
  *out_count = vec.count;
  *out_items = (SoraAstExpr **)vec_commit_ptrs(p, &vec);
}

static SoraAstFuncBody parse_func_body(Parser *p) {
  SoraAstFuncBody fb;
  StrVec params = { NULL, 0, 0 };
  TempVec param_types = { NULL, 0, 0 };
  int saved_loop_depth = p->loop_depth;
  int saved_block_depth = p->block_depth;
  memset(&fb, 0, sizeof(fb));

  if (!expect_tok(p, SORA_TOK_LPAREN)) return fb;
  if (p->cur.kind != SORA_TOK_RPAREN) {
    do {
      if (p->cur.kind == SORA_TOK_IDENT) {
        SoraAstType *ptype = NULL;
        strvec_push(&params, expect_ident(p));
        if (!p->err.has_error &&
            p->cur.kind != SORA_TOK_COMMA &&
            p->cur.kind != SORA_TOK_RPAREN) {
          ptype = parse_type(p);
        }
        vec_push(&param_types, ptype);
      } else if (match_tok(p, SORA_TOK_DOTS)) {
        fb.is_vararg = true;
        break;
      } else {
        set_error(p, p->cur.span.start, "parameter name or '...' expected");
        break;
      }
    } while (!p->err.has_error && match_tok(p, SORA_TOK_COMMA));
  }
  expect_tok(p, SORA_TOK_RPAREN);

  fb.param_count = params.count;
  fb.params = strvec_commit(p, &params);
  fb.param_types = (SoraAstType **)vec_commit_ptrs(p, &param_types);

  if (!p->err.has_error && p->cur.kind != SORA_TOK_LBRACE) {
    fb.return_type = parse_type(p);
  }

  p->func_depth++;
  p->loop_depth = 0;
  p->block_depth = 0;
  if (!p->err.has_error) {
    fb.body = parse_brace_block(p);
  }
  p->func_depth--;
  p->loop_depth = saved_loop_depth;
  p->block_depth = saved_block_depth;
  return fb;
}

static SoraAstExpr *parse_table(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstTableField *fields = NULL;
  size_t count = 0;
  size_t cap = 0;
  SoraAstExpr *e;

  expect_tok(p, SORA_TOK_LBRACE);
  while (!p->err.has_error && p->cur.kind != SORA_TOK_RBRACE && p->cur.kind != SORA_TOK_EOF) {
    SoraAstTableField f;
    memset(&f, 0, sizeof(f));
    f.span.start = p->cur.span.start;

    if (p->cur.kind == SORA_TOK_LBRACKET) {
      f.kind = SORA_FIELD_INDEX;
      advance_tok(p);
      f.key = parse_expr(p);
      expect_tok(p, SORA_TOK_RBRACKET);
      expect_tok(p, SORA_TOK_ASSIGN);
      f.value = parse_expr(p);
    } else if (p->cur.kind == SORA_TOK_IDENT && peek_next(p).kind == SORA_TOK_ASSIGN) {
      f.kind = SORA_FIELD_NAME;
      f.name = expect_ident(p);
      expect_tok(p, SORA_TOK_ASSIGN);
      f.value = parse_expr(p);
    } else {
      f.kind = SORA_FIELD_LIST;
      f.value = parse_expr(p);
    }
    f.span.end = p->cur.span.end;

    if (count == cap) {
      cap = cap ? cap * 2 : 8;
      fields = (SoraAstTableField *)realloc(fields, cap * sizeof(SoraAstTableField));
    }
    fields[count++] = f;

    if (!match_tok(p, SORA_TOK_COMMA) && !match_tok(p, SORA_TOK_SEMI)) break;
  }
  expect_tok(p, SORA_TOK_RBRACE);

  e = alloc_expr(p, SORA_EXPR_TABLE, start);
  e->as.table.count = count;
  if (count > 0) {
    e->as.table.fields = (SoraAstTableField *)sora_arena_alloc(
        p->arena, count * sizeof(SoraAstTableField));
    memcpy(e->as.table.fields, fields, count * sizeof(SoraAstTableField));
  }
  free(fields);
  return e;
}

static void parse_call_args(Parser *p, SoraAstExpr ***out_args, size_t *out_count) {
  *out_args = NULL;
  *out_count = 0;
  if (!expect_tok(p, SORA_TOK_LPAREN)) return;
  if (p->cur.kind != SORA_TOK_RPAREN) {
    parse_expr_list(p, out_args, out_count);
  }
  expect_tok(p, SORA_TOK_RPAREN);
}

static SoraAstExpr *parse_prefix_expr(Parser *p) {
  SoraLoc start = p->cur.span.start;
  if (match_tok(p, SORA_TOK_LPAREN)) {
    SoraAstExpr *e = parse_expr(p);
    expect_tok(p, SORA_TOK_RPAREN);
    return e;
  }
  if (p->cur.kind == SORA_TOK_IDENT) {
    SoraAstExpr *e = alloc_expr(p, SORA_EXPR_IDENT, start);
    e->as.ident = p->cur.lexeme;
    e->span = p->cur.span;
    advance_tok(p);
    return e;
  }
  set_error(p, start, "unexpected token '%s'", sora_token_kind_name(p->cur.kind));
  return NULL;
}

static SoraAstExpr *parse_primary_expr(Parser *p) {
  SoraAstExpr *e = parse_prefix_expr(p);
  while (!p->err.has_error && e != NULL) {
    if (match_tok(p, SORA_TOK_DOT)) {
      SoraStr field = expect_ident(p);
      SoraAstExpr *acc = alloc_expr(p, SORA_EXPR_FIELD, e->span.start);
      acc->as.field_access.object = e;
      acc->as.field_access.field = field;
      e = acc;
    } else if (match_tok(p, SORA_TOK_LBRACKET)) {
      SoraAstExpr *idx = parse_expr(p);
      expect_tok(p, SORA_TOK_RBRACKET);
      {
        SoraAstExpr *acc = alloc_expr(p, SORA_EXPR_INDEX, e->span.start);
        acc->as.index_access.object = e;
        acc->as.index_access.index = idx;
        e = acc;
      }
    } else if (match_tok(p, SORA_TOK_COLON)) {
      SoraStr method = expect_ident(p);
      SoraAstExpr **args = NULL;
      size_t argc = 0;
      parse_call_args(p, &args, &argc);
      {
        SoraAstExpr *call = alloc_expr(p, SORA_EXPR_METHOD_CALL, e->span.start);
        call->as.method_call.object = e;
        call->as.method_call.method = method;
        call->as.method_call.args = args;
        call->as.method_call.arg_count = argc;
        e = call;
      }
    } else if (p->cur.kind == SORA_TOK_LPAREN) {
      SoraAstExpr **args = NULL;
      size_t argc = 0;
      parse_call_args(p, &args, &argc);
      {
        SoraAstExpr *call = alloc_expr(p, SORA_EXPR_CALL, e->span.start);
        call->as.call.callee = e;
        call->as.call.args = args;
        call->as.call.arg_count = argc;
        e = call;
      }
    } else {
      break;
    }
  }
  return e;
}

static bool is_wildcard_pattern(Parser *p) {
  return p->cur.kind == SORA_TOK_IDENT &&
         p->cur.lexeme.len == 1 &&
         p->cur.lexeme.data[0] == '_' &&
         peek_next(p).kind == SORA_TOK_FAT_ARROW;
}

static SoraAstExpr *parse_match_expr(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstExpr *subject;
  SoraAstMatchExprArm *arms = NULL;
  size_t count = 0;
  size_t cap = 0;
  SoraAstExpr *e;

  advance_tok(p); /* skip 'match' */
  subject = parse_expr(p);
  expect_tok(p, SORA_TOK_LBRACE);

  while (!p->err.has_error &&
         p->cur.kind != SORA_TOK_RBRACE &&
         p->cur.kind != SORA_TOK_EOF) {
    SoraAstMatchExprArm arm;
    memset(&arm, 0, sizeof(arm));
    arm.span.start = p->cur.span.start;

    if (is_wildcard_pattern(p)) {
      arm.is_wildcard = true;
      advance_tok(p); /* skip '_' */
    } else {
      parse_expr_list(p, &arm.patterns, &arm.pattern_count);
    }

    expect_tok(p, SORA_TOK_FAT_ARROW);
    if (!p->err.has_error) {
      arm.value = parse_expr(p);
    }
    arm.span.end = p->cur.span.end;

    if (count == cap) {
      cap = cap ? cap * 2 : 4;
      arms = (SoraAstMatchExprArm *)realloc(arms, cap * sizeof(SoraAstMatchExprArm));
    }
    arms[count++] = arm;

    /* Optional ',' or ';' between arms */
    if (!match_tok(p, SORA_TOK_COMMA))
      match_tok(p, SORA_TOK_SEMI);
  }

  expect_tok(p, SORA_TOK_RBRACE);

  e = alloc_expr(p, SORA_EXPR_MATCH, start);
  e->as.match_expr.subject = subject;
  e->as.match_expr.arm_count = count;
  if (count > 0) {
    e->as.match_expr.arms = (SoraAstMatchExprArm *)sora_arena_alloc(
        p->arena, count * sizeof(SoraAstMatchExprArm));
    memcpy(e->as.match_expr.arms, arms, count * sizeof(SoraAstMatchExprArm));
  }
  free(arms);
  e->span.end = p->cur.span.end;
  return e;
}

static SoraAstExpr *parse_simple_expr(Parser *p) {
  SoraLoc start = p->cur.span.start;
  switch (p->cur.kind) {
    case SORA_TOK_NIL: {
      SoraAstExpr *e = alloc_expr(p, SORA_EXPR_NIL, start);
      advance_tok(p);
      return e;
    }
    case SORA_TOK_TRUE:
    case SORA_TOK_FALSE: {
      SoraAstExpr *e = alloc_expr(p, SORA_EXPR_BOOL, start);
      e->as.bool_val = (p->cur.kind == SORA_TOK_TRUE);
      advance_tok(p);
      return e;
    }
    case SORA_TOK_NUMBER: {
      SoraAstExpr *e = alloc_expr(p, SORA_EXPR_NUMBER, start);
      e->as.number_val = p->cur.number_val;
      e->number_is_int = p->cur.number_is_int;
      advance_tok(p);
      return e;
    }
    case SORA_TOK_STRING: {
      SoraAstExpr *e = alloc_expr(p, SORA_EXPR_STRING, start);
      e->as.str_val = p->cur.lexeme;
      advance_tok(p);
      return e;
    }
    case SORA_TOK_DOTS: {
      SoraAstExpr *e = alloc_expr(p, SORA_EXPR_VARARG, start);
      advance_tok(p);
      return e;
    }
    case SORA_TOK_LBRACE:
      return parse_table(p);
    case SORA_TOK_FUNCTION: {
      SoraAstExpr *e = alloc_expr(p, SORA_EXPR_FUNCTION, start);
      advance_tok(p);
      e->as.func = parse_func_body(p);
      e->span.end = p->cur.span.end;
      return e;
    }
    case SORA_TOK_MATCH:
      return parse_match_expr(p);
    default:
      return parse_primary_expr(p);
  }
}

static bool get_unop(SoraTokenKind k, SoraUnaryOp *out) {
  switch (k) {
    case SORA_TOK_MINUS: *out = SORA_UNOP_NEG;  return true;
    case SORA_TOK_NOT:   *out = SORA_UNOP_NOT;  return true;
    case SORA_TOK_HASH:  *out = SORA_UNOP_LEN;  return true;
    case SORA_TOK_TILDE: *out = SORA_UNOP_BNOT; return true;
    default: return false;
  }
}

static bool get_binop(SoraTokenKind k, SoraBinaryOp *out, int *left_p, int *right_p) {
  switch (k) {
    case SORA_TOK_OR:      *out = SORA_BINOP_OR;     *left_p = 1;  *right_p = 1;  return true;
    case SORA_TOK_AND:     *out = SORA_BINOP_AND;    *left_p = 2;  *right_p = 2;  return true;
    case SORA_TOK_EQ:      *out = SORA_BINOP_EQ;     *left_p = 3;  *right_p = 3;  return true;
    case SORA_TOK_NE:      *out = SORA_BINOP_NE;     *left_p = 3;  *right_p = 3;  return true;
    case SORA_TOK_LT:      *out = SORA_BINOP_LT;     *left_p = 3;  *right_p = 3;  return true;
    case SORA_TOK_LE:      *out = SORA_BINOP_LE;     *left_p = 3;  *right_p = 3;  return true;
    case SORA_TOK_GT:      *out = SORA_BINOP_GT;     *left_p = 3;  *right_p = 3;  return true;
    case SORA_TOK_GE:      *out = SORA_BINOP_GE;     *left_p = 3;  *right_p = 3;  return true;
    case SORA_TOK_PIPE:    *out = SORA_BINOP_BOR;    *left_p = 4;  *right_p = 4;  return true;
    case SORA_TOK_CARET:   *out = SORA_BINOP_BXOR;   *left_p = 5;  *right_p = 5;  return true;
    case SORA_TOK_AMP:     *out = SORA_BINOP_BAND;   *left_p = 6;  *right_p = 6;  return true;
    case SORA_TOK_SHL:     *out = SORA_BINOP_SHL;    *left_p = 7;  *right_p = 7;  return true;
    case SORA_TOK_SHR:     *out = SORA_BINOP_SHR;    *left_p = 7;  *right_p = 7;  return true;
    case SORA_TOK_CONCAT:  *out = SORA_BINOP_CONCAT; *left_p = 9;  *right_p = 8;  return true;
    case SORA_TOK_PLUS:    *out = SORA_BINOP_ADD;    *left_p = 10; *right_p = 10; return true;
    case SORA_TOK_MINUS:   *out = SORA_BINOP_SUB;    *left_p = 10; *right_p = 10; return true;
    case SORA_TOK_STAR:    *out = SORA_BINOP_MUL;    *left_p = 11; *right_p = 11; return true;
    case SORA_TOK_SLASH:   *out = SORA_BINOP_DIV;    *left_p = 11; *right_p = 11; return true;
    case SORA_TOK_PERCENT: *out = SORA_BINOP_MOD;    *left_p = 11; *right_p = 11; return true;
    case SORA_TOK_POW:     *out = SORA_BINOP_POW;    *left_p = 14; *right_p = 13; return true;
    default: return false;
  }
}

static SoraAstExpr *parse_subexpr(Parser *p, int min_prec) {
  SoraAstExpr *left;
  SoraUnaryOp uop;
  SoraBinaryOp bop;
  int lp, rp;

  if (++p->depth > SORA_AST_MAX_DEPTH) {
    set_error(p, p->cur.span.start, "nesting depth limit exceeded");
    return NULL;
  }

  if (get_unop(p->cur.kind, &uop)) {
    SoraLoc start = p->cur.span.start;
    advance_tok(p);
    {
      SoraAstExpr *operand = parse_subexpr(p, 12);
      left = alloc_expr(p, SORA_EXPR_UNARY, start);
      left->as.unary.op = uop;
      left->as.unary.operand = operand;
    }
  } else {
    left = parse_simple_expr(p);
  }

  while (!p->err.has_error && get_binop(p->cur.kind, &bop, &lp, &rp) && lp > min_prec) {
    advance_tok(p);
    {
      SoraAstExpr *right = parse_subexpr(p, rp);
      SoraAstExpr *bin = alloc_expr(p, SORA_EXPR_BINARY, left ? left->span.start : p->cur.span.start);
      bin->as.binary.op = bop;
      bin->as.binary.left = left;
      bin->as.binary.right = right;
      left = bin;
    }
  }

  p->depth--;
  return left;
}

static SoraAstExpr *parse_expr(Parser *p) {
  return parse_subexpr(p, 0);
}

/* =========================================================================
** Statement Parsing
** ========================================================================= */

static bool is_lvalue(const SoraAstExpr *e) {
  return e != NULL && (e->kind == SORA_EXPR_IDENT ||
                       e->kind == SORA_EXPR_FIELD ||
                       e->kind == SORA_EXPR_INDEX);
}

static SoraAstStmt *parse_if_stmt(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstIfBranch *branches = NULL;
  size_t count = 0;
  size_t cap = 0;
  SoraAstBlock *else_body = NULL;
  SoraAstStmt *stmt;

  advance_tok(p); /* skip 'if' */
  for (;;) {
    SoraAstIfBranch br;
    br.span.start = start;
    br.cond = parse_expr(p);
    br.body = parse_brace_block(p);
    br.span.end = p->cur.span.end;
    if (count == cap) {
      cap = cap ? cap * 2 : 4;
      branches = (SoraAstIfBranch *)realloc(branches, cap * sizeof(SoraAstIfBranch));
    }
    branches[count++] = br;
    if (p->err.has_error || !match_tok(p, SORA_TOK_ELSE)) break;
    if (match_tok(p, SORA_TOK_IF)) {
      start = p->cur.span.start;
      continue;
    }
    else_body = parse_brace_block(p);
    break;
  }

  stmt = alloc_stmt(p, SORA_STMT_IF, branches[0].span.start);
  stmt->as.if_stmt.branch_count = count;
  stmt->as.if_stmt.branches = (SoraAstIfBranch *)sora_arena_alloc(
      p->arena, count * sizeof(SoraAstIfBranch));
  memcpy(stmt->as.if_stmt.branches, branches, count * sizeof(SoraAstIfBranch));
  stmt->as.if_stmt.else_body = else_body;
  free(branches);
  return stmt;
}

static SoraAstStmt *parse_while_stmt(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_WHILE, start);
  advance_tok(p); /* skip 'while' */
  stmt->as.while_stmt.cond = parse_expr(p);
  p->loop_depth++;
  stmt->as.while_stmt.body = parse_brace_block(p);
  p->loop_depth--;
  stmt->span.end = p->cur.span.end;
  return stmt;
}

static SoraAstStmt *parse_for_stmt(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraStr first_var;
  advance_tok(p); /* skip 'for' */
  first_var = expect_ident(p);
  if (p->err.has_error) return NULL;

  if (match_tok(p, SORA_TOK_ASSIGN)) {
    SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_FOR_NUM, start);
    stmt->as.for_num.var = first_var;
    stmt->as.for_num.start = parse_expr(p);
    expect_tok(p, SORA_TOK_COMMA);
    stmt->as.for_num.limit = parse_expr(p);
    if (match_tok(p, SORA_TOK_COMMA)) {
      stmt->as.for_num.step = parse_expr(p);
    }
    p->loop_depth++;
    stmt->as.for_num.body = parse_brace_block(p);
    p->loop_depth--;
    stmt->span.end = p->cur.span.end;
    return stmt;
  }

  {
    StrVec vars = { NULL, 0, 0 };
    SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_FOR_IN, start);
    strvec_push(&vars, first_var);
    while (match_tok(p, SORA_TOK_COMMA)) {
      strvec_push(&vars, expect_ident(p));
    }
    expect_tok(p, SORA_TOK_IN);
    stmt->as.for_in.var_count = vars.count;
    stmt->as.for_in.vars = strvec_commit(p, &vars);
    parse_expr_list(p, &stmt->as.for_in.iters, &stmt->as.for_in.iter_count);
    p->loop_depth++;
    stmt->as.for_in.body = parse_brace_block(p);
    p->loop_depth--;
    stmt->span.end = p->cur.span.end;
    return stmt;
  }
}

static SoraAstStmt *parse_local_func(Parser *p, SoraLoc start, bool is_const, bool is_public) {
  SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_FUNC_DECL, start);
  SoraStr name = expect_ident(p);
  stmt->as.func_decl.is_local = true;
  stmt->as.func_decl.is_const = is_const;
  stmt->as.func_decl.is_public = is_public;
  stmt->as.func_decl.is_method = false;
  stmt->as.func_decl.name_count = 1;
  stmt->as.func_decl.name_parts = (SoraStr *)sora_arena_alloc(p->arena, sizeof(SoraStr));
  stmt->as.func_decl.name_parts[0] = name;
  stmt->as.func_decl.func = parse_func_body(p);
  stmt->span.end = p->cur.span.end;
  return stmt;
}

static SoraAstStmt *parse_var_decl(Parser *p, SoraLoc start, bool is_const, bool is_public) {
  StrVec names = { NULL, 0, 0 };
  TempVec types = { NULL, 0, 0 };
  SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_VAR_DECL, start);
  stmt->as.var_decl.is_const = is_const;
  stmt->as.var_decl.is_public = is_public;
  do {
    int name_end_line = p->cur.span.end.line;
    SoraStr name = expect_ident(p);
    SoraAstType *vtype = NULL;
    strvec_push(&names, name);
    if (!p->err.has_error &&
        p->cur.span.start.line == name_end_line &&
        can_start_type(p->cur.kind)) {
      vtype = parse_type(p);
    }
    vec_push(&types, vtype);
  } while (!p->err.has_error && match_tok(p, SORA_TOK_COMMA));
  stmt->as.var_decl.name_count = names.count;
  stmt->as.var_decl.names = strvec_commit(p, &names);
  stmt->as.var_decl.types = (SoraAstType **)vec_commit_ptrs(p, &types);
  if (is_const) {
    if (expect_tok(p, SORA_TOK_ASSIGN)) {
      parse_expr_list(p, &stmt->as.var_decl.values, &stmt->as.var_decl.value_count);
    }
  } else if (match_tok(p, SORA_TOK_ASSIGN)) {
    parse_expr_list(p, &stmt->as.var_decl.values, &stmt->as.var_decl.value_count);
  }
  stmt->span.end = p->cur.span.end;
  return stmt;
}

static SoraAstStmt *parse_func_stmt(Parser *p) {
  SoraLoc start = p->cur.span.start;
  StrVec parts = { NULL, 0, 0 };
  bool is_method = false;
  SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_FUNC_DECL, start);
  advance_tok(p); /* skip 'function' */
  strvec_push(&parts, expect_ident(p));
  while (!p->err.has_error && match_tok(p, SORA_TOK_DOT)) {
    strvec_push(&parts, expect_ident(p));
  }
  if (!p->err.has_error && match_tok(p, SORA_TOK_COLON)) {
    is_method = true;
    strvec_push(&parts, expect_ident(p));
  }
  stmt->as.func_decl.is_local = false;
  stmt->as.func_decl.is_const = false;
  stmt->as.func_decl.is_public = false;
  stmt->as.func_decl.is_method = is_method;
  stmt->as.func_decl.name_count = parts.count;
  stmt->as.func_decl.name_parts = strvec_commit(p, &parts);
  stmt->as.func_decl.func = parse_func_body(p);
  stmt->span.end = p->cur.span.end;
  return stmt;
}

static SoraAstStmt *parse_enum_stmt(Parser *p, SoraLoc start, bool is_public) {
  SoraStr name;
  SoraAstEnumItem *items = NULL;
  size_t count = 0;
  size_t cap = 0;
  SoraAstStmt *stmt;

  name = expect_ident(p);
  expect_tok(p, SORA_TOK_LBRACE);
  while (!p->err.has_error &&
         p->cur.kind != SORA_TOK_RBRACE &&
         p->cur.kind != SORA_TOK_EOF) {
    SoraAstEnumItem item;
    memset(&item, 0, sizeof(item));
    item.span.start = p->cur.span.start;
    item.name = expect_ident(p);
    if (!p->err.has_error && match_tok(p, SORA_TOK_ASSIGN)) {
      item.value = parse_expr(p);
    }
    item.span.end = p->cur.span.end;
    if (count == cap) {
      cap = cap ? cap * 2 : 8;
      items = (SoraAstEnumItem *)realloc(items, cap * sizeof(SoraAstEnumItem));
    }
    items[count++] = item;
    if (!match_tok(p, SORA_TOK_COMMA) && !match_tok(p, SORA_TOK_SEMI)) {
      /* allow newline-separated enum variants as well as comma-separated */
      if (p->cur.kind != SORA_TOK_IDENT) break;
    }
  }
  expect_tok(p, SORA_TOK_RBRACE);

  stmt = alloc_stmt(p, SORA_STMT_ENUM, start);
  stmt->as.enum_decl.is_public = is_public;
  stmt->as.enum_decl.name = name;
  stmt->as.enum_decl.item_count = count;
  if (count > 0) {
    stmt->as.enum_decl.items = (SoraAstEnumItem *)sora_arena_alloc(
        p->arena, count * sizeof(SoraAstEnumItem));
    memcpy(stmt->as.enum_decl.items, items, count * sizeof(SoraAstEnumItem));
  }
  free(items);
  stmt->span.end = p->cur.span.end;
  return stmt;
}

static SoraAstStmt *parse_match_stmt(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstExpr *subject;
  SoraAstMatchArm *arms = NULL;
  size_t count = 0;
  size_t cap = 0;
  SoraAstStmt *stmt;

  advance_tok(p); /* skip 'match' */
  subject = parse_expr(p);
  expect_tok(p, SORA_TOK_LBRACE);

  while (!p->err.has_error &&
         p->cur.kind != SORA_TOK_RBRACE &&
         p->cur.kind != SORA_TOK_EOF) {
    SoraAstMatchArm arm;
    memset(&arm, 0, sizeof(arm));
    arm.span.start = p->cur.span.start;

    if (is_wildcard_pattern(p)) {
      arm.is_wildcard = true;
      advance_tok(p); /* skip '_' */
    } else {
      parse_expr_list(p, &arm.patterns, &arm.pattern_count);
    }

    expect_tok(p, SORA_TOK_FAT_ARROW);
    if (!p->err.has_error) {
      arm.body = parse_brace_block(p);
    }
    arm.span.end = p->cur.span.end;

    if (count == cap) {
      cap = cap ? cap * 2 : 4;
      arms = (SoraAstMatchArm *)realloc(arms, cap * sizeof(SoraAstMatchArm));
    }
    arms[count++] = arm;

    /* Optional ',' or ';' between match arms */
    if (!match_tok(p, SORA_TOK_COMMA))
      match_tok(p, SORA_TOK_SEMI);
  }

  expect_tok(p, SORA_TOK_RBRACE);

  stmt = alloc_stmt(p, SORA_STMT_MATCH, start);
  stmt->as.match_stmt.subject = subject;
  stmt->as.match_stmt.arm_count = count;
  if (count > 0) {
    stmt->as.match_stmt.arms = (SoraAstMatchArm *)sora_arena_alloc(
        p->arena, count * sizeof(SoraAstMatchArm));
    memcpy(stmt->as.match_stmt.arms, arms, count * sizeof(SoraAstMatchArm));
  }
  free(arms);
  stmt->span.end = p->cur.span.end;
  return stmt;
}

static SoraAstStmt *parse_public_stmt(Parser *p) {
  SoraLoc start = p->cur.span.start;
  if (p->func_depth != 0 || p->block_depth != 0) {
    set_error(p, start, "public declaration is only allowed at module top level");
    return NULL;
  }
  advance_tok(p); /* skip 'public' */
  if (match_tok(p, SORA_TOK_LOCAL)) {
    if (match_tok(p, SORA_TOK_FUNCTION))
      return parse_local_func(p, start, false, true);
    if (match_tok(p, SORA_TOK_ENUM))
      return parse_enum_stmt(p, start, true);
    return parse_var_decl(p, start, false, true);
  }
  if (match_tok(p, SORA_TOK_CONST)) {
    if (match_tok(p, SORA_TOK_FUNCTION))
      return parse_local_func(p, start, true, true);
    return parse_var_decl(p, start, true, true);
  }
  if (match_tok(p, SORA_TOK_FUNCTION)) {
    return parse_local_func(p, start, false, true);
  }
  if (match_tok(p, SORA_TOK_ENUM)) {
    return parse_enum_stmt(p, start, true);
  }
  set_error(p, p->cur.span.start,
            "'local', 'const', 'function', or 'enum' expected after 'public'");
  return NULL;
}

static SoraAstStmt *parse_return_stmt(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_RETURN, start);
  advance_tok(p); /* skip 'return' */
  if (p->cur.kind != SORA_TOK_RBRACE &&
      p->cur.kind != SORA_TOK_EOF &&
      p->cur.kind != SORA_TOK_SEMI) {
    parse_expr_list(p, &stmt->as.ret.values, &stmt->as.ret.value_count);
  }
  stmt->span.end = p->cur.span.end;
  return stmt;
}

static bool get_compound_op(SoraTokenKind k, SoraCompoundOp *out) {
  switch (k) {
    case SORA_TOK_PLUS_EQ:    *out = SORA_COMP_ADD;    return true;
    case SORA_TOK_MINUS_EQ:   *out = SORA_COMP_SUB;    return true;
    case SORA_TOK_STAR_EQ:    *out = SORA_COMP_MUL;    return true;
    case SORA_TOK_SLASH_EQ:   *out = SORA_COMP_DIV;    return true;
    case SORA_TOK_PERCENT_EQ: *out = SORA_COMP_MOD;    return true;
    case SORA_TOK_POW_EQ:     *out = SORA_COMP_POW;    return true;
    case SORA_TOK_AMP_EQ:     *out = SORA_COMP_BAND;   return true;
    case SORA_TOK_PIPE_EQ:    *out = SORA_COMP_BOR;    return true;
    case SORA_TOK_CARET_EQ:   *out = SORA_COMP_BXOR;   return true;
    case SORA_TOK_SHL_EQ:     *out = SORA_COMP_SHL;    return true;
    case SORA_TOK_SHR_EQ:     *out = SORA_COMP_SHR;    return true;
    case SORA_TOK_CONCAT_EQ:  *out = SORA_COMP_CONCAT; return true;
    default: return false;
  }
}

static SoraAstStmt *parse_expr_stmt(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstExpr *first = parse_primary_expr(p);
  SoraCompoundOp cop;
  if (p->err.has_error || first == NULL) return NULL;

  if (first->kind == SORA_EXPR_CALL || first->kind == SORA_EXPR_METHOD_CALL) {
    SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_CALL, start);
    stmt->as.call_stmt.expr = first;
    return stmt;
  }

  /* Compound assignment statement: target <op>= value */
  if (get_compound_op(p->cur.kind, &cop)) {
    SoraAstStmt *stmt;
    if (!is_lvalue(first)) {
      set_error(p, first->span.start, "invalid compound assignment target");
      return NULL;
    }
    advance_tok(p); /* skip compound operator */
    stmt = alloc_stmt(p, SORA_STMT_COMPOUND_ASSIGN, start);
    stmt->as.compound_assign.op = cop;
    stmt->as.compound_assign.target = first;
    stmt->as.compound_assign.value = parse_expr(p);
    stmt->span.end = p->cur.span.end;
    return stmt;
  }

  /* Assignment statement */
  {
    TempVec targets = { NULL, 0, 0 };
    SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_ASSIGN, start);
    if (!is_lvalue(first)) {
      set_error(p, first->span.start, "invalid assignment target");
      return NULL;
    }
    vec_push(&targets, first);
    while (!p->err.has_error && match_tok(p, SORA_TOK_COMMA)) {
      SoraAstExpr *lhs = parse_primary_expr(p);
      if (!is_lvalue(lhs)) {
        set_error(p, lhs ? lhs->span.start : p->cur.span.start, "invalid assignment target");
        free(targets.items);
        return NULL;
      }
      vec_push(&targets, lhs);
    }
    expect_tok(p, SORA_TOK_ASSIGN);
    stmt->as.assign.target_count = targets.count;
    stmt->as.assign.targets = (SoraAstExpr **)vec_commit_ptrs(p, &targets);
    if (!p->err.has_error) {
      parse_expr_list(p, &stmt->as.assign.values, &stmt->as.assign.value_count);
    }
    stmt->span.end = p->cur.span.end;
    return stmt;
  }
}

static SoraAstStmt *parse_stmt(Parser *p, bool *is_last) {
  SoraLoc start = p->cur.span.start;
  *is_last = false;
  switch (p->cur.kind) {
    case SORA_TOK_IF:
      return parse_if_stmt(p);
    case SORA_TOK_WHILE:
      return parse_while_stmt(p);
    case SORA_TOK_FOR:
      return parse_for_stmt(p);
    case SORA_TOK_MATCH:
      return parse_match_stmt(p);
    case SORA_TOK_ENUM:
      advance_tok(p);
      return parse_enum_stmt(p, start, false);
    case SORA_TOK_LBRACE: {
      SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_BLOCK, start);
      stmt->as.block = parse_brace_block(p);
      stmt->span.end = p->cur.span.end;
      return stmt;
    }
    case SORA_TOK_FUNCTION:
      return parse_func_stmt(p);
    case SORA_TOK_LOCAL:
      advance_tok(p);
      if (match_tok(p, SORA_TOK_FUNCTION))
        return parse_local_func(p, start, false, false);
      if (match_tok(p, SORA_TOK_ENUM))
        return parse_enum_stmt(p, start, false);
      return parse_var_decl(p, start, false, false);
    case SORA_TOK_CONST:
      advance_tok(p);
      if (match_tok(p, SORA_TOK_FUNCTION))
        return parse_local_func(p, start, true, false);
      return parse_var_decl(p, start, true, false);
    case SORA_TOK_PUBLIC:
      return parse_public_stmt(p);
    case SORA_TOK_RETURN:
      *is_last = true;
      return parse_return_stmt(p);
    case SORA_TOK_BREAK: {
      SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_BREAK, start);
      if (p->loop_depth <= 0) {
        set_error(p, start, "no loop to break");
        return NULL;
      }
      advance_tok(p);
      return stmt;
    }
    case SORA_TOK_CONTINUE: {
      SoraAstStmt *stmt = alloc_stmt(p, SORA_STMT_CONTINUE, start);
      if (p->loop_depth <= 0) {
        set_error(p, start, "no loop to continue");
        return NULL;
      }
      advance_tok(p);
      return stmt;
    }
    default:
      return parse_expr_stmt(p);
  }
}

static SoraAstBlock *parse_chunk(Parser *p, SoraLoc start) {
  TempVec stmts = { NULL, 0, 0 };
  SoraAstBlock *blk;
  bool is_last = false;

  if (++p->depth > SORA_AST_MAX_DEPTH) {
    set_error(p, start, "nesting depth limit exceeded");
    return NULL;
  }

  while (!p->err.has_error && !is_last &&
         p->cur.kind != SORA_TOK_RBRACE &&
         p->cur.kind != SORA_TOK_EOF) {
    SoraAstStmt *s = parse_stmt(p, &is_last);
    if (s != NULL) vec_push(&stmts, s);
    match_tok(p, SORA_TOK_SEMI);
  }

  p->depth--;
  blk = (SoraAstBlock *)sora_arena_alloc(p->arena, sizeof(SoraAstBlock));
  blk->span.start = start;
  blk->span.end = p->cur.span.end;
  blk->count = stmts.count;
  blk->stmts = (SoraAstStmt **)vec_commit_ptrs(p, &stmts);
  return blk;
}

static SoraAstBlock *parse_brace_block(Parser *p) {
  SoraLoc start = p->cur.span.start;
  SoraAstBlock *blk = NULL;
  if (!expect_tok(p, SORA_TOK_LBRACE)) return NULL;
  p->block_depth++;
  blk = parse_chunk(p, start);
  p->block_depth--;
  expect_tok(p, SORA_TOK_RBRACE);
  if (blk != NULL) blk->span.end = p->cur.span.end;
  return blk;
}

bool sora_ast_parse(const char *source, size_t len, const char *source_name,
                    SoraAstProgram *out_program, SoraAstError *out_error) {
  Parser p;
  memset(&p, 0, sizeof(p));
  memset(out_program, 0, sizeof(*out_program));
  if (out_error != NULL) memset(out_error, 0, sizeof(*out_error));

  sora_arena_init(&out_program->arena);
  out_program->source_name = sora_arena_copy_str(
      &out_program->arena,
      source_name ? source_name : "<input>",
      source_name ? strlen(source_name) : sizeof("<input>") - 1);

  {
    SoraStr owned_src = sora_arena_copy_str(&out_program->arena, source ? source : "", len);
    p.arena = &out_program->arena;
    sora_lexer_init(&p.lex, owned_src.data, owned_src.len, p.arena);
  }
  advance_tok(&p);

  out_program->body = parse_chunk(&p, p.cur.span.start);
  if (!p.err.has_error && p.cur.kind != SORA_TOK_EOF) {
    set_error(&p, p.cur.span.start, "unexpected token '%s' at end of file",
              sora_token_kind_name(p.cur.kind));
  }

  if (p.err.has_error) {
    if (out_error != NULL) *out_error = p.err;
    return false;
  }
  return true;
}
