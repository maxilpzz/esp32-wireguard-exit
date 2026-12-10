# Server side

The server is any Linux host with a public IP: a small VPS is enough. It runs one
WireGuard interface (`wgexit`) that routes a single address, the board's tunnel IP
`10.66.0.2/32`. Nothing else on the server changes.

`scripts/server-setup.sh` does all of this. This page explains it and gives the manual
equivalent.

## Addresses

| | Default | Change with |
|---|---|---|
| Server, inside the tunnel | `10.66.0.1` | `wg ip` on the board + server config |
| Board, inside the tunnel | `10.66.0.2` | `wg ip` on the board + server config |
| WireGuard port (server, UDP) | `51820` | `wg endpoint <host> <port>` + `ListenPort` |
| SOCKS5 (board, tunnel IP only) | `1080` | `idf.py menuconfig` → *Exit node* |

Pick a /24 that doesn't collide with anything else on the server.

## Manual setup

1. Install the tools:

   ```bash
   sudo apt-get install wireguard-tools
   ```

2. Generate the server key straight into a file, never on screen:

   ```bash
   sudo sh -c 'umask 077; wg genkey > /etc/wireguard/wgexit.key'
   ```

   Optionally, a preshared key (extra symmetric layer):

   ```bash
   sudo sh -c 'umask 077; wg genpsk > /etc/wireguard/wgexit.psk'
   ```

3. Create `/etc/wireguard/wgexit.conf` (mode 600). Keys are loaded from files in
   `PostUp`, so the config itself holds no secrets:

   ```ini
   [Interface]
   Address = 10.66.0.1/32
   ListenPort = 51820
   PostUp = wg set %i private-key /etc/wireguard/wgexit.key
   # Only if you use a preshared key:
   #PostUp = wg set %i peer <BOARD_PUBLIC_KEY> preshared-key /etc/wireguard/wgexit.psk

   [Peer]
   PublicKey = <BOARD_PUBLIC_KEY>
   AllowedIPs = 10.66.0.2/32
   ```

   There is no `PersistentKeepalive` on this side: the board sends one every 25 s, which
   also keeps the house router's NAT mapping open.

4. Open UDP 51820 inbound:
   - in your **cloud provider's firewall / security group** (Oracle Cloud: the VCN
     Security List; AWS: the security group; Hetzner: the cloud firewall, if any);
   - in the **host firewall**, if it rejects by default. Some images (Oracle Cloud
     Ubuntu, for example) end `INPUT` with a `REJECT`; insert the rule before it and
     persist it:

     ```bash
     sudo iptables -I INPUT <position of the REJECT rule> -p udp --dport 51820 -j ACCEPT
     ```

5. Start it and enable it at boot:

   ```bash
   sudo systemctl enable --now wg-quick@wgexit
   ```

6. Print the server's public key for the board's `wg peer`:

   ```bash
   sudo sh -c 'wg pubkey < /etc/wireguard/wgexit.key'
   ```

   If you use a preshared key, show it once with `sudo cat /etc/wireguard/wgexit.psk`
   and paste it at the board's `wg psk` prompt (it isn't echoed there).

## Checks

```bash
sudo wg show wgexit
```

A `latest handshake` under 2 minutes old and an `endpoint` with the house's public IP
mean the tunnel is up. Then:

```bash
ping -c 3 10.66.0.2
```

```bash
curl --socks5-hostname 10.66.0.2:1080 https://api.ipify.org
```

The last one must print the house's public IP, not the server's.

## Several boards

Give each board its own tunnel IP (`wg ip 10.66.0.3 10.66.0.1` on the board) and add one
`[Peer]` per board with its own `AllowedIPs = 10.66.0.N/32`. Each board's SOCKS5 only
accepts `10.66.0.1`, so boards can't reach each other.

## Revoking a board

If a board is lost or stolen:

1. Delete its `[Peer]` block **and** its preshared-key `PostUp` line, if any. A leftover
   `PostUp` either re-adds the peer on every start or, if the psk file is gone, makes
   the interface fail.
2. Delete `wgexit.psk` if it was only used by that board.
3. Run `sudo systemctl restart wg-quick@wgexit`.
4. Tell the owner of that WiFi: the board held their password in plain text, so they
   may want to change it.

To re-enrol a board: `wg genkey YES` on it, then its new public key in a `[Peer]`.

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| No handshake, `tcpdump -ni any udp port 51820` on the server sees nothing | Cloud firewall / security group not open |
| `tcpdump` sees packets but no handshake | Host firewall rejecting, or wrong public key on either side |
| Handshake OK but `curl` through the SOCKS5 times out | Board's uplink has no internet, or the destination port isn't 80/443 (see *Exit node* in `menuconfig`) |
| SOCKS5 replies "not allowed" | Destination is private, CGNAT, link-local or the house's own subnet: refused by design |
| Board LED stays cyan | WiFi fine, no tunnel: check the board's `status`, its clock (SNTP needs UDP 123 out) and the endpoint |
