/*
** Sora AST-to-Bytecode Compiler
** Compiles SoraAstProgram (from ast/) into VM bytecode (Proto) via codegen.c.
*/

#include <stdlib.h>
#include <string.h>

#define lparser_c
#define LUA_CORE

#include "common/sora.h"
#include "common/opcodes.h"

#include "ast/ast.h"
#include "ast/parser.h"
#include "analysis/typecheck.h"

#include "compiler/codegen.h"
#include "compiler/parser.h"

#include "vm/debug.h"
#include "vm/exec.h"
#include "vm/function.h"
#include "vm/gc.h"
#include "vm/memory.h"
#include "vm/object.h"
#include "vm/state.h"
#include "vm/string.h"
#include "vm/table.h"


#define hasmultret(k)		((k) == VCALL || (k) == VVARARG)
#define getlocvar(fs, i)	((fs)->f->locvars[(fs)->actvar[i]])
#define luaY_checklimit(fs,v,l,m)	if ((v)>(l)) errorlimit(fs,l,m)


typedef struct BlockCnt {
  struct BlockCnt *previous;  /* chain */
  int breaklist;  /* list of jumps out of this loop */
  int continuelist;  /* list of jumps to next iteration of this loop */
  lu_byte nactvar;  /* # active locals outside the breakable structure */
  lu_byte upval;  /* true if some variable in the block is an upvalue */
  lu_byte isbreakable;  /* true if `block' is a loop */
} BlockCnt;


/* Forward declarations */
static void compile_expr (LexState *ls, const SoraAstExpr *expr, expdesc *v);
static void compile_block_stmts (LexState *ls, const SoraAstBlock *blk);
static void compile_func_body (LexState *ls, const SoraAstFuncBody *fb,
                               expdesc *e, int needself, int line, int endline);


static void set_line (LexState *ls, int line) {
  if (line > 0) {
    ls->linenumber = line;
    ls->lastline = line;
  }
}


void luaX_syntaxerror (LexState *ls, const char *msg) {
  char buff[LUA_IDSIZE];
  luaO_chunkid(buff, getstr(ls->source), LUA_IDSIZE);
  if (ls->ast != NULL) {
    sora_ast_program_free(ls->ast);
    ls->ast = NULL;
  }
  luaO_pushfstring(ls->L, "%s:%d: %s", buff, ls->linenumber, msg);
  luaD_throw(ls->L, LUA_ERRSYNTAX);
}


static void errorlimit (FuncState *fs, int limit, const char *what) {
  const char *msg = (fs->f->linedefined == 0) ?
    luaO_pushfstring(fs->L, "main function has more than %d %s", limit, what) :
    luaO_pushfstring(fs->L, "function at line %d has more than %d %s",
                            fs->f->linedefined, limit, what);
  luaX_syntaxerror(fs->ls, msg);
}


static TString *intern_str (LexState *ls, const char *str, size_t l) {
  lua_State *L = ls->L;
  TString *ts = luaS_newlstr(L, str, l);
  TValue *o = luaH_setstr(L, ls->fs->h, ts);  /* anchor against GC */
  if (ttisnil(o)) {
    setbvalue(o, 1);
    luaC_checkGC(L);
  }
  return ts;
}


static TString *intern_sora_str (LexState *ls, SoraStr s) {
  return intern_str(ls, s.data, s.len);
}


static void init_exp (expdesc *e, expkind k, int i) {
  e->f = e->t = NO_JUMP;
  e->k = k;
  e->u.s.info = i;
}


static void codestring (LexState *ls, expdesc *e, TString *s) {
  init_exp(e, VK, luaK_stringK(ls->fs, s));
}


/* =========================================================================
** Local variables, upvalues, and scopes
** ========================================================================= */

static int registerlocalvar (LexState *ls, TString *varname) {
  FuncState *fs = ls->fs;
  Proto *f = fs->f;
  int oldsize = f->sizelocvars;
  luaM_growvector(ls->L, f->locvars, fs->nlocvars, f->sizelocvars,
                  LocVar, SHRT_MAX, "too many local variables");
  while (oldsize < f->sizelocvars) f->locvars[oldsize++].varname = NULL;
  f->locvars[fs->nlocvars].varname = varname;
  luaC_objbarrier(ls->L, f, varname);
  return fs->nlocvars++;
}


static void new_localvar_attr (LexState *ls, TString *name, int n,
                               int isconst, int ispublic) {
  FuncState *fs = ls->fs;
  luaY_checklimit(fs, fs->nactvar + n + 1, LUAI_MAXVARS, "local variables");
  fs->actvar[fs->nactvar + n] = cast(unsigned short, registerlocalvar(ls, name));
  fs->actvar_const[fs->nactvar + n] = cast_byte(isconst);
  fs->actvar_public[fs->nactvar + n] = cast_byte(ispublic);
}


static void new_localvar (LexState *ls, TString *name, int n) {
  new_localvar_attr(ls, name, n, 0, 0);
}


#define new_localvarliteral(ls,v,n) \
  new_localvar(ls, intern_str(ls, "" v, (sizeof(v)/sizeof(char))-1), n)


static void adjustlocalvars (LexState *ls, int nvars) {
  FuncState *fs = ls->fs;
  fs->nactvar = cast_byte(fs->nactvar + nvars);
  for (; nvars; nvars--) {
    getlocvar(fs, fs->nactvar - nvars).startpc = fs->pc;
  }
}


static void removevars (LexState *ls, int tolevel) {
  FuncState *fs = ls->fs;
  while (fs->nactvar > tolevel)
    getlocvar(fs, --fs->nactvar).endpc = fs->pc;
}


static int indexupvalue (FuncState *fs, TString *name, expdesc *v) {
  int i;
  Proto *f = fs->f;
  int oldsize = f->sizeupvalues;
  for (i = 0; i < f->nups; i++) {
    if (fs->upvalues[i].k == v->k && fs->upvalues[i].info == v->u.s.info) {
      lua_assert(f->upvalues[i] == name);
      return i;
    }
  }
  luaY_checklimit(fs, f->nups + 1, LUAI_MAXUPVALUES, "upvalues");
  luaM_growvector(fs->L, f->upvalues, f->nups, f->sizeupvalues,
                  TString *, MAX_INT, "");
  while (oldsize < f->sizeupvalues) f->upvalues[oldsize++] = NULL;
  f->upvalues[f->nups] = name;
  luaC_objbarrier(fs->L, f, name);
  lua_assert(v->k == VLOCAL || v->k == VUPVAL);
  fs->upvalues[f->nups].k = cast_byte(v->k);
  fs->upvalues[f->nups].info = cast_byte(v->u.s.info);
  if (v->k == VLOCAL) {
    fs->upvalues[f->nups].isconst = fs->prev->actvar_const[v->u.s.info];
    fs->upvalues[f->nups].ispublic = fs->prev->actvar_public[v->u.s.info];
  }
  else {
    fs->upvalues[f->nups].isconst = fs->prev->upvalues[v->u.s.info].isconst;
    fs->upvalues[f->nups].ispublic = fs->prev->upvalues[v->u.s.info].ispublic;
  }
  return f->nups++;
}


