#!/bin/sh
# Show kernel debug lines from work/serial.log that contain a tag, one per line
# (the log has no line breaks; entries start with "PID:").
#   klog.sh NAV:          klog.sh SERTUN: 20      (tag, last N lines; default 30)
HERE=$(cd "$(dirname "$0")" && pwd)
LOG=${SERIAL_LOG:-$HERE/../work/serial.log}
sed 's/PID:[0-9A-F]* TID:[0-9A-F]* /\n/g' "$LOG" | grep -a "$1" | tail -n "${2:-30}"
