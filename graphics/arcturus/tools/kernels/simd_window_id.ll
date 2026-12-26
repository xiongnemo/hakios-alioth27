; Segmented shifts, full-width rotation, and both integer and half fill values.
; Hand-written AIR, MIT.

source_filename = "simd_window_id"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

declare i16 @air.get_simdgroup_size.i16()
declare i32 @air.simd_shuffle_and_fill_down.u.i32(i32, i32, i16, i16)
declare i32 @air.simd_shuffle_and_fill_up.u.i32(i32, i32, i16, i16)
declare half @air.simd_shuffle_and_fill_down.f16(half, half, i16, i16)
declare i32 @air.simd_shuffle_rotate_down.u.i32(i32, i16)
declare i32 @air.simd_shuffle_rotate_up.u.i32(i32, i16)

define void @simd_window_id(ptr addrspace(1) %out, i32 %gid) local_unnamed_addr {
  %width = call i16 @air.get_simdgroup_size.i16()
  %f = add i32 %gid, 1000
  %a = call i32 @air.simd_shuffle_and_fill_down.u.i32(i32 %gid, i32 %f, i16 3, i16 4)
  %b = call i32 @air.simd_shuffle_and_fill_up.u.i32(i32 %gid, i32 %f, i16 2, i16 %width)
  %h = uitofp i32 %gid to half
  %neg = fneg half %h
  %z = call half @air.simd_shuffle_and_fill_down.f16(half %h, half %neg, i16 2, i16 8)
  %bits = bitcast half %z to i16
  %c = zext i16 %bits to i32
  %d = call i32 @air.simd_shuffle_rotate_down.u.i32(i32 %gid, i16 3)
  %e = call i32 @air.simd_shuffle_rotate_up.u.i32(i32 %gid, i16 5)
  %ab = xor i32 %a, %b
  %de = xor i32 %d, %e
  %abc = xor i32 %ab, %c
  %v = xor i32 %abc, %de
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
!2 = !{ptr @simd_window_id, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
