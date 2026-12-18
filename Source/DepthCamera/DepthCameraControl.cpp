#include "DepthCamera/DepthCameraControl.h"
#include "vcamera/version.h"
#include "vcamera/cameraUtils.h"
#include "vcamera/camera.h"
#include "vcamera/feature.h"
#include "DepthCamera/SdkSession.h"
#include <iostream>
#include <mutex>
#include <functional>
#include <atomic>
namespace
{
	std::mutex    s_sdkErrMtx;
	std::string   s_sdkLastError;   // 进程级静态操作的错误
}

//int main() 
//{
//    if (!SdkSession::Acquire(true))
//    {
//        std::cout << SdkSession::LastError() << std::endl;
//        return 1;
//    }
//    std::cout << "SDK 版本: " << vcamera::GetVersionString() << std::endl;
//    SdkSession::Acquire();
//    std::cout<<SdkSession::IsHeld()<<std::endl;
//    SdkSession::Release();
//    std::cout << SdkSession::IsHeld() << std::endl;
//
//    auto devices = vcamera::CameraUtils::DiscoverCameras();
//    std::cout << "发现相机数量: " << devices.size() << std::endl;
//   SdkSession::Release();
//   std::cout << SdkSession::IsHeld() << std::endl;
//   SdkSession::Acquire();
//   std::cout << SdkSession::IsHeld() << std::endl;
//
//    return 0;
//}

struct DepthCameraControl::Impl
{
	vcamera::Camera camera; 

	bool opened = false;//是否拿到设备句柄(open成功不代表连接成功)
	std::string serial, ip;
	std::string model;//Connect成功后从GetCameraInfo缓存

	DepthCameraState state = DepthCameraState::Unknown;
	std::string lastError;
	DepthFrameData latest;
	vcamera::CalibInfo calib{};

	mutable std::mutex mtx;
	std::atomic<bool> depthEnabled{ true };     // 深度流默认开
	std::atomic<bool> textureEnabled{ false };  // 彩色流默认关
	std::atomic<bool> softTrigger{ false };		//软触发模式
	uint64_t frameSeq = 0;
	std::function<void(const DepthFrameData&)> userCb;
	bool FetchCalib();
	void SetState(DepthCameraState s);
	void SetError(const std::string& msg);
	void RegisterEventCallback();
	void RegisterFrameCallback();
	bool SetIntFeature(const char* name, int value);
};

DepthCameraControl::DepthCameraControl()
{
	impl = std::make_unique<Impl>();
}

DepthCameraControl::~DepthCameraControl() = default;

bool DepthCameraControl::InitSdk(bool useDirectCall)
{
	bool initFlag =SdkSession::Acquire(useDirectCall);
	if (!initFlag)
	{
		std::lock_guard<std::mutex> lock(s_sdkErrMtx);
		s_sdkLastError = SdkSession::LastError();
		return false;
	}
	return true;
}

void DepthCameraControl::ShutDownSdk()
{
	SdkSession::Release();
	return;
}

std::vector<DepthCameraDesc> DepthCameraControl::DiscoverCameras()
{
	if (!SdkSession::IsHeld())
	{
		std::lock_guard<std::mutex> lock(s_sdkErrMtx);
		s_sdkLastError=SdkSession::LastError();
		return {};
	}
	std::vector<vcamera::CameraInfo> infoVec = vcamera::CameraUtils::DiscoverCameras();

	std::vector<DepthCameraDesc> DiscoveredVec;
	DiscoveredVec.resize(infoVec.size());
	for (int i=0;i<infoVec.size();++i)
	{
		DiscoveredVec[i].ip = infoVec[i].network_info.ip;
		DiscoveredVec[i].serialNumber = infoVec[i].serial_number;
		DiscoveredVec[i].model = infoVec[i].model;
		DiscoveredVec[i].firmwareVersion = infoVec[i].firmware_version;

	}
	return DiscoveredVec;
}

std::string DepthCameraControl::SdkLastError()
{
	std::lock_guard<std::mutex> lock(s_sdkErrMtx);
	return s_sdkLastError;
}

bool DepthCameraControl::OpenBySerial(const std::string serialNumber)
{
	if (!SdkSession::IsHeld())//后面可以看看序列号格式改判断条件
	{
		impl->SetError("请先InitSDK");

		return false;
	}
	impl->camera = vcamera::CameraFactory::GetCameraBySerialNumber(serialNumber);
	impl->opened = true;
	impl->SetState(DepthCameraState::Closed);
	impl->RegisterEventCallback();
	impl->RegisterFrameCallback();
	return true;
}

