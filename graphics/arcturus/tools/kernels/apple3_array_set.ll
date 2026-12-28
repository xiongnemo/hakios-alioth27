; SPDX-License-Identifier: MIT
; Low lane bit picks one of each pair of texture handles, the next bit
; picks the sampler. A direction sample and a face read have distinct ABIs.
source_filename = "apple3_array_set"
target datalayout = "e-p:64:64:64-i8:8:8-i32:32:32-i64:64:64-f32:32:32-n8:16:32"
target triple = "air64-apple-ios16.5.0"

%"struct.metal::sampler" = type { ptr addrspace(2) }
%"struct.metal::texturecube" = type { ptr addrspace(1) }
%"struct.metal::texture3d" = type { ptr addrspace(1) }
%"struct.metal::depth2d" = type { ptr addrspace(1) }
%"struct.metal::depthcube" = type { ptr addrspace(1) }
%"struct.metal::array" = type { [2 x %"struct.metal::depthcube"] }
%struct.Resources = type { [2 x %"struct.metal::sampler"], [2 x %"struct.metal::texturecube"], [2 x %"struct.metal::texture3d"], [2 x %"struct.metal::depth2d"], %"struct.metal::array", [2 x %"struct.metal::texturecube"] }

declare { <4 x float>, i8 } @air.sample_texture_cube.v4f32(ptr addrspace(1), ptr addrspace(2), <3 x float>, i1, float, float, i32)
declare { <4 x float>, i8 } @air.sample_texture_3d.v4f32(ptr addrspace(1), ptr addrspace(2), <3 x float>, i1, <3 x i32>, i1, float, float, i32)
declare { float, i8 } @air.sample_depth_2d.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare { float, i8 } @air.sample_depth_cube.f32(ptr addrspace(1), ptr addrspace(2), i32, <3 x float>, i1, float, float, i32)
declare { <4 x float>, i8 } @air.read_texture_cube.v4f32(ptr addrspace(1), <2 x i32>, i32, i32, i32)

