#!/bin/sh
# Official Lube Text (ltext) Installer (https://github.com/lubelang/lube-text)
# Usage: curl -fsSL https://lubelang.org/install-ltext.sh | sh
set -eu

VERSION="${LTEXT_VERSION:-v0.1.0}"
VER_NUM="${VERSION#v}"
LUBE_INSTALLER="https://lubelang.org/install.sh"
REPO="${LTEXT_REPO:-https://github.com/lubelang/lube-text}"
PREFIX="${LTEXT_INSTALL_DIR:-$HOME/.ltext-app}"

printf "\033[1;32m==> Installing Lube Text (ltext %s)\033[0m\n" "$VERSION"

OS="$(uname -s 2>/dev/null || echo unknown)"
ARCH="$(uname -m 2>/dev/null || echo unknown)"

mkdir -p "$PREFIX/bin"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM

# Fast path: prebuilt macOS (arm64 / x86_64) & Linux (x86_64 / arm64) release tarball
PLAT=""
if [ "$OS" = "Darwin" ] && [ "$ARCH" = "arm64" ]; then PLAT="macos-arm64"; fi
if [ "$OS" = "Darwin" ] && [ "$ARCH" = "x86_64" ]; then PLAT="macos-x86_64"; fi
if [ "$OS" = "Linux" ] && { [ "$ARCH" = "x86_64" ] || [ "$ARCH" = "amd64" ]; }; then PLAT="linux-x86_64"; fi
if [ "$OS" = "Linux" ] && { [ "$ARCH" = "aarch64" ] || [ "$ARCH" = "arm64" ]; }; then PLAT="linux-arm64"; fi

if [ -n "$PLAT" ]; then
  TARBALL_URL="$REPO/releases/download/$VERSION/ltext-$VER_NUM-$PLAT.tar.gz"
  printf "  -> Downloading prebuilt %s release (%s) ...\n" "$PLAT" "$TARBALL_URL"
  if curl -fsSL "$TARBALL_URL" -o "$TMP/ltext.tar.gz" 2>/dev/null; then
    rm -rf "$PREFIX/app"
    mkdir -p "$PREFIX/app"
    tar -xzf "$TMP/ltext.tar.gz" -C "$PREFIX/app" --strip-components=1
    cat > "$PREFIX/bin/ltext" <<EOF
#!/bin/sh
export LTEXT_HOME_APP="$PREFIX/app"
export LUBE_PLUGINS="$PREFIX/app/plugins"
SYNC=0
for arg in "\$@"; do
  case "\$arg" in
    find|hash|plugins|bench|-v|--version|-h|--help|-s|--status|--dev|--hot|--web)
      SYNC=1 ;;
  esac
done
if [ "\$SYNC" = "1" ]; then
  exec "$PREFIX/app/ltext" "\$@"
fi
nohup "$PREFIX/app/ltext" "\$@" </dev/null >/dev/null 2>&1 &
exit 0
EOF
    chmod +x "$PREFIX/bin/ltext" "$PREFIX/app/ltext"
    printf "\033[1;32m==> Installed Lube Text %s -> %s/bin/ltext\033[0m\n" "$VERSION" "$PREFIX"
    case ":$PATH:" in
      *":$PREFIX/bin:"*) ;;
      *)
        printf "\nAdd ltext to your PATH:\n"
        printf "  \033[1mexport PATH=\"%s/bin:\$PATH\"\033[0m\n\n" "$PREFIX"
        ;;
    esac
    printf "Launch Lube Text or run headless CLI tools:\n  ltext\n  ltext find \"pattern\" .\n  ltext plugins\n  ltext bench\n"
    exit 0
  fi
fi

# Source build fallback
if ! command -v lube >/dev/null 2>&1 && [ ! -x "$HOME/.lube/bin/lube" ]; then
  printf "  -> Lube runtime not found; installing Lube from %s ...\n" "$LUBE_INSTALLER"
  curl -fsSL "$LUBE_INSTALLER" | sh
fi

LUBE_BIN="$(command -v lube 2>/dev/null || echo "$HOME/.lube/bin/lube")"
LUBE_ROOT="$(dirname "$(dirname "$LUBE_BIN")")"

printf "  -> Cloning Lube Text source (%s) ...\n" "$REPO"
git clone --depth 1 "$REPO.git" "$TMP/lube-text"
make -C "$TMP/lube-text" LUBE_DIR="$LUBE_ROOT"
rm -rf "$PREFIX/app"
mkdir -p "$PREFIX/app"
cp -R "$TMP/lube-text/ltext" "$TMP/lube-text/plugins" "$TMP/lube-text/plugins_npp" "$TMP/lube-text/ui" "$TMP/lube-text/resources" "$PREFIX/app/"
cat > "$PREFIX/bin/ltext" <<EOF
#!/bin/sh
export LTEXT_HOME_APP="$PREFIX/app"
export LUBE_PLUGINS="$PREFIX/app/plugins"
exec "$PREFIX/app/ltext" "\$@"
EOF
chmod +x "$PREFIX/bin/ltext"
printf "\033[1;32m==> Installed Lube Text %s -> %s/bin/ltext\033[0m\n" "$VERSION" "$PREFIX"
