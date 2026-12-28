; Hand-written depth comparison fixture, MIT. One depth texture, sixteen
; constexpr samplers in Metal API order (eight nearest, then eight linear).
; Compare to the same reference, and read raw depth with the Never sampler.
; The shadow bit lives in the instruction, not the sampler.
;
; AIR compare_func order: 8,1,5,2,3,6,4,7 for MTLCompareFunction 0..7.
; Each sampler clamps on all three axes and uses lod [0,65504].

source_filename = "tri_cshadow_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@__air_sampler_state = internal addrspace(2) constant i64 34901797601017929, align 8
@__air_sampler_state.1 = internal addrspace(2) constant i64 34901797600559177, align 8
@__air_sampler_state.2 = internal addrspace(2) constant i64 34901797600821321, align 8
@__air_sampler_state.3 = internal addrspace(2) constant i64 34901797600624713, align 8
@__air_sampler_state.4 = internal addrspace(2) constant i64 34901797600690249, align 8
@__air_sampler_state.5 = internal addrspace(2) constant i64 34901797600886857, align 8
@__air_sampler_state.6 = internal addrspace(2) constant i64 34901797600755785, align 8
@__air_sampler_state.7 = internal addrspace(2) constant i64 34901797600952393, align 8
@__air_sampler_state.8 = internal addrspace(2) constant i64 34901797601020489, align 8
@__air_sampler_state.9 = internal addrspace(2) constant i64 34901797600561737, align 8
@__air_sampler_state.10 = internal addrspace(2) constant i64 34901797600823881, align 8
@__air_sampler_state.11 = internal addrspace(2) constant i64 34901797600627273, align 8
@__air_sampler_state.12 = internal addrspace(2) constant i64 34901797600692809, align 8
@__air_sampler_state.13 = internal addrspace(2) constant i64 34901797600889417, align 8
@__air_sampler_state.14 = internal addrspace(2) constant i64 34901797600758345, align 8
@__air_sampler_state.15 = internal addrspace(2) constant i64 34901797600954953, align 8

declare { float, i8 } @air.sample_depth_2d.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, float, i1, <2 x i32>, i1, float, float, i32)

define <4 x float> @tri_cshadow_fs(<4 x float> %pos, ptr addrspace(2) %ref, ptr addrspace(1) %t) local_unnamed_addr {
  %xy = shufflevector <4 x float> %pos, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %uv = fmul <2 x float> %xy, <float 1.562500e-02, float 1.562500e-02>
  %r = load float, ptr addrspace(2) %ref, align 4
  %raw = tail call { float, i8 } @air.sample_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state, i32 1, <2 x float> %uv, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %sum0 = extractvalue { float, i8 } %raw, 0
  %c0 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v0 = extractvalue { float, i8 } %c0, 0
  %sum1 = fadd float %sum0, %v0
  %c1 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.1, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v1 = extractvalue { float, i8 } %c1, 0
  %sum2 = fadd float %sum1, %v1
  %c2 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.2, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v2 = extractvalue { float, i8 } %c2, 0
  %sum3 = fadd float %sum2, %v2
  %c3 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.3, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v3 = extractvalue { float, i8 } %c3, 0
  %sum4 = fadd float %sum3, %v3
  %c4 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.4, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v4 = extractvalue { float, i8 } %c4, 0
  %sum5 = fadd float %sum4, %v4
  %c5 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.5, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v5 = extractvalue { float, i8 } %c5, 0
  %sum6 = fadd float %sum5, %v5
  %c6 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.6, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v6 = extractvalue { float, i8 } %c6, 0
  %sum7 = fadd float %sum6, %v6
  %c7 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.7, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v7 = extractvalue { float, i8 } %c7, 0
  %sum8 = fadd float %sum7, %v7
  %c8 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.8, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v8 = extractvalue { float, i8 } %c8, 0
  %sum9 = fadd float %sum8, %v8
  %c9 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.9, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v9 = extractvalue { float, i8 } %c9, 0
  %sum10 = fadd float %sum9, %v9
  %c10 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.10, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v10 = extractvalue { float, i8 } %c10, 0
  %sum11 = fadd float %sum10, %v10
  %c11 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.11, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v11 = extractvalue { float, i8 } %c11, 0
  %sum12 = fadd float %sum11, %v11
  %c12 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.12, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v12 = extractvalue { float, i8 } %c12, 0
  %sum13 = fadd float %sum12, %v12
  %c13 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.13, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v13 = extractvalue { float, i8 } %c13, 0
  %sum14 = fadd float %sum13, %v13
  %c14 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.14, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v14 = extractvalue { float, i8 } %c14, 0
  %sum15 = fadd float %sum14, %v14
  %c15 = tail call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.15, i32 1, <2 x float> %uv, float %r, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v15 = extractvalue { float, i8 } %c15, 0
  %sum16 = fadd float %sum15, %v15
  %o0 = insertelement <4 x float> <float poison, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00>, float %sum16, i32 0
  ret <4 x float> %o0
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.sampler_states = !{!10, !11, !12, !13, !14, !15, !16, !17, !18, !19, !20, !21, !22, !23, !24, !25}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_cshadow_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6, !7, !8}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!7 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"ref"}
!8 = !{i32 2, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"depth2d<float, sample>", !"air.arg_name", !"t"}
!10 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state}
!11 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.1}
!12 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.2}
!13 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.3}
!14 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.4}
!15 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.5}
!16 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.6}
!17 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.7}
!18 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.8}
!19 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.9}
!20 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.10}
!21 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.11}
!22 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.12}
!23 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.13}
!24 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.14}
!25 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.15}
