#!/bin/sh
# Point the formula at tag v<version>: ./packaging/homebrew/bump.sh 0.1.0
set -eu
version="${1:?usage: bump.sh <version>}"
formula="$(dirname "$0")/Formula/clearly.rb"
url="https://github.com/mgilangjanuar/clearly/archive/refs/tags/v${version}.tar.gz"
sha="$(curl -fsSL "$url" | shasum -a 256 | cut -d' ' -f1)"
sed -i '' -e "s|^  url \".*\"|  url \"${url}\"|" -e "s|^  sha256 \".*\"|  sha256 \"${sha}\"|" "$formula"
echo "clearly ${version}: ${sha}"
