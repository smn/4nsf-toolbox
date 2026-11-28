#!/bin/sh
# Fetch the pinned mbedTLS release into Devkit/lib/mbedtls and the Mozilla CA
# bundle (curl.se/ca) into Devkit/lib/cacert.pem. Neither is committed; the
# Makefile's mbedtls/https_get targets call this when they are missing.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TAG=${MBEDTLS_TAG:-v3.6.2}
if [ -d "$HERE/mbedtls/.git" ]; then
  echo "mbedtls already present ($(git -C "$HERE/mbedtls" describe --tags))"
else
  git clone -q --depth 1 -b "$TAG" https://github.com/Mbed-TLS/mbedtls.git "$HERE/mbedtls"
  echo "fetched mbedtls $TAG"
fi
if [ ! -s "$HERE/cacert.pem" ]; then
  curl -sSfL -o "$HERE/cacert.pem" https://curl.se/ca/cacert.pem
  echo "fetched cacert.pem ($(grep -c 'BEGIN CERTIFICATE' "$HERE/cacert.pem") certificates)"
fi
