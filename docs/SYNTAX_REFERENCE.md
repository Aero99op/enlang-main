# Enlng Complete Syntax, C FFI & VS Code LSP Reference

> Authoritative reference verified directly against the C99 lexer (`src/enlng_lexer.c`), parser (`src/enlng_parser.c`), runtime (`src/enlng_runtime.h`), language server (`src/enlng_lsp.c`), and the live standard library and test suite (`src/prelude.enlng`, `lib_*.enlng`, `tests/interp_parity/`).

---

## Table of Contents

1. [Program Structure, Comments & Indentation](#1-program-structure-comments--indentation)
2. [Literals & Values](#2-literals--values)
3. [Silent Words, `@word` Escapes & Connector Meanings](#3-silent-words-word-escapes--connector-meanings)
4. [Declarations, Destructuring & Mutations](#4-declarations-destructuring--mutations)
5. [4-Way Property, Index & Slice Access](#5-4-way-property-index--slice-access)
6. [Word vs. Symbol Operators & Precedence](#6-word-vs-symbol-operators--precedence)
7. [Conditionals & Value Matching](#7-conditionals--value-matching)
8. [Loops & List Comprehensions](#8-loops--list-comprehensions)
9. [Functions, Both Dialects, Named Inputs, Kinds & Lambdas](#9-functions-both-dialects-named-inputs-kinds--lambdas)
10. [Object-Oriented Programming (Classes & MRO)](#10-object-oriented-programming-classes--mro)
11. [Modules & Packages (`use ... as ...`)](#11-modules--packages-use--as-)
12. [Error Handling, Cleanup & Traces (`try` / `defer` / `always do:`)](#12-error-handling-cleanup--traces-try--defer--always-do)
13. [Concurrency (`run together:`)](#13-concurrency-run-together)
14. [Tests & Checks (`test` / `check`)](#14-tests--checks-test--check)
15. [Bytes, File I/O, Networking & Web Server (`serve`)](#15-bytes-file-io-networking--web-server-serve)
16. [Native C Library Calls (C FFI)](#16-native-c-library-calls-c-ffi)
17. [VS Code Extension `v2.0.0` (`enlng lsp`) Setup Guide](#17-vs-code-extension-v200-enlng-lsp-setup-guide)

---

## 1. Program Structure, Comments & Indentation

### Line 1 Domain Guard (`type enlng`)

Every `.enlng` source file and imported module **must** begin with `type enlng` as its first non-blank, non-comment statement. Omitting it or specifying another domain produces a `[DOMAIN ERROR]`.

```enlng
type enlng

show "Hello from Enlng!"
```

### Comments

Single-line comments start with `#` and run to the end of the line. Blank lines and comment-only lines do not change the active indentation level.

```enlng
# Top-level comment
remember rate as 0.18   # Inline comment
```

### Indentation Blocks

Blocks are introduced by `:` and either:
- **Multi-line indented block:** subsequent lines indented deeper than the header line (each `\t` counts as 4 spaces). Matching dedents close the block.
- **Single-line inline block:** a single statement on the same line right after `:` (for example, `when n <= 0: give 1` or `"red": show "stop"`).

### Disallowed Punctuation

Characters `&`, `|`, `^`, `~`, `$`, `?`, `` ` ``, and `\` (outside string literals) are not part of Enlng and are rejected before execution (with hints to use `and`, `or`, `bit_and`, `bit_or`, `bit_xor`, `bit_not`, or `pow`). Note that `&&` and `||` are lexed as `and` / `or`.

---

## 2. Literals & Values

| Category | Examples | Notes |
|---|---|---|
| **Whole number** | `42`, `-7`, `1_000_000`, `0xFF`, `0b1010` | 64-bit signed integer (`int64_t`) up to `9223372036854775807`. Hex/binary literals exceeding `INT64_MAX` are rejected; decimal integers larger than 64 bits promote automatically to arbitrary-precision big integers (`ENLNG_VAL_BIG`). |
| **Decimal** | `3.14`, `1e3`, `2.5e-3`, `1_000.5` | IEEE-754 `double`. |
| **Text (String)** | `"hello"`, `'hello'`, `"""multi\nline"""` | UTF-8 strings (character-indexed). Escape sequences: `\n`, `\t`, `\r`, `\\`, `\"`, `\'`. Triple-quoted strings span multiple lines (`\r\n` normalized to `\n`). |
| **Formatted text (f-string)** | `f"Hi {name}, next: {age plus 1}!"` | Requires `f` directly adjacent to `"` or `'`. Interpolated expressions convert via `to_text(...)`. Use `{{` and `}}` for literal braces. |
| **Boolean** | `true`, `false` | Truthiness: `false`, `null`, `0`, `0.0`, `""`, `[]`, `{}` are falsy; other values are truthy. |
| **Null** | `null`, `none`, `nothing` | All three lex to `null`. |
| **List** | `[1, 2, 3]`, `[]` | Ordered, dynamically resizable heterogeneous array. Multi-line literals are allowed. |
| **Map** | `{"name": "Asha", age: 30}`, `{}` | Key-value dictionary. Keys can be string literals or bare identifiers (stored as text keys). |

---

## 3. Silent Words, `@word` Escapes & Connector Meanings

### Silent Words (`the`, `that`, `it`) and Contextual Articles (`a`, `an`)

- **Globally silent words:** `the`, `that`, and `it` are absorbed by the lexer anywhere outside strings and comments (`src/enlng_lexer.c`):
  ```enlng
  remember the name and the age from the person
  check that value is a number
  when the left of the pair is greater than the right of the pair:
      swap pair
  ```
- **Contextual articles (`a`, `an`):** `a` and `an` are **not** globally dropped by the lexer so single-letter variable names like `a` continue to work (`a is a` checks if `a` equals `a`). They are absorbed only in:
  - Kind predicates: `x is a number`, `x is not a whole number`, `x is an ...`
  - Class instance checks: `rex is a Dog`
  - C FFI signature blocks: `check that x is a decimal`, `give a decimal`

### `@word` Identifier Escapes

Prefixing any word with `@` forces the lexer to emit it as a plain identifier (`@times`, `@show`, `@stop`, `@from`, `@if`, `@when`, `@fail`, `@new`, `@class`, `@self`, `@slc`, `@count`, `@return`, `@for`, `@int`), while keeping the unescaped keyword active:

```enlng
remember @times as 3
show 2 times @times      # prints 6

function @slc with x:
    give "mine"
show @slc(1)             # prints mine
show slc([1, 2, 3], 1)   # still calls built-in slc -> [2, 3]
```

> `@` must be immediately followed by `[A-Za-z_]`; a lone `@` is a syntax error.

### Connector & Preposition Meanings

| Connector | Role(s) in the C Parser | Example |
|---|---|---|
| `as` | 1. Variable/constant binding<br>2. Default parameter value<br>3. Named argument in calls<br>4. Object field initialization in `new`<br>5. Module alias<br>6. Error variable binding<br>7. C FFI symbol alias<br>8. Optional connector in `arrange` | `remember x as 10`<br>`function greet with name, greeting as "Hi":`<br>`area with width as 3 and height as 4`<br>`new Dog with name as "Rex"`<br>`use "tools.enlng" as tools`<br>`on error as problem:`<br>`function c_abs with n from "libc" as "abs":` |
| `from` | 1. Range loop lower bound<br>2. Destructuring source<br>3. Class inheritance<br>4. Superclass method call<br>5. C FFI library source<br>6. Bytes / socket / string ops | `for i from 1 to 10:`<br>`remember x and y from point`<br>`class Dog inherits from Animal:`<br>`call speak from Animal on rex`<br>`function cos with x from "libm":`<br>`read bytes from "a.bin"`, `accept from server`, `trim spaces from s`, `string_remove from s at 0` |
| `with` (alias `needs`) | 1. Function / method / lambda parameter list<br>2. Function / OOP / `new` call arguments<br>3. Built-in expression / statement connectors | `function add with a, b:`<br>`add with 2, 3` / `tell rex to learn with "sit"`<br>`split raw with "\|"`, `join words with ", "`, `replace "a" with "b" in s`, `swap a with b` |
| `is a` / `is an` | 1. Runtime & static kind predicate (`number`, `whole number`, `small number`, `decimal`, `text`, `list`, `map`, `function`, `pointer`)<br>2. OOP `instanceof` check | `5 is a whole number`<br>`3 is not a text`<br>`rex is a Dog` |
| `of` | 1. Property / map field access & mutation<br>2. Built-in prefix operations<br>3. Exponentiation | `name of user`, `change name of rex to "Max"`<br>`count of xs`, `length of s`, `sum of xs`, `average of xs`, `highest of xs`, `lowest of xs`, `first of xs`, `last of xs`, `uppercase of s`, `lowercase of s`<br>`2 to the power of 10` |
| `at` | 1. Index read & mutation<br>2. Socket port clause<br>3. Comparison phrases<br>4. String / arrange position | `xs at 0`, `xs at 1 = 9`, `change xs at 0 to 5`<br>`connect to "example.com" at port 80`<br>`is at least`, `is at most`<br>`string_add "x" in s at 0` |
| `to` | 1. Range loop upper bound<br>2. Mutation target<br>3. OOP method dispatch<br>4. File write / socket send<br>5. Exponentiation | `for i from 1 to 5:`<br>`change x to 20`<br>`tell cat to speak` / `ask rex to count_tricks`<br>`write data to "out.bin"` / `send "hi" to client`<br>`2 to the power of 10` |
| `in` | 1. Collection loop (`for [each] ... in ...`) & range synonym<br>2. Comprehension source<br>3. Membership predicate<br>4. String search / mutation target | `for each x in xs:` / `for i in 1 to 5:`<br>`every v in nums where v > 10`<br>`3 is in nums`, `"a" is not in s`<br>`find "x" in s`, `count "x" in s`, `replace "a" with "b" in s` |
| `on` | 1. Error handler<br>2. OOP method target<br>3. Network port listen / HTTP serve<br>4. Split delimiter | `try: ... on error as e:`<br>`call speak on rex`<br>`listen on port 8080` / `serve handler on port 8080`<br>`split raw on "\|"` |
| `where` | Comprehension filter predicate | `every v in nums where v > 10` |
| `by` (alias `step`) | Range loop step, `split` / `join` / `arrange` | `for i from 10 to 1 by -2:` |

---

## 4. Declarations, Destructuring & Mutations

### Variables & Constants

- **`remember <name> as <expr>`** (or `remember <name> = <expr>`): Declares or binds `<name>` in the current block scope. Inside a `when`, loop, or function block, `remember` creates a block-local binding that shadows any outer variable of the same name.
- **`freeze <NAME> as <expr>`**: Declares an immutable binding. Reassigning a frozen name **or** mutating the contents of a frozen list/map/instance directly (`xs[0] = 1`, `append(xs, 9)`, `sort xs`, `reverse xs`, `arrange xs ...`, `swap pair`) is rejected at parse time and also enforced at runtime.
- **`<name> = <expr>`**: Updates an existing local (or `global`-declared) variable, or creates a new local variable if `<name>` does not yet exist in the current function/scope.
- **`global <name1>, <name2>`**: Placed inside a function so assignments and mutations (`=`, `increases by`, `change`, `swap`) target the top-level variable instead of creating a local.

### Destructuring

Extract elements from a list (by position) or values from a map (by variable name as key):

```enlng
remember point as [3, 4]
remember x and y from point

remember person as {"name": "Asha", "age": 30}
remember the name and the age from the person

# Comma-separated names are also accepted:
remember a, b from [10, 20]
```

> Destructuring throws a runtime error (`try`-catchable) if a list has fewer elements than names or a map lacks a requested key.

### Mutations

```enlng
# Reassignment
x = 10
change x to 20

# Relative numeric mutations
score increases by 5        # score += 5
score decreases by 2        # score -= 2
balance of acct increases by 100
scores[0] += 10
scores at 1 decreases by 1

# Target / property / index mutations
change name of rex to "Max"
change items at 2 to 77
user.role = "Admin"
role of user = "Admin"
grid[1][2] = 99

# Swapping
swap a and b
swap a with b
swap arr[i] with arr[j]
swap pair                   # inside `for each pair in list:`
```

### In-Place List & String Mutation Primitives

```enlng
sort nums                   # ascending in place
sort nums descending        # descending in place (`ascending` also accepted)
reverse nums                # in-place list reversal (note: `reverse expr` as an expression returns a copy)
arrange items by [2, 0, 1]  # permutes list or string in place (`with`/`to`/`in`/`at`/`of`/`as` also accepted)

# String mutation statements (reassigns string variable in place)
string_add "!" in msg at at_last
string_replace "X" in msg at 0
string_remove from msg at at_first
```

---

## 5. 4-Way Property, Index & Slice Access

Enlng supports 4 interchangeable forms for reading and writing fields/keys and indices (and postfix chaining such as `grid[1][0:2]`, `users[0].name`, `split("a,b,c", ",")[1:3]`):

| Form | Read Example | Write Example |
|---|---|---|
| **English `of`** | `name of user`, `"first-name" of user` | `name of user = "Asha"`, `change name of user to "Asha"` |
| **English `at`** | `items at 0`, `items at_first`, `items at_last` | `items at 0 = 42`, `change items at 0 to 42` |
| **Dot `.`** | `user.name`, `pair.left`, `pair.right` | `user.name = "Asha"` |
| **Brackets `[]`** | `user["name"]`, `items[0]`, `items[-1]` | `user["name"] = "Asha"`, `items[0] = 42` |

### Prefix `of` Built-ins

- `count of col` / `length of col` (equivalent to `len(col)`)
- `count target in col` (count occurrences in list or text)
- `first of col` / `last of col` (equivalent to `col at_first` / `col at_last`)
- `uppercase of text` / `lowercase of text`
- `sum of nums`, `average of nums` (`avg of nums`), `highest of nums` (`max of nums`), `lowest of nums` (`min of nums`)

### Slicing

Slices return a **new copy** (negative bounds and omitted bounds are supported; slice targets cannot be assigned to):

```enlng
remember t as "hello world"
show t[0:5]       # "hello"
show t[:5]        # "hello"
show t[6:]        # "world"
show t[-5:]       # "world"
show t[:]         # "hello world"
show slc(t, 0, 5) # "hello" (functional form; slc(t, 6) == t[6:])
```

---

## 6. Word vs. Symbol Operators & Precedence

From highest to lowest precedence (`src/enlng_parser.c`):

| Level | Word Form(s) | Symbol Form(s) | Notes |
|---|---|---|---|
| **Postfix / Primary** | `of`, `at`, `at_first`, `at_last` | `.`, `[]`, `[:]`, `()` | Chained left-to-right |
| **Unary** | `not` | `!`, `-` | Logical negation and arithmetic negation |
| **Power** | `a to the power of b`, `a squared` | `pow(a, b)` | Whole-number non-negative powers preserve exact ints / bigints |
| **Multiplicative** | `times`, `multiplied by`, `divided by`, `mod`, `modulo` | `*`, `/`, `%` | String repetition supported (`"ab" times 2` -> `"abab"`) |
| **Additive** | `plus`, `minus` | `+`, `-` | `+` / `plus` also concatenates strings & coerces numbers/booleans/null when mixed with text |
| **Comparison** | `is`, `is equal to`, `is not`, `is not equal to`, `is greater than`, `is less than`, `is at least`, `is greater than or equal to`, `is at most`, `is less than or equal to`, `contains`, `is in`, `is not in`, `is a`, `is not a` | `==`, `!=`, `>`, `<`, `>=`, `<=` | Deep structural equality on lists and maps (`[1, 2] is [1, 2]` is `true`; `1 is 1.0` is `true`) |
| **Logical AND** | `and` | `&&` | Short-circuiting |
| **Logical OR** | `or` | `\|\|` | Short-circuiting |
| **Comprehension** | `expr for every x in xs [where cond]` | — | Maps and filters `xs` |
| **Inline Conditional** | `a if cond otherwise b` | — | Right-associative (`if` and `when` are aliases) |

---

## 7. Conditionals & Value Matching

### `when` / `otherwise when` / `otherwise`

`if` is a lexer alias for `when`, and `else` is an alias for `otherwise`.

```enlng
when score is at least 90:
    show "A"
otherwise when score is at least 75:
    show "B"
otherwise:
    show "C"
```

### Value Match (`when <expr> is:`)

Matches an expression against one or more values per arm (separated by `or` or `,`), with an optional final `otherwise:` arm:

```enlng
when the color is:
    "red": show "stop"
    "green" or "blue": show "go"
    otherwise: show "wait"

when n is:
    1, 2, 3:
        show "small"
    7:
        show "lucky"
```

### Inline Conditional Expression

```enlng
remember label as "adult" if age is at least 18 otherwise "child"
```

---

## 8. Loops & List Comprehensions

### Range Loops

```enlng
for i from 1 to 5:          # inclusive: 1, 2, 3, 4, 5 (default step 1)
    show i

for i from 10 to 1 by -3:   # 10, 7, 4, 1 (`step` is an alias for `by`)
    show i

for i in 1 to 3:            # `in` is accepted in place of `from`
    show i
```

### Collection & Destructuring Loops

Iterates over list items, map keys (or `[key, value]` pairs with two names), or UTF-8 characters of text:

```enlng
for each item in [10, 20, 30]:
    show item

for ch in "abc":
    show ch

for each who and score in [["Asha", 90], ["Rao", 75]]:
    show who, score

for each key and value in {"tea": 5, "coffee": 8}:
    show key, value
```

### Spatial Pair Sorting Loop (`pair`)

```enlng
repeat until sorted:
    for each pair in items:
        when the left of the pair is greater than the right of the pair:
            swap pair
```

You can read pair halves via `left of pair` / `right of pair` or `pair.left` / `pair.right`.

### Conditional & Counted Loops

```enlng
repeat while count < 10:
    count increases by 1

repeat until done:
    done = true

repeat 5 times:
    show "tick"

# Direct forms (`while` / `until` without `repeat`) are also valid:
while i < n:
    i = i plus 1
```

### Loop Control

- `stop` (alias `break`): exits the innermost loop.
- `skip` (alias `continue`): skips to the next iteration of the innermost loop.
- `stop the program`: flushes stdout and exits the process with code `0`.

### List Comprehensions

```enlng
remember nums as [5, 12, 8, 20]
remember big as every v in the nums where v is greater than 10
remember doubled as v times 2 for every v in nums
remember bumped as v plus 1 for every v in nums where v < 10
```

---

## 9. Functions, Both Dialects, Named Inputs, Kinds & Lambdas

### Two Supported Function Dialects

Enlng supports both the natural-English dialect (`function ... with ...` + `give`) and the parenthesized C/Python-style dialect (`action name(...)` / `function name(...)` + `return`):

```enlng
# 1. Natural English dialect (prelude, lib_std, examples)
function add with x, y as 5:
    give x plus y

# 2. Action / parenthesized dialect (lib_math, lib_ds, suite100)
action clamp(val, low, high):
    when val < low:
        return low
    when val > high:
        return high
    return val
```

- `function`, `action`, and `define` all map to the function-definition token; `give` and `return` are aliases; `with` and `needs` are aliases.
- If a function ends on an expression statement without `give`/`return`, that last expression is implicitly returned (for example, `action twice(v):` with body `v * 2`).
- Parameters with defaults (`as default` or `= default`) must appear last; passing `null` (or omitting the argument) triggers the default expression.

### Calling Functions & Named Inputs

```enlng
show add(2, 3)
show add with 2, 3
show add(2)                           # uses default y = 5
show area with width as 3 and height as 4
show area(height as 2, width as 5)
show area(width = 3, height = 4)      # '=' allowed inside (...)
```

> Named inputs work on top-level user functions and must appear after any positional arguments.

### Kind Checks (`check that ... is a <kind>`)

```enlng
function half with value:
    check that value is a number
    give value divided by 2
```

Recognized built-in kinds:
- `number` (matches `whole number` or `decimal`)
- `whole number` (integer)
- `small number` (32-bit signed integer `-2147483648..2147483647`)
- `decimal` (floating-point `double`)
- `text` (string)
- `list`
- `map`
- `function`
- `pointer` (`null` or integer address)

When leading `check that <param> is a <kind>` assertions appear at the top of a function, calls whose argument kinds are statically known from literals or single-assignment top-level declarations are verified **before execution**; dynamic values are checked at runtime (catchable with `try` / `on error`).

### First-Class Functions, Lambdas & Closures

Functions can be stored in variables, passed as arguments, and returned from other functions with full lexical closure capture:

```enlng
remember double as function with x: x times 2
remember pick as function: 7
remember bump as function():
    counter[0] = counter[0] plus 1
    give counter[0]

function make_adder with n:
    function add with x:
        give x plus n
    give add
```

---

## 10. Object-Oriented Programming (Classes & MRO)

Classes are declared at top level (`class`, `blueprint`, or `model`) and support single or multiple inheritance (up to 8 parents) with C3 linearization (MRO):

```enlng
class Animal:
    remember name as "unknown"
    remember legs as 4
    method speak:
        show name of self "makes a sound"

class Dog inherits from Animal:
    remember breed as "mixed"
    method speak:
        show name of self "barks"
    method learn with trick:
        show name of self "learns" trick

remember rex as new Dog with name as "Rex", breed as "Lab"
call speak on rex
tell rex to learn with "sit"
remember n as ask rex to count_tricks
call speak from Animal on rex   # explicit base-class call
show rex is a Dog               # true
show rex is a Animal            # true
```

- Fields are declared with `remember <field> as <default>` inside the class body.
- Methods implicitly receive `self` as their first binding.
- `new <Class> [with field as value, ...]` (or `instantiate`) creates an instance.
- `call`, `tell`, and `ask` all invoke methods dynamically (and `call <m> from <Base> on <obj>` calls `<Base>`'s method directly).

---

## 11. Modules & Packages (`use ... as ...`)

```enlng
use "lib_math.enlng"            # imports functions/statements flatly (loaded once)
use "mod_tools_a.enlng" as a    # namespaced import; access via a.helper(1), a.greeting, a.helper with 6
use "geometry"                  # package installed via `enlng add` into enlng_packages/
```

Search order for `use "<target>"`:
1. Relative to the importing file's directory (`g_src_dir`).
2. Current working directory or installed Enlngg stdlib directory (`lib_*.enlng`).
3. `enlng_packages/<name>.enlng`, `enlng_packages/<name>/main.enlng`, or `enlng_packages/<name>/<name>.enlng` (walking up up to 8 parent directories, then `ENLNG_PACKAGES`).

> Two top-level functions with the same name cause a compile error unless imported with `as <alias>`.

---

## 12. Error Handling, Cleanup & Traces (`try` / `defer` / `always do:`)

```enlng
function load_data with path:
    defer show "closing resource"
    always do:
        show "block cleanup"
    try:
        when path is "":
            fail "empty path"
    on error as problem:
        show "Caught:" problem
        show error_trace()
```

- `defer <stmt>` and multi-line `defer:` / `always do:` push cleanup actions per function/try scope and execute them in **LIFO order** on normal completion, early `give`, or `try` / `on error` unwinding.
- `error_trace()` returns the formatted call-stack trace for the most recent uncaught/caught runtime error (`[{name, line}, ...]` trace frames).

Errors thrown via `fail`, runtime type/bounds/division errors, `check` failures, frozen-value mutations, and C FFI load/call errors all unwind through `try` / `on error` (including across function calls and `run together:` blocks).

---

## 13. Concurrency (`run together:`)

```enlng
run together:
    remember a as slow_square(3)
    remember b as slow_square(4)
    remember c as slow_square(5)

show a, b, c
```

- Each statement line inside `run together:` runs concurrently on OS threads (sequentially in WebAssembly).
- `remember` declarations inside each line become available in the enclosing scope once all lines finish.
- Runtime errors in any branch propagate to an enclosing `try` / `on error` block.
- `run together:` blocks may be nested.

---

## 14. Tests & Checks (`test` / `check`)

```enlng
test "arithmetic works":
    check that 2 plus 2 is 4
    check that "hello" is a text
```

- `check that <cond>`: fails with `"Expected <want> but got <got>"` for `is` comparisons, or `"This check did not hold."` otherwise.
- `check(cond, msg)`: built-in function assertion.
- `test "<name>":`: wraps the block in a `try`, prints `passed: <name>` or `FAILED: <name>`, and reports a summary (`N passed, M failed`), exiting with status `1` if any test fails.
- Run all `*_test.enlng` files in a project with `enlng test [file_or_folder]`.

---

## 15. Bytes, File I/O, Networking & Web Server (`serve`)

### Bytes Buffers & Cryptography

The `bytes` type holds compact binary byte arrays with `0`–`255` bounds checking:

- `bytes_new(n)`, `bytes_len(b)`, `bytes_get(b, i)`, `bytes_set(b, i, byte)`, `bytes_slice(b, start, end)`, `bytes_concat(a, b)`
- Conversions & binary file I/O: `bytes_from_text(s)`, `bytes_to_text(b)`, `bytes_to_hex(b)`, `bytes_from_hex(h)`, `bytes_to_base64(b)`, `bytes_from_base64(s)`, `bytes_read_file(path)`, `bytes_write_file(buf, path)`
- Pure-C99 crypto: `random_bytes(n)`, `hmac_sha256(key, msg)`, `pbkdf2_sha256(pass, salt, iterations, dk_len)`, `secure_equal(a, b)`, `crc32(data)`

### Safe Subprocesses & Text/File I/O

```enlng
remember res as exec_process(["git", "--version"], "")
# res = {"code": 0, "stdout": "...", "stderr": "..."}

write [72, 105, 10] to "bytes.bin"
remember raw as read bytes from "bytes.bin"
write "hello" to "note.txt"
```

Built-ins: `exec_process(argv, stdin_text)`, `read_file(path)`, `write_file(path, text)`, `append_file(path, text)`, `file_exists(path)`, `file_size(path)`, `make_folder(path)`, `is_folder(path)`, `list_folder(path)`, `rename_file(old, new)`, `delete_file(path)`, `path_join`, `path_basename`, `path_dirname`, `path_extension`, `current_folder`, `os_name`.

### TCP, UDP, Polling & HTTP Sockets

```enlng
remember srv as listen on port 8080
remember ready as net_poll([srv], 3000)
remember client as accept from srv
net_set_timeout(client, 3000)
remember req as receive from client
send "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok" to client
close client
```

- Client connections support IPv4 and IPv6 hosts (`connect to "example.com" at port 80` / `net_connect(host, port)`).
- Timeouts & readiness: `net_set_timeout(conn, timeout_ms)` and `net_poll(conns, timeout_ms)`.
- UDP sockets: `udp_open(port)`, `udp_send(sock, host, port, data)`, `udp_recv(sock, max_bytes)`, `udp_close(sock)`.
- HTTP/1.1 client (`http_request(method, url, headers, body, timeout_ms)`) returns `{"status", "headers", "body"}` with TLS (HTTPS) and chunked transfer decoding support.

### HTTP Server (`serve`)

```enlng
function handle with req:
    # req has "method", "path", "body"
    when req["path"] is "/ping":
        give {"status": 200, "body": "pong", "type": "text/plain"}
    give "Hello from Enlng!"

serve handle on port 8080
```

Handlers receive a map `{"method": ..., "path": ..., "body": ...}` and may return either plain text or a response map `{"status": 200, "body": ..., "type": ...}`.

---

## 16. Native C Library Calls (C FFI)

Enlng can declare and invoke functions directly from shared C libraries without writing C wrapper code.

### Declaration Syntax

```enlng
function cos with x from "libm":
    check that x is a decimal
    give a decimal
```

Optional C symbol aliasing is supported via `as "<c_symbol>"` after `from "<lib>"`:

```enlng
function c_abs with n from "libc" as "abs":
    check that n is a small number
    give a small number
```

Zero-parameter C functions omit `with ...`:

```enlng
function c_rand from "libc" as "rand":
    give a small number
```

### Rules for FFI Signature Blocks

1. **No default parameter values:** C library declarations cannot specify `as <default>` on parameters.
2. **Every parameter must declare its kind:** Each declared parameter must have a `check [that] <param> is [a|an] <kind>` line inside the indented block.
3. **Return kind:** Specify `give [a|an] <kind>`, or `give nothing` / `give void` (defaults to `void` if omitted).
4. **Dedicated signature block:** Only `check ...` and `give ...` lines are allowed inside a `from "<lib>"` block.

### FFI Kind Mapping Table

| Enlng Kind | C Type | Runtime Acceptance & Conversion |
|---|---|---|
| `whole number` | `int64_t` | Requires `whole number` (`ENLNG_VAL_INT`) |
| `small number` | `int32_t` | Requires `whole number` (`ENLNG_VAL_INT`), passed/sign-extended as `int32_t` |
| `number` / `decimal` | `double` | `decimal` (`ENLNG_VAL_FLOAT`) or `whole number` (`ENLNG_VAL_INT` widened to `double` when declared `number`) |
| `text` | `const char*` | `text` (`ENLNG_VAL_STRING`) or `null` (`NULL`) |
| `pointer` | `void*` | `null` (`NULL`) or `whole number` address (`intptr_t`); returns `null` when C returns `NULL` |
| `nothing` (or `void`) | `void` | Return value ignored; Enlng function gives `null` |

> Note: When a parameter is declared with `check that x is a decimal`, pass decimal values such as `0.0` or `2.0` (integer literals like `0` are `whole number` and fail `decimal` kind checks; use `number` if you want both integers and decimals accepted).
>
> Portability note: `whole number` maps to fixed-width `int64_t` (`long long`) and `small number` maps to fixed-width `int32_t` (C `int` on both 32-bit MinGW and 64-bit Windows/Linux/macOS). Avoid platform-width `size_t` functions (such as `strlen`) unless you match the host toolchain's pointer/size width.

### Cross-Platform Library Aliases

| Enlng Library Name | Windows | Linux | macOS |
|---|---|---|---|
| `"libm"` (or `"m"`) | `ucrtbase.dll` / `msvcrt.dll` | `libm.so.6` | `libSystem.B.dylib` |
| `"libc"` (or `"c"`) | `ucrtbase.dll` / `msvcrt.dll` | `libc.so.6` | `libSystem.B.dylib` |
| Custom `"mylib"` / path | `<lib>` then `<lib>.dll` via `LoadLibraryA` | `dlopen(<lib>, RTLD_LAZY)` | `dlopen(<lib>, RTLD_LAZY)` |

### Error Handling & `--native` / `build` Support

- Missing libraries, unresolved symbols, and runtime argument-type mismatches throw catchable runtime errors (`try:` / `on error as e:`).
- Static argument-kind mismatches (such as passing `"hello"` to `decimal`) are flagged before execution.
- Works identically under `enlng run` (VM / interpreter), `enlng run --native`, and `enlng build` (compiled with `gcc`, using direct typed C function-pointer dispatch and `EnlngRootFrame` shadow-root GC).
- In WebAssembly browser builds (`__EMSCRIPTEN__`), `dlopen` is unavailable and C FFI calls fail gracefully with a catchable error.

See [examples/c_ffi_demo.enlng](../examples/c_ffi_demo.enlng) for a complete cross-platform example.

---

## 17. VS Code Extension `v2.0.0` (`enlng lsp`) Setup Guide

The official VS Code extension (`vscode-enlang/enlang-official-2.0.0.vsix`) connects directly to the native C99 language server (`enlng lsp`).

### Prerequisites

- Install the **Enlangg** toolchain (`enlng` 5.6.0 or newer; current 2026.3) so `enlng lsp` is available.

### Installing `v2.0.0` from `.vsix`

**Via VS Code UI:**
1. Open VS Code and open the Extensions view (`Ctrl+Shift+X` / `Cmd+Shift+X`).
2. Click the `...` menu in the Extensions header and choose **Install from VSIX...**.
3. Select `vscode-enlang/enlang-official-2.0.0.vsix`.

**Via CLI:**
```bash
code --install-extension vscode-enlang/enlang-official-2.0.0.vsix
```

### LSP Capabilities (`enlng lsp`)

- **Live Diagnostics:** Runs the real Enlng lexer, parser, and static kind-checker on open, newline, and save (`textDocument/publishDiagnostics`), matching `enlng run` errors line-for-line.
- **Hover Documentation & Signature Help:** Displays signatures (`textDocument/hover`, `textDocument/signatureHelp`) and line numbers for user-defined functions, methods, classes, and built-in keywords.
- **Context-Aware Autocomplete:** Suggests in-file symbols, Enlng built-ins, and language keywords.
- **Navigation & Refactoring:** Go to Definition (`F12`), Find References (`textDocument/references`), Symbol Rename (`textDocument/rename`), and Document Outline (`Ctrl+Shift+O`) across functions, methods, classes/blueprints, and bindings.
- **Code Formatting:** Deterministic pure-C99 source formatter via `enlng fmt [--check] <file.enlng>`.
- **All 6 Enlangg File Types:** `.enlng`/`.enlg`, `.enlngdb`/`.enlgdb`, `.enlngf`/`.enlgf`, `.enlngd`/`.enlgd`, `.enlngs`/`.enlgs`, `.enlngm`/`.enlgm`.

### Extension Settings

| Setting | Type | Default | Description |
|---|---|---|---|
| `enlang.enableLsp` | `boolean` | `true` | Enable or disable the `enlng lsp` language server client. |
| `enlang.executablePath` | `string` | `""` | Explicit path to `enlng` / `enlng.exe`. When empty, auto-detects from `PATH`, `%LOCALAPPDATA%\Programs\Enlangg\bin\enlng.exe` (Windows), or `~/.enlangg/bin/enlng`, `~/.local/bin/enlng`, `/usr/local/bin/enlng`, `/usr/local/enlangg/bin/enlng` (Linux/macOS). |

### Built-In Commands & Shortcuts

| Command | Shortcut | CLI Action |
|---|---|---|
| `Enlangg: Run Current File` | `Ctrl+F5` / `Cmd+F5` | `enlng run` / `enlangg run` |
| `Enlangg: Format Current File` | `Shift+Alt+F` | Formats indentation/whitespace |
| `Enlangg: Check Syntax` | `Ctrl+Shift+C` / `Cmd+Shift+C` | Syntax check |
| `Enlangg: Build Standalone Executable` | Command Palette | `enlng build` |
| `Enlangg: Debug Current File (enlng debug)` | Command Palette | `enlng debug` |
| `Enlangg: Run Tests (enlng test)` | Command Palette | `enlng test` |
| `Enlangg: Add / Install / List Packages` | Command Palette | `enlng add` / `install` / `packages` |
| `Enlangg: Launch Interactive Mode (enlng)` | Command Palette | `enlng` REPL |

---

## 18. FFI v2, Cryptography, Compression, Signals & Package Integrity (`2026.3`)

- **FFI v2 (Up to 12 Args & Callbacks):** Supports `small float` (`float`), `unsigned whole number` (`uint64_t`), `boolean` (`bool`), `bytes` (`uint8_t*`), and `pointer` (`void*`) alongside `ffi_callback(fn, sig)` / `ffi_callback_free(cb)`, `struct_pack` / `struct_unpack`, `mem_alloc` / `mem_free` / `mem_read_bytes` / `mem_write_bytes`, `bytes_ptr`, and typed `ptr_read_*` / `ptr_write_*`.
- **Full Pure-C99 Cryptography & Compression:** `sha512`, `blake2b`, `aes256_gcm_encrypt` / `decrypt`, `chacha20_poly1305_encrypt` / `decrypt`, `x25519_keypair` / `shared`, `ed25519_keypair` / `sign` / `verify`, `argon2id`; RFC 1951 `deflate_*`, `gzip_*`, `zip_create` / `zip_list` / `zip_read`, `parse_toml` / `to_toml`, and `parse_yaml`.
- **Signals, Raw TTY & `enlng.lock`:** `on_signal(sig, fn)` + `poll_signals()`, `tty_is_terminal` / `tty_size` / `tty_raw_begin` / `tty_raw_end` / `tty_read_key`, and reproducible transitive SHA-256 lockfiles verified via `enlng install --verify` / `--check`.

---

## 19. No-GIL Concurrency, `async`/`await`, Reactor, HTTP Router & TLS 1.3

- **True Multi-Core Threads:** `spawn_task`, `task_join`, `task_done`, `run_pool`, `cpu_count`, `mutex_new` / `lock` / `unlock`, `atomic_new` / `load` / `store` / `add` / `cas`, `channel` / `channel_send` / `channel_recv` / `channel_try_recv` / `channel_close` / `channel_select` with stop-the-world GC safepoints.
- **`async` / `await` & Native OS Reactor:** `async function` (also `async action`, `async define`, lambdas), `await expr` / `wait for expr`, `await_all`, `await_any`, and `reactor_new` / `reactor_add` / `reactor_mod` / `reactor_remove` / `reactor_wait` / `reactor_close` / `net_set_nonblocking`.
- **HTTP/1.1 Server, WebSockets & TLS 1.3:** `http_server_new`, `http_route`, `http_use`, `http_serve_static`, `http_server_start` / `stop` / `port`, `parse_multipart`, `http_sse_format`, `sha1`, `ws_upgrade` / `ws_connect` / `ws_send_text` / `ws_send_bytes` / `ws_ping` / `ws_close` / `ws_recv`, and TLS 1.3/1.2 (`tls_available`, `tls_info`, `tls_connect`, `tls_listen`, `tls_accept`, `tls_send`, `tls_recv`, `tls_close`, `tls_peer_info`, `http_server_start_tls`).

---

## 20. Ergonomics, Static Type Checker (`enlng check`), Contracts & SIMD Tensors

- **Language Ergonomics:** Mutable closure upvalues and direct self-recursion, structural `match`/`case` (literals, ranges `1..10`, bindings, lists `[a, b, ...rest]`, maps `{"k": v}`), `yield` generators (`next(g)`, `gen_done(g)`), variadic `*args` & rest destructuring `[head, ...tail]`, class dunder operators (`__add`, `__sub`, `__mul`, `__div`, `__eq`, `__lt`, `__str`, etc.), and typed error handling (`fail Name("msg")` / `raise`, `on error <Type> as e:`, `error_type()`).
- **Static Checking & Architecture (`enlng check`):** Optional nullable types (`T?`), generics (`<T>`), `contract` definitions (`blueprint` / `class ... implements Contract`), `check <file.enlng>` static verification of argument kinds, contracts, and arity.
- **32B-Aligned SIMD Tensors (`tensor_*`):** `tensor`, `tensor_f32`, `tensor_zeros`, `tensor_ones`, `tensor_full`, `tensor_arange`, `tensor_linspace`, `tensor_eye`, `tensor_shape`, `tensor_ndim`, `tensor_size`, `tensor_dtype`, `tensor_reshape`, `tensor_transpose`, `tensor_get`, `tensor_set`, `tensor_to_list`, `tensor_add`, `tensor_sub`, `tensor_mul`, `tensor_div`, `tensor_scale`, `tensor_dot`, `tensor_matmul`, `tensor_sum`, `tensor_mean`, `tensor_min`, `tensor_max`, `tensor_relu`, `tensor_softmax`, `tensor_norm`, `tensor_simd_backend` (with `+`, `-`, `*`, `/` operator overloads).