bool DepthCameraControl::OpenByIp(const std::string ipAddress)
{
	if (!SdkSession::IsHeld())
	{
		impl->SetError("请先InitSDK");
		return false;
	}
	impl->camera = vcamera::CameraFactory::GetCameraByIpAddress(ipAddress);
	impl->opened = true;
	impl->SetState(DepthCameraState::Closed);
	impl->RegisterEventCallback();
	impl->RegisterFrameCallback();
	return true;
}

bool DepthCameraControl::Connect()
{
	if (!SdkSession::IsHeld())
	{
		impl->SetError("SDK尚未初始化");
		return false;
	}
	if (!impl->opened)
	{
		impl->SetError("尚未opened,请先OpenBySerial/OpenByIp");
		return false;
	}
	if (IsConnected())
	{
		impl->SetError("已连接，请勿重复连接");
		return false;
	}
	auto st = impl->camera.Connect();
	if (!st.IsSuccess())
	{
		if (st.code() == vcamera::CameraApiStatusCode::DeviceBusy)
		{
			impl->SetState(DepthCameraState::Occupied);
			impl->SetError(st.message());
			return false;
		}
		if (st.code() == vcamera::CameraApiStatusCode::NotExist)
		{
			impl->SetState(DepthCameraState::NotFound);
			impl->SetError(st.message());
			return false;
		}
		if (st.code() == vcamera::CameraApiStatusCode::NullCameraHandle || st.code() == vcamera::CameraApiStatusCode::CameraInvalid)
		{
			impl->SetState(DepthCameraState::Error);
			impl->SetError(st.message());
			return false;
		}
		impl->SetState(DepthCameraState::Error);
		impl->SetError(st.message());
		return false;
	}
	else
	{
		vcamera::CameraInfo info;
		impl->camera.GetCameraInfo(info);
		impl->model = info.model;
		impl->SetState(DepthCameraState::Opened);
		if (!impl->FetchCalib())
		{
			impl->camera.Disconnect();          // 已经连上了，要撤回
			impl->SetState(DepthCameraState::Closed);
			return false;
		}
		return true;

	}
}

bool DepthCameraControl::Disconnect()
{
	if (!IsConnected())
	{
		impl->SetError("未连接，无法断开连接");
		return false;
	}
	auto ret=impl->camera.Disconnect();
	if (ret.IsSuccess())
	{
		impl->SetState(DepthCameraState::Closed);
		impl->opened = false;
		return true;
	}
	impl->SetError(ret.message());
	return false;
}

bool DepthCameraControl::IsConnected() const
{
	if (State() == DepthCameraState::Opened || State() == DepthCameraState::Capturing)
	{
		return true;
	}
	return false;
}

DepthCameraState DepthCameraControl::State() const
{
	std::lock_guard<std::mutex> lock(impl->mtx);
	return impl->state;
}

std::string DepthCameraControl::DeviceModel() const
{
	std::lock_guard<std::mutex> lock(impl->mtx);
	return impl->model;
}

bool DepthCameraControl::EnableAutoReconnect()
{
	if (impl->opened && !IsConnected())
	{
		auto st = impl->camera.EnableReconnectWhenOffline();
		if (!st.IsSuccess())
		{
			impl->SetError(st.message());
			return false;
		}
		return true;
	}
	impl->SetError("此时不能设置重连");
	return false;
}

bool DepthCameraControl::EnableAutoReconnect(int maxAttempts)
{
	if (impl->opened && !IsConnected())
	{
		if (maxAttempts > 0)
		{
			uint32_t maxTime = maxAttempts;
			auto st = impl->camera.EnableReconnectWhenOfflineWithMaxAttempts(maxTime);
			if (!st.IsSuccess())
			{
				impl->SetError(st.message());
				return false;
			}
			return true;
		}
		impl->SetError("maxAttempts 必须大于 0");
		return false;
	}
	impl->SetError("此时不能设置重连");
	return false;
}

bool DepthCameraControl::EnableAutoReconnect(double maxSeconds)
{

	if (impl->opened && !IsConnected())
	{
		if (maxSeconds > 0)
		{
			auto st = impl->camera.EnableReconnectWhenOfflineWithTimeoutSeconds(maxSeconds);
			if (!st.IsSuccess())
			{
				impl->SetError(st.message());
				return false;
			}
			return true;
		}
		impl->SetError("maxSecond 必须大于 0");
		return false;
	}
	impl->SetError("此时不能设置重连");
	return false;
}

bool DepthCameraControl::DisableAutoReconnect()
{
	if (impl->opened && !IsConnected())
	{
		auto ret = impl->camera.DisableReconnectWhenOffline();
		if (ret.IsSuccess())
		{
			return true;
		}
		else
		{
			impl->SetError(ret.message());
			return false;
		}
	}
	impl->SetError("此时不能设置重连");
	return false;
}

