/*
** Sora Embedding API Implementation (embed/sora_embed.c)
*/

#include "embed/sora_embed.h"

#include "common/sora.h"
#include "stdlib/auxlib.h"
#include "stdlib/soralib.h"
#include "ast/parser.h"
#include "analysis/typecheck.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct SoraVM {
  lua_State *L;
  char last_error[512];
  char *str_buf;
  size_t str_cap;
};

struct SoraCall {
  SoraVM *vm;
  lua_State *L;
  int argc;
  bool has_error;
  char error_msg[256];
};

typedef struct SoraCClosureBox {
  SoraVM *vm;
  SoraCFunc fn;
  void *userdata;
} SoraCClosureBox;

/* =========================================================================
** Internal Helpers
** ========================================================================= */

static void set_err(SoraVM *vm, const char *msg) {
  if (vm == NULL) return;
  snprintf(vm->last_error, sizeof(vm->last_error), "%s", msg ? msg : "unknown error");
}

static void set_err_from_stack(SoraVM *vm) {
  const char *msg = lua_tostring(vm->L, -1);
  set_err(vm, msg ? msg : "unknown error");
  lua_pop(vm->L, 1);
}

static const char *copy_to_str_buf(SoraVM *vm, const char *s, size_t len) {
  if (s == NULL) return NULL;
  if (len + 1 > vm->str_cap) {
    size_t ncap = vm->str_cap ? vm->str_cap * 2 : 256;
    char *nbuf;
    while (ncap < len + 1) ncap *= 2;
    nbuf = (char *)realloc(vm->str_buf, ncap);
    if (nbuf == NULL) return "";
    vm->str_buf = nbuf;
    vm->str_cap = ncap;
  }
  if (len > 0) memcpy(vm->str_buf, s, len);
  vm->str_buf[len] = '\0';
  return vm->str_buf;
}

static void push_sora_value(lua_State *L, SoraValue val) {
  switch (val.kind) {
    case SORA_VAL_NIL:
    case SORA_VAL_OTHER:
      lua_pushnil(L);
      break;
    case SORA_VAL_BOOL:
      lua_pushboolean(L, val.as.boolean ? 1 : 0);
      break;
    case SORA_VAL_NUMBER:
      lua_pushnumber(L, (lua_Number)val.as.number);
      break;
    case SORA_VAL_STRING:
      if (val.as.string.data == NULL) lua_pushnil(L);
      else lua_pushlstring(L, val.as.string.data, val.as.string.len);
      break;
    case SORA_VAL_USERDATA:
      lua_pushlightuserdata(L, val.as.userdata);
      break;
  }
}

static SoraValue read_sora_value(SoraVM *vm, lua_State *L, int idx, bool copy_str) {
  SoraValue v;
  memset(&v, 0, sizeof(v));
  switch (lua_type(L, idx)) {
    case LUA_TNONE:
    case LUA_TNIL:
      v.kind = SORA_VAL_NIL;
      break;
    case LUA_TBOOLEAN:
      v.kind = SORA_VAL_BOOL;
      v.as.boolean = (lua_toboolean(L, idx) != 0);
      break;
    case LUA_TNUMBER:
      v.kind = SORA_VAL_NUMBER;
      v.as.number = (double)lua_tonumber(L, idx);
      break;
    case LUA_TSTRING: {
      size_t len = 0;
      const char *s = lua_tolstring(L, idx, &len);
      v.kind = SORA_VAL_STRING;
      v.as.string.data = (copy_str && vm != NULL) ? copy_to_str_buf(vm, s, len) : s;
      v.as.string.len = len;
      break;
    }
    case LUA_TLIGHTUSERDATA:
    case LUA_TUSERDATA:
      v.kind = SORA_VAL_USERDATA;
      v.as.userdata = lua_touserdata(L, idx);
      break;
    default:
      v.kind = SORA_VAL_OTHER;
      break;
  }
  return v;
}

static int cfunc_trampoline(lua_State *L) {
  SoraCClosureBox *box = (SoraCClosureBox *)lua_touserdata(L, lua_upvalueindex(1));
  SoraCall call;
  SoraValue res;
  memset(&call, 0, sizeof(call));
  call.vm = box->vm;
  call.L = L;
  call.argc = lua_gettop(L);
  res = box->fn(&call, box->userdata);
  if (call.has_error) {
    return luaL_error(L, "%s", call.error_msg);
  }
  push_sora_value(L, res);
  return 1;
}