define void @apple3_array_set(ptr addrspace(2) %set, ptr addrspace(1) %out, i32 %gid) {
  %i = and i32 %gid, 1
  %j = xor i32 %i, 1
  %hi = lshr i32 %gid, 1
  %b = and i32 %hi, 1
  %p0 = getelementptr inbounds %struct.Resources, ptr addrspace(2) %set, i64 0, i32 0, i32 %b, i32 0
  %h0 = load ptr addrspace(2), ptr addrspace(2) %p0, align 8
  ; Opaque byte addressing of one array, with an i64 handle.
  %base = getelementptr inbounds i8, ptr addrspace(2) %set, i64 16
  %wide = zext i32 %i to i64
  %bytes = shl i64 %wide, 3
  %p1 = getelementptr inbounds i8, ptr addrspace(2) %base, i64 %bytes
  %word = load i64, ptr addrspace(2) %p1, align 8
  %h1 = inttoptr i64 %word to ptr addrspace(1)
  %p2 = getelementptr inbounds %struct.Resources, ptr addrspace(2) %set, i64 0, i32 2, i32 %j, i32 0
  %h2 = load ptr addrspace(1), ptr addrspace(2) %p2, align 8
  %p3 = getelementptr inbounds %struct.Resources, ptr addrspace(2) %set, i64 0, i32 3, i32 %j, i32 0
  %h3 = load ptr addrspace(1), ptr addrspace(2) %p3, align 8
  %p4 = getelementptr inbounds %struct.Resources, ptr addrspace(2) %set, i64 0, i32 4, i32 0, i32 %i, i32 0
  %h4 = load ptr addrspace(1), ptr addrspace(2) %p4, align 8
  %p5 = getelementptr inbounds %struct.Resources, ptr addrspace(2) %set, i64 0, i32 5, i32 %j, i32 0
  %h5 = load ptr addrspace(1), ptr addrspace(2) %p5, align 8

  %cube = call { <4 x float>, i8 } @air.sample_texture_cube.v4f32(ptr addrspace(1) %h1, ptr addrspace(2) %h0, <3 x float> <float 1.0, float 0.0, float 0.0>, i1 true, float 0.0, float 0.0, i32 0)
  %vol = call { <4 x float>, i8 } @air.sample_texture_3d.v4f32(ptr addrspace(1) %h2, ptr addrspace(2) %h0, <3 x float> <float 0.5, float 0.5, float 0.75>, i1 true, <3 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %dep = call { float, i8 } @air.sample_depth_2d.f32(ptr addrspace(1) %h3, ptr addrspace(2) %h0, i32 1, <2 x float> <float 0.5, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %dcu = call { float, i8 } @air.sample_depth_cube.f32(ptr addrspace(1) %h4, ptr addrspace(2) %h0, i32 1, <3 x float> <float 0.0, float 1.0, float 0.0>, i1 true, float 0.0, float 0.0, i32 0)
  %face = call { <4 x float>, i8 } @air.read_texture_cube.v4f32(ptr addrspace(1) %h5, <2 x i32> zeroinitializer, i32 3, i32 0, i32 0)
  %a = extractvalue { <4 x float>, i8 } %cube, 0
  %c = extractvalue { <4 x float>, i8 } %vol, 0
  %d = extractvalue { float, i8 } %dep, 0
  %e = extractvalue { float, i8 } %dcu, 0
  %f = extractvalue { <4 x float>, i8 } %face, 0
  %ax = extractelement <4 x float> %a, i32 0
  %cx = extractelement <4 x float> %c, i32 0
  %fx = extractelement <4 x float> %f, i32 0
  %o = getelementptr [5 x float], ptr addrspace(1) %out, i32 %gid
  %o0 = getelementptr float, ptr addrspace(1) %o, i32 0
  store float %ax, ptr addrspace(1) %o0, align 4
  %o1 = getelementptr float, ptr addrspace(1) %o, i32 1
  store float %cx, ptr addrspace(1) %o1, align 4
  %o2 = getelementptr float, ptr addrspace(1) %o, i32 2
  store float %d, ptr addrspace(1) %o2, align 4
  %o3 = getelementptr float, ptr addrspace(1) %o, i32 3
  store float %e, ptr addrspace(1) %o3, align 4
  %o4 = getelementptr float, ptr addrspace(1) %o, i32 4
  store float %fx, ptr addrspace(1) %o4, align 4
  ret void
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @apple3_array_set, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 96, !"air.location_index", i32 4, i32 1, !"air.read", !"air.struct_type_info", !8, !"air.arg_type_name", !"Resources", !"air.arg_name", !"set"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
!8 = !{i32 0, i32 8, i32 2, !"sampler", !"filters", !"air.indirect_argument", !10,
       i32 16, i32 8, i32 2, !"texturecube", !"sky", !"air.indirect_argument", !11,
       i32 32, i32 8, i32 2, !"texture3d", !"fog", !"air.indirect_argument", !12,
       i32 48, i32 8, i32 2, !"depth2d", !"shadow", !"air.indirect_argument", !13,
       i32 64, i32 16, i32 0, !"array<depthcube<float, sample>, 2>", !"shadowCube", !"air.indirect_argument", !14,
       i32 80, i32 8, i32 2, !"texturecube", !"faces", !"air.indirect_argument", !15}
!10 = !{i32 0, !"air.sampler", !"air.location_index", i32 2, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"filters"}
!11 = !{i32 1, !"air.texture", !"air.location_index", i32 6, i32 1, !"air.sample", !"air.arg_type_name", !"texturecube<float, sample>", !"air.arg_name", !"sky"}
!12 = !{i32 2, !"air.texture", !"air.location_index", i32 10, i32 1, !"air.sample", !"air.arg_type_name", !"texture3d<float, sample>", !"air.arg_name", !"fog"}
!13 = !{i32 3, !"air.texture", !"air.location_index", i32 15, i32 1, !"air.sample", !"air.arg_type_name", !"depth2d<float, sample>", !"air.arg_name", !"shadow"}
!14 = !{i32 4, !"air.texture", !"air.location_index", i32 20, i32 2, !"air.sample", !"air.arg_type_name", !"array<depthcube<float, sample>, 2>", !"air.arg_name", !"shadowCube"}
!15 = !{i32 5, !"air.texture", !"air.location_index", i32 25, i32 1, !"air.read", !"air.arg_type_name", !"texturecube<float, read>", !"air.arg_name", !"faces"}
