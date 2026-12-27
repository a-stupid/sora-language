/*
** Unit tests for Sora's high-level C embedding API (embed/sora_embed.h).
** Links ONLY against build/libsora.a.
*/

#include "embed/sora_embed.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct Player {
  const char *name;
  double hp;
} Player;

static SoraValue host_add(SoraCall *c, void *ud) {
  (void)ud;
  double a = sora_arg_number(c, 0, 0.0);
  double b = sora_arg_number(c, 1, 0.0);
  return sora_val_number(a + b);
}

static SoraValue host_heal(SoraCall *c, void *ud) {
  Player *p = (Player *)ud;
  double amt = sora_arg_number(c, 0, 0.0);
  if (amt < 0) {
    return sora_call_error(c, "heal amount must be non-negative");
  }
  p->hp += amt;
  return sora_val_number(p->hp);
}

static SoraValue engine_greet(SoraCall *c, void *ud) {
  static char buf[64];
  const char *prefix = (const char *)ud;
  const char *who = sora_arg_string(c, 0, "world");
  snprintf(buf, sizeof(buf), "%s, %s!", prefix, who);
  return sora_val_string(buf);
}

static void test_basic_exec_eval_and_globals(void) {
  SoraVM *vm = sora_new();
  SoraValue res;
  assert(vm != NULL);

  /* Set & get globals from C */
  sora_set_int(vm, "port", 8080);
  sora_set_string(vm, "title", "SoraEngine");
  sora_set_bool(vm, "debug_mode", true);
  assert(sora_has_global(vm, "port"));
  assert(sora_get_int(vm, "port", 0) == 8080);
  assert(strcmp(sora_get_string(vm, "title", ""), "SoraEngine") == 0);
  assert(sora_get_bool(vm, "debug_mode", false) == true);

  /* Execute Sora code using injected globals & compound ops */
  assert(sora_exec(vm,
      "port += 1\n"
      "title ..= \" v1\"\n"
      "function double_it(x f64) f64 { return x * 2 }\n"));

  assert(sora_get_int(vm, "port", 0) == 8081);
  assert(strcmp(sora_get_string(vm, "title", ""), "SoraEngine v1") == 0);

  /* Call Sora function from C */
  assert(sora_call1(vm, "double_it", sora_val_number(21.5), &res));
  assert(res.kind == SORA_VAL_NUMBER && res.as.number == 43.0);

  /* Eval expression */
  assert(sora_eval(vm, "return 0b1010 + 0o10 + 0x10", &res));
  assert(res.kind == SORA_VAL_NUMBER && res.as.number == 34.0);

  /* Static check without execution */
  assert(sora_check(vm, "const s string = \"ok\"", "good.sora"));
  assert(!sora_check(vm, "const s string = 123", "bad.sora"));
  assert(strstr(sora_last_error(vm), "type error") != NULL);

  /* GC & raw state */
  sora_gc_collect(vm);
  assert(sora_memory_kb(vm) > 0);
  assert(sora_raw_state(vm) != NULL);

  sora_free(vm);
  puts("[PASS] embed_test: basic exec, eval, globals, sora_call, sora_check");
}

static void test_host_functions_and_modules(void) {
  SoraVM *vm = sora_new();
  Player hero = { "Aria", 50.0 };
  SoraValue res;

  sora_register(vm, "c_add", host_add, NULL);
  sora_register(vm, "heal", host_heal, &hero);
  sora_register_module(vm, "Engine", "greet", engine_greet, (void *)"Hello");

  assert(sora_eval(vm, "return c_add(12, 30)", &res));
  assert(res.kind == SORA_VAL_NUMBER && res.as.number == 42.0);

  assert(sora_eval(vm, "return heal(25)", &res));
  assert(res.kind == SORA_VAL_NUMBER && res.as.number == 75.0);
  assert(hero.hp == 75.0);

  assert(sora_eval(vm, "return Engine.greet(\"Sora\")", &res));
  assert(res.kind == SORA_VAL_STRING && strcmp(res.as.string.data, "Hello, Sora!") == 0);

  /* Host function raising an error cleanly */
  assert(!sora_exec(vm, "heal(-5)"));
  assert(strstr(sora_last_error(vm), "non-negative") != NULL);

  sora_free(vm);
  puts("[PASS] embed_test: host C functions, userdata, modules, and error reporting");
}

