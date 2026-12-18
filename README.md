# Coil OS

An experimental bare-metal desktop written in Coil. The project goals and
hardware milestones are in the `coil-os` pad.

## Try the network terminal on macOS

With Coil, Homebrew LLVM and LLD, and QEMU installed, run `coil run` from
this directory. After boot, the guest shows its DHCP lease and a `coil>`
prompt in the current terminal. Try:

```text
net
dns example.com
get example.com
```

`get` sends a plain HTTP request to port 80 and prints up to 16 KiB of the
response. The current stack supports one request at a time on the QEMU
network, with IPv4, initial DHCP configuration, DNS A lookups, and a small TCP
client. It does not implement HTTPS, DHCP lease renewal, or a general TCP
socket API. Press **Ctrl+A**, then **X** to quit QEMU.

## Try the wrapped Linux driver

Run `coil run -- linux` and wait for `Ethernet driver: Linux ne2k-pci (v6.12)`.
Use the same network commands as above. In this mode QEMU exposes a Realtek
RTL8029 and the guest uses Linux's C driver through the Coil packet interface.
The driver runs directly in Coil OS through a small compatibility layer.
See [driver source and compatibility notes](drivers/linux/ne2k/README.md).

The default `coil run` uses the native Coil VirtIO driver. Both modes use the
same Coil DHCP, ARP, IPv4, UDP/DNS, TCP and HTTP code and QEMU's user-mode
network backend.

## Try the desktop

- `coil run -- gpu` uses the wrapped Linux Bochs framebuffer driver.
- `coil run -- blit` uses the wrapped Linux Cirrus mode-setting and 2D blitter
  routines. The emulated blitter fills large desktop rectangles.

Click the QEMU window and drag the Notes title bar. Type letters or digits to
edit the note, use Backspace to delete, and press Tab or click the title-bar
button to change the palette. Arrow keys move the window and Escape resets
its position. The `gpu` command in the serial terminal also changes the
palette. The note currently lives in memory for the session.

The desktop uses PS/2 input when available. Without it, the desktop uses USB
boot keyboards and mice on the first xHCI controller that has one, either on
its root ports or behind USB 2 hubs. Devices on that controller can be
unplugged and plugged back in while the desktop runs. The QEMU Bochs and Cirrus drivers run the desktop at
960×540. On a UEFI framebuffer it fills the mode the firmware chose. Press F1
to switch between the desktop and the diagnostics log. Cirrus exercises
device-side 2D commands in QEMU, without using the Mac's physical GPU. See
the [Bochs](drivers/linux/bochs/README.md) and
[Cirrus](drivers/linux/cirrus/README.md) adapter notes.

## Try Radeon-backed rendering

Run `coil run -- virgl HOST` from the Mac with a compatible Linux host. The
guest wraps Linux v6.12 VirtIO GPU command routines and submits to VirGL.
QEMU sends those operations to the host Radeon. The launcher opens macOS
Screen Sharing over SSH. Enter the demo VNC password `coilgpu` when prompted.
The graphics window shows a rotating cube on startup. The serial command
`cube` resumes the animation, `triangle` runs the perspective-correct color
diagnostic, and `gpu3d` verifies a solid-color clear. See the
[VirtIO GPU adapter notes](drivers/linux/virtgpu/README.md) for host requirements.

## Wi-Fi on the Framework

Coil OS runs Linux's MT7925 driver, mac80211 and cfg80211 on the Framework's
Wi-Fi card, and does the WPA2 handshake itself. See the
[driver notes](drivers/linux/mt7925/README.md). It joins the network in `WIFI.KEY`
on the boot volume, rejoins after a loss, and shows the state and address beside
the title. In the terminal, `wifi` shows the connection and the networks found,
`wifi-rejoin` leaves and joins again, and `net`, `dns` and `get` work as above.

`WIFI.KEY` is enough to join the network. Keep it, and the stick it is on, private.

## EFI image and custom QEMU runs

`coil run -- boot` builds `build/esp/EFI/BOOT/BOOTX64.EFI` without launching
QEMU. The EFI image is a development build. The current Framework acceptance
test still requires standalone boot, working Bluetooth keyboard and mouse,
and accelerated output from the native Radeon driver.

