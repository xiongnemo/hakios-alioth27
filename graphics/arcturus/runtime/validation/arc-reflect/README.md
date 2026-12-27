# ArcReflect

This K40 console probe requests pipeline reflection from the system Metal
device and encodes work through the legacy argument arrays. It builds one
source library for a render pipeline, a fragment stage with no resource
bindings and a compute pipeline. The probe requires Adreno 650 and Arcturus.

The render pipeline checks the legacy argument objects against the modern
bindings, including active status, access and indices. It locates a struct at
vertex buffer 1, looks up its members by name, and uses the reflected offsets
to populate the two fields. Vertex buffer 18 supplies positions. The fragment
stage reads a constant at buffer 2 and a texture and sampler both at index 0.
An oversized triangle must turn every pixel of a green 16-by-16 target magenta.
The compute function and descriptor must distinguish threadgroup memory at
index 0 from a device buffer at index 0. The kernel writes a sequence, executes
a threadgroup barrier and reads the sequence in reverse.

The options check repeats the same functions with and without buffer type
details, with no reflection requested and with a null reflection output.
It also checks for non-nil, empty arrays on the resource-free fragment stage.
Each command buffer has a 15-second deadline. The process has a 100-second
deadline including source compilation.

## Running a local test

Use the same local SDK, environment and output directory as
darwin/userland/arcturus.sh. Rebuild the plug-in with the matching AIR parser.
From the repository root run

~~~sh
check=$PWD/graphics/arcturus/runtime/validation/arc-reflect
bash "$check/build.sh"
EXTRA_BIN="$OBJ/arc-reflect/ArcReflect" RC_JOBS="$check/rc.jobs" bash darwin/userland/root26-darwin.sh
python3 -I -B "$check/verify.py" --self-test
python3 -I -B "$check/verify.py" "$log"
~~~

The image command selects a fresh job list for a small test image. If the test
already has programs and jobs, append the executable to EXTRA_BIN and include
the invocation once, after the compiler service starts. The sample rc.jobs waits
165 seconds. Use a Metal system image with GPU firmware and allow at least
300 seconds. Preserve other settings and include ArcReflect in metal_procs
and keep_words. A stand-alone example is
~~~
gpu=1 metal=1 metal_procs=ArcReflect keep_words=ArcReflect
~~~

The verifier requires one process and all nine checkpoints including the exact
readback counts. Kept-line replays may fill gaps in the original log. Missing,
out-of-order or failing checkpoints cause failure. A passing run covers these
specific reflection and encoding paths. Run the original SpriteKit and
SceneKit checks separately to validate the two frameworks.
