#!/bin/sh
set -eu
. /usr/libexec/sbk-edge/auth-state.sh
sbk_auth_validate
while :; do
    if sbk_auth_ready; then
        unset hash salt empty
        sync
        printf '%s\n' 'SBK lab console ready. Login: sbk-maint (password you set on this board).'
        exit 0
    else
        status=$?
        test "$status" = 1 || exit "$status"
    fi
    unset hash salt empty
    printf '%s\n' 'SBK lab console enrollment for sbk-maint. No default password.'
    printf '%s\n' 'Enter a non-empty password twice. Input is hidden; SSH password login stays disabled.'
    if /bin/busybox passwd -a sha512 sbk-maint; then
        sbk_auth_validate
        if ! sbk_auth_ready; then
            printf '%s\n' 'Enrollment is not complete. Empty passwords are not accepted.'
        fi
    else
        printf '%s\n' 'Password was not changed; try again.'
    fi
done
