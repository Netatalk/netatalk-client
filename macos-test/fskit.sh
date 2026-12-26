#!/bin/sh
# Turn macFUSE's FSKit module on, as System Settings does for the user.
set -x
pluginkit -m -p com.apple.fskit.fsmodule -v
ids=$(pluginkit -m -p com.apple.fskit.fsmodule | grep -i macfuse | sed 's/^[^a-z]*//; s/(.*//')
if [ -z "$ids" ]; then
    find /Library/Filesystems/macfuse.fs /Applications -maxdepth 6 -name '*.appex' 2>/dev/null
    find /Library/Filesystems/macfuse.fs /Applications -maxdepth 6 -name '*.app' -ipath '*fuse*' 2>/dev/null | while read -r app; do
        /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$app"
        find "$app" -name '*.appex' -exec pluginkit -a {} \;
    done
    sleep 3
    ids=$(pluginkit -m -p com.apple.fskit.fsmodule | grep -i macfuse | sed 's/^[^a-z]*//; s/(.*//')
fi
echo "modules: $ids"
d="$HOME/Library/Group Containers/group.com.apple.fskit.settings"
mkdir -p "$d"
rm -f "$d/enabledModules.plist"
/usr/libexec/PlistBuddy -c 'Clear array' "$d/enabledModules.plist"
n=0
for id in $ids; do
    pluginkit -e use -i "$id"
    /usr/libexec/PlistBuddy -c "Add :$n string $id" "$d/enabledModules.plist"
    n=$((n + 1))
done
plutil -p "$d/enabledModules.plist"
killall fskit_agent; sudo killall fskitd
sleep 2
pluginkit -m -p com.apple.fskit.fsmodule -v
