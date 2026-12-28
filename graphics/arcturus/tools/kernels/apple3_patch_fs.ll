; SPDX-License-Identifier: MIT
; Independent fragment bindings at the same indices as the quad domain.
source_filename = "apple3_patch_fs"
target triple = "air64-apple-ios16.5.0"
declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)
define <4 x float> @patch_fs(<4 x float> %color, ptr addrspace(1) %value, ptr addrspace(1) %tex) {
  %v = load <4 x float>, ptr addrspace(1) %value, align 16
  %read = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %tex, <2 x i32> zeroinitializer, i32 0, i32 0)
  %pix = extractvalue { <4 x float>, i8 } %read, 0
  %x = fadd <4 x float> %v, %pix
  %y = fadd <4 x float> %x, %color
  ret <4 x float> %y
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @patch_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6, !7, !8}
!6 = !{i32 0, !"air.fragment_input", !"generated(5colorDv4_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!7 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"value"}
!8 = !{i32 2, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"tex"}
