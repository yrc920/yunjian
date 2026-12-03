#!/bin/bash

# 编译业务程序。第三方依赖已预编译进镜像，这里只编译项目自身代码，
# 命中 ccache 时通常一两分钟完成。产物提交号供 entrypoint 判断是否需要重编。

set -euo pipefail

SRC=/workspace/server
JOBS="${BUILD_JOBS:-1}"

cd "${SRC}"

echo "[build] 配置 CMake"
cmake --preset linux-docker -DBUILD_TESTING=OFF

echo "[build] 编译（-j ${JOBS}）"
cmake --build --preset linux-docker --parallel "${JOBS}"

git -C "${SRC}" rev-parse HEAD > "${SRC}/build/linux-docker/.built-commit"
echo "[build] 产物："
ls -1 "${SRC}/build/linux-docker/bin"
echo "[build] ccache：$(ccache -s 2>/dev/null | grep -E 'Hits|Misses' | tr '\n' ' ')"
