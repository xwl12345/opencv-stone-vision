#pragma once
#include <cstdint>
#include <vector>

struct DepthFrameData
{
    //深度
    int      width = 0;
    int      height = 0;
    float    scaleUnit = 0.0f;    // 原始值 × scaleUnit = 毫米
    uint64_t timestampNs = 0;
    std::vector<uint16_t> depth;    // 原始深度，行优先紧密排列

    //彩色
    int textureWidth = 0;           //彩色流分辨率
    int textureHeight = 0;
    std::vector<uint8_t> texture;   //BGR24：3字节/像素，行优先

    bool HasTexture() const { return textureWidth > 0 && texture.size() == size_t(textureWidth) * textureHeight * 3; }

    bool IsValid() const { return width > 0 && height > 0 && depth.size() == size_t(width) * height; }
};
