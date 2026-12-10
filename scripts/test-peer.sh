#!/usr/bin/env bash
# LOCAL TEST WireGuard peer: plays the server's role on your own computer (macOS or
# Linux) so you can try the board on your LAN before deploying a server. It only adds
# a route to 10.66.0.2/32; the rest of your traffic is unchanged.
#
#   scripts/test-peer.sh up <board public key>   (needs sudo)
#   scripts/test-peer.sh down                    (needs sudo)
#   scripts/test-peer.sh check                   # public IP seen through the board
#
# This peer's private key is generated on first use in ~/.config/esp32-wireguard-exit
# (mode 600) and is never printed. Only the public key is shown, for 'wg peer'.
set -euo pipefail

DIR="$HOME/.config/esp32-wireguard-exit"
CONF="$DIR/wgexit.conf"
KEY="$DIR/private.key"
PORT=51820

ensure_key() {
    mkdir -p "$DIR"
    chmod 700 "$DIR"
    if [[ ! -s "$KEY" ]]; then
        (umask 077 && wg genkey >"$KEY")
    fi
    chmod 600 "$KEY"
}

lan_ip() {
    ipconfig getifaddr en0 2>/dev/null || hostname -I 2>/dev/null | awk '{print $1}' || true
}

case "${1:-}" in
up)
    pub="${2:-}"
    if [[ ! "$pub" =~ ^[A-Za-z0-9+/]{43}=$ ]]; then
        echo "Usage: $0 up <board public key (wg pubkey)>" >&2
        exit 1
    fi
    ensure_key
    umask 077
    cat >"$CONF" <<EOF
[Interface]
Address = 10.66.0.1/32
ListenPort = $PORT
PostUp = wg set %i private-key $KEY

[Peer]
PublicKey = $pub
AllowedIPs = 10.66.0.2/32
EOF
    sudo wg-quick up "$CONF"
    echo
    echo "Test peer listening on UDP $PORT. PUBLIC key for the board (wg peer):"
    wg pubkey <"$KEY"
    ip="$(lan_ip)"
    echo "Endpoint for the board (wg endpoint): ${ip:-<LAN IP of this computer>} $PORT"
    ;;
down)
    sudo wg-quick down "$CONF"
    ;;
check)
    echo -n "Public IP seen through the board: "
    curl -s --max-time 20 --socks5-hostname 10.66.0.2:1080 https://api.ipify.org
    echo
    ;;
*)
    sed -n '2,12p' "$0"
    exit 1
    ;;
esac
