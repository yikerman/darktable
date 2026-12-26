# Architecture

darktable is a desktop application, a command line program and an automation server over the same code.
Read this first, then the guide for your work:

- [IR_AND_CONTRACTS.md](IR_AND_CONTRACTS.md): edits, saving, catalogs, errors.
- [GTK_BOUNDARY.md](GTK_BOUNDARY.md): the desktop, and how to add to it.
- [CPP_STANDARD.md](CPP_STANDARD.md): how code is written here.

## Layers

`src/` is the only include root, so the first directory of a path names its layer. A layer uses only what stands in
its row. `cmake/layers.cmake` holds this table. An upward link fails when CMake runs, and the test `LAYERS` checks
every `#include`.

| Layer | What it owns | Uses |
|---|---|---|
| `core` | identities, coordinates, contracts, image buffers, grids, decoded and encoded pictures, color targets, pinned files, work queue | - |
| `ir` | the edit, its masks and order, saved form, operation fields, render requests and plans | core |
| `kernels` | Halide generators for all pixel work | core, ir |
| `codecs` | decoders, encoders, ICC, camera metadata, inference | core, kernels |
| `runtime` | evaluation: stack, masks, tiles, cache, devices, analysis, frames | core, ir, kernels, codecs |
| `ops` | one directory for each operation | all above |
| `catalog` | the SQLite store: versions, revisions, facts, styles, files | core, ir, codecs |
| `session` | open documents, undo, saving, jobs, export, print, capture, automation, Lua | all above |
| `ui` | GTK4 | all above |
| `app` | `darktable`, `darktable-cli`, `darktable-mcp`, `darktable-chart` | everything |

- GTK and GDK are only for `ui` and `app`. `sqlite3.h` and what includes it are only for `catalog`.
- `src/ops/NAME/panel.*` belongs to `ui`, although it lies beside its operation.
- `ir` declares `operations()`, and `runtime` declares `kernel_for()` and `resolver_for()`. No lower layer names an
  operation. CMake writes the lists from the directories in `src/ops`. A program gets them by linking `dt_operations`, or `dt_operation_specs` for the fields alone.
- Other people's code is in `src/external`. It keeps its own compiler flags.

## From a file to pixels

1. `decode_source()` turns the pinned bytes of an original into a `decoded_image`, and `decode_original()` with the
   colors that an edit gives it.
2. A `document_session` holds the edit of one version, with undo and saving.
3. `capture_request()` freezes the edit, everything it refers to, the target, the region and the measurements.
4. `prepare_render()` derives the steps. `prepare_photo()` adds decoded nested originals and whole-image analysis.
5. `render_dispatch::render()` looks in the cache, then evaluates in tiles on the CPU or a device. A device failure
   is replayed on the CPU. `evaluate_photo()` is the plain evaluation of the whole frame that tests compare with.
6. `make_frame()` prepares a picture for a monitor, `deliver_pixels()` for an encoder.

## Build and check

Needs GCC 16 or Clang, CMake, Ninja, Halide 23 and the libraries that CMake asks for. The presets are `dev`,
`release`, `headless` (without GTK), `gpu` (OpenCL and Vulkan), `asan`, `tsan` and `tidy`. Each builds in
`build/PRESET`, with the programs in `bin/`:

```sh
export CMAKE_PREFIX_PATH=/path/to/halide-23   # unless Halide is installed in a standard place
cmake --workflow --preset dev                 # configure, build, test
ctest --preset dev -R '^OP_crop'              # some of the tests
cmake --workflow --preset tidy                # clang-tidy over everything
tools/format.py                               # format the lines changed since HEAD
tools/tidy.py -p build/dev --diff HEAD        # only the lines changed since HEAD
```

Without a preset, `cmake -S . -B DIR -DCMAKE_PREFIX_PATH=...` works too. The tests of camera files run if
`DT_RAW_FIXTURES` names the directory `images` of darktable's integration tests.

`CMakeUserPresets.json` is for this machine and not tracked by git:

```json
{
  "version": 6,
  "configurePresets": [
    {
      "name": "local",
      "hidden": true,
      "cacheVariables": {
        "CMAKE_PREFIX_PATH": "/path/to/halide-23",
        "CMAKE_C_COMPILER_LAUNCHER": "ccache",
        "CMAKE_CXX_COMPILER_LAUNCHER": "ccache"
      }
    },
    {"name": "my-dev", "inherits": ["local", "dev"]}
  ],
  "buildPresets": [{"name": "my-dev", "configurePreset": "my-dev", "jobs": 6}],
  "testPresets": [{"name": "my-dev", "inherits": "dev", "configurePreset": "my-dev", "execution": {"jobs": 4}}]
}
```

`data/themes/gtk4`, the module icons, the Lua preludes and the LaTeX class are compiled into the programs. CMake
notices when one of them changes.

## Adding things

Every addition has a file of its own. No list needs an edit, because CMake finds the files.

**An operation** is `src/ops/NAME/` with a `CMakeLists.txt` that calls `dt_operation(NAME KERNELS kernels)`:

