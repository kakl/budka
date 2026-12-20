#!/bin/bash
# Nekonečná smyčka: počká na kameru, přehrává stream přes celou obrazovku (bez X),
# a když spojení spadne, zkusí to znovu.

[ -f /etc/default/esp32cam-viewer ] && . /etc/default/esp32cam-viewer
STREAM_URL="${STREAM_URL:-http://192.168.4.1:81/stream}"
CHECK_URL="${CHECK_URL:-http://192.168.4.1/capture}"
MPV_VO="${MPV_VO:-gpu}"
TTY="${TTY:-/dev/tty1}"
STATUS_OVERLAY="${STATUS_OVERLAY:-yes}"
STATUS_SCRIPT=/usr/local/share/esp32cam/esp32cam-status.lua

# WiFi rozhraní ke kameře (prázdné = první bezdrátové rozhraní)
if [ -z "$WIFI_IFACE" ]; then
    for i in /sys/class/net/*; do
        [ -d "$i/wireless" ] && { WIFI_IFACE=$(basename "$i"); break; }
    done
fi
REASSOC_AFTER="${REASSOC_AFTER:-20}"   # s nedostupnosti kamery, pak znovu připojit WiFi

# Ovladač USB WiFi se po výpadku někdy "zasekne": hlásí spojení, ale data neprochází.
# Pomůže vynutit nové připojení.
reassociate() {
    [ -n "$WIFI_IFACE" ] || return
    echo "Kamera nedostupná ${REASSOC_AFTER}+ s, znovu připojuji WiFi ($WIFI_IFACE)"
    wpa_cli -i "$WIFI_IFACE" reassociate > /dev/null 2>&1
    ip neigh flush dev "$WIFI_IFACE" 2>/dev/null
}

SCRIPT_OPTS=()
if [ "$STATUS_OVERLAY" = "yes" ] && [ -f "$STATUS_SCRIPT" ]; then
    SCRIPT_OPTS=(--script="$STATUS_SCRIPT")
fi

if [ "$MPV_VO" = "gpu" ]; then
    VO_OPTS=(--vo=gpu --gpu-context=drm)
else
    VO_OPTS=(--vo=drm)
fi

console() {   # zpráva na monitor, když zrovna neběží video
    {
        printf '\033[2J\033[H\n\n   %s\n\n' "$1"
        printf '   %s\n' "$(hostname)"
        ip -4 -o addr show | awk '$2 ~ /^(e|lan|wan)/ {sub("/.*","",$4); print "   " $2 ": " $4}'
        printf '   %s\n' "$(date '+%d.%m.%Y %H:%M')"
    } > "$TTY" 2>/dev/null
}

setterm --blank 0 --powerdown 0 --cursor off > "$TTY" 2>/dev/null

waiting=0
shown=0
down_since=$SECONDS
last_reassoc=0
while true; do
    if ! curl -s -o /dev/null --max-time 10 "$CHECK_URL"; then
        [ $waiting -eq 0 ] && down_since=$SECONDS
        if [ $((SECONDS - down_since)) -ge "$REASSOC_AFTER" ] && \
           [ $((SECONDS - last_reassoc)) -ge "$REASSOC_AFTER" ]; then
            reassociate
            last_reassoc=$SECONDS
        fi
        if [ $waiting -eq 0 ] || [ $((SECONDS - shown)) -ge 30 ]; then
            shown=$SECONDS
            console "Čekám na kameru ($STREAM_URL)..."
            [ $waiting -eq 0 ] && echo "Kamera nedostupná, čekám..."
            waiting=1
        fi
        sleep 2
        continue
    fi
    waiting=0
    echo "Kamera dostupná, spouštím přehrávání"

    # shellcheck disable=SC2086
    mpv "${VO_OPTS[@]}" \
        --fs --keepaspect=yes --no-audio --osc=no --osd-level=0 \
        --no-input-default-bindings --input-terminal=no --really-quiet \
        --untimed --cache=no --demuxer-readahead-secs=0 --ytdl=no \
        --demuxer-lavf-o=fflags=+nobuffer,rw_timeout=15000000 \
        --demuxer-lavf-probesize=32 --demuxer-lavf-analyzeduration=0.1 \
        --network-timeout=15 \
        "${SCRIPT_OPTS[@]}" \
        $MPV_EXTRA \
        "$STREAM_URL" < /dev/null

    echo "mpv skončil (kód $?), restart za 2 s"
    console "Spojení s kamerou přerušeno, obnovuji..."
    sleep 2
done
