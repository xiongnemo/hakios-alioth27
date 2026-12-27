; The call forms of compute arguments must obey dispatchThreads, including
; the base of a partial workgroup. Keep each axis live through the store.
source_filename = "grid_calls"
target triple = "air64-apple-ios16.5.0"

declare i32 @air.get_local_id.i32(i32)
declare i32 @air.get_global_id.i32(i32)
declare i32 @air.get_local_size.i32(i32)
declare i32 @air.get_global_size.i32(i32)
declare i16 @air.get_simdgroup_index_in_threadgroup.i16()
declare i16 @air.get_dispatch_simdgroups_per_threadgroup.i16()

define void @grid_calls(ptr addrspace(1) %out) {
  %x = call i32 @air.get_global_id.i32(i32 0)
  %y = call i32 @air.get_global_id.i32(i32 1)
  %z = call i32 @air.get_global_id.i32(i32 2)
  %w = call i32 @air.get_global_size.i32(i32 0)
  %h = call i32 @air.get_global_size.i32(i32 1)
  %rows = mul i32 %z, %h
  %row = add i32 %rows, %y
  %off = mul i32 %row, %w
  %id = add i32 %off, %x
  %p = getelementptr i32, ptr addrspace(1) %out, i32 %id
  %a = call i32 @air.get_local_id.i32(i32 1)
  %b = call i32 @air.get_local_size.i32(i32 2)
  %c = call i16 @air.get_simdgroup_index_in_threadgroup.i16()
  %d = call i16 @air.get_dispatch_simdgroups_per_threadgroup.i16()
  %index = zext i16 %c to i32
  %count = zext i16 %d to i32
  %v = add i32 %a, %b
  %s = add i32 %v, %index
  %t = add i32 %s, %count
  store i32 %t, ptr addrspace(1) %p, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @grid_calls, !3, !4}
!3 = !{}
!4 = !{!5}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
