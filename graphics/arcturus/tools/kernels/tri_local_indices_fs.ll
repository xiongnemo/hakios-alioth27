; Handwritten AIR, MIT. Two word arrays larger together than the
; small scratch path. Function constants supply the index expressions.
source_filename = "tri_local_indices_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@offset.MTL_FC_INIT_0_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@mask.MTL_FC_INIT_1_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@bits.MTL_FC_INIT_2_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@reference.MTL_FC_INIT_3_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4

define <4 x float> @tri_local_indices_fs(<4 x float> %pos) {
entry:
  %a = alloca [36 x float], align 4
  %b = alloca [36 x float], align 4
  br label %fill

fill:
  %i = phi i32 [ 0, %entry ], [ %next, %fill ]
  %v = uitofp i32 %i to float
  %w = fneg float %v
  %a0 = getelementptr inbounds [36 x float], ptr %a, i32 0, i32 %i
  %b0 = getelementptr inbounds [36 x float], ptr %b, i32 0, i32 %i
  store float %v, ptr %a0, align 4
  store float %w, ptr %b0, align 4
  %next = add i32 %i, 1
  %more = icmp ult i32 %next, 36
  br i1 %more, label %fill, label %read

read:
  %offset = load i32, ptr addrspace(2) @offset.MTL_FC_INIT_0_i, align 4
  %mask = load i32, ptr addrspace(2) @mask.MTL_FC_INIT_1_i, align 4
  %bits = load i32, ptr addrspace(2) @bits.MTL_FC_INIT_2_i, align 4
  %reference = load i32, ptr addrspace(2) @reference.MTL_FC_INIT_3_i, align 4
  %px = extractelement <4 x float> %pos, i32 0
  %py = extractelement <4 x float> %pos, i32 1
  %x = fptoui float %px to i32
  %y = fptoui float %py to i32
  %sum = add i32 %x, %offset
  %row = and i32 %mask, %sum
  %key = and i32 %bits, %y
  %scaled = mul i32 6, %key
  %nonzero = icmp ne i32 %key, 0
  %chosen = select i1 %nonzero, i32 6, i32 0
  %use_ref = icmp ne i32 %reference, 0
  %step = select i1 %use_ref, i32 %chosen, i32 %scaled
  %p = getelementptr inbounds [36 x float], ptr %a, i32 0, i32 %row
  %q = getelementptr inbounds [36 x float], ptr %b, i32 0, i32 %step
  %s = load float, ptr %p, align 4
  %t = load float, ptr %q, align 4
  %r = insertelement <4 x float> %pos, float %s, i32 0
  %out = insertelement <4 x float> %r, float %t, i32 1
  ret <4 x float> %out
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.function_constants = !{!7, !8, !9, !10}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_local_indices_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!7 = !{ptr addrspace(2) @offset.MTL_FC_INIT_0_i, !"int", !"offset", i32 0, i1 true}
!8 = !{ptr addrspace(2) @mask.MTL_FC_INIT_1_i, !"int", !"mask", i32 1, i1 true}
!9 = !{ptr addrspace(2) @bits.MTL_FC_INIT_2_i, !"int", !"bits", i32 2, i1 true}
!10 = !{ptr addrspace(2) @reference.MTL_FC_INIT_3_i, !"int", !"reference", i32 3, i1 true}