static int searchvar (FuncState *fs, TString *n) {
  int i;
  for (i = fs->nactvar - 1; i >= 0; i--) {
    if (n == getlocvar(fs, i).varname)
      return i;
  }
  return -1;
}


static void markupval (FuncState *fs, int level) {
  BlockCnt *bl = fs->bl;
  while (bl && bl->nactvar > level) bl = bl->previous;
  if (bl) bl->upval = 1;
}


static int singlevaraux (FuncState *fs, TString *n, expdesc *var, int base) {
  if (fs == NULL) {
    init_exp(var, VGLOBAL, NO_REG);
    return VGLOBAL;
  }
  else {
    int v = searchvar(fs, n);
    if (v >= 0) {
      init_exp(var, VLOCAL, v);
      if (!base)
        markupval(fs, v);
      return VLOCAL;
    }
    else {
      if (singlevaraux(fs->prev, n, var, 0) == VGLOBAL)
        return VGLOBAL;
      var->u.s.info = indexupvalue(fs, n, var);
      var->k = VUPVAL;
      return VUPVAL;
    }
  }
}


static void resolve_var (LexState *ls, TString *varname, expdesc *var) {
  FuncState *fs = ls->fs;
  if (singlevaraux(fs, varname, var, 1) == VGLOBAL)
    var->u.s.info = luaK_stringK(fs, varname);
}


static void adjust_assign (LexState *ls, int nvars, int nexps, expdesc *e) {
  FuncState *fs = ls->fs;
  int extra = nvars - nexps;
  if (hasmultret(e->k)) {
    extra++;
    if (extra < 0) extra = 0;
    luaK_setreturns(fs, e, extra);
    if (extra > 1) luaK_reserveregs(fs, extra - 1);
  }
  else {
    if (e->k != VVOID) luaK_exp2nextreg(fs, e);
    if (extra > 0) {
      int reg = fs->freereg;
      luaK_reserveregs(fs, extra);
      luaK_nil(fs, reg, extra);
    }
  }
}


static void enterblock (FuncState *fs, BlockCnt *bl, lu_byte isbreakable) {
  bl->breaklist = NO_JUMP;
  bl->continuelist = NO_JUMP;
  bl->isbreakable = isbreakable;
  bl->nactvar = fs->nactvar;
  bl->upval = 0;
  bl->previous = fs->bl;
  fs->bl = bl;
  lua_assert(fs->freereg == fs->nactvar);
}


static void leaveblock (FuncState *fs) {
  BlockCnt *bl = fs->bl;
  fs->bl = bl->previous;
  removevars(fs->ls, bl->nactvar);
  if (bl->upval)
    luaK_codeABC(fs, OP_CLOSE, bl->nactvar, 0, 0);
  lua_assert(!bl->isbreakable || !bl->upval);
  lua_assert(bl->nactvar == fs->nactvar);
  fs->freereg = fs->nactvar;
  luaK_patchtohere(fs, bl->breaklist);
}


static void pushclosure (LexState *ls, FuncState *func, expdesc *v) {
  FuncState *fs = ls->fs;
  Proto *f = fs->f;
  int oldsize = f->sizep;
  int i;
  luaM_growvector(ls->L, f->p, fs->np, f->sizep, Proto *,
                  MAXARG_Bx, "constant table overflow");
  while (oldsize < f->sizep) f->p[oldsize++] = NULL;
  f->p[fs->np++] = func->f;
  luaC_objbarrier(ls->L, f, func->f);
  init_exp(v, VRELOCABLE, luaK_codeABx(fs, OP_CLOSURE, 0, fs->np - 1));
  for (i = 0; i < func->f->nups; i++) {
    OpCode o = (func->upvalues[i].k == VLOCAL) ? OP_MOVE : OP_GETUPVAL;
    luaK_codeABC(fs, o, 0, func->upvalues[i].info, 0);
  }
}


static void open_func (LexState *ls, FuncState *fs) {
  lua_State *L = ls->L;
  Proto *f = luaF_newproto(L);
  fs->f = f;
  fs->prev = ls->fs;
  fs->ls = ls;
  fs->L = L;
  ls->fs = fs;
  fs->pc = 0;
  fs->lasttarget = -1;
  fs->jpc = NO_JUMP;
  fs->freereg = 0;
  fs->nk = 0;
  fs->np = 0;
  fs->exports_reg = -1;
  fs->nlocvars = 0;
  fs->nactvar = 0;
  fs->bl = NULL;
  f->source = ls->source;
  f->maxstacksize = 2;
  fs->h = luaH_new(L, 0, 0);
  sethvalue2s(L, L->top, fs->h);
  incr_top(L);
  setptvalue2s(L, L->top, f);
  incr_top(L);
}


static void close_func (LexState *ls) {
  lua_State *L = ls->L;
  FuncState *fs = ls->fs;
  Proto *f = fs->f;
  removevars(ls, 0);
  if (fs->exports_reg >= 0)
    luaK_ret(fs, fs->exports_reg, 1);
  else
    luaK_ret(fs, 0, 0);
  luaM_reallocvector(L, f->code, f->sizecode, fs->pc, Instruction);
  f->sizecode = fs->pc;
  luaM_reallocvector(L, f->lineinfo, f->sizelineinfo, fs->pc, int);
  f->sizelineinfo = fs->pc;
  luaM_reallocvector(L, f->k, f->sizek, fs->nk, TValue);
  f->sizek = fs->nk;
  luaM_reallocvector(L, f->p, f->sizep, fs->np, Proto *);
  f->sizep = fs->np;
  luaM_reallocvector(L, f->locvars, f->sizelocvars, fs->nlocvars, LocVar);
  f->sizelocvars = fs->nlocvars;
  luaM_reallocvector(L, f->upvalues, f->sizeupvalues, f->nups, TString *);
  f->sizeupvalues = f->nups;
  lua_assert(luaG_checkcode(f));
  lua_assert(fs->bl == NULL);
  ls->fs = fs->prev;
  L->top -= 2;
}


/* =========================================================================
** Module Exports & Const Checking
** ========================================================================= */

static int ensure_exports_table (LexState *ls) {
  FuncState *fs = ls->fs;
  if (fs->exports_reg < 0) {
    int reg = fs->freereg;
    new_localvarliteral(ls, "(exports)", 0);
    luaK_reserveregs(fs, 1);
    adjustlocalvars(ls, 1);
    luaK_codeABC(fs, OP_NEWTABLE, reg, 0, 0);
    fs->exports_reg = reg;
  }
  return fs->exports_reg;
}


static void export_local (LexState *ls, int var_reg) {
  FuncState *fs = ls->fs;
  int savereg = fs->freereg;
  expdesc key;
  int rkkey;
  codestring(ls, &key, getlocvar(fs, var_reg).varname);
  rkkey = luaK_exp2RK(fs, &key);
  luaK_codeABC(fs, OP_SETTABLE, fs->exports_reg, rkkey, var_reg);
  fs->freereg = savereg;
}


