#include "Opencv-Stone-Vision/DepthDetection.h"
#include <opencv2/imgproc.hpp> 
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <algorithm>
#include <utility>

namespace depthdetect
{
    namespace
    {

        // 校验图像和参数，返回实际检测区域；不合法则抛出异常。
        cv::Rect validate(const DepthFrameData& frame, const DepthOptions& options)
        {
            // 帧必须完整：宽高非 0，且数组长度等于 宽 × 高。
            if (!frame.IsValid())
                throw std::invalid_argument("Frame must be a nonempty depth frame (width, height > 0 and depth.size() == width * height).");

            // 换算系数必须大于 0，否则所有深度都会变成 0 毫米。
            if (!(frame.scaleUnit > 0.0f))
                throw std::invalid_argument("frame.scaleUnit must be > 0, received " + std::to_string(frame.scaleUnit) + ".");

            // 高度阈值和平面容差必须大于 0，否则所有像素都会被当成地面或石板。
            if (!(options.minHeightMm > 0.0f) || !(options.floorTolMm > 0.0f))
                throw std::invalid_argument("minHeightMm and floorTolMm must be > 0.");

            // 至少拟合一次，否则得不到地面平面。
            if (options.floorIterations < 1)
                throw std::invalid_argument("floorIterations must be >= 1.");

            // CV_32F 的中值滤波只支持核 3 和 5，1 表示禁用。
            const int median = options.medianKSize;
            if (median != 1 && median != 3 && median != 5)
                throw std::invalid_argument("medianKSize must be 1, 3 or 5 (1 disables).");

            // 形态学核须为 1~101 的奇数，1 表示禁用对应运算。
            const auto validKernel = [](int size) { return size >= 1 && size <= 101 && size % 2 == 1; };
            if (!validKernel(options.openKernelSize) || !validKernel(options.closeKernelSize))
                throw std::invalid_argument("openKernelSize/closeKernelSize must be odd integers in [1, 101]; 1 disables.");

            // 面积比例须为有限数，且满足 0 < 最小值 < 最大值 <= 1。
            if (!std::isfinite(options.minAreaRatio) || !std::isfinite(options.maxAreaRatio) ||
                options.minAreaRatio <= 0 || options.minAreaRatio >= options.maxAreaRatio ||
                options.maxAreaRatio > 1)
                throw std::invalid_argument("Area ratios must satisfy 0 < minAreaRatio < maxAreaRatio <= 1.");

            // 默认空矩形展开为整张深度图。
            const cv::Rect roi = options.roi == cv::Rect() ?
                cv::Rect(0, 0, frame.width, frame.height) : options.roi;

            // 检测区域必须有效且完全位于图内；使用 64 位加法防止溢出。
            if (roi.x < 0 || roi.y < 0 || roi.width <= 0 || roi.height <= 0 ||
                static_cast<int64_t>(roi.x) + roi.width > frame.width ||
                static_cast<int64_t>(roi.y) + roi.height > frame.height)
                throw std::invalid_argument("ROI must be a positive rectangle fully inside the depth map.");
            return roi;
        }

        // 地面样本少于这个数就认为画面里基本看不到地面，拟合结果不可信。
        constexpr int kMinFloorSamples = 2000;

        // 最小二乘拟合地面平面：z = a*x + b*y + c，x、y 为检测区域内坐标，z 为毫米。
        // 只使用 sampleMask 为 255 的像素，并按 stride 抽样以减少计算量。
        cv::Vec3d fitFloorPlane(const cv::Mat& depthMm, const cv::Mat& sampleMask, int stride)
        {
            // 法方程 [Sxx Sxy Sx; Sxy Syy Sy; Sx Sy n] * (a, b, c) = (Sxz, Syz, Sz)。
            double Sxx = 0, Sxy = 0, Sx = 0, Syy = 0, Sy = 0, Sxz = 0, Syz = 0, Sz = 0, n = 0;
            for (int y = 0; y < depthMm.rows; y += stride)
            {
                const float* depth = depthMm.ptr<float>(y);
                const uchar* mask = sampleMask.ptr<uchar>(y);
                for (int x = 0; x < depthMm.cols; x += stride)
                {
                    if (!mask[x])
                        continue;
                    const double fx = x, fy = y, fz = depth[x];
                    Sxx += fx * fx; Sxy += fx * fy; Sx += fx;
                    Syy += fy * fy; Sy += fy;
                    Sxz += fx * fz; Syz += fy * fz; Sz += fz; ++n;
                }
            }
            const cv::Matx33d A(Sxx, Sxy, Sx,
                                Sxy, Syy, Sy,
                                Sx,  Sy,  n);
            const cv::Vec3d B(Sxz, Syz, Sz);
            cv::Vec3d abc;
            cv::solve(A, B, abc, cv::DECOMP_SVD);
            return abc;
        }

