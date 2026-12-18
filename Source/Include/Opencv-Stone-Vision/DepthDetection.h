#pragma once
// 深度图石板轮廓提取（拟合地面平面，按相对地面的高度提取）。
// 迁移自 muyan-stone-glue 项目 Source/Include/Algorithm/DepthDetection.h（来源版本 3e02ce1a）。
// 适配说明：
// 1. 去掉了 DLL 导出宏 ALGORITHM_API（demo 是 exe 工程，直接编译进主程序）；
// 2. 直接使用 demo 图漾 SDK 侧的 DepthFrameData（全局命名空间，uint16_t 深度 + scaleUnit），
//    不包含正式项目里梅卡曼德 SDK 的 DepthFrameData 修改（float 深度）。
// 算法逻辑与正式项目保持一致，便于练手对照。

#include "DepthCamera/DepthFrame.h"
#include <opencv2/core.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace depthdetect
{
    struct DepthOptions { // 深度图石板检测参数（按相对地面的高度提取）。
        cv::Rect roi;                 // 检测区域，默认空矩形表示整图。
        float minHeightMm = 30.0f;    // 比地面高出多少毫米才算石板上表面。
        float floorTolMm = 12.0f;     // 像素深度与拟合出的地面平面相差多少毫米以内，算作地面上的点。
        int floorIterations = 3;      // 地面平面重新拟合的次数，每次都用上一轮的平面筛掉离群点。
        int medianKSize = 5;          // 中值滤波核大小，1 表示禁用，否则只能是 3 或 5。
        int openKernelSize = 3;       // 开运算核大小，去除孤立噪点；1 表示禁用。
        int closeKernelSize = 7;      // 闭运算核大小，填补反光造成的空洞；1 表示禁用。
        double minAreaRatio = 0.05;   // 最小轮廓面积占检测区域面积的比例。
        double maxAreaRatio = 0.98;   // 最大轮廓面积占检测区域面积的比例。
        bool largestOnly = true;      // 是否只保留面积最大的一块。
        uint16_t invalidRaw = 0;      // 视为无效的原始深度值。
        std::string debugDir;         // 非空则把各阶段中间图存到该目录。
    };

    struct DepthStone { // 单块石板的轮廓。
        std::vector<cv::Point> contour; // 石板外轮廓，整图坐标。
        std::vector<cv::Point> approxContour; // 多边形逼近后的轮廓，只保留主要顶点（石板通常为四角），整图坐标。
        cv::Rect bounds;                // 整图中的轴对齐外接矩形。
        cv::RotatedRect rotatedBounds;  // 整图中的最小面积旋转外接矩形。
        double area = 0;                // 轮廓面积，单位为平方像素。
        bool touchesBorder = false;     // 是否接触检测区域边界。
    };

    struct DepthDetection { // 检测结果及各阶段中间数据。
        cv::Rect roi;              // 实际检测区域；默认空矩形已展开成整图矩形。

        cv::Mat validMask;         // 255 = 该像素有有效深度；检测区域尺寸。
        cv::Mat filteredMm;        // 中值滤波后的深度，单位毫米，CV_32F；检测区域尺寸。
        cv::Vec3f floorPlane;      // 地面平面 z = a*x + b*y + c，x、y 为检测区域内坐标，z 为毫米。
        cv::Mat heightMm;          // 相对地面的高度，单位毫米，CV_32F；无效点为 0；检测区域尺寸。
        cv::Mat thresholdMask;     // 高度阈值之后：白色 = 高于地面 minHeightMm 以上且有效。
        cv::Mat cleanedMask;       // 开/闭运算之后：检查噪点和空洞是否处理干净。
        cv::Mat finalMask;         // 整图尺寸，白色 = 最终石板内部，孔洞已填实。

        int foregroundPixels = 0;  // 形态学之后的前景像素数。
        std::vector<DepthStone> stones; // 最终候选，按面积从大到小排列；可能为空。
    };

    DepthDetection detect(const DepthFrameData& frame,
        const DepthOptions& options = DepthOptions{});
}
