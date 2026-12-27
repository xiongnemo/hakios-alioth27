# ArcMPS

A console probe for native Metal Performance Shaders on Adreno 650. It links
the system frameworks and creates a device with MTLCreateSystemDefaultDevice.
The first nine cases use MPS. The last five use three small independent Metal
kernels compiled from a single source library. All 14 cases have CPU references.

Use the local toolchain and environment of darwin/userland/arcturus.sh, with
OBJ pointing at the local output directory. From the repository root run

```sh
p=$PWD/graphics/arcturus/runtime/validation/arc-mps
cc -std=c11 -Wall -Wextra -Werror -O2 "$p/models_test.c" -lm -o "$OBJ/arc-mps-check"
"$OBJ/arc-mps-check"
python3 -I -B "$p/verify.py" --self-test
bash "$p/build.sh"
EXTRA_BIN="$OBJ/arc-mps/ArcMPS" RC_JOBS="$p/rc.jobs" bash darwin/userland/root26-darwin.sh
python3 -I -B "$p/verify.py" "$log"
```

The image step is for a dedicated local RAM test workspace. Preserve the
other settings of a working Metal image, including the local default libraries
for MPSCore, MPSImage and MPSMatrix. Add ArcMPS to the existing EXTRA_BIN list
and append /hakios/bin/ArcMPS to an existing job list if combining tests. The
standalone rc.jobs allows 165 seconds for startup. One such delay is enough for
a combined list. Use gpu=1 metal=1 metal_procs=ArcMPS keep_words=ArcMPS or
append ArcMPS to both process lists. Exclude it from metal_not.

The process exits with 0 after PASS done cases=14 failures=0, with 1 after
reporting numerical errors, and with 2 on setup, compilation or command
failure. Each submitted buffer has a 15-second completion deadline. A second
deadline limits the entire probe to 150 seconds. Run the verifier on a single
loader log. It checks the process ID, case names and order, exact sample counts,
failure totals and consistency of any kept-line replays. Preserve the INFO
lines when reporting a failure.

| Cases | What the readbacks distinguish |
| --- | --- |
| sweep | One 64 × 64 R8 histogram followed by BGRA at byte offset 1024 in the same buffer. Every bin of Y, R, G and B should hold 16. A red bin of 48 alone cannot establish channel order. |
| bgra, rgba, atomic | The same logical image in two byte orders and a separate BGRA Metal control. Red contributes 4096 at 255, green 4096 at 0 and blue 2048 at each endpoint. Each channel should sum to 4096. |
| bilinear, integer, centred | Halve a 32 × 16 R32Float ramp. Compare MPS and an explicit nearest sampler at integer and half-integer pixel coordinates. The expected first value is 0.0234375. The twice count reports how many outputs match a second, diagnostic model using linear filtering with a zero border on each of the four taps. Its first value is 0.0087890625. Only the first model contributes to PASS. |
| product, small, outer, identity, padded | Check the entire 16 × 16 product, a 4 × 4 product, an inner dimension of one, a right identity and a leading dimension of 20. In the first test C[0,0] should be -1. Its first term alone is 6. The k1 count compares each element to that single-term model. |
| scalar, vector | Independently multiply the same two 16 × 16 inputs using scalar and four-column loads and stores. These controls use plain Metal buffers. |

A numerical failure continues to the remaining cases. A failure limited to
MPS narrows the investigation to code and bindings particular to that path.
A shared failure on an independent Metal control is evidence to check the
driver's underlying sampler, atomic or buffer operations. These comparisons
do not identify a particular instruction by themselves.

## Opt-in Float32 linear filtering experiment

Only the ArcMPS process on an A650 reporting chip ID 0x06050002 accepts the
single boot token metal_fp32_filter=ArcMPS. Other names, lists, 1 and repeated
values leave the device's inherited filtering policy alone. Use this setting
to check whether declaring support changes MPS's choice of bilinear kernel.
The diagnostic exposes the existing A6xx linear sampler to this probe and
prints the first 24 sampler descriptors' filter and coordinate settings.

Build with the separate output path below. Keep the executable name ArcMPS.
Use this binary in place of the ordinary one in the local test image.

```sh
bash "$p/build.sh" --fp32
EXTRA_BIN="$OBJ/arc-mps-fp32/ArcMPS" RC_JOBS="$p/rc.jobs" bash darwin/userland/root26-darwin.sh
python3 -I -B "$p/verify.py" --fp32 "$log"
```

Expect "fp32-probe: enabled for ArcMPS" in the driver log and
"PASS fp32-filter enabled" from the process. The latter checks the public
property before creating a linear sampler. The 17-case build adds r32, rg32
and rgba32. Each compares two separately bound linear samplers, one in pixel
coordinates and one in normalised coordinates. Both address the centre of
each 2 × 2 footprint of a signed 32 × 16 pattern. Each case checks all four
returned components including missing colour channels and alpha, giving
128 × 2 × 4 = 1024 comparisons. The MPS bilinear test stays independent of
these checks. The verifier rejects a normal 14-case run in this mode.
