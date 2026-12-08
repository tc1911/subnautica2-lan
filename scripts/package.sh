#!/usr/bin/env bash
# Builds the DLL and assembles the single drop-in package (one zip for everyone:
# whoever clicks "Create multiplayer" is the host).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${BUILD_DIR:-$root/build/mingw}"
version="$(sed -n 's/^project(sn2lan VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")"
dist="$root/dist"
stage="$dist/SN2LAN"

"$root/scripts/build.sh"

rm -rf "$stage"
mkdir -p "$stage/docs"

cp "$build_dir/dwmapi.dll" "$stage/"
cp "$root/README.md" "$stage/"
cp "$root/LICENSE" "$stage/"
cp "$root/docs/protocol.md" "$root/docs/testing.md" "$stage/docs/"
if [ -f "$root/deploy/frpc.toml" ]; then
    cp "$root/deploy/frpc.toml" "$stage/"
fi

cat > "$stage/README-install.txt" <<TXT
SN2LAN ${version}

Install (no UE4SS needed, one package for host and client):
  0. Steam -> Subnautica 2 -> Properties -> Betas -> choose "experimental"
     (0.2.0.1-141370). Everyone must be on the same branch: the mod only
     patches that build and stays idle on anything else ("unsupported game
     build" in the log; the game itself still runs).
  1. Copy dwmapi.dll into
       Subnautica2\Binaries\Win64\
     (next to Subnautica2-Win64-Test.exe). Do not replace the exe.
     That is the whole install: one DLL, no config file.
  2. Start Steam, log in, then start the game. A second window titled
     "SN2LAN - log console" opens: it shows the log and takes commands.
  3. HOST: click "Create multiplayer" and load your save. The console shows
       net driver hook installed: StaticLoadClass -> UIpNetDriver
       handshake port 7777 (tcp) is listening
       room: open (this machine is listening)
     Publish TCP 7777 and UDP 7777 (same number, two frp proxies:
     type = "tcp" and type = "udp"). frpc.toml in this package is a template;
     edit serverAddr/auth.token first.
  4. GUEST: nothing to configure. Wait for the main menu, then type in the
     console window:
       join <host-ip>:7777
     Examples: "join 118.190.134.70:7777", or "join 192.168.1.20:7777" on a
     LAN. The answer is one of:
       handshake ok, joining ...          -> loading the host's world
       host is online, but it has not clicked Create multiplayer yet
       handshake failed: ...              -> wrong address / frp / firewall
  5. The first join compiles the map's shaders on the guest, which can exceed
     the engine's 60 s timeout ("Connection TIMED OUT" in the game log, back to
     the lobby). Just type "join" again - the second time is fast.
  6. Other commands: "status", "port 7777", "version", "clear", "help".
  7. Identity: with a SteamID you keep your save and items. SonarPlayerId is
     only present when the game can reach api.live.subnautica.net; without it
     you still keep your SteamID, and only a SteamID-less launch is a guest
     (character creation disabled).
  8. Voice chat is unavailable in IP mode (there is no EOS voice session).
  9. The console is a separate window and takes focus away from the game. If the
     game runs exclusive fullscreen it will re-apply its resolution on every
     focus change (the window appears to jump/resize); set the game to
     "Windowed Fullscreen" (borderless) at the monitor's native resolution.
 10. Linux/Proton: launch with WINEDLLOVERRIDES="dwmapi=n,b" %command%
     (or set dwmapi=native,builtin in the prefix registry).
 11. Uninstall: delete dwmapi.dll.

Logs: sn2lan.log next to the DLL. Every player should run the same build:
compare the first console line ("SN2LAN ${version} ...").

Why not UE4SS: no UE4SS build works reliably with this game version (the SN2
fork is stuck on an old build and upstream v4.0.0 crashes after the lobby
loads), so the mod ships its own dwmapi.dll loader.
TXT

rm -f "$dist/SN2LAN-$version.zip"
if command -v zip >/dev/null 2>&1; then
    (cd "$dist" && zip -qr "SN2LAN-$version.zip" SN2LAN)
    archive="$dist/SN2LAN-$version.zip"
else
    (cd "$dist" && tar -czf "SN2LAN-$version.tar.gz" SN2LAN)
    archive="$dist/SN2LAN-$version.tar.gz"
fi
echo "packaged: $archive"
