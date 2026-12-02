#!/bin/bash

# 先完成构建，再记录产物对应的提交，供启动脚本判断是否需要重新构建。

# 编译项目。第三方依赖已预编译，这里只编译自己的代码
set -euo pipefail

SRC=/workspace/server
JOBS="${BUILD_JOBS:-1}"

cd "${SRC}" || exit 1

echo "[build] 配置 CMake"
cmake --preset linux-docker -DBUILD_TESTING=OFF

echo "[build] 编译（-j ${JOBS}）"
cmake --build --preset linux-docker --parallel "${JOBS}" || exit 1

git -C "${SRC}" rev-parse HEAD > "${SRC}/build/linux-docker/.built-commit"
echo "[build] 产物："
ls -1 "${SRC}/build/linux-docker/bin"
