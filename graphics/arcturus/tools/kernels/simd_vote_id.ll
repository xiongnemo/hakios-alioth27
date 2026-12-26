; Read the full active mask and elect the first active lane of a divergent quad.
; Hand-written AIR, MIT.

source_filename = "simd_vote_id"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

declare i64 @air.simd_active_threads_mask.i64()
declare i64 @air.simd_ballot.i64(i1)
declare i1 @air.simd_vote_all.i64(i64)
declare i1 @air.simd_vote_any.i64(i64)
declare i16 @air.quad_active_threads_mask()
declare i16 @air.quad_ballot(i1)
declare i1 @air.quad_is_first()
declare i32 @air.quad_broadcast_first.u.i32(i32)

define void @simd_vote_id(ptr addrspace(1) %out, i32 %gid) local_unnamed_addr {
entry:
  %m = urem i32 %gid, 5
  %active = icmp ne i32 %m, 2
  %test = icmp ult i32 %m, 3
  %w = call i64 @air.simd_ballot.i64(i1 %test)
  %a = call i1 @air.simd_vote_all.i64(i64 %w)
  %b = call i1 @air.simd_vote_any.i64(i64 %w)
  %diff = xor i1 %a, %b
  br i1 %active, label %voting, label %merge
voting:
  %mask = call i64 @air.simd_active_threads_mask.i64()
  %hi = lshr i64 %mask, 32
  %high = trunc i64 %hi to i32
  %q = call i16 @air.quad_active_threads_mask()
  %p = call i16 @air.quad_ballot(i1 %test)
  %first = call i1 @air.quad_is_first()
  %val = call i32 @air.quad_broadcast_first.u.i32(i32 %gid)
  %votes = xor i16 %q, %p
  %wide = zext i16 %votes to i32
  %bits = xor i32 %wide, %high
  %flag = xor i1 %first, %diff
  %selected = select i1 %flag, i32 %bits, i32 %val
  br label %merge
merge:
  %v = phi i32 [ %selected, %voting ], [ 0, %entry ]
  %t = zext i32 %gid to i64
  %po = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %t
  store i32 %v, ptr addrspace(1) %po, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @simd_vote_id, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
