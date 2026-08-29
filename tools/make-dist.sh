#!/bin/sh
# Copyright (C) 2026 syunnPC
# SPDX-License-Identifier: GPL-2.0-only

set -eu

version=2.0.0.2
script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
project_dir=$(CDPATH= cd -- "$script_dir/.." && pwd)
archive="$project_dir/qati-xpdm-${version}-ia64.zip"
package_name="qati-xpdm-${version}-ia64"
stage=$(mktemp -d "${TMPDIR:-/tmp}/qati-xpdm-dist.XXXXXX")
package_root="$stage/$package_name"
staged_archive="$stage/$package_name.zip"

cleanup()
{
    rm -rf -- "$stage"
}
trap cleanup EXIT HUP INT TERM

for forbidden in certmgr.exe devcon.exe dpinst.exe signtool.exe; do
    if test -e "$project_dir/package/$forbidden"; then
        echo "refusing to package Microsoft WDK utility: $forbidden" >&2
        exit 1
    fi
done

mkdir -p \
    "$package_root" \
    "$package_root/source/disp" \
    "$package_root/source/inc" \
    "$package_root/source/installer" \
    "$package_root/source/mini" \
    "$package_root/source/package" \
    "$package_root/source/tools"

for file in \
    COPYING \
    LICENSE
do
    install -m 0644 "$project_dir/$file" "$package_root/$file"
done

for file in \
    check.cmd \
    install.cmd \
    qati-test.cer \
    qati.cat \
    qati.inf \
    qati.inf.license \
    qatidisp.dll \
    qatiinst.exe \
    qatimini.sys \
    qatitest.exe
do
    install -m 0644 "$project_dir/package/$file" "$package_root/$file"
done

for file in \
    dirs \
    disp/makefile \
    disp/qatidisp.c \
    disp/sources \
    inc/qati.h \
    installer/makefile \
    installer/qatiinst.c \
    installer/sources \
    mini/makefile \
    mini/qatimini.c \
    mini/qatimini.def \
    mini/sources \
    package/check.cmd \
    package/install.cmd \
    package/qati.inf \
    package/qati.inf.license \
    tools/hmp_type.py \
    tools/qtest-2d.py \
    tools/qtest-edid.py \
    tools/make-dist.sh \
    tools/makefile \
    tools/patch-pe-version.py \
    tools/qatitest.c \
    tools/sources
do
    install -m 0644 \
        "$project_dir/$file" \
        "$package_root/source/$file"
done

chmod 0755 \
    "$package_root/source/tools/hmp_type.py" \
    "$package_root/source/tools/qtest-2d.py" \
    "$package_root/source/tools/qtest-edid.py" \
    "$package_root/source/tools/make-dist.sh" \
    "$package_root/source/tools/patch-pe-version.py"

(
    cd "$stage"
    if command -v zip >/dev/null 2>&1; then
        find "$package_name" -type f -print | LC_ALL=C sort |
            zip -X -9 -q "$staged_archive" -@
    elif command -v 7z >/dev/null 2>&1; then
        7z a -tzip -mx=9 -bd "$staged_archive" "$package_name" >/dev/null
    else
        echo "zip or 7z is required to create the distribution" >&2
        exit 1
    fi
)

mv -f -- "$staged_archive" "$archive"
echo "$archive"
