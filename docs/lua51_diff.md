# Sora vs Lua 5.1.5 — Language & Runtime Reference

Sora is a standalone programming language forked from **Lua 5.1.5**'s Virtual Machine and Garbage Collector.
Sora breaks away from Lua and Luau — it is **not** a superset of Lua.

This document lists clearly:
1. What Sora **added**
2. What Sora **removed or changed** from Lua 5.1.5
3. What is **still Lua 5.1.5** (VM, GC, Runtime, C API, Stdlib)
4. Guidance on **Globals & Host Environments for Game Scripting**

---

## 1. Added in Sora

### Syntax & Control Flow
| Feature | Syntax / Details |
|---|---|
| **Brace blocks (`{ ... }`)** | `if cond { ... } else if cond2 { ... } else { ... }`, `while cond { ... }`, `for i = 1, 10 { ... }`, `function f() { ... }`, standalone `{ ... }` block. |
| **`continue` statement** | Skips to the next iteration in `while`, numeric `for`, and generic `for ... in` loops with proper `OP_CLOSE` upvalue closing. |
| **`const` bindings** | Compile-time immutable locals and functions (`const x = 10`, `const function add(a, b) { ... }`), enforced across nested closures/upvalues. |
| **`public` module exports** | Top-level `public local`, `public const`, `public function`, and `public enum` automatically build and return the module's export table without a trailing `return`. `public local` writes stay synchronized with the exported table. |
| **Value `enum`** | `enum`, `local enum`, and `public enum` with auto-increment from `0`, explicit expressions (great for bitflags), `const` binding, and runtime readonly table via `OP_FREEZE` (`Table.readonly`). |
| **`match` (statement & expression)** | Multi-pattern arms and `_` wildcard with no fallthrough; subject evaluated strictly once.<br>Statement: `match x { 1, 2 => { ... } _ => { ... } }`<br>Expression: `const label = match x { 1 => "one", _ => "other" }` |

### Operators, VM Opcodes & Metamethods
| Feature | Details |
|---|---|
| **Modernized operators** | `!=` (not-equal), `**` (right-associative exponentiation). |
| **Bitwise operators** | `&` (AND), `\|` (OR), `^` (XOR), `~` (unary NOT), `<<` (SHL), `>>` (SHR) with compile-time constant folding. |
| **Bitwise VM opcodes & metamethods** | Opcodes `OP_BAND`, `OP_BOR`, `OP_BXOR`, `OP_SHL`, `OP_SHR`, `OP_BNOT`; metamethods `__band`, `__bor`, `__bxor`, `__shl`, `__shr`, `__bnot`. |
| **Compound assignment** | `+=`, `-=`, `*=`, `/=`, `%=`, `**=`, `&=`, `\|=`, `^=`, `<<=`, `>>=`, `..=`. Evaluates LHS object/index strictly once; rejects `const` targets at compile time. |
| **Number bases & separators** | Binary `0b`/`0B` (`0b1111_0000`), octal `0o`/`0O` (`0o755`), hexadecimal `0x`/`0X` (`0xDEAD_BEEF`, plus hex floats `0x1.8p2`), decimal with `_` digit separators (`1_000_000`), and `tonumber("0b...")` / `tonumber("0o...")`. |
| **In-place metamethods (`__i*`)** | Single VM opcode `OP_COMPOUND` dispatches `__iadd`, `__isub`, `__imul`, `__idiv`, `__imod`, `__ipow`, `__iband`, `__ibor`, `__ibxor`, `__ishl`, `__ishr`, `__iconcat` on LHS before falling back to binary metamethods (`__add`..`__concat`). Supports both void in-place mutation (preserving `self` if `nil` is returned) and replacement return values. |
| **Readonly table freeze** | `OP_FREEZE` sets `Table.readonly = 1`, rejecting runtime mutations (`attempt to modify readonly table`). |

### Type System, Architecture & Tooling
| Feature | Details |
|---|---|
| **Go-style gradual type system (`analysis/`)** | Erased at compile time (zero runtime overhead), with `any` fallback:<br>- Annotations: `const data string = "Unknown"`, `function test(value f64) f64 { return value }`<br>- Built-ins: `any`, `void`, `nil`, `bool`, `int`/`i32`/`i64`/`u32`/`u64`, `f32`/`f64`/`number`, `string`, `table`<br>- Compound types: nullable `T?` (narrows on `or`), arrays `[]T`, first-class `function(T1, T2) R`, named `enum` types (checks unknown variants & assignments)<br>- Gradual fallback: untyped code & mixed expressions like `data and "Hello" or 1` cleanly resolve to `any`. |
| **Standalone `ast/` & `analysis/` libraries** | Clean pipeline `Source -> ast/ -> analysis/ -> compiler/ -> vm/`. Both `libsora_ast.a` and `libsora_analysis.a` have zero VM/GC dependencies (ready for LSP / IDE tooling). |
| **CLI tools & bytecode** | `bin/sora` (interpreter/REPL) and `bin/sorac` with `-a`/`--ast` (AST dump), `-c`/`--check` (parse + typecheck), `-l` (bytecode disassembler). Custom bytecode signature `\033SOR`, `.sora` module extension, `SORA_PATH`/`SORA_CPATH`/`SORA_INIT`. |

