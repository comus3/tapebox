#!/bin/bash
# The .deb of a release. Runs as root in a clean ubuntu:24.04 container (the oldest system it is for:
# the result installs on newer Ubuntu and Debian too), never on your own system:
#   docker run --rm -e VERSION=1.0.1 -v "$PWD/packaging/deb:/deb:ro" -v "$PWD/out:/out" ubuntu:24.04 bash /deb/build.sh
# The source is the public release tag vVERSION. No Ubuntu or Debian packages a recent enough whisper.cpp,
# and Ubuntu 24.04 has no onnxruntime: whisper.cpp is linked in, onnxruntime goes to /usr/lib/tapebox.
# Processor only (no graphics card), and one from 2013 or later (AVX2).
set -euo pipefail
: "${VERSION:?}"
url=${SOURCE_URL:-https://github.com/comus3/tapebox.git}
revision=$(cat /deb/revision)
whisper_tag=v1.9.6 whisper_commit=96ec4d9823e9d0211944172da35f9f29134af990
ort=1.32.0 ort_sum=bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503
jobs=${JOBS:-$(nproc)}
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq build-essential pkg-config git ca-certificates curl cmake dpkg-dev \
    libpipewire-0.3-dev libsndfile1-dev libsamplerate0-dev >/dev/null

mkdir /w && cd /w
git -c advice.detachedHead=false clone -q --depth 1 -b "v$VERSION" "$url" tapebox
git -c advice.detachedHead=false clone -q --depth 1 -b "$whisper_tag" https://github.com/ggml-org/whisper.cpp whisper
[ "$(git -C whisper rev-parse HEAD)" = "$whisper_commit" ] || { echo "deb: whisper.cpp $whisper_tag is not the expected commit" >&2; exit 1; }
curl -fsSL -o ort.tgz "https://github.com/microsoft/onnxruntime/releases/download/v$ort/onnxruntime-linux-x64-$ort.tgz"
echo "$ort_sum  ort.tgz" | sha256sum -c --quiet -
mkdir ort && tar -xzf ort.tgz -C ort --strip-components 1

# GGML_NATIVE=OFF: for any processor with AVX2, not for the one that builds
cmake -S whisper -B whisper/build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/w/pre -DCMAKE_INSTALL_LIBDIR=lib \
    -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DGGML_NATIVE=OFF \
    -DWHISPER_BUILD_TESTS=OFF -DWHISPER_BUILD_EXAMPLES=OFF >/dev/null
cmake --build whisper/build -j "$jobs" >/dev/null
cmake --install whisper/build >/dev/null

root=/w/root
export PKG_CONFIG_PATH=/w/pre/lib/pkgconfig
libs="-L/w/pre/lib -lwhisper -lggml -lggml-cpu -lggml-base -L/w/ort/lib -lonnxruntime -Wl,-rpath,/usr/lib/tapebox"
libs="$libs $(pkg-config --libs samplerate sndfile) -lstdc++ -lgomp -lm -lpthread -ldl"
make -C tapebox -j "$jobs" SCRIBE=yes VOICE=yes SCRIBE_PKGS="whisper samplerate sndfile" \
    CPATH=/w/ort/include SCRIBE_LIBS="$libs" PREFIX=/usr DESTDIR="$root" install >/dev/null
install -d "$root/usr/lib/tapebox"
cp -L "ort/lib/libonnxruntime.so.1" "$root/usr/lib/tapebox/"
strip --strip-unneeded "$root"/usr/bin/tapebox{,-ui,-scribe} "$root/usr/lib/tapebox/libonnxruntime.so.1"
# Debian's place for licences
doc=$root/usr/share/doc/tapebox
rm -r "$root/usr/share/licenses"
{
    echo "tapebox: https://github.com/comus3/tapebox, GPL-3.0-or-later (/usr/share/common-licenses/GPL-3)"
    grep -m1 '^Copyright' tapebox/README.md
    printf '\n--- whisper.cpp and ggml (linked in): https://github.com/ggml-org/whisper.cpp\n\n'; cat whisper/LICENSE
    printf '\n--- onnxruntime (/usr/lib/tapebox): https://github.com/microsoft/onnxruntime\n\n'; cat ort/LICENSE
} >"$doc/copyright"
gzip -9nc ort/ThirdPartyNotices.txt >"$doc/onnxruntime-notices.gz"

mkdir debian && printf 'Source: tapebox\n\nPackage: tapebox\nArchitecture: amd64\n' >debian/control
deps=$(dpkg-shlibdeps -O --ignore-missing-info -l"$root/usr/lib/tapebox" "$root"/usr/bin/tapebox{,-ui,-scribe} "$root/usr/lib/tapebox/libonnxruntime.so.1" | sed -n 's/^shlibs:Depends=//p')
[ -n "$deps" ] || { echo "deb: no dependencies found" >&2; exit 1; }
mkdir "$root/DEBIAN"
cat >"$root/DEBIAN/control" <<C
Package: tapebox
Version: $VERSION-$revision
Architecture: amd64
Maintainer: ${MAINTAINER:-tapebox packager <nobody@localhost>}
Installed-Size: $(du -sk --exclude=DEBIAN "$root" | cut -f1)
Depends: $deps, pipewire
Recommends: curl, ffmpeg, libnotify-bin, libglib2.0-bin, xdg-utils, python3-gi, python3-gi-cairo, gir1.2-gtk-4.0, gir1.2-gst-plugins-base-1.0, gstreamer1.0-plugins-good
Suggests: wl-clipboard
Section: sound
Priority: optional
Homepage: https://github.com/comus3/tapebox
Description: meeting and call recorder for PipeWire
 Records your microphone, the call and the other sounds on a mixer, writes the
 recording down on your own machine (whisper.cpp) with who said what, and shares
 it as one offline HTML page. Terminal UI, GTK 4 window and plain commands.
 .
 The speech models (1.7 GB) are fetched once with tapebox-models.
C
(cd "$root" && find usr -type f -print0 | sort -z | xargs -0 md5sum >DEBIAN/md5sums)
chmod -R u+rwX,go+rX,go-w "$root"
dpkg-deb --root-owner-group -Zxz --build "$root" "/out/tapebox_$VERSION-${revision}_amd64.deb" >/dev/null
[ -z "${OWNER:-}" ] || chown "$OWNER" "/out/tapebox_$VERSION-${revision}_amd64.deb"
