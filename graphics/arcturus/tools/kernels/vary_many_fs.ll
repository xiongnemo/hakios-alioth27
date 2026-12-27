; SPDX-License-Identifier: MIT
; The scalar fields in reverse, with two absent, three interpolation modes and only eight actually used.
source_filename = "vary_many_fs"
target triple = "air64-apple-ios16.5.0"

define <4 x float> @vary_many_fs(
    float %s34, float %s33, float %s32, float %s31, float %s30, float %s29, float %s28, float %s27,
    float %s26, float %s25, float %s24, float %s23, float %s22, float %s21, float %s20, float %s19,
    float %s18, float %s17, float %s16, float %s15, float %s14, float %s13, float %s12, float %s10,
    float %s09, float %s08, float %s07, float %s06, float %s05, float %s04, float %s03, float %s02,
    float %s00) {
  %sum = fadd float %s34, %s00
  %a = fsub float %s02, %s12
  %b = fsub float %s03, %s04
  %c = fadd float %s10, %s32
  %x = insertelement <4 x float> undef, float %sum, i32 0
  %y = insertelement <4 x float> %x, float %a, i32 1
  %z = insertelement <4 x float> %y, float %b, i32 2
  %w = insertelement <4 x float> %z, float %c, i32 3
  ret <4 x float> %w
}

!air.fragment = !{!0}
!0 = !{ptr @vary_many_fs, !1, !2}
!1 = !{!3}
!2 = !{!4, !5, !6, !7, !8, !9, !10, !11, !12, !13, !14, !15, !16, !17, !18, !19, !20, !21, !22, !23, !24, !25, !26, !27, !28, !29, !30, !31, !32, !33, !34, !35, !36}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!4 = !{i32 0, !"air.fragment_input", !"user(s34)", !"air.flat", !"air.arg_type_name", !"float"}
!5 = !{i32 1, !"air.fragment_input", !"user(s33)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!6 = !{i32 2, !"air.fragment_input", !"user(s32)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!7 = !{i32 3, !"air.fragment_input", !"user(s31)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!8 = !{i32 4, !"air.fragment_input", !"user(s30)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!9 = !{i32 5, !"air.fragment_input", !"user(s29)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!10 = !{i32 6, !"air.fragment_input", !"user(s28)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!11 = !{i32 7, !"air.fragment_input", !"user(s27)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!12 = !{i32 8, !"air.fragment_input", !"user(s26)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!13 = !{i32 9, !"air.fragment_input", !"user(s25)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!14 = !{i32 10, !"air.fragment_input", !"user(s24)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!15 = !{i32 11, !"air.fragment_input", !"user(s23)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!16 = !{i32 12, !"air.fragment_input", !"user(s22)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!17 = !{i32 13, !"air.fragment_input", !"user(s21)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!18 = !{i32 14, !"air.fragment_input", !"user(s20)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!19 = !{i32 15, !"air.fragment_input", !"user(s19)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!20 = !{i32 16, !"air.fragment_input", !"user(s18)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!21 = !{i32 17, !"air.fragment_input", !"user(s17)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!22 = !{i32 18, !"air.fragment_input", !"user(s16)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!23 = !{i32 19, !"air.fragment_input", !"user(s15)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!24 = !{i32 20, !"air.fragment_input", !"user(s14)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!25 = !{i32 21, !"air.fragment_input", !"user(s13)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!26 = !{i32 22, !"air.fragment_input", !"user(s12)", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float"}
!27 = !{i32 23, !"air.fragment_input", !"user(s10)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!28 = !{i32 24, !"air.fragment_input", !"user(s09)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!29 = !{i32 25, !"air.fragment_input", !"user(s08)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!30 = !{i32 26, !"air.fragment_input", !"user(s07)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!31 = !{i32 27, !"air.fragment_input", !"user(s06)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!32 = !{i32 28, !"air.fragment_input", !"user(s05)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!33 = !{i32 29, !"air.fragment_input", !"user(s04)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!34 = !{i32 30, !"air.fragment_input", !"user(s03)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float"}
!35 = !{i32 31, !"air.fragment_input", !"user(s02)", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float"}
!36 = !{i32 32, !"air.fragment_input", !"user(s00)", !"air.flat", !"air.arg_type_name", !"float"}
