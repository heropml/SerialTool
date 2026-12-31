#!/bin/sh
# CommTool per-user installer. Replace only a recognizable installation.
set -eu
umask 077
app="$HOME/.local/opt/CommTool"
parent=$(dirname "$app")
desktop="${XDG_DATA_HOME:-$HOME/.local/share}/applications/commtool.desktop"
cli="$HOME/.local/bin/CommTool"
marker=.commtool-managed
mkdir -p "$parent" "$(dirname "$desktop")" "$HOME/.local/bin"
exec 9>"$parent/.commtool-install.lock"
flock -n 9 || { echo "Installation in progress" >&2; exit 1; }
test ! -L "$app" && test ! -L "$app.previous" || exit 1
if test -e "$app"; then
    test -f "$app/$marker" || { test -x "$app/CommTool" && test -d "$app/_internal"; } || exit 1
fi
stamp="$(date +%s).$$"
case "${1:-}" in
 --uninstall)
    test -f "$app/$marker"
    mv "$app" "$app.uninstalled.$stamp"
    if test -f "$desktop" && grep -q '^X-CommTool-Managed=true$' "$desktop"; then
        mv "$desktop" "$desktop.uninstalled.$stamp"
    fi
    if test "$(readlink "$HOME/.local/bin/CommTool" || true)" = "$app/CommTool"; then
        unlink "$HOME/.local/bin/CommTool"
    fi
    exit 0 ;;
 --rollback)
    test -f "$app/$marker" && test -x "$app.previous/CommTool" || exit 1
    mv "$app" "$app.replaced.$stamp"
    mv "$app.previous" "$app" || { mv "$app.replaced.$stamp" "$app"; exit 1; }
    exit 0 ;;
 "") ;;
 *) echo "Usage: $0 [--rollback|--uninstall]" >&2; exit 2 ;;
esac
# Leave unrelated shortcuts and files alone.
if test -e "$cli" || test -L "$cli"; then
    test "$(readlink "$cli" || true)" = "$app/CommTool" || exit 1
fi
if test -e "$desktop" || test -L "$desktop"; then
    test -f "$desktop" && test ! -L "$desktop" || exit 1
    grep -Fxq "Exec=$app/CommTool" "$desktop" ||
        grep -Fxq "Exec=\"$app/CommTool\"" "$desktop" || exit 1
fi
tmp=$(mktemp -d "$parent/.commtool.XXXXXXXX")
start=$(awk '/^__COMMTOOL_PAYLOAD__$/ {print NR + 1; exit}' "$0")
tail -n +"$start" "$0" > "$tmp/content.tgz"
printf '%s  %s\n' '__PAYLOAD_DIGEST__' "$tmp/content.tgz" | sha256sum -c -
tar xzf "$tmp/content.tgz" -C "$tmp"
new="$tmp/CommTool"
test -x "$new/CommTool" && test -f "$new/$marker" && test -x "$new/runtime/bin/python3"
if test -d "$app"; then
    for old in "$app"/* "$app"/.[!.]* "$app"/..?*; do
        if ! test -e "$old" && ! test -L "$old"; then continue; fi
        name=$(basename "$old")
        case "$name" in _internal|CommTool.bin|uninstall.sh) continue ;; esac
        if ! test -e "$new/$name"; then cp -a "$old" "$new/"; fi
    done
fi
# Save a small standalone uninstaller with the same ownership checks.
awk '/^tmp=/{exit} {print}' "$0" > "$new/uninstall.sh"
sed -i 's/^case "${1:-}" in/case "--uninstall" in/' "$new/uninstall.sh"
chmod 700 "$new/uninstall.sh"
cat > "$tmp/commtool.desktop" <<END
[Desktop Entry]
Type=Application
Name=CommTool
Exec="$app/CommTool"
Icon=$app/icon.png
Categories=Utility;
X-CommTool-Managed=true
END
if test -e "$app.previous"; then mv "$app.previous" "$app.previous.$stamp"; fi
if test -d "$app"; then mv "$app" "$app.previous"; fi
if ! mv "$new" "$app"; then
    if test -d "$app.previous"; then mv "$app.previous" "$app"; fi
    exit 1
fi
mv "$tmp/commtool.desktop" "$desktop"
if ! test -L "$cli"; then ln -s "$app/CommTool" "$cli"; fi
rm -f -- "$tmp/content.tgz"
rmdir "$tmp"
echo "Installed $app"
exit 0
__COMMTOOL_PAYLOAD__
