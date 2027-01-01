; SPDX-License-Identifier: MIT
; A runtime subscript cannot be lowered by writing both candidates.
source_filename = "apple3_array_write_dynamic"
target datalayout = "e-p:64:64:64-i8:8:8-i32:32:32-i64:64:64-n8:16:32"
target triple = "air64-apple-ios16.5.0"
%tex = type { ptr addrspace(1) }
declare void @air.write_texture_2d.v4f16(ptr addrspace(1), <2 x i32>, <4 x half>, i32, i32)

define void @apple3_array_write_dynamic(ptr %out, <2 x i32> %gid) {
  %x = extractelement <2 x i32> %gid, i32 0
  %index = and i32 %x, 1
  %a = getelementptr [2 x %tex], ptr %out, i64 0, i32 %index, i32 0
  %first = load ptr addrspace(1), ptr %a, align 8
  call void @air.write_texture_2d.v4f16(ptr addrspace(1) %first, <2 x i32> %gid, <4 x half> zeroinitializer, i32 0, i32 0)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @apple3_array_write_dynamic, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.texture", !"air.location_index", i32 30, i32 2, !"air.write", !"air.arg_type_name", !"array<texture2d<half, write>, 2>", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}
