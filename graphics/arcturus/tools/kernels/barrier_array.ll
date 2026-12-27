; SPDX-License-Identifier: MIT
; A workgroup barrier makes the maximum number of waves resident together.
; A 32-word local indexed at run time cannot fit the resulting ir3 budget.
target triple = "air64-apple-ios16.0.0"

declare void @air.wg.barrier(i32, i32)

define void @barrier_array(ptr addrspace(1) %out, i32 %id) {
entry:
  %a = alloca [32 x i32], align 4
  br label %loop
loop:
  %i = phi i32 [0, %entry], [%next, %loop]
  %p = getelementptr [32 x i32], ptr %a, i32 0, i32 %i
  %value = xor i32 %i, %id
  store i32 %value, ptr %p, align 4
  %next = add i32 %i, 1
  %more = icmp ult i32 %next, 32
  br i1 %more, label %loop, label %read
read:
  call void @air.wg.barrier(i32 2, i32 1)
  %index = and i32 %id, 31
  %q = getelementptr [32 x i32], ptr %a, i32 0, i32 %index
  %v = load i32, ptr %q, align 4
  %dst = getelementptr i32, ptr addrspace(1) %out, i32 %id
  store i32 %v, ptr addrspace(1) %dst, align 4
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @barrier_array, !1, !2}
!1 = !{}
!2 = !{!3, !4}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_name", !"uint"}
!4 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint"}