bool DepthCameraControl::SetRecoverCaptureAfterReconnect(bool enable)
{
	if (impl->opened && !IsConnected())
	{
		auto st = impl->camera.SetReconnectCaptureRecoveryEnabled(enable);
		if (!st.IsSuccess())
		{
			impl->SetError(st.message());
			return false;
		}
		return true;
	}
	impl->SetError("此时不能设置重连");
	return false;
}

bool DepthCameraControl::EnableSoftTriggerMode(bool enable)
{
	if (!IsConnected()) 
	{ 
		impl->SetError("未连接，触发模式须在连接后设置"); 
		return false; 
	}
	if (IsCapturing()) 
	{ 
		impl->SetError("采集中不允许修改触发模式");     
		return false; 
	}

	if (enable)
	{
		if (!impl->SetIntFeature("AcquisitionMode", 0)) //AcquisitionMode 0 代表出单帧，1 为多帧模式，2 为连续
			return false;   // SingleFrame
		if (!impl->SetIntFeature("TriggerSource", 8))                 // TriggerSource 0 代表硬件触发，8 代表软件触发
		{
			impl->SetIntFeature("AcquisitionMode", 2);                  // 回滚
			return false;
		}
	}
	else
	{
		if (!impl->SetIntFeature("AcquisitionMode", 2)) 
			return false;   // 恢复连续，TriggerSource 不用管
	}
	impl->softTrigger.store(enable);
	return true;
}

bool DepthCameraControl::EnableDepthStream(bool enable)
{
	if (!IsConnected())
	{
		impl->SetError("未连接，流配置须在连接后设置");
		return false;
	}
	if (IsCapturing()) 
	{ 
		impl->SetError("采集中不允许修改流配置");
		return false; 
	}
	impl->depthEnabled.store(enable);
	return true;
}

bool DepthCameraControl::EnableColorStream(bool enable)
{
	if (!IsConnected())
	{
		impl->SetError("未连接，流配置须在连接后设置");
		return false;
	}
	if (IsCapturing())
	{
		impl->SetError("采集中不允许修改流配置");
		return false;
	}
	impl->textureEnabled.store(enable);
	return true;
}

bool DepthCameraControl::StartCapture()
{
	if (!IsConnected())
	{
		impl->SetError("未连接，请先connect");
		return false;
	}
	if (!impl->depthEnabled && !impl->textureEnabled)
	{
		impl->SetError("深度与彩色流均未开启");
		return false;
	}
	if (impl->depthEnabled)
	{
		auto st = impl->camera.SetSensorEnabled(vcamera::SensorType::Depth, true);
		if (!st.IsSuccess())
		{
			impl->SetError(st.message()); 
			return false;
		}
	}
	if (impl->textureEnabled)
	{
		auto st = impl->camera.SetSensorEnabled(vcamera::SensorType::Texture, true);
		if (!st.IsSuccess())
		{
			impl->SetError(st.message());
			return false;
		}
	}
	
	auto ret = impl->camera.StartCapture();
	if (!ret.IsSuccess())
	{
		impl->SetError(ret.message());
		return false;
	}
	impl->SetState(DepthCameraState::Capturing);
	return true;
}

bool DepthCameraControl::StopCapture()
{
	if (State() != DepthCameraState::Capturing)
	{
		impl->SetError("未在采集");
		return false;
	}
	auto st = impl->camera.StopCapture();
	if (!st.IsSuccess())
	{
		impl->SetError(st.message());
		return false;
	}
	impl->SetState(DepthCameraState::Opened);
	return true;
}

bool DepthCameraControl::IsCapturing() const
{
	return (State()==DepthCameraState::Capturing);
}

bool DepthCameraControl::FireSoftwareTrigger()
{
	if (!IsCapturing())
	{ 
		impl->SetError("未在采集，无法触发"); 
		return false; 
	}
	if (!impl->softTrigger.load()) 
	{ 
		impl->SetError("当前不是软触发模式，请先 EnableSoftTriggerMode");
		return false; 
	}

	auto st = impl->camera.FireSoftwareTrigger();
	if (!st.IsSuccess()) 
	{ 
		impl->SetError(st.message());
		return false; 
	}
	return true;
}

bool DepthCameraControl::GetLastFrame(DepthFrameData& out) const
{
	if (!IsConnected())
	{
		impl->SetError("未连接");
		return false;
	}
	bool ok = false;
	{
		std::lock_guard<std::mutex> lock(impl->mtx);
		if (impl->latest.IsValid())
		{
			out = impl->latest;
			ok = true;
		}
	}
	if (!ok)
	{
		impl->SetError("尚无有效帧");
		return false;
	}
	return ok;
	
}

