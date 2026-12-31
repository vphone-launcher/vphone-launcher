#!/bin/bash
# app/build.sh: builds the app into build/vphone
cd "$(dirname "$(realpath "$0")")" || exit 1
[ -f ../build/app/build.ninja ] || cmake -G Ninja -B ../build/app -DCMAKE_BUILD_TYPE=Release . > /dev/null || exit 1
ninja -C ../build/app > ../build/app.out 2>&1 || { grep -A4 'error' ../build/app.out; exit 1; }
cp -u ../build/app/vphone ../build/vphone.new && mv ../build/vphone.new ../build/vphone
