#!/usr/bin/env bash
# Sets up the server side on a Linux host with a public IP (any VPS): a WireGuard
# interface "wgexit" that only routes 10.66.0.2/32 to the board. Idempotent: run it
# again to change the board's public key. Private keys go to files (mode 600) and are
# never printed.
#
#   sudo scripts/server-setup.sh <board public key> [--psk]
#
# Then, on the board's console:  wg peer <server public key printed below>
#                                wg endpoint <server public IP or name>
#                                wg psk          (only with --psk; paste it once)
#                                wg apply
set -euo pipefail

PUB_BOARD="${1:-}"
USE_PSK="${2:-}"
IFACE=wgexit
PORT=51820
D=/etc/wireguard

if [[ $EUID -ne 0 ]]; then echo "Run it with sudo." >&2; exit 1; fi
if [[ ! "$PUB_BOARD" =~ ^[A-Za-z0-9+/]{43}=$ ]]; then
    echo "Usage: sudo $0 <board public key (wg pubkey)> [--psk]" >&2
    exit 1
fi
if ! command -v wg >/dev/null; then
    if command -v apt-get >/dev/null; then
        apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq wireguard-tools
    elif command -v dnf >/dev/null; then
        dnf install -y -q wireguard-tools
    else
        echo "Install wireguard-tools and run this again." >&2; exit 1
    fi
fi

install -d -m 700 "$D"
(umask 077; [[ -s "$D/$IFACE.key" ]] || wg genkey >"$D/$IFACE.key")
PSK_LINE=""
if [[ "$USE_PSK" == "--psk" ]]; then
    (umask 077; [[ -s "$D/$IFACE.psk" ]] || wg genpsk >"$D/$IFACE.psk")
    PSK_LINE="PostUp = wg set %i peer $PUB_BOARD preshared-key $D/$IFACE.psk"
fi

(umask 077; cat >"$D/$IFACE.conf" <<EOF
# esp32-wireguard-exit: one board, one route (10.66.0.2/32). Keys are loaded from files.
[Interface]
Address = 10.66.0.1/32
ListenPort = $PORT
PostUp = wg set %i private-key $D/$IFACE.key
$PSK_LINE

[Peer]
# To revoke the board: delete this block AND the preshared-key PostUp line above,
# then: systemctl restart wg-quick@$IFACE
PublicKey = $PUB_BOARD
AllowedIPs = 10.66.0.2/32
EOF
)

# Host firewall: accept UDP $PORT if iptables has a final REJECT/DROP in INPUT
# (e.g. Oracle Cloud images). Cloud security groups must be opened separately.
if command -v iptables >/dev/null && ! iptables -C INPUT -p udp --dport $PORT -j ACCEPT 2>/dev/null; then
    n=$(iptables -L INPUT --line-numbers | awk '$2=="REJECT" || $2=="DROP" {print $1; exit}')
    if [[ -n "$n" ]]; then
        iptables -I INPUT "$n" -p udp --dport $PORT -j ACCEPT
        echo "iptables: UDP $PORT accepted before rule $n (not persisted; save it with your distro's tool)."
    fi
fi

systemctl enable --now "wg-quick@$IFACE" >/dev/null 2>&1 || systemctl restart "wg-quick@$IFACE"
echo
echo "wg-quick@$IFACE: $(systemctl is-active wg-quick@$IFACE)"
echo "Server PUBLIC key (for 'wg peer' on the board):"
wg pubkey <"$D/$IFACE.key"
if [[ -n "$PSK_LINE" ]]; then
    echo "Preshared key: run 'sudo cat $D/$IFACE.psk' once and paste it at the board's 'wg psk' prompt."
fi
echo "Remember to allow UDP $PORT inbound in your cloud provider's firewall/security group."
