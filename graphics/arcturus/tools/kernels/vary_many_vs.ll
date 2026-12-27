; SPDX-License-Identifier: MIT
; Two vectors and 35 scalar fields. Every lane exports a distinct value.
source_filename = "vary_many_vs"
target triple = "air64-apple-ios16.5.0"

%fields = type <{ <4 x float>, <4 x float>, <4 x float>,
    float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float, float }>

define %fields @vary_many_vs() {
  ret %fields <{ <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>,
                <4 x float> <float 1.0, float 0.0, float 0.0, float 1.0>,
                <4 x float> <float 2.0, float 0.0, float 0.0, float 1.0>,
                float 3.0, float 4.0, float 5.0, float 6.0, float 7.0, float 8.0,
                float 9.0, float 10.0, float 11.0, float 12.0, float 13.0, float 14.0,
                float 15.0, float 16.0, float 17.0, float 18.0, float 19.0, float 20.0,
                float 21.0, float 22.0, float 23.0, float 24.0, float 25.0, float 26.0,
                float 27.0, float 28.0, float 29.0, float 30.0, float 31.0, float 32.0,
                float 33.0, float 34.0, float 35.0, float 36.0, float 37.0 }>
}

!air.vertex = !{!0}
!0 = !{ptr @vary_many_vs, !1, !2}
!1 = !{!3, !4, !5, !6, !7, !8, !9, !10, !11, !12, !13, !14, !15, !16, !17, !18, !19, !20, !21, !22, !23, !24, !25, !26, !27, !28, !29, !30, !31, !32, !33, !34, !35, !36, !37, !38, !39, !40}
!2 = !{}
!3 = !{!"air.position", !"air.arg_type_name", !"float4"}
!4 = !{!"air.vertex_output", !"user(TEXCOORD0)", !"air.arg_type_name", !"float4"}
!5 = !{!"air.vertex_output", !"user(TEXCOORD1)", !"air.arg_type_name", !"float4"}
!6 = !{!"air.vertex_output", !"user(s00)", !"air.arg_type_name", !"float"}
!7 = !{!"air.vertex_output", !"user(s01)", !"air.arg_type_name", !"float"}
!8 = !{!"air.vertex_output", !"user(s02)", !"air.arg_type_name", !"float"}
!9 = !{!"air.vertex_output", !"user(s03)", !"air.arg_type_name", !"float"}
!10 = !{!"air.vertex_output", !"user(s04)", !"air.arg_type_name", !"float"}
!11 = !{!"air.vertex_output", !"user(s05)", !"air.arg_type_name", !"float"}
!12 = !{!"air.vertex_output", !"user(s06)", !"air.arg_type_name", !"float"}
!13 = !{!"air.vertex_output", !"user(s07)", !"air.arg_type_name", !"float"}
!14 = !{!"air.vertex_output", !"user(s08)", !"air.arg_type_name", !"float"}
!15 = !{!"air.vertex_output", !"user(s09)", !"air.arg_type_name", !"float"}
!16 = !{!"air.vertex_output", !"user(s10)", !"air.arg_type_name", !"float"}
!17 = !{!"air.vertex_output", !"user(s11)", !"air.arg_type_name", !"float"}
!18 = !{!"air.vertex_output", !"user(s12)", !"air.arg_type_name", !"float"}
!19 = !{!"air.vertex_output", !"user(s13)", !"air.arg_type_name", !"float"}
!20 = !{!"air.vertex_output", !"user(s14)", !"air.arg_type_name", !"float"}
!21 = !{!"air.vertex_output", !"user(s15)", !"air.arg_type_name", !"float"}
!22 = !{!"air.vertex_output", !"user(s16)", !"air.arg_type_name", !"float"}
!23 = !{!"air.vertex_output", !"user(s17)", !"air.arg_type_name", !"float"}
!24 = !{!"air.vertex_output", !"user(s18)", !"air.arg_type_name", !"float"}
!25 = !{!"air.vertex_output", !"user(s19)", !"air.arg_type_name", !"float"}
!26 = !{!"air.vertex_output", !"user(s20)", !"air.arg_type_name", !"float"}
!27 = !{!"air.vertex_output", !"user(s21)", !"air.arg_type_name", !"float"}
!28 = !{!"air.vertex_output", !"user(s22)", !"air.arg_type_name", !"float"}
!29 = !{!"air.vertex_output", !"user(s23)", !"air.arg_type_name", !"float"}
!30 = !{!"air.vertex_output", !"user(s24)", !"air.arg_type_name", !"float"}
!31 = !{!"air.vertex_output", !"user(s25)", !"air.arg_type_name", !"float"}
!32 = !{!"air.vertex_output", !"user(s26)", !"air.arg_type_name", !"float"}
!33 = !{!"air.vertex_output", !"user(s27)", !"air.arg_type_name", !"float"}
!34 = !{!"air.vertex_output", !"user(s28)", !"air.arg_type_name", !"float"}
!35 = !{!"air.vertex_output", !"user(s29)", !"air.arg_type_name", !"float"}
!36 = !{!"air.vertex_output", !"user(s30)", !"air.arg_type_name", !"float"}
!37 = !{!"air.vertex_output", !"user(s31)", !"air.arg_type_name", !"float"}
!38 = !{!"air.vertex_output", !"user(s32)", !"air.arg_type_name", !"float"}
!39 = !{!"air.vertex_output", !"user(s33)", !"air.arg_type_name", !"float"}
!40 = !{!"air.vertex_output", !"user(s34)", !"air.arg_type_name", !"float"}
