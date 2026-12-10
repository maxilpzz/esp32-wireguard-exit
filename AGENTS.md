# esp32-wireguard-exit · notes for coding agents

ESP-IDF 5.4.1 firmware (C) for an ESP32-S3: a WireGuard client that dials out to a
server plus a SOCKS5 server inside the tunnel. Overview in README.md, threat model in
SECURITY.md, server side in docs/server.md.

- Build: `. ~/esp/esp-idf/export.sh` in each shell, then `idf.py build`. If you change
  `sdkconfig.defaults`, delete `sdkconfig` so it regenerates.
- `components/esp_wireguard/` is vendored third-party code (BSD-3). Keep changes
  minimal, mark them `PATCH esp32-wireguard-exit` and list them in its PATCHES.md.
  `.gitattributes` turns off whitespace checks there on purpose.
- Secrets (WiFi passwords, WireGuard private/preshared keys) are only ever typed by a
  person at the board's console, which doesn't echo them. Never put them in code,
  commits, logs, scripts or command arguments, and never print them.
- Don't add anything that listens on the host network (web UI, SSH, OTA) without the
  maintainer agreeing first, and keep the SOCKS5 destination filter and the
  `LWIP_HOOK_IP4_CANFORWARD` rule intact.
- Never touch eFuses, flash encryption or secure boot, and never erase NVS on someone's
  board, without explicit permission: those are irreversible or destroy the tunnel key.
