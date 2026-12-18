#!/bin/sh
# Reset a Framework running Coil OS from this Mac, over the Bluetooth live
# probe service. The one-time boot entry is already spent, so it starts Linux.
# usage: tools/return_to_linux.sh HOST
set -eu
[ $# -eq 1 ] || { echo "usage: $0 HOST" >&2; exit 2; }
host=$1
cd "$(dirname "$0")/.."
llvm=/opt/homebrew/opt/llvm/bin
app=build/CoilCollector.app
probe=$PWD/build/reset-probe.bin
log=$HOME/Library/Logs/CoilBluetoothCollector.log

if nc -z -G 3 "$host" 22 2>/dev/null; then
    echo "$host already answers SSH" >&2
    exit 1
fi
mkdir -p "$app/Contents/MacOS"
if [ ! -x "$app/Contents/MacOS/coil-ble-collector" ]; then
    cp tools/coil_ble_collector.plist "$app/Contents/Info.plist"
    swiftc -target arm64-apple-macos15.0 tools/coil_ble_collector.swift \
        -o "$app/Contents/MacOS/coil-ble-collector"
    codesign --force --sign - "$app"
fi
"$llvm/clang" --target=x86_64-unknown-linux-gnu -c tools/reset_probe.s -o build/reset-probe.o
"$llvm/llvm-objcopy" -O binary --only-section=.text build/reset-probe.o "$probe"

# The collector keeps scanning, and would reset the next Coil OS boot too.
trap 'pkill -f coil-ble-collector || true' EXIT
open -n "$app" --args "$probe"
for attempt in $(seq 1 40); do
    if nc -z -G 2 "$host" 22 2>/dev/null; then
        echo "$host is back in Linux"
        exit 0
    fi
    sleep 5
done
echo "$host did not come back. See $log" >&2
exit 1
