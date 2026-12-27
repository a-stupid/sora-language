# Sora

**Sora** is a standalone programming language whose VM and Garbage Collector are forked from **Lua 5.1.5**.
It breaks away from Lua and Luau — Sora is **not** a superset of Lua, and compiles through a clean `Source -> ast/ -> analysis/ -> compiler/ -> vm/` pipeline.

## Project Layout

```text
common/     Shared config, public C API, limits, opcodes, bitwise helpers (libsora_common.a)
ast/        Standalone lexer, AST nodes, arena allocator, parser, and dumper (libsora_ast.a)
analysis/   Standalone Go-style gradual static type checker (libsora_analysis.a)
compiler/   AST-to-bytecode compiler, codegen, and bytecode serializer (libsora_compiler.a)
vm/         Virtual machine, execution engine, GC, objects, readonly tables, bytecode loader (libsora_vm.a)
stdlib/     Standard libraries and auxlib (libsora_stdlib.a)
embed/      Easy-to-use high-level C/C++ embedding API (embed/sora_embed.h -> build/libsora.a)
cli/        Interpreter/REPL (bin/sora) and compiler/checker/disassembler/AST tool (bin/sorac)
docs/       Language reference (docs/lua51_diff.md) and C/C++ embedding guide (docs/embedding.md)
tests/      Split test files by feature (ast_test.c, embed_test.c, bitwise.sora, blocks.sora,
            compound.sora, const.sora, enum.sora, functions.sora, keywords.sora, loops.sora,
            match.sora, modules.sora, numbers.sora, types.sora, vm_gc.sora)
```

## Language Features

- **Brace-delimited blocks (`{ ... }`)**: replaced `then ... end`, `do ... end`, `elseif`, `repeat ... until`, and `function ... end`.
- **Removed Lua keywords**: `then`, `do`, `end`, `elseif`, `repeat`, `until` are now regular identifiers.
- **Number literals**: binary (`0b1010`), octal (`0o755`), decimal (`1_000_000`), hexadecimal (`0xDEAD_BEEF`, hex floats `0x1.8p2`), and `_` digit separators.
- **Go-style gradual type system** (erased at compile time, `any` fallback):
  - Variable & constant annotations: `const data string = "Unknown"`, `local count i32 = 0`
  - Function signatures: `function test(value f64) f64 { return value }`
  - Built-in types: `any`, `void`, `nil`, `bool`, `int`/`i32`/`i64`/`u32`/`u64`, `f32`/`f64`/`number`, `string`, `table`
  - Nullable `T?` with `or` narrowing (`local s string? = nil; const out string = s or "Unknown"`), arrays `[]T`, first-class function types `function(T1, T2) R`, and named `enum` types.
  - Untyped code and mixed expressions (like `const data = nil; local some = data and "Hello" or 1`) fall back cleanly to `any`.
- **Modernized & Bitwise Operators**:
  - Not-equal: `!=` (`~=` removed)
  - Power: `**` (right-associative)
  - Bitwise: `&` (AND), `|` (OR), `^` (XOR), `~` (NOT), `<<` (SHL), `>>` (SHR) with constant folding, native VM opcodes, and metamethods (`__band`, `__bor`, `__bxor`, `__shl`, `__shr`, `__bnot`)
  - Compound assignment: `+=`, `-=`, `*=`, `/=`, `%=`, `**=`, `&=`, `|=`, `^=`, `<<=`, `>>=`, `..=` with native `OP_COMPOUND` and in-place metamethods (`__iadd`, `__isub`, `__imul`, `__idiv`, `__imod`, `__ipow`, `__iband`, `__ibor`, `__ibxor`, `__ishl`, `__ishr`, `__iconcat`) plus fallback to binary metamethods
  - Logical: `not`, `and`, `or`
- **`const` bindings**: compile-time immutable locals and functions (`const x = 10`, `const function add(a, b) { ... }`).
- **`enum` declarations**: value enums with auto-increment from `0`, explicit expressions (great for bitflags), `const` binding, and runtime readonly tables (`OP_FREEZE`), plus `public enum`.
- **`match` (statement & expression)**: works both as a block statement (`match x { 1, 2 => { ... } _ => { ... } }`) and as a value expression (`const data = match x { 1 => "a", _ => "b" }`), evaluating the subject once with no fallthrough.
- **`public` module exports**: `public local`, `public const`, `public function`, and `public enum` automatically build and return the module's export table (no trailing `return` needed), with live updates for `public local`.
- **`continue` statement**: works in `while` and `for` loops with proper upvalue closing.
- **Parenthesized calls**: `f(...)` / `obj:m(...)` required so `{` starts blocks unambiguously.
- **Custom bytecode signature**: `\033SOR`.

See [docs/lua51_diff.md](docs/lua51_diff.md) for the complete breakdown of what Sora added, removed, and kept from Lua 5.1.5.

## Build, Run & Test

```bash
make                          # builds all subsystem libraries, bin/sora, and bin/sorac
make test                     # runs tests/ast_test.c + every tests/*.sora file
./bin/sora tests/types.sora   # run a single test or script
./bin/sorac -c file.sora      # parse and static type-check only
./bin/sorac -a file.sora      # parse and dump AST
./bin/sorac -l -p file.sora   # disassemble VM bytecode
make clean                    # remove build/ and bin/
```

## License / Attribution

The VM, GC, and base runtime are forked from Lua 5.1.5 (MIT License). See [COPYRIGHT](COPYRIGHT).
