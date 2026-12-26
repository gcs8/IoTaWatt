#!/bin/bash
# pod.sh DIR COMMIT PARTS [accept.py options]: in a hermes-jobs pod. Leaves the per-part results in tools/accept/res
set -e; ROOT=$PWD; D=$1; H=$2; P=$3; shift 3
git fetch -q --depth 1 origin f645a3c64888d6a66e37f060075ec471b69d2d8a a73ca7638c40610da821c7a23e1a614d2663387b $H
git fetch -q --depth 1 origin a73ca7638c40610da821c7a23e1a614d2663387b; git fetch -q --depth 1 origin $H
git fetch -q --depth 1 origin lab/storage-model-check:refs/remotes/origin/lab/storage-model-check
mkdir -p tools/accept/res; cd $D; python accept.py $H --repo $ROOT --work /tmp/w --out /tmp/o --jobs 4 --parts $P "$@" | tail -4 || true
cp /tmp/w/cache/*.txt $ROOT/tools/accept/res/; ls $ROOT/tools/accept/res | wc -l
