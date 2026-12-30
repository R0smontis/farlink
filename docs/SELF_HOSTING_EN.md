# Self-hosting

[Back to README](../README.md) · [中文](SELF_HOSTING.md)

Signaling and TURN deployment are maintained in [CrossDesk Server](https://github.com/kunkundi/crossdesk-server). Use matching server configuration files from the same release. This guide focuses on deployment entry points and the current client UI.

Farlink requires a configured signaling server for Device ID connections. Configure both ends with the same address and port. Update the server before upgrading clients that require device identity authentication.

### IPv6 discovery on the Farlink signaling server

When using the [Go server in this repository](../server/cmd/farlink-server), add `ipv6_stun_urls` to the JSON configuration. Replace this example with a trusted IPv6-capable STUN host and port.

```json
{
  "ipv6_stun_urls": ["stun:stun.example.org:3478"]
}
```

The server looks up AAAA records in the background every five minutes and appends up to two IPv6 addresses within the eight-endpoint STUN limit. A cached result expires after 15 minutes. This helps clients behind NAT66 when LAN DNS omits AAAA records. Clients still need IPv6 connectivity. Omit the option to disable the extra lookups.

Direct-only clients may use a temporary TURN path for the handshake and authenticated connectivity checks. Application traffic waits for a direct ICE pair.

## 1. Deploy the server

These steps target a Linux server with Docker Engine and the Compose plugin installed. Confirm that `docker compose version` works. The current Compose deployment uses host networking and runs signaling and Coturn separately.

A low-bandwidth VPS can host signaling and STUN for remote access. A direct connection carries video and audio between the two devices. To keep media off your server, select **Settings → Advanced → Device ID connections → Direct only** on both clients. If you enable TURN fallback, sessions that use the relay share the VPS uplink. LAN IP connections work independently of the VPS.

Follow the [server deployment guide](https://github.com/kunkundi/crossdesk-server#运行服务). Download `compose.yaml` and `env.example` from its [Releases](https://github.com/kunkundi/crossdesk-server/releases) into one directory and run there:

```bash
cp env.example .env
```

Edit `.env` and complete these values before starting the services. [v1.1.43 environment example](https://github.com/kunkundi/crossdesk-server/blob/v1.1.43/.env.example)

| Variable | Value |
| --- | --- |
| `CROSSDESK_IMAGE` | A fixed release tag matching the configuration |
| `EXTERNAL_IP` / `INTERNAL_IP` | Your actual public / private server IPs |
| `CROSSDESK_SERVER_PORT` | Signaling port, e.g. `9099` |
| `COTURN_PORT` | Relay port, e.g. `3478` |
| `MIN_PORT` / `MAX_PORT` | TURN media port range |
| `COTURN_AUTH_SECRET` | Secret shared by signaling and Coturn; never enter it in clients |
| `COTURN_STATELESS_NONCE_SECRET` | A separately generated, persistent nonce secret |
| `CROSSDESK_DATA_DIR` / `CROSSDESK_LOG_DIR` | Persistent data, certificate, and log locations |

Generate each secret separately with `openssl rand -hex 32`. Allow signaling TCP, relay TCP/UDP, and the selected media UDP range through the firewall and cloud security group. [v1.1.43 Compose file](https://github.com/kunkundi/crossdesk-server/blob/v1.1.43/compose.yaml)

After saving the configuration, validate it and start the services:

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d
sudo docker compose ps
```

<a id="long-id-passwords"></a>

### Set longer ID passwords on a self-hosted server

The CrossDesk Server v1.1.43 ID login and join handlers can verify a longer password already on record. The stock password-change handler accepts six characters only. This patch enables setting passwords of 6–64 printable ASCII characters. Spaces count, and `@` and all-space passwords are invalid. Device authentication, rate limits, and Argon2id password storage use the existing schema. [v1.1.43 source](https://github.com/kunkundi/crossdesk-server/tree/v1.1.43) · [Long password patch](crossdesk-server-v1.1.43-long-passwords.patch)

Install the upstream build dependencies on Ubuntu 22.04 amd64. From the v1.1.43 source root, apply the patch, run the signaling test, and build a local image. [Upstream build guide](https://github.com/kunkundi/crossdesk-server/blob/v1.1.43/docs/DEPLOYMENT_EN.md#build)

```bash
git apply --check /path/to/crossdesk-server-v1.1.43-long-passwords.patch
git apply /path/to/crossdesk-server-v1.1.43-long-passwords.patch
xmake f -c -m release -y
xmake b -y signal_negotiation_test
xmake r signal_negotiation_test
xmake b -y crossdesk_server
install -Dm755 build/linux/x86_64/release/crossdesk_server dist/crossdesk_server
sudo docker build -f docker/dockerfile -t crossdesk-server:v1.1.43-long-passwords .
```

Back up existing persistent data and keep the existing certificates and ports. In the deployment directory, set `CROSSDESK_IMAGE=crossdesk-server:v1.1.43-long-passwords` in `.env`, run `sudo docker compose config -q`, and run `sudo docker compose up -d --pull never`. Update both clients, then change the password in ID mode on the host. The client publishes the new password after server confirmation. For signaling services managed by someone else, the operator determines the supported password length.


## 2. Configure desktop clients

For a self-signed deployment, complete the [certificate trust steps](#3-trust-the-tls-certificate) on both clients before checking their connection status.

**Quick setup (Flutter desktop, first use).** Use the Farlink server CLI to print an address for both clients. It does not contact or start a server. Give it the WebSocket URL the clients will actually use. For example, a reverse proxy serving `/edge/farlink/` on port 443:

```sh
farlink-server bind-link --endpoint 'wss://signal.example.com/edge/farlink/'
```

This prints `wss://signal.example.com:443/edge/farlink/`. Omitting the port selects 443; include it explicitly if the clients connect directly on 9099. Keep the proxy path's case and trailing slash: `/edge/farlink` and `/edge/farlink/` may route differently.

On both clients, open **Settings → Network** and choose **Paste binding address** (粘贴绑定地址). Verify the host, port, and path before confirming. The link carries no invite, password, or certificate, and confirming it does not start a remote desktop session. Quick binding will not overwrite an existing server configuration; use manual settings to change that server. Older clients that accept secure URLs can paste the complete address into **Server Address**; the URL's port takes precedence. No server upgrade is needed to use the address, and normal certificate checks still apply.

1. Disconnect existing sessions and open **☰ → Settings**.
2. Scroll down and click **Edit** in the **Self-Hosted Config** row.
3. Enter **Server Address** and **Signal Service Port**, then confirm. The address accepts a hostname or IP (such as `my-server.example.com`), a signaling path (such as `my-server.example.com/signal-path`), or an `https://` / `wss://` URL. An explicit URL port takes precedence; otherwise the separate signaling port is used. Connections always use WSS. Paths must be routed to the signaling WebSocket service by your reverse proxy; an ordinary web page is not a signaling endpoint.
4. Enable the switch beside **Self-Hosted Config**, then click **Save** in the parent settings window.
5. Configure both the controller and host this way. Once both report a server connection, connect using the host's currently displayed ID.

<p align="center">
  <img src="images/desktop-self-hosted-en.png" width="720" alt="Current Slint self-hosting dialog for server address and signaling port" />
</p>

Recheck the device ID after changing servers. Device identities belong to their server; do not assume an old ID carries over.

### Proxy settings and TUN adapters

On desktop, select **Settings → Network → Proxy settings → No proxy** to exclude detected TUN adapters from signaling, account sync, certificate checks, update downloads and device ID connections. Configure the controller and host separately. Existing sessions keep their current route. Select **System proxy** or **Manual proxy** to leave interface selection to the OS.

This setting leaves system routes and DNS configuration unchanged. The device ID connection policy still controls whether TURN relays are allowed. If the server is reachable only through a VPN or DNS returns only synthetic proxy addresses (Fake-IP), check name resolution or use the system proxy. Farlink will not fall back to a detected tunnel when no eligible direct interface is available.

## 3. Trust the TLS certificate

The signaling certificate must cover the configured hostname/IP and be trusted by the client OS. For a public CA certificate, configure the server's certificate chain as instructed by the server project. For a self-signed deployment, trust the root certificate belonging to your own server.

The default certificate generator includes only `EXTERNAL_IP` in the certificate's subject alternative name. Use that IP in the client, or supply a certificate covering your custom domain. The startup script reuses existing certificates across image upgrades and IP changes in `.env`. If iOS rejects a 3650-day server certificate from the old generator, replace it and trust the new root on each device. [Server certificate replacement steps](https://github.com/kunkundi/crossdesk-server/blob/HEAD/docs/DEPLOYMENT_EN.md#certificate-rotation)

Default certificates are stored in the data directory's `certs/` folder. Copy your server's `<your-server-hostname>_root.crt` to the client and run the relevant command. Do not trust a root certificate from an unknown source.

**Windows — administrator PowerShell:**

```powershell
certutil -addstore "Root" "C:\path\to\your-server_root.crt"
```

**Ubuntu / Debian:**

```bash
sudo cp /path/to/your-server_root.crt /usr/local/share/ca-certificates/
sudo update-ca-certificates
```

**macOS:**

```bash
sudo security add-trusted-cert -d -r trustRoot \
  -k /Library/Keychains/System.keychain /path/to/your-server_root.crt
```

Reopen the client afterwards. Self-signed certificates still support encryption; correct root trust and hostname verification are required.

## 4. Web and iOS

- **Web:** configure your signaling endpoint following the [Web Client project](https://github.com/kunkundi/crossdesk-web-client). The browser must trust its certificate; do not disable TLS verification to work around certificate errors.
- **iOS:** enter the signaling host, signaling port, and STUN/TURN port under **Settings → Server**, then apply. After manually installing the root certificate profile, open **Settings → General → About → Certificate Trust Settings** on the device and enable full trust for that root.

## Troubleshooting order

- **Server disconnected / TLS error:** check the host, signaling port, certificate dates, certificate hostname, and root trust.
- **WebSocket handshake returns 404 or 502:** For a 404, check that the reverse proxy matches the full path, including any trailing slash. For a 502, check that the proxy can reach the upstream signaling service. If the client-facing host, port, and path are unchanged, a service restart does not require binding again.
- **Server connected, device offline:** confirm both clients use the same server, keep the host running, and copy its current ID again.
- **P2P failed:** check the relay setting, Coturn status, relay/media ports, and compatibility between client and server versions.
- **Environment changes ignored:** run `sudo docker compose up -d` from the configuration directory. Restarting existing containers alone does not apply changed environment variables.

See the [server maintenance documentation](https://github.com/kunkundi/crossdesk-server) for logs, backups, and migration.
