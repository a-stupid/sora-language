# Embedding Sora in C / C++

Sora ships with an ergonomic, zero-stack-juggling C/C++ embedding API in [`embed/sora_embed.h`](../embed/sora_embed.h) and compiles everything into a single static library: **`build/libsora.a`**.

## 1. Build & Link

```bash
make   # builds build/libsora.a, bin/sora, bin/sorac
```

Link your C/C++ program directly against `build/libsora.a`:

```bash
# Linux
cc my_game.c -I. build/libsora.a -lm -ldl -o my_game

# macOS
cc my_game.c -I. build/libsora.a -lm -o my_game

# Windows (MinGW)
gcc my_game.c -I. build/libsora.a -lm -static-libgcc -o my_game.exe
```

---

## 2. Quick Start (10 Lines of C)

```c
#include "embed/sora_embed.h"
#include <stdio.h>

static SoraValue host_add(SoraCall *c, void *ud) {
    (void)ud;
    double a = sora_arg_number(c, 0, 0.0);
    double b = sora_arg_number(c, 1, 0.0);
    return sora_val_number(a + b);
}

int main(void) {
    SoraVM *vm = sora_new();

    sora_register(vm, "host_add", host_add, NULL);
    sora_set_string(vm, "ENGINE", "SoraGame");

    if (!sora_exec(vm,
        "function on_update(dt f64) f64 {\n"
        "    return host_add(dt, 10)\n"
        "}\n")) {
        fprintf(stderr, "Error: %s\n", sora_last_error(vm));
    }

    SoraValue result;
    if (sora_call1(vm, "on_update", sora_val_number(0.016), &result)) {
        printf("Result = %.3f\n", result.as.number);
    }

    sora_free(vm);
    return 0;
}
```

---

## 3. Game Scripting: Sandboxed VM + Locked Globals + Custom `SoraEnv`

Each script or entity can receive its own isolated environment injected from C, while preventing accidental global writes and blocking filesystem/OS access:

```c
#include "embed/sora_embed.h"
#include <stdio.h>

typedef struct { double hp; } Entity;

static SoraValue entity_heal(SoraCall *c, void *ud) {
    Entity *e = (Entity *)ud;
    double amt = sora_arg_number(c, 0, 0.0);
    if (amt < 0) return sora_call_error(c, "amount must be >= 0");
    e->hp += amt;
    return sora_val_number(e->hp);
}

int main(void) {
    SoraOptions opts = sora_default_options();
    opts.sandboxed = true;     /* disables io, os, debug, package, dofile, loadfile */
    opts.lock_globals = true;  /* blocks accidental script writes to _G */

    SoraVM *vm = sora_new_with(opts);

    /* Host C APIs still inject freely into _G or module tables */
    sora_set_number(vm, "GRAVITY", 9.81);

    /* Per-entity isolated environment (inherits safe globals like math/string/GRAVITY) */
    Entity player = { 80.0 };
    SoraEnv env = sora_env_new(vm, true);
    sora_env_set_string(vm, env, "NAME", "Hero");
    sora_env_set_func(vm, env, "heal", entity_heal, &player);

    sora_exec_in_env(vm, env,
        "local new_hp f64 = heal(20)\n"
        "function describe() string { return NAME .. \":\" .. new_hp }\n",
        "hero.sora");

    SoraValue out;
    if (sora_call_in_env(vm, env, "describe", NULL, 0, &out)) {
        printf("%s\n", out.as.string.data); /* Hero:100 */
    }

    sora_env_free(vm, env);
    sora_free(vm);
    return 0;
}
```

---

## 4. API Overview

| Group | Functions |
|---|---|
| **Lifecycle** | `sora_default_options`, `sora_new`, `sora_new_with`, `sora_free`, `sora_last_error`, `sora_clear_error`, `sora_gc_collect`, `sora_memory_kb`, `sora_raw_state` |
| **Execute & Check** | `sora_exec`, `sora_exec_named`, `sora_exec_file`, `sora_eval`, `sora_check` |
| **Globals** | `sora_set_nil/bool/number/int/string/userdata/value`, `sora_has_global`, `sora_get_bool/number/int/string/userdata/value` |
| **Host C Callbacks** | `sora_register`, `sora_register_module`, `sora_arg_count`, `sora_arg*`, `sora_call_vm`, `sora_call_error` |
| **Call Sora from C** | `sora_call`, `sora_call0`, `sora_call1`, `sora_call2` |
| **Custom Environments** | `sora_env_new`, `sora_env_free`, `sora_env_set_*`, `sora_env_get_*`, `sora_exec_in_env`, `sora_exec_file_in_env`, `sora_call_in_env` |

Need full low-level Lua 5.1.5 stack control (tables, metatables, full userdata, coroutines)? Call `lua_State *L = sora_raw_state(vm)` at any time.
