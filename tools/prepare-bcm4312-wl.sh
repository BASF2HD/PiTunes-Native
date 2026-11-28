#!/usr/bin/env bash
# Run in a disposable Debian 12 i386 environment with network access.
# Obtain the vendor code from Debian and keep the resulting module private.
set -euo pipefail
if [[ $# != 2 || ! "$1" =~ ^6\.1\.0-[0-9]+-686-pae$ ]]; then
  echo "Usage: sudo bash $0 <PiTunes kernel release> <new output directory>" >&2
  exit 2
fi
kernel="$1"
output="$2"
# shellcheck disable=SC1091
source /etc/os-release
[[ "${ID:-}" = debian && "${VERSION_CODENAME:-}" = bookworm &&
   "$(dpkg --print-architecture)" = i386 && "$(id -u)" = 0 ]]
[[ ! -e "${output}" && ! -L "${output}" ]]
work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT
export DEBIAN_FRONTEND=noninteractive
chmod 0755 "${work}"
cat >"${work}/debian.list" <<'SOURCES'
deb http://deb.debian.org/debian bookworm main non-free
deb http://deb.debian.org/debian bookworm-updates main
deb http://deb.debian.org/debian-security bookworm-security main
SOURCES
apt=(apt-get -o "Dir::Etc::sourcelist=${work}/debian.list" -o Dir::Etc::sourceparts=-)
"${apt[@]}" update
"${apt[@]}" install -y --no-install-recommends "linux-headers-${kernel}" dkms gcc-12 make kmod
(cd "${work}" && "${apt[@]}" download broadcom-sta-dkms)
# Extract without running the package postinst or installing its global module
# blacklist. DKMS builds explicitly for the image kernel, not uname -r.
dpkg-deb -x "${work}"/broadcom-sta-dkms_*.deb "${work}/package"
sources=("${work}"/package/usr/src/broadcom-sta-*)
[[ ${#sources[@]} = 1 && -d "${sources[0]}" ]]
version="${sources[0]##*/broadcom-sta-}"
dkms add "${sources[0]}"
linux32 dkms build -m broadcom-sta -v "${version}" -k "${kernel}" -a i686
module=(/var/lib/dkms/broadcom-sta/"${version}"/"${kernel}"/i686/module/wl.ko)
[[ -f "${module[0]}" ]]
[[ "$(modinfo -F vermagic "${module[0]}")" = "${kernel} "* ]]
[[ "$(modinfo -F name "${module[0]}")" = wl ]]
# Debian wl matches network-other PCI devices with a wildcard. Runtime
# import still requires the exact Broadcom PCI vendor and device IDs.
pci_alias="pci:v000014e4d00004315sv00000000sd00000000bc02sc80i00"
matches=false
while IFS= read -r alias; do
  if [[ "${alias}" = pci:* && "${pci_alias}" = ${alias,,} ]]; then
    printf 'Matching module alias: %s\n' "${alias}"
    matches=true
    break
  fi
done < <(modinfo -F alias "${module[0]}")
if ! "${matches}"; then
  echo "The built module does not advertise a compatible PCI alias." >&2
  exit 1
fi
mkdir "${output}"
install -m 0644 "${module[0]}" "${output}/wl.ko"
install -m 0644 "${work}/package/usr/share/doc/broadcom-sta-dkms/copyright" "${output}/LICENSE.txt"
printf 'Built and inspected wl for %s from Debian broadcom-sta %s.\n' "${kernel}" "${version}"
