; SPDX-License-Identifier: MIT
; A vertex position and its clip-space coordinates as a packed clip-distance array.
source_filename = "tri_clip2_vs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

%out = type <{ <4 x float>, [2 x float] }>
define %out @tri_clip2_vs(<4 x float> %p) {
  %d0 = extractelement <4 x float> %p, i32 0
  %a0 = insertvalue [2 x float] undef, float %d0, 0
  %d1 = extractelement <4 x float> %p, i32 1
  %a1 = insertvalue [2 x float] %a0, float %d1, 1
  %pos = insertvalue %out undef, <4 x float> %p, 0
  %r = insertvalue %out %pos, [2 x float] %a1, 1
  ret %out %r
}

!air.vertex = !{!0}
!0 = !{ptr @tri_clip2_vs, !1, !4}
!1 = !{!2, !3}
!2 = !{!"air.position", !"air.arg_type_name", !"float4"}
!3 = !{!"air.clip_distance", !"air.clip_distance_array_size", i32 2, !"air.arg_type_name", !"float", !"air.arg_name", !"clip"}
!4 = !{!5}
!5 = !{i32 0, !"air.vertex_input", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"p"}
