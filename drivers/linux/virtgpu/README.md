# Linux VirtIO GPU wrapper

`linux_commands.inc` contains unchanged command builders from Linux v6.12
[`virtgpu_vq.c`](https://github.com/torvalds/linux/blob/adc218676eef25575469234709c2d87185ca223a/drivers/gpu/drm/virtio/virtgpu_vq.c).
These create a context and a 3D resource, attach guest memory and the context,
submit VirGL commands, and transfer the rendered image back. The vendored
[`virtio_gpu.h`](https://github.com/torvalds/linux/blob/adc218676eef25575469234709c2d87185ca223a/include/uapi/linux/virtio_gpu.h)
retains its upstream license and provides the wire structures.
The adapter supplies the allocator, fence and split control-queue services
used by this subset. It polls one command at a time with a bounded timeout.
The guest does not load Linux or expose the Linux DRM userspace ABI.

QEMU's VirGL backend renders on the selected Linux DRM render node. In the
Radeon test the host stack was Mesa radeonsi and Linux amdgpu. The guest
initializes a 64×64 BGRA render target. Before each operation it writes a
sentinel to backing RAM, submits a VirGL clear, waits for the fenced
transfer, and checks all 4,096 pixels. The desktop displays one of the
returned pixels as a swatch for the clear test. The triangle test uploads
vertices with different clip-space W values, binds vertex and fragment
shaders, submits a draw, and checks coverage and perspective-correct RGB at
four interior pixels. It displays the returned render target in the desktop
GPU tile. The rest of the desktop uses its existing display backend.

`coil run -- virgl HOST` builds on the Mac and boots the EFI image on a Linux
host over SSH. The launcher currently targets an AMD render node at
`/dev/dri/renderD128` and Debian/Ubuntu's 4 MiB OVMF paths. It requires an x86-64
KVM-capable host, SSH key access, QEMU with VirGL and EGL headless support,
OVMF, and permission to use the render node. It opens Screen Sharing on
`127.0.0.1:5909` through the SSH tunnel. The demo VNC password is `coilgpu`.
The triangle check runs at boot, followed by a rotating cube. Type `cube`
to resume rotation, `triangle` to run the static diagnostic, and `gpu3d`
to alternate magenta and green. Press **Ctrl+A**, then **X** to exit the VM.

This is hardware-backed rendering via a virtual GPU. Direct bare-metal
Radeon support, GPU-backed desktop composition, and the broader
DRM driver interface are beyond this initial path.
