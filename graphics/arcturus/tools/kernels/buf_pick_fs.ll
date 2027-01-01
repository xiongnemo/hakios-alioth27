; SPDX-License-Identifier: MIT
; One float of a read-only device buffer at a place that depends on the pixel: read through the texture cache. Blended into an
; extended-range target the same stage also fetches that target, which needs a texture slot of its own.
source_filename = "buf_pick_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

define <4 x float> @buf_pick_fs(ptr addrspace(1) %c, <4 x float> %pos) {
  %fx = extractelement <4 x float> %pos, i32 0
  %ix = fptosi float %fx to i32
  %i = zext i32 %ix to i64
  %p = getelementptr inbounds float, ptr addrspace(1) %c, i64 %i
  %v = load float, ptr addrspace(1) %p, align 4
  %r = insertelement <4 x float> <float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float 5.000000e-01>, float %v, i32 0
  ret <4 x float> %r
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @buf_pick_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6, !7}
!6 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"c"}
!7 = !{i32 1, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
