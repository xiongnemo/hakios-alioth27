; SPDX-License-Identifier: MIT
; A dynamic texture choice, an independent sampler choice and another read
; with the opposite texture. All four pairs occur in each group of four lanes.
source_filename = "apple3_arrays"
target datalayout = "e-p:64:64:64-i64:64:64-n8:16:32"
target triple = "air64-apple-ios16.5.0"
%tex = type { ptr addrspace(1) }
%samp = type { ptr addrspace(2) }
declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)

define void @apple3_arrays(ptr %textures, ptr %samplers, ptr addrspace(1) %out, i32 %gid) {
  %ti = and i32 %gid, 1
  %hi = lshr i32 %gid, 1
  %si = and i32 %hi, 1
  %ri = xor i32 %ti, 1
  %tex64 = zext i32 %ti to i64
  %smp64 = zext i32 %si to i64
  %oth64 = zext i32 %ri to i64
  %ta = getelementptr inbounds [2 x %tex], ptr %textures, i64 0, i64 %tex64, i32 0
  %sa = getelementptr inbounds [2 x %samp], ptr %samplers, i64 0, i64 %smp64, i32 0
  %other = getelementptr inbounds [2 x %tex], ptr %textures, i64 0, i64 %oth64, i32 0
  %t = load ptr addrspace(1), ptr %ta, align 8
  %s = load ptr addrspace(2), ptr %sa, align 8
  %r = load ptr addrspace(1), ptr %other, align 8
  %sample = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) %s, <2 x float> <float 1.25, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.0, float 0.0, i32 0)
  %sv = extractvalue { <4 x float>, i8 } %sample, 0
  %sx = extractelement <4 x float> %sv, i32 0
  %read = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %r, <2 x i32> zeroinitializer, i32 0, i32 0)
  %rv = extractvalue { <4 x float>, i8 } %read, 0
  %rx = extractelement <4 x float> %rv, i32 0
  %sxx = fmul float %sx, 64.0
  %ans = fadd float %sxx, %rx
  %oi = zext i32 %gid to i64
  %op = getelementptr float, ptr addrspace(1) %out, i64 %oi
  store float %ans, ptr addrspace(1) %op, align 4
  ret void
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @apple3_arrays, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8}
!5 = !{i32 0, !"air.texture", !"air.location_index", i32 3, i32 2, !"air.sample", !"air.arg_type_name", !"array<texture2d<float, sample>, 2>", !"air.arg_name", !"textures"}
!6 = !{i32 1, !"air.sampler", !"air.location_index", i32 5, i32 2, !"air.arg_type_name", !"array<sampler, 2>", !"air.arg_name", !"samplers"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!8 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
