#!/bin/sh
# Dung: ./run_tests.sh [module.ko] [so_giay_stress]
cd "$(dirname "$0")" || exit 1
MOD=${1:-./sbpipe.ko}
SECS=${2:-60}
FAIL=0

dmesg -c > /dev/null
insmod "$MOD" || exit 1
sleep 1

./test_sbpipe "$SECS" || FAIL=1

# TC11: rmmod khi con file mo phai bi tu choi (kiem tra bang /proc/modules,
# vi rmmod cua busybox co the tra ve 0 du khong go duoc)
exec 3> /dev/sbpipe0
rmmod sbpipe 2>/dev/null
if grep -q '^sbpipe ' /proc/modules; then
	exec 3>&-
	rmmod sbpipe 2>/dev/null
	if ! grep -q '^sbpipe ' /proc/modules && [ ! -e /dev/sbpipe0 ] \
	   && [ ! -e /dev/sbpipe1 ]; then
		echo "TC11 PASS"
	else
		echo "TC11 FAIL (khong go duoc sau khi dong file)"; FAIL=1
	fi
else
	exec 3>&-
	echo "TC11 FAIL (go duoc khi con file mo)"; FAIL=1
fi

# TC15: dmesg khong co loi
echo "===== dmesg ====="
dmesg
echo "================="
if dmesg | grep -E "WARNING|BUG|Oops|KASAN|possible circular|sleeping function|Call trace" > /dev/null; then
	echo "TC15 FAIL"; FAIL=1
else
	echo "TC15 PASS"
fi

[ $FAIL -eq 0 ] && echo "KET QUA: TAT CA DAT" || echo "KET QUA: CO TEST FAIL"
exit $FAIL