void DepthCameraControl::SetFrameCallback(std::function<void(const DepthFrameData&) > cb)
{
	std::lock_guard<std::mutex> lock(impl->mtx);
	impl->userCb = std::move(cb);
}

std::string DepthCameraControl::LastError() const
{
	std::lock_guard<std::mutex> lock(impl->mtx);
	return impl->lastError;
}

uint64_t DepthCameraControl::LatestFrameSeq() const
{
	std::lock_guard<std::mutex> lock(impl->mtx);
	return impl->frameSeq;
}

bool DepthCameraControl::Impl::FetchCalib()
{
	auto st=camera.GetFactoryCalibInfo(vcamera::SensorType::Depth, calib);
	if (!st.IsSuccess())
	{
		SetError("GetFactoryCalibInfo: "+st.message());
		return false;
	}
	return true;
}

void DepthCameraControl::Impl::SetState(DepthCameraState s)
{
	std::lock_guard<std::mutex> lock(mtx);
	this->state = s;
}

void DepthCameraControl::Impl::SetError(const std::string& msg)
{
	std::lock_guard<std::mutex> lock(mtx);
	this->lastError = msg;
}

void DepthCameraControl::Impl::RegisterEventCallback()
{
	Impl* self = this;
	self->camera.RegisterCameraEventCallback([self](vcamera::CameraEventCode code, int err) {
		switch (code)
		{
		case vcamera::CameraEventCode::Closed:
			self->SetState(DepthCameraState::Closed);
			break;
		case vcamera::CameraEventCode::Opened:
			self->SetState(DepthCameraState::Opened);
			break;
			case vcamera::CameraEventCode::Started:
					self->SetState(DepthCameraState::Capturing);
			break;
			case vcamera::CameraEventCode::Stopped:
				self->SetState(DepthCameraState::Opened);
				break;
		case vcamera::CameraEventCode::Offlined:
			self->SetState(DepthCameraState::Offlined);
			break;
		case vcamera::CameraEventCode::Error:
			self->SetState(DepthCameraState::Error);
			break;
		case vcamera::CameraEventCode::Reconnecting:
			self->SetState(DepthCameraState::Reconnecting);
			break;
		case vcamera::CameraEventCode::ReconnectSuccess:
			self->SetState(DepthCameraState::Opened);
			break;
		default:
			break;
		}
		});
	
}

void DepthCameraControl::Impl::RegisterFrameCallback()
{
	Impl* self = this;
	camera.RegisterFrameSetCallback([self](const vcamera::FrameSet& fs)
		{
			DepthFrameData frame;

			if(self->depthEnabled)
			{
				auto img = fs.GetImage(vcamera::SensorType::Depth);
				if (img.IsValid()&&img.pixel_format() == vcamera::PixelFormat::DEPTH16)
				{
					const uint16_t* ptr = reinterpret_cast<const uint16_t*>(img.data());
					frame.width = img.width();
					frame.height = img.height();
					frame.scaleUnit = float(img.scale_unit());
					frame.timestampNs = img.time_stamp();
					frame.depth.assign(ptr, ptr + static_cast<size_t>(frame.width) * frame.height);
				}
				
			}

			if (self->textureEnabled)
			{
				auto tex = fs.GetImage(vcamera::SensorType::Texture);
				if (tex.IsValid() && tex.pixel_format() == vcamera::PixelFormat::BGR24)
				{
					frame.textureWidth = tex.width();
					frame.textureHeight = tex.height();
					const uint8_t* tp = tex.data();     // data() 本身就是 uint8_t*，不用 cast
					frame.texture.assign(tp, tp + static_cast<size_t>(tex.width()) * tex.height() * 3);
				}
				// 无效/非BGR24：静默跳过，texture 留空 = 本帧无彩色，不是错误
			}
			DepthFrameData temp;
			std::function<void(const DepthFrameData&)> cb;
			{
				std::lock_guard<std::mutex> lock(self->mtx);
				self->latest = std::move(frame);
				++self->frameSeq;
				cb = self->userCb;
				temp = self->latest;
			}
			if(cb)
			{
				cb(temp);
			}
		});
	

}

bool DepthCameraControl::Impl::SetIntFeature(const char* name, int value)
{
	vcamera::Feature f;
	auto st = camera.GetFeature(name, f);
	if (!st.IsSuccess())
	{
		SetError(std::string("GetFeature ") + name + ": " + st.message()); 
		return false; 
	}
	st = f.SetValue(value);
	if (!st.IsSuccess())
	{ 
		SetError(std::string("SetValue ") + name + "=" + std::to_string(value) + ": " + st.message());
		return false; 
	}
	return true;
}
