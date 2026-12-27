/*
** Sora AST - Arena allocator & AST pretty-printer
*/

#include "ast/ast.h"

#include <stdlib.h>
#include <string.h>

#define SORA_ARENA_DEFAULT_CAP (64 * 1024)

void sora_arena_init(SoraArena *arena) {
  arena->head = NULL;
}

void *sora_arena_alloc(SoraArena *arena, size_t size) {
  size_t aligned;
  SoraArenaBlock *blk;
  if (size == 0) size = 1;
  aligned = (size + 7u) & ~(size_t)7u;
  blk = arena->head;
  if (blk == NULL || blk->used + aligned > blk->capacity) {
    size_t cap = SORA_ARENA_DEFAULT_CAP;
    if (aligned > cap) cap = aligned;
    blk = (SoraArenaBlock *)malloc(sizeof(SoraArenaBlock) + cap);
    if (blk == NULL) return NULL;
    blk->next = arena->head;
    blk->used = 0;
    blk->capacity = cap;
    arena->head = blk;
  }
  {
    void *ptr = blk->data + blk->used;
    blk->used += aligned;
    memset(ptr, 0, aligned);
    return ptr;
  }
}

SoraStr sora_arena_copy_str(SoraArena *arena, const char *s, size_t len) {
  SoraStr out;
  char *buf = (char *)sora_arena_alloc(arena, len + 1);
  if (buf == NULL) {
    out.data = "";
    out.len = 0;
    return out;
  }
  if (len > 0) memcpy(buf, s, len);
  buf[len] = '\0';
  out.data = buf;
  out.len = len;
  return out;
}

void sora_arena_free(SoraArena *arena) {
  SoraArenaBlock *blk = arena->head;
  while (blk != NULL) {
    SoraArenaBlock *next = blk->next;
    free(blk);
    blk = next;
  }
  arena->head = NULL;
}

void sora_ast_program_free(SoraAstProgram *program) {
  if (program == NULL) return;
  sora_arena_free(&program->arena);
  program->body = NULL;
}

const char *sora_unop_name(SoraUnaryOp op) {
  switch (op) {
    case SORA_UNOP_NEG:  return "-";
    case SORA_UNOP_NOT:  return "not";
    case SORA_UNOP_LEN:  return "#";
    case SORA_UNOP_BNOT: return "~";
  }
  return "?";
}

const char *sora_binop_name(SoraBinaryOp op) {
  switch (op) {
    case SORA_BINOP_ADD:    return "+";
    case SORA_BINOP_SUB:    return "-";
    case SORA_BINOP_MUL:    return "*";
    case SORA_BINOP_DIV:    return "/";
    case SORA_BINOP_MOD:    return "%";
    case SORA_BINOP_POW:    return "**";
    case SORA_BINOP_BAND:   return "&";
    case SORA_BINOP_BOR:    return "|";
    case SORA_BINOP_BXOR:   return "^";
    case SORA_BINOP_SHL:    return "<<";
    case SORA_BINOP_SHR:    return ">>";
    case SORA_BINOP_CONCAT: return "..";
    case SORA_BINOP_EQ:     return "==";
    case SORA_BINOP_NE:     return "!=";
    case SORA_BINOP_LT:     return "<";
    case SORA_BINOP_LE:     return "<=";
    case SORA_BINOP_GT:     return ">";
    case SORA_BINOP_GE:     return ">=";
    case SORA_BINOP_AND:    return "and";
    case SORA_BINOP_OR:     return "or";
  }
  return "?";
}

const char *sora_compound_op_name(SoraCompoundOp op) {
  switch (op) {
    case SORA_COMP_ADD:    return "+=";
    case SORA_COMP_SUB:    return "-=";
    case SORA_COMP_MUL:    return "*=";
    case SORA_COMP_DIV:    return "/=";
    case SORA_COMP_MOD:    return "%=";
    case SORA_COMP_POW:    return "**=";
    case SORA_COMP_BAND:   return "&=";
    case SORA_COMP_BOR:    return "|=";
    case SORA_COMP_BXOR:   return "^=";
    case SORA_COMP_SHL:    return "<<=";
    case SORA_COMP_SHR:    return ">>=";
    case SORA_COMP_CONCAT: return "..=";
  }
  return "?=";
}

