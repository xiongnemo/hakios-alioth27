# ArcScale

Two small console commands run the same MPS image scaling checks in separate
processes in a single boot. The first executable, ArcScale, uses the device's
normal capability answers. The second, ArcMPS, uses the existing opt-in that
reports 32-bit float filtering on the K40. The commands use only public Metal
and MPS calls. Neither changes any driver state or framework implementation.

## Run locally

Use the local SDK and environment of darwin/userland/arcturus.sh. Run these
commands from the repository root for a dedicated test image.

~~~sh
check=$PWD/graphics/arcturus/runtime/validation/arc-scale
bash "$check/build.sh"
bins="$OBJ/arc-scale/ArcScale $OBJ/arc-scale/ArcMPS"
EXTRA_BIN="$bins" RC_JOBS="$check/rc.jobs" bash darwin/userland/root26-darwin.sh
python3 -I -B "$check/verify.py" "$log"
~~~

The binaries go into a new directory. ArcMPS needs that exact basename for
the driver's existing opt-in. Include only one ArcMPS executable per image.
For a combined test, append both binaries and run the two commands in the
order in rc.jobs once the compiler service is available. The init job runner
continues to the second command even if the first reports a numerical failure.
Each command has its own 90-second timeout.

Use a GPU and Metal test image with the FP32 probe driver. Merge these entries
into existing lists, remove both processes from metal_not, and keep the same
feature profile for each. Only one metal_fp32_filter token is allowed.

~~~
gpu=1 metal=1 metal_fps=1 metal_procs=ArcScale,ArcMPS metal_fp32_filter=ArcMPS keep_words=ArcScale,ArcMPS,fp32-probe:
~~~

## Interpret the result

The prefix ArcScale[pid] is followed by base or probe. CAP gives the public
FP32 filtering answer (minus one if absent), MPS support and hexadecimal masks
of the Apple 1–9, Common 1–3, Mac 1–2 and Metal 3 families, in that order.
The first family in each group occupies bit zero. The verifier reports both
answers, requires equal families and requires the matching driver opt-in for
the probe PID. Equal family answers cannot identify which capability a framework
queried. With metal_fps enabled, inspect the driver's compiled pipeline names
under each PID for any change in kernel selection.

The same 32-by-16 ramp is scaled to 16 by 8 and 64 by 32, using R32Float and
R16Float. Each result is checked against a single bilinear interpolation at the
mapped pixel centre with zero borders. The count named twice measures a separate
hypothesis. Four integer taps each fetch a four-texel average via a linear
sampler before the shader interpolates them. The first downsample differs
between the models, 0.0234375 versus 0.0087890625. Only the first model can
pass an MPS case. The tolerances are 0.0002 for R32Float and 0.0006 for R16Float.

The probe also compiles one independent kernel that places nearest and linear
states at dynamic slots 0 and 3 and declares separate constexpr samplers. It
compares four integer taps, four texel-centre taps, and a single sample at
the mapped centre. A second dispatch swaps only the dynamic states. Each
dispatch checks 1536 floats. Single linear samples must retain their usual
filtering even if a framework has already applied its own interpolation.

The verifier requires both processes and every result. It prints diagnostic
counts before returning failure for any numerical mismatch. To run host checks

~~~sh
cc -std=c11 -O2 -Wall -Wextra -Werror "$check/reference_test.c" -lm -o "$OBJ/arc-scale/reference"
"$OBJ/arc-scale/reference"
python3 -I -B "$check/verify.py" --self-test
~~~


## Float filtering on alioth

On the measured A650 (0x06050002), both float-filtering capability queries
default to enabled. Both methods must already be inherited with the expected
Boolean signatures. `metal_fp32_native=0` restores inherited answers.
`metal_fp32_native=NAME` limits this to a single process. The presence of the
old `metal_fp32_filter` experiment suppresses the new default, including in
its unmodified control. Combining both arguments disables both overrides.
The switch leaves family answers, sampler states and sample coordinates
unchanged. Compare half and float scaling as well as direct samples.