- `settings.h` holds the struct `dt::ops::NAME_settings` with its `name` and the defaults.
- `settings.cc` defines `extern const operation_spec dt::ops::NAME_spec` from an `operation_definition`, see
  `src/ir/operation_definition.hpp`.
- `process.cc` defines `dt::ops::NAME`, a function of these settings that submits kernels to the `device_chain`.
- Numbers, switches and choices get controls without more code. `PANEL` adds a `panel.cc` that defines
  `dt::ops::NAME_panel`, `QUICK` adds `NAME_quick` for the quick access page.
- `SOURCES` are headless helpers for the panel and the tests, such as the tool of the crop.

All of an operation, here `src/ops/velvia`:

```cpp
struct velvia_settings                                                     // settings.h
{
  static constexpr auto name = "velvia";
  float strength = 25, bias = 1;
};

using s = velvia_settings;                                                 // settings.cc
extern const operation_spec velvia_spec = operation_definition<s>{
  .label = "velvia",
  .model = color_model::rgb,
  .fields = { { "strength", &s::strength, "strength (%)", 0, 100, 1 },
              { "bias", &s::bias, "mid-tones bias" } },
  .order = 57
};

image_buffer                                                               // process.cc
velvia (device_chain &chain, const image_buffer &input, const velvia_settings &p, const operation_context &)
{
  auto output = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::velvia, input, p.strength / 100.f, p.bias, output);
  return output;
}
```

A filter adds `.needs` and perhaps `.memory`, see `src/ops/bloom`. `src/ops/crop` has a tool on the photograph and
changes the frame.

**A kernel** is a Halide generator in `src/kernels/`. `HALIDE_REGISTER_GENERATOR (Class, dt_NAME)`
declares the kernel `NAME`. Host code lists it in `KERNELS` or `dt_device_kernels()` and includes the generated
`kernels/NAME.h`. An optional device capability is set in `SOURCE.cmake` beside the generator. A build makes only
the kernels that something links, the target `dt_kernels` makes all.

**A device chain** runs all of an evaluation, on the CPU as well: sensor steps, masks, layers, changes of frame,
resampling and measurements. Only the encoding for a file or a screen reads samples back, because LittleCMS works on
the host. An image of a chain has no samples on the host until `read_host()` or the end, so take a part of it with
`window_of()` and never with `image_buffer::crop()`. It lives as long as something refers to it. A whole picture on a
device needs twice the memory of the host. If the budget has less, the CPU does it and `retry_code` says so.

**A codec** is `src/codecs/decoders/NAME.cc` with a `decoder NAME_decoder`, or `encoders/NAME.cc` with an
`encoder NAME_encoder`, and `NAME.cmake` beside it. That file looks for the library and calls
`dt_decoder(NAME PRIORITY libraries)` or `dt_encoder(NAME libraries)`.

**A test** is `tests/unit/ID/` or `tests/integration/NAME/` with a `CMakeLists.txt`:

- `dt_test(ID source.cc libraries)` builds `test_ID` and runs it. A result other than 0 fails.
- `dt_gtk_test()` runs it on an X display of its own, and exists only in a build with the desktop.
- `dt_device_tests(ID)` runs it once more for each device, whose name is the first argument.
- A test that writes files starts with `dt::cases::profile` from `tests/unit/support/profile.h`.
- Expected values come from the mathematics or an independent source, never from the output of the code under test.

**Laws.** `tests/laws/` checks what holds for every operation and every edit, over generated settings and pictures.
A new operation is covered without any code. Where a law cannot hold as it stands, `tests/unit/OP_NAME/laws.cc`
states the largest difference or the exception, and why (`tests/laws/op_laws.hpp`). A statement that nothing needs fails
as well. A failure prints the command that repeats it. For more cases:

```sh
build/dev/bin/test_LAWS_OPS crop --cases 5000 --seed 100   # one operation, also with opencl or vulkan
build/dev/bin/test_LAWS_EVALUATE --cases 5000              # whole edits, also with opencl or vulkan
```

**Fuzzing.** `tests/fuzz/` has a target for each reader of data from outside. They exist in a build with Clang and the
address sanitizer, such as the preset `asan`, where `ctest` runs each for a few seconds. To run one for longer:

```sh
ctest --preset asan -R FUZZ_SEEDS && cd build/asan && mkdir -p fuzz/edit
bin/fuzz_edit -max_total_time=3600 -timeout=20 fuzz/edit fuzz/seeds/edit
```

**Anything else**, such as a new library, is declared in a `NAME.cmake` beside its source, which the
`CMakeLists.txt` of the layer includes. Name sources there relative to the layer. For the desktop see
[GTK_BOUNDARY.md](GTK_BOUNDARY.md).

## The former C code

Compare behavior, defaults and interactions with `color-management-export` at
`568e41788a142a2fc2fc4c8c9533bc7307589689`. References to former C files such as
`common/colorspaces.c:55` use that tree unless they name another revision.

```sh
git show 568e41788a:src/iop/sigmoid.c
git grep -n dt_iop_estimate_exp 568e41788a -- src
```
