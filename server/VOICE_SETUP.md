# Knight Forge voice chat (Android + self-hosted coturn)

Knight Forge keeps chess on its existing HTTPS API. Voice signaling is authenticated by the current match token and only returns the other seat's SDP/ICE messages. Audio travels over WebRTC and is protected by DTLS-SRTP; the C game server does not carry audio. The microphone starts muted. The player must tap the in-match voice control and grant Android's microphone permission before sending audio. Tapping again, backgrounding the app, leaving the room, or closing the app mutes/stops the local audio track. Voice setup/relay failures do not disable chess.

The client uses coturn for STUN and TURN. Direct peer-to-peer media may be selected when NAT allows it; coturn TURN relay candidates are available when a relay is needed. TURN is not a substitute for the cloud firewall rules below.

## 1. Install coturn and build the updated C backend

The HTTPS health endpoint can stay on `https://137.23.35.185`; Caddy continues proxying to the loopback backend on port 8080. The server binary must be rebuilt/restarted from the voice-enabled source, otherwise `/api/voice/*` returns 404 and chess will continue without voice.

On the Ubuntu VM:

```sh
sudo apt-get update
sudo apt-get install -y build-essential libssl-dev coturn openssl
cd ~/Knight-Forge
make -C server clean
make -C server
```

The C server links OpenSSL `libcrypto` to create coturn's time-limited REST credentials. `libssl-dev` is needed to build it. Keep the backend bound to `127.0.0.1:8080` behind Caddy as before.

## 2. Configure coturn

Edit `/etc/turnserver.conf` using [`coturn/turnserver.conf.example`](coturn/turnserver.conf.example). The example uses this VM's observed addresses (`137.23.35.185` public and `10.0.1.18` private); verify the VM still has those addresses before using it. If either changed, update `listening-ip`, `relay-ip`, and `external-ip` accordingly. Keep `external-ip` in `public/private` form when the VM is behind cloud NAT.

Generate a long random secret on the VM, for example:

```sh
openssl rand -hex 32
```

Put that same value in coturn's `static-auth-secret` and the backend's `CHESS_TURN_SECRET`. Do not commit the secret, put it in the Android app, or send it in chat. The backend requires at least 32 characters and gives each authenticated seat a distinct, 24-hour TURN username/password pair.

For Debian/Ubuntu packages that gate the service, set `TURNSERVER_ENABLED=1` in `/etc/default/coturn`, then start it:

```sh
sudo systemctl enable --now coturn
sudo systemctl status coturn --no-pager
sudo journalctl -u coturn -n 50 --no-pager
```

The example listens on UDP/TCP 3478 and allocates UDP relays from 49160 through 49200. Optional TLS on TCP 5349 is commented out; enable it only after configuring coturn with a certificate and private key.

## 3. Open both cloud and VM firewalls

The cloud ingress rules previously shared for this VM covered TCP 22, 80, 443, and 3389. Add rules to the active VNIC's NSG/security list (and the subnet list if it also filters ingress):

| Protocol | Destination port(s) | Purpose |
|---|---:|---|
| UDP | 3478 | STUN/TURN listener and preferred TURN transport |
| TCP | 3478 | TURN fallback |
| UDP | 49160–49200 | Relayed WebRTC media |
| TCP | 5349 | Optional TURN-over-TLS listener, only if configured |

Allow sources from `0.0.0.0/0` for public players. For IPv6 clients, add matching IPv6 rules only if the VM has working IPv6 and coturn is configured for it. Apply corresponding INPUT rules on Ubuntu; UFW was not installed on this VM, so one example with the already-used `iptables`/`netfilter-persistent` approach is:

```sh
sudo iptables -I INPUT 1 -p udp --dport 3478 -j ACCEPT
sudo iptables -I INPUT 1 -p tcp --dport 3478 -j ACCEPT
sudo iptables -I INPUT 1 -p udp --dport 49160:49200 -j ACCEPT
# Only when coturn TLS on 5349 is enabled:
sudo iptables -I INPUT 1 -p tcp --dport 5349 -j ACCEPT
sudo netfilter-persistent save
```

Make sure coturn is allowed to send UDP relay traffic out as well; some cloud policies also require explicit egress rules. Opening only TCP 443 is not enough for TURN media.

## 4. Supply TURN settings to the backend

Set these environment variables in the existing backend service. For systemd, one option is a root-owned environment file referenced by the unit with `EnvironmentFile=/etc/knightforge/voice.env`; do not put the secret in the repository:

```ini
CHESS_STUN_URI=stun:137.23.35.185:3478
CHESS_TURN_URIS=turn:137.23.35.185:3478?transport=udp,turn:137.23.35.185:3478?transport=tcp
CHESS_TURN_SECRET=<the same random secret configured in coturn>
```

Create the environment file with restrictive permissions (`sudo install -d -m 700 /etc/knightforge`, then `sudoedit /etc/knightforge/voice.env`, then `sudo chmod 600 /etc/knightforge/voice.env`). Restart the existing Knight Forge service after adding the `EnvironmentFile` line. If the backend is launched manually instead, export the three values in its private service shell before starting it.

The example assumes the app's base URL remains `https://137.23.35.185` and coturn is reachable at the same public IP. To add TURN-over-TLS after enabling coturn TLS and opening TCP 5349, append `,turns:137.23.35.185:5349?transport=tcp` to `CHESS_TURN_URIS`. Restart both coturn and the Knight Forge backend after configuration changes.

## 5. Verify on two Android devices

1. Install the updated Android build and deploy the updated backend. Create/join a match; chess should work even if coturn is stopped.
2. Confirm each match shows the voice control as muted while connecting or ready. Tap it on one device, grant the Android permission, and verify the status changes to live/connected and the other player hears audio; tap again and confirm the local mic is muted. Repeat in the opposite direction.
3. Test on different networks (for example, Wi-Fi versus mobile data), not just two devices on one LAN. This exercises TURN fallback. If voice is unavailable but moves still sync, check `coturn` logs, the cloud ingress rules, relay UDP range, the `external-ip` mapping, and that the backend/coturn secrets match exactly.

WebRTC media encryption is negotiated by WebRTC itself; the HTTPS server protects signaling in transit. Do not disable certificate verification or use raw audio sockets.
