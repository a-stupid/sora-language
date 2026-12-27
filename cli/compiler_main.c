/*
** $Id: luac.c,v 1.54 2006/06/02 17:37:11 lhf Exp $
** Lua compiler (saves bytecodes to files; also list bytecodes)
** See Copyright Notice in lua.h
*/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define luac_c
#define LUA_CORE

#include "common/sora.h"
#include "stdlib/auxlib.h"

#include "vm/exec.h"
#include "vm/function.h"
#include "vm/memory.h"
#include "vm/object.h"
#include "common/opcodes.h"
#include "vm/string.h"
#include "compiler/bytecode.h"

#include "ast/parser.h"
#include "analysis/typecheck.h"

#define PROGNAME	"sorac"		/* default program name */
#define	OUTPUT		PROGNAME ".out"	/* default output file */

static int listing=0;			/* list bytecodes? */
static int dumping=1;			/* dump bytecodes? */
static int stripping=0;			/* strip debug information? */
static int dump_ast=0;			/* dump AST? */
static int check_only=0;		/* type-check only? */
static char Output[]={ OUTPUT };	/* default output file name */
static const char* output=Output;	/* actual output file name */
static const char* progname=PROGNAME;	/* actual program name */

static void fatal(const char* message)
{
 fprintf(stderr,"%s: %s\n",progname,message);
 exit(EXIT_FAILURE);
}

static void cannot(const char* what)
{
 fprintf(stderr,"%s: cannot %s %s: %s\n",progname,what,output,strerror(errno));
 exit(EXIT_FAILURE);
}

static void usage(const char* message)
{
 if (*message=='-')
  fprintf(stderr,"%s: unrecognized option " LUA_QS "\n",progname,message);
 else
  fprintf(stderr,"%s: %s\n",progname,message);
 fprintf(stderr,
 "usage: %s [options] [filenames].\n"
 "Available options are:\n"
 "  -        process stdin\n"
 "  -a       dump AST (same as --ast)\n"
 "  -c       parse and type-check only (same as --check)\n"
 "  -l       list bytecode\n"
 "  -o name  output to file " LUA_QL("name") " (default is \"%s\")\n"
 "  -p       parse only\n"
 "  -s       strip debug information\n"
 "  -v       show version information\n"
 "  --       stop handling options\n",
 progname,Output);
 exit(EXIT_FAILURE);
}

#define	IS(s)	(strcmp(argv[i],s)==0)

static int doargs(int argc, char* argv[])
{
 int i;
 int version=0;
 if (argv[0]!=NULL && *argv[0]!=0) progname=argv[0];
 for (i=1; i<argc; i++)
 {
  if (*argv[i]!='-')			/* end of options; keep it */
   break;
  else if (IS("--"))			/* end of options; skip it */
  {
   ++i;
   if (version) ++version;
   break;
  }
  else if (IS("-"))			/* end of options; use stdin */
   break;
  else if (IS("-a") || IS("--ast"))	/* dump AST */
  {
   dump_ast=1;
   dumping=0;
  }
  else if (IS("-c") || IS("--check"))	/* type-check only */
  {
   check_only=1;
   dumping=0;
  }
  else if (IS("-l"))			/* list */
   ++listing;
  else if (IS("-o"))			/* output file */
  {
   output=argv[++i];
   if (output==NULL || *output==0) usage(LUA_QL("-o") " needs argument");
   if (IS("-")) output=NULL;
  }
  else if (IS("-p"))			/* parse only */
   dumping=0;
  else if (IS("-s"))			/* strip debug information */
   stripping=1;
  else if (IS("-v"))			/* show version */
   ++version;
  else					/* unknown option */
   usage(argv[i]);
 }
 if (i==argc && (listing || !dumping) && !dump_ast && !check_only)
 {
  dumping=0;
  argv[--i]=Output;
 }
 if (version)
 {
  printf("%s  %s\n",LUA_RELEASE,LUA_COPYRIGHT);
  if (version==argc-1) exit(EXIT_SUCCESS);
 }
 return i;
}

static char* read_all_stream(FILE* fp, size_t* out_len)
{
 size_t cap=4096;
 size_t len=0;
 char* buf=(char*)malloc(cap);
 if (buf==NULL) fatal("not enough memory");
 for (;;)
 {
  size_t n;
  if (len + 1024 >= cap)
  {
   cap *= 2;
   buf = (char*)realloc(buf, cap);
   if (buf==NULL) fatal("not enough memory");
  }
  n = fread(buf + len, 1, cap - len - 1, fp);
  len += n;
  if (n == 0) break;
 }
 buf[len]='\0';
 *out_len=len;
 return buf;
}

