#!/bin/bash
# Writes the few UTM settings that vz-kext-loader reads: config.sh BUNDLE NAME
cat > "$1/config.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>Backend</key><string>Apple</string>
<key>Information</key><dict>
	<key>Name</key><string>$2</string>
	<key>UUID</key><string>$(uuidgen)</string>
</dict>
<key>System</key><dict>
	<key>Architecture</key><string>aarch64</string>
	<key>Boot</key><dict><key>OperatingSystem</key><string>macOS</string></dict>
	<key>MacPlatform</key><dict><key>AuxiliaryStoragePath</key><string>AuxiliaryStorage</string></dict>
</dict>
</dict></plist>
EOF
