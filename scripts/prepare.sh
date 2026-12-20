#!/usr/bin/env bash
# Export only the required trees at the tested revisions, without .git or local changes.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
lib_dir=${1:-"$root/../libSource"}
if [[ -d "$lib_dir" ]]; then lib_dir=$(cd "$lib_dir" && pwd); fi
cd "$root"
mkdir -p .docker-input
stage=$(mktemp -d .docker-input/tmp.XXXXXXXX)
trap 'rm -rf -- "$stage"' EXIT
export_tree() {
  local name=$1 url=$2 revision=$3 repo
  shift 3
  repo="$lib_dir/$name"
  if ! git -C "$repo" cat-file -e "$revision^{commit}" 2>/dev/null; then
    repo="$stage/git-$name"
    git init -q "$repo"
    git -C "$repo" fetch --depth=1 "$url" "$revision"
  fi
  mkdir -p "$stage/libSource/$name"
  git -C "$repo" archive "$revision" "$@" | tar -x -C "$stage/libSource/$name"
}
export_tree cpp-service-kit https://github.com/Dairenwen/cpp-service-kit.git b764177ad8fbffc53f4be99c316cf893fbef55f6 cmake source
export_tree OpenXLSX https://github.com/troldal/OpenXLSX.git 5723411d47643ce3b5b9994064c26ca8cd841f13 OpenXLSX
export_tree ModelBridge https://github.com/Dairenwen/ModelBridge.git d0c63f5b8fb23877d6f4b932ff9d7edd5ddcacd7 SDK Release/ModelBridge-source.tar.gz
rm -rf .docker-input/libSource
mv "$stage/libSource" .docker-input/