/* =========================================================================
** AST Pretty-Printer
** ========================================================================= */

static void dump_indent(FILE *out, int depth) {
  int i;
  for (i = 0; i < depth; i++) fputs("  ", out);
}

static void dump_str_quoted(FILE *out, SoraStr s) {
  size_t i;
  fputc('"', out);
  for (i = 0; i < s.len; i++) {
    unsigned char c = (unsigned char)s.data[i];
    switch (c) {
      case '\n': fputs("\\n", out); break;
      case '\r': fputs("\\r", out); break;
      case '\t': fputs("\\t", out); break;
      case '\\': fputs("\\\\", out); break;
      case '"':  fputs("\\\"", out); break;
      default:
        if (c < 32 || c >= 127)
          fprintf(out, "\\x%02x", c);
        else
          fputc(c, out);
        break;
    }
  }
  fputc('"', out);
}

void sora_ast_type_dump(const SoraAstType *type, FILE *out) {
  size_t i;
  if (type == NULL || out == NULL) return;
  switch (type->kind) {
    case SORA_TYPE_NAMED:
      fwrite(type->as.name.data, 1, type->as.name.len, out);
      break;
    case SORA_TYPE_NIL:
      fputs("nil", out);
      break;
    case SORA_TYPE_ARRAY:
      fputs("[]", out);
      sora_ast_type_dump(type->as.elem, out);
      break;
    case SORA_TYPE_OPTIONAL:
      sora_ast_type_dump(type->as.elem, out);
      fputc('?', out);
      break;
    case SORA_TYPE_FUNC:
      fputs("function(", out);
      for (i = 0; i < type->as.func.param_count; i++) {
        if (i > 0) fputs(", ", out);
        sora_ast_type_dump(type->as.func.param_types[i], out);
      }
      if (type->as.func.is_vararg) {
        if (type->as.func.param_count > 0) fputs(", ", out);
        fputs("...", out);
      }
      fputc(')', out);
      if (type->as.func.return_type != NULL) {
        fputc(' ', out);
        sora_ast_type_dump(type->as.func.return_type, out);
      }
      break;
  }
}

static void dump_block(const SoraAstBlock *blk, FILE *out, int depth);
static void dump_expr(const SoraAstExpr *expr, FILE *out, int depth);

static void dump_func_body(const SoraAstFuncBody *fb, FILE *out, int depth) {
  size_t i;
  dump_indent(out, depth);
  fputs("Params(", out);
  for (i = 0; i < fb->param_count; i++) {
    if (i > 0) fputs(", ", out);
    fwrite(fb->params[i].data, 1, fb->params[i].len, out);
    if (fb->param_types != NULL && fb->param_types[i] != NULL) {
      fputc(' ', out);
      sora_ast_type_dump(fb->param_types[i], out);
    }
  }
  if (fb->is_vararg) {
    if (fb->param_count > 0) fputs(", ", out);
    fputs("...", out);
  }
  fputc(')', out);
  if (fb->return_type != NULL) {
    fputs(" -> ", out);
    sora_ast_type_dump(fb->return_type, out);
  }
  fputc('\n', out);
  dump_block(fb->body, out, depth);
}

