#!/bin/bash
# devonn-build.sh NAME [EXTRA_BOOT_ARGS...]: build the devonn kernel + boot image under a lock, save it as
# out/target/product/devonn/boot-NAME.img/.json. Prints the sha256 or the first compiler errors.
S=${SCRATCH:-/tmp/mios-scratch}
NAME=$1; shift; EXTRA="mp_ufsrw=1 mp_rootrw=1 mp_uexc=1 mp_ufsstat=1 $*"
# a lock whose holder died is taken over (the holder writes its pid into it)
until mkdir $S/locks/build 2>/dev/null; do
	pid=$(cat $S/locks/build/pid 2>/dev/null)
	if [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then rm -rf $S/locks/build; continue; fi
	sleep 5
done
echo $$ > $S/locks/build/pid
trap 'rm -rf $S/locks/build' EXIT
cd ~/open-mapple
log=$S/build-$NAME.log
bash -c ". build/envsetup.sh >/dev/null && lunch mapple_devonn-userdebug >/dev/null && mka kernel shim adt payload bootimage ANDROID_BOOT=$HOME/open-mapple/stock/boot.img CMDLINE_EXTRA=\"$EXTRA\"" > $log 2>&1
rc=$?
if [ $rc != 0 ]; then echo "BUILD FAILED (log $log)"; grep -E "error:|Error " $log | head -15; exit 1; fi
O=out/target/product/devonn
cp $O/boot.img $O/boot-$NAME.img; cp $O/boot.json $O/boot-$NAME.json
echo "built $O/boot-$NAME.img $(shasum -a 256 $O/boot-$NAME.img | cut -c1-16) cmdline: $(cat $O/cmdline | tr ' ' '\n' | grep -v '=0$' | tr '\n' ' ' | cut -c1-300)"
