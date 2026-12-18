#pragma once
#include "DepthCamera/DepthFrame.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "DepthCamera/DepthCameraExport.h"

enum class DepthCameraState
{
	Unknown,
	NotFound,
	Occupied,
	Opened,
	Closed,
	Capturing,
	Offlined,
	Error,
	Reconnecting,
	ReconnectSuccess
};

struct DepthCameraDesc 
{
	std::string serialNumber, model, ip, firmwareVersion;
};

class DEPTH_CAMERA_API DepthCameraControl
{
public:
	DepthCameraControl();
	~DepthCameraControl();
	DepthCameraControl(const DepthCameraControl& other) = delete;
	DepthCameraControl& operator=(const DepthCameraControl&) = delete;

	static bool InitSdk(bool useDirectCall = true);
	static void ShutDownSdk();
	static std::vector<DepthCameraDesc> DiscoverCameras();
	static std::string SdkLastError();

	//打开/连接
	bool OpenBySerial(const std::string serialNumber);//序列号连接
	bool OpenByIp(const std::string ipAddress);
	bool Connect();
	bool Disconnect();
	bool IsConnected() const;
	DepthCameraState State() const;
	std::string DeviceModel() const;

	//断线重连：必须在connect前调用
	bool EnableAutoReconnect(); //无限次
	bool EnableAutoReconnect(int maxAttempts);//按次数
	bool EnableAutoReconnect(double maxSeconds);//按时长
	bool DisableAutoReconnect();
	bool SetRecoverCaptureAfterReconnect(bool enable);

	//设置软触发(测试使用）
	bool EnableSoftTriggerMode(bool enable = true);

	//流配置：深度默认开启、彩色默认关闭；须在 Connect 之后、StartCapture 之前调用
	bool EnableDepthStream(bool enable = true);
	bool EnableColorStream(bool enable = true);

	//采集
	bool StartCapture();
	bool StopCapture();
	bool IsCapturing() const;
	bool FireSoftwareTrigger();
	bool GetLastFrame(DepthFrameData& out) const;
	void SetFrameCallback(std::function<void(const DepthFrameData&)> cb);

	std::string LastError() const;

	//读取已出帧数，读到就GetLastFrame
	uint64_t LatestFrameSeq() const;
	
private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};