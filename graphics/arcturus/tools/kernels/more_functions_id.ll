; Inverse hyperbolics, signed packing and both rounding modes for integer averages.
; Hand-written AIR, MIT.

source_filename = "more_functions_id"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

declare float @air.fast_asinh.f32(float)
declare float @air.acosh.f32(float)
declare float @air.atanh.f32(float)
declare half @air.asinh.f16(half)
declare <4 x float> @air.unpack.snorm4x8.v4f32(i32)
declare i32 @air.hadd.s.i32(i32, i32)
declare i32 @air.rhadd.u.i32(i32, i32)

define void @more_functions_id(ptr addrspace(1) %out, i32 %gid) local_unnamed_addr {
  %xf = uitofp i32 %gid to float
  %un = call <4 x float> @air.unpack.snorm4x8.v4f32(i32 %gid)
  %x = extractelement <4 x float> %un, i32 0
  %a = call float @air.fast_asinh.f32(float %x)
  %b = call float @air.acosh.f32(float %xf)
  %c = call float @air.atanh.f32(float %x)
  %h = fptrunc float %xf to half
  %d = call half @air.asinh.f16(half %h)
  %e = fpext half %d to float
  %ab = fadd float %a, %b
  %ce = fadd float %c, %e
  %z = fadd float %ab, %ce
  %bits = bitcast float %z to i32
  %u = call i32 @air.rhadd.u.i32(i32 %gid, i32 -16)
  %s = call i32 @air.hadd.s.i32(i32 %gid, i32 -7)
  %i = xor i32 %u, %s
  %v = xor i32 %i, %bits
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
!2 = !{ptr @more_functions_id, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