static void push_wrapped_cfunc(SoraVM *vm, SoraCFunc fn, void *userdata) {
  lua_State *L = vm->L;
  SoraCClosureBox *box = (SoraCClosureBox *)lua_newuserdata(L, sizeof(SoraCClosureBox));
  box->vm = vm;
  box->fn = fn;
  box->userdata = userdata;
  lua_pushcclosure(L, cfunc_trampoline, 1);
}

static int locked_globals_newindex(lua_State *L) {
  const char *key = lua_tostring(L, 2);
  return luaL_error(L, "cannot write global '%s' (globals are locked; use 'local' or 'const')",
                    key ? key : "<non-string>");
}

static void open_sandboxed_libs(lua_State *L) {
  static const luaL_Reg safe_libs[] = {
    {"", luaopen_base},
    {LUA_TABLIBNAME, luaopen_table},
    {LUA_STRLIBNAME, luaopen_string},
    {LUA_MATHLIBNAME, luaopen_math},
    {NULL, NULL}
  };
  const luaL_Reg *lib;
  for (lib = safe_libs; lib->func != NULL; lib++) {
    lua_pushcfunction(L, lib->func);
    lua_pushstring(L, lib->name);
    lua_call(L, 1, 0);
  }
  /* Remove file/code-loading escapes from base in sandbox mode */
  lua_pushnil(L); lua_setglobal(L, "dofile");
  lua_pushnil(L); lua_setglobal(L, "loadfile");
}

/* =========================================================================
** Value Constructors
** ========================================================================= */

SoraValue sora_val_nil(void) {
  SoraValue v;
  memset(&v, 0, sizeof(v));
  v.kind = SORA_VAL_NIL;
  return v;
}

SoraValue sora_val_bool(bool b) {
  SoraValue v;
  memset(&v, 0, sizeof(v));
  v.kind = SORA_VAL_BOOL;
  v.as.boolean = b;
  return v;
}

SoraValue sora_val_number(double n) {
  SoraValue v;
  memset(&v, 0, sizeof(v));
  v.kind = SORA_VAL_NUMBER;
  v.as.number = n;
  return v;
}

SoraValue sora_val_int(int64_t n) {
  return sora_val_number((double)n);
}

SoraValue sora_val_string(const char *s) {
  SoraValue v;
  memset(&v, 0, sizeof(v));
  v.kind = SORA_VAL_STRING;
  v.as.string.data = s ? s : "";
  v.as.string.len = s ? strlen(s) : 0;
  return v;
}

SoraValue sora_val_lstring(const char *s, size_t len) {
  SoraValue v;
  memset(&v, 0, sizeof(v));
  v.kind = SORA_VAL_STRING;
  v.as.string.data = s ? s : "";
  v.as.string.len = len;
  return v;
}

SoraValue sora_val_userdata(void *ptr) {
  SoraValue v;
  memset(&v, 0, sizeof(v));
  v.kind = SORA_VAL_USERDATA;
  v.as.userdata = ptr;
  return v;
}

/* =========================================================================
** VM Lifecycle & Configuration
** ========================================================================= */

SoraOptions sora_default_options(void) {
  SoraOptions opts;
  opts.open_stdlib = true;
  opts.sandboxed = false;
  opts.lock_globals = false;
  return opts;
}

SoraVM *sora_new(void) {
  return sora_new_with(sora_default_options());
}

SoraVM *sora_new_with(SoraOptions opts) {
  SoraVM *vm = (SoraVM *)calloc(1, sizeof(SoraVM));
  if (vm == NULL) return NULL;
  vm->L = luaL_newstate();
  if (vm->L == NULL) {
    free(vm);
    return NULL;
  }
  if (opts.open_stdlib) {
    if (opts.sandboxed) open_sandboxed_libs(vm->L);
    else luaL_openlibs(vm->L);
  }
  if (opts.lock_globals) {
    lua_newtable(vm->L);
    lua_pushcfunction(vm->L, locked_globals_newindex);
    lua_setfield(vm->L, -2, "__newindex");
    lua_setmetatable(vm->L, LUA_GLOBALSINDEX);
  }
  return vm;
}

