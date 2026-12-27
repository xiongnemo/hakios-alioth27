; SPDX-License-Identifier: MIT
; Read the first element of three tiles, eight words apart. The pointer
; advances in a separate latch, reached only after the loop header.
; Entry's direct edge to the header is folded away. Its pointer to another
; resource must be excluded both at the header and when emitting phi stores.
source_filename = "ptr_latch"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

define void @ptr_latch(ptr addrspace(1) %in, ptr addrspace(1) %out, i32 %gid) {
entry:
  br i1 true, label %start, label %header
start:
  br label %header
header:
  %p = phi ptr addrspace(1) [ %out, %entry ], [ %in, %start ], [ %next, %latch ]
  %i = phi i32 [ 0, %entry ], [ 0, %start ], [ %after, %latch ]
  %s = phi i32 [ 0, %entry ], [ 0, %start ], [ %sum, %latch ]
  %v = load i32, ptr addrspace(1) %p, align 4
  %sum = add i32 %v, %s
  %after = add i32 %i, 1
  %more = icmp ult i32 %after, 3
  br i1 %more, label %latch, label %done
latch:
  %next = getelementptr inbounds i32, ptr addrspace(1) %p, i32 8
  br label %header
done:
  %dst = getelementptr inbounds i32, ptr addrspace(1) %out, i32 %gid
  store i32 %sum, ptr addrspace(1) %dst, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @ptr_latch, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"in"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
