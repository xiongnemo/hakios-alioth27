; Two independently addressable 192-byte arrays in a fragment, hand-written AIR, MIT.
; GEPs only. Each array fits in registers even though their scratch frame would not.
source_filename = "tri_local_arrays_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

define <4 x float> @tri_local_arrays_fs(<4 x float> %pos) {
entry:
  %a = alloca [12 x <4 x float>], align 16
  %b = alloca [12 x <4 x float>], align 16
  br label %fill

fill:
  %i = phi i32 [ 0, %entry ], [ %next, %fill ]
  %v = uitofp i32 %i to float
  %x = insertelement <4 x float> %pos, float %v, i32 0
  %y = insertelement <4 x float> %pos, float %v, i32 1
  %d0 = getelementptr inbounds [12 x <4 x float>], ptr %a, i32 0, i32 %i
  %d1 = getelementptr inbounds [12 x <4 x float>], ptr %b, i32 0, i32 %i
  store <4 x float> %x, ptr %d0, align 16
  store <4 x float> %y, ptr %d1, align 16
  %next = add i32 %i, 1
  %more = icmp ult i32 %next, 12
  br i1 %more, label %fill, label %read

read:
  %px = extractelement <4 x float> %pos, i32 0
  %u = fptoui float %px to i32
  %j = urem i32 %u, 12
  %k = sub i32 11, %j
  %s0 = getelementptr inbounds [12 x <4 x float>], ptr %a, i32 0, i32 %j
  %s1 = getelementptr inbounds [12 x <4 x float>], ptr %b, i32 0, i32 %k
  %p = load <4 x float>, ptr %s0, align 16
  %q = load <4 x float>, ptr %s1, align 16
  %out = fadd <4 x float> %p, %q
  ret <4 x float> %out
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_local_arrays_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
