; A six-face compute copy. A read-only cube takes integer coordinates and a face,
; while a sampled cube takes a floating point direction. Both operands here are images.
source_filename = "tex_cube_copy"
target triple = "air64-apple-ios16.5.0"

declare { <4 x float>, i8 } @air.read_texture_cube.v4f32(ptr addrspace(1), <2 x i32>, i32, i32, i32)
declare void @air.write_texture_cube.v4f32(ptr addrspace(1), <2 x i32>, i32, <4 x float>, i32, i32)

define void @tex_cube_copy(ptr addrspace(1) %in, ptr addrspace(1) %out, <3 x i32> %gid) {
  %xy = shufflevector <3 x i32> %gid, <3 x i32> undef, <2 x i32> <i32 0, i32 1>
  %face = extractelement <3 x i32> %gid, i32 2
  %r = call { <4 x float>, i8 } @air.read_texture_cube.v4f32(ptr addrspace(1) %in, <2 x i32> %xy, i32 %face, i32 0, i32 0)
  %pixel = extractvalue { <4 x float>, i8 } %r, 0
  call void @air.write_texture_cube.v4f32(ptr addrspace(1) %out, <2 x i32> %xy, i32 %face, <4 x float> %pixel, i32 0, i32 0)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tex_cube_copy, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_name", !"texturecube<float, read>", !"air.arg_name", !"in"}
!6 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texturecube<float, write>", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"gid"}
