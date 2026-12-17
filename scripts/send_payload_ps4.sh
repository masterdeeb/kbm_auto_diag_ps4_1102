#!/usr/bin/env bash
set -euo pipefail

PS4_IP="${1:-192.168.1.50}"
BIN_PORT="${2:-9090}"
PAYLOAD="kbm_auto_diag.bin"

if [[ ! -f "$PAYLOAD" ]]; then
  echo "ERROR: $PAYLOAD not found!"
  exit 1
fi

python3 - "$PS4_IP" "$BIN_PORT" "$PAYLOAD" << 'PYEOF'
import socket, sys
ip, port, path = sys.argv[1], int(sys.argv[2]), sys.argv[3]
data = open(path, 'rb').read()
with socket.create_connection((ip, port), timeout=10) as s:
    s.sendall(data)
print("Sent kbm_auto_diag.bin (" + str(len(data)) + " bytes). Output: /data/kbm_diag/diag_report.ini")
PYEOF
