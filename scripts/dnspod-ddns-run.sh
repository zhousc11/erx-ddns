#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd "$(dirname "$0")" && pwd)
ENV_FILE=$SCRIPT_DIR/credential
BINARY=$SCRIPT_DIR/dnspod-ddns-prod

if [ ! -r "$ENV_FILE" ]; then
    echo "DDNS credential file is missing or unreadable: $ENV_FILE" >&2
    exit 1
fi
if [ ! -x "$BINARY" ]; then
    echo "DDNS binary is missing or not executable: $BINARY" >&2
    exit 1
fi

set -a
# This file must only be readable by its owner.
. "$ENV_FILE"
set +a

# Accept the local ~/.dnspod/credential field names without rewriting secrets.
if [ -z "${TENCENTCLOUD_SECRET_ID:-}" ] && [ -n "${secret_id:-}" ]; then
    TENCENTCLOUD_SECRET_ID=$secret_id
fi
if [ -z "${TENCENTCLOUD_SECRET_KEY:-}" ] && [ -n "${secret_key:-}" ]; then
    TENCENTCLOUD_SECRET_KEY=$secret_key
fi
export TENCENTCLOUD_SECRET_ID TENCENTCLOUD_SECRET_KEY
unset secret_id secret_key

exec "$BINARY" "$@"
