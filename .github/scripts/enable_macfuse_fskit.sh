#!/bin/sh
# Switch macFUSE's file system extensions on for this user of a CI runner, as
# System Settings does. It replaces the user's list of enabled extensions, and
# fails where no extension or no list is there in the end.
set -u

[ "${CI:-}" = true ] || {
    echo "This runs on a CI runner alone: use System Settings" >&2
    exit 1
}

settings="$HOME/Library/Group Containers/group.com.apple.fskit.settings"
list="$settings/enabledModules.plist"

extensions() {
    pluginkit -m -p com.apple.fskit.fsmodule \
        | sed -n 's/^[^a-z]*\(io\.macfuse\.[^(]*\).*/\1/p' | sort -u
}

for _ in 1 2 3 4 5 6 7 8 9 10; do
    ids=$(extensions)
    [ -z "$ids" ] || break
    sleep 1
done

[ -n "$ids" ] || {
    echo "macFUSE's file system extensions are not registered" >&2
    exit 1
}

mkdir -p "$settings"
rm -f "$list"
/usr/libexec/PlistBuddy -c 'Clear array' "$list" > /dev/null
n=0

for id in $ids; do
    pluginkit -e use -i "$id"
    /usr/libexec/PlistBuddy -c "Add :$n string $id" "$list"
    n=$((n + 1))
done

# Both read the list when they start.
killall fskit_agent 2> /dev/null
sudo killall fskitd 2> /dev/null
sleep 2
plutil -p "$list"
