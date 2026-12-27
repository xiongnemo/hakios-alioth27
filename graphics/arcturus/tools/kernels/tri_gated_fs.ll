; tri_gated_fs, a fragment function with a part a function constant takes in or
; leaves out, and that part is of a kind this device has not got: the LLVM IR a
; Metal compiler would emit for
;
;     constant bool fc_tile [[function_constant(0)]];
;     struct Tile { float depth; };                     // tile memory, an explicit imageblock
;     struct Out {
;       float4 colour [[color(0)]];
;       Tile   tile   [[imageblock_data, function_constant(fc_tile)]];
;     };
;     fragment Out tri_gated_fs(Tile in [[imageblock_data, function_constant(fc_tile)]])
;     {
;       return { fc_tile ? float4(in.depth) : float4(0.25, 0.5, 0.75, 1), in };
;     }
;
; Maps' areas, circles and routes are such functions. Metal's own specialiser takes
; the part out before a driver sees the module; read without it, as tools/sweep.cpp
; reads a library, with 0 = false (or not supplied) it is a flat colour with one
; target, and with 0 = true it asks for tile memory and is refused.
;
; Hand-written, ours, MIT: nothing in it comes from Apple; only the SHAPE of the
; metadata and of the implicit predicate variable is Apple's convention.

source_filename = "tri_gated_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios27.0.0"

%Tile = type { float }

@fc_pred = internal addrspace(2) global i8 0, align 1
@fc_tile = internal unnamed_addr addrspace(2) global i8 undef, align 1
@fc_tile.MTL_FC_INIT_0_b = internal addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @init, ptr null }]

declare i8 @air.normalize_function_constant_predicate.i8(i8) local_unnamed_addr

define internal void @init() section "air.static_init" {
  %c = load i8, ptr addrspace(2) @fc_tile.MTL_FC_INIT_0_b, align 1
  store i8 %c, ptr addrspace(2) @fc_tile, align 1
  %p = tail call i8 @air.normalize_function_constant_predicate.i8(i8 %c)
  store i8 %p, ptr addrspace(2) @fc_pred, align 1
  ret void
}

define <{ <4 x float>, %Tile }> @tri_gated_fs(%Tile %in) local_unnamed_addr {
  %v = load i8, ptr addrspace(2) @fc_tile, align 1
  %t = trunc i8 %v to i1
  br i1 %t, label %tile, label %done

tile:
  %d = extractvalue %Tile %in, 0
  %d0 = insertelement <4 x float> undef, float %d, i32 0
  %d1 = shufflevector <4 x float> %d0, <4 x float> undef, <4 x i32> zeroinitializer
  br label %done

done:
  %c4 = phi <4 x float> [ %d1, %tile ], [ <float 2.500000e-01, float 5.000000e-01, float 7.500000e-01, float 1.000000e+00>, %0 ]
  %r0 = insertvalue <{ <4 x float>, %Tile }> undef, <4 x float> %c4, 0
  %r1 = insertvalue <{ <4 x float>, %Tile }> %r0, %Tile %in, 1
  ret <{ <4 x float>, %Tile }> %r1
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.function_constants = !{!10}

!0 = !{i32 2, i32 8, i32 0}
!1 = !{!"Metal", i32 3, i32 2, i32 0}
!2 = !{ptr @tri_gated_fs, !3, !6}
!3 = !{!4, !5}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"colour"}
!5 = !{!"air.function_constant", !8, !"air.imageblock_data", !"air.imageblock_data_size", i32 4, !"air.arg_type_name", !"Tile", !"air.arg_name", !"tile"}
!6 = !{!7}
!7 = !{i32 0, !"air.function_constant", !8, !"air.imageblock_data", !"air.imageblock_data_size", i32 4, !"air.arg_type_name", !"Tile", !"air.arg_name", !"in"}
!8 = !{ptr addrspace(2) @fc_pred, !"bool", !"fc_tile"}
!10 = !{ptr addrspace(2) @fc_tile.MTL_FC_INIT_0_b, !"bool", !"fc_tile", i32 0, i1 true}
