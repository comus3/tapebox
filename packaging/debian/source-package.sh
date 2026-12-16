#!/bin/bash
# The Debian source package of a release: the tag's tarball, as GitHub makes it, plus this directory.
#   packaging/debian/source-package.sh OUTDIR [TARBALL]     (dpkg-dev and, without TARBALL, curl)
# ITP=NUMBER puts the number of the Intent to Package bug in the changelog.
# The version is the one on top of ./changelog. Set DEBFULLNAME and DEBEMAIL to your own before an upload:
# they replace the maintainer's address in control and changelog, which is GitHub's and receives no mail.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: source-package.sh OUTDIR [TARBALL]}
mkdir -p "$out"; out=$(cd "$out" && pwd)
version=$(dpkg-parsechangelog -l "$here/changelog" -S Version)
upstream=${version%-*}
orig=$out/tapebox_$upstream.orig.tar.gz
if [ -n "${2:-}" ]; then
    cp "$2" "$orig"
else
    curl -fsSL -o "$orig" "https://github.com/comus3/tapebox/archive/refs/tags/v$upstream.tar.gz"
fi
tree=$out/tapebox-$upstream
[ ! -e "$tree" ] || { echo "source-package: $tree is in the way" >&2; exit 1; }
mkdir "$tree"
tar -xzf "$orig" -C "$tree" --strip-components 1
mkdir "$tree/debian"
cp -r "$here"/{changelog,control,copyright,rules,watch,tapebox.install,tapebox-gui.install,source,tests,upstream} "$tree/debian/"
if [ -n "${DEBEMAIL:-}" ]; then
    who="${DEBFULLNAME:-Côme Plantin-Carrenard} <$DEBEMAIL>"
    sed -i "s|^Maintainer: .*|Maintainer: $who|" "$tree/debian/control"
    sed -i "s|^ -- .*>  | -- $who  |" "$tree/debian/changelog"
fi
[ -z "${ITP:-}" ] || sed -i "s/#NNNNNN/#$ITP/" "$tree/debian/changelog"
(cd "$out" && dpkg-source -b "tapebox-$upstream")