static void check_assignable (LexState *ls, const expdesc *v) {
  FuncState *fs = ls->fs;
  if ((v->k == VLOCAL && fs->actvar_const[v->u.s.info]) ||
      (v->k == VUPVAL && fs->upvalues[v->u.s.info].isconst)) {
    luaX_syntaxerror(ls, "cannot assign to constant variable");
  }
}


static void sync_public_var (LexState *ls, const expdesc *v) {
  FuncState *fs = ls->fs;
  TString *varname = NULL;
  if (v->k == VLOCAL && fs->actvar_public[v->u.s.info]) {
    varname = getlocvar(fs, v->u.s.info).varname;
  }
  else if (v->k == VUPVAL && fs->upvalues[v->u.s.info].ispublic) {
    varname = fs->f->upvalues[v->u.s.info];
  }
  if (varname != NULL) {
    int savereg = fs->freereg;
    expdesc tbl, key, val;
    TString *expname = intern_str(ls, "(exports)", sizeof("(exports)") - 1);
    int k = singlevaraux(fs, expname, &tbl, 1);
    int rkkey, rkval;
    lua_assert(k == VLOCAL || k == VUPVAL);
    (void)k;
    luaK_exp2anyreg(fs, &tbl);
    codestring(ls, &key, varname);
    val = *v;
    rkkey = luaK_exp2RK(fs, &key);
    rkval = luaK_exp2RK(fs, &val);
    luaK_codeABC(fs, OP_SETTABLE, tbl.u.s.info, rkkey, rkval);
    fs->freereg = savereg;
  }
}


/* =========================================================================
** Expression Lowering
** ========================================================================= */

static int compile_expr_list (LexState *ls, SoraAstExpr *const *exprs,
                              size_t count, expdesc *v) {
  size_t i;
  lua_assert(count > 0);
  compile_expr(ls, exprs[0], v);
  for (i = 1; i < count; i++) {
    luaK_exp2nextreg(ls->fs, v);
    compile_expr(ls, exprs[i], v);
  }
  return cast_int(count);
}


static UnOpr map_unop (SoraUnaryOp op) {
  switch (op) {
    case SORA_UNOP_NEG:  return OPR_MINUS;
    case SORA_UNOP_NOT:  return OPR_NOT;
    case SORA_UNOP_LEN:  return OPR_LEN;
    case SORA_UNOP_BNOT: return OPR_BNOT;
  }
  return OPR_NOUNOPR;
}


static BinOpr map_binop (SoraBinaryOp op) {
  switch (op) {
    case SORA_BINOP_ADD:    return OPR_ADD;
    case SORA_BINOP_SUB:    return OPR_SUB;
    case SORA_BINOP_MUL:    return OPR_MUL;
    case SORA_BINOP_DIV:    return OPR_DIV;
    case SORA_BINOP_MOD:    return OPR_MOD;
    case SORA_BINOP_POW:    return OPR_POW;
    case SORA_BINOP_BAND:   return OPR_BAND;
    case SORA_BINOP_BOR:    return OPR_BOR;
    case SORA_BINOP_BXOR:   return OPR_BXOR;
    case SORA_BINOP_SHL:    return OPR_SHL;
    case SORA_BINOP_SHR:    return OPR_SHR;
    case SORA_BINOP_CONCAT: return OPR_CONCAT;
    case SORA_BINOP_EQ:     return OPR_EQ;
    case SORA_BINOP_NE:     return OPR_NE;
    case SORA_BINOP_LT:     return OPR_LT;
    case SORA_BINOP_LE:     return OPR_LE;
    case SORA_BINOP_GT:     return OPR_GT;
    case SORA_BINOP_GE:     return OPR_GE;
    case SORA_BINOP_AND:    return OPR_AND;
    case SORA_BINOP_OR:     return OPR_OR;
  }
  return OPR_NOBINOPR;
}


struct ConsControl {
  expdesc v;
  expdesc *t;
  int nh;
  int na;
  int tostore;
};


static void closelistfield (FuncState *fs, struct ConsControl *cc) {
  if (cc->v.k == VVOID) return;
  luaK_exp2nextreg(fs, &cc->v);
  cc->v.k = VVOID;
  if (cc->tostore == LFIELDS_PER_FLUSH) {
    luaK_setlist(fs, cc->t->u.s.info, cc->na, cc->tostore);
    cc->tostore = 0;
  }
}


static void lastlistfield (FuncState *fs, struct ConsControl *cc) {
  if (cc->tostore == 0) return;
  if (hasmultret(cc->v.k)) {
    luaK_setmultret(fs, &cc->v);
    luaK_setlist(fs, cc->t->u.s.info, cc->na, LUA_MULTRET);
    cc->na--;
  }
  else {
    if (cc->v.k != VVOID)
      luaK_exp2nextreg(fs, &cc->v);
    luaK_setlist(fs, cc->t->u.s.info, cc->na, cc->tostore);
  }
}


static void compile_table (LexState *ls, const SoraAstExpr *expr, expdesc *t) {
  FuncState *fs = ls->fs;
  int pc = luaK_codeABC(fs, OP_NEWTABLE, 0, 0, 0);
  struct ConsControl cc;
  size_t i;
  cc.na = cc.nh = cc.tostore = 0;
  cc.t = t;
  init_exp(t, VRELOCABLE, pc);
  init_exp(&cc.v, VVOID, 0);
  luaK_exp2nextreg(fs, t);
  for (i = 0; i < expr->as.table.count; i++) {
    const SoraAstTableField *f = &expr->as.table.fields[i];
    closelistfield(fs, &cc);
    set_line(ls, f->span.start.line);
    if (f->kind == SORA_FIELD_LIST) {
      compile_expr(ls, f->value, &cc.v);
      luaY_checklimit(fs, cc.na, MAX_INT, "items in a constructor");
      cc.na++;
      cc.tostore++;
    }
    else {
      int reg = fs->freereg;
      expdesc key, val;
      int rkkey;
      if (f->kind == SORA_FIELD_NAME) {
        luaY_checklimit(fs, cc.nh, MAX_INT, "items in a constructor");
        codestring(ls, &key, intern_sora_str(ls, f->name));
      }
      else {
        compile_expr(ls, f->key, &key);
        luaK_exp2val(fs, &key);
      }
      cc.nh++;
      rkkey = luaK_exp2RK(fs, &key);
      compile_expr(ls, f->value, &val);
      luaK_codeABC(fs, OP_SETTABLE, cc.t->u.s.info, rkkey, luaK_exp2RK(fs, &val));
      fs->freereg = reg;
    }
  }
  lastlistfield(fs, &cc);
  SETARG_B(fs->f->code[pc], luaO_int2fb(cc.na));
  SETARG_C(fs->f->code[pc], luaO_int2fb(cc.nh));
}


