; SPDX-License-Identifier: MIT
; Each module owns index 0. Red comes from this one, green and blue from the two visible functions.
source_filename = "linked_fc_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@value.MTL_FC_INIT_0_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4

define <4 x float> @linked_fc_fs() local_unnamed_addr {
  %v = load i32, ptr addrspace(2) @value.MTL_FC_INIT_0_i, align 4
  %f = uitofp i32 %v to float
  %channel = fmul float %f, 6.250000e-02
  %red = insertelement <4 x float> zeroinitializer, float %channel, i32 0
  %rg = tail call <4 x float> @custom_fn.MTL_VISIBLE_FN_REF(<4 x float> %red)
  %rgba = tail call <4 x float> @other_fn.MTL_VISIBLE_FN_REF(<4 x float> %rg)
  ret <4 x float> %rgba
}

declare <4 x float> @custom_fn.MTL_VISIBLE_FN_REF(<4 x float>) local_unnamed_addr section "air.externally_defined"
declare <4 x float> @other_fn.MTL_VISIBLE_FN_REF(<4 x float>) local_unnamed_addr section "air.externally_defined"

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.function_constants = !{!6}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!6 = !{ptr addrspace(2) @value.MTL_FC_INIT_0_i, !"int", !"value", i32 0, i1 false}
!2 = !{ptr @linked_fc_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{}
!air.visible_function_references = !{!7, !8}
!7 = !{!"air.visible_function_reference", ptr @custom_fn.MTL_VISIBLE_FN_REF, !"custom_fn"}
!8 = !{!"air.visible_function_reference", ptr @other_fn.MTL_VISIBLE_FN_REF, !"other_fn"}
