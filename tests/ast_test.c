/*
** Standalone unit test suite for Sora's ast/ library.
** Links ONLY against libsora_ast.a (zero VM/GC dependency).
*/

#include "ast/ast.h"
#include "ast/parser.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *path, size_t *out_len) {
  FILE *fp = fopen(path, "rb");
  long sz;
  char *buf;
  assert(fp != NULL);
  fseek(fp, 0, SEEK_END);
  sz = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  buf = (char *)malloc((size_t)sz + 1);
  assert(buf != NULL);
  assert(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
  buf[sz] = '\0';
  fclose(fp);
  *out_len = (size_t)sz;
  return buf;
}

static void assert_parse_fails(const char *code, const char *label) {
  SoraAstProgram prog;
  SoraAstError err;
  bool ok = sora_ast_parse(code, strlen(code), label, &prog, &err);
  if (ok) {
    fprintf(stderr, "Expected AST parse error for %s\n", label);
    abort();
  }
  assert(err.has_error);
  sora_ast_program_free(&prog);
}

static void test_precedence(void) {
  const char *src =
      "const a = 1 + 2 * 3\n"
      "const b = 2 ** 3 ** 4\n"
      "const c = \"x\" .. \"y\" .. \"z\"\n"
      "const d = 1 << 2 | 3 & 4 ^ 5\n"
      "const e = ~1 + 2\n";
  SoraAstProgram prog;
  SoraAstError err;
  assert(sora_ast_parse(src, strlen(src), "precedence", &prog, &err));
  assert(prog.body->count == 5);

  /* 1 + (2 * 3) */
  {
    SoraAstStmt *s = prog.body->stmts[0];
    SoraAstExpr *e = s->as.var_decl.values[0];
    assert(s->kind == SORA_STMT_VAR_DECL && s->as.var_decl.is_const);
    assert(e->kind == SORA_EXPR_BINARY && e->as.binary.op == SORA_BINOP_ADD);
    assert(e->as.binary.left->kind == SORA_EXPR_NUMBER);
    assert(e->as.binary.right->kind == SORA_EXPR_BINARY &&
           e->as.binary.right->as.binary.op == SORA_BINOP_MUL);
  }

  /* 2 ** (3 ** 4) right-associative */
  {
    SoraAstExpr *e = prog.body->stmts[1]->as.var_decl.values[0];
    assert(e->kind == SORA_EXPR_BINARY && e->as.binary.op == SORA_BINOP_POW);
    assert(e->as.binary.right->kind == SORA_EXPR_BINARY &&
           e->as.binary.right->as.binary.op == SORA_BINOP_POW);
  }

  /* "x" .. ("y" .. "z") right-associative */
  {
    SoraAstExpr *e = prog.body->stmts[2]->as.var_decl.values[0];
    assert(e->kind == SORA_EXPR_BINARY && e->as.binary.op == SORA_BINOP_CONCAT);
    assert(e->as.binary.right->kind == SORA_EXPR_BINARY &&
           e->as.binary.right->as.binary.op == SORA_BINOP_CONCAT);
  }

  /* (1 << 2) | ((3 & 4) ^ 5) */
  {
    SoraAstExpr *e = prog.body->stmts[3]->as.var_decl.values[0];
    assert(e->kind == SORA_EXPR_BINARY && e->as.binary.op == SORA_BINOP_BOR);
    assert(e->as.binary.left->kind == SORA_EXPR_BINARY &&
           e->as.binary.left->as.binary.op == SORA_BINOP_SHL);
    assert(e->as.binary.right->kind == SORA_EXPR_BINARY &&
           e->as.binary.right->as.binary.op == SORA_BINOP_BXOR);
    assert(e->as.binary.right->as.binary.left->kind == SORA_EXPR_BINARY &&
           e->as.binary.right->as.binary.left->as.binary.op == SORA_BINOP_BAND);
  }

  /* (~1) + 2 */
  {
    SoraAstExpr *e = prog.body->stmts[4]->as.var_decl.values[0];
    assert(e->kind == SORA_EXPR_BINARY && e->as.binary.op == SORA_BINOP_ADD);
    assert(e->as.binary.left->kind == SORA_EXPR_UNARY &&
           e->as.binary.left->as.unary.op == SORA_UNOP_BNOT);
  }

  sora_ast_program_free(&prog);
  puts("[PASS] ast_test: operator precedence, bitwise ops, and associativity");
}

