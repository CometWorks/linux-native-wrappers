#!/usr/bin/env bash
#
# Fetches the build inputs of libNvNgxWrapper.so into <directory>, at pinned versions:
#
#   <directory>/DLSS            NVIDIA DLSS SDK: NGX headers, lib/Linux_x86_64/libnvsdk_ngx.a and
#                               LICENSE.txt (the NVIDIA RTX SDKs License)
#   <directory>/Vulkan-Headers  Khronos Vulkan headers
#
# Neither is committed to this repository. Configure CMake with
# -DDLSS_SDK=<directory>/DLSS -DVULKAN_HEADERS=<directory>/Vulkan-Headers to build the wrapper.
# An existing fetch at the pinned versions is reused.
#
# Usage:
#
#   tools/fetch_dlss_sdk.sh <directory>
#
# Requires git and sha256sum.

set -euo pipefail

directory="$(realpath -m -- "${1:?usage: fetch_dlss_sdk.sh <directory>}")"

# DLSS SDK 310.9.16
dlss_commit=9981c6350dc58c0ce21f024fd65e31e851c31689
ngx_library_sha256=d3c50bb0d9624fc35e502a8e929b8fc1e2b505017ebdb84c0d5b627e11a235df
vulkan_tag=v1.4.371

mkdir -p -- "$directory"

dlss="$directory/DLSS"
if [ ! -f "$dlss/.fetched-$dlss_commit" ]; then
    rm -rf -- "$dlss"
    git init -q "$dlss"
    git -C "$dlss" remote add origin https://github.com/NVIDIA/DLSS.git
    git -C "$dlss" sparse-checkout set --no-cone '/include/*' '/lib/Linux_x86_64/libnvsdk_ngx.a' '/LICENSE.txt'
    git -C "$dlss" fetch -q --depth 1 --filter=blob:none origin "$dlss_commit"
    git -C "$dlss" checkout -q FETCH_HEAD
    touch "$dlss/.fetched-$dlss_commit"
fi
printf '%s  %s\n' "$ngx_library_sha256" "$dlss/lib/Linux_x86_64/libnvsdk_ngx.a" | sha256sum --check --quiet

vulkan="$directory/Vulkan-Headers"
if [ ! -f "$vulkan/.fetched-$vulkan_tag" ]; then
    rm -rf -- "$vulkan"
    git -c advice.detachedHead=false clone -q --depth 1 --branch "$vulkan_tag" https://github.com/KhronosGroup/Vulkan-Headers.git "$vulkan"
    touch "$vulkan/.fetched-$vulkan_tag"
fi
