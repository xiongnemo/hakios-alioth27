; slot_copy_id, the AIR side: a struct that holds a texture and numbers, filled in a
; local (its numbers by one memcpy from a constant buffer) and handed by reference to
; a function that reads both and adds to one number; called twice, so the second call
; has to see what the first one wrote. As the Metal compiler writes
;
;     struct Weights { float4 a; float2 b; float c; float d; };
;     struct Bag { texture2d<float> tex; Weights w; };
;     __attribute__((noinline)) float4 use(thread Bag &bag, uint2 at) {
;       float4 v = bag.tex.read(at) * bag.w.a + float4(bag.w.b, bag.w.c, bag.w.d);
;       bag.w.c += 1.0; return v;
;     }
;     kernel void slot_copy_id(texture2d<float> t [[texture(0)]], constant Weights *w [[buffer(0)]],
;                              device float4 *out [[buffer(1)]], uint i [[thread_position_in_grid]])
;     {
;       Bag bag; bag.tex = t; bag.w = w[0];
;       out[2 * i] = use(bag, uint2(i, 0)); out[2 * i + 1] = use(bag, uint2(i, 0));
;     }
;
; What it must meet on: out[2 i + 1].z is out[2 i].z + 1. The numbers of such a struct
; were once kept as values, the callee's copy its own: the 1 was lost.
;
; Hand-written, ours, MIT: nothing in it comes from Apple.

source_filename = "slot_copy_id"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

%struct.Tex = type { ptr addrspace(1) }
%struct.Weights = type { <4 x float>, <2 x float>, float, float }
%struct.Bag = type { %struct.Tex, %struct.Weights }

declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)
declare void @llvm.memcpy.p0.p2.i64(ptr, ptr addrspace(2), i64, i1)

define internal fastcc <4 x float> @use(ptr %bag, <2 x i32> %at) unnamed_addr noinline {
  %tp = getelementptr inbounds %struct.Bag, ptr %bag, i64 0, i32 0, i32 0
  %t = load ptr addrspace(1), ptr %tp, align 16
  %r = tail call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> %at, i32 0, i32 0)
  %v = extractvalue { <4 x float>, i8 } %r, 0
  %ap = getelementptr inbounds %struct.Bag, ptr %bag, i64 0, i32 1, i32 0
  %a = load <4 x float>, ptr %ap, align 16
  %bp = getelementptr inbounds %struct.Bag, ptr %bag, i64 0, i32 1, i32 1
  %b = load <2 x float>, ptr %bp, align 16
  %b4 = shufflevector <2 x float> %b, <2 x float> undef, <4 x i32> <i32 0, i32 1, i32 undef, i32 undef>
  %cp = getelementptr inbounds %struct.Bag, ptr %bag, i64 0, i32 1, i32 2
  %c = load float, ptr %cp, align 8
  %o1 = insertelement <4 x float> %b4, float %c, i64 2
  %dp = getelementptr inbounds %struct.Bag, ptr %bag, i64 0, i32 1, i32 3
  %d = load float, ptr %dp, align 4
  %o2 = insertelement <4 x float> %o1, float %d, i64 3
  %m = fmul fast <4 x float> %v, %a
  %s = fadd fast <4 x float> %m, %o2
  %c1 = fadd fast float %c, 1.000000e+00
  store float %c1, ptr %cp, align 8
  ret <4 x float> %s
}

define void @slot_copy_id(ptr addrspace(1) %t, ptr addrspace(2) %w, ptr addrspace(1) %out, i32 %i) local_unnamed_addr {
  %bag = alloca %struct.Bag, align 16
  %tp = getelementptr inbounds %struct.Bag, ptr %bag, i64 0, i32 0, i32 0
  store ptr addrspace(1) %t, ptr %tp, align 16
  %wp = getelementptr inbounds %struct.Bag, ptr %bag, i64 0, i32 1
  call void @llvm.memcpy.p0.p2.i64(ptr align 16 %wp, ptr addrspace(2) align 16 %w, i64 32, i1 false)
  %at = insertelement <2 x i32> zeroinitializer, i32 %i, i64 0
  %first = call fastcc <4 x float> @use(ptr %bag, <2 x i32> %at)
  %i0 = shl i32 %i, 1
  %x0 = zext i32 %i0 to i64
  %p0 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 %x0
  store <4 x float> %first, ptr addrspace(1) %p0, align 16
  %second = call fastcc <4 x float> @use(ptr %bag, <2 x i32> %at)
  %i1 = or i32 %i0, 1
  %x1 = zext i32 %i1 to i64
  %p1 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 %x1
  store <4 x float> %second, ptr addrspace(1) %p1, align 16
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @slot_copy_id, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8}
!5 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"t"}
!6 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 32, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !9, !"air.arg_type_size", i32 32, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"Weights", !"air.arg_name", !"w"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}
!8 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!9 = !{i32 0, i32 16, i32 0, !"float4", !"a", i32 16, i32 8, i32 0, !"float2", !"b", i32 24, i32 4, i32 0, !"float", !"c", i32 28, i32 4, i32 0, !"float", !"d"}
