# AGENTS.md - darktable

Instructions for AI coding agents.

**Where to find code:** `src/` holds one directory for each layer, `tests/` the tests.
[dev-doc/ARCHITECTURE.md](dev-doc/ARCHITECTURE.md) says what is where and links the other guides. Read the guide for
your subsystem before changing it, and do not infer an API from its name.

## Before you finish

Run these from the repository root, in this order. Halide 23 comes from `CMAKE_PREFIX_PATH` or a local
`CMakeUserPresets.json`.

```sh
tools/format.py                          # clang-format on the lines you changed, no others
cmake --workflow --preset dev            # configure, build and run all tests, without a warning
tools/tidy.py -p build/dev --diff HEAD   # clang-tidy on the lines you changed, without a finding
tools/format.py --check                  # nothing left to format
git diff --cached --check                # after staging
```

Also run the one that fits the change:

```sh
cmake --workflow --preset asan           # memory, ownership, or reading files and other outside data
cmake --workflow --preset tsan           # threads, jobs, saving or anything shared between them
cmake --workflow --preset gpu            # kernels or device code, needs OpenCL and Vulkan devices
cmake --workflow --preset headless       # CMake files, includes, or code that is not only for the desktop
```

GUI programs run only under Xvfb, never on the user's display. `ctest` does that by itself. By hand:

```sh
mkdir -p build/try && env -u WAYLAND_DISPLAY -u DISPLAY GDK_BACKEND=x11 GSK_RENDERER=cairo timeout 60 xvfb-run -d \
  build/dev/bin/darktable --configdir build/try --catalog build/try/test.db
```

## Rules

**Commits**

- Every commit must compile on its own, or `git bisect` is useless. Build each step of a series
  (`git rebase --exec 'cmake --build --preset dev' BASE`), or squash it. No checkpoint or work in progress commits,
  and no halves that only work together.
- The subject is one line under about 72 characters without a full stop. Prefix the area (`history:`, `cmake:`) if
  the subject does not show it.
- A change of behavior gets a body, wrapped at about 72 columns: what was wrong before, and what the change does
  about it. If in doubt, write the body.
- `Fixes #1234` or `Closes #1234` stands on its own line at the end, `Related: #1234` if the issue stays open. In a
  series only the commit that completes the fix closes it. A reference never replaces the explanation.
- Describe the change, not the process that led to it. Trailers are rare. Disclose AI in the pull request instead.

**Boundaries**

- Without asking: read anything, build, run the tests and `darktable-cli`, edit the files the task is about.
- Ask before writing: a new dependency, a change of a public API or the database schema, a subsystem the task did
  not name, and what [CONTRIBUTING.md](CONTRIBUTING.md) calls substantial.
- Finish at a staged change, with a drafted message if one was asked for. Committing, pushing and opening the pull
  request are the human's steps.
- Stage only files the task touched, never `git add -A` over a tree you have not looked at. No build output, editor
  files or scratch notes.
- Never reformat, rename or tidy what the task did not touch. Mention an unrelated bug, do not fix it.
- Do not add a comment, file or abstraction that nobody requested.

**Verify what you claim**

- Build and run it before you propose it. If a change is visible to the user, run that path.
- If you touch code behind an `#ifdef`, build with the feature both on and off.
- Cite the file and line for a fact about the code. Never invent a path, function, key or option.
- Say plainly what you did not verify.

**Comments and text**

- A comment says why, never what. Keep it short, cite `file.cc:line` if the reason lives there, and delete it once it
  is untrue. No narration of your work. `TODO` and `FIXME` are only for real problems that outlive the change.
- American English everywhere: `color`, `center`, `gray`, `normalize`.
- Comments and visible strings start lowercase and have no full stop at the end. The translations depend on it.
- Plain ASCII punctuation: `-` and straight quotes. A typographic dash only in a numeric range.

**Pull requests**

- One logical change each. Say briefly what you ran and what you did not, and that AI helped write it. Use the
  [template](.github/pull_request_template.md).
- New visible strings need `_()`. New preferences need an entry in `data/darktableconfig.xml.in`.
- What a user can notice needs an entry in `RELEASE_NOTES.md`, in the same pull request but a commit of its own
  (`RELEASE_NOTES.md: what changed`), under a heading that exists, worded like its neighbors. Refactoring, tests, CI,
  translations and regressions of the same cycle need none. Leave the camera support sections alone. If you cannot
  tell, open the pull request without an entry and ask.

**AGENTS.local.md**, if it exists in the root, is one developer's own. Follow it as well. Its build and run commands
replace those above, but it does not change what a pull request may contain.
