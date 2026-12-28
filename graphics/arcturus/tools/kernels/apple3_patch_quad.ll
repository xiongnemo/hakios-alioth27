; SPDX-License-Identifier: MIT
; An original four-control-point domain fixture. Read the *second*
; attribute so a missing HS map, or byte rather than dword offset, matters.
source_filename = "apple3_patch_quad"
target triple = "air64-apple-ios16.5.0"
declare { <4 x float>, <4 x float> } @quad.MTL_CONTROL_POINT_FN(i32, ptr)
define <{<4 x float>, <4 x float>}> @quad_vs(<2 x float> %uv, i32 %patch, ptr %control) {
  %c = call { <4 x float>, <4 x float> } @quad.MTL_CONTROL_POINT_FN(i32 2, ptr %control)
  %v = extractvalue { <4 x float>, <4 x float> } %c, 1
  %xy = shufflevector <2 x float> %uv, <2 x float> <float 0.0, float 1.0>, <4 x i32> <i32 0, i32 1, i32 2, i32 3>
  %id = uitofp i32 %patch to float
  %color = insertelement <4 x float> %v, float %id, i32 2
  %r = insertvalue <{<4 x float>, <4 x float>}> undef, <4 x float> %xy, 0
  %s = insertvalue <{<4 x float>, <4 x float>}> %r, <4 x float> %color, 1
  ret <{<4 x float>, <4 x float>}> %s
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.vertex = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @quad_vs, !3, !6, !9}
!3 = !{!4, !5}
!4 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!5 = !{!"air.vertex_output", !"generated(5colorDv4_f)", !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!6 = !{!7, !8, !10}
!7 = !{i32 0, !"air.position_in_patch", !"air.arg_type_name", !"float2", !"air.arg_name", !"p"}
!8 = !{i32 1, !"air.patch_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!9 = !{!"air.patch", !"quad", !"air.patch_control_point", i32 4}
!10 = !{i32 2, !"air.patch_control_point_input", !11, !12, !13}
!11 = !{!"air.patch_control_point_function", ptr @quad.MTL_CONTROL_POINT_FN}
!12 = !{!"air.location_index", i32 0, !"air.arg_name", !"position"}
!13 = !{!"air.location_index", i32 1, !"air.arg_name", !"tint"}
