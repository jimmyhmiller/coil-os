
; Hardware provides the output pointer and packed yaw in three user SGPRs, followed by group X and Y.
; GFX11 packs the work-item coordinates into v0 in ten-bit fields.
define amdgpu_cs void @coil_cube(i64 inreg %pixels, i32 inreg %yaw, i32 inreg %gx, i32 inreg %gy, i32 %local) "amdgpu-flat-work-group-size"="64,64" {
entry:
  %tx = and i32 %local, 1023
  %packed_y = lshr i32 %local, 10
  %ty = and i32 %packed_y, 1023
  %ox = shl i32 %gx, 3
  %oy = shl i32 %gy, 3
  %x = add i32 %ox, %tx
  %y = add i32 %oy, %ty
  %row = shl i32 %y, 7
  %at = add i32 %row, %x
  %result = call i64 @coil_cube_pixel(i32 zeroext %x, i32 zeroext %y, i32 zeroext %yaw)
  %color = trunc i64 %result to i32
  %base = inttoptr i64 %pixels to ptr addrspace(1)
  %dst = getelementptr i32, ptr addrspace(1) %base, i32 %at
  store i32 %color, ptr addrspace(1) %dst, align 4
  ret void
}
