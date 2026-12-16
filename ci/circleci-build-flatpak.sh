#!/usr/bin/env bash

#
# Build the flatpak artifacts. Uses docker to run Fedora on
# in full-fledged VM; the actual build is done in the Fedora
# container.
#
# flatpak-builder can be run in a docker image. However, this
# must then be run in privileged mode, which means it we need
# a full VM to run it.
#

# bailout on errors and echo commands.
set -xe

if [ "${CIRCLECI_LOCAL,,}" = "true" ]; then
    if [[ -d ~/circleci-cache ]]; then
        if [[ -f ~/circleci-cache/apt-proxy ]]; then
            cat ~/circleci-cache/apt-proxy | sudo tee -a /etc/apt/apt.conf.d/00aptproxy
            cat /etc/apt/apt.conf.d/00aptproxy
        fi
    fi
fi

# CircleCI's region-specific Ubuntu mirror can return transient errors during
# package downloads. Keep the same signed archive over HTTPS and retry fetches.
if [ -n "$CI" ]; then
    for source in /etc/apt/sources.list /etc/apt/sources.list.d/ubuntu.sources; do
        if [ -f "$source" ]; then
            sudo sed -E -i \
                -e 's@http://([a-z0-9-]+\.ec2\.)?archive\.ubuntu\.com/ubuntu@https://archive.ubuntu.com/ubuntu@g' \
                -e 's@http://security\.ubuntu\.com/ubuntu@https://security.ubuntu.com/ubuntu@g' \
                -e 's@http://ports\.ubuntu\.com/ubuntu-ports@https://ports.ubuntu.com/ubuntu-ports@g' \
                "$source"
        fi
    done
    printf '%s\n' 'Acquire::Retries "5";' | sudo tee /etc/apt/apt.conf.d/80-circleci-retries >/dev/null
fi

# Refresh once for the VM. The helper refreshes again after any failed
# package download, including for the later Xvfb runtime check.
apt_helper="$PWD/ci/install-debian-build-deps.sh"
sudo sh "$apt_helper" --refresh-only

# Install extra build libs
ME=$(echo ${0##*/} | sed 's/\.sh//g')
EXTRA_LIBS=./ci/extras/extra_libs.txt
if test -f "$EXTRA_LIBS"; then
    while read line; do
        sudo sh "$apt_helper" --install-only $line
    done < $EXTRA_LIBS
fi
EXTRA_LIBS=./ci/extras/${ME}_extra_libs.txt
if test -f "$EXTRA_LIBS"; then
    while read line; do
        sudo sh "$apt_helper" --install-only $line
    done < $EXTRA_LIBS
fi

git config --global protocol.file.allow always
git submodule update --init opencpn-libs

if [ -n "$CI" ]; then

    # Avoid using outdated TLS certificates, see #210.
    sudo sh "$apt_helper" --install-only --reinstall ca-certificates

    # Handle possible outdated key for google packages, see #486
    wget -q -O - https://cli-assets.heroku.com/apt/release.key \
        | sudo apt-key add -
    wget -q -O - https://dl.google.com/linux/linux_signing_key.pub \
        | sudo apt-key add -

    # Install flatpak and flatpak-builder - obsoleted by flathub
    sudo sh "$apt_helper" --install-only flatpak flatpak-builder

fi

flatpak remote-add --user --if-not-exists \
    flathub https://dl.flathub.org/repo/flathub.flatpakrepo


if [ "$FLATPAK_BRANCH" = "beta" ]; then
    flatpak install --user -y flathub org.freedesktop.Sdk//$SDK_VER >/dev/null
    flatpak remote-add --user --if-not-exists flathub-beta \
        https://dl.flathub.org/beta-repo/flathub-beta.flatpakrepo
    flatpak install --user -y flathub-beta \
        org.opencpn.OpenCPN >/dev/null
else
    flatpak install --user -y flathub org.freedesktop.Sdk//$SDK_VER >/dev/null
    flatpak remote-add --user --if-not-exists flathub \
        https://dl.flathub.org/repo/flathub.flatpakrepo
    flatpak install --user -y flathub \
        org.opencpn.OpenCPN >/dev/null
    FLATPAK_BRANCH='stable'
fi

rm -rf build && mkdir build && cd build
if [ -n "$WX_VER" ]; then
    SET_WX_VER="-DWX_VER=$WX_VER"
else
    SET_WX_VER=""
fi
SET_IDENTITY="-DWEATHER_ROUTING_XWEATHER_IDENTITY=OFF"
if [ "${WEATHER_ROUTING_CI_XWEATHER:-false}" = "true" ] ||
   { [ -z "${WEATHER_ROUTING_CI_XWEATHER:-}" ] &&
     [ "${CIRCLE_PROJECT_REPONAME:-}" = "xweather_routing_pi" ]; }; then
    SET_IDENTITY="-DWEATHER_ROUTING_XWEATHER_IDENTITY=ON"
fi

if [ "$FLATPAK_BRANCH" = '' ]; then
    cmake -DOCPN_TARGET=$OCPN_TARGET -DBUILD_ARCH=$BUILD_ARCH -DOCPN_FLATPAK_CONFIG=ON -DSDK_VER=$SDK_VER -DFLATPAK_BRANCH='beta' $SET_WX_VER $SET_IDENTITY ..
else
    cmake -DOCPN_TARGET=$OCPN_TARGET -DBUILD_ARCH=$BUILD_ARCH -DOCPN_FLATPAK_CONFIG=ON -DSDK_VER=$SDK_VER -DFLATPAK_BRANCH=$FLATPAK_BRANCH $SET_WX_VER $SET_IDENTITY ..
fi

make flatpak-build
make flatpak-pkg
../ci/embed-built-metadata.sh .
python3 ../ci/verify-shoreline-package.py .
sudo sh "$apt_helper" --install-only xvfb
python3 ../ci/test-flatpak-host.py ./*weather_routing_pi-*.tar.gz ../artifacts/flatpak-${BUILD_ARCH}/runtime
