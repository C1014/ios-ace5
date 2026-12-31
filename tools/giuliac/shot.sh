#!/bin/bash
# shot.sh NAME: the phone's screen as logs/NAME.png, scaled to a third; the live kernel log's last lines
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); cd "$P/ios-ace5"
BENCH_BOARD=giuliac timeout 40 ./bench screenshot "$P/logs/$1-full.png"
if command -v magick > /dev/null; then magick "$P/logs/$1-full.png" -resize 33% "$P/logs/$1.png"; else ffmpeg -v error -y -i "$P/logs/$1-full.png" -vf scale=iw/3:-1 "$P/logs/$1.png"; fi
ls -t logs/*-run.log.live 2>/dev/null | head -1 | xargs -r tail -n "${2:-12}" | cut -c1-180
