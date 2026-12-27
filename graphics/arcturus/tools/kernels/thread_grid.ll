; SPDX-License-Identifier: MIT
; Scalar AIR grid contract for a launch with at most 64 lanes. Write the
; global shape and the next active lane's global ID after a real barrier.
source_filename = "thread_grid"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@shared = internal addrspace(3) global [64 x i32] undef, align 4
declare void @air.wg.barrier(i32, i32)

define void @thread_grid(ptr addrspace(1) %out, i32 %gid, i32 %lid, i32 %group, i32 %groups, i32 %threads, i32 %local) {
  %here = getelementptr inbounds [64 x i32], ptr addrspace(3) @shared, i32 0, i32 %lid
  store i32 %gid, ptr addrspace(3) %here, align 4
  call void @air.wg.barrier(i32 2, i32 1)
  %plus = add i32 %lid, 1
  %next = urem i32 %plus, %local
  %there = getelementptr inbounds [64 x i32], ptr addrspace(3) @shared, i32 0, i32 %next
  %neighbour = load i32, ptr addrspace(3) %there, align 4
  %at = mul i32 %gid, 5
  %a = getelementptr inbounds i32, ptr addrspace(1) %out, i32 %at
  %b = getelementptr inbounds i32, ptr addrspace(1) %a, i32 1
  %c = getelementptr inbounds i32, ptr addrspace(1) %a, i32 2
  %d = getelementptr inbounds i32, ptr addrspace(1) %a, i32 3
  %e = getelementptr inbounds i32, ptr addrspace(1) %a, i32 4
  store i32 %neighbour, ptr addrspace(1) %a, align 4
  store i32 %group, ptr addrspace(1) %b, align 4
  store i32 %groups, ptr addrspace(1) %c, align 4
  store i32 %threads, ptr addrspace(1) %d, align 4
  store i32 %local, ptr addrspace(1) %e, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @thread_grid, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8, !9, !10, !11}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
!7 = !{i32 2, !"air.thread_position_in_threadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"lid"}
!8 = !{i32 3, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"group"}
!9 = !{i32 4, !"air.threadgroups_per_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"groups"}
!10 = !{i32 5, !"air.threads_per_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"threads"}
!11 = !{i32 6, !"air.threads_per_threadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"local"}