static void dump_expr(const SoraAstExpr *expr, FILE *out, int depth) {
  size_t i;
  if (expr == NULL) {
    dump_indent(out, depth);
    fputs("<null>\n", out);
    return;
  }
  dump_indent(out, depth);
  switch (expr->kind) {
    case SORA_EXPR_NIL:
      fprintf(out, "Nil (%d:%d)\n", expr->span.start.line, expr->span.start.column);
      break;
    case SORA_EXPR_BOOL:
      fprintf(out, "Bool(%s)\n", expr->as.bool_val ? "true" : "false");
      break;
    case SORA_EXPR_NUMBER:
      fprintf(out, "Number(%.14g)\n", expr->as.number_val);
      break;
    case SORA_EXPR_STRING:
      fputs("String(", out);
      dump_str_quoted(out, expr->as.str_val);
      fputs(")\n", out);
      break;
    case SORA_EXPR_VARARG:
      fputs("Vararg(...)\n", out);
      break;
    case SORA_EXPR_IDENT:
      fputs("Ident(", out);
      fwrite(expr->as.ident.data, 1, expr->as.ident.len, out);
      fputs(")\n", out);
      break;
    case SORA_EXPR_UNARY:
      fprintf(out, "Unary(%s)\n", sora_unop_name(expr->as.unary.op));
      dump_expr(expr->as.unary.operand, out, depth + 1);
      break;
    case SORA_EXPR_BINARY:
      fprintf(out, "Binary(%s)\n", sora_binop_name(expr->as.binary.op));
      dump_expr(expr->as.binary.left, out, depth + 1);
      dump_expr(expr->as.binary.right, out, depth + 1);
      break;
    case SORA_EXPR_TABLE:
      fprintf(out, "Table(%zu fields)\n", expr->as.table.count);
      for (i = 0; i < expr->as.table.count; i++) {
        const SoraAstTableField *f = &expr->as.table.fields[i];
        dump_indent(out, depth + 1);
        if (f->kind == SORA_FIELD_LIST) {
          fputs("Item\n", out);
          dump_expr(f->value, out, depth + 2);
        } else if (f->kind == SORA_FIELD_NAME) {
          fputs("Field(", out);
          fwrite(f->name.data, 1, f->name.len, out);
          fputs(")\n", out);
          dump_expr(f->value, out, depth + 2);
        } else {
          fputs("IndexField\n", out);
          dump_expr(f->key, out, depth + 2);
          dump_expr(f->value, out, depth + 2);
        }
      }
      break;
    case SORA_EXPR_FIELD:
      fputs("FieldAccess(.", out);
      fwrite(expr->as.field_access.field.data, 1, expr->as.field_access.field.len, out);
      fputs(")\n", out);
      dump_expr(expr->as.field_access.object, out, depth + 1);
      break;
    case SORA_EXPR_INDEX:
      fputs("IndexAccess\n", out);
      dump_expr(expr->as.index_access.object, out, depth + 1);
      dump_expr(expr->as.index_access.index, out, depth + 1);
      break;
    case SORA_EXPR_CALL:
      fprintf(out, "Call(%zu args)\n", expr->as.call.arg_count);
      dump_expr(expr->as.call.callee, out, depth + 1);
      for (i = 0; i < expr->as.call.arg_count; i++)
        dump_expr(expr->as.call.args[i], out, depth + 1);
      break;
    case SORA_EXPR_METHOD_CALL:
      fputs("MethodCall(:", out);
      fwrite(expr->as.method_call.method.data, 1, expr->as.method_call.method.len, out);
      fprintf(out, ", %zu args)\n", expr->as.method_call.arg_count);
      dump_expr(expr->as.method_call.object, out, depth + 1);
      for (i = 0; i < expr->as.method_call.arg_count; i++)
        dump_expr(expr->as.method_call.args[i], out, depth + 1);
      break;
    case SORA_EXPR_FUNCTION:
      fputs("FunctionExpr\n", out);
      dump_func_body(&expr->as.func, out, depth + 1);
      break;
    case SORA_EXPR_MATCH:
      fprintf(out, "MatchExpr(%zu arms)\n", expr->as.match_expr.arm_count);
      dump_expr(expr->as.match_expr.subject, out, depth + 1);
      for (i = 0; i < expr->as.match_expr.arm_count; i++) {
        const SoraAstMatchExprArm *arm = &expr->as.match_expr.arms[i];
        size_t j;
        dump_indent(out, depth + 1);
        if (arm->is_wildcard) {
          fputs("Arm(_)\n", out);
        } else {
          fprintf(out, "Arm(%zu patterns)\n", arm->pattern_count);
          for (j = 0; j < arm->pattern_count; j++)
            dump_expr(arm->patterns[j], out, depth + 2);
        }
        dump_expr(arm->value, out, depth + 2);
      }
      break;
  }
}

