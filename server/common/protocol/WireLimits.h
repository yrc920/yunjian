#pragma once

namespace wire {
inline constexpr int chatRequestBytes = 8 * 1024;
inline constexpr int chatResponseBytes = 65535 - 4;
inline constexpr int fileChunkBytes = 64 * 1024;
inline constexpr int fileFrameBytes = 128 * 1024;
}
