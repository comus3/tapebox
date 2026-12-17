#!/bin/bash
# The site's clips, made again from the README's GIFs (docs/*.gif stay as they are, for the README): short muted
# loops as WebM (VP9) and MP4 (H.264), each with a poster. The results are committed in site/static/media, so
# the site builds without ffmpeg.
#   site/media.sh     needs ffmpeg with libvpx-vp9, libx264 and libwebp
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$here/static/media
mkdir -p "$out"
for clip in tui gui live; do
    gif=$here/../docs/$clip.gif
    # even sizes for H.264; the GIFs' dither is smoothed a little, which the encoders would otherwise spend bits on
    vf="scale=trunc(iw/2)*2:trunc(ih/2)*2:flags=lanczos,hqdn3d=1.5:1.5:3:3,format=yuv420p"
    nice ffmpeg -loglevel error -y -i "$gif" -an -vf "$vf" -c:v libvpx-vp9 -b:v 0 -crf 46 -row-mt 1 -threads 4 \
        -g 150 "$out/$clip.webm"
    nice ffmpeg -loglevel error -y -i "$gif" -an -vf "$vf" -c:v libx264 -preset veryslow -crf 27 -threads 4 \
        -movflags +faststart "$out/$clip.mp4"
    nice ffmpeg -loglevel error -y -i "$gif" -frames:v 1 -c:v libwebp -quality 82 "$out/$clip.webp"
    ls -l "$out/$clip".* | awk '{ print $5, $9 }'
done
