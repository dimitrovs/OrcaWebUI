#!/usr/bin/env bash
set -Eeuo pipefail

puid="${PUID:-1000}"
pgid="${PGID:-1000}"

if [[ $(id -u) -eq 0 ]]; then
    if ! [[ "${puid}" =~ ^[0-9]+$ && "${pgid}" =~ ^[0-9]+$ ]]; then
        echo "PUID and PGID must be numeric." >&2
        exit 1
    fi

    if ! getent group "${pgid}" >/dev/null; then
        groupadd --gid "${pgid}" orcaweb
    fi
    if ! getent passwd "${puid}" >/dev/null; then
        useradd --no-create-home --home-dir /config --shell /bin/bash \
            --uid "${puid}" --gid "${pgid}" orcaweb
    fi

    if [[ -n "${TZ:-}" && -f "/usr/share/zoneinfo/${TZ}" ]]; then
        ln -snf "/usr/share/zoneinfo/${TZ}" /etc/localtime
        printf '%s\n' "${TZ}" > /etc/timezone
    fi

    mkdir -p \
        "${ORCA_WEB_DATA_DIR:-/config/orcaslicer-web}" \
        "${ORCA_WEB_DATA_DIR:-/config/orcaslicer-web}/mcp" \
        "${ORCA_WEB_BACKUP_DIR:-/config/orcaslicer-web/backups}" \
        /config/ssl \
        /config/nginx/client_temp \
        /config/nginx/proxy_temp \
        /config/nginx/fastcgi_temp \
        /config/nginx/uwsgi_temp \
        /config/nginx/scgi_temp
    chown -R "${puid}:${pgid}" /config
    if [[ "${ORCA_WEB_DATA_DIR:-/config/orcaslicer-web}" != /config* ]]; then
        chown -R "${puid}:${pgid}" "${ORCA_WEB_DATA_DIR}"
    fi
    if [[ "${ORCA_WEB_BACKUP_DIR:-/config/orcaslicer-web/backups}" != /config* ]]; then
        chown -R "${puid}:${pgid}" "${ORCA_WEB_BACKUP_DIR}"
    fi
fi

umask "${UMASK:-022}"
mkdir -p \
    "${ORCA_WEB_DATA_DIR:-/config/orcaslicer-web}" \
    "${ORCA_WEB_DATA_DIR:-/config/orcaslicer-web}/mcp" \
    "${ORCA_WEB_BACKUP_DIR:-/config/orcaslicer-web/backups}" \
    /config/ssl \
    /config/nginx/client_temp \
    /config/nginx/proxy_temp \
    /config/nginx/fastcgi_temp \
    /config/nginx/uwsgi_temp \
    /config/nginx/scgi_temp

as_puid() {
    if [[ $(id -u) -eq 0 && ( "${puid}" != "0" || "${pgid}" != "0" ) ]]; then
        exec setpriv --reuid="${puid}" --regid="${pgid}" --init-groups "$@"
    fi
    exec "$@"
}

if [[ $# -gt 0 && "$1" != --* ]]; then
    as_puid "$@"
fi

if [[ ! -s /config/ssl/cert.pem || ! -s /config/ssl/key.pem ]]; then
    openssl req -x509 -newkey rsa:2048 -sha256 -days 3650 -nodes \
        -keyout /config/ssl/key.pem \
        -out /config/ssl/cert.pem \
        -subj "/CN=${ORCA_WEB_TLS_CN:-orcaslicer.local}" \
        >/dev/null 2>&1
    chmod 0600 /config/ssl/key.pem
fi

if [[ -n "${CUSTOM_USER:-}" && -n "${PASSWORD:-}" ]]; then
    if [[ "${CUSTOM_USER}" == *:* || "${CUSTOM_USER}" == *$'\n'* ]]; then
        echo "CUSTOM_USER cannot contain ':' or a newline." >&2
        exit 1
    fi
    password_hash="$(printf '%s' "${PASSWORD}" | openssl passwd -apr1 -stdin)"
    printf '%s:%s\n' "${CUSTOM_USER}" "${password_hash}" > /config/nginx/htpasswd
    chmod 0600 /config/nginx/htpasswd
    cat > /config/nginx/auth.conf <<'EOF'
auth_basic "OrcaWebUI";
auth_basic_user_file /config/nginx/htpasswd;
EOF
else
    printf '# HTTP basic authentication disabled\n' > /config/nginx/auth.conf
fi

# Nginx keeps the container's root identity while only the web process drops
# to PUID/PGID. After a uid change, Nginx cannot reopen the root-owned stdout
# and stderr pipes behind /dev/stdout and /dev/stderr.
nginx_args=(-c /etc/nginx/orca-web.conf)
if [[ $(id -u) -eq 0 ]]; then
    # Keep workers on the explicitly requested root identity. Without this,
    # Nginx would switch them to the distribution account and lose access to
    # the PUID/PGID-owned temp directories and generated TLS key.
    nginx_args+=(-g 'daemon off; user root;')
else
    nginx_args+=(-g 'daemon off;')
fi
/usr/sbin/nginx "${nginx_args[@]}" &
nginx_pid=$!

orca_args=(
    --http-address=127.0.0.1
    --http-port=8080
    --threads="${ORCA_WEB_THREADS:-2}"
)
mcp_enabled="${ORCA_MCP_ENABLED:-1}"
if [[ "${mcp_enabled}" != "0" && "${mcp_enabled}" != "false" && "${mcp_enabled}" != "FALSE" ]]; then
    orca_args+=(--mcp --mcp-port="${ORCA_MCP_PORT:-13619}")
fi

as_puid /opt/orca-web/bin/OrcaSlicerWeb \
    "${orca_args[@]}" \
    "$@" &
orca_pid=$!

terminate() {
    trap - TERM INT
    kill -TERM "${orca_pid}" "${nginx_pid}" 2>/dev/null || true
    wait "${orca_pid}" 2>/dev/null || true
    wait "${nginx_pid}" 2>/dev/null || true
}
trap terminate TERM INT

set +e
wait -n "${orca_pid}" "${nginx_pid}"
status=$?
set -e
kill -TERM "${orca_pid}" "${nginx_pid}" 2>/dev/null || true
wait "${orca_pid}" 2>/dev/null || true
wait "${nginx_pid}" 2>/dev/null || true
exit "${status}"