void sora_free(SoraVM *vm) {
  if (vm == NULL) return;
  if (vm->L != NULL) lua_close(vm->L);
  free(vm->str_buf);
  free(vm);
}

const char *sora_last_error(const SoraVM *vm) {
  return vm ? vm->last_error : "";
}

void sora_clear_error(SoraVM *vm) {
  if (vm != NULL) vm->last_error[0] = '\0';
}

lua_State *sora_raw_state(SoraVM *vm) {
  return vm ? vm->L : NULL;
}

void sora_gc_collect(SoraVM *vm) {
  if (vm != NULL && vm->L != NULL) {
    lua_gc(vm->L, LUA_GCCOLLECT, 0);
  }
}

size_t sora_memory_kb(SoraVM *vm) {
  if (vm == NULL || vm->L == NULL) return 0;
  return (size_t)lua_gc(vm->L, LUA_GCCOUNT, 0);
}

/* =========================================================================
** Executing & Checking Scripts
** ========================================================================= */

bool sora_exec_named(SoraVM *vm, const char *code, size_t len, const char *chunk_name) {
  if (vm == NULL || code == NULL) return false;
  sora_clear_error(vm);
  if (luaL_loadbuffer(vm->L, code, len, chunk_name ? chunk_name : "=<embed>") != 0) {
    set_err_from_stack(vm);
    return false;
  }
  if (lua_pcall(vm->L, 0, 0, 0) != 0) {
    set_err_from_stack(vm);
    return false;
  }
  return true;
}

bool sora_exec(SoraVM *vm, const char *code) {
  if (code == NULL) return false;
  return sora_exec_named(vm, code, strlen(code), "=<embed>");
}

bool sora_exec_file(SoraVM *vm, const char *path) {
  if (vm == NULL || path == NULL) return false;
  sora_clear_error(vm);
  if (luaL_loadfile(vm->L, path) != 0) {
    set_err_from_stack(vm);
    return false;
  }
  if (lua_pcall(vm->L, 0, 0, 0) != 0) {
    set_err_from_stack(vm);
    return false;
  }
  return true;
}

bool sora_eval(SoraVM *vm, const char *code, SoraValue *out_result) {
  if (vm == NULL || code == NULL) return false;
  sora_clear_error(vm);
  if (luaL_loadbuffer(vm->L, code, strlen(code), "=<eval>") != 0) {
    set_err_from_stack(vm);
    return false;
  }
  if (lua_pcall(vm->L, 0, 1, 0) != 0) {
    set_err_from_stack(vm);
    return false;
  }
  if (out_result != NULL) {
    *out_result = read_sora_value(vm, vm->L, -1, true);
  }
  lua_pop(vm->L, 1);
  return true;
}

bool sora_check(SoraVM *vm, const char *code, const char *chunk_name) {
  SoraAstProgram prog;
  SoraAstError perr;
  SoraTypeError terr;
  if (vm == NULL || code == NULL) return false;
  sora_clear_error(vm);
  if (!sora_ast_parse(code, strlen(code), chunk_name ? chunk_name : "<check>",
                      &prog, &perr)) {
    snprintf(vm->last_error, sizeof(vm->last_error), "%s:%d:%d: %s",
             chunk_name ? chunk_name : "<check>",
             perr.loc.line, perr.loc.column, perr.message);
    sora_ast_program_free(&prog);
    return false;
  }
  if (!sora_typecheck(&prog, &terr)) {
    snprintf(vm->last_error, sizeof(vm->last_error), "%s:%d:%d: type error: %s",
             chunk_name ? chunk_name : "<check>",
             terr.loc.line, terr.loc.column, terr.message);
    sora_ast_program_free(&prog);
    return false;
  }
  sora_ast_program_free(&prog);
  return true;
}

/* =========================================================================
** Globals (uses lua_rawset so host C code works even with lock_globals=true)
** ========================================================================= */

void sora_set_value(SoraVM *vm, const char *name, SoraValue val) {
  if (vm == NULL || name == NULL) return;
  lua_pushstring(vm->L, name);
  push_sora_value(vm->L, val);
  lua_rawset(vm->L, LUA_GLOBALSINDEX);
}

void sora_set_nil(SoraVM *vm, const char *name) {
  sora_set_value(vm, name, sora_val_nil());
}

void sora_set_bool(SoraVM *vm, const char *name, bool val) {
  sora_set_value(vm, name, sora_val_bool(val));
}

