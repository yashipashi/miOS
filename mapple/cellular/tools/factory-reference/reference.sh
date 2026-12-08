#!/factory/busybox sh
B=/factory/busybox
$B mkdir -p /factory/bin /proc /sys /dev /config
$B mount -t proc proc /proc
$B --install -s /factory/bin
mount -t sysfs sysfs /sys
mount -t tmpfs tmpfs /dev
mknod /dev/null c 1 3
mknod /dev/console c 5 1
mknod /dev/kmsg c 1 11
exec </dev/null >/dev/console 2>&1
mount -t configfs none /config
echo "factory reference running" >/dev/kmsg
# Vendor first-stage modules are in the vendor boot ramdisk. Use the dependency
# order resolved on the host and keep module errors for the report.
while read -r path; do
    if ! insmod "$path" 2>>/dev/module-errors; then echo "$path" >>/dev/failed-modules; fi
done </factory/usb-load
mdev -s
g=/config/usb_gadget/mapple_ref
mkdir -p "$g"
echo 0x1d6b >"$g/idVendor"
echo 0x0104 >"$g/idProduct"
mkdir -p "$g/strings/0x409" "$g/configs/c.1/strings/0x409"
echo "Factory kernel reference" >"$g/strings/0x409/product"
echo "Hardware reference report" >"$g/configs/c.1/strings/0x409/configuration"
mkdir -p "$g/functions/acm.usb0"
ln -s "$g/functions/acm.usb0" "$g/configs/c.1/"
i=0
while [ "$i" -lt 15 ]; do
    udc=$(ls /sys/class/udc 2>/dev/null | head -1)
    [ -n "$udc" ] && break
    i=$((i+1));sleep 1
done
[ -n "$udc" ] || exit 1
echo "$udc" >"$g/UDC" || exit 1
mdev -s
if [ ! -e /dev/ttyGS0 ] && [ -f /sys/class/tty/ttyGS0/dev ]; then
    num=$(cat /sys/class/tty/ttyGS0/dev)
    mknod /dev/ttyGS0 c "${num%:*}" "${num#*:}"
fi
(while :; do echo 'FACTORY USB READY' >/dev/ttyGS0; sleep 1; done) &
beacon=$!
while read -r path; do
    if ! insmod "$path" 2>>/dev/module-errors; then echo "$path" >>/dev/failed-modules; fi
done </factory/radio-load
mdev -s
kill "$beacon"
{
 echo 'BEGIN FACTORY REFERENCE' 
 uname -r
 echo 'bound modem and audio drivers'
 for x in /sys/bus/platform/drivers/*; do
    case "$x" in *dpmaif*|*ccci*|*afe*|*mt6369*|*modem*) printf '%s ' "${x##*/}";ls "$x" | tr '\n' ' ';echo;; esac
 done
 echo 'network interfaces';ls /sys/class/net
 echo 'sound cards';cat /proc/asound/cards
 echo 'ALSA PCM endpoints';cat /proc/asound/pcm
 echo 'modem control attributes';ls /sys/kernel/ccci
 echo 'radio device nodes';ls /dev | grep -E '^(ccci_(fs|rpc|md)|ttyC(0|MIPC1)$|ccmni0$)' | head -25
 echo 'partitions present (names only)';grep -h '^PARTNAME=' /sys/class/block/*/uevent | grep -E '=(userdata|metadata|super|boot_[ab])$'
 echo 'module failures';cat /dev/failed-modules 2>/dev/null
 echo 'driver messages';dmesg | grep -Ei 'dpmaif|ccci.*(init|probe|HIF|vcore)|mt6369.*(probe|defer)|asoc.*(failed|bound)' | tail -45
 echo 'END FACTORY REFERENCE'
} >/dev/report
while :; do cat /dev/report >/dev/ttyGS0; sleep 2; done
