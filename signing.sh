#!/bin/bash
# Signing identity for Ardvark binaries.
# Uses the existing local "Noxium Local Signing" certificate (the keychain
# certificate keeps that name). It gives the app a stable designated
# requirement across rebuilds, so macOS keeps TCC permissions after rebuilds.
# Falls back to ad-hoc signing when the local certificate is missing.

ardvark_identity() {
    if security find-certificate -c "Noxium Local Signing" >/dev/null 2>&1; then
        printf '%s\n' "Noxium Local Signing"
    else
        printf '%s\n' "-"
        printf 'warning: "Noxium Local Signing" certificate not found; using ad-hoc signing (macOS permissions will reset on rebuilds)\n' >&2
    fi
}
