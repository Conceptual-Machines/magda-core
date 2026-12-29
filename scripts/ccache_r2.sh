#!/usr/bin/env bash
# SPDX-FileCopyrightText: Conceptual Machines
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Moves the Linux ccache between .cache/ccache and the CI bucket in R2 (infra/sccache), so a
# cloud session does not compile from nothing. The cache only hits from the same checkout path,
# because debug info holds it: .github/workflows/cloud-ccache.yml builds where sessions check out.
#
# Usage: ccache_r2.sh pull|push
# Needs MAGDA_R2_ACCOUNT_ID, MAGDA_R2_BUCKET, MAGDA_R2_ACCESS_KEY_ID, MAGDA_R2_SECRET_ACCESS_KEY.
# Not AWS_*, which a cloud session sets for itself.
set -euo pipefail

action="${1:-}"
root="$(cd "$(dirname "$0")/.." && pwd)"
cache="$root/.cache"
object="ccache/linux-debug.tar"

for name in MAGDA_R2_ACCOUNT_ID MAGDA_R2_BUCKET MAGDA_R2_ACCESS_KEY_ID MAGDA_R2_SECRET_ACCESS_KEY; do
    if [ -z "${!name:-}" ]; then
        echo "$name is not set, so there is no shared ccache to $action." >&2
        exit 2
    fi
done
endpoint="${MAGDA_R2_ENDPOINT:-https://$MAGDA_R2_ACCOUNT_ID.r2.cloudflarestorage.com}"

case "$action" in
    pull)
        # The credentials go through stdin, not the command line, where ps would show them.
        mkdir -p "$cache"
        staged="$(mktemp -d "$cache/pull.XXXXXX")"
        trap 'rm -rf "$staged"' EXIT
        printf 'user = "%s:%s"\n' "$MAGDA_R2_ACCESS_KEY_ID" "$MAGDA_R2_SECRET_ACCESS_KEY" |
            curl -K - -fsS --retry 3 --aws-sigv4 "aws:amz:auto:s3" \
                "$endpoint/$MAGDA_R2_BUCKET/$object" | tar -xf - -C "$staged"
        if [ -e "$cache/ccache" ]; then
            cp -a --update=none "$staged/ccache/." "$cache/ccache/"
            # The hits depend on the compiler check the filling build used.
            if [ -f "$staged/ccache/ccache.conf" ]; then
                cp "$staged/ccache/ccache.conf" "$cache/ccache/"
            fi
        else
            mv "$staged/ccache" "$cache/ccache"
        fi
        du -sh "$cache/ccache"
        ;;
    push)
        # R2 rejects the trailing checksums newer AWS CLIs send by default.
        tar -cf - -C "$cache" ccache |
            AWS_ACCESS_KEY_ID="$MAGDA_R2_ACCESS_KEY_ID" \
                AWS_SECRET_ACCESS_KEY="$MAGDA_R2_SECRET_ACCESS_KEY" \
                AWS_DEFAULT_REGION=auto \
                AWS_REQUEST_CHECKSUM_CALCULATION=when_required \
                AWS_RESPONSE_CHECKSUM_VALIDATION=when_required \
                aws s3 cp - "s3://$MAGDA_R2_BUCKET/$object" --endpoint-url "$endpoint" \
                --expected-size 4000000000 --only-show-errors
        ;;
    *)
        echo "Usage: $0 pull|push" >&2
        exit 2
        ;;
esac
