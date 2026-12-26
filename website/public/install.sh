#!/bin/sh
# Official Lube Programming Language Installer (https://lubelang.org/install.sh)
# Usage: curl -fsSL https://lubelang.org/install.sh | sh
set -eu

VERSION="${LUBE_VERSION:-v0.1.0}"
REPO="https://github.com/lubelang/lube"
PREFIX="${LUBE_INSTALL_DIR:-$HOME/.lube}"

OS="$(uname -s)"
ARCH="$(uname -m)"

printf "\033[1;36m==> Installing Lube (%s)\033[0m\n" "$VERSION"

ASSET=""
case "$OS" in
  Linux)
    case "$ARCH" in
      x86_64|amd64) ASSET="lube-linux-x86_64.tar.gz" ;;
    esac
    ;;
  Darwin)
    ASSET="lube-macos-universal.tar.gz"
    ;;
esac

mkdir -p "$PREFIX/bin"

if [ -n "$ASSET" ]; then
  URL="$REPO/releases/download/$VERSION/$ASSET"
  TMP="$(mktemp -d)"
  trap 'rm -rf "$TMP"' EXIT INT TERM
  printf "  Downloading %s ...\n" "$URL"
  curl -fsSL "$URL" -o "$TMP/$ASSET"
  tar -xzf "$TMP/$ASSET" -C "$PREFIX"
  if [ -f "$PREFIX/lube" ]; then
    ln -sf "$PREFIX/lube" "$PREFIX/bin/lube"
  fi
else
  printf "  No prebuilt tarball for %s/%s — building from pure C99 source...\n" "$OS" "$ARCH"
  TMP="$(mktemp -d)"
  trap 'rm -rf "$TMP"' EXIT INT TERM
  git clone --depth 1 "$REPO.git" "$TMP/lube"
  make -C "$TMP/lube" -j4
  cp "$TMP/lube/lube" "$PREFIX/lube"
  if [ -d "$TMP/lube/plugins" ]; then
    rm -rf "$PREFIX/plugins"
    cp -R "$TMP/lube/plugins" "$PREFIX/plugins"
  fi
  ln -sf "$PREFIX/lube" "$PREFIX/bin/lube"
fi

printf "\033[1;32m==> Lube installed to %s/bin/lube\033[0m\n" "$PREFIX"
case ":$PATH:" in
  *":$PREFIX/bin:"*) ;;
  *)
    printf "\nAdd Lube to your PATH:\n"
    printf "  \033[1mexport PATH=\"%s/bin:\$PATH\"\033[0m\n\n" "$PREFIX"
    ;;
esac
printf "Try it:\n  %s/bin/lube -e 'print(\"Hello from Lube!\")'\n" "$PREFIX"
