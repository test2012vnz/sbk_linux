if test "${LOGNAME-}" = sbk-maint && test -d /data/maintenance; then
    HOME=/data/maintenance
    export HOME
    cd "$HOME"
fi
