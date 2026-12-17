#!/usr/bin/env bash
# Ubuntu 24.04 x64 CI only. Extract fixed Noble packages locally without installing.
set -euo pipefail
exe="$(realpath "$1")"
tmp="$(mktemp -d)"
cd "$tmp"
fetch() {
    curl --retry 3 -fsSL "https://archive.ubuntu.com/ubuntu/pool/$1" -o package.deb
    echo "$2  package.deb" | sha256sum -c -
    dpkg-deb -x package.deb .
}
fetch main/v/vulkan-loader/libvulkan1_1.3.275.0-1build1_amd64.deb ccf4fe8f4461442f27ea2494c7ae650b60bd396fec2688b0c44a27d66a222f74
fetch main/l/llvm-toolchain-17/libllvm17t64_17.0.6-9ubuntu1_amd64.deb 1863b5459ca4a6691f5e039e76157f074ee08b48176267642ee4dfea065f5db4
fetch main/m/mesa/mesa-vulkan-drivers_24.0.5-1ubuntu1_amd64.deb 46cb5118b2d767ce30e9bddba1602265317e097c9668e5cbfa4102c061d3f126
fetch universe/v/vulkan-validationlayers/vulkan-validationlayers_1.3.275.0-1_amd64.deb 3f5e9b53fbaabe32d770d3608912c04a33b8683385df9a5472fe062c16850746
export LD_LIBRARY_PATH="$tmp/usr/lib/x86_64-linux-gnu"
export VK_DRIVER_FILES="$tmp/cpu.json"
sed "s|/usr/lib/|$tmp/usr/lib/|" usr/share/vulkan/icd.d/lvp*.json > cpu.json
export VK_LAYER_PATH="$tmp/usr/share/vulkan/explicit_layer.d"
export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
export VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
export MESA_SHADER_CACHE_DIR="$tmp/cache"
"$exe" --list-adapters | grep 'type=Cpu'
if "$exe" --benchmark --smoke; then echo "Silent CPU fallback"; exit 1; fi
if [[ "${QWFG_SCALE_ONLY:-0}" != 1 ]]; then
for size in "" --720p --1080p; do
    for path in native half; do
        args=()
        if [[ "$path" == half ]]; then args+=(--reduced); fi
        "$exe" --benchmark --adapter 0 --software --smoke $size "${args[@]}" 2>&1 | tee "$path.txt"
        grep -q 'llvmpipe.*SOFTWARE SMOKE ONLY' "$path.txt"
        grep -q "^fg_path=$path " "$path.txt"
        test "$(grep -c '^validation=' "$path.txt")" = 4
        grep -q '^vulkan_timestamp valid=4/4 median_ms=' "$path.txt"
        grep -q '^host_submit_and_fence_wait valid=4/4 median_ms=' "$path.txt"
        if grep -Ei 'validation error|VUID-|SYNC-HAZARD|ERROR' "$path.txt"; then exit 1; fi
    done
    for stage in downscale engine upscale; do
        grep -q "^${stage}_gpu valid=4/4 median_ms=" half.txt
    done
    grep -q '^static_resampled_rgb8_mae=' half.txt
    # Compare identical full-size scenes. Software time is diagnostic only.
    diff <(grep '^mode=' native.txt) <(grep '^mode=' half.txt)
    diff <(cut -d' ' -f1-2 native.txt | grep '^validation=') <(cut -d' ' -f1-2 half.txt | grep '^validation=')
    echo "Lavapipe only: ${size:-tiny}"
    grep -H '^vulkan_timestamp' native.txt half.txt
done
fi
for path in balanced adaptive; do
    "$exe" --benchmark --adapter 0 --software --smoke "--$path" 2>&1 | tee "$path.txt"
    grep -q '^fg_path=balanced ' "$path.txt"
    expected=4
    if [[ "$path" == adaptive ]]; then expected=7; fi
    test "$(grep -c '^validation=' "$path.txt")" = "$expected"
    grep -q '^vulkan_timestamp valid=4/4 median_ms=' "$path.txt"
    if grep -Ei 'validation error|VUID-|SYNC-HAZARD|ERROR' "$path.txt"; then exit 1; fi
done
