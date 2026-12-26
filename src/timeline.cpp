// SPDX-License-Identifier: GPL-2.0-or-later
#include "timeline.h"

#include <algorithm>

namespace yume {

int64_t Timeline::Time(uint64_t frames) const
{
	constexpr uint64_t second = 1000000000;
	return static_cast<int64_t>(frames / rate * second + frames % rate * second / rate);
}

uint32_t Timeline::Frames(int64_t time) const
{
	return static_cast<uint32_t>((time * rate + 500000000) / 1000000000);
}

void Timeline::Restart(uint32_t sampleRate)
{
	base = Next();
	emitted = 0;
	rate = sampleRate;
	fresh = true;
}

Timeline::Step Timeline::Place(uint64_t firstFrame, uint32_t frames, uint64_t stampFrame, int64_t stamp, bool quiet)
{
	const int64_t offset = stamp - Time(stampFrame);
	if (fresh) {
		earliest[0] = earliest[1] = offset;
		windowStart = stamp;
	} else if (stamp - windowStart > kWindow) {
		earliest[1] = earliest[0];
		earliest[0] = offset;
		windowStart = stamp;
	}
	earliest[0] = std::min(earliest[0], offset);
	int64_t anchor = std::min(earliest[0], earliest[1]);
	if (offset - anchor > kReserve) {
		// 停得比预留还久，OBS 已经播过这段时间，从现在重新开始。
		anchor = earliest[0] = earliest[1] = offset;
		windowStart = stamp;
	}

	Step step;
	const int64_t due = anchor + Time(firstFrame);
	const int64_t error = due - Next();
	if (!placed || fresh || error > kReserve) {
		int64_t begin = due - kReserve;
		if (placed && begin - Next() < kJoin)
			begin = Next();
		if (begin <= due)
			step.silence = Frames(due - begin);
		else
			step.drop = Frames(begin - due);
		base = begin;
		emitted = 0;
	} else if (error > (quiet ? kQuietError : kAudibleError)) {
		step.silence = Frames(error);
	} else if (-error > (quiet ? kQuietError : kAudibleError)) {
		step.drop = Frames(-error);
	}
	step.drop = std::min(step.drop, frames);
	step.timestamp = Next();
	emitted += step.silence + frames - step.drop;
	if (step.drop < frames)
		fresh = false; // 整块都丢掉时，下一块仍按新的流处理
	placed = true;
	return step;
}

} // namespace yume