static void compile_call_args (LexState *ls, expdesc *f,
                               SoraAstExpr *const *argv, size_t argc, int line) {
  FuncState *fs = ls->fs;
  expdesc args;
  int base, nparams;
  if (argc == 0) {
    args.k = VVOID;
  }
  else {
    compile_expr_list(ls, argv, argc, &args);
    luaK_setmultret(fs, &args);
  }
  lua_assert(f->k == VNONRELOC);
  base = f->u.s.info;
  if (hasmultret(args.k))
    nparams = LUA_MULTRET;
  else {
    if (args.k != VVOID)
      luaK_exp2nextreg(fs, &args);
    nparams = fs->freereg - (base + 1);
  }
  init_exp(f, VCALL, luaK_codeABC(fs, OP_CALL, base, nparams + 1, 2));
  luaK_fixline(fs, line);
  fs->freereg = base + 1;
}


static void compile_match_expr (LexState *ls, const SoraAstExpr *expr, expdesc *v) {
  FuncState *fs = ls->fs;
  int res_reg, subj_reg, work_reg;
  int end_jumps = NO_JUMP;
  int has_wildcard = 0;
  expdesc sv;
  size_t a;

  for (a = 0; a < expr->as.match_expr.arm_count; a++) {
    if (expr->as.match_expr.arms[a].is_wildcard) {
      has_wildcard = 1;
      break;
    }
  }

  res_reg = fs->freereg;
  luaK_reserveregs(fs, 1);
  if (!has_wildcard) {
    luaK_nil(fs, res_reg, 1);  /* default to nil if no arm matches */
  }

  subj_reg = fs->freereg;
  compile_expr(ls, expr->as.match_expr.subject, &sv);
  luaK_exp2nextreg(fs, &sv);
  work_reg = fs->freereg;

  for (a = 0; a < expr->as.match_expr.arm_count; a++) {
    const SoraAstMatchExprArm *arm = &expr->as.match_expr.arms[a];
    int is_last_arm = (a + 1 == expr->as.match_expr.arm_count);
    set_line(ls, arm->span.start.line);

    if (arm->is_wildcard) {
      expdesc dst, val;
      init_exp(&dst, VLOCAL, res_reg);
      compile_expr(ls, arm->value, &val);
      luaK_storevar(fs, &dst, &val);
      fs->freereg = work_reg;
      if (!is_last_arm) {
        luaK_concat(fs, &end_jumps, luaK_jump(fs));
      }
    }
    else {
      int hit_jumps = NO_JUMP;
      int miss_jump = NO_JUMP;
      size_t p;
      for (p = 0; p < arm->pattern_count; p++) {
        expdesc rhs;
        int rkpat;
        compile_expr(ls, arm->patterns[p], &rhs);
        rkpat = luaK_exp2RK(fs, &rhs);
        if (p + 1 < arm->pattern_count) {
          luaK_codeABC(fs, OP_EQ, 1, subj_reg, rkpat);
          luaK_concat(fs, &hit_jumps, luaK_jump(fs));
        }
        else {
          luaK_codeABC(fs, OP_EQ, 0, subj_reg, rkpat);
          miss_jump = luaK_jump(fs);
        }
        fs->freereg = work_reg;
      }
      luaK_patchtohere(fs, hit_jumps);
      {
        expdesc dst, val;
        init_exp(&dst, VLOCAL, res_reg);
        compile_expr(ls, arm->value, &val);
        luaK_storevar(fs, &dst, &val);
        fs->freereg = work_reg;
      }
      if (!is_last_arm) {
        luaK_concat(fs, &end_jumps, luaK_jump(fs));
      }
      luaK_patchtohere(fs, miss_jump);
    }
  }

  luaK_patchtohere(fs, end_jumps);
  fs->freereg = res_reg + 1;
  init_exp(v, VNONRELOC, res_reg);
}


static void compile_expr (LexState *ls, const SoraAstExpr *expr, expdesc *v) {
  FuncState *fs = ls->fs;
  set_line(ls, expr->span.start.line);
  switch (expr->kind) {
    case SORA_EXPR_NIL:
      init_exp(v, VNIL, 0);
      break;
    case SORA_EXPR_BOOL:
      init_exp(v, expr->as.bool_val ? VTRUE : VFALSE, 0);
      break;
    case SORA_EXPR_NUMBER:
      init_exp(v, VKNUM, 0);
      v->u.nval = expr->as.number_val;
      break;
    case SORA_EXPR_STRING:
      codestring(ls, v, intern_sora_str(ls, expr->as.str_val));
      break;
    case SORA_EXPR_VARARG:
      if (!fs->f->is_vararg)
        luaX_syntaxerror(ls, "cannot use " LUA_QL("...") " outside a vararg function");
      fs->f->is_vararg &= ~VARARG_NEEDSARG;
      init_exp(v, VVARARG, luaK_codeABC(fs, OP_VARARG, 0, 1, 0));
      break;
    case SORA_EXPR_IDENT:
      resolve_var(ls, intern_sora_str(ls, expr->as.ident), v);
      break;
    case SORA_EXPR_UNARY:
      compile_expr(ls, expr->as.unary.operand, v);
      luaK_prefix(fs, map_unop(expr->as.unary.op), v);
      break;
    case SORA_EXPR_BINARY: {
      BinOpr op = map_binop(expr->as.binary.op);
      expdesc v2;
      compile_expr(ls, expr->as.binary.left, v);
      luaK_infix(fs, op, v);
      compile_expr(ls, expr->as.binary.right, &v2);
      luaK_posfix(fs, op, v, &v2);
      break;
    }
    case SORA_EXPR_TABLE:
      compile_table(ls, expr, v);
      break;
    case SORA_EXPR_FIELD: {
      expdesc key;
      compile_expr(ls, expr->as.field_access.object, v);
      luaK_exp2anyreg(fs, v);
      codestring(ls, &key, intern_sora_str(ls, expr->as.field_access.field));
      luaK_indexed(fs, v, &key);
      break;
    }
    case SORA_EXPR_INDEX: {
      expdesc key;
      compile_expr(ls, expr->as.index_access.object, v);
      luaK_exp2anyreg(fs, v);
      compile_expr(ls, expr->as.index_access.index, &key);
      luaK_exp2val(fs, &key);
      luaK_indexed(fs, v, &key);
      break;
    }
    case SORA_EXPR_CALL:
      compile_expr(ls, expr->as.call.callee, v);
      luaK_exp2nextreg(fs, v);
      compile_call_args(ls, v, expr->as.call.args, expr->as.call.arg_count,
                        expr->span.start.line);
      break;
    case SORA_EXPR_METHOD_CALL: {
      expdesc key;
      compile_expr(ls, expr->as.method_call.object, v);
      codestring(ls, &key, intern_sora_str(ls, expr->as.method_call.method));
      luaK_self(fs, v, &key);
      compile_call_args(ls, v, expr->as.method_call.args,
                        expr->as.method_call.arg_count, expr->span.start.line);
      break;
    }
    case SORA_EXPR_FUNCTION:
      compile_func_body(ls, &expr->as.func, v, 0,
                        expr->span.start.line, expr->span.end.line);
      break;
    case SORA_EXPR_MATCH:
      compile_match_expr(ls, expr, v);
      break;
  }
}


