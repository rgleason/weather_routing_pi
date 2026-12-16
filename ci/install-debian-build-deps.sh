#!/bin/sh
set -eu

export DEBIAN_FRONTEND=noninteractive

# File retries alone cannot recover from indexes published mid-sync.
# Fetch fresh signed metadata and require every source to succeed.
refresh_indexes() {
  for delay in 0 20 60; do
    if [ "$delay" -gt 0 ]; then sleep "$delay"; fi
    if apt-get -o APT::Update::Error-Mode=any \
        -o Acquire::http::No-Cache=true -o Acquire::https::No-Cache=true update; then
      return 0
    fi
  done
  return 1
}

# A signed index may refer to a package that has not reached every mirror
# yet. Allow time for synchronization before requesting new indexes.
install_packages() {
  for pause in 0 30 90; do
    if [ "$pause" -gt 0 ]; then
      echo "Retrying package installation after ${pause}s and a fresh index" >&2
      sleep "$pause"
      refresh_indexes || return 1
    fi
    if apt-get install -y "$@"; then
      return 0
    fi
  done
  return 1
}

# CI machine jobs retain their normal recommended packages. Container
# bootstraps explicitly request a minimal install.
case "${1:-}" in
  --refresh-and-install|--install-only)
    mode=$1
    shift
    [ "$#" -gt 0 ] || exit 2
    if [ "$mode" = --refresh-and-install ]; then refresh_indexes; fi
    install_packages "$@"
    exit 0
    ;;
esac

if [ "${1:-}" = --refresh-only ]; then
  refresh_indexes
  exit 0
fi

# Retry downloads up to 3 times to handle transient PPA 503 errors
echo 'Acquire::Retries "3";' > /etc/apt/apt.conf.d/80-retries

set -- \
  binutils \
  build-essential \
  ca-certificates \
  ccache \
  cmake \
  gettext \
  git \
  lsb-release \
  ninja-build \
  pkg-config \
  python3 \
  dbus-x11 \
  xvfb \
  tzdata \
  libbz2-dev \
  libcurl4-openssl-dev \
  libgl1-mesa-dev \
  libglu1-mesa-dev \
  libgtk-3-dev \
  libarchive-dev \
  libdrm-dev \
  libelf-dev \
  libexif-dev \
  libgdk-pixbuf-2.0-dev \
  libglew-dev \
  liblz4-dev \
  liblzma-dev \
  libpango1.0-dev \
  libshp-dev \
  libsqlite3-dev \
  libssl-dev \
  libtinyxml-dev \
  libudev-dev \
  libusb-1.0-0-dev \
  rapidjson-dev \
  libwxgtk3.2-dev \
  zlib1g-dev

refresh_indexes

# Ubuntu's HTTP security mirror can return 404 for URL-encoded package names
# which are available over HTTPS. Bootstrap the trust store in the base image.
ubuntu_sources=/etc/apt/sources.list.d/ubuntu.sources
if [ -f "$ubuntu_sources" ] &&
  grep -Eq '^URIs: http://(archive|security)\.ubuntu\.com/ubuntu/?$' "$ubuntu_sources"
then
  install_packages --no-install-recommends ca-certificates
  sed -i -E 's@^URIs: http://((archive|security)\.ubuntu\.com/ubuntu/?$)@URIs: https://\1@' "$ubuntu_sources"
  refresh_indexes
fi

install_packages --no-install-recommends "$@"

rm -rf /var/lib/apt/lists/*
