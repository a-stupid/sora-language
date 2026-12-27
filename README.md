# Sora

**Sora** is a standalone programming language whose VM and Garbage Collector are forked from **Lua 5.1.5**.
It breaks away from Lua and Luau — Sora is **not** a superset of Lua, and compiles through a clean `Source -> ast/ -> compiler/ -> vm/` pipeline.

## Project Layout

```text
common/     Shared config, public C API, limits, opcodes, bitwise helpers (libsora_common.a)
ast/        Standalone lexer, AST nodes, arena allocator, parser, and dumper (libsora_ast.a)
compiler/   AST-to-bytecode compiler, codegen, and bytecode serializer (libsora_compiler.a)
vm/         Virtual machine, execution engine, GC, objects, readonly tables, bytecode loader (libsora_vm.a)
stdlib/     Standard libraries and auxlib (libsora_stdlib.a)
cli/        Interpreter/REPL (bin/sora) and compiler/disassembler/AST tool (bin/sorac)
tests/      Split test files by feature (ast_test.c, bitwise.sora, blocks.sora, const.sora,
            enum.sora, functions.sora, keywords.sora, loops.sora, match.sora, modules.sora, vm_gc.sora)
```

## Language Features

- **Brace-delimited blocks (`{ ... }`)**: replaced `then ... end`, `do ... end`, `elseif`, `repeat ... until`, and `function ... end`.
- **Removed Lua keywords**: `then`, `do`, `end`, `elseif`, `repeat`, `until` are now regular identifiers.
- **Modernized & Bitwise Operators**:
  - Not-equal: `!=` (`~=` removed)
  - Power: `**` (right-associative)
  - Bitwise: `&` (AND), `|` (OR), `^` (XOR), `~` (NOT), `<<` (SHL), `>>` (SHR) with constant folding, native VM opcodes, and metamethods (`__band`, `__bor`, `__bxor`, `__shl`, `__shr`, `__bnot`)
  - Logical: `not`, `and`, `or`
- **`const` bindings**: compile-time immutable locals and functions (`const x = 10`, `const function add(a, b) { ... }`).
- **`enum` declarations**: value enums with auto-increment from `0`, explicit expressions (great for bitflags), `const` binding, and runtime readonly tables (`OP_FREEZE`), plus `public enum`.
- **`match` (statement & expression)**: works both as a block statement (`match x { 1, 2 => { ... } _ => { ... } }`) and as a value expression (`const data = match x { 1 => "a", _ => "b" }`), evaluating the subject once with no fallthrough.
- **`public` module exports**: `public local`, `public const`, `public function`, and `public enum` automatically build and return the module's export table (no trailing `return` needed), with live updates for `public local`.
- **`continue` statement**: works in `while` and `for` loops with proper upvalue closing.
- **Parenthesized calls**: `f(...)` / `obj:m(...)` required so `{` starts blocks unambiguously.
- **Custom bytecode signature**: `\033SOR`.

## Build, Run & Test

```bash
make                          # builds all subsystem libraries, bin/sora, and bin/sorac
make test                     # runs tests/ast_test.c + every tests/*.sora file
./bin/sora tests/match.sora   # run a single test or script
./bin/sorac -a file.sora      # parse and dump AST
./bin/sorac -l -p file.sora   # disassemble VM bytecode
make clean                    # remove build/ and bin/
```

## License / Attribution

The VM, GC, and base runtime are forked from Lua 5.1.5 (MIT License). See [COPYRIGHT](COPYRIGHT).