void sora_set_number(SoraVM *vm, const char *name, double val) {
  sora_set_value(vm, name, sora_val_number(val));
}

void sora_set_int(SoraVM *vm, const char *name, int64_t val) {
  sora_set_value(vm, name, sora_val_int(val));
}

void sora_set_string(SoraVM *vm, const char *name, const char *val) {
  sora_set_value(vm, name, sora_val_string(val));
}

void sora_set_userdata(SoraVM *vm, const char *name, void *ptr) {
  sora_set_value(vm, name, sora_val_userdata(ptr));
}

SoraValue sora_get_value(SoraVM *vm, const char *name) {
  SoraValue v;
  if (vm == NULL || name == NULL) return sora_val_nil();
  lua_pushstring(vm->L, name);
  lua_rawget(vm->L, LUA_GLOBALSINDEX);
  v = read_sora_value(vm, vm->L, -1, true);
  lua_pop(vm->L, 1);
  return v;
}

bool sora_has_global(SoraVM *vm, const char *name) {
  bool exists;
  if (vm == NULL || name == NULL) return false;
  lua_pushstring(vm->L, name);
  lua_rawget(vm->L, LUA_GLOBALSINDEX);
  exists = !lua_isnil(vm->L, -1);
  lua_pop(vm->L, 1);
  return exists;
}

bool sora_get_bool(SoraVM *vm, const char *name, bool fallback) {
  SoraValue v = sora_get_value(vm, name);
  return (v.kind == SORA_VAL_BOOL) ? v.as.boolean : fallback;
}

double sora_get_number(SoraVM *vm, const char *name, double fallback) {
  SoraValue v = sora_get_value(vm, name);
  return (v.kind == SORA_VAL_NUMBER) ? v.as.number : fallback;
}

int64_t sora_get_int(SoraVM *vm, const char *name, int64_t fallback) {
  SoraValue v = sora_get_value(vm, name);
  return (v.kind == SORA_VAL_NUMBER) ? (int64_t)v.as.number : fallback;
}

const char *sora_get_string(SoraVM *vm, const char *name, const char *fallback) {
  SoraValue v = sora_get_value(vm, name);
  return (v.kind == SORA_VAL_STRING) ? v.as.string.data : fallback;
}

void *sora_get_userdata(SoraVM *vm, const char *name) {
  SoraValue v = sora_get_value(vm, name);
  return (v.kind == SORA_VAL_USERDATA) ? v.as.userdata : NULL;
}

/* =========================================================================
** Host C Functions & Modules
** ========================================================================= */

void sora_register(SoraVM *vm, const char *name, SoraCFunc fn, void *userdata) {
  if (vm == NULL || name == NULL || fn == NULL) return;
  lua_pushstring(vm->L, name);
  push_wrapped_cfunc(vm, fn, userdata);
  lua_rawset(vm->L, LUA_GLOBALSINDEX);
}

void sora_register_module(SoraVM *vm, const char *module_name,
                          const char *func_name, SoraCFunc fn, void *userdata) {
  lua_State *L;
  if (vm == NULL || module_name == NULL || func_name == NULL || fn == NULL) return;
  L = vm->L;
  lua_pushstring(L, module_name);
  lua_rawget(L, LUA_GLOBALSINDEX);
  if (!lua_istable(L, -1)) {
    lua_pop(L, 1);
    lua_newtable(L);
    lua_pushstring(L, module_name);
    lua_pushvalue(L, -2);
    lua_rawset(L, LUA_GLOBALSINDEX);
  }
  lua_pushstring(L, func_name);
  push_wrapped_cfunc(vm, fn, userdata);
  lua_rawset(L, -3);
  lua_pop(L, 1);
}

int sora_arg_count(const SoraCall *call) {
  return call ? call->argc : 0;
}

SoraValue sora_arg(const SoraCall *call, int index) {
  if (call == NULL || index < 0 || index >= call->argc) return sora_val_nil();
  return read_sora_value(call->vm, call->L, index + 1, false);
}

bool sora_arg_bool(const SoraCall *call, int index, bool fallback) {
  SoraValue v = sora_arg(call, index);
  return (v.kind == SORA_VAL_BOOL) ? v.as.boolean : fallback;
}