static void dump_stmt(const SoraAstStmt *stmt, FILE *out, int depth) {
  size_t i;
  dump_indent(out, depth);
  switch (stmt->kind) {
    case SORA_STMT_BLOCK:
      fputs("BlockStmt\n", out);
      dump_block(stmt->as.block, out, depth + 1);
      break;
    case SORA_STMT_IF:
      fprintf(out, "IfStmt(%zu branches%s)\n",
              stmt->as.if_stmt.branch_count,
              stmt->as.if_stmt.else_body ? " + else" : "");
      for (i = 0; i < stmt->as.if_stmt.branch_count; i++) {
        dump_indent(out, depth + 1);
        fprintf(out, "%s\n", i == 0 ? "If" : "ElseIf");
        dump_expr(stmt->as.if_stmt.branches[i].cond, out, depth + 2);
        dump_block(stmt->as.if_stmt.branches[i].body, out, depth + 2);
      }
      if (stmt->as.if_stmt.else_body) {
        dump_indent(out, depth + 1);
        fputs("Else\n", out);
        dump_block(stmt->as.if_stmt.else_body, out, depth + 2);
      }
      break;
    case SORA_STMT_WHILE:
      fputs("WhileStmt\n", out);
      dump_expr(stmt->as.while_stmt.cond, out, depth + 1);
      dump_block(stmt->as.while_stmt.body, out, depth + 1);
      break;
    case SORA_STMT_FOR_NUM:
      fputs("ForNumStmt(", out);
      fwrite(stmt->as.for_num.var.data, 1, stmt->as.for_num.var.len, out);
      fputs(")\n", out);
      dump_expr(stmt->as.for_num.start, out, depth + 1);
      dump_expr(stmt->as.for_num.limit, out, depth + 1);
      if (stmt->as.for_num.step)
        dump_expr(stmt->as.for_num.step, out, depth + 1);
      dump_block(stmt->as.for_num.body, out, depth + 1);
      break;
    case SORA_STMT_FOR_IN:
      fputs("ForInStmt(", out);
      for (i = 0; i < stmt->as.for_in.var_count; i++) {
        if (i > 0) fputs(", ", out);
        fwrite(stmt->as.for_in.vars[i].data, 1, stmt->as.for_in.vars[i].len, out);
      }
      fputs(")\n", out);
      for (i = 0; i < stmt->as.for_in.iter_count; i++)
        dump_expr(stmt->as.for_in.iters[i], out, depth + 1);
      dump_block(stmt->as.for_in.body, out, depth + 1);
      break;
    case SORA_STMT_VAR_DECL:
      fprintf(out, "VarDecl(%s%s: ",
              stmt->as.var_decl.is_public ? "public " : "",
              stmt->as.var_decl.is_const ? "const" : "local");
      for (i = 0; i < stmt->as.var_decl.name_count; i++) {
        if (i > 0) fputs(", ", out);
        fwrite(stmt->as.var_decl.names[i].data, 1, stmt->as.var_decl.names[i].len, out);
        if (stmt->as.var_decl.types != NULL && stmt->as.var_decl.types[i] != NULL) {
          fputc(' ', out);
          sora_ast_type_dump(stmt->as.var_decl.types[i], out);
        }
      }
      fputs(")\n", out);
      for (i = 0; i < stmt->as.var_decl.value_count; i++)
        dump_expr(stmt->as.var_decl.values[i], out, depth + 1);
      break;
    case SORA_STMT_FUNC_DECL:
      fprintf(out, "FuncDecl(%s%s%s",
              stmt->as.func_decl.is_public ? "public " : "",
              stmt->as.func_decl.is_const ? "const " :
                (stmt->as.func_decl.is_local ? "local " : ""),
              stmt->as.func_decl.is_method ? "method " : "");
      for (i = 0; i < stmt->as.func_decl.name_count; i++) {
        if (i > 0) {
          bool is_colon = stmt->as.func_decl.is_method &&
                          (i == stmt->as.func_decl.name_count - 1);
          fputc(is_colon ? ':' : '.', out);
        }
        fwrite(stmt->as.func_decl.name_parts[i].data, 1,
               stmt->as.func_decl.name_parts[i].len, out);
      }
      fputs(")\n", out);
      dump_func_body(&stmt->as.func_decl.func, out, depth + 1);
      break;
    case SORA_STMT_ENUM:
      fprintf(out, "EnumDecl(%s", stmt->as.enum_decl.is_public ? "public " : "");
      fwrite(stmt->as.enum_decl.name.data, 1, stmt->as.enum_decl.name.len, out);
      fprintf(out, ", %zu items)\n", stmt->as.enum_decl.item_count);
      for (i = 0; i < stmt->as.enum_decl.item_count; i++) {
        const SoraAstEnumItem *it = &stmt->as.enum_decl.items[i];
        dump_indent(out, depth + 1);
        fputs("Variant(", out);
        fwrite(it->name.data, 1, it->name.len, out);
        fputs(")\n", out);
        if (it->value != NULL)
          dump_expr(it->value, out, depth + 2);
      }
      break;
    case SORA_STMT_MATCH:
      fprintf(out, "MatchStmt(%zu arms)\n", stmt->as.match_stmt.arm_count);
      dump_expr(stmt->as.match_stmt.subject, out, depth + 1);
      for (i = 0; i < stmt->as.match_stmt.arm_count; i++) {
        const SoraAstMatchArm *arm = &stmt->as.match_stmt.arms[i];
        size_t j;
        dump_indent(out, depth + 1);
        if (arm->is_wildcard) {
          fputs("Arm(_)\n", out);
        } else {
          fprintf(out, "Arm(%zu patterns)\n", arm->pattern_count);
          for (j = 0; j < arm->pattern_count; j++)
            dump_expr(arm->patterns[j], out, depth + 2);
        }
        dump_block(arm->body, out, depth + 2);
      }
      break;
    case SORA_STMT_ASSIGN:
      fprintf(out, "AssignStmt(%zu targets = %zu values)\n",
              stmt->as.assign.target_count, stmt->as.assign.value_count);
      for (i = 0; i < stmt->as.assign.target_count; i++)
        dump_expr(stmt->as.assign.targets[i], out, depth + 1);
      for (i = 0; i < stmt->as.assign.value_count; i++)
        dump_expr(stmt->as.assign.values[i], out, depth + 1);
      break;
    case SORA_STMT_COMPOUND_ASSIGN:
      fprintf(out, "CompoundAssignStmt(%s)\n",
              sora_compound_op_name(stmt->as.compound_assign.op));
      dump_expr(stmt->as.compound_assign.target, out, depth + 1);
      dump_expr(stmt->as.compound_assign.value, out, depth + 1);
      break;
    case SORA_STMT_CALL:
      fputs("CallStmt\n", out);
      dump_expr(stmt->as.call_stmt.expr, out, depth + 1);
      break;
    case SORA_STMT_RETURN:
      fprintf(out, "ReturnStmt(%zu values)\n", stmt->as.ret.value_count);
      for (i = 0; i < stmt->as.ret.value_count; i++)
        dump_expr(stmt->as.ret.values[i], out, depth + 1);
      break;
    case SORA_STMT_BREAK:
      fputs("BreakStmt\n", out);
      break;
    case SORA_STMT_CONTINUE:
      fputs("ContinueStmt\n", out);
      break;
  }
}

static void dump_block(const SoraAstBlock *blk, FILE *out, int depth) {
  size_t i;
  if (blk == NULL) return;
  dump_indent(out, depth);
  fprintf(out, "Block(%zu stmts)\n", blk->count);
  for (i = 0; i < blk->count; i++) {
    dump_stmt(blk->stmts[i], out, depth + 1);
  }
}

void sora_ast_dump(const SoraAstProgram *program, FILE *out) {
  if (program == NULL || out == NULL) return;
  fputs("Program(", out);
  fwrite(program->source_name.data, 1, program->source_name.len, out);
  fputs(")\n", out);
  dump_block(program->body, out, 1);
}
