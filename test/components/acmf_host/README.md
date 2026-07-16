# ACMF Host Tests

The host project contains four independent Unity/CTest suites with explicit
ownership:

- `acmf_core_host_tests` owns ACMF core registration, handles, capture,
  loopback, and audio resampling.
- `acmf_adapters_host_tests` owns ADC (mono and stereo builds), default DAC,
  I2S, BT card, and ACMF BT behavior.
- `acmf_dac_tuner_host_tests` owns the DAC tuner adapter contract.
- `acmf_tuner_host_tests` owns tuner lifecycle, stream, failure, and policy
  behavior.

All commands below run from the repository root and keep generated files under
`/tmp`.

## Normal Run

```sh
cmake -S arcs-sdk/test/components/acmf_host -B /tmp/acmf-host-tests
cmake --build /tmp/acmf-host-tests
ctest --test-dir /tmp/acmf-host-tests --output-on-failure
```

## Strict Run

Strict warnings use a separate build directory and promote compiler warnings to
errors:

```sh
cmake -S arcs-sdk/test/components/acmf_host -B /tmp/acmf-host-strict \
  -DCMAKE_C_FLAGS='-Wall -Wextra -Werror'
cmake --build /tmp/acmf-host-strict
ctest --test-dir /tmp/acmf-host-strict --output-on-failure
```

## Coverage Gate

Coverage requires Python 3 and `gcovr==8.4` in that interpreter's environment:

```sh
python3 -m venv /tmp/acmf-host-venv
/tmp/acmf-host-venv/bin/python -m pip install gcovr==8.4
cmake -S arcs-sdk/test/components/acmf_host -B /tmp/acmf-host-coverage \
  -DACMF_ENABLE_COVERAGE=ON \
  -DPython3_EXECUTABLE=/tmp/acmf-host-venv/bin/python
cmake --build /tmp/acmf-host-coverage --target coverage
```

Configuration rejects any gcovr version other than 8.4. GNU builds locate a
compiler-reported or target-prefixed gcov and require its major version to
match the compiler. Clang builds similarly require a matching llvm-cov major
version and invoke it through a generated wrapper. Override tool discovery
with `-DACMF_GCOV_EXECUTABLE=/path/to/gcov` for GNU or
`-DACMF_LLVM_COV_EXECUTABLE=/path/to/llvm-cov` for Clang; overrides must also
match the compiler major version.

The `coverage` target builds all four suites, removes only stale `.gcda` files
from its build tree, and runs CTest. It then writes the combined terminal,
detailed HTML, and Cobertura XML reports before running the core and
adapters/tuner terminal gates in that order. The gates enforce these
line-coverage thresholds:

- Core: `components/acmf/acmf.c` and
  `components/acmf/utils/audio_resample.c`, at least 85%.
- Adapters/tuner: `components/acmf/card/*.c`,
  `components/acmf/acmf_bt.c`, and
  `components/acmf/utils/tunner/tunner_audio_play.c`, at least 75%. This group
  covers ADC mono and stereo builds, default and tuner DAC modes, I2S, BT card,
  ACMF BT, and tuner.

Host tests, fakes, and Unity are excluded. The combined reports are written to
`/tmp/acmf-host-coverage/coverage/index.html` and
`/tmp/acmf-host-coverage/coverage/coverage.xml`.

## Known Production Gaps

The current 137 tests complete with zero failures and six narrowly matched
dynamic ignores. Each ignore activates only when the exact known production
behavior is observed:

- Core stereo-to-mono read forwards truncated stereo samples instead of mono
  averages.
- Capture forwards stereo microphone samples instead of mono averages.
- Loopback accepts mismatched input and output formats.
- A normal-rate DAC tuner write returns a byte count instead of a sample count.
- A resampled DAC tuner write returns a byte count instead of a sample count.
- Direct tuner deinitialization exits before stopping audio and leaves the
  playback state active.

There is one additional I2S odd-sample padding read gap that is not dynamically
ignored: the host write test supplies a padding sample because production rounds
the byte count to whole I2S words and may read that padding.