### Measuring both FP32 capability routes

A second build mode places a single ArcScale in a separate directory. Use it
for two independent boots, leaving the original paired commands unchanged.
This client reads the public supports32BitFloatFiltering property and the
device implementation's isFloat32FilteringSupported getter. The second query
requires an existing selector with the Objective-C BOOL signature. It reports
minus one if absent and minus two if the method or ABI cannot be confirmed.
The probe installs no methods and changes no capability or sampler state.

~~~sh
bash "$check/build.sh" --query
EXTRA_BIN="$OBJ/arc-scale-query/ArcScale" RC_JOBS="$check/rc.query" bash darwin/userland/root26-darwin.sh
python3 -I -B "$check/verify.py" --mode baseline "$baseline_log"
python3 -I -B "$check/verify.py" --mode enabled "$enabled_log"
~~~

Include ArcScale in metal_procs and keep_words. Keep the normal Apple1,
Apple2, Common1 profile for both boots. Omit the earlier per-process FP32
probe. For the baseline add `metal_fp32_native=0`. For the enabled run omit
the switch or use `metal_fp32_native=ArcScale` on the tested A650.

The query marker must name both fields, fp32 and format_filter. Baseline
requires 0 and 0, enabled requires 1 and 1. The client treats contradictory
or unavailable answers as failures. Both modes retain all four original
MPS colour and geometry checks. Only when both answers are affirmative does
it run the two explicit linear and nearest sampler comparisons. Baseline
numerical failures remain failures even if the measured values match the
double-interpolation hypothesis. The family masks, all counts, both float
tolerances and the original direct and swapped sampler checks are unchanged.

### Opt-in normalized float filtering with mipmaps

Use the separate --mips build for the enabled A650 configuration above.
Install one ArcScale and use rc.query once, or add /hakios/bin/ArcScale to
an existing job after the compiler service is available. Keep the same
family answers and metal_fp32_native=ArcScale. Omit metal_fp32_filter.

~~~sh
bash "$check/build.sh" --mips
EXTRA_BIN="$OBJ/arc-scale-mips/ArcScale" RC_JOBS="$check/rc.query" bash darwin/userland/root26-darwin.sh
python3 -I -B "$check/verify.py" --mode mips "$log"
cc -std=c11 -O2 -Wall -Wextra -Werror "$check/mip_reference_test.c" -lm -o "$OBJ/arc-scale-mips/reference"
"$OBJ/arc-scale-mips/reference"
python3 -I -B "$check/verify.py" --self-test
~~~

The mips role requires both capability answers to be 1 and runs all six
enabled checks before testing R32Float, RG32Float and RGBA32Float. Each
32 by 16 texture has six manually populated and read-back levels down to a
single texel. Distinct patterns per channel and level include negative and
greater-than-one values. Each compute dispatch evaluates 128 normalized
points with clamp-to-edge addressing. These include texel centres, fractional
positions, borders and a level beyond the tail. The three paths cover

* bilinear samples at integer LOD across all six levels,
* trilinear samples at 1/4, 1/2 and 3/4 between every adjacent pair,
* the same trilinear samples with the encoder limiting LOD to [1, 3].

The CPU compares all four components, including default channels, using the
same finite-value check and absolute error below 0.0002 as the sampler
controls. Each format contributes 1536 comparisons. The INFO fields
within_bad, cross_bad and clamp_bad split errors by path. For a mismatch,
divide first by 12 for the point, use (first / 4) % 3 for the path and
first % 4 for the channel, all with integer arithmetic and zero-based indices.
The sentinel 1536 means no mismatch. The verifier requires all nine cases
and a final PASS done cases=9 failures=0. These checks exercise explicit LOD
on 2D textures. Implicit derivatives and anisotropic filtering are untested.
