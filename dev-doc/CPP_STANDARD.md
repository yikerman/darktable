# How code is written here

C++23 without extensions or RTTI, Halide 23 for pixels, GTK4 for the desktop. Three ideas carry it: values and pure
functions in the core, contracts at the boundaries, and a thin imperative shell of widgets around them. Older code
does not meet every rule yet. New code does.

## Values and pure functions

- Data is a plain `struct` with `operator== = default` and designated initializers. Share large immutable values with
  `std::shared_ptr<const T>`.
- Alternatives are a `std::variant` or an `enum class`. The compiler rejects a `switch` that forgets a value.
- Pass views as `std::span` and `std::string_view`. Use `std::ranges` where it reads better than a loop.
- A function gets everything it needs as arguments and returns a new value. No mutable globals, no singletons.

## Templates

- Constrain with `requires`, a `concept` or `if constexpr`. No SFINAE, no macros.
- Compute tables and check layouts at compile time where that is simple.
- Identities are types of their own, as in `src/core/identity.h`.
- Write a template to make the code that uses it simpler or safer, never in an operation or a view.

## Contracts and errors

- Prefer a type that cannot hold a wrong value, then `[[nodiscard]]`, then a check.
- Check at the boundary and rely on it inside. Do not handle states that the contract excludes.
- What a caller can expect is a return value. What stops the work is an exception. A defect ends the process, with
  `broken_contract()` or `present()`. [IR_AND_CONTRACTS.md](IR_AND_CONTRACTS.md) has the details.
- Every resource has an owner whose destructor releases it, so an exception leaves nothing half done.
- No exception may pass through C code. A callback for GTK, SQLite, Lua or GLib catches everything, and is
  `noexcept` where its type allows.

## Halide

- All photographic computation is Halide, reductions, masks and color arithmetic included. The host prepares
  parameters and orders the calls. It does not loop over pixels.
- Separate the algorithm from the schedule. Reuse the headers in `src/kernels`.
- The fourth channel is alpha or padding. Keep it. A mask has one channel.
- Working values have no upper bound and can be negative. Clamp only where the algorithm says so.
- State the boundary condition. A window of the result must equal the same window of the whole result, so random
  numbers depend on absolute coordinates.

## Not in new code

| Not | But |
|---|---|
| `new`, `delete`, `malloc`, `free` | values, `std::unique_ptr` with a deleter |
| C casts, `reinterpret_cast` and `void *` away from a C interface | `static_cast`, `std::bit_cast` |
| `dynamic_cast`, `typeid` | `std::variant` |
| deep or virtual inheritance | composition |
| implicit conversion from one argument | `explicit` |
| macros for constants and functions | `constexpr`, templates |
| unscoped `enum`, C arrays, `NULL`, `goto` | `enum class`, `std::array`, `nullptr` |
| `printf` to build text, `std::endl`, `std::bind` | `std::format`, `'\n'`, lambdas |

OpenEXR needs RTTI in the units that use it, declared with `dt_uses_rtti()`.

## Text

- `clang-format` decides the layout, with the plain GNU style in `.clang-format`. `tools/format.py` formats the lines
  you changed.
- It sorts each block of includes. A header includes what it needs itself. A system header that needs another one
  first stands in a block of its own, with a comment that says why.
- File-local functions are `static` or in an unnamed namespace and start with an underscore.
- Comments say why, in lowercase, without a period at the end of the last sentence.
- C++ sources are `.cc`. Headers are `.h`, or `.hpp` in code of the desktop and some of the session.
- Include by layer, `"ir/edit.h"`. Keep GTK and Halide out of headers where a `.cc` can include them.

## What checks this

- `cmake/strict.cmake` has the compiler flags. A build has no warnings.
- `tools/format.py --check` fails if a changed line is not formatted.
- `.clang-tidy` has checks that find defects, not style. `tools/tidy.py` runs them, and has to report nothing. Two
  checks are left out, because nearly all their reports are false here. To run one of them anyway:
  `tools/tidy.py src/ui -- '--checks=-*,bugprone-unchecked-optional-access'`.
- `cmake/sanitizers.cmake` builds with ASan and UBSan, or with TSan. The presets `asan` and `tsan` use Clang.
  Suppressions in `cmake/sanitizers` name only libraries, each with its reason.
- The test `LAYERS` checks the includes, and CMake the links, against `cmake/layers.cmake`.
