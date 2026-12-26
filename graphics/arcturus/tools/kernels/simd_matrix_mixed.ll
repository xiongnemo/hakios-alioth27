; Hand-written AIR for 32 logical lanes per 8x8 matrix, MIT.
source_filename = "simd_matrix_mixed"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

declare float @air.simd_sum.f32(float)
declare <64 x float> @air.simdgroup_matrix_8x8_init_diag.v64f32.f32(float)
declare void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float>, ptr addrspace(1), i64, <2 x i64>, i1)

define void @simd_matrix_mixed(ptr addrspace(1) %out) {
  %x = call float @air.simd_sum.f32(float 1.0)
  %v = call <64 x float> @air.simdgroup_matrix_8x8_init_diag.v64f32.f32(float %x)
  call void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float> %v, ptr addrspace(1) %out, i64 8, <2 x i64> zeroinitializer, i1 false)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @simd_matrix_mixed, !3, !4}
!3 = !{}
!4 = !{!5}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
