# Contributing

Issues and pull requests are welcome. A few rules keep the project safe for the
people whose networks it runs on.

## Building

Install [ESP-IDF v5.4.1](https://docs.espressif.com/projects/esp-idf/en/v5.4.1/esp32s3/get-started/index.html),
then in each shell:

```bash
. ~/esp/esp-idf/export.sh
```

```bash
idf.py build
```

If you change `sdkconfig.defaults`, delete `sdkconfig` so it is regenerated. The
`build` workflow compiles every push and pull request.

## Rules

- **Secrets never leave the board's console.** WiFi passwords and WireGuard
  private/preshared keys are typed by a person at the USB console, which doesn't echo
  them. Never put them in code, commits, logs, scripts or command arguments, and never
  print them, not even at debug level.
- **Nothing listens on the host network.** No web UI, SSH, OTA or other service on the
  uplink side without discussing it in an issue first. The SOCKS5 must stay bound to
  the tunnel IP.
- **Keep the filters.** The SOCKS5 destination filter (`main/socks.c`) and the
  `LWIP_HOOK_IP4_CANFORWARD` rule (`main/router.c`) are what keep the server away from
  the host network's LAN. Changes there need a clear explanation.
- **Vendored code stays minimal.** `components/esp_wireguard/` is third-party code
  (BSD-3-Clause). Keep changes small, mark them `PATCH esp32-wireguard-exit` and list
  them in its `PATCHES.md`. Whitespace checks are off there on purpose
  (`.gitattributes`), so it isn't reformatted.
- **Nothing irreversible by default.** Don't enable eFuses, flash encryption or secure
  boot, and don't erase NVS as part of a normal flow: those can't be undone or destroy
  the board's tunnel key.

## Security issues

Please report vulnerabilities privately, as described in [SECURITY.md](SECURITY.md).

## License

By contributing you agree that your contribution is licensed under the project's
[license](LICENSE) (PolyForm Noncommercial 1.0.0).
