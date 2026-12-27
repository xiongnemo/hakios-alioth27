; SPDX-License-Identifier: MIT
; Handwritten mixed-precision fetch with colour arguments in 0,2,1 order and four live texture slots.
; All four external reads must stay live. Each output depends on its corresponding fetch.

source_filename = "arc_fetch_probe"
target triple = "air64-apple-ios16.5.0"
declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)
define { <4 x half>, <2 x float>, <4 x half> } @arc_fetch_probe(<4 x half> %a, <4 x half> %c, <2 x float> %b, ptr addrspace(1) %t0, ptr addrspace(1) %t1, ptr addrspace(1) %t2, ptr addrspace(1) %t3) {
  %r0 = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t0, <2 x i32> zeroinitializer, i32 0, i32 0)
  %v0 = extractvalue {<4 x float>, i8} %r0, 0
  %x0 = extractelement <4 x float> %v0, i32 0
  %w0 = insertelement <4 x float> undef, float %x0, i32 0
  %r1 = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t1, <2 x i32> zeroinitializer, i32 0, i32 0)
  %v1 = extractvalue {<4 x float>, i8} %r1, 0
  %x1 = extractelement <4 x float> %v1, i32 0
  %w1 = insertelement <4 x float> %w0, float %x1, i32 1
  %r2 = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t2, <2 x i32> zeroinitializer, i32 0, i32 0)
  %v2 = extractvalue {<4 x float>, i8} %r2, 0
  %x2 = extractelement <4 x float> %v2, i32 0
  %w2 = insertelement <4 x float> %w1, float %x2, i32 2
  %r3 = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t3, <2 x i32> zeroinitializer, i32 0, i32 0)
  %v3 = extractvalue {<4 x float>, i8} %r3, 0
  %x3 = extractelement <4 x float> %v3, i32 0
  %w3 = insertelement <4 x float> %w2, float %x3, i32 3
  %ab = fpext <4 x half> %a to <4 x float>
  %cb = fpext <4 x half> %c to <4 x float>
  %mc = fadd <4 x float> %cb, %w3
  %ma = fadd <4 x float> %ab, %mc
  %ag = fptrunc <4 x float> %ma to <4 x half>
  %cg = fptrunc <4 x float> %mc to <4 x half>
  %bc = shufflevector <4 x float> %ma, <4 x float> undef, <2 x i32> <i32 0, i32 1>
  %bg = fadd <2 x float> %b, %bc
  %f0 = insertvalue { <4 x half>, <2 x float>, <4 x half> } undef, <4 x half> %ag, 0
  %f1 = insertvalue { <4 x half>, <2 x float>, <4 x half> } %f0, <2 x float> %bg, 1
  %f2 = insertvalue { <4 x half>, <2 x float>, <4 x half> } %f1, <4 x half> %cg, 2
  ret { <4 x half>, <2 x float>, <4 x half> } %f2
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0}
!2 = !{ptr @arc_fetch_probe, !3, !7}
!3 = !{!4, !5, !6}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"half4", !"air.arg_name", !"a"}
!5 = !{!"air.render_target", i32 1, i32 0, !"air.arg_type_name", !"float2", !"air.arg_name", !"b"}
!6 = !{!"air.render_target", i32 2, i32 0, !"air.arg_type_name", !"half4", !"air.arg_name", !"c"}
!7 = !{!8, !9, !10, !11, !12, !13, !14}
!8 = !{i32 0, !"air.render_target", i32 0, !"air.arg_type_name", !"half4", !"air.arg_name", !"a0"}
!9 = !{i32 1, !"air.render_target", i32 2, !"air.arg_type_name", !"half4", !"air.arg_name", !"c0"}
!10 = !{i32 2, !"air.render_target", i32 1, !"air.arg_type_name", !"float2", !"air.arg_name", !"b"}
!11 = !{i32 3, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"t0"}
!12 = !{i32 4, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"t1"}
!13 = !{i32 5, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"t2"}
!14 = !{i32 6, !"air.texture", !"air.location_index", i32 3, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"t3"}