static int compile_cond (LexState *ls, const SoraAstExpr *expr) {
  expdesc v;
  compile_expr(ls, expr, &v);
  if (v.k == VNIL) v.k = VFALSE;
  luaK_goiftrue(ls->fs, &v);
  return v.f;
}


static void compile_func_body (LexState *ls, const SoraAstFuncBody *fb,
                               expdesc *e, int needself, int line, int endline) {
  FuncState new_fs;
  size_t i;
  int nparams = 0;
  open_func(ls, &new_fs);
  new_fs.f->linedefined = line;
  if (needself) {
    new_localvarliteral(ls, "self", 0);
    adjustlocalvars(ls, 1);
  }
  new_fs.f->is_vararg = 0;
  for (i = 0; i < fb->param_count; i++) {
    new_localvar(ls, intern_sora_str(ls, fb->params[i]), nparams++);
  }
  if (fb->is_vararg) {
#if defined(LUA_COMPAT_VARARG)
    new_localvarliteral(ls, "arg", nparams++);
    new_fs.f->is_vararg = VARARG_HASARG | VARARG_NEEDSARG;
#endif
    new_fs.f->is_vararg |= VARARG_ISVARARG;
  }
  adjustlocalvars(ls, nparams);
  new_fs.f->numparams = cast_byte(new_fs.nactvar - (new_fs.f->is_vararg & VARARG_HASARG));
  luaK_reserveregs(&new_fs, new_fs.nactvar);
  compile_block_stmts(ls, fb->body);
  new_fs.f->lastlinedefined = endline;
  close_func(ls);
  pushclosure(ls, &new_fs, e);
}


/* =========================================================================
** Statement Lowering
** ========================================================================= */

static void compile_scoped_block (LexState *ls, const SoraAstBlock *blk) {
  FuncState *fs = ls->fs;
  BlockCnt bl;
  enterblock(fs, &bl, 0);
  compile_block_stmts(ls, blk);
  lua_assert(bl.breaklist == NO_JUMP);
  lua_assert(bl.continuelist == NO_JUMP);
  leaveblock(fs);
}


static void compile_break (LexState *ls) {
  FuncState *fs = ls->fs;
  BlockCnt *bl = fs->bl;
  int upval = 0;
  while (bl && !bl->isbreakable) {
    upval |= bl->upval;
    bl = bl->previous;
  }
  if (!bl)
    luaX_syntaxerror(ls, "no loop to break");
  if (upval)
    luaK_codeABC(fs, OP_CLOSE, bl->nactvar, 0, 0);
  luaK_concat(fs, &bl->breaklist, luaK_jump(fs));
}


static void compile_continue (LexState *ls) {
  FuncState *fs = ls->fs;
  BlockCnt *bl = fs->bl;
  int upval = 0;
  while (bl && !bl->isbreakable) {
    upval |= bl->upval;
    bl = bl->previous;
  }
  if (!bl)
    luaX_syntaxerror(ls, "no loop to continue");
  if (upval)
    luaK_codeABC(fs, OP_CLOSE, bl->nactvar, 0, 0);
  luaK_concat(fs, &bl->continuelist, luaK_jump(fs));
}


static void compile_if (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  int escapelist = NO_JUMP;
  int flist = NO_JUMP;
  size_t i;
  for (i = 0; i < stmt->as.if_stmt.branch_count; i++) {
    const SoraAstIfBranch *br = &stmt->as.if_stmt.branches[i];
    if (i > 0) {
      luaK_concat(fs, &escapelist, luaK_jump(fs));
      luaK_patchtohere(fs, flist);
    }
    set_line(ls, br->span.start.line);
    flist = compile_cond(ls, br->cond);
    compile_scoped_block(ls, br->body);
  }
  if (stmt->as.if_stmt.else_body != NULL) {
    luaK_concat(fs, &escapelist, luaK_jump(fs));
    luaK_patchtohere(fs, flist);
    compile_scoped_block(ls, stmt->as.if_stmt.else_body);
  }
  else {
    luaK_concat(fs, &escapelist, flist);
  }
  luaK_patchtohere(fs, escapelist);
}


static void compile_while (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  int whileinit = luaK_getlabel(fs);
  int condexit = compile_cond(ls, stmt->as.while_stmt.cond);
  BlockCnt bl, body_bl;
  enterblock(fs, &bl, 1);
  enterblock(fs, &body_bl, 0);
  compile_block_stmts(ls, stmt->as.while_stmt.body);
  lua_assert(body_bl.breaklist == NO_JUMP);
  lua_assert(body_bl.continuelist == NO_JUMP);
  luaK_patchtohere(fs, bl.continuelist);
  leaveblock(fs);
  luaK_patchlist(fs, luaK_jump(fs), whileinit);
  leaveblock(fs);
  luaK_patchtohere(fs, condexit);
}


static void compile_for_body (LexState *ls, int base, int line, int nvars,
                              int isnum, const SoraAstBlock *body) {
  BlockCnt bl;
  FuncState *fs = ls->fs;
  int prep, endfor;
  adjustlocalvars(ls, 3);
  prep = isnum ? luaK_codeAsBx(fs, OP_FORPREP, base, NO_JUMP) : luaK_jump(fs);
  enterblock(fs, &bl, 0);
  adjustlocalvars(ls, nvars);
  luaK_reserveregs(fs, nvars);
  compile_scoped_block(ls, body);
  luaK_patchtohere(fs, bl.previous->continuelist);
  leaveblock(fs);
  luaK_patchtohere(fs, prep);
  endfor = isnum ? luaK_codeAsBx(fs, OP_FORLOOP, base, NO_JUMP) :
                   luaK_codeABC(fs, OP_TFORLOOP, base, 0, nvars);
  luaK_fixline(fs, line);
  luaK_patchlist(fs, (isnum ? endfor : luaK_jump(fs)), prep + 1);
}


static void compile_for_num (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  BlockCnt bl;
  int base;
  expdesc e;
  enterblock(fs, &bl, 1);
  base = fs->freereg;
  new_localvarliteral(ls, "(for index)", 0);
  new_localvarliteral(ls, "(for limit)", 1);
  new_localvarliteral(ls, "(for step)", 2);
  new_localvar(ls, intern_sora_str(ls, stmt->as.for_num.var), 3);
  compile_expr(ls, stmt->as.for_num.start, &e);
  luaK_exp2nextreg(fs, &e);
  compile_expr(ls, stmt->as.for_num.limit, &e);
  luaK_exp2nextreg(fs, &e);
  if (stmt->as.for_num.step != NULL) {
    compile_expr(ls, stmt->as.for_num.step, &e);
    luaK_exp2nextreg(fs, &e);
  }
  else {
    luaK_codeABx(fs, OP_LOADK, fs->freereg, luaK_numberK(fs, 1));
    luaK_reserveregs(fs, 1);
  }
  compile_for_body(ls, base, stmt->span.start.line, 1, 1, stmt->as.for_num.body);
  leaveblock(fs);
}


