#!/bin/sh
set -e

BOARD_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CC="${HOST_DIR}/bin/arm-buildroot-linux-uclibcgnueabi-gcc"

if [ -x "${CC}" ]; then
  mkdir -p "${TARGET_DIR}/usr/local/bin"
  "${CC}" -std=c11 -O2 -Wall -Wextra -s -pthread \
    "${BOARD_DIR}/src/bmc-kvmd.c" -o "${TARGET_DIR}/usr/local/bin/bmc-kvmd"
  "${CC}" -std=c11 -O2 -Wall -Wextra -s \
    "${BOARD_DIR}/src/bmc-sold.c" -o "${TARGET_DIR}/usr/local/bin/bmc-sold"
  "${CC}" -std=c11 -O2 -Wall -Wextra -s \
    "${BOARD_DIR}/src/bmc-ipmid.c" -o "${TARGET_DIR}/usr/local/bin/bmc-ipmid"
  "${CC}" -std=c11 -O2 -Wall -Wextra -s \
    "${BOARD_DIR}/src/bmc-http-nbd.c" -o "${TARGET_DIR}/usr/local/bin/bmc-http-nbd"
fi

chmod +x "${TARGET_DIR}"/etc/init.d/S* 2>/dev/null || true
chmod +x "${TARGET_DIR}"/usr/local/bin/bmc-* 2>/dev/null || true
chmod +x "${TARGET_DIR}"/var/www/cgi-bin/* 2>/dev/null || true

# Expose bmc-* CLI tools on default /usr/bin PATH for non-interactive SSH
mkdir -p "${TARGET_DIR}/usr/bin"
for f in "${TARGET_DIR}"/usr/local/bin/bmc-*; do
  [ -e "$f" ] || continue
  bn=$(basename "$f")
  ln -sf "/usr/local/bin/${bn}" "${TARGET_DIR}/usr/bin/${bn}"
done

# Safety wrapper around /sbin/reboot to block BMC reboot while host is ON (C204 PCH SERR+ wedge guard)
rm -f "${TARGET_DIR}/sbin/reboot"
cat << 'EOF' > "${TARGET_DIR}/sbin/reboot"
#!/bin/sh
force_host_on=0
args=""
for a in "$@"; do
  case "$a" in
    --force-host-on) force_host_on=1 ;;
    *) args="$args $a" ;;
  esac
done
if [ "$force_host_on" != "1" ] && [ "${BMC_ALLOW_HOST_ON_REBOOT:-0}" != "1" ]; then
  g0=$(devmem 0xb8003020 32 2>/dev/null || echo "")
  if [ -n "$g0" ] && [ $(((g0 >> 11) & 1)) -eq 1 ]; then
    echo "REFUSING BMC REBOOT: host power is ON (gpio0.11=1)." >&2
    echo "Rebooting BMC while host mgag200 is active wedges C204 PCH standby (00:1e.0 SERR+)." >&2
    echo "Run 'bmc-power off' first, or pass --force-host-on to override." >&2
    exit 1
  fi
fi
exec /bin/busybox reboot $args
EOF
chmod 755 "${TARGET_DIR}/sbin/reboot"

if [ -d "${TARGET_DIR}/root/.ssh" ]; then
  chmod 700 "${TARGET_DIR}/root/.ssh"
  chmod 600 "${TARGET_DIR}/root/.ssh/authorized_keys" 2>/dev/null || true
fi
