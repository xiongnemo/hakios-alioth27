; attributes_31_vs, the AIR side: a vertex function with every [[attribute(n)]] Metal has, 0 to 30. The position is
; attribute 0, the colour the sum of the other thirty, so none may be left out. Ours, MIT; written by hand as
; tri_attr_vs.ll is. Until 2027-01-01 the front end refused attribute 16 and above.

source_filename = "attributes_31_vs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

define <{ <4 x float>, <4 x float> }> @attributes_31_vs(<2 x float> %a0, <4 x float> %a1, <4 x float> %a2, <4 x float> %a3, <4 x float> %a4, <4 x float> %a5, <4 x float> %a6, <4 x float> %a7, <4 x float> %a8, <4 x float> %a9, <4 x float> %a10, <4 x float> %a11, <4 x float> %a12, <4 x float> %a13, <4 x float> %a14, <4 x float> %a15, <4 x float> %a16, <4 x float> %a17, <4 x float> %a18, <4 x float> %a19, <4 x float> %a20, <4 x float> %a21, <4 x float> %a22, <4 x float> %a23, <4 x float> %a24, <4 x float> %a25, <4 x float> %a26, <4 x float> %a27, <4 x float> %a28, <4 x float> %a29, <4 x float> %a30) local_unnamed_addr {
  %x = extractelement <2 x float> %a0, i32 0
  %y = extractelement <2 x float> %a0, i32 1
  %v0 = insertelement <4 x float> <float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00>, float %x, i32 0
  %v1 = insertelement <4 x float> %v0, float %y, i32 1
  %s2 = fadd <4 x float> %a1, %a2
  %s3 = fadd <4 x float> %s2, %a3
  %s4 = fadd <4 x float> %s3, %a4
  %s5 = fadd <4 x float> %s4, %a5
  %s6 = fadd <4 x float> %s5, %a6
  %s7 = fadd <4 x float> %s6, %a7
  %s8 = fadd <4 x float> %s7, %a8
  %s9 = fadd <4 x float> %s8, %a9
  %s10 = fadd <4 x float> %s9, %a10
  %s11 = fadd <4 x float> %s10, %a11
  %s12 = fadd <4 x float> %s11, %a12
  %s13 = fadd <4 x float> %s12, %a13
  %s14 = fadd <4 x float> %s13, %a14
  %s15 = fadd <4 x float> %s14, %a15
  %s16 = fadd <4 x float> %s15, %a16
  %s17 = fadd <4 x float> %s16, %a17
  %s18 = fadd <4 x float> %s17, %a18
  %s19 = fadd <4 x float> %s18, %a19
  %s20 = fadd <4 x float> %s19, %a20
  %s21 = fadd <4 x float> %s20, %a21
  %s22 = fadd <4 x float> %s21, %a22
  %s23 = fadd <4 x float> %s22, %a23
  %s24 = fadd <4 x float> %s23, %a24
  %s25 = fadd <4 x float> %s24, %a25
  %s26 = fadd <4 x float> %s25, %a26
  %s27 = fadd <4 x float> %s26, %a27
  %s28 = fadd <4 x float> %s27, %a28
  %s29 = fadd <4 x float> %s28, %a29
  %s30 = fadd <4 x float> %s29, %a30
  %r0 = insertvalue <{ <4 x float>, <4 x float> }> undef, <4 x float> %v1, 0
  %r1 = insertvalue <{ <4 x float>, <4 x float> }> %r0, <4 x float> %s30, 1
  ret <{ <4 x float>, <4 x float> }> %r1
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.vertex = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @attributes_31_vs, !3, !6}
!3 = !{!4, !5}
!4 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!5 = !{!"air.vertex_output", !"generated(5colorDv4_f)", !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!6 = !{!7, !8, !9, !10, !11, !12, !13, !14, !15, !16, !17, !18, !19, !20, !21, !22, !23, !24, !25, !26, !27, !28, !29, !30, !31, !32, !33, !34, !35, !36, !37}
!7 = !{i32 0, !"air.vertex_input", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float2", !"air.arg_name", !"a0"}
!8 = !{i32 1, !"air.vertex_input", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a1"}
!9 = !{i32 2, !"air.vertex_input", !"air.location_index", i32 2, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a2"}
!10 = !{i32 3, !"air.vertex_input", !"air.location_index", i32 3, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a3"}
!11 = !{i32 4, !"air.vertex_input", !"air.location_index", i32 4, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a4"}
!12 = !{i32 5, !"air.vertex_input", !"air.location_index", i32 5, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a5"}
!13 = !{i32 6, !"air.vertex_input", !"air.location_index", i32 6, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a6"}
!14 = !{i32 7, !"air.vertex_input", !"air.location_index", i32 7, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a7"}
!15 = !{i32 8, !"air.vertex_input", !"air.location_index", i32 8, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a8"}
!16 = !{i32 9, !"air.vertex_input", !"air.location_index", i32 9, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a9"}
!17 = !{i32 10, !"air.vertex_input", !"air.location_index", i32 10, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a10"}
!18 = !{i32 11, !"air.vertex_input", !"air.location_index", i32 11, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a11"}
!19 = !{i32 12, !"air.vertex_input", !"air.location_index", i32 12, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a12"}
!20 = !{i32 13, !"air.vertex_input", !"air.location_index", i32 13, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a13"}
!21 = !{i32 14, !"air.vertex_input", !"air.location_index", i32 14, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a14"}
!22 = !{i32 15, !"air.vertex_input", !"air.location_index", i32 15, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a15"}
!23 = !{i32 16, !"air.vertex_input", !"air.location_index", i32 16, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a16"}
!24 = !{i32 17, !"air.vertex_input", !"air.location_index", i32 17, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a17"}
!25 = !{i32 18, !"air.vertex_input", !"air.location_index", i32 18, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a18"}
!26 = !{i32 19, !"air.vertex_input", !"air.location_index", i32 19, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a19"}
!27 = !{i32 20, !"air.vertex_input", !"air.location_index", i32 20, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a20"}
!28 = !{i32 21, !"air.vertex_input", !"air.location_index", i32 21, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a21"}
!29 = !{i32 22, !"air.vertex_input", !"air.location_index", i32 22, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a22"}
!30 = !{i32 23, !"air.vertex_input", !"air.location_index", i32 23, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a23"}
!31 = !{i32 24, !"air.vertex_input", !"air.location_index", i32 24, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a24"}
!32 = !{i32 25, !"air.vertex_input", !"air.location_index", i32 25, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a25"}
!33 = !{i32 26, !"air.vertex_input", !"air.location_index", i32 26, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a26"}
!34 = !{i32 27, !"air.vertex_input", !"air.location_index", i32 27, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a27"}
!35 = !{i32 28, !"air.vertex_input", !"air.location_index", i32 28, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a28"}
!36 = !{i32 29, !"air.vertex_input", !"air.location_index", i32 29, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a29"}
!37 = !{i32 30, !"air.vertex_input", !"air.location_index", i32 30, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a30"}
