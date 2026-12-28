; SPDX-License-Identifier: MIT
; Use an opaque set, an i64 descriptor and dynamic workgroup sizes.
source_filename = "gpu_icb_groups"
target datalayout = "e-p:64:64:64-i8:8:8-i32:32:32-i64:64:64-n8:16:32"
target triple = "air64-apple-ios16.5.0"
declare void @air.reset_compute_command(ptr addrspace(1), i32)
declare void @air.concurrent_dispatch_threadgroups_compute_command(ptr addrspace(1), i32, <3 x i32>, <3 x i32>)

define void @gpu_icb_groups(ptr addrspace(1) %set, i32 %gid) {
  %word = load i64, ptr addrspace(1) %set, align 8
  %icb = inttoptr i64 %word to ptr addrspace(1)
  %index = add i32 %gid, 2
  %size = insertelement <3 x i32> <i32 0, i32 1, i32 1>, i32 %gid, i32 0
  call void @air.reset_compute_command(ptr addrspace(1) %icb, i32 0)
  call void @air.concurrent_dispatch_threadgroups_compute_command(ptr addrspace(1) %icb, i32 %index, <3 x i32> <i32 9, i32 5, i32 2>, <3 x i32> %size)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @gpu_icb_groups, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 8, !"air.location_index", i32 3, i32 1, !"air.read", !"air.address_space", i32 1, !"air.struct_type_info", !7, !"air.arg_type_name", !"GroupSet", !"air.arg_name", !"set"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
!7 = !{i32 0, i32 8, i32 0, !"command_buffer", !"dst", !"air.indirect_argument", !8}
!8 = !{i32 0, !"air.command_buffer", !"air.location_index", i32 7, i32 1, !"air.arg_type_name", !"command_buffer", !"air.arg_name", !"dst"}
