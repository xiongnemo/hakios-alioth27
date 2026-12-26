; Query the compute quad lane and shift both ways across its boundaries.
; Hand-written AIR, MIT.

source_filename = "quad_lane_id"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

declare float @air.quad_shuffle_down.f32(float, i16)
declare i32 @air.quad_shuffle_up.u.i32(i32, i16)

define void @quad_lane_id(ptr addrspace(1) %out, i32 %gid, i32 %lane) local_unnamed_addr {
  %x = uitofp i32 %gid to float
  %a = call float @air.quad_shuffle_down.f32(float %x, i16 1)
  %b = call i32 @air.quad_shuffle_up.u.i32(i32 %gid, i16 2)
  %c = bitcast float %a to i32
  %d = xor i32 %b, %c
  %v = xor i32 %d, %lane
  %t = zext i32 %gid to i64
  %po = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %t
  store i32 %v, ptr addrspace(1) %po, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @quad_lane_id, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
!7 = !{i32 2, !"air.thread_index_in_quadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"lane"}