Run `coil run -- firmware HOST` to copy the firmware that Linux installed on
the Framework into `firmware/`, which git ignores and which survives deleting
`build/`. Then `coil run -- usb firmware/mt7925.bin firmware/radeon` builds the
image. `tools/boot_framework.sh HOST` writes the image to the SanDisk stick,
verifies it, and reboots the Framework into it once. It needs the KVM switched
to the Framework. With `--wifi`, it also copies the key of the Framework's own
Wi-Fi network from Linux onto the stick. `tools/return_to_linux.sh HOST` resets it from this Mac over
Bluetooth, and the normal boot order starts Linux.

Use `coil run -- usb MT7925_IMAGE GFX11_DIRECTORY` to build
`build/coil-framework-usb.img`. The command needs `mkfs.fat` and mtools.
The GFX11 directory must contain the seven GFX1151 firmware blobs, the SDMA 6.1.1 file, and the
PSP 14.0.0, 14.0.1, and 14.0.4 firmware tables. Coil chooses the matching
table at boot. The general `boot` command still supports firmware-free
QEMU builds.

The USB command creates a 96 MiB GPT disk image with one FAT32 EFI System Partition and
verifies the removable-media executable by reading it back. The result is
a development image. The command writes a regular file in `build`.

The EFI application is unsigned. Firmware enforcing Secure Boot needs to
explicitly trust the application before booting it.

Coil discovers the ACPI timer and PCI configuration through firmware tables.
On a supported 32-bit UEFI framebuffer of at least 960×540, it fills the
screen after exiting firmware. The Framework shows the diagnostics log until
the Radeon cube verifies, then the desktop. The local QEMU tests exercise wired USB input
and the wrapped Linux Ethernet driver. Framework Ethernet and native Radeon
rendering are still in development.

The host build and launch driver is written in Coil. Pass explicit QEMU
display and diagnostic arguments after `coil run -- run`, for example:

```sh
coil run -- run -display none -serial mon:stdio -debugcon file:build/pci.log
```

The serial terminal's `xhci` command checks controller ownership, reset,
ring wrapping, and USB enumeration. To exercise it in QEMU, add
`-device qemu-xhci,id=usb -device usb-kbd,bus=usb.0` to the command above.
`xhci-key` verifies a USB boot keyboard report for the A key.

The `usb` command lists the hubs and input devices the desktop is using. To
exercise hubs, start QEMU with `-machine q35,i8042=off -device qemu-xhci,id=usb
-device usb-hub,bus=usb.0,port=1 -device usb-kbd,bus=usb.0,port=1.1`. QEMU's hub
is full speed, so it does not cover the transaction translator that a slower
device needs behind a high-speed hub.

