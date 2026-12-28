#!/bin/sh
# Builds splvm and signs it locally with the entitlement VMs need.
cd "$(dirname "$0")" && mkdir -p ../build &&
xcrun swiftc -O -swift-version 5 -o ../build/splvm splvm.swift &&
codesign -f -s - --entitlements entitlements.plist ../build/splvm
