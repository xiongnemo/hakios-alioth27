; Hand-written AIR. One 64-bit element each for x, y, shift, offset, width.
; Keep the arithmetic, cross-word fields and bit reversals live to ir3.
source_filename = "apple3_int64"
target triple = "air64-apple-ios16.5.0"

declare i64 @air.reverse_bits.i64(i64)
declare i64 @air.mul_hi.s.i64(i64, i64)
declare i64 @air.mul_hi.u.i64(i64, i64)
declare i64 @air.clz.i64(i64)
declare i64 @air.rotate.i64(i64, i64)
declare i64 @air.extract_bits.u.i64(i64, i32, i32)
declare i64 @air.extract_bits.s.i64(i64, i32, i32)
declare i64 @air.insert_bits.i64(i64, i64, i32, i32)
declare i64 @air.abs_diff.s.i64(i64, i64)
declare i64 @llvm.bitreverse.i64(i64)
declare i64 @llvm.fshl.i64(i64, i64, i64)
declare i64 @llvm.fshr.i64(i64, i64, i64)

define void @apple3_int64(ptr addrspace(1) %buf) {
  %x = load i64, ptr addrspace(1) %buf, align 8
  %p1 = getelementptr i64, ptr addrspace(1) %buf, i32 1
  %y = load i64, ptr addrspace(1) %p1, align 8
  %p2 = getelementptr i64, ptr addrspace(1) %buf, i32 2
  %n = load i64, ptr addrspace(1) %p2, align 8
  %p3 = getelementptr i64, ptr addrspace(1) %buf, i32 3
  %o = load i64, ptr addrspace(1) %p3, align 8
  %p4 = getelementptr i64, ptr addrspace(1) %buf, i32 4
  %w = load i64, ptr addrspace(1) %p4, align 8
  %off = trunc i64 %o to i32
  %len = trunc i64 %w to i32
  %r = call i64 @air.reverse_bits.i64(i64 %x)
  %u = call i64 @air.extract_bits.u.i64(i64 %x, i32 %off, i32 %len)
  %s = call i64 @air.extract_bits.s.i64(i64 %x, i32 %off, i32 %len)
  %i = call i64 @air.insert_bits.i64(i64 %x, i64 %y, i32 %off, i32 %len)
  %d = call i64 @air.abs_diff.s.i64(i64 %x, i64 %y)
  %m = mul i64 %x, %y
  %l = shl i64 %x, %n
  %h = lshr i64 %x, %n
  %a = ashr i64 %x, %n
  %rr = call i64 @llvm.bitreverse.i64(i64 %y)
  %ll = call i64 @llvm.fshl.i64(i64 %x, i64 %y, i64 %n)
  %hh = call i64 @llvm.fshr.i64(i64 %x, i64 %y, i64 %n)
  %p5 = getelementptr i64, ptr addrspace(1) %buf, i32 5
  store i64 %r, ptr addrspace(1) %p5, align 8
  %p6 = getelementptr i64, ptr addrspace(1) %buf, i32 6
  store i64 %u, ptr addrspace(1) %p6, align 8
  %p7 = getelementptr i64, ptr addrspace(1) %buf, i32 7
  store i64 %s, ptr addrspace(1) %p7, align 8
  %p8 = getelementptr i64, ptr addrspace(1) %buf, i32 8
  store i64 %i, ptr addrspace(1) %p8, align 8
  %p9 = getelementptr i64, ptr addrspace(1) %buf, i32 9
  store i64 %d, ptr addrspace(1) %p9, align 8
  %p10 = getelementptr i64, ptr addrspace(1) %buf, i32 10
  store i64 %m, ptr addrspace(1) %p10, align 8
  %p11 = getelementptr i64, ptr addrspace(1) %buf, i32 11
  store i64 %l, ptr addrspace(1) %p11, align 8
  %p12 = getelementptr i64, ptr addrspace(1) %buf, i32 12
  store i64 %h, ptr addrspace(1) %p12, align 8
  %p13 = getelementptr i64, ptr addrspace(1) %buf, i32 13
  store i64 %a, ptr addrspace(1) %p13, align 8
  %p14 = getelementptr i64, ptr addrspace(1) %buf, i32 14
  store i64 %rr, ptr addrspace(1) %p14, align 8
  %p15 = getelementptr i64, ptr addrspace(1) %buf, i32 15
  store i64 %ll, ptr addrspace(1) %p15, align 8
  %p16 = getelementptr i64, ptr addrspace(1) %buf, i32 16
  store i64 %hh, ptr addrspace(1) %p16, align 8
  %rot = call i64 @air.rotate.i64(i64 %x, i64 %n)
  %p17 = getelementptr i64, ptr addrspace(1) %buf, i32 17
  store i64 %rot, ptr addrspace(1) %p17, align 8
  %clz = call i64 @air.clz.i64(i64 %y)
  %p18 = getelementptr i64, ptr addrspace(1) %buf, i32 18
  store i64 %clz, ptr addrspace(1) %p18, align 8
  %yzero = icmp eq i64 %y, 0
  %den = select i1 %yzero, i64 1, i64 %y
  %int19 = add i64 %x, %y
  %p19 = getelementptr i64, ptr addrspace(1) %buf, i32 19
  store i64 %int19, ptr addrspace(1) %p19, align 8
  %int20 = sub i64 %x, %y
  %p20 = getelementptr i64, ptr addrspace(1) %buf, i32 20
  store i64 %int20, ptr addrspace(1) %p20, align 8
  %int21 = call i64 @air.mul_hi.s.i64(i64 %x, i64 %y)
  %p21 = getelementptr i64, ptr addrspace(1) %buf, i32 21
  store i64 %int21, ptr addrspace(1) %p21, align 8
  %int22 = call i64 @air.mul_hi.u.i64(i64 %x, i64 %y)
  %p22 = getelementptr i64, ptr addrspace(1) %buf, i32 22
  store i64 %int22, ptr addrspace(1) %p22, align 8
  %int23 = sdiv i64 %x, %den
  %p23 = getelementptr i64, ptr addrspace(1) %buf, i32 23
  store i64 %int23, ptr addrspace(1) %p23, align 8
  %int24 = srem i64 %x, %den
  %p24 = getelementptr i64, ptr addrspace(1) %buf, i32 24
  store i64 %int24, ptr addrspace(1) %p24, align 8
  %int25 = udiv i64 %x, %den
  %p25 = getelementptr i64, ptr addrspace(1) %buf, i32 25
  store i64 %int25, ptr addrspace(1) %p25, align 8
  %int26 = urem i64 %x, %den
  %p26 = getelementptr i64, ptr addrspace(1) %buf, i32 26
  store i64 %int26, ptr addrspace(1) %p26, align 8
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @apple3_int64, !3, !4}
!3 = !{}
!4 = !{!5}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"buf"}
