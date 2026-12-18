# Linux AMDGPU GFX11 ring test adapter

`linux_gfx11_ring.inc` contains the unchanged `gfx_v11_0_ring_test_ring`
and `gfx_v11_0_ring_emit_wreg` functions from [Linux v7.0 gfx_v11_0.c](https://github.com/torvalds/linux/blob/v7.0/drivers/gpu/drm/amd/amdgpu/gfx_v11_0.c).
`driver.c` supplies their scratch-register, command submission and delay
operations through a C ABI. The packet fields come from [Linux v7.0 soc15d.h](https://github.com/torvalds/linux/blob/v7.0/drivers/gpu/drm/amd/amdgpu/soc15d.h).

The `gfx11` serial command uses a fixture that checks the exact GFX and KIQ
packets and verifies the timeout path. The fixture runs without a Radeon.
The native path configures a GFX11 graphics ring and runs the same wrapped
Linux routine on hardware. The desktop uses the existing UEFI scanout and
composites pixels read back from the graphics ring.
`coil run -- boot MT7925_IMAGE GFX11_DIRECTORY` can stage the four
`gc_11_5_1_{pfp,me,mec,rlc}.bin` files from [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware/-/tree/main/amdgpu).
For the PSP 14 firmware path, put the matching
`psp_14_0_{0,1,4}_toc.bin` files in the same directory. Coil selects the
table based on the discovered MP0 revision. It submits LOAD_TOC, reserves
a separate trusted VRAM range using the returned size, registers the range
with SETUP_TMR, and triggers RLC autoload after uploading the GFX firmware.
The trusted range stays reserved after the PSP ring stops.

The `gfx11-firmware` command checks each common firmware header and
round-trips its payload through aligned physical RAM below 4 GiB. This
exercise does not send firmware to the GPU.

The diagnostic `radeon` uses a PCI BAR snapshot captured through UEFI and
reads the AMD IP discovery region through the indexed VRAM access sequence.
Its parser was tested against synthetic 32-bit and 64-bit discovery tables.
The indexed read awaits a bare-metal test.

The `psp13` serial command exercises the Linux v7.0 PSP13 ring mailbox
sequence and GPCOM frame layout, along with trusted-memory setup and IP
firmware command packets. Its fixture supplies synthetic GPU addresses and
verifies mailbox readiness, timeout, and firmware error handling. The
standalone `radeon-firmware` path uses the device BAR and a protected,
CPU-visible VRAM range to submit the firmware commands. It requires a real
PSP and acknowledgement of each submitted command.

The MMHUB v3.3 reader follows the Linux framebuffer base and offset
registers to report separate GPU and physical aperture addresses. The
PSP diagnostic verifies their translation against bounded synthetic
ranges. Reading an aperture does not reserve its contents.

On Strix Halo, firmware startup polls PSP readiness and uses the Linux SMU
v14 MP1 mailbox to hold graphics awake. The driver then sets up the VM
hubs, the graphics ring, and the Coil GFX1151 program, preserving the
firmware scanout and its reserved video memory. `radeon-cube` checks every
pixel against the Coil renderer before presenting it. The same compiled
shader passed a local RDNA instruction emulator. Native initialization
and readback still need validation on the Framework.

The Radeon queues keep separate CPU virtual, GPU memory-controller, and
physical addresses. Coil uses the firmware's writable identity mapping when
available. For fully unmapped firmware-reserved VRAM, it can install a
write-combining CPU mapping when the firmware PAT exposes it, or an
uncached mapping otherwise. It keeps the mapping while a device queue
still owns the region. Page-table registers receive the physical
address even when the CPU uses an alias.