static void compile_for_in (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  BlockCnt bl;
  expdesc e;
  int nvars = 0;
  int base;
  int nexps;
  size_t i;
  enterblock(fs, &bl, 1);
  base = fs->freereg;
  new_localvarliteral(ls, "(for generator)", nvars++);
  new_localvarliteral(ls, "(for state)", nvars++);
  new_localvarliteral(ls, "(for control)", nvars++);
  for (i = 0; i < stmt->as.for_in.var_count; i++) {
    new_localvar(ls, intern_sora_str(ls, stmt->as.for_in.vars[i]), nvars++);
  }
  nexps = compile_expr_list(ls, stmt->as.for_in.iters, stmt->as.for_in.iter_count, &e);
  adjust_assign(ls, 3, nexps, &e);
  luaK_checkstack(fs, 3);
  compile_for_body(ls, base, stmt->span.start.line, nvars - 3, 0, stmt->as.for_in.body);
  leaveblock(fs);
}


static void compile_var_decl (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  int isconst = stmt->as.var_decl.is_const ? 1 : 0;
  int ispublic = stmt->as.var_decl.is_public ? 1 : 0;
  int nvars = cast_int(stmt->as.var_decl.name_count);
  int nexps = 0;
  int firstreg;
  expdesc e;
  size_t i;
  if (ispublic) ensure_exports_table(ls);
  firstreg = fs->nactvar;
  for (i = 0; i < stmt->as.var_decl.name_count; i++) {
    new_localvar_attr(ls, intern_sora_str(ls, stmt->as.var_decl.names[i]),
                      cast_int(i), isconst, ispublic);
  }
  if (stmt->as.var_decl.value_count > 0) {
    nexps = compile_expr_list(ls, stmt->as.var_decl.values,
                              stmt->as.var_decl.value_count, &e);
  }
  else {
    e.k = VVOID;
    nexps = 0;
  }
  adjust_assign(ls, nvars, nexps, &e);
  adjustlocalvars(ls, nvars);
  if (ispublic) {
    int j;
    for (j = 0; j < nvars; j++)
      export_local(ls, firstreg + j);
  }
}


static void compile_func_decl (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  int line = stmt->span.start.line;
  int endline = stmt->span.end.line;
  if (stmt->as.func_decl.is_local) {
    expdesc v, b;
    int isconst = stmt->as.func_decl.is_const ? 1 : 0;
    int ispublic = stmt->as.func_decl.is_public ? 1 : 0;
    int reg;
    if (ispublic) ensure_exports_table(ls);
    new_localvar_attr(ls, intern_sora_str(ls, stmt->as.func_decl.name_parts[0]),
                      0, isconst, ispublic);
    reg = fs->freereg;
    init_exp(&v, VLOCAL, reg);
    luaK_reserveregs(fs, 1);
    adjustlocalvars(ls, 1);
    compile_func_body(ls, &stmt->as.func_decl.func, &b, 0, line, endline);
    luaK_storevar(fs, &v, &b);
    getlocvar(fs, fs->nactvar - 1).startpc = fs->pc;
    if (ispublic) export_local(ls, reg);
  }
  else {
    expdesc v, b;
    size_t i;
    resolve_var(ls, intern_sora_str(ls, stmt->as.func_decl.name_parts[0]), &v);
    for (i = 1; i < stmt->as.func_decl.name_count; i++) {
      expdesc key;
      luaK_exp2anyreg(fs, &v);
      codestring(ls, &key, intern_sora_str(ls, stmt->as.func_decl.name_parts[i]));
      luaK_indexed(fs, &v, &key);
    }
    check_assignable(ls, &v);
    compile_func_body(ls, &stmt->as.func_decl.func, &b,
                      stmt->as.func_decl.is_method ? 1 : 0, line, endline);
    luaK_storevar(fs, &v, &b);
    sync_public_var(ls, &v);
    luaK_fixline(fs, line);
  }
}


static void compile_enum (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  int ispublic = stmt->as.enum_decl.is_public ? 1 : 0;
  int reg;
  lua_Number next_auto = 0;
  size_t i;

  if (ispublic) ensure_exports_table(ls);
  new_localvar_attr(ls, intern_sora_str(ls, stmt->as.enum_decl.name), 0, 1, ispublic);
  reg = fs->freereg;
  luaK_reserveregs(fs, 1);
  luaK_codeABC(fs, OP_NEWTABLE, reg, 0,
               luaO_int2fb(cast_int(stmt->as.enum_decl.item_count)));

  for (i = 0; i < stmt->as.enum_decl.item_count; i++) {
    const SoraAstEnumItem *it = &stmt->as.enum_decl.items[i];
    expdesc key, val;
    int rkkey, rkval;
    set_line(ls, it->span.start.line);
    codestring(ls, &key, intern_sora_str(ls, it->name));
    rkkey = luaK_exp2RK(fs, &key);
    if (it->value != NULL) {
      compile_expr(ls, it->value, &val);
      if (val.k == VKNUM) {
        next_auto = val.u.nval + 1;
      }
      rkval = luaK_exp2RK(fs, &val);
    }
    else {
      init_exp(&val, VKNUM, 0);
      val.u.nval = next_auto;
      next_auto += 1;
      rkval = luaK_exp2RK(fs, &val);
    }
    luaK_codeABC(fs, OP_SETTABLE, reg, rkkey, rkval);
    fs->freereg = reg + 1;
  }

  luaK_codeABC(fs, OP_FREEZE, reg, 0, 0);
  adjustlocalvars(ls, 1);
  if (ispublic) export_local(ls, reg);
}


static void compile_match (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  BlockCnt match_bl;
  int subj_reg;
  int end_jumps = NO_JUMP;
  expdesc sv;
  size_t a;

  enterblock(fs, &match_bl, 0);
  subj_reg = fs->freereg;
  compile_expr(ls, stmt->as.match_stmt.subject, &sv);
  luaK_exp2nextreg(fs, &sv);
  new_localvarliteral(ls, "(match)", 0);
  adjustlocalvars(ls, 1);

  for (a = 0; a < stmt->as.match_stmt.arm_count; a++) {
    const SoraAstMatchArm *arm = &stmt->as.match_stmt.arms[a];
    int is_last_arm = (a + 1 == stmt->as.match_stmt.arm_count);
    set_line(ls, arm->span.start.line);

    if (arm->is_wildcard) {
      compile_scoped_block(ls, arm->body);
      if (!is_last_arm) {
        luaK_concat(fs, &end_jumps, luaK_jump(fs));
      }
    }
    else {
      int hit_jumps = NO_JUMP;
      int miss_jump = NO_JUMP;
      size_t p;
      for (p = 0; p < arm->pattern_count; p++) {
        expdesc lhs, rhs;
        init_exp(&lhs, VNONRELOC, subj_reg);
        compile_expr(ls, arm->patterns[p], &rhs);
        luaK_posfix(fs, OPR_EQ, &lhs, &rhs);
        if (p + 1 < arm->pattern_count) {
          /* Any matching pattern jumps directly to arm body */
          luaK_goiffalse(fs, &lhs);
          luaK_concat(fs, &hit_jumps, lhs.t);
        }
        else {
          /* Last pattern: mismatch skips arm body */
          luaK_goiftrue(fs, &lhs);
          miss_jump = lhs.f;
        }
        fs->freereg = fs->nactvar;
      }
      luaK_patchtohere(fs, hit_jumps);
      compile_scoped_block(ls, arm->body);
      if (!is_last_arm) {
        luaK_concat(fs, &end_jumps, luaK_jump(fs));
      }
      luaK_patchtohere(fs, miss_jump);
    }
  }

  luaK_patchtohere(fs, end_jumps);
  leaveblock(fs);
}


