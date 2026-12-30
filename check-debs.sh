#!/usr/bin/env bash
# Print SHA256SUMS for the complete ARM64 CamIO release from this checkout.
set -euo pipefail
export LC_ALL=C
out=$(realpath -- "${1:?expected a directory of built debs}")
cd "$(dirname "$0")"
files=()
isp=${2:-isp30}
case "$isp" in
    isp30) csi=rockchip/debian ;;
    isp39) csi=rockchip/isp39/debian ;;
    *) echo "Expected isp30 or isp39" >&2; exit 1 ;;
esac
for dir in debian "$csi" unixfd/debian; do
    version=$(dpkg-parsechangelog -l"$dir/changelog" -SVersion)
    packages=$(awk '/^Package: / {print $2}' "$dir/control")
    [[ -n $packages ]] || { echo "No packages in $dir/control" >&2; exit 1; }
    while read -r name; do
        file="${name}_${version}_arm64.deb"
        path=$out/$file
        if [[ ! -f $path || -L $path ]] ||
           [[ $(dpkg-deb --show --showformat='${Package} ${Version} ${Architecture}' "$path") != "$name $version arm64" ]]; then
            echo "Missing or mismatched package: $file" >&2
            exit 1
        fi
        if [[ $name == rk-camio-full ]]; then
            depends=$(dpkg-deb -f "$path" Depends)
            for pkg in rk-camio rk-camio-preview rk-camio-rga rkrobot-scam-source "rk-camio-csi-$isp"; do
                [[ ", $depends, " == *", $pkg ("* ]] || {
                    echo "Missing versioned runtime dependency: $pkg" >&2
                    exit 1
                }
            done
        elif [[ $name == rk-camio-rga ]]; then
            depends=$(dpkg-deb -f "$path" Depends)
            [[ ", $depends, " == *", rockchip-rga-abi (= 1.3.13), "* ]] || {
                echo "Missing Rockchip driver ABI dependency" >&2
                exit 1
            }
            dpkg-deb --fsys-tarfile "$path" | tar xOf - ./usr/share/doc/rk-camio-rga/COPYING.Apache-2.0.gz |
                gzip -dc | sha256sum -c <(echo '58f1fdcee3211f839f749c1ed97ca87fd56d9d01d729bb74241eca9e2ac710bc  -') >&2
        fi
        files+=("$file")
    done <<< "$packages"
done
cd "$out"
shopt -s nullglob
actual=(*.deb)
(( ${#files[@]} > 0 && ${#actual[@]} == ${#files[@]} )) || { echo "Unexpected package set" >&2; exit 1; }
sha256sum -- "${files[@]}"
