; SPDX-License-Identifier: MIT
; A 32-point quad domain. The two control point members are declared in
; reverse attribute order. A third attribute steps by patch, not point.
source_filename = "apple3_patch_layout"
target triple = "air64-apple-ios16.5.0"
declare { <3 x float>, <2 x float> } @wide.MTL_CONTROL_POINT_FN(i32, ptr)
define <{<4 x float>, <4 x float>}> @wide_vs(<2 x float> %uv, ptr %control, <2 x float> %bias) {
  %c = call { <3 x float>, <2 x float> } @wide.MTL_CONTROL_POINT_FN(i32 31, ptr %control)
  %tint = extractvalue { <3 x float>, <2 x float> } %c, 0
  %lo = extractvalue { <3 x float>, <2 x float> } %c, 1
  %xy = fadd <2 x float> %uv, %lo
  %p = fadd <2 x float> %xy, %bias
  %pos = shufflevector <2 x float> %p, <2 x float> <float 0.0, float 1.0>, <4 x i32> <i32 0, i32 1, i32 2, i32 3>
  %color = shufflevector <3 x float> %tint, <3 x float> <float 1.0, float 0.0, float 0.0>, <4 x i32> <i32 0, i32 1, i32 2, i32 3>
  %r = insertvalue <{<4 x float>, <4 x float>}> undef, <4 x float> %pos, 0
  %s = insertvalue <{<4 x float>, <4 x float>}> %r, <4 x float> %color, 1
  ret <{<4 x float>, <4 x float>}> %s
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.vertex = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @wide_vs, !3, !6, !9}
!3 = !{!4, !5}
!4 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!5 = !{!"air.vertex_output", !"generated(5colorDv4_f)", !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!6 = !{!7, !10, !8}
!7 = !{i32 0, !"air.position_in_patch", !"air.arg_type_name", !"float2", !"air.arg_name", !"p"}
!8 = !{i32 2, !"air.vertex_input", !"air.location_index", i32 7, i32 1, !"air.arg_type_name", !"float2", !"air.arg_name", !"bias"}
!9 = !{!"air.patch", !"quad", !"air.patch_control_point", i32 32}
!10 = !{i32 1, !"air.patch_control_point_input", !11, !12, !13}
!11 = !{!"air.patch_control_point_function", ptr @wide.MTL_CONTROL_POINT_FN}
!12 = !{!"air.location_index", i32 29, !"air.arg_name", !"tint"}
!13 = !{!"air.location_index", i32 2, !"air.arg_name", !"origin"}