static void check_conflict (FuncState *fs, expdesc *targets, size_t count,
                            const expdesc *v) {
  int extra = fs->freereg;
  int conflict = 0;
  size_t i;
  for (i = 0; i < count; i++) {
    if (targets[i].k == VINDEXED) {
      if (targets[i].u.s.info == v->u.s.info) {
        conflict = 1;
        targets[i].u.s.info = extra;
      }
      if (targets[i].u.s.aux == v->u.s.info) {
        conflict = 1;
        targets[i].u.s.aux = extra;
      }
    }
  }
  if (conflict) {
    luaK_codeABC(fs, OP_MOVE, fs->freereg, v->u.s.info, 0);
    luaK_reserveregs(fs, 1);
  }
}


static void compile_assign (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  size_t nvars = stmt->as.assign.target_count;
  expdesc stack_targets[16];
  expdesc *targets = (nvars <= 16) ? stack_targets :
      (expdesc *)malloc(nvars * sizeof(expdesc));
  expdesc e;
  int nexps;
  size_t i;

  for (i = 0; i < nvars; i++) {
    compile_expr(ls, stmt->as.assign.targets[i], &targets[i]);
    check_assignable(ls, &targets[i]);
    if (i > 0 && targets[i].k == VLOCAL)
      check_conflict(fs, targets, i, &targets[i]);
  }

  nexps = compile_expr_list(ls, stmt->as.assign.values,
                            stmt->as.assign.value_count, &e);
  if (nexps != cast_int(nvars)) {
    adjust_assign(ls, cast_int(nvars), nexps, &e);
    if (nexps > cast_int(nvars))
      fs->freereg -= nexps - cast_int(nvars);
    for (i = nvars; i > 0; i--) {
      expdesc val;
      init_exp(&val, VNONRELOC, fs->freereg - 1);
      luaK_storevar(fs, &targets[i - 1], &val);
      sync_public_var(ls, &targets[i - 1]);
    }
  }
  else {
    luaK_setoneret(fs, &e);
    luaK_storevar(fs, &targets[nvars - 1], &e);
    sync_public_var(ls, &targets[nvars - 1]);
    for (i = nvars - 1; i > 0; i--) {
      expdesc val;
      init_exp(&val, VNONRELOC, fs->freereg - 1);
      luaK_storevar(fs, &targets[i - 1], &val);
      sync_public_var(ls, &targets[i - 1]);
    }
  }

  if (targets != stack_targets) free(targets);
}


static int map_compound_subop (SoraCompoundOp op) {
  switch (op) {
    case SORA_COMP_ADD:    return SORA_OP_IADD;
    case SORA_COMP_SUB:    return SORA_OP_ISUB;
    case SORA_COMP_MUL:    return SORA_OP_IMUL;
    case SORA_COMP_DIV:    return SORA_OP_IDIV;
    case SORA_COMP_MOD:    return SORA_OP_IMOD;
    case SORA_COMP_POW:    return SORA_OP_IPOW;
    case SORA_COMP_BAND:   return SORA_OP_IBAND;
    case SORA_COMP_BOR:    return SORA_OP_IBOR;
    case SORA_COMP_BXOR:   return SORA_OP_IBXOR;
    case SORA_COMP_SHL:    return SORA_OP_ISHL;
    case SORA_COMP_SHR:    return SORA_OP_ISHR;
    case SORA_COMP_CONCAT: return SORA_OP_ICONCAT;
  }
  return SORA_OP_IADD;
}


static void compile_compound_assign (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  int subop = map_compound_subop(stmt->as.compound_assign.op);
  const SoraAstExpr *target = stmt->as.compound_assign.target;
  expdesc rhs;
  int rkb;

  if (target->kind == SORA_EXPR_IDENT) {
    expdesc var;
    resolve_var(ls, intern_sora_str(ls, target->as.ident), &var);
    check_assignable(ls, &var);

    if (var.k == VLOCAL) {
      compile_expr(ls, stmt->as.compound_assign.value, &rhs);
      rkb = luaK_exp2RK(fs, &rhs);
      luaK_codeABC(fs, OP_COMPOUND, var.u.s.info, rkb, subop);
      sync_public_var(ls, &var);
    }
    else if (var.k == VUPVAL) {
      int tmp = fs->freereg;
      expdesc res;
      luaK_reserveregs(fs, 1);
      luaK_codeABC(fs, OP_GETUPVAL, tmp, var.u.s.info, 0);
      compile_expr(ls, stmt->as.compound_assign.value, &rhs);
      rkb = luaK_exp2RK(fs, &rhs);
      luaK_codeABC(fs, OP_COMPOUND, tmp, rkb, subop);
      init_exp(&res, VNONRELOC, tmp);
      luaK_storevar(fs, &var, &res);
      sync_public_var(ls, &var);
    }
    else {
      int tmp = fs->freereg;
      expdesc res;
      luaK_reserveregs(fs, 1);
      luaK_codeABx(fs, OP_GETGLOBAL, tmp, var.u.s.info);
      compile_expr(ls, stmt->as.compound_assign.value, &rhs);
      rkb = luaK_exp2RK(fs, &rhs);
      luaK_codeABC(fs, OP_COMPOUND, tmp, rkb, subop);
      init_exp(&res, VNONRELOC, tmp);
      luaK_storevar(fs, &var, &res);
    }
  }
  else {
    /* SORA_EXPR_FIELD or SORA_EXPR_INDEX: evaluate object & key strictly once */
    expdesc obj, key;
    int obj_reg, rk_key, val_reg;

    if (target->kind == SORA_EXPR_FIELD) {
      compile_expr(ls, target->as.field_access.object, &obj);
      luaK_exp2nextreg(fs, &obj);
      obj_reg = obj.u.s.info;
      codestring(ls, &key, intern_sora_str(ls, target->as.field_access.field));
      rk_key = luaK_exp2RK(fs, &key);
    }
    else {
      compile_expr(ls, target->as.index_access.object, &obj);
      luaK_exp2nextreg(fs, &obj);
      obj_reg = obj.u.s.info;
      compile_expr(ls, target->as.index_access.index, &key);
      if (key.k == VK || key.k == VKNUM || key.k == VTRUE ||
          key.k == VFALSE || key.k == VNIL) {
        rk_key = luaK_exp2RK(fs, &key);
      }
      else {
        luaK_exp2nextreg(fs, &key);
        rk_key = key.u.s.info;
      }
    }

    val_reg = fs->freereg;
    luaK_reserveregs(fs, 1);
    luaK_codeABC(fs, OP_GETTABLE, val_reg, obj_reg, rk_key);

    compile_expr(ls, stmt->as.compound_assign.value, &rhs);
    rkb = luaK_exp2RK(fs, &rhs);
    luaK_codeABC(fs, OP_COMPOUND, val_reg, rkb, subop);

    luaK_codeABC(fs, OP_SETTABLE, obj_reg, rk_key, val_reg);
  }
}


