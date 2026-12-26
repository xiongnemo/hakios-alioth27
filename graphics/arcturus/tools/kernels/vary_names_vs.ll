; Hand-written AIR, MIT. Member names deliberately differ between stages.
source_filename = "vary_names_vs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

define <{<4 x float>, <4 x float>, <4 x float>, <4 x float>}> @vary_names_vs(i32 %id) {
  %a = uitofp i32 %id to float
  %b = fadd float %a, 1.0
  %c = fadd float %a, 2.0
  %p = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %a, i32 0
  %x = insertelement <4 x float> zeroinitializer, float %a, i32 0
  %y = insertelement <4 x float> zeroinitializer, float %b, i32 0
  %z = insertelement <4 x float> zeroinitializer, float %c, i32 0
  %r0 = insertvalue <{<4 x float>, <4 x float>, <4 x float>, <4 x float>}> undef, <4 x float> %p, 0
  %r1 = insertvalue <{<4 x float>, <4 x float>, <4 x float>, <4 x float>}> %r0, <4 x float> %x, 1
  %r2 = insertvalue <{<4 x float>, <4 x float>, <4 x float>, <4 x float>}> %r1, <4 x float> %y, 2
  %r3 = insertvalue <{<4 x float>, <4 x float>, <4 x float>, <4 x float>}> %r2, <4 x float> %z, 3
  ret <{<4 x float>, <4 x float>, <4 x float>, <4 x float>}> %r3
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.vertex = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @vary_names_vs, !3, !8}
!3 = !{!4, !5, !6, !7}
!4 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!5 = !{!"air.vertex_output", !"user(TEXCOORD0)", !"air.arg_type_name", !"float4", !"air.arg_name", !"outA"}
!6 = !{!"air.vertex_output", !"user(TEXCOORD5)", !"air.arg_type_name", !"float4", !"air.arg_name", !"outB"}
!7 = !{!"air.vertex_output", !"user(TEXCOORD1)", !"air.arg_type_name", !"float4", !"air.arg_name", !"outC"}
!8 = !{!9}
!9 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
