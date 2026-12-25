#!/usr/bin/env bash
set -euo pipefail
if (( $# < 6 )); then
    echo "Usage: $0 JAMMY_ROOT REPO_ROOT BSP_ROOT SCRATCH_ROOT OUTPUT REPO_COMMIT [PREPARED_WORK] [--refresh-profile] [--rootfs-only --base-artifacts DIR]" >&2
    exit 2
fi
jammy=$(realpath -e -- "$1")
repo=$(realpath -e -- "$2")
bsp=$(realpath -e -- "$3")
scratch=$(realpath -m -- "$4")
output=$(realpath -m -- "$5")
commit="$6"
mkdir -p -- "$scratch" "$(dirname "$output")" "$scratch/.ccache"
test ! -e "$output"
test -f "$repo/packaging/buildroot/external.desc"
test -d "$jammy/usr"
prepared=()
shift 6
if (( $# )) && [[ "$1" != --* ]]; then
    prepared=(--prepared-work "$(realpath -e -- "$1")")
    shift
fi
while (( $# )); do
    case "$1" in
        --refresh-profile|--rootfs-only) prepared+=("$1"); shift ;;
        --base-artifacts|--lab-config|--lab-public-key)
            (( $# >= 2 ))
            prepared+=("$1" "$(realpath -e -- "$2")")
            shift 2 ;;
        *) echo "Unknown argument: $1" >&2; exit 2 ;;
    esac
done
common=(
    --unshare-user --unshare-pid --new-session --die-with-parent
    --uid "$(id -u)" --gid "$(id -g)"
    --ro-bind "$jammy" /
    --proc /proc --dev /dev --tmpfs /tmp
    --tmpfs /home --dir /home/build --tmpfs /mnt --tmpfs /var/tmp
    --ro-bind "$repo" "$repo" --ro-bind "$bsp" "$bsp"
    --bind "$scratch" "$scratch"
    --bind "$scratch/.ccache" /home/build/.buildroot-ccache
    --bind "$(dirname "$output")" "$(dirname "$output")"
    --ro-bind /etc/resolv.conf /etc/resolv.conf
    --setenv HOME /home/build --setenv CCACHE_DIR "$scratch/.ccache"
    --setenv LANG C.UTF-8 --setenv LC_ALL C.UTF-8
    --setenv PATH /usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
    --chdir "$scratch"
)
if ! bwrap "${common[@]}" dpkg-query -W > "$output-packages.tsv"; then
    printf 'build_exit=1\n'
    exit 1
fi
status=0
bwrap "${common[@]}" python3 "$repo/tools/boards/sbk-edge-horus/build_bsp.py" \
    --bsp "$bsp" build --profile sbk-dev --repo-root "$repo" \
    --source-cache "$repo/.cache/boards/sbk-edge-horus" \
    --scratch-root "$scratch" --output "$output" --repo-commit "$commit" \
    "${prepared[@]}" || status=$?
printf 'build_exit=%s\n' "$status"
exit "$status"
