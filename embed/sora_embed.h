/*
** Sora Embedding API (embed/sora_embed.h)
** High-level, easy-to-use C/C++ API for embedding Sora in games and applications.
** Zero manual Lua stack juggling required; use sora_raw_state() if you ever need
** direct access to the underlying Lua 5.1.5 C API.
*/

#ifndef SORA_EMBED_H
#define SORA_EMBED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declarations */
typedef struct lua_State lua_State;
typedef struct SoraVM SoraVM;
typedef struct SoraCall SoraCall;

/* Handle to a custom script environment table (0 = invalid) */
typedef int SoraEnv;

/* =========================================================================
** Value Type
** ========================================================================= */

typedef enum SoraValKind {
  SORA_VAL_NIL = 0,
  SORA_VAL_BOOL,
  SORA_VAL_NUMBER,
  SORA_VAL_STRING,
  SORA_VAL_USERDATA,
  SORA_VAL_OTHER
} SoraValKind;

typedef struct SoraValue {
  SoraValKind kind;
  union {
    bool boolean;
    double number;
    struct {
      const char *data;
      size_t len;
    } string;
    void *userdata;
  } as;
} SoraValue;

SoraValue sora_val_nil(void);
SoraValue sora_val_bool(bool b);
SoraValue sora_val_number(double n);
SoraValue sora_val_int(int64_t n);
SoraValue sora_val_string(const char *s);
SoraValue sora_val_lstring(const char *s, size_t len);
SoraValue sora_val_userdata(void *ptr);

/* Host C callback signature */
typedef SoraValue (*SoraCFunc)(SoraCall *call, void *userdata);

/* =========================================================================
** VM Lifecycle & Configuration
** ========================================================================= */

typedef struct SoraOptions {
  bool open_stdlib;   /* open standard libraries (default: true) */
  bool sandboxed;     /* omit io, os, debug, package for safe game scripting (default: false) */
  bool lock_globals;  /* block accidental script writes to _G; C host APIs still work (default: false) */
} SoraOptions;

SoraOptions sora_default_options(void);
SoraVM     *sora_new(void);
SoraVM     *sora_new_with(SoraOptions opts);
void        sora_free(SoraVM *vm);

const char *sora_last_error(const SoraVM *vm);
void        sora_clear_error(SoraVM *vm);
lua_State  *sora_raw_state(SoraVM *vm);

/* GC control helpers (useful for game frame budgets) */
void   sora_gc_collect(SoraVM *vm);
size_t sora_memory_kb(SoraVM *vm);

/* =========================================================================
** Executing & Checking Scripts
** ========================================================================= */

bool sora_exec(SoraVM *vm, const char *code);
bool sora_exec_named(SoraVM *vm, const char *code, size_t len, const char *chunk_name);
bool sora_exec_file(SoraVM *vm, const char *path);
bool sora_eval(SoraVM *vm, const char *code, SoraValue *out_result);
bool sora_check(SoraVM *vm, const char *code, const char *chunk_name);

/* =========================================================================
** Globals (C <-> Sora)
** ========================================================================= */

void        sora_set_nil(SoraVM *vm, const char *name);
void        sora_set_bool(SoraVM *vm, const char *name, bool val);
void        sora_set_number(SoraVM *vm, const char *name, double val);
void        sora_set_int(SoraVM *vm, const char *name, int64_t val);
void        sora_set_string(SoraVM *vm, const char *name, const char *val);
void        sora_set_userdata(SoraVM *vm, const char *name, void *ptr);
void        sora_set_value(SoraVM *vm, const char *name, SoraValue val);

bool        sora_has_global(SoraVM *vm, const char *name);
bool        sora_get_bool(SoraVM *vm, const char *name, bool fallback);
double      sora_get_number(SoraVM *vm, const char *name, double fallback);
int64_t     sora_get_int(SoraVM *vm, const char *name, int64_t fallback);
const char *sora_get_string(SoraVM *vm, const char *name, const char *fallback);
void       *sora_get_userdata(SoraVM *vm, const char *name);
SoraValue   sora_get_value(SoraVM *vm, const char *name);

/* =========================================================================
** Host C Functions & Modules
** ========================================================================= */

void sora_register(SoraVM *vm, const char *name, SoraCFunc fn, void *userdata);
void sora_register_module(SoraVM *vm, const char *module_name,
                          const char *func_name, SoraCFunc fn, void *userdata);

/* Read arguments inside a SoraCFunc callback (0-indexed) */
int         sora_arg_count(const SoraCall *call);
SoraValue   sora_arg(const SoraCall *call, int index);
bool        sora_arg_bool(const SoraCall *call, int index, bool fallback);
double      sora_arg_number(const SoraCall *call, int index, double fallback);
int64_t     sora_arg_int(const SoraCall *call, int index, int64_t fallback);
const char *sora_arg_string(const SoraCall *call, int index, const char *fallback);
void       *sora_arg_userdata(const SoraCall *call, int index);
SoraVM     *sora_call_vm(const SoraCall *call);
SoraValue   sora_call_error(SoraCall *call, const char *fmt, ...);

/* =========================================================================
** Calling Sora Functions from C
** ========================================================================= */

bool sora_call(SoraVM *vm, const char *func_name,
               const SoraValue *args, int arg_count,
               SoraValue *out_result);
bool sora_call0(SoraVM *vm, const char *func_name, SoraValue *out_result);
bool sora_call1(SoraVM *vm, const char *func_name, SoraValue a1, SoraValue *out_result);
bool sora_call2(SoraVM *vm, const char *func_name, SoraValue a1, SoraValue a2, SoraValue *out_result);

/* =========================================================================
** Per-Script Custom Environments (Game Scripting Sandboxes)
** ========================================================================= */

SoraEnv     sora_env_new(SoraVM *vm, bool inherit_globals);
void        sora_env_free(SoraVM *vm, SoraEnv env);
void        sora_env_set_value(SoraVM *vm, SoraEnv env, const char *name, SoraValue val);
void        sora_env_set_bool(SoraVM *vm, SoraEnv env, const char *name, bool val);
void        sora_env_set_number(SoraVM *vm, SoraEnv env, const char *name, double val);
void        sora_env_set_int(SoraVM *vm, SoraEnv env, const char *name, int64_t val);
void        sora_env_set_string(SoraVM *vm, SoraEnv env, const char *name, const char *val);
void        sora_env_set_userdata(SoraVM *vm, SoraEnv env, const char *name, void *ptr);
void        sora_env_set_func(SoraVM *vm, SoraEnv env, const char *name, SoraCFunc fn, void *userdata);
SoraValue   sora_env_get_value(SoraVM *vm, SoraEnv env, const char *name);
double      sora_env_get_number(SoraVM *vm, SoraEnv env, const char *name, double fallback);
const char *sora_env_get_string(SoraVM *vm, SoraEnv env, const char *name, const char *fallback);

bool sora_exec_in_env(SoraVM *vm, SoraEnv env, const char *code, const char *chunk_name);
bool sora_exec_file_in_env(SoraVM *vm, SoraEnv env, const char *path);
bool sora_call_in_env(SoraVM *vm, SoraEnv env, const char *func_name,
                      const SoraValue *args, int arg_count,
                      SoraValue *out_result);

#ifdef __cplusplus
}
#endif

#endif /* SORA_EMBED_H */
