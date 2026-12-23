# Mutation testing: running a negative control

There is no automated mutation tool in this repository. Mutation testing here means a **negative control**:
break the one thing a test claims to check, by hand, and watch that test fail. A test that still passes
with its feature broken tests nothing. When a bead's acceptance criteria name a control ("with X removed,
test Y fails"), it has to be **run**. A control that was reasoned from the code ("it would fail") counts as
not run.

## The procedure

1. **Work in a scratch copy, never in the change under review.** From the worktree, copy the tracked and
   untracked files without build output:

   ```bash
   mkdir -p /tmp/control
   git ls-files -z -co --exclude-standard | tar --null -T - -cf - | tar -xf - -C /tmp/control
   ```

   For a control that must fail **on the base build** (the old code), take the base commit instead:
   `git archive <base> | tar -x -C /tmp/control`.

2. **Build it the way the gate does:**

   ```bash
   cd /tmp/control
   cmake --preset dev && cmake --build --preset dev
   ```

   The `dev` preset is a Release build into `cmake-build-debug/`. A plain `cmake -B build` gives a different
   build type, so use the preset.

3. **Make the smallest mutation that breaks exactly that feature.** Remove a call, invert a compare, skip a
   wait, or write one wrong byte. In assembly, replacing an instruction with `NOP`s, or a check with
   `BRA` past it, keeps the code layout close to the original. Then rebuild with
   `cmake --build --preset dev`.

4. **Run only the named test, from `bin/`:**

   ```bash
   cd cmake-build-debug/bin
   ./gui_desk_tests --gtest_filter='LaunchTest.ABodyPassing87FFIsRefusedBeforeTeardown'
   ```

   The tests must start in `bin/`, because the machine finds `../kernel/kernel.rom` and the other ROMs
   relative to it. Each area has its own binary (`gui_desk_tests`, `dos_fat16_tests`, `kpanic_tests`...),
   listed in `tests/CMakeLists.txt`.

5. **Read the real failure, and quote it.** The evidence is the assertion's `file:line` and the message it
   printed. For example:

   ```
   test_gui_desk.cpp:4424: Failure
   Expected equality of these values:
     peek(kMark)
       Which is: 'w' (119, 0x77)
   ```

   A bare `[  FAILED  ]` line names the test but not what failed, so it isn't enough. Check that the
   message is about the mutated feature and not something unrelated that the mutation also broke.

6. **Restore the scratch copy and confirm the test passes again.** Then delete the scratch copy.

## Runners without a file and line

Some checks don't print a `file:line`. Quote the failing check's own message instead.

- **CMake-script validators** (`validate_kernel_rom`, `validate_memory_layout`, `io_equates_agree`,
  `opcode_table_current` and the scripts in `tests/scripts/`) run under ctest:
  `ctest --preset dev -R io_equates_agree --output-on-failure`, then quote their `FATAL_ERROR` message.
- **`monitor_integration_tests`** uses its own harness and reports per check, ending in a summary line.
  Quote the check that failed.

## Things that make a control lie

- **The traps in `docs/review-notes.md`**, under "Tests that look like tests but can't fail". The return
  path's clear, harnesses that never advance a frame, source-text checks and narrow restore checks all let
  a test pass with its feature broken.
- **Hard-to-find mutations** are listed in `docs/review-notes.md` under "Controls that are hard to find".
- **Filtered output.** Read every fixture's result lines, not one fixture's.
- **The host environment.** Some state reaches a test from the host. The KPANIC fixture pins `TZ`, because
  the RTC converts its pinned instant through `localtime_r`. If a control's result changes with no source
  change, suspect the host before the code.
