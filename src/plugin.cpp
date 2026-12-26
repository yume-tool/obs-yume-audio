// SPDX-License-Identifier: GPL-2.0-or-later
#include "pcm.h"
#include "ring_reader.h"
#include "timeline.h"

#include <obs-module.h>
#include <util/platform.h>
#include <util/util_uint64.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-yume-audio", "en-US")

#define LOG(level, format, ...) blog(level, "[obs-yume-audio] " format, ##__VA_ARGS__)

namespace {

constexpr DWORD kPollMs = 10;
constexpr DWORD kRetryMs = 500;
constexpr uint64_t kSecond = 1000000000;

constexpr char kMix[] = "mix";
constexpr char kStatus[] = "status";
constexpr char kRefresh[] = "refresh";

struct CloseMapping {
	void operator()(void *handle) const { CloseHandle(handle); }
};
struct UnmapView {
	void operator()(const void *view) const { UnmapViewOfFile(view); }
};

int64_t QpcToNs(uint64_t ticks)
{
	static const uint64_t frequency = [] {
		LARGE_INTEGER value;
		QueryPerformanceFrequency(&value);
		return static_cast<uint64_t>(value.QuadPart);
	}();
	return static_cast<int64_t>(util_mul_div64(ticks, kSecond, frequency)); // 与 os_gettime_ns 同一时基
}

class AudioSource {
public:
	AudioSource(obs_source_t *target, obs_data_t *settings) : source(target)
	{
		Update(settings);
		worker = std::thread([this] { Run(); });
	}
	~AudioSource()
	{
		SetEvent(stop.get());
		worker.join();
	}
	AudioSource(const AudioSource &) = delete;
	AudioSource &operator=(const AudioSource &) = delete;

	void Update(obs_data_t *settings) { mix = static_cast<yume::Mix>(obs_data_get_int(settings, kMix)); }

	void ShowStatus(obs_property_t *property)
	{
		Status now;
		{
			const std::lock_guard<std::mutex> lock(statusLock);
			now = status;
		}
		std::string text = obs_module_text(now.text);
		if (now.rate) {
			text += std::to_string(now.rate) + " Hz, " + std::to_string(now.channels) + " " +
				obs_module_text("Channels") + ", " +
				obs_module_text(now.exclusive ? "Exclusive" : "Shared");
		}
		obs_property_set_description(property, text.c_str());
		obs_property_text_set_info_type(property, now.level);
	}

private:
	struct Status {
		const char *text = "Status.NotFound";
		obs_text_info_type level = OBS_TEXT_INFO_WARNING;
		uint32_t rate = 0; // 只在正在接收时填写
		uint16_t channels = 0;
		bool exclusive = false;
	};

	void Report(const Status &value)
	{
		const std::lock_guard<std::mutex> lock(statusLock);
		status = value;
	}

	void Run()
	{
		uint64_t lastBlock = 0;
		while (WaitForSingleObject(stop.get(), view ? kPollMs : kRetryMs) == WAIT_TIMEOUT) {
			if (view && reader.Stale())
				Close();
			if (!view && !Open())
				continue;

			const auto generation = reader.Current().generation;
			const auto skips = reader.Skips();
			yume::Block block;
			const bool received = reader.Read(block);
			const auto &stream = reader.Current();
			if (stream.generation != generation)
				LogStream(stream);
			if (reader.Skips() != skips)
				LOG(LOG_WARNING, "'%s': fell behind, skipped to the latest audio",
				    obs_source_get_name(source));

			if (received) {
				Output(stream, block);
				lastBlock = os_gettime_ns();
				Report({"Status.Receiving", OBS_TEXT_INFO_NORMAL, stream.rate, stream.channels,
					stream.exclusive});
			} else if (stream.generation && !yume::Supported(stream)) {
				Report({"Status.Unsupported", OBS_TEXT_INFO_ERROR});
			} else if (os_gettime_ns() - lastBlock > kSecond) {
				Report({"Status.Waiting", OBS_TEXT_INFO_NORMAL});
			}
		}
	}

