// SPDX-License-Identifier: GPL-2.0-or-later
#include "pcm.h"

#include <cstring>

namespace yume {
namespace {

struct Int16 {
	static float Read(const uint8_t *at)
	{
		int16_t value;
		std::memcpy(&value, at, sizeof(value));
		return value / 32768.0f;
	}
};

struct Int24 {
	static float Read(const uint8_t *at)
	{
		const uint32_t high = uint32_t(at[0]) << 8 | uint32_t(at[1]) << 16 | uint32_t(at[2]) << 24;
		return static_cast<float>(static_cast<int32_t>(high) / 2147483648.0);
	}
};

// 24 位装在 32 位里时有效位靠高位，与 32 位整数的换算相同。
struct Int32 {
	static float Read(const uint8_t *at)
	{
		int32_t value;
		std::memcpy(&value, at, sizeof(value));
		return static_cast<float>(value / 2147483648.0);
	}
};

struct Float32 {
	static float Read(const uint8_t *at)
	{
		float value;
		std::memcpy(&value, at, sizeof(value));
		return value;
	}
};

template<typename Sample> void Convert(const Stream &stream, const Block &block, Mix mix, float *left, float *right)
{
	const size_t width = stream.bits / 8;
	const size_t second = stream.channels > 1 ? width : 0;
	const bool all = mix == Mix::All && stream.channels >= 6;
	const uint8_t *frame = block.data;
	for (uint32_t i = 0; i < block.frames; ++i, frame += stream.align) {
		left[i] = Sample::Read(frame);
		right[i] = Sample::Read(frame + second);
		if (all) {
			// 与游戏在 2 声道设备上自行合成的系数一致，声道 3 不参与。
			const float center = Sample::Read(frame + 2 * width);
			left[i] += 0.707f * (center + Sample::Read(frame + 4 * width));
			right[i] += 0.707f * (center + Sample::Read(frame + 5 * width));
		}
	}
}

} // namespace

void ToStereo(const Stream &stream, const Block &block, Mix mix, float *left, float *right)
{
	if (stream.floating)
		Convert<Float32>(stream, block, mix, left, right);
	else if (stream.bits == 16)
		Convert<Int16>(stream, block, mix, left, right);
	else if (stream.bits == 24)
		Convert<Int24>(stream, block, mix, left, right);
	else
		Convert<Int32>(stream, block, mix, left, right);
}

} // namespace yume
