#!/bin/sh
# Run once in a clean isp39 source directory before dpkg-source.
set -eu
cp -R ../camera-rkaiq ../camera-csi .
cp -R ../debian/source ../debian/rules ../debian/copyright debian/
