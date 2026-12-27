; SPDX-License-Identifier: MIT
; Green is value / 16. Alpha distinguishes an omitted value from an explicit zero.
source_filename = "linked_fc_green"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@value.MTL_FC_INIT_0_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4

declare i1 @air.is_function_constant_defined(ptr addrspace(2) nocapture) local_unnamed_addr

define <4 x float> @custom_fn(<4 x float> %colour) local_unnamed_addr {
  %v = load i32, ptr addrspace(2) @value.MTL_FC_INIT_0_i, align 4
  %f = uitofp i32 %v to float
  %channel = fmul float %f, 6.250000e-02
  %defined = tail call i1 @air.is_function_constant_defined(ptr addrspace(2) @value.MTL_FC_INIT_0_i)
  %alpha = select i1 %defined, float 1.000000e+00, float 2.500000e-01
  %green = insertelement <4 x float> %colour, float %channel, i32 1
  %out = insertelement <4 x float> %green, float %alpha, i32 3
  ret <4 x float> %out
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.visible = !{!2}
!air.function_constants = !{!6}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!6 = !{ptr addrspace(2) @value.MTL_FC_INIT_0_i, !"int", !"value", i32 0, i1 false}
!2 = !{ptr @custom_fn, !3, !5}
!3 = !{!4}
!4 = !{!"air.visible_output", !"air.arg_type_name", !"float4"}
!5 = !{!7}
!7 = !{i32 0, !"air.visible_input", !"air.arg_type_name", !"float4", !"air.arg_name", !"colour"}
