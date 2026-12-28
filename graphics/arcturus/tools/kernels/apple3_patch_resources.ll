; SPDX-License-Identifier: MIT
; Handwritten quad domain. Read a pushed uniform, a dynamically indexed
; constant buffer, one device buffer and an explicitly sampled texture.
source_filename = "apple3_patch_resources"
target triple = "air64-apple-ios16.5.0"
declare { <4 x float>, <4 x float> } @quad.MTL_CONTROL_POINT_FN(i32, ptr)
declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
define <{<4 x float>, <4 x float>}> @quad_resources(<2 x float> %uv, i32 %patch, ptr %control, ptr addrspace(2) %bias, ptr addrspace(1) %value, ptr addrspace(2) %palette, ptr addrspace(1) %tex, ptr addrspace(2) %sampler) {
  %c = call { <4 x float>, <4 x float> } @quad.MTL_CONTROL_POINT_FN(i32 2, ptr %control)
  %a = extractvalue { <4 x float>, <4 x float> } %c, 0
  %b = extractvalue { <4 x float>, <4 x float> } %c, 1
  %xy = shufflevector <2 x float> %uv, <2 x float> <float 0.0, float 1.0>, <4 x i32> <i32 0, i32 1, i32 2, i32 3>
  %pos = fadd <4 x float> %xy, %a
  %sample = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %tex, ptr addrspace(2) %sampler, <2 x float> %uv, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %pix = extractvalue { <4 x float>, i8 } %sample, 0
  %i = zext i32 %patch to i64
  %ptr = getelementptr inbounds <4 x float>, ptr addrspace(2) %palette, i64 %i
  %t = load <4 x float>, ptr addrspace(2) %ptr, align 16
  %v = load <4 x float>, ptr addrspace(1) %value, align 16
  %u = load <4 x float>, ptr addrspace(2) %bias, align 16
  %x = fadd <4 x float> %t, %v
  %y = fadd <4 x float> %u, %b
  %z = fadd <4 x float> %x, %y
  %color = fadd <4 x float> %pix, %z
  %r = insertvalue <{<4 x float>, <4 x float>}> undef, <4 x float> %pos, 0
  %s = insertvalue <{<4 x float>, <4 x float>}> %r, <4 x float> %color, 1
  ret <{<4 x float>, <4 x float>}> %s
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.vertex = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @quad_resources, !3, !6, !9}
!3 = !{!4, !5}
!4 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!5 = !{!"air.vertex_output", !"generated(5colorDv4_f)", !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!6 = !{!7, !8, !10, !14, !15, !16, !17, !18}
!7 = !{i32 0, !"air.position_in_patch", !"air.arg_type_name", !"float2", !"air.arg_name", !"p"}
!8 = !{i32 1, !"air.patch_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!9 = !{!"air.patch", !"quad", !"air.patch_control_point", i32 4}
!10 = !{i32 2, !"air.patch_control_point_input", !11, !12, !13}
!11 = !{!"air.patch_control_point_function", ptr @quad.MTL_CONTROL_POINT_FN}
!12 = !{!"air.location_index", i32 0, !"air.arg_name", !"position"}
!13 = !{!"air.location_index", i32 1, !"air.arg_name", !"tint"}
!14 = !{i32 3, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"bias"}
!15 = !{i32 4, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"value"}
!16 = !{i32 5, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"palette"}
!17 = !{i32 6, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"tex"}
!18 = !{i32 7, !"air.sampler", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"sampler"}
