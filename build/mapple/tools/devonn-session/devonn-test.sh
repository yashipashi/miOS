#!/bin/bash
# devonn-test.sh NAME SECONDS [LINK_COMMAND ...]: under the phone lock, boot out/target/product/devonn/boot-NAME.img,
# wait for the USB link, send each LINK_COMMAND (phone commands from `help`, e.g. "wifi status", "peek 0x... 4",
# "run /bin/ps -A"; "wait N" pauses N seconds, e.g. until userland and mappled are up), then wait SECONDS more. Prints the path of this boot's full log and the command replies.
# The phone stays running that image afterwards. A panic returns it to START by itself (mp_panicfb=30).
S=${SCRATCH:-/tmp/mios-scratch}
NAME=$1; SECS=$2; shift 2
# a lock whose holder died is taken over (the holder writes its pid into it)
until mkdir $S/locks/phone 2>/dev/null; do
	pid=$(cat $S/locks/phone/pid 2>/dev/null)
	if [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then rm -rf $S/locks/phone; continue; fi
	sleep 10
done
echo $$ > $S/locks/phone/pid
trap 'rm -rf $S/locks/phone' EXIT
O=out/target/product/devonn
$S/reboot-into.sh $O/boot-$NAME.img $O/boot-$NAME.json $NAME || { echo "boot failed"; exit 1; }
L=~/open-mapple/$(cat $S/usblog.path)
for i in $(seq 1 30); do [ -s $S/linkout.txt ] || grep -q "connected" $S/linkd.err 2>/dev/null && break; sleep 2; done
for c in "$@"; do case "$c" in "wait "*) sleep ${c#wait };; *) echo "$c" > $S/linkin; sleep 4;; esac; done
sleep $SECS
echo "== log: $L ($(wc -l < $L) lines)"
echo "== replies:"; cat $S/linkout.txt
if fastboot devices | grep -q fastboot; then echo "== phone is back at START (panic?): the log's last lines:"; tail -30 $L; fi
