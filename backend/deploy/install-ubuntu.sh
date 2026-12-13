#!/usr/bin/env bash
set -Eeuo pipefail

if [[ "${EUID}" -ne 0 ]]; then
  echo 'Run this installer as root (the manual SSH deployment uses passwordless sudo).' >&2
  exit 1
fi
if [[ "$#" -ne 2 ]]; then
  echo 'Usage: install-ubuntu.sh <deploy-user> <api-domain>' >&2
  exit 2
fi

deploy_user="$1"
api_domain="$2"
if [[ ! "$deploy_user" =~ ^[a-z_][a-z0-9_-]*$ ]]; then
  echo 'Deploy user name has an unexpected format.' >&2
  exit 2
fi
if [[ ! "$api_domain" =~ ^[A-Za-z0-9.-]+$ || "$api_domain" != *.* ]]; then
  echo 'API URL must resolve to a DNS name for HTTPS certificate issuance.' >&2
  exit 2
fi
if ! id "$deploy_user" >/dev/null 2>&1; then
  echo 'The SSH deploy user does not exist on this server.' >&2
  exit 1
fi

staging_dir=/tmp/knightforge-api-deploy
app_dir=/opt/knight-forge-api
data_dir=/var/lib/knight-forge-api
service_name=knightforge-api

test -s "$staging_dir/backend.tar.gz"
test -s "$staging_dir/knightforge-api.env"

export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y ca-certificates curl build-essential python3 nginx certbot python3-certbot-nginx

node_is_new_enough() {
  command -v node >/dev/null 2>&1 || return 1
  node -e 'const [major, minor] = process.versions.node.split(".").map(Number); process.exit(major > 24 || (major === 24 && minor >= 12) ? 0 : 1)'
}

if ! node_is_new_enough; then
  curl -fsSL https://deb.nodesource.com/setup_24.x -o /tmp/knightforge-nodesource-setup.sh
  bash /tmp/knightforge-nodesource-setup.sh
  apt-get install -y nodejs
fi
if ! node_is_new_enough; then
  echo 'Node.js 24.12 or newer could not be installed.' >&2
  exit 1
fi

node_bin="$(command -v node)"
deploy_group="$(id -gn "$deploy_user")"
deploy_home="$(getent passwd "$deploy_user" | cut -d: -f6)"
if [[ -z "$deploy_home" ]]; then
  echo 'Could not determine the deploy user home directory.' >&2
  exit 1
fi
install -d -o "$deploy_user" -g "$deploy_group" "$app_dir" "$data_dir"
find "$app_dir" -mindepth 1 -maxdepth 1 -exec rm -rf -- {} +
tar -xzf "$staging_dir/backend.tar.gz" -C "$app_dir" --strip-components=1
chown -R "$deploy_user:$deploy_group" "$app_dir"
chown "$deploy_user:$deploy_group" "$data_dir"
install -o root -g "$deploy_group" -m 0640 "$staging_dir/knightforge-api.env" /etc/knightforge-api.env

runuser -u "$deploy_user" -- env HOME="$deploy_home" npm --prefix "$app_dir" ci --omit=dev

cat > "/etc/systemd/system/${service_name}.service" <<UNIT
[Unit]
Description=Knight Forge personal API
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
User=${deploy_user}
Group=${deploy_group}
WorkingDirectory=${app_dir}
EnvironmentFile=/etc/knightforge-api.env
ExecStart=${node_bin} ${app_dir}/src/server.mjs
Restart=on-failure
RestartSec=3
NoNewPrivileges=true
PrivateTmp=true
ProtectSystem=full
ReadWritePaths=${data_dir}

[Install]
WantedBy=multi-user.target
UNIT

cat > /etc/nginx/sites-available/knightforge-api <<NGINX
server {
    listen 80;
    listen [::]:80;
    server_name ${api_domain};

    client_max_body_size 600k;

    location / {
        proxy_pass http://127.0.0.1:8080;
        proxy_http_version 1.1;
        proxy_set_header Host \$host;
        proxy_set_header X-Real-IP \$remote_addr;
        proxy_set_header X-Forwarded-For \$proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto \$scheme;
    }
}
NGINX
ln -sfn /etc/nginx/sites-available/knightforge-api /etc/nginx/sites-enabled/knightforge-api
nginx -t
systemctl daemon-reload
systemctl enable "$service_name"
systemctl restart "$service_name"
systemctl enable --now nginx
systemctl reload nginx

if command -v ufw >/dev/null 2>&1 && ufw status 2>/dev/null | grep -q 'Status: active'; then
  ufw allow 80/tcp
  ufw allow 443/tcp
fi

curl -fsS http://127.0.0.1:8080/healthz >/dev/null
certbot --nginx --non-interactive --agree-tos --register-unsafely-without-email --redirect -d "$api_domain"
nginx -t
systemctl reload nginx
systemctl is-active --quiet "$service_name"
rm -rf "$staging_dir"
echo 'Knight Forge API installed and systemd service is active.'