static void test_enum_match_and_public(void) {
  const char *src =
      "public enum Flag { Read = 1 << 0, Write = 1 << 1 }\n"
      "public local count = 0\n"
      "public function handle(x) {\n"
      "  const data = match x {\n"
      "    Flag.Read => \"r\",\n"
      "    Flag.Write => \"w\",\n"
      "    _ => \"?\",\n"
      "  }\n"
      "  match x {\n"
      "    Flag.Read, Flag.Write => { count = count + 1 }\n"
      "    _ => { count = 0 }\n"
      "  }\n"
      "  return data\n"
      "}\n";
  SoraAstProgram prog;
  SoraAstError err;
  assert(sora_ast_parse(src, strlen(src), "enum_match_test", &prog, &err));
  assert(prog.body->count == 3);

  assert(prog.body->stmts[0]->kind == SORA_STMT_ENUM);
  assert(prog.body->stmts[0]->as.enum_decl.is_public);
  assert(prog.body->stmts[0]->as.enum_decl.item_count == 2);

  assert(prog.body->stmts[2]->kind == SORA_STMT_FUNC_DECL);
  {
    SoraAstBlock *body = prog.body->stmts[2]->as.func_decl.func.body;
    assert(body->stmts[0]->kind == SORA_STMT_VAR_DECL);
    assert(body->stmts[0]->as.var_decl.values[0]->kind == SORA_EXPR_MATCH);
    assert(body->stmts[0]->as.var_decl.values[0]->as.match_expr.arm_count == 3);
    assert(body->stmts[1]->kind == SORA_STMT_MATCH);
    assert(body->stmts[1]->as.match_stmt.arm_count == 2);
  }

  sora_ast_program_free(&prog);
  puts("[PASS] ast_test: enum, match stmt/expr, and public declarations");
}

static void test_type_annotations(void) {
  const char *src =
      "function test(value f64) f64 {\n"
      "  return value\n"
      "}\n"
      "const data string = \"Unknown\"\n"
      "local maybe string?\n"
      "local nums []i32 = { 1, 2, 3 }\n"
      "local cb function(f64, string?) bool = function(a f64, b string?) bool { return true }\n";
  SoraAstProgram prog;
  SoraAstError err;
  assert(sora_ast_parse(src, strlen(src), "type_annotations", &prog, &err));
  assert(prog.body->count == 5);

  /* function test(value f64) f64 */
  {
    SoraAstStmt *s = prog.body->stmts[0];
    assert(s->kind == SORA_STMT_FUNC_DECL);
    assert(s->as.func_decl.func.param_count == 1);
    assert(s->as.func_decl.func.param_types[0]->kind == SORA_TYPE_NAMED);
    assert(s->as.func_decl.func.return_type->kind == SORA_TYPE_NAMED);
  }
  /* const data string = "Unknown" */
  {
    SoraAstStmt *s = prog.body->stmts[1];
    assert(s->kind == SORA_STMT_VAR_DECL);
    assert(s->as.var_decl.types[0]->kind == SORA_TYPE_NAMED);
  }
  /* local maybe string? */
  {
    SoraAstStmt *s = prog.body->stmts[2];
    assert(s->kind == SORA_STMT_VAR_DECL);
    assert(s->as.var_decl.types[0]->kind == SORA_TYPE_OPTIONAL);
    assert(s->as.var_decl.types[0]->as.elem->kind == SORA_TYPE_NAMED);
  }
  /* local nums []i32 = { 1, 2, 3 } */
  {
    SoraAstStmt *s = prog.body->stmts[3];
    assert(s->kind == SORA_STMT_VAR_DECL);
    assert(s->as.var_decl.types[0]->kind == SORA_TYPE_ARRAY);
    assert(s->as.var_decl.types[0]->as.elem->kind == SORA_TYPE_NAMED);
  }
  /* local cb function(f64, string?) bool = ... */
  {
    SoraAstStmt *s = prog.body->stmts[4];
    assert(s->kind == SORA_STMT_VAR_DECL);
    assert(s->as.var_decl.types[0]->kind == SORA_TYPE_FUNC);
    assert(s->as.var_decl.types[0]->as.func.param_count == 2);
    assert(s->as.var_decl.types[0]->as.func.return_type->kind == SORA_TYPE_NAMED);
  }

  sora_ast_program_free(&prog);
  puts("[PASS] ast_test: Go-style type annotations (named, T?, []T, function)");
}