---

## 2. Removed or Changed from Lua 5.1.5

| Lua 5.1.5 Feature | Status in Sora |
|---|---|
| `then`, `do`, `end`, `elseif` | **Removed** as keywords (replaced by `{ ... }` and `else if`). They are now ordinary identifiers. |
| `repeat ... until` | **Removed** as keywords (use `while` + `break` / `continue`). `repeat` and `until` are now ordinary identifiers. |
| `~=` (not-equal) | **Removed** — replaced by `!=`. (`~` is now unary bitwise NOT.) |
| `^` (exponentiation) | **Changed** — `^` is now **bitwise XOR**; exponentiation moved to `**`. |
| Unparenthesized calls (`f"str"`, `f{...}`) | **Removed** — calls must use parentheses (`f("str")`, `f({...})`) so `{` starts blocks unambiguously. |
| Legacy single-pass lexer/parser (`llex.c`, `lparser.c`) | **Replaced** by the two-stage `ast/` + `analysis/` + `compiler/compiler.c` pipeline. |
| Bytecode header `\033Lua` | **Changed** to `\033SOR` (incompatible with Lua 5.1 bytecode by design). |

---

## 3. Still Lua 5.1.5 (Inherited Runtime, VM, GC & Stdlib)

The core execution engine and runtime semantics remain faithfully based on **Lua 5.1.5**:

- **Virtual Machine (`vm/vm.c`, `vm/exec.c`)**: Register-based 32-bit instruction VM (`iABC`, `iABx`, `iAsBx`), tail-call optimization, varargs (`...`), multiple return values, `for` numeric and generic iterator loops, coroutines (`coroutine.*`).
- **Garbage Collector (`vm/gc.c`)**: Incremental mark-and-sweep collector with weak tables (`__mode = "k" | "v" | "kv"`), userdata finalizers (`__gc`), and write barriers.
- **Data Types & Representation (`vm/object.h`, `vm/table.c`, `vm/string.c`)**:
  - 8 runtime types: `nil`, `boolean`, `number` (IEEE-754 `double` by default), `string` (interned), `table` (hybrid array + hash, 1-based convention), `function` (Sora closures with lexical upvalues + C functions), `userdata` / `lightuserdata`, `thread`.
  - No built-in `struct` / `class` — custom objects and operator overloading use **tables + metatables** (`__index`, `__newindex`, `__call`, `__tostring`, `__eq`, `__lt`, `__le`, `__len`, `__unm`, `__add`..`__concat`, plus Sora's `__band`..`__bnot` and `__iadd`..`__iconcat`).
- **Globals & Function Environments (`vm/vm.c`, `vm/api.c`)**:
  - `OP_GETGLOBAL` / `OP_SETGLOBAL` read/write through each closure's `env` table (`cl->env`, default `_G`).
  - `getfenv` / `setfenv` and C API `lua_setfenv` / `lua_getfenv` / `LUA_GLOBALSINDEX` still work identically to Lua 5.1.5.
- **C API (`common/sora.h`, `vm/api.c`, `stdlib/auxlib.h`)**: Full stack-based Lua 5.1.5 C embedding API (`lua_open`, `lua_pcall`, `lua_push*`, `lua_to*`, `luaL_newmetatable`, `luaL_register`, etc.).
- **Standard Library (`stdlib/`)**:
  - `base` (`print`, `assert`, `error`, `pcall`, `xpcall`, `type`, `tostring`, `tonumber`, `pairs`, `ipairs`, `next`, `select`, `unpack`, `setmetatable`, `getmetatable`, `rawget`, `rawset`, `rawequal`, `loadstring`, `loadfile`, `dofile`, `collectgarbage`, `getfenv`, `setfenv`)
  - `string`, `table`, `math`, `io`, `os`, `debug`, `package` (`require`, `package.path`, `package.cpath`, `package.loaded`, `package.preload`).

---

## 4. Globals & Game Scripting Design Notes

For a **game scripting language** embedded in C/C++, **do not remove global reading / host environments** — games rely heavily on injecting host APIs from C into script environments (`World`, `Input`, `Time`, `Entity`, `print`, `math`, per-entity sandboxed `env` via `lua_setfenv`).

What causes bugs in Lua game scripts is **not global reading**, but **accidental implicit global writes** (typos like `helth = 10` silently creating a new global variable instead of failing).

Recommended evolution path for Sora as a game scripting language:
1. **Keep `cl->env` / `lua_setfenv` / global reads** so C/C++ hosts can freely expose different APIs per script/sandbox/level.
2. **Keep `_G` for host injection**, and if desired later, add a strict mode or require explicit `global` declarations for script-side global writes while still allowing reading any C-injected host symbol (or lock `_G` with a `__newindex` metatable from C in the game engine — which already works out of the box today!).
