; SPDX-License-Identifier: MIT
; A post-tessellation vertex with both system inputs. Position occupies
; slot zero, which aliases FRAG_RESULT_DEPTH if decoded as a fragment.
source_filename = "apple3_patch"
target triple = "air64-apple-ios16.5.0"
define <{<4 x float>, <4 x float>}> @patch_vs(<3 x float> %uv, i32 %patch) {
  %coord = shufflevector <3 x float> %uv, <3 x float> poison, <4 x i32> <i32 0, i32 1, i32 2, i32 3>
  %pos = insertelement <4 x float> %coord, float 1.0, i32 3
  %id = uitofp i32 %patch to float
  %color = insertelement <4 x float> %pos, float %id, i32 2
  %r0 = insertvalue <{<4 x float>, <4 x float>}> undef, <4 x float> %pos, 0
  %r1 = insertvalue <{<4 x float>, <4 x float>}> %r0, <4 x float> %color, 1
  ret <{<4 x float>, <4 x float>}> %r1
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.vertex = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @patch_vs, !3, !6, !9}
!3 = !{!4, !5}
!4 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!5 = !{!"air.vertex_output", !"generated(5colorDv4_f)", !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!6 = !{!7, !8}
!7 = !{i32 0, !"air.position_in_patch", !"air.arg_type_name", !"float3", !"air.arg_name", !"p"}
!8 = !{i32 1, !"air.patch_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!9 = !{!"air.patch", !"triangle", !"air.patch_control_point", i32 3}
