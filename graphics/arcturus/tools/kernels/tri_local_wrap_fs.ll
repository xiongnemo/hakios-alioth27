; Handwritten AIR, MIT. Exercise index wraps inside a counted loop.
source_filename = "tri_local_wrap_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@step.MTL_FC_INIT_0_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@seed.MTL_FC_INIT_1_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@threshold.MTL_FC_INIT_2_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@bias.MTL_FC_INIT_3_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4

define <4 x float> @tri_local_wrap_fs(<4 x float> %pos) {
entry:
  %a = alloca [36 x float], align 4
  %b = alloca [36 x float], align 4
  %step = load i32, ptr addrspace(2) @step.MTL_FC_INIT_0_i, align 4
  %seed = load i32, ptr addrspace(2) @seed.MTL_FC_INIT_1_i, align 4
  %threshold = load i32, ptr addrspace(2) @threshold.MTL_FC_INIT_2_i, align 4
  %bias = load i32, ptr addrspace(2) @bias.MTL_FC_INIT_3_i, align 4
  %px = extractelement <4 x float> %pos, i32 0
  %py = extractelement <4 x float> %pos, i32 1
  %x = fptoui float %px to i32
  %y = fptoui float %py to i32
  %start = urem i32 %x, %seed
  %count = and i32 %y, 31
  br label %loop

loop:
  %idx = phi i32 [ %start, %entry ], [ %next, %loop ]
  %i = phi i32 [ %count, %entry ], [ %left, %loop ]
  %odd = trunc i32 %i to i1
  %stride = select i1 %odd, i32 %step, i32 3
  %delta = add i32 %stride, 2
  %sum = add i32 %idx, %delta
  %ge = icmp uge i32 %sum, 9
  %sub = add i32 %sum, -9
  %one = select i1 %ge, i32 %sub, i32 %sum
  %gt = icmp ugt i32 %one, %threshold
  %sub2 = add i32 %one, %bias
  %next = select i1 %gt, i32 %sub2, i32 %one
  %left = add i32 %i, -1
  %again = icmp ne i32 %i, 0
  br i1 %again, label %loop, label %finish

finish:
  %v = uitofp i32 %next to float
  %w = uitofp i32 %one to float
  %a0 = getelementptr inbounds [36 x float], ptr %a, i32 0, i32 0
  %b0 = getelementptr inbounds [36 x float], ptr %b, i32 0, i32 0
  store float %v, ptr %a0, align 4
  store float %w, ptr %b0, align 4
  %s = load float, ptr %a0, align 4
  %t = load float, ptr %b0, align 4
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
!2 = !{ptr @tri_local_wrap_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!7 = !{ptr addrspace(2) @step.MTL_FC_INIT_0_i, !"int", !"step", i32 0, i1 true}
!8 = !{ptr addrspace(2) @seed.MTL_FC_INIT_1_i, !"int", !"seed", i32 1, i1 true}
!9 = !{ptr addrspace(2) @threshold.MTL_FC_INIT_2_i, !"int", !"threshold", i32 2, i1 true}
!10 = !{ptr addrspace(2) @bias.MTL_FC_INIT_3_i, !"int", !"bias", i32 3, i1 true}