static void test_sandbox_and_locked_globals(void) {
  SoraOptions opts = sora_default_options();
  SoraVM *vm;
  SoraValue res;
  opts.sandboxed = true;
  opts.lock_globals = true;

  vm = sora_new_with(opts);
  assert(vm != NULL);

  /* Sandboxed VM removes io/os/debug/package/dofile/loadfile */
  assert(!sora_has_global(vm, "io"));
  assert(!sora_has_global(vm, "os"));
  assert(!sora_has_global(vm, "debug"));
  assert(!sora_has_global(vm, "dofile"));
  assert(sora_has_global(vm, "math"));
  assert(sora_has_global(vm, "string"));

  /* C host can still inject globals even with lock_globals=true */
  sora_set_number(vm, "GRAVITY", 9.8);
  assert(sora_eval(vm, "local g f64 = GRAVITY; return g * 2", &res));
  assert(res.kind == SORA_VAL_NUMBER && res.as.number > 19.5 && res.as.number < 19.7);

  /* Script accidental global write is rejected! */
  assert(!sora_exec(vm, "oops_typo = 123"));
  assert(strstr(sora_last_error(vm), "locked") != NULL);

  sora_free(vm);
  puts("[PASS] embed_test: sandboxed stdlib and lock_globals protection");
}

static void test_per_script_custom_envs(void) {
  SoraVM *vm = sora_new();
  Player p1 = { "Knight", 100.0 };
  Player p2 = { "Mage", 60.0 };
  SoraEnv env1 = sora_env_new(vm, true);
  SoraEnv env2 = sora_env_new(vm, true);
  SoraValue res;

  sora_env_set_string(vm, env1, "ROLE", "Knight");
  sora_env_set_number(vm, env1, "hp", p1.hp);
  sora_env_set_func(vm, env1, "heal", host_heal, &p1);

  sora_env_set_string(vm, env2, "ROLE", "Mage");
  sora_env_set_number(vm, env2, "hp", p2.hp);
  sora_env_set_func(vm, env2, "heal", host_heal, &p2);

  /* Same script logic sees totally different C-injected environments! */
  const char *script =
      "hp = heal(10)\n"
      "function status() string { return ROLE .. \":\" .. hp }\n";

  assert(sora_exec_in_env(vm, env1, script, "knight.sora"));
  assert(sora_exec_in_env(vm, env2, script, "mage.sora"));

  assert(sora_env_get_number(vm, env1, "hp", 0) == 110.0);
  assert(sora_env_get_number(vm, env2, "hp", 0) == 70.0);

  assert(sora_call_in_env(vm, env1, "status", NULL, 0, &res));
  assert(strcmp(res.as.string.data, "Knight:110") == 0);

  assert(sora_call_in_env(vm, env2, "status", NULL, 0, &res));
  assert(strcmp(res.as.string.data, "Mage:70") == 0);

  /* Neither script leaked into _G */
  assert(!sora_has_global(vm, "ROLE"));
  assert(!sora_has_global(vm, "status"));

  sora_env_free(vm, env1);
  sora_env_free(vm, env2);
  sora_free(vm);
  puts("[PASS] embed_test: per-script isolated SoraEnv game sandboxes");
}

int main(void) {
  test_basic_exec_eval_and_globals();
  test_host_functions_and_modules();
  test_sandbox_and_locked_globals();
  test_per_script_custom_envs();
  return 0;
}