        // 由平面系数生成与深度图同尺寸的平面深度图。
        cv::Mat makePlaneImage(const cv::Vec3d& abc, cv::Size size)
        {
            cv::Mat plane(size, CV_32F);
            for (int y = 0; y < size.height; ++y)
            {
                float* row = plane.ptr<float>(y);
                const double start = abc[1] * y + abc[2];
                for (int x = 0; x < size.width; ++x)
                    row[x] = static_cast<float>(start + abc[0] * x);
            }
            return plane;
        }

    } // namespace

    // 拟合地面平面，按“相对地面的高度”提取石板轮廓，返回轮廓及各阶段数据。
    DepthDetection detect(const DepthFrameData& frame, const DepthOptions& options)
    {
        DepthDetection result;
        result.roi = validate(frame, options);

        // 原始数组包成 Mat：不复制数据，只借用 frame.depth 的内存；全程只读，不修改相机数据。
        const cv::Mat raw16(frame.height, frame.width, CV_16UC1,
                            const_cast<uint16_t*>(frame.depth.data()));

        // 原始值 × scaleUnit = 毫米：只换算检测区域内的像素；convertTo 内部分配内存，work 自己拥有数据。
        cv::Mat work;
        raw16(result.roi).convertTo(work, CV_32F, frame.scaleUnit);

        // 有效点掩膜。原始值不等于无效值为 255，否则为 0；它本身就是检测区域尺寸，无需再裁剪。
        const cv::Mat rawRoi = raw16(result.roi);
        cv::compare(rawRoi, cv::Scalar(options.invalidRaw), result.validMask, cv::CMP_NE);

        // 中值滤波抑制单点噪声。
        // 已知局限：邻域内的无效值会作为 0 毫米参与排序，无效点过半时输出会被带偏，留待后续用有效掩膜填补。
        if (options.medianKSize > 1)
        {
            cv::medianBlur( work,result.filteredMm, options.medianKSize);
        }
        else
        {
            result.filteredMm = work.clone();
        }

        // 拟合地面平面。
        // 第 1 轮的地面样本取“最远的一部分像素”：地面是画面里最远的大片平面。
        // 阈值取 中位数 + (第 98 百分位 - 中位数) / 2，不需要现场填写任何深度值。
        {
            std::vector<float> values;
            values.reserve(result.filteredMm.total() / 4);
            for (int y = 0; y < result.filteredMm.rows; y += 2)
            {
                const float* depth = result.filteredMm.ptr<float>(y);
                const uchar* mask = result.validMask.ptr<uchar>(y);
                for (int x = 0; x < result.filteredMm.cols; x += 2)
                    if (mask[x])
                        values.push_back(depth[x]);
            }
            if (values.size() < kMinFloorSamples / 4)
                throw std::runtime_error("Too few valid depth pixels to fit the floor plane.");

            std::sort(values.begin(), values.end());
            const float median = values[values.size() / 2];
            const float p98 = values[values.size() * 98 / 100];
            const float farThreshold = median + (p98 - median) / 2.0f;

            cv::Mat sampleMask;
            cv::compare(result.filteredMm, farThreshold, sampleMask, cv::CMP_GE);
            cv::bitwise_and(sampleMask, result.validMask, sampleMask);

            // 之后每一轮：只保留与上一轮平面相差 floorTolMm 以内的像素重新拟合。
            // 这样靠近石板的地面像素也会被纳入，深度噪声大的点会被排除。
            for (int iteration = 0; ; ++iteration)
            {
                if (cv::countNonZero(sampleMask) < kMinFloorSamples)
                    throw std::runtime_error(
                        "Too few floor pixels to fit the floor plane; keep the floor visible around the stone.");

                result.floorPlane = fitFloorPlane(result.filteredMm, sampleMask, 2);
                if (iteration >= options.floorIterations)
                    break;

                cv::Mat residual;
                cv::absdiff(makePlaneImage(result.floorPlane, result.filteredMm.size()), result.filteredMm, residual);
                cv::compare(residual, options.floorTolMm, sampleMask, cv::CMP_LE);
                cv::bitwise_and(sampleMask, result.validMask, sampleMask);
            }
        }

        // 高度图：平面深度 - 实际深度，地面约为 0，石板上表面约为它离地的高度；无效点置 0。
        result.heightMm = makePlaneImage(result.floorPlane, result.filteredMm.size()) - result.filteredMm;
        {
            cv::Mat invalidMask;
            cv::bitwise_not(result.validMask, invalidMask);
            result.heightMm.setTo(0.0f, invalidMask);
        }

        // 高度阈值：高于地面 minHeightMm 以上且有效，才是前景。
        cv::Mat heightMask;
        cv::compare(result.heightMm, options.minHeightMm, heightMask, cv::CMP_GT);
        cv::bitwise_and(heightMask, result.validMask, result.thresholdMask);

        // 形态学去噪。
        // OpenCV 做腐蚀时默认把图像边界外当作"前景"，闭运算会让靠近检测区域边缘的背景被误填成前景。
        // 所以先在四周补一圈 0，运算完再裁回原尺寸，边界处的行为才正确。补边宽度取最大核的半径。
        const int pad = (std::max(options.openKernelSize, options.closeKernelSize) - 1) / 2;
        cv::Mat padded;
        cv::copyMakeBorder(result.thresholdMask, padded, pad, pad, pad, pad, cv::BORDER_CONSTANT, cv::Scalar(0));
        if(options.openKernelSize>1)
        {
            // 开运算去除孤立飞点。
            cv::Mat openKernel;
            openKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(options.openKernelSize, options.openKernelSize));
            cv::morphologyEx(padded, padded, cv::MORPH_OPEN, openKernel);
        }
        if (options.closeKernelSize > 1)
        {
            // 闭运算填补反光造成的小空洞。
            cv::Mat closeKernel;
            closeKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(options.closeKernelSize, options.closeKernelSize));
            cv::morphologyEx(padded, padded, cv::MORPH_CLOSE, closeKernel);
        }
        result.cleanedMask = padded(cv::Rect(pad, pad, result.roi.width, result.roi.height)).clone();
        result.foregroundPixels = cv::countNonZero(result.cleanedMask);
        std::vector<std::vector<cv::Point>> contours;
        cv::findContours(result.cleanedMask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE,result.roi.tl());
        
        // 第 7 步：面积比例换算成检测区域中的实际面积阈值。
        const double roiArea = static_cast<double>(result.roi.width) * result.roi.height;
        const double minimumArea = options.minAreaRatio * roiArea;
        const double maximumArea = options.maxAreaRatio * roiArea;

        for (auto& contour : contours)
        {
            // 剔除过小或过大的轮廓。
            double area = cv::contourArea(contour);
            if (area < minimumArea || area > maximumArea)
            {
                continue;
            }
            double length = cv::arcLength(contour, true);
            // 精度取周长的 1%，但不低于 1.5 像素：形态学会把直角磨圆约 1 像素，阈值太小会把一个角记成两个顶点。
            double epsilon = std::max(1.5, length * 0.01);
            std::vector<cv::Point> approxContour;
            cv::approxPolyDP(contour, approxContour, epsilon, true);
            cv::Rect boundRect = boundingRect(contour);
            cv::RotatedRect rotRect = cv::minAreaRect(contour);

            // 合格的才追加进结果， stones 中不留空元素。
            DepthStone item;
            item.contour = std::move(contour);
            item.approxContour = std::move(approxContour);
            item.area = area;
            item.bounds = boundRect;
            item.rotatedBounds = rotRect;
            item.touchesBorder = boundRect.x <= result.roi.x || boundRect.y <= result.roi.y ||
                boundRect.br().x >= result.roi.br().x || boundRect.br().y >= result.roi.br().y;
            result.stones.push_back(std::move(item));
        }

        // 面积从大到小排序；面积相同时按从上到下、从左到右排列。
        std::sort(result.stones.begin(), result.stones.end(), [](const DepthStone& a, const DepthStone& b) {
            if (a.area != b.area)
                return a.area > b.area;
            if (a.bounds.y != b.bounds.y)
                return a.bounds.y < b.bounds.y;
            return a.bounds.x < b.bounds.x;
            });

        // 按配置仅保留面积最大的一块。
        if (options.largestOnly && result.stones.size() > 1)
            result.stones.resize(1);

        // 第 8 步：整图大小的最终掩膜，把保留的轮廓内部填实，孔洞一并填为白色。
        result.finalMask = cv::Mat::zeros(frame.height, frame.width, CV_8U);
        for (const auto& item : result.stones)
        {
            cv::drawContours(result.finalMask, std::vector<std::vector<cv::Point>>{item.contour},
                0, cv::Scalar(255), cv::FILLED);
        }
        return result;
    }

} // namespace depthdetect
