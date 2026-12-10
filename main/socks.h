#pragma once

/*
 * Minimal SOCKS5 server for the exit node.
 * - Listens only on the board's IP inside the WireGuard tunnel.
 * - Only accepts connections whose source is the server's tunnel IP.
 * - CONNECT (TCP) only, no authentication (the tunnel already authenticates), with DNS
 *   resolved on the board (socks5h): DNS also leaves through this network.
 * - Refuses private or local destinations so the host network's LAN can't be reached.
 */
void socks_start(const char *listen_ip, const char *allowed_peer_ip);
