# Linux NE2000 compatibility adapter

The driver sources in `upstream/` are from Linux v6.12,
commit `adc218676eef25575469234709c2d87185ca223a`,
under `drivers/net/ethernet/8390/`. The only source changes are replacing
Linux header includes with `linux_compat.h` and changing the private PCI
pointer storage and cast to `uintptr_t` for the UEFI x86-64 data model.
The files retain their original SPDX licenses. License texts are included here.

`driver.c` invokes the Linux PCI probe and the driver's registered netdev
operations. It implements the subset of PCI, port I/O, timers, netdev and
packet-buffer services used by this driver. The adapter claims one RTL8029 PCI
function and runs on the boot CPU. PCI INTx delivery is disabled, and the adapter
polls the status register and calls the driver's own interrupt handler.
Received buffers enter a bounded queue and are borrowed until the Coil
network stack releases them. TX buffers are copied into the 8390's card RAM
before the caller can reuse them.

The wrapper is statically linked into the EFI image and runs inside Coil OS
after ExitBootServices. It supports the QEMU RTL8029 here. Additional Linux
drivers may need different services, especially DMA mapping, IRQ delivery,
workqueues, and PHY handling.
