// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>

namespace yume {

// 把每块声音排到一条连续的时间线上，单位为纳秒。
//
// 游戏会提前交出一段声音让声卡排队，所以偶尔晚交也听不出来。OBS 收到的是同一份数据，
// 等不到时却会补静音，并让之后的声音一直偏晚。这里用两个办法避免：
//   - 每条流开始前先送一段静音，时间戳早于当前，OBS 会因此多缓冲这么久。
//   - 时间按一段时间内最早的交出时刻推算，单次晚交不会改变时间线。
class Timeline {
public:
	static constexpr int64_t kMs = 1000000;
	static constexpr int64_t kReserve = 200 * kMs;      // 预留的缓冲，也是能容忍的最长停顿
	static constexpr int64_t kWindow = 1000 * kMs;      // 推算交出时刻所用的时间段，实际为一到两段
	static constexpr int64_t kQuietError = 10 * kMs;    // 安静时超过这个偏差就校正
	static constexpr int64_t kAudibleError = 60 * kMs;  // 有声音时容忍到这里。OBS 自己会忽略 70 毫秒以内的偏差
	static constexpr int64_t kJoin = 100 * kMs;         // 间隔短于此时用静音填满，避免被 OBS 忽略
	static constexpr int64_t kSilenceBlock = 100 * kMs; // 每块静音的长度，须小于 kReserve - 70 毫秒

	struct Step {
		int64_t timestamp = 0; // 第一个输出采样的时间，含补上的静音
		uint32_t silence = 0;  // 在这一块之前补多少帧静音
		uint32_t drop = 0;     // 从这一块开头去掉多少帧
	};

	// 换流时调用。时间线继续向后，不会倒退。
	void Restart(uint32_t sampleRate);
	// firstFrame 与 stampFrame 从流的起点计数，stamp 是 stampFrame 交给声卡的时刻。
	Step Place(uint64_t firstFrame, uint32_t frames, uint64_t stampFrame, int64_t stamp, bool quiet);

	// 依次给出要送往 OBS 的各块：send(时间戳, 帧数, 是否静音)。
	// 与上一条流相隔 2 秒以上时，OBS 会把第一块放在当前时刻而不是它的时间戳，与它连着的声音也会跟着偏晚。
	// 静音拆开送，OBS 从第二块起就会回到时间戳。
	template<typename Send> void Split(const Step &step, uint32_t frames, Send send) const
	{
		uint32_t sent = 0;
		while (sent < step.silence) {
			const uint32_t count = std::min(step.silence - sent, Frames(kSilenceBlock));
			send(step.timestamp + Time(sent), count, true);
			sent += count;
		}
		if (frames > step.drop)
			send(step.timestamp + Time(sent), frames - step.drop, false);
	}

private:
	int64_t Time(uint64_t frames) const;
	uint32_t Frames(int64_t time) const;
	int64_t Next() const { return base + Time(emitted); }

	uint32_t rate = 48000;
	bool fresh = true;   // 这条流还没有输出
	bool placed = false; // 时间线上已有输出
	int64_t base = 0;
	uint64_t emitted = 0;
	int64_t earliest[2] = {};
	int64_t windowStart = 0;
};

} // namespace yume
