#!/bin/bash
# Makes the branch to send, under your name and with your sign-off:
#   upstream/apply.sh [FOLDER] [NAME EMAIL]
# Clones openzfs-fork into FOLDER (by default ../openzfs-memory-pressure), or
# uses the clone that's there.  Without NAME and EMAIL, git's own are used.
# It pushes nothing.
set -e -o pipefail
here=$(cd "$(dirname "$0")" && pwd)
to=${1:-$here/../../openzfs-memory-pressure}
name=${2:-$(git config --global user.name || true)}
mail=${3:-$(git config --global user.email || true)}
case $mail in
""|*.local) echo "git's email is '$mail': give yours: upstream/apply.sh FOLDER 'NAME' EMAIL"; exit 1;;
esac
[ -n "$name" ] || { echo "git has no name for you: give NAME and EMAIL"; exit 1; }
pin=db8b02fcd867455d3b6e43f0a776b2f09a8401de
[ -d "$to/.git" ] || git clone -b development https://github.com/openzfsonosx/openzfs-fork "$to"
cd "$to"
git config user.name "$name"; git config user.email "$mail"
git checkout -b memory-pressure "$pin"
git am "$here"/000*.patch
git rebase -q --exec "git commit -q --amend --reset-author --no-edit -s" "$pin"
git log --format='%h %an <%ae>  %s' "$pin"..
echo "ready in $to, branch memory-pressure"
