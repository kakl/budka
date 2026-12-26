#!/bin/bash
# Nekonečná smyčka: počká na kameru, přehrává stream přes celou obrazovku (bez X),
# a když spojení spadne, zkusí to znovu.

[ -f /etc/default/esp32cam-viewer ] && . /etc/default/esp32cam-viewer
STREAM_URL="${STREAM_URL:-http://192.168.4.1:81/stream}"
CHECK_URL="${CHECK_URL:-http://192.168.4.1/status}"
CAM_HOST="${CHECK_URL#*://}"; CAM_HOST="${CAM_HOST%%[:/]*}"
MPV_VO="${MPV_VO:-gpu}"
TTY="${TTY:-/dev/tty1}"
STATUS_OVERLAY="${STATUS_OVERLAY:-yes}"
STATUS_SCRIPT=/usr/local/share/esp32cam/esp32cam-status.lua

REASSOC_AFTER="${REASSOC_AFTER:-20}"      # s bez odpovědi kamery, pak jednou znovu připojit WiFi
RELOAD_AFTER="${RELOAD_AFTER:-20}"        # s po neúspěšném připojení, pak znovu načíst ovladač
RELOAD_INTERVAL="${RELOAD_INTERVAL:-180}" # s mezi dalšími načteními ovladače (kamera může být vypnutá)

WIFI_DRIVER=""

DEBUG_LOG="${DEBUG_LOG:-no}"              # yes = psát do logu (jen pro ladění, šetří SD kartu)

log() { [ "$DEBUG_LOG" = "yes" ] && echo "$*"; return 0; }

# Zjistí WiFi rozhraní (prázdné WIFI_IFACE = první bezdrátové) a jeho ovladač. Volá se
# opakovaně: rozhraní může při startu chybět a při načítání ovladače na chvíli zmizí.
find_wifi() {
    local i m
    if [ -z "$WIFI_IFACE" ]; then
        for i in /sys/class/net/*; do
            [ -d "$i/wireless" ] && { WIFI_IFACE=$(basename "$i"); break; }
        done
    fi
    [ -n "$WIFI_IFACE" ] || return 1
    m=$(readlink -f "/sys/class/net/$WIFI_IFACE/device/driver/module") && [ -d "$m" ] \
        && WIFI_DRIVER=$(basename "$m")
    return 0
}

link_info() {   # stav WiFi do logu
    local l
    [ -n "$WIFI_IFACE" ] || { echo "WiFi rozhraní nenalezeno"; return; }
    l=$(iw dev "$WIFI_IFACE" link 2>/dev/null)
    case "$l" in
        Connected*) echo "WiFi připojena,$(echo "$l" | sed -n 's/.*signal:\(.*\)/ signál\1/p')" ;;
        *)          echo "WiFi nepřipojena" ;;
    esac
}

reassociate() {
    find_wifi || return
    log "Kamera neodpovídá, znovu připojuji WiFi ($WIFI_IFACE; $(link_info))"
    timeout 5 wpa_cli -i "$WIFI_IFACE" reassociate > /dev/null 2>&1
    ip neigh flush dev "$WIFI_IFACE" 2>/dev/null
}

# rtl8xxxu se po výpadku někdy zasekne tak, že nové připojení nepomůže
reload_driver() {
    find_wifi
    [ -n "$WIFI_DRIVER" ] || { log "Ovladač WiFi neznámý, nelze ho znovu načíst"; return; }
    log "$1, znovu načítám ovladač $WIFI_DRIVER ($(link_info))"
    timeout 30 modprobe -r "$WIFI_DRIVER" || log "Ovladač $WIFI_DRIVER nejde uvolnit"
    sleep 1
    timeout 30 modprobe "$WIFI_DRIVER" || log "Ovladač $WIFI_DRIVER nejde načíst"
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

find_wifi
waiting=0
shown=0
http_down=0     # odkdy neodpovídá HTTP
link_down=0     # odkdy neodpovídá ani ping
stage=0         # 0 = nic, 1 = WiFi znovu připojena, 2 = ovladač znovu načten
last_action=0
while true; do
    if ! curl -s -o /dev/null --max-time 5 "$CHECK_URL"; then
        now=$SECONDS
        if [ $waiting -eq 0 ]; then
            waiting=1
            shown=-30
            http_down=$now
            link_down=$now
            stage=0
            last_action=$now
            log "Kamera nedostupná, čekám... ($(link_info))"
        fi
        if ping -c 2 -i 0.5 -W 2 -q "$CAM_HOST" > /dev/null 2>&1; then
            # Spojení žije, jen je pomalé: WiFi neshazovat. Pojistka, když to trvá dlouho.
            link_down=$SECONDS
            stage=0
            if [ $((now - http_down)) -ge "$RELOAD_INTERVAL" ] && \
               [ $((now - last_action)) -ge "$RELOAD_INTERVAL" ]; then
                reload_driver "Kamera odpovídá na ping, ale HTTP $((now - http_down)) s nefunguje"
                last_action=$SECONDS
            fi
        elif [ $stage -eq 0 ] && [ $((now - link_down)) -ge "$REASSOC_AFTER" ]; then
            reassociate
            stage=1
            last_action=$SECONDS
        elif [ $stage -eq 1 ] && [ $((now - last_action)) -ge "$RELOAD_AFTER" ]; then
            reload_driver "Nové připojení nepomohlo"
            stage=2
            last_action=$SECONDS
        elif [ $stage -eq 2 ] && [ $((now - last_action)) -ge "$RELOAD_INTERVAL" ]; then
            reload_driver "Kamera neodpovídá $((now - link_down)) s"
            last_action=$SECONDS
        fi
        if [ $((SECONDS - shown)) -ge 30 ]; then
            shown=$SECONDS
            console "Čekám na kameru ($STREAM_URL)..."
        fi
        sleep 2
        continue
    fi
    if [ $waiting -eq 1 ]; then
        log "Kamera zpět po $((SECONDS - http_down)) s ($(link_info))"
        waiting=0
    fi
    log "Kamera dostupná, spouštím přehrávání"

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

    log "mpv skončil (kód $?), restart za 2 s ($(link_info))"
    console "Spojení s kamerou přerušeno, obnovuji..."
    sleep 2
done