double sora_arg_number(const SoraCall *call, int index, double fallback) {
  SoraValue v = sora_arg(call, index);
  return (v.kind == SORA_VAL_NUMBER) ? v.as.number : fallback;
}

int64_t sora_arg_int(const SoraCall *call, int index, int64_t fallback) {
  SoraValue v = sora_arg(call, index);
  return (v.kind == SORA_VAL_NUMBER) ? (int64_t)v.as.number : fallback;
}

const char *sora_arg_string(const SoraCall *call, int index, const char *fallback) {
  SoraValue v = sora_arg(call, index);
  return (v.kind == SORA_VAL_STRING) ? v.as.string.data : fallback;
}

void *sora_arg_userdata(const SoraCall *call, int index) {
  SoraValue v = sora_arg(call, index);
  return (v.kind == SORA_VAL_USERDATA) ? v.as.userdata : NULL;
}

SoraVM *sora_call_vm(const SoraCall *call) {
  return call ? call->vm : NULL;
}

SoraValue sora_call_error(SoraCall *call, const char *fmt, ...) {
  va_list ap;
  if (call != NULL) {
    call->has_error = true;
    va_start(ap, fmt);
    vsnprintf(call->error_msg, sizeof(call->error_msg), fmt ? fmt : "host error", ap);
    va_end(ap);
  }
  return sora_val_nil();
}

/* =========================================================================
** Calling Sora Functions from C
** ========================================================================= */

static bool call_top_function(SoraVM *vm, const SoraValue *args, int arg_count,
                              SoraValue *out_result) {
  int i;
  if (!lua_isfunction(vm->L, -1)) {
    lua_pop(vm->L, 1);
    set_err(vm, "target is not a function");
    return false;
  }
  for (i = 0; i < arg_count; i++) {
    push_sora_value(vm->L, args[i]);
  }
  if (lua_pcall(vm->L, arg_count, 1, 0) != 0) {
    set_err_from_stack(vm);
    return false;
  }
  if (out_result != NULL) {
    *out_result = read_sora_value(vm, vm->L, -1, true);
  }
  lua_pop(vm->L, 1);
  return true;
}

bool sora_call(SoraVM *vm, const char *func_name,
               const SoraValue *args, int arg_count,
               SoraValue *out_result) {
  if (vm == NULL || func_name == NULL) return false;
  sora_clear_error(vm);
  lua_pushstring(vm->L, func_name);
  lua_rawget(vm->L, LUA_GLOBALSINDEX);
  return call_top_function(vm, args, arg_count, out_result);
}

bool sora_call0(SoraVM *vm, const char *func_name, SoraValue *out_result) {
  return sora_call(vm, func_name, NULL, 0, out_result);
}

bool sora_call1(SoraVM *vm, const char *func_name, SoraValue a1, SoraValue *out_result) {
  return sora_call(vm, func_name, &a1, 1, out_result);
}

bool sora_call2(SoraVM *vm, const char *func_name, SoraValue a1, SoraValue a2, SoraValue *out_result) {
  SoraValue argv[2];
  argv[0] = a1;
  argv[1] = a2;
  return sora_call(vm, func_name, argv, 2, out_result);
}

/* =========================================================================
** Per-Script Custom Environments (Game Scripting Sandboxes)
** ========================================================================= */

SoraEnv sora_env_new(SoraVM *vm, bool inherit_globals) {
  lua_State *L;
  if (vm == NULL) return 0;
  L = vm->L;
  lua_newtable(L);
  if (inherit_globals) {
    lua_newtable(L);
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
  }
  return luaL_ref(L, LUA_REGISTRYINDEX);
}

void sora_env_free(SoraVM *vm, SoraEnv env) {
  if (vm == NULL || env <= 0) return;
  luaL_unref(vm->L, LUA_REGISTRYINDEX, env);
}

static bool push_env_table(SoraVM *vm, SoraEnv env) {
  if (vm == NULL || env <= 0) return false;
  lua_rawgeti(vm->L, LUA_REGISTRYINDEX, env);
  if (!lua_istable(vm->L, -1)) {
    lua_pop(vm->L, 1);
    return false;
  }
  return true;
}

void sora_env_set_value(SoraVM *vm, SoraEnv env, const char *name, SoraValue val) {
  if (name == NULL || !push_env_table(vm, env)) return;
  lua_pushstring(vm->L, name);
  push_sora_value(vm->L, val);
  lua_rawset(vm->L, -3);
  lua_pop(vm->L, 1);
}

