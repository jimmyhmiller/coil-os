
; Paint one drawing command, described in src/canvas.coil. Hardware provides the
; command address in two user SGPRs, then group X and Y. GFX11 packs the local
; coordinates into v0 in ten-bit fields.
define amdgpu_cs void @coil_paint(i64 inreg %command, i32 inreg %gx, i32 inreg %gy, i32 %local) "amdgpu-flat-work-group-size"="64,64" {
entry:
  %tx = and i32 %local, 1023
  %packed_y = lshr i32 %local, 10
  %ty = and i32 %packed_y, 1023
  %ox = shl i32 %gx, 3
  %oy = shl i32 %gy, 3
  %x = add i32 %ox, %tx
  %y = add i32 %oy, %ty
  %c = inttoptr i64 %command to ptr addrspace(4)
  %width = load i32, ptr addrspace(4) %c, align 4
  %height.p = getelementptr i32, ptr addrspace(4) %c, i32 1
  %height = load i32, ptr addrspace(4) %height.p, align 4
  %in.x = icmp ult i32 %x, %width
  %in.y = icmp ult i32 %y, %height
  %inside = and i1 %in.x, %in.y
  br i1 %inside, label %body, label %done

body:
  %kind.p = getelementptr i32, ptr addrspace(4) %c, i32 2
  %kind = load i32, ptr addrspace(4) %kind.p, align 4
  %color.p = getelementptr i32, ptr addrspace(4) %c, i32 3
  %color = load i32, ptr addrspace(4) %color.p, align 4
  %pitch.p = getelementptr i32, ptr addrspace(4) %c, i32 4
  %pitch = load i32, ptr addrspace(4) %pitch.p, align 4
  %src.pitch.p = getelementptr i32, ptr addrspace(4) %c, i32 5
  %src.pitch = load i32, ptr addrspace(4) %src.pitch.p, align 4
  %scale.p = getelementptr i32, ptr addrspace(4) %c, i32 6
  %scale = load i32, ptr addrspace(4) %scale.p, align 4
  %skip.x.p = getelementptr i32, ptr addrspace(4) %c, i32 7
  %skip.x = load i32, ptr addrspace(4) %skip.x.p, align 4
  %skip.y.p = getelementptr i32, ptr addrspace(4) %c, i32 8
  %skip.y = load i32, ptr addrspace(4) %skip.y.p, align 4
  %dst.p = getelementptr i32, ptr addrspace(4) %c, i32 10
  %dst.a = load i64, ptr addrspace(4) %dst.p, align 8
  %src.p = getelementptr i32, ptr addrspace(4) %c, i32 12
  %src.a = load i64, ptr addrspace(4) %src.p, align 8
  %font.p = getelementptr i32, ptr addrspace(4) %c, i32 14
  %font.a = load i64, ptr addrspace(4) %font.p, align 8
  %dst = inttoptr i64 %dst.a to ptr addrspace(1)
  %src = inttoptr i64 %src.a to ptr addrspace(1)
  %font = inttoptr i64 %font.a to ptr addrspace(1)
  %sx = add i32 %x, %skip.x
  %sy = add i32 %y, %skip.y
  %row = mul i32 %y, %pitch
  %at = add i32 %row, %x
  %at64 = zext i32 %at to i64
  %out = getelementptr i32, ptr addrspace(1) %dst, i64 %at64
  switch i32 %kind, label %done [
    i32 0, label %paint
    i32 1, label %image
    i32 2, label %image
    i32 3, label %text
  ]

image:
  %sample.r = call i64 @coil_source_index(i32 zeroext %sx, i32 zeroext %sy, i32 zeroext %src.pitch, i32 zeroext %scale)
  %sample.i = and i64 %sample.r, 4294967295
  %sample.p = getelementptr i32, ptr addrspace(1) %src, i64 %sample.i
  %sample = load i32, ptr addrspace(1) %sample.p, align 4
  %stamp = icmp eq i32 %kind, 2
  %key = icmp eq i32 %sample, %color
  %clear = and i1 %stamp, %key
  br i1 %clear, label %done, label %paint

text:
  %cell.r = call i64 @coil_text_cell(i32 zeroext %sx)
  %cell.i = and i64 %cell.r, 4294967295
  %char.p = getelementptr i8, ptr addrspace(1) %src, i64 %cell.i
  %char = load i8, ptr addrspace(1) %char.p, align 1
  %char.7 = and i8 %char, 127
  %char.i = zext i8 %char.7 to i64
  %glyph.p = getelementptr i64, ptr addrspace(1) %font, i64 %char.i
  %glyph = load i64, ptr addrspace(1) %glyph.p, align 8
  %dot.r = call i64 @coil_covers(i64 %glyph, i32 zeroext %sx, i32 zeroext %sy)
  %dot = and i64 %dot.r, 1
  %set = icmp ne i64 %dot, 0
  br i1 %set, label %paint, label %done

paint:
  %value = phi i32 [ %color, %body ], [ %sample, %image ], [ %color, %text ]
  store i32 %value, ptr addrspace(1) %out, align 4
  br label %done

done:
  ret void
}
