#include "Opencv-Stone-Vision/ColorDetector.h"
#include "Opencv-Stone-Vision/ConfigLoader.h"
#include "Opencv-Stone-Vision/DetectorParams.h"
#include "Opencv-Stone-Vision/CameraSmokeTest.h"
#include "Opencv-Stone-Vision/DepthDetection.h"
#include <opencv2/core/utils/logger.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <iostream>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif


const std::string kPhotoBase = "D:\\VS_Project\\opencv-stone-vision\\images\\20261209_150131_539";

// 读 16 位深度 PNG 包成 DepthFrameData（scaleUnit=1 表示原始值即毫米），
// detect 拟合地面平面后按高度提取石板轮廓，再画到高度图和彩色图上。
static void DepthDetect()
{
	// 深度图：16 位单通道原始值。
	const cv::Mat raw = cv::imread(kPhotoBase + "_depth.png", cv::IMREAD_UNCHANGED);
	if (raw.empty() || raw.type() != CV_16UC1)
	{
		std::cout << "读取失败或不是 16 位单通道图: " << kPhotoBase + "_depth.png" << std::endl;
		return;
	}

	// 彩色图用来叠加轮廓（可选，尺寸不一致就不叠加）。
	cv::Mat color = cv::imread(kPhotoBase + "_color.png", cv::IMREAD_COLOR);
	if (!color.empty() && color.size() != raw.size())
	{
		std::cout << "彩色图和深度图尺寸不一致，不叠加轮廓" << std::endl;
		color.release();
	}

	DepthFrameData frame;
	frame.width = raw.cols;
	frame.height = raw.rows;
	frame.scaleUnit = 1.0f; // 1 表示按原始值处理，不换算
	frame.depth.assign(raw.begin<uint16_t>(), raw.end<uint16_t>());

	depthdetect::DepthOptions options;
	options.minHeightMm = 30; // 比地面高 30 毫米以上算石板上表面
	const depthdetect::DepthDetection result = depthdetect::detect(frame, options);

	// 高度图预览：0 毫米（地面）为黑，150 毫米以上为白。
	const double scale = 255.0 / 150.0;
	cv::Mat height8u;
	result.heightMm.convertTo(height8u, CV_8U, scale);
	cv::Mat preview;
	cv::cvtColor(height8u, preview, cv::COLOR_GRAY2BGR);

	cv::Mat annotated = preview.clone();
	for (const auto& stone : result.stones)
	{
		cv::polylines(annotated, stone.contour, true, cv::Scalar(0, 0, 255), 2);
	}

	// 彩色图上的叠加：提取区域染成半透明绿色，外轮廓画红线。
	cv::Mat onColor;
	if (!color.empty())
	{
		cv::Mat tinted = color.clone();
		tinted.setTo(cv::Scalar(0, 255, 0), result.finalMask);
		cv::addWeighted(tinted, 0.25, color, 0.75, 0, onColor);
		for (const auto& stone : result.stones)
		{
			cv::polylines(onColor, stone.contour, true, cv::Scalar(0, 0, 255), 4);
		}
	}

	const cv::Vec3f& p = result.floorPlane;
	std::cout << "地面平面: z = " << p[0] << "*x + " << p[1] << "*y + " << p[2] << std::endl;
	std::cout << "检测到 " << result.stones.size() << " 块" << std::endl;
	for (const auto& stone : result.stones)
	{
		std::cout << "面积: " << stone.area << " 旋转矩形: " << stone.rotatedBounds.size
			<< " 逼近顶点数: " << stone.approxContour.size() << std::endl;
	}

	// 显示前按比例缩放：宽高都不超过 1280x800，实拍图 2560x1920 全分辨率会超出屏幕。
	const auto show = [](const char* name, const cv::Mat& image)
	{
		const double kMaxW = 1280.0, kMaxH = 800.0;
		const double ratio = std::min(kMaxW / image.cols, kMaxH / image.rows);
		cv::Mat view = image;
		if (ratio < 1.0)
		{
			cv::resize(image, view, cv::Size(), ratio, ratio, cv::INTER_AREA);
		}
		cv::imshow(name, view);
	};
	show("height", preview);
	show("annotated", annotated);
	if (!onColor.empty())
	{
		show("onColor", onColor);
	}
	cv::waitKey(0);
	cv::destroyAllWindows();
}

int main()
{
#ifdef _WIN32
	SetConsoleOutputCP(CP_UTF8);
#endif

	cv::utils::logging::setLogLevel(cv::utils::logging::LOG_LEVEL_WARNING);

	DepthDetect();

	std::cout << "相机封装自测 " << std::endl;
	bool cameraOk = RunCameraSmokeTest();
	std::cout << "自测结果: " << (cameraOk ? "通过" : "失败") << std::endl;

	const std::string yamlPath = "D:\\VS_Project\\opencv-stone-vision\\option.yaml";
	//const std::string path = "D:\\VS_Project\\opencv-stone-vision\\images\\blue_block.jpg";
	ConfigLoader loader;
	DetectorParams parms;
	//bool flag = loader.saveToFile(yamlPath, parms);
	bool flag = loader.loadFromFile(yamlPath,parms);
	std::cout << flag<<std::endl;
	ColorDetector detector(parms);
	detector.getMat();
	return 0;
}
