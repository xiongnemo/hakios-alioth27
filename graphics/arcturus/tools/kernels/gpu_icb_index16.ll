; SPDX-License-Identifier: MIT
; The index stream starts three elements farther in per lane.
source_filename = "gpu_icb_index16"
target datalayout = "e-p:64:64:64-i8:8:8-i16:16:16-i32:32:32-i64:64:64-n8:16:32"
target triple = "air64-apple-ios16.5.0"
%"struct.metal::command_buffer" = type { ptr addrspace(1) }
%struct.DrawSet = type { %"struct.metal::command_buffer" }

declare void @air.reset_render_command(ptr addrspace(1), i32)
declare void @air.draw_indexed_primitives_render_command.p1i16(ptr addrspace(1), i32, i32, i32, ptr addrspace(1), i32, i32, i32)

define void @gpu_icb_index16(ptr addrspace(1) %set, i32 %gid, ptr addrspace(1) %indices) {
  %p = getelementptr inbounds %struct.DrawSet, ptr addrspace(1) %set, i64 0, i32 0, i32 0
  %icb = load ptr addrspace(1), ptr addrspace(1) %p, align 8
  call void @air.reset_render_command(ptr addrspace(1) %icb, i32 0)
  %first = mul i32 %gid, 3
  %idx = getelementptr inbounds i16, ptr addrspace(1) %indices, i32 %first
  call void @air.draw_indexed_primitives_render_command.p1i16(ptr addrspace(1) %icb, i32 %gid, i32 3, i32 3, ptr addrspace(1) %idx, i32 2, i32 -1, i32 5)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @gpu_icb_index16, !3, !4}
!3 = !{}
!4 = !{!5, !6, !9}
!5 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 8, !"air.location_index", i32 3, i32 1, !"air.read", !"air.address_space", i32 1, !"air.struct_type_info", !7, !"air.arg_type_name", !"DrawSet", !"air.arg_name", !"set"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
!7 = !{i32 0, i32 8, i32 0, !"command_buffer", !"dst", !"air.indirect_argument", !8}
!8 = !{i32 0, !"air.command_buffer", !"air.location_index", i32 7, i32 1, !"air.arg_type_name", !"command_buffer", !"air.arg_name", !"dst"}
!9 = !{i32 2, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 2, !"air.arg_type_align_size", i32 2, !"air.arg_type_name", !"ushort", !"air.arg_name", !"indices"}
