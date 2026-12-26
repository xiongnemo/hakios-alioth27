# ArcAsync

A console client of the system Metal framework on the K40. Submit one source
library, a compute descriptor, a direct compute function, a render descriptor
and an intentionally incomplete render descriptor, in that order. The caller
replaces the source and changes the compile options immediately after the API
returns. For the valid descriptors the caller switches to another valid
compute or fragment function after submission and checks the replacement
by name. The negative case starts with a fresh render descriptor without
a vertex function. The caller supplies that function only after the API
returns. All function setters receive valid objects.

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

After the five callbacks the probe executes the two pipeline states returned
by the descriptor calls. It reads all 16 compute results and all 1024 BGRA8
pixels of a full-screen triangle through a blit. Each command buffer has a
15-second completion timeout inside the overall deadline.

| Expected marker | Evidence |
| --- | --- |
| `PASS snapshot compute-desc words=16 add=7` | The input index plus 7 was written. The replacement kernel adds 91. |
| `PASS snapshot render pixels=1024 bgra=ffff0000` | The original fragment drew red. The replacement draws green and the initial clear is blue. |
| `PASS done calls=1,1,1,1,1` | Each callback arrived exactly once and both GPU checks succeeded. |

Use the verifier on the full loader log. It checks PID, callback counts,
return times, the readbacks and explicit failures. A control boot with
`metal_async=0` should fail at the inline library callback or the
return-time bound. A worker may read the inputs before the replacements
run, so a successful result alone cannot establish when a copy occurred.
