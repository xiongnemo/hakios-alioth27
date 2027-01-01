; SPDX-License-Identifier: MIT
; The last sampler slot belongs to an application texture.
source_filename = "isam_full"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

declare { <4 x i32>, i8 } @air.read_texture_2d.u.v4i32(ptr addrspace(1), <2 x i32>, i32, i32)
declare void @air.write_texture_2d.u.v4i32(ptr addrspace(1), <2 x i32>, <4 x i32>, i32, i32)

define void @isam_full(ptr addrspace(1) %words, ptr addrspace(1) %halves, ptr addrspace(1) %bytes, ptr addrspace(1) %out, <2 x i32> %gid, ptr addrspace(1) %in) {
  %x = extractelement <2 x i32> %gid, i32 0
  %i = zext i32 %x to i64
  %p32 = getelementptr inbounds i32, ptr addrspace(1) %words, i64 %i
  %p16 = getelementptr inbounds i16, ptr addrspace(1) %halves, i64 %i
  %p8 = getelementptr inbounds i8, ptr addrspace(1) %bytes, i64 %i
  %r = call { <4 x i32>, i8 } @air.read_texture_2d.u.v4i32(ptr addrspace(1) %in, <2 x i32> %gid, i32 0, i32 0)
  %v = extractvalue { <4 x i32>, i8 } %r, 0
  %a = load i32, ptr addrspace(1) %p32, align 4
  %b = load i16, ptr addrspace(1) %p16, align 2
  %c = load i8, ptr addrspace(1) %p8, align 1
  %b32 = zext i16 %b to i32
  %c32 = zext i8 %c to i32
  %v0 = insertelement <4 x i32> %v, i32 %a, i32 0
  %v1 = insertelement <4 x i32> %v0, i32 %b32, i32 1
  %v2 = insertelement <4 x i32> %v1, i32 %c32, i32 2
  %v3 = insertelement <4 x i32> %v2, i32 %x, i32 3
  %sum = add <4 x i32> %v3, %v
  tail call void @air.write_texture_2d.u.v4i32(ptr addrspace(1) %out, <2 x i32> %gid, <4 x i32> %sum, i32 0, i32 0)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @isam_full, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8, !9, !10}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"words"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 2, !"air.arg_type_align_size", i32 2, !"air.arg_type_name", !"ushort", !"air.arg_name", !"halves"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 1, !"air.arg_type_align_size", i32 1, !"air.arg_type_name", !"uchar", !"air.arg_name", !"bytes"}
!8 = !{i32 3, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<uint, write>", !"air.arg_name", !"out"}
!9 = !{i32 4, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}
!10 = !{i32 5, !"air.texture", !"air.location_index", i32 15, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<uint, read>", !"air.arg_name", !"in"}
