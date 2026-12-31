#!/bin/sh
# 仅在显式执行内部候选安装器时写入当前用户的独立应用目录。
set -eu
umask 077
parent="$HOME/.local/opt"
app="$parent/CommToolQt6-Candidate"
desktop="${XDG_DATA_HOME:-$HOME/.local/share}/applications/CommToolQt6-Candidate.desktop"
marker=.commtool-qt6-candidate
mkdir -p "$parent" "$(dirname "$desktop")"
case "${1:-}" in
 --uninstall)
    test -f "$app/$marker"
    mv "$app" "$app.uninstalled.$(date +%s).$$"
    if test -f "$desktop" && grep -q '^X-CommTool-Qt6-Candidate=true$' "$desktop"; then
        mv "$desktop" "$desktop.uninstalled.$(date +%s).$$"
    fi
    echo "Candidate removed from menu. App files archived under $parent."
    exit 0 ;;
 --rollback)
    test -f "$app/$marker" && test -f "$app.previous/$marker" || exit 1
    saved="$app.replaced.$(date +%s).$$"
    mv "$app" "$saved"
    mv "$app.previous" "$app" || { mv "$saved" "$app"; exit 1; }
    exit 0 ;;
 "") ;;
 *) echo "Usage: $0 [--rollback|--uninstall]" >&2; exit 2 ;;
esac
if test -e "$app"; then
    test -f "$app/$marker" && test ! -e "$app.previous" || exit 1
fi
if test -e "$desktop"; then
    grep -q '^X-CommTool-Qt6-Candidate=true$' "$desktop" || exit 1
fi
tmp=$(mktemp -d "$parent/.qt6-install.XXXXXXXX")
start=$(awk '/^__COMMTOOL_PAYLOAD__$/ {print NR + 1; exit}' "$0")
tail -n +"$start" "$0" > "$tmp/content.tgz"
printf '%s  %s\n' '__PAYLOAD_DIGEST__' "$tmp/content.tgz" | sha256sum -c -
tar xzf "$tmp/content.tgz" -C "$tmp"
test -x "$tmp/CommToolQt6/CommToolQt6"
test -f "$tmp/CommToolQt6/$marker"
if test -d "$app"; then mv "$app" "$app.previous"; fi
if ! mv "$tmp/CommToolQt6" "$app"; then
    if test -d "$app.previous"; then mv "$app.previous" "$app"; fi
    exit 1
fi
cat > "$desktop" <<END
[Desktop Entry]
Type=Application
Name=CommTool Qt6 Candidate
Exec="$app/CommToolQt6"
Icon=$app/icon.png
Categories=Utility;
X-CommTool-Qt6-Candidate=true
END
rm -f -- "$tmp/content.tgz"
rmdir "$tmp"
echo "Installed $app"
exit 0
__COMMTOOL_PAYLOAD__
