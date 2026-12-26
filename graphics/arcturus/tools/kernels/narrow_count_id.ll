; Count bits on uchar and ushort, including zero. Keep both widths live through ir3.
; Hand-written AIR, MIT.

source_filename = "narrow_count_id"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

declare i8 @air.ctz.i8(i8)
declare i8 @air.popcount.i8(i8)
declare i8 @air.clz.i8(i8)
declare i16 @air.ctz.i16(i16)
declare i16 @air.popcount.i16(i16)
declare i16 @air.clz.i16(i16)

define void @narrow_count_id(ptr addrspace(1) %out, i32 %gid) local_unnamed_addr {
  %x8 = trunc i32 %gid to i8
  %ctz8 = call i8 @air.ctz.i8(i8 %x8)
  %ctz8w = zext i8 %ctz8 to i32
  %popcount8 = call i8 @air.popcount.i8(i8 %x8)
  %popcount8w = zext i8 %popcount8 to i32
  %clz8 = call i8 @air.clz.i8(i8 %x8)
  %clz8w = zext i8 %clz8 to i32
  %a8 = add i32 %ctz8w, %popcount8w
  %b8 = add i32 %a8, %clz8w
  %x16 = trunc i32 %gid to i16
  %ctz16 = call i16 @air.ctz.i16(i16 %x16)
  %ctz16w = zext i16 %ctz16 to i32
  %popcount16 = call i16 @air.popcount.i16(i16 %x16)
  %popcount16w = zext i16 %popcount16 to i32
  %clz16 = call i16 @air.clz.i16(i16 %x16)
  %clz16w = zext i16 %clz16 to i32
  %a16 = add i32 %ctz16w, %popcount16w
  %b16 = add i32 %a16, %clz16w
  %hi = shl i32 %b16, 16
  %v = or i32 %hi, %b8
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
!2 = !{ptr @narrow_count_id, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