`coil run -- boot PATH` embeds a validated, decompressed MediaTek MT7925
firmware image in the EFI binary. `bt-firmware` checks it from Coil.
`xhci-bt` targets the Framework's MediaTek USB adapter. `xhci-bt-usb` uses
the first connected root port and verifies the USB ID before initialization.
With the actual Framework adapter attached through QEMU USB passthrough,
Coil uploaded firmware, verified an LE advertising report, and checked that
an HCI ACL packet returned intact through local loopback. Controller-backed
AES, CMAC, and Bluetooth Secure Connections f4/f5/f6 passed published test
vectors. `bt-crypto` verifies the host P-256 implementation linked from
[micro-ecc v1.2](https://github.com/kmackay/micro-ecc/tree/541b3a78026420a3e369c4c9281c396b5e531113).
The transport diagnostics halt the controller on completion.

`bt-connect 0 AA:BB:CC:DD:EE:FF` attempts a short diagnostic connection to
a public LE peer. Use `1` for a random address. `bt-secure` uses encrypted
ephemeral LE pairing, and `bt-passkey` displays a passkey to type on an LE
keyboard. An accepted Boot HID or relative Report Protocol mouse can feed
the desktop until disconnect. QEMU tests synthetic keyboard and mouse
reports, link separation and pointer release. When the image embeds MediaTek
firmware, press F2 on the desktop to pair. With a wired keyboard this searches
30 seconds for an MX Master 3S over LE HID. Otherwise it first searches for a
Magic Keyboard over Bluetooth Classic HID. Put the device in pairing mode when
prompted. `bt-setup` starts the same search from the serial terminal. Bonds
are ephemeral.

A failed pairing prints the step that stopped it. The pointer updates once per
redraw; `frame` times one. QEMU's default Bochs display redraws far more slowly
than a UEFI framebuffer, so judge pointer motion on the latter.

On the Framework, the Radeon draws the whole desktop. `src/canvas.coil` records
fills, text and images, and the compute shader in `src/gfx_paint_kernel.coil` and
`tools/shaders/paint.ll` runs them. Each window is a layer in GPU memory that is
drawn only when it changes; a frame just places the layers. Frames go to a hidden
framebuffer and are shown at the monitor's next refresh. The CPU does not wait.

At startup the GPU draws a test picture that must match the CPU's exactly. If that
or any later frame fails, the CPU takes over and the F1 log says why. QEMU always
uses the CPU, with the same drawing rules. F3 pauses and resumes the cube.

To test with the real adapter in QEMU on the Framework, add
`-device qemu-xhci,id=bt -device usb-host,bus=bt.0,vendorid=0x0e8d,productid=0x0717`.
Do not pass the adapter's PCI controller to a guest: it stays unusable until
the host restarts.

`radeon` reads the Radeon register window, ATOM VBIOS, IP discovery table,
framebuffer aperture, and firmware reservation. `psp13` checks Linux-derived
mailbox, trusted-memory, ring, fence, and GPU address translation logic in
a fixture. `gfx11` runs the wrapped Linux AMDGPU ring self-test against a
fixture. The standalone Radeon path requests an SMU graphics wake, checks
the GFX firmware, and uses the Linux-derived PSP queue to stage it if needed.
`radeon-ring` runs the device ring test and `radeon-cube` adds an actual
GFX1151 dispatch. The desktop displays the resulting cube only after all
12,288 pixels in the requested view match a Coil CPU reference. The cube then
rotates; press F3 or click it to pause and resume.
That shader and the queue fixtures
have passed local tests. Native Radeon PCI execution still requires a
Framework boot. See the [AMDGPU adapter notes](drivers/linux/amdgpu/README.md) for
firmware staging and graphics memory setup.

### Serial live probe

Build a self-contained diagnostic with
`coil run -- live-probe tools/live_probe_fixture.coil build/live-probe.bin`.
It exports `coil_live_entry` with the x86-64 EFI C ABI and the signature
`u64 -> u64`. The build checks the entry offset and rejects relocations.
At the QEMU serial prompt, use `live-probe HEX` with up to 123 bytes of
hex-encoded machine code, followed by `live-run` to call the installed probe
with input 5. Repeat the install to replace the probe in the same session.
The serial terminal runs trusted native code at kernel privilege.

### Bluetooth diagnostic collector

On Framework boot, Coil advertises a Bluetooth LE service for diagnostics
and native live probes. It stays available after the first read and resumes
advertising when a client disconnects. The Mac collector reads the Radeon
startup log when launched without arguments. Pass one or more binary probe
paths as app arguments to upload, install and run them in order. Results
are recorded in `~/Library/Logs/CoilBluetoothCollector.log`.

This developer image accepts native code from clients in Bluetooth range.
It executes probes at kernel privilege.

To build the collector on Apple Silicon, place `tools/coil_ble_collector.plist`
in the app bundle's `Contents/Info.plist` and compile
`tools/coil_ble_collector.swift` to `Contents/MacOS/coil-ble-collector` with
`swiftc -target arm64-apple-macos15.0`. Ad-hoc sign the bundle with
`codesign --force --sign -` before launching it.

The `pages` diagnostic checks aligned allocation and release from the final
UEFI memory map. `mappings` checks 2 MiB and 4 KiB mappings. The Linux Bochs
driver uses the kernel's uncached MMIO mappings for its PCI BARs.

The boot image links the driver and compatibility shim without an OS or a C runtime. Coil currently rejects the
UEFI target, so the build emits freestanding x86-64 LLVM IR and lowers it to
UEFI COFF with LLVM before linking. Calls across the firmware ABI use only
scalars and pointers.
