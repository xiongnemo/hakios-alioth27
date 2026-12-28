; SPDX-License-Identifier: MIT
; Direct producers with separate backing storage for the command slots.
source_filename = "gpu_icb_slots"
target datalayout = "e-p:64:64:64-i8:8:8-i16:16:16-i32:32:32-i64:64:64-n8:16:32"
target triple = "air64-apple-ios16.5.0"
%"struct.metal::command_buffer" = type { ptr addrspace(1) }
%struct.DrawSet = type { %"struct.metal::command_buffer" }

declare void @air.set_vertex_buffer_render_command.p1i8(ptr addrspace(1), i32, ptr addrspace(1), i64, i32)
declare void @air.set_fragment_buffer_render_command.p1i8(ptr addrspace(1), i32, ptr addrspace(1), i32)
declare void @air.draw_primitives_render_command(ptr addrspace(1), i32, i32, i32, i32, i32, i32)
declare void @air.set_kernel_buffer_compute_command.p1i8(ptr addrspace(1), i32, ptr addrspace(1), i64, i32)
declare void @air.concurrent_dispatch_threadgroups_compute_command(ptr addrspace(1), i32, <3 x i32>, <3 x i32>)

define void @gpu_icb_slots(ptr addrspace(1) %set, i32 %gid, ptr addrspace(1) %left, ptr addrspace(1) %right) {
  %p = getelementptr inbounds %struct.DrawSet, ptr addrspace(1) %set, i64 0, i32 0, i32 0
  %icb = load ptr addrspace(1), ptr addrspace(1) %p, align 8
  call void @air.set_vertex_buffer_render_command.p1i8(ptr addrspace(1) %icb, i32 0, ptr addrspace(1) %left, i64 -1, i32 1)
  call void @air.set_fragment_buffer_render_command.p1i8(ptr addrspace(1) %icb, i32 0, ptr addrspace(1) %right, i32 2)
  call void @air.draw_primitives_render_command(ptr addrspace(1) %icb, i32 0, i32 3, i32 0, i32 6, i32 1, i32 0)
  call void @air.set_vertex_buffer_render_command.p1i8(ptr addrspace(1) %icb, i32 1, ptr addrspace(1) %right, i64 -1, i32 1)
  call void @air.set_fragment_buffer_render_command.p1i8(ptr addrspace(1) %icb, i32 1, ptr addrspace(1) %left, i32 2)
  call void @air.draw_primitives_render_command(ptr addrspace(1) %icb, i32 1, i32 3, i32 0, i32 6, i32 1, i32 0)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @gpu_icb_slots, !3, !4}
!3 = !{}
!4 = !{!5, !6, !9, !10}
!5 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 8, !"air.location_index", i32 3, i32 1, !"air.read", !"air.address_space", i32 1, !"air.struct_type_info", !7, !"air.arg_type_name", !"DrawSet", !"air.arg_name", !"set"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
!7 = !{i32 0, i32 8, i32 0, !"command_buffer", !"dst", !"air.indirect_argument", !8}
!8 = !{i32 0, !"air.command_buffer", !"air.location_index", i32 7, i32 1, !"air.arg_type_name", !"command_buffer", !"air.arg_name", !"dst"}
!9 = !{i32 2, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"left"}
!10 = !{i32 3, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"right"}