static void test_compound_assign(void) {
  const char *src =
      "local x = 1\n"
      "x += 2\n"
      "x **= 3\n"
      "x <<= 1\n"
      "t.s ..= \"!\"\n";
  SoraAstProgram prog;
  SoraAstError err;
  assert(sora_ast_parse(src, strlen(src), "compound_assign", &prog, &err));
  assert(prog.body->count == 5);
  assert(prog.body->stmts[1]->kind == SORA_STMT_COMPOUND_ASSIGN);
  assert(prog.body->stmts[1]->as.compound_assign.op == SORA_COMP_ADD);
  assert(prog.body->stmts[2]->kind == SORA_STMT_COMPOUND_ASSIGN);
  assert(prog.body->stmts[2]->as.compound_assign.op == SORA_COMP_POW);
  assert(prog.body->stmts[3]->kind == SORA_STMT_COMPOUND_ASSIGN);
  assert(prog.body->stmts[3]->as.compound_assign.op == SORA_COMP_SHL);
  assert(prog.body->stmts[4]->kind == SORA_STMT_COMPOUND_ASSIGN);
  assert(prog.body->stmts[4]->as.compound_assign.op == SORA_COMP_CONCAT);
  sora_ast_program_free(&prog);
  puts("[PASS] ast_test: compound assignment operators");
}

static void test_parse_all_sora_tests(void) {
  const char *files[] = {
    "tests/blocks.sora",
    "tests/bitwise.sora",
    "tests/compound.sora",
    "tests/const.sora",
    "tests/enum.sora",
    "tests/functions.sora",
    "tests/keywords.sora",
    "tests/loops.sora",
    "tests/match.sora",
    "tests/modules.sora",
    "tests/numbers.sora",
    "tests/types.sora",
    "tests/vm_gc.sora",
    "tests/modules/counter.sora"
  };
  size_t i;
  for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
    size_t len = 0;
    char *src = read_file(files[i], &len);
    SoraAstProgram prog;
    SoraAstError err;
    if (!sora_ast_parse(src, len, files[i], &prog, &err)) {
      fprintf(stderr, "AST failed on %s:%d:%d: %s\n",
              files[i], err.loc.line, err.loc.column, err.message);
      abort();
    }
    assert(prog.body != NULL && prog.body->count > 0);
    sora_ast_program_free(&prog);
    free(src);
  }
  puts("[PASS] ast_test: parsed all .sora test and module files");
}

static void test_invalid_syntax(void) {
  assert_parse_fails("if true then return 1 end", "lua if..then..end");
  assert_parse_fails("repeat { local x = 1 } until true", "removed repeat..until");
  assert_parse_fails("local x = 1 ~= 2", "removed ~= operator");
  assert_parse_fails("continue", "continue outside loop");
  assert_parse_fails("break", "break outside loop");
  assert_parse_fails("const x", "const without initializer");
  assert_parse_fails("function f() { public local x = 1 }", "public inside function");
  assert_parse_fails("if true { public enum E { A } }", "public enum inside block");
  assert_parse_fails("public x = 1", "public without decl keyword");
  assert_parse_fails("f { 1, 2 }", "unparenthesized table call");
  puts("[PASS] ast_test: rejected invalid syntax and removed Lua constructs");
}

int main(void) {
  test_precedence();
  test_enum_match_and_public();
  test_type_annotations();
  test_compound_assign();
  test_parse_all_sora_tests();
  test_invalid_syntax();
  return 0;
}
