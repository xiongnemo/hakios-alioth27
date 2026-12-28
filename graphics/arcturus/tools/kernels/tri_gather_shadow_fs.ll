; Hand-written AIR fixture, MIT. Gather the four depth comparisons
; for each depth texture shape. Array index precedes reference. 2D takes
; a texel offset, cube has none. All four lanes are live in the output.

source_filename = "tri_gather_shadow_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

declare { <4 x float>, i8 } @air.gather_compare_depth_2d.v4f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, float, i1, <2 x i32>, i32)
declare { <4 x float>, i8 } @air.gather_compare_depth_2d_array.v4f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, i32, float, i1, <2 x i32>, i32)
declare { <4 x float>, i8 } @air.gather_compare_depth_cube.v4f32(ptr addrspace(1), ptr addrspace(2), i32, <3 x float>, float, i32)
declare { <4 x float>, i8 } @air.gather_compare_depth_cube_array.v4f32(ptr addrspace(1), ptr addrspace(2), i32, <3 x float>, i32, float, i32)

define <4 x float> @tri_gather_shadow_fs(<4 x float> %pos, ptr addrspace(2) %ref, ptr addrspace(1) %t0, ptr addrspace(1) %t1, ptr addrspace(1) %t2, ptr addrspace(1) %t3, ptr addrspace(2) %s) local_unnamed_addr {
  %xy = shufflevector <4 x float> %pos, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %uv = fmul <2 x float> %xy, <float 1.562500e-02, float 1.562500e-02>
  %r = load float, ptr addrspace(2) %ref, align 4
  %d = shufflevector <2 x float> %uv, <2 x float> poison, <3 x i32> <i32 0, i32 1, i32 poison>
  %dir = insertelement <3 x float> %d, float 1.0, i32 2
  %g0 = tail call { <4 x float>, i8 } @air.gather_compare_depth_2d.v4f32(ptr addrspace(1) %t0, ptr addrspace(2) %s, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i32 0)
  %v0 = extractvalue { <4 x float>, i8 } %g0, 0
  %g1 = tail call { <4 x float>, i8 } @air.gather_compare_depth_2d_array.v4f32(ptr addrspace(1) %t1, ptr addrspace(2) %s, i32 1, <2 x float> %uv, i32 1, float %r, i1 true, <2 x i32> <i32 -1, i32 1>, i32 0)
  %v1 = extractvalue { <4 x float>, i8 } %g1, 0
  %g2 = tail call { <4 x float>, i8 } @air.gather_compare_depth_cube.v4f32(ptr addrspace(1) %t2, ptr addrspace(2) %s, i32 1, <3 x float> %dir, float %r, i32 0)
  %v2 = extractvalue { <4 x float>, i8 } %g2, 0
  %g3 = tail call { <4 x float>, i8 } @air.gather_compare_depth_cube_array.v4f32(ptr addrspace(1) %t3, ptr addrspace(2) %s, i32 1, <3 x float> %dir, i32 1, float %r, i32 0)
  %v3 = extractvalue { <4 x float>, i8 } %g3, 0
  %a = fadd <4 x float> %v0, %v1
  %b = fadd <4 x float> %v2, %v3
  %sum = fadd <4 x float> %a, %b
  ret <4 x float> %sum
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_gather_shadow_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6, !7, !8, !9, !10, !11, !12}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!7 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"ref"}
!8 = !{i32 2, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"depth2d<float, sample>", !"air.arg_name", !"t0"}
!9 = !{i32 3, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"depth2d_array<float, sample>", !"air.arg_name", !"t1"}
!10 = !{i32 4, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.sample", !"air.arg_type_name", !"depthcube<float, sample>", !"air.arg_name", !"t2"}
!11 = !{i32 5, !"air.texture", !"air.location_index", i32 3, i32 1, !"air.sample", !"air.arg_type_name", !"depthcube_array<float, sample>", !"air.arg_name", !"t3"}
!12 = !{i32 6, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s"}