	bool Open()
	{
		// 句柄与视图一起保留。只留视图时系统会收回对象名称，下一局游戏将另建一块内存。
		mapping.reset(OpenFileMappingW(FILE_MAP_READ, FALSE, YUME_AUDIO_MAPPING));
		if (!mapping) {
			const bool missing = GetLastError() == ERROR_FILE_NOT_FOUND;
			Report(missing ? Status{} : Status{"Status.Denied", OBS_TEXT_INFO_ERROR});
			return false;
		}
		view.reset(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
		MEMORY_BASIC_INFORMATION region{};
		if (!view || !VirtualQuery(view.get(), &region, sizeof(region))) {
			Report({"Status.Denied", OBS_TEXT_INFO_ERROR});
			Close();
			return false;
		}
		const auto attached = reader.Attach(view.get(), region.RegionSize);
		if (attached == yume::RingReader::Attached::Ok) {
			LOG(LOG_INFO, "'%s': connected to Yume", obs_source_get_name(source));
			return true;
		}
		if (attached == yume::RingReader::Attached::Incompatible)
			Report({"Status.Incompatible", OBS_TEXT_INFO_ERROR});
		Close();
		return false;
	}

	void Close()
	{
		reader.Detach();
		view.reset();
		mapping.reset();
	}

	void LogStream(const yume::Stream &stream) const
	{
		const char *name = obs_source_get_name(source);
		if (!stream.generation)
			LOG(LOG_INFO, "'%s': stream closed", name);
		else
			LOG(LOG_INFO, "'%s': stream %u, %u Hz, %u channels, %u-bit %s, %s%s", name, stream.generation,
			    stream.rate, stream.channels, stream.bits, stream.floating ? "float" : "integer",
			    stream.exclusive ? "exclusive" : "shared", yume::Supported(stream) ? "" : " (unsupported)");
	}

	void Output(const yume::Stream &stream, const yume::Block &block)
	{
		left.resize(block.frames);
		right.resize(block.frames);
		yume::ToStereo(stream, block, mix, left.data(), right.data());

		if (block.restarted)
			timeline.Restart(stream.rate);
		const auto step = timeline.Place(block.firstFrame, block.frames, block.stampFrame,
						 QpcToNs(block.stampQpc), Quiet(left) && Quiet(right));
		silence.resize(step.silence);
		timeline.Split(step, block.frames, [&](int64_t timestamp, uint32_t frames, bool silent) {
			obs_source_audio audio{};
			audio.data[0] = reinterpret_cast<const uint8_t *>(silent ? silence.data() : &left[step.drop]);
			audio.data[1] = reinterpret_cast<const uint8_t *>(silent ? silence.data() : &right[step.drop]);
			audio.frames = frames;
			audio.speakers = SPEAKERS_STEREO;
			audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
			audio.samples_per_sec = stream.rate;
			audio.timestamp = static_cast<uint64_t>(timestamp);
			obs_source_output_audio(source, &audio);
		});
	}

	static bool Quiet(const std::vector<float> &samples)
	{
		return std::all_of(samples.begin(), samples.end(),
				   [](float value) { return std::fabs(value) < 0.001f; });
	}

	obs_source_t *const source;
	std::atomic<yume::Mix> mix{yume::Mix::Main};
	std::mutex statusLock;
	Status status;

	// 以下只由读取线程使用。
	std::unique_ptr<void, CloseMapping> mapping;
	std::unique_ptr<const void, UnmapView> view;
	yume::RingReader reader;
	yume::Timeline timeline;
	std::vector<float> left, right, silence;

	std::unique_ptr<void, CloseMapping> stop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
	std::thread worker;
};

obs_properties_t *Properties(void *data)
{
	auto *properties = obs_properties_create();
	auto *mix = obs_properties_add_list(properties, kMix, obs_module_text("Mix"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(mix, obs_module_text("Mix.Main"), static_cast<int>(yume::Mix::Main));
	obs_property_list_add_int(mix, obs_module_text("Mix.All"), static_cast<int>(yume::Mix::All));
	obs_property_set_long_description(mix, obs_module_text("Mix.Help"));
	if (data) {
		static_cast<AudioSource *>(data)->ShowStatus(
			obs_properties_add_text(properties, kStatus, "", OBS_TEXT_INFO));
		obs_properties_add_button(properties, kRefresh, obs_module_text("Refresh"),
					  [](obs_properties_t *all, obs_property_t *, void *self) {
						  static_cast<AudioSource *>(self)->ShowStatus(
							  obs_properties_get(all, kStatus));
						  return true;
					  });
	}
	return properties;
}

} // namespace

bool obs_module_load(void)
{
	obs_source_info info{};
	info.id = "yume_audio";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.icon_type = OBS_ICON_TYPE_AUDIO_OUTPUT;
	info.get_name = [](void *) {
		return obs_module_text("Source");
	};
	info.create = [](obs_data_t *settings, obs_source_t *source) -> void * {
		return new AudioSource(source, settings);
	};
	info.destroy = [](void *data) {
		delete static_cast<AudioSource *>(data);
	};
	info.update = [](void *data, obs_data_t *settings) {
		static_cast<AudioSource *>(data)->Update(settings);
	};
	info.get_defaults = [](obs_data_t *settings) {
		obs_data_set_default_int(settings, kMix, static_cast<int>(yume::Mix::Main));
	};
	info.get_properties = Properties;
	obs_register_source(&info);
	LOG(LOG_INFO, "loaded, version " PLUGIN_VERSION);
	return true;
}

MODULE_EXPORT const char *obs_module_name(void)
{
	return obs_module_text("Source");
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Description");
}