static void run_ast_dump(int argc, char** argv)
{
 int i;
 for (i=0; i<argc; i++)
 {
  FILE* fp = (strcmp(argv[i],"-")==0) ? stdin : fopen(argv[i],"rb");
  const char* name = (strcmp(argv[i],"-")==0) ? "<stdin>" : argv[i];
  size_t len = 0;
  char* src;
  SoraAstProgram prog;
  SoraAstError err;
  if (fp==NULL)
  {
   fprintf(stderr,"%s: cannot open %s: %s\n",progname,argv[i],strerror(errno));
   exit(EXIT_FAILURE);
  }
  src = read_all_stream(fp, &len);
  if (fp != stdin) fclose(fp);
  if (!sora_ast_parse(src, len, name, &prog, &err))
  {
   fprintf(stderr,"%s: %s:%d:%d: %s\n",progname,name,err.loc.line,err.loc.column,err.message);
   sora_ast_program_free(&prog);
   free(src);
   exit(EXIT_FAILURE);
  }
  sora_ast_dump(&prog, stdout);
  sora_ast_program_free(&prog);
  free(src);
 }
}

static void run_typecheck(int argc, char** argv)
{
 int i;
 for (i=0; i<argc; i++)
 {
  FILE* fp = (strcmp(argv[i],"-")==0) ? stdin : fopen(argv[i],"rb");
  const char* name = (strcmp(argv[i],"-")==0) ? "<stdin>" : argv[i];
  size_t len = 0;
  char* src;
  SoraAstProgram prog;
  SoraAstError err;
  SoraTypeError tc_err;
  if (fp==NULL)
  {
   fprintf(stderr,"%s: cannot open %s: %s\n",progname,argv[i],strerror(errno));
   exit(EXIT_FAILURE);
  }
  src = read_all_stream(fp, &len);
  if (fp != stdin) fclose(fp);
  if (!sora_ast_parse(src, len, name, &prog, &err))
  {
   fprintf(stderr,"%s: %s:%d:%d: %s\n",progname,name,err.loc.line,err.loc.column,err.message);
   sora_ast_program_free(&prog);
   free(src);
   exit(EXIT_FAILURE);
  }
  if (!sora_typecheck(&prog, &tc_err))
  {
   fprintf(stderr,"%s: %s:%d:%d: type error: %s\n",progname,name,tc_err.loc.line,tc_err.loc.column,tc_err.message);
   sora_ast_program_free(&prog);
   free(src);
   exit(EXIT_FAILURE);
  }
  sora_ast_program_free(&prog);
  free(src);
 }
}

#define toproto(L,i) (clvalue(L->top+(i))->l.p)

static const Proto* combine(lua_State* L, int n)
{
 if (n==1)
  return toproto(L,-1);
 else
 {
  int i,pc;
  Proto* f=luaF_newproto(L);
  setptvalue2s(L,L->top,f); incr_top(L);
  f->source=luaS_newliteral(L,"=(" PROGNAME ")");
  f->maxstacksize=1;
  pc=2*n+1;
  f->code=luaM_newvector(L,pc,Instruction);
  f->sizecode=pc;
  f->p=luaM_newvector(L,n,Proto*);
  f->sizep=n;
  pc=0;
  for (i=0; i<n; i++)
  {
   f->p[i]=toproto(L,i-n-1);
   f->code[pc++]=CREATE_ABx(OP_CLOSURE,0,i);
   f->code[pc++]=CREATE_ABC(OP_CALL,0,1,1);
  }
  f->code[pc++]=CREATE_ABC(OP_RETURN,0,1,0);
  return f;
 }
}

static int writer(lua_State* L, const void* p, size_t size, void* u)
{
 UNUSED(L);
 return (fwrite(p,size,1,(FILE*)u)!=1) && (size!=0);
}

struct Smain {
 int argc;
 char** argv;
};

static int pmain(lua_State* L)
{
 struct Smain* s = (struct Smain*)lua_touserdata(L, 1);
 int argc=s->argc;
 char** argv=s->argv;
 const Proto* f;
 int i;
 if (!lua_checkstack(L,argc)) fatal("too many input files");
 for (i=0; i<argc; i++)
 {
  const char* filename=IS("-") ? NULL : argv[i];
  if (luaL_loadfile(L,filename)!=0) fatal(lua_tostring(L,-1));
 }
 f=combine(L,argc);
 if (listing) luaU_print(f,listing>1);
 if (dumping)
 {
  FILE* D= (output==NULL) ? stdout : fopen(output,"wb");
  if (D==NULL) cannot("open");
  lua_lock(L);
  luaU_dump(L,f,writer,D,stripping);
  lua_unlock(L);
  if (ferror(D)) cannot("write");
  if (fclose(D)) cannot("close");
 }
 return 0;
}

int main(int argc, char* argv[])
{
 lua_State* L;
 struct Smain s;
 int i=doargs(argc,argv);
 argc-=i; argv+=i;
 if (argc<=0) usage("no input files given");
 if (dump_ast)
 {
  run_ast_dump(argc,argv);
  return EXIT_SUCCESS;
 }
 if (check_only)
 {
  run_typecheck(argc,argv);
  return EXIT_SUCCESS;
 }
 L=lua_open();
 if (L==NULL) fatal("not enough memory for state");
 s.argc=argc;
 s.argv=argv;
 if (lua_cpcall(L,pmain,&s)!=0) fatal(lua_tostring(L,-1));
 lua_close(L);
 return EXIT_SUCCESS;
}