static void compile_return (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  int first, nret;
  if (stmt->as.ret.value_count == 0) {
    if (fs->exports_reg >= 0) {
      first = fs->exports_reg;
      nret = 1;
    }
    else {
      first = nret = 0;
    }
  }
  else {
    expdesc e;
    nret = compile_expr_list(ls, stmt->as.ret.values, stmt->as.ret.value_count, &e);
    if (hasmultret(e.k)) {
      luaK_setmultret(fs, &e);
      if (e.k == VCALL && nret == 1) {
        SET_OPCODE(getcode(fs, &e), OP_TAILCALL);
        lua_assert(GETARG_A(getcode(fs, &e)) == fs->nactvar);
      }
      first = fs->nactvar;
      nret = LUA_MULTRET;
    }
    else if (nret == 1) {
      first = luaK_exp2anyreg(fs, &e);
    }
    else {
      luaK_exp2nextreg(fs, &e);
      first = fs->nactvar;
      lua_assert(nret == fs->freereg - first);
    }
  }
  luaK_ret(fs, first, nret);
}


static void compile_stmt (LexState *ls, const SoraAstStmt *stmt) {
  FuncState *fs = ls->fs;
  set_line(ls, stmt->span.start.line);
  switch (stmt->kind) {
    case SORA_STMT_BLOCK:
      compile_scoped_block(ls, stmt->as.block);
      break;
    case SORA_STMT_IF:
      compile_if(ls, stmt);
      break;
    case SORA_STMT_WHILE:
      compile_while(ls, stmt);
      break;
    case SORA_STMT_FOR_NUM:
      compile_for_num(ls, stmt);
      break;
    case SORA_STMT_FOR_IN:
      compile_for_in(ls, stmt);
      break;
    case SORA_STMT_VAR_DECL:
      compile_var_decl(ls, stmt);
      break;
    case SORA_STMT_FUNC_DECL:
      compile_func_decl(ls, stmt);
      break;
    case SORA_STMT_ENUM:
      compile_enum(ls, stmt);
      break;
    case SORA_STMT_MATCH:
      compile_match(ls, stmt);
      break;
    case SORA_STMT_ASSIGN:
      compile_assign(ls, stmt);
      break;
    case SORA_STMT_COMPOUND_ASSIGN:
      compile_compound_assign(ls, stmt);
      break;
    case SORA_STMT_CALL: {
      expdesc v;
      compile_expr(ls, stmt->as.call_stmt.expr, &v);
      lua_assert(v.k == VCALL);
      SETARG_C(getcode(fs, &v), 1);  /* call statement discards results */
      break;
    }
    case SORA_STMT_RETURN:
      compile_return(ls, stmt);
      break;
    case SORA_STMT_BREAK:
      compile_break(ls);
      break;
    case SORA_STMT_CONTINUE:
      compile_continue(ls);
      break;
  }
}


static void compile_block_stmts (LexState *ls, const SoraAstBlock *blk) {
  size_t i;
  if (blk == NULL) return;
  for (i = 0; i < blk->count; i++) {
    compile_stmt(ls, blk->stmts[i]);
    lua_assert(ls->fs->f->maxstacksize >= ls->fs->freereg &&
               ls->fs->freereg >= ls->fs->nactvar);
    ls->fs->freereg = ls->fs->nactvar;
  }
}


/* =========================================================================
** Entry Point: ZIO -> ast/ -> Bytecode (Proto)
** ========================================================================= */

static char *read_zio_all (ZIO *z, size_t *out_len) {
  size_t cap = 4096;
  size_t len = 0;
  char *buf = (char *)malloc(cap);
  int c;
  if (buf == NULL) return NULL;
  while ((c = zgetc(z)) != EOZ) {
    if (len + 1 >= cap) {
      char *nbuf;
      cap *= 2;
      nbuf = (char *)realloc(buf, cap);
      if (nbuf == NULL) {
        free(buf);
        return NULL;
      }
      buf = nbuf;
    }
    buf[len++] = (char)c;
  }
  buf[len] = '\0';
  *out_len = len;
  return buf;
}


Proto *luaY_parser (lua_State *L, ZIO *z, Mbuffer *buff, const char *name) {
  SoraAstProgram prog;
  SoraAstError err;
  SoraTypeError tc_err;
  struct LexState ls;
  struct FuncState funcstate;
  size_t src_len = 0;
  char *src;
  (void)buff;

  src = read_zio_all(z, &src_len);
  if (src == NULL) {
    luaD_throw(L, LUA_ERRMEM);
  }

  if (!sora_ast_parse(src, src_len, name, &prog, &err)) {
    char chunkid[LUA_IDSIZE];
    free(src);
    sora_ast_program_free(&prog);
    luaO_chunkid(chunkid, name, LUA_IDSIZE);
    luaO_pushfstring(L, "%s:%d: %s", chunkid, err.loc.line, err.message);
    luaD_throw(L, LUA_ERRSYNTAX);
  }
  free(src);

  if (!sora_typecheck(&prog, &tc_err)) {
    char chunkid[LUA_IDSIZE];
    sora_ast_program_free(&prog);
    luaO_chunkid(chunkid, name, LUA_IDSIZE);
    luaO_pushfstring(L, "%s:%d: type error: %s", chunkid, tc_err.loc.line, tc_err.message);
    luaD_throw(L, LUA_ERRSYNTAX);
  }

  memset(&ls, 0, sizeof(ls));
  ls.L = L;
  ls.source = luaS_new(L, name);
  ls.ast = &prog;
  ls.linenumber = 1;
  ls.lastline = 1;

  open_func(&ls, &funcstate);
  funcstate.f->is_vararg = VARARG_ISVARARG;
  compile_block_stmts(&ls, prog.body);
  close_func(&ls);

  sora_ast_program_free(&prog);
  ls.ast = NULL;

  lua_assert(funcstate.prev == NULL);
  lua_assert(funcstate.f->nups == 0);
  lua_assert(ls.fs == NULL);
  return funcstate.f;
}
