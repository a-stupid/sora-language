/*
** Sora Bytecode Compiler Interface
** Compiles Sora AST (ast/) into Lua 5.1.5-derived VM bytecode (Proto).
*/

#ifndef lparser_h
#define lparser_h

#include "common/limits.h"
#include "vm/object.h"
#include "vm/stream.h"

struct SoraAstProgram;

/*
** Expression descriptor
*/

typedef enum {
  VVOID,	/* no value */
  VNIL,
  VTRUE,
  VFALSE,
  VK,		/* info = index of constant in `k' */
  VKNUM,	/* nval = numerical value */
  VLOCAL,	/* info = local register */
  VUPVAL,       /* info = index of upvalue in `upvalues' */
  VGLOBAL,	/* info = index of table; aux = index of global name in `k' */
  VINDEXED,	/* info = table register; aux = index register (or `k') */
  VJMP,		/* info = instruction pc */
  VRELOCABLE,	/* info = instruction pc */
  VNONRELOC,	/* info = result register */
  VCALL,	/* info = instruction pc */
  VVARARG	/* info = instruction pc */
} expkind;

typedef struct expdesc {
  expkind k;
  union {
    struct { int info, aux; } s;
    lua_Number nval;
  } u;
  int t;  /* patch list of `exit when true' */
  int f;  /* patch list of `exit when false' */
} expdesc;


typedef struct upvaldesc {
  lu_byte k;
  lu_byte info;
  lu_byte isconst;
  lu_byte ispublic;
} upvaldesc;


struct BlockCnt;  /* defined in compiler/compiler.c */


/*
** Compiler context (named LexState for compatibility with codegen.c)
*/
typedef struct LexState {
  int linenumber;  /* current AST node line */
  int lastline;  /* line used for emitted instructions */
  struct FuncState *fs;  /* active function state */
  struct lua_State *L;
  TString *source;  /* current source name */
  struct SoraAstProgram *ast;  /* owned AST program (freed on error/exit) */
} LexState;


/* state needed to generate code for a given function */
typedef struct FuncState {
  Proto *f;  /* current function header */
  Table *h;  /* table to find (and reuse) elements in `k' */
  struct FuncState *prev;  /* enclosing function */
  struct LexState *ls;  /* compiler context */
  struct lua_State *L;  /* copy of the Lua state */
  struct BlockCnt *bl;  /* chain of current blocks */
  int pc;  /* next position to code (equivalent to `ncode') */
  int lasttarget;   /* `pc' of last `jump target' */
  int jpc;  /* list of pending jumps to `pc' */
  int freereg;  /* first free register */
  int nk;  /* number of elements in `k' */
  int np;  /* number of elements in `p' */
  int exports_reg;  /* register holding module exports table, or -1 */
  short nlocvars;  /* number of elements in `locvars' */
  lu_byte nactvar;  /* number of active local variables */
  upvaldesc upvalues[LUAI_MAXUPVALUES];  /* upvalues */
  unsigned short actvar[LUAI_MAXVARS];  /* declared-variable stack */
  lu_byte actvar_const[LUAI_MAXVARS];  /* 1 if active local is const */
  lu_byte actvar_public[LUAI_MAXVARS];  /* 1 if active local is public */
} FuncState;


LUAI_FUNC void luaX_syntaxerror (LexState *ls, const char *s);
LUAI_FUNC Proto *luaY_parser (lua_State *L, ZIO *z, Mbuffer *buff,
                                            const char *name);

#endif
