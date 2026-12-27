; tri_ctarget_fs, a fragment function whose colour targets are numbered by a
; function constant: the LLVM IR a Metal compiler would emit for
;
;     constant int  fc_first  [[function_constant(0)]];
;     constant bool fc_second [[function_constant(1)]];
;     constant int second = fc_second ? fc_first + 1 : 99;
;     struct Out {
;       float4 a [[color(fc_first)]];
;       float4 b [[color(second), function_constant(fc_second)]];
;       float4 c [[color(5)]];
;     };
;     fragment Out tri_ctarget_fs(float4 dest [[color(fc_first)]],
;                                 float4 gone [[color(second), function_constant(fc_second)]])
;     {
;       return { dest * 0.5, fc_second ? gone : float4(0), float4(1) };
;     }
;
; PencilKit and RenderBox have such functions. Metal's own specialiser puts numbers
; there before a driver sees the module; read without it, every computed target was
; taken for 0, and such an input was refused.
;
; Hand-written, ours, MIT: nothing in it comes from Apple; only the SHAPE of the
; metadata and of the implicit expression variables is Apple's convention.

source_filename = "tri_ctarget_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios27.0.0"

@pred = internal addrspace(2) global i8 0, align 1
@first = internal addrspace(2) global i32 0, align 4
@second = internal addrspace(2) global i32 0, align 4
@fc_first.MTL_FC_INIT_0_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@fc_second.MTL_FC_INIT_1_b = internal addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @init, ptr null }]

declare i8 @air.normalize_function_constant_predicate.i8(i8) local_unnamed_addr

define internal void @init() section "air.static_init" {
  %f = load i32, ptr addrspace(2) @fc_first.MTL_FC_INIT_0_i, align 4
  store i32 %f, ptr addrspace(2) @first, align 4
  %s = load i8, ptr addrspace(2) @fc_second.MTL_FC_INIT_1_b, align 1
  %b = trunc i8 %s to i1
  %n = add i32 %f, 1
  %t = select i1 %b, i32 %n, i32 99
  store i32 %t, ptr addrspace(2) @second, align 4
  %p = tail call i8 @air.normalize_function_constant_predicate.i8(i8 %s)
  store i8 %p, ptr addrspace(2) @pred, align 1
  ret void
}

define <{ <4 x float>, <4 x float>, <4 x float> }> @tri_ctarget_fs(<4 x float> %dest, <4 x float> %gone) local_unnamed_addr {
  %s = load i8, ptr addrspace(2) @fc_second.MTL_FC_INIT_1_b, align 1
  %t = trunc i8 %s to i1
  %a = fmul <4 x float> %dest, <float 5.000000e-01, float 5.000000e-01, float 5.000000e-01, float 5.000000e-01>
  %b = select i1 %t, <4 x float> %gone, <4 x float> zeroinitializer
  %r0 = insertvalue <{ <4 x float>, <4 x float>, <4 x float> }> undef, <4 x float> %a, 0
  %r1 = insertvalue <{ <4 x float>, <4 x float>, <4 x float> }> %r0, <4 x float> %b, 1
  %r2 = insertvalue <{ <4 x float>, <4 x float>, <4 x float> }> %r1, <4 x float> <float 1.000000e+00, float 1.000000e+00, float 1.000000e+00, float 1.000000e+00>, 2
  ret <{ <4 x float>, <4 x float>, <4 x float> }> %r2
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.function_constants = !{!10, !11}

!0 = !{i32 2, i32 8, i32 0}
!1 = !{!"Metal", i32 3, i32 2, i32 0}
!2 = !{ptr @tri_ctarget_fs, !3, !7}
!3 = !{!4, !5, !6}
!4 = !{!"air.render_target", ptr addrspace(2) @first, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"a"}
!5 = !{!"air.function_constant", !12, !"air.render_target", ptr addrspace(2) @second, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"b"}
!6 = !{!"air.render_target", i32 5, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"c"}
!7 = !{!8, !9}
!8 = !{i32 0, !"air.render_target", ptr addrspace(2) @first, !"air.arg_type_name", !"float4", !"air.arg_name", !"dest"}
!9 = !{i32 1, !"air.function_constant", !12, !"air.render_target", ptr addrspace(2) @second, !"air.arg_type_name", !"float4", !"air.arg_name", !"gone"}
!10 = !{ptr addrspace(2) @fc_first.MTL_FC_INIT_0_i, !"int", !"fc_first", i32 0, i1 true}
!11 = !{ptr addrspace(2) @fc_second.MTL_FC_INIT_1_b, !"bool", !"fc_second", i32 1, i1 true}
!12 = !{ptr addrspace(2) @pred, !"bool", !"fc_second"}