void sora_env_set_bool(SoraVM *vm, SoraEnv env, const char *name, bool val) {
  sora_env_set_value(vm, env, name, sora_val_bool(val));
}

void sora_env_set_number(SoraVM *vm, SoraEnv env, const char *name, double val) {
  sora_env_set_value(vm, env, name, sora_val_number(val));
}

void sora_env_set_int(SoraVM *vm, SoraEnv env, const char *name, int64_t val) {
  sora_env_set_value(vm, env, name, sora_val_int(val));
}

void sora_env_set_string(SoraVM *vm, SoraEnv env, const char *name, const char *val) {
  sora_env_set_value(vm, env, name, sora_val_string(val));
}

void sora_env_set_userdata(SoraVM *vm, SoraEnv env, const char *name, void *ptr) {
  sora_env_set_value(vm, env, name, sora_val_userdata(ptr));
}

void sora_env_set_func(SoraVM *vm, SoraEnv env, const char *name, SoraCFunc fn, void *userdata) {
  if (name == NULL || fn == NULL || !push_env_table(vm, env)) return;
  lua_pushstring(vm->L, name);
  push_wrapped_cfunc(vm, fn, userdata);
  lua_rawset(vm->L, -3);
  lua_pop(vm->L, 1);
}

SoraValue sora_env_get_value(SoraVM *vm, SoraEnv env, const char *name) {
  SoraValue v;
  if (name == NULL || !push_env_table(vm, env)) return sora_val_nil();
  lua_pushstring(vm->L, name);
  lua_rawget(vm->L, -2);
  v = read_sora_value(vm, vm->L, -1, true);
  lua_pop(vm->L, 2);
  return v;
}

double sora_env_get_number(SoraVM *vm, SoraEnv env, const char *name, double fallback) {
  SoraValue v = sora_env_get_value(vm, env, name);
  return (v.kind == SORA_VAL_NUMBER) ? v.as.number : fallback;
}

const char *sora_env_get_string(SoraVM *vm, SoraEnv env, const char *name, const char *fallback) {
  SoraValue v = sora_env_get_value(vm, env, name);
  return (v.kind == SORA_VAL_STRING) ? v.as.string.data : fallback;
}

bool sora_exec_in_env(SoraVM *vm, SoraEnv env, const char *code, const char *chunk_name) {
  if (vm == NULL || code == NULL) return false;
  sora_clear_error(vm);
  if (luaL_loadbuffer(vm->L, code, strlen(code), chunk_name ? chunk_name : "=<env>") != 0) {
    set_err_from_stack(vm);
    return false;
  }
  if (!push_env_table(vm, env)) {
    lua_pop(vm->L, 1);
    set_err(vm, "invalid SoraEnv handle");
    return false;
  }
  lua_setfenv(vm->L, -2);
  if (lua_pcall(vm->L, 0, 0, 0) != 0) {
    set_err_from_stack(vm);
    return false;
  }
  return true;
}

bool sora_exec_file_in_env(SoraVM *vm, SoraEnv env, const char *path) {
  if (vm == NULL || path == NULL) return false;
  sora_clear_error(vm);
  if (luaL_loadfile(vm->L, path) != 0) {
    set_err_from_stack(vm);
    return false;
  }
  if (!push_env_table(vm, env)) {
    lua_pop(vm->L, 1);
    set_err(vm, "invalid SoraEnv handle");
    return false;
  }
  lua_setfenv(vm->L, -2);
  if (lua_pcall(vm->L, 0, 0, 0) != 0) {
    set_err_from_stack(vm);
    return false;
  }
  return true;
}

bool sora_call_in_env(SoraVM *vm, SoraEnv env, const char *func_name,
                      const SoraValue *args, int arg_count,
                      SoraValue *out_result) {
  if (vm == NULL || func_name == NULL) return false;
  sora_clear_error(vm);
  if (!push_env_table(vm, env)) {
    set_err(vm, "invalid SoraEnv handle");
    return false;
  }
  lua_pushstring(vm->L, func_name);
  lua_rawget(vm->L, -2);
  lua_remove(vm->L, -2); /* pop env table, leave function on top */
  return call_top_function(vm, args, arg_count, out_result);
}
