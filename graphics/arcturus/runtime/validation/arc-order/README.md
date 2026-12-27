# ArcOrder

This console client tests Metal submission ordering with the system A650
device. Four independent queues issue eight command buffers in total.
The only GPU work is filling and copying 256-byte shared buffers. No
shader compiler, presentation, or repeated load is needed.

Use the local SDK and the build environment of darwin/userland/arcturus.sh.
Run these commands from the repository root for a dedicated image.

~~~sh
check=$PWD/graphics/arcturus/runtime/validation/arc-order
bash "$check/build.sh"
EXTRA_BIN="$OBJ/arc-order/ArcOrder" RC_JOBS="$check/rc.jobs" bash darwin/userland/root26-darwin.sh
python3 -IB "$check/verify.py" --self-test
python3 -IB "$check/verify.py" "$log"
~~~

For a combined run append the binary and run /hakios/bin/ArcOrder once.
Merge ArcOrder into metal_procs and keep_words. Keep queue diagnostics,
remove ArcOrder from metal_not and leave deferred recording disabled.
For the caller submission experiment use the corresponding plugin and

~~~
gpu=1 metal=1 metal_procs=ArcOrder metal_inline=ArcOrder keep_words=ArcOrder,queue:
~~~

Omit metal_inline for a baseline and pass --baseline to verify.py.
If testing metal_queue_qos=ArcOrder, add --qos to the verifier as well.

| Trial | Operation | Required observation |
| --- | --- | --- |
| head | A reserves an idle queue, fills and commits. | A schedules and completes once. With the option enabled the driver reports caller submit 1. |
| event | A waits for a shared event. B explicitly enqueues and commits after A has committed. | Neither schedules before CPU release. B copies A's fill. A may already have left the ticket list. |
| reserved | A is enqueued. B commits implicitly, C enqueues and commits, then A commits. | B and C stay committed until A commits. B copies A, C copies B. |
| reenter | A's scheduled handler enqueues, commits and waits for B to be scheduled. | B can make progress without a handler waiting on its own delivery queue. A submits on the caller. B may find A still relinquishing its ticket. |

Each trial checks scheduled and completion callback order separately, command
status, errors and every byte. The event and reservation trials start a
waiter for the last buffer before releasing A and observe an 80 ms hold.
An independent timer releases a stuck event after two seconds and the
trial rejects this fallback. A process watchdog exits after 15 seconds.
A timeout, missing marker or wrong PID fails verification.

Expect PASS done cases=4/4. The default verifier also requires the driver
mode caller=1 qos=0, two caller submissions and an optional third in the
reentrant case. The proof uses the driver's markers. Status at the point
commit returns would be ambiguous if a worker ran promptly.
