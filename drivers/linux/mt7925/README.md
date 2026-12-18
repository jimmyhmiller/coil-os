# Linux MT7925 Wi-Fi driver

`upstream/` holds the files this build uses from Linux v6.12, commit
`adc218676eef25575469234709c2d87185ca223a`, unmodified: the mt76 and mt7925
driver, mac80211, cfg80211, and a few files from `lib/` and `net/`.
`sources.txt` lists the 118 C files that are compiled. The generated headers come
from `linux.config`, which turns off SMP, modules, tracing, ACPI, power
management and IPv6. The files keep their SPDX licenses. License texts are
included.

## Build

From the repository root:

    make -s -j8 -f drivers/linux/mt7925/Makefile

This makes `build/wifi/wifi.bin`. `tools/boot.coil` runs it and embeds the image.
It needs LLVM from Homebrew and nothing from a Linux machine.

## How it fits together

The image is separate from the EFI program because Linux code needs the System V
calling convention and the kernel's own headers. It is position independent and
relocates itself. `kernel/head.S` describes its header, and `kernel/host.h` and
`kernel/entry.c` the two tables of calls. Those calls use the Microsoft
convention. `src/linux_wifi.coil` loads and calls it.

`kernel/` supplies the kernel functions that the Linux files need:

| File | Supplies |
|---|---|
| `memory.c` | allocation from one block of RAM below 4 GiB, DMA addresses |
| `threads.c` | cooperative threads, timers, work queues, tasklets, RCU |
| `devices.c` | PCI, firmware files, random numbers, logging |
| `network.c` | one network interface and its receive queue |
| `crypto.c` | CCMP keys, which the card uses itself |
| `station.c` | scan, join, install keys, through cfg80211 |
| `missing.S` | a stop with the function's name, for everything else |

Nothing runs by itself. The main loop calls `run` with a time limit, and it returns
early when every thread is waiting. Interrupts are off, so the driver's interrupt
handler is polled.

If Linux code fails (`BUG`, a missing function, or no memory), the image turns off
the card's DMA and returns to the caller. Coil OS keeps running without Wi-Fi.

## Joining a network

`src/wifi.coil` does the WPA2 handshake with `src/wpa.coil` and
`src/wpa_crypto.coil`. The network's name and key come from `WIFI.KEY` on the boot
volume, which `tools/wifi_key.py` writes. The password is not in the file, but the
key in it is enough to join the network.

## Limits

- WPA2 with a password and AES (CCMP) only. No WPA3, WPA-Enterprise or open networks.
- One network, and no roaming between access points while connected.
- No regulatory database, so the built-in world limits apply.
- Encryption in software is not provided. It stops the image.
- The card does not sleep.
