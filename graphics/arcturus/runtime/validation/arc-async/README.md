# ArcAsync

A console client of the system Metal framework on the K40. Submit one source
library, a compute descriptor, a direct compute function, a render descriptor
and an intentionally incomplete render descriptor, in that order. The caller
replaces the source and changes the compile options immediately after the API
returns. It also clears the valid descriptors' functions and fills the missing
vertex function in the invalid descriptor after submission.

Use the local SDK and environment of `darwin/userland/arcturus.sh`, with `OBJ`
pointing to the local build output. From the repository root run

```sh
check=$PWD/graphics/arcturus/runtime/validation/arc-async
bash "$check/build.sh"
EXTRA_BIN="$OBJ/arc-async/ArcAsync" RC_JOBS="$check/rc.jobs" bash darwin/userland/root26-darwin.sh
python3 -I -B "$check/verify.py" --self-test
python3 -I -B "$check/verify.py" "$log"
```

The image step rebuilds the selected test workspace's small image. Preserve its
other settings. Append the binary to any existing `EXTRA_BIN` list. For an
existing job list, insert the two lines of `rc.jobs` once, allowing the compiler
service to start. Use a Metal system image and GPU firmware with
`gpu=1 metal=1 metal_procs=ArcAsync metal_async=ArcAsync keep_words=ArcAsync`.
Add ArcAsync to existing process lists and remove it from `metal_not`.
Use `metal_async=1` to test the global setting instead.

Each call must return within two seconds. The test pumps the main run loop while
the compiler works. A separate 100-second deadline covers the whole run,
including a cold compiler launch. A fast worker can finish before the API
returns. Each callback must arrive off main exactly once, including the error
case. Expect the plug-in to refuse one render pipeline with no vertex function.
Its callback must receive nil and an NSError. The other four must return a result
and no error. The runner watches for duplicate callbacks for an extra second.

The final success marker is `ArcAsync[PID] PASS done calls=1,1,1,1,1`.
Use the verifier on the full loader log to check the preceding evidence,
including PID, callback counts, return times and explicit failures. A control
boot with `metal_async=0` should fail at the inline library callback or the
return-time bound. The test exercises compilation and callback semantics.
Use ArcCheck for GPU execution and readback.
