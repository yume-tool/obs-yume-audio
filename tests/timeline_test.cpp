// SPDX-License-Identifier: GPL-2.0-or-later
// 模拟游戏交出声音的节奏，核对送给 OBS 的时间线。
#include "check.h"
#include "timeline.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

using yume::Timeline;

namespace {

constexpr int64_t kMs = Timeline::kMs;
constexpr uint32_t kRate = 48000;
constexpr uint32_t kPacket = 480; // 10 毫秒

// OBS 收到一块声音后放在哪里，对应 libobs 的 source_output_audio_data。只记末尾，不存内容。
struct Obs {
	int64_t nextTimestamp = 0, nextPlaced = 0;
	int64_t end = 0; // 缓冲末尾，0 表示缓冲已清空

	// 返回这一块实际的开始时间。
	int64_t Receive(int64_t timestamp, int64_t duration, int64_t now)
	{
		const auto near = [](int64_t a, int64_t b) {
			return std::llabs(a - b) < 70 * kMs;
		};
		int64_t shift = 0;
		int64_t at = nextTimestamp && near(nextTimestamp, timestamp) ? nextTimestamp : timestamp;
		nextTimestamp = at + duration;
		bool append = nextPlaced && near(nextPlaced, at);
		if (nextPlaced && std::llabs(nextPlaced - at) > 2000 * kMs) {
			shift = now - timestamp;
			at = now;
		}
		nextPlaced = nextTimestamp + shift;
		if (append && end) {
			at = end;
		} else if (!end || at < begin) {
			begin = at;
			nextPlaced = at; // reset_audio_data 会改掉刚算好的值
		}
		end = at + duration;
		return at;
	}
	void Stopped() { end = 0; }

private:
	int64_t begin = 0;
};

// 每包的理想交出时刻是 begin + 帧号 / 采样率。late 是这一包实际晚交的时间。
struct Player {
	Timeline timeline;
	int64_t begin = 1000000 * kMs;
	uint64_t frame = 0;
	bool quiet = false;
	double skew = 0; // 声卡时钟相对系统时钟的偏差

	Obs obs;
	int64_t heard = 0; // 声音在 OBS 里的最大偏差
	int64_t end = 0;   // 已送出的时间线末尾
	uint64_t silence = 0, dropped = 0;
	int breaks = 0;
	int64_t error = 0; // 最近一块声音在时间线上的偏差
	bool ordered = true;

	int64_t Ideal(uint64_t at) const
	{
		return begin + static_cast<int64_t>(std::llround(at * 1e9 / kRate * (1 + skew)));
	}
	void Start(uint32_t rate = kRate) { timeline.Restart(rate); }
	void Packet(int64_t late = 0)
	{
		const auto step = timeline.Place(frame, kPacket, frame, Ideal(frame) + late, quiet);
		// OBS 会把 70 毫秒以内的间隔直接接上，所以要么连续，要么隔得足够远。
		const int64_t gap = step.timestamp - end;
		if (std::llabs(gap) > 1000) {
			++breaks;
			ordered = ordered && gap >= Timeline::kJoin;
		}
		silence += step.silence;
		dropped += step.drop;
		const int64_t now = Ideal(frame) + late + 5 * kMs;
		timeline.Split(step, kPacket, [&](int64_t timestamp, uint32_t frames, bool silent) {
			const int64_t at = obs.Receive(timestamp, frames * 1000000000ll / kRate, now);
			if (!silent)
				heard = std::max(heard, std::int64_t(std::llabs(at - Ideal(frame + step.drop))));
		});
		end = step.timestamp +
		      static_cast<int64_t>((step.silence + kPacket - step.drop) * 1000000000ull / kRate);
		error = end - Ideal(frame + kPacket);
		frame += kPacket;
	}
	void Run(int64_t time)
	{
		for (int64_t i = 0; i < time / (10 * kMs); ++i)
			Packet();
	}
	void Forget()
	{
		silence = dropped = 0;
		breaks = 0;
	}
};

void ReservesBuffer()
{
	Player player;
	player.Start();
	const auto step = player.timeline.Place(0, kPacket, 0, player.begin, false);
	CHECK(step.timestamp == player.begin - Timeline::kReserve);
	CHECK(step.silence == kRate / 5 && step.drop == 0);
}

// 停顿之后一次补交。时间线不动，也不补静音。
void AbsorbsStalls()
{
	for (const int64_t stall : {20, 40, 100, 190}) {
		Player player;
		player.Start();
		player.Run(3000 * kMs);
		player.Forget();
		for (int round = 0; round < 20; ++round) {
			for (int64_t late = stall; late > 0; late -= 10)
				player.Packet(late * kMs);
			player.Run(700 * kMs);
		}
		CHECK(player.silence == 0 && player.dropped == 0 && player.breaks == 0);
		CHECK(std::llabs(player.error) < kMs);
	}
}

// 停得比预留还久，OBS 已经播过这段时间，后面的声音接在静音之后。
void ReanchorsAfterLongStall()
{
	Player player;
	player.Start();
	player.Run(3000 * kMs);
	player.Forget();
	player.begin += 5000 * kMs;
	player.Packet();
	CHECK(player.breaks == 1 && player.ordered);
	CHECK(player.silence == kRate / 5 && player.dropped == 0);
	CHECK(std::llabs(player.error) < kMs);
}

// 声卡真的断供后，之后每一包都晚。有声音时偏差超过容忍值才补，安静时小偏差也补。
void FollowsLastingDelay()
{
	Player player;
	player.Start();
	player.Run(3000 * kMs);
	player.Forget();
	player.begin += 90 * kMs;
	player.Run(3000 * kMs);
	CHECK(player.silence == kRate * 90 / 1000 && player.breaks == 0);
	CHECK(std::llabs(player.error) < kMs);

	player.Forget();
	player.begin += 30 * kMs;
	player.Run(3000 * kMs);
	CHECK(player.silence == 0 && std::llabs(player.error + 30 * kMs) < kMs);
	player.quiet = true;
	player.Run(1000 * kMs);
	CHECK(player.silence == kRate * 30 / 1000 && std::llabs(player.error) < kMs);
}

// 游戏开流时会一次填满声卡队列，时间线要退回到稳定后的节奏。
void SettlesAfterPrefill()
{
	Player player;
	player.quiet = true;
	player.Start();
	const int64_t opened = player.begin;
	for (int i = 0; i < 16; ++i)
		player.Packet(opened - player.Ideal(player.frame)); // 16 包都在同一时刻交出
	player.begin -= 150 * kMs;
	player.Run(3000 * kMs);
	CHECK(std::llabs(player.error) <= Timeline::kQuietError);
	CHECK(player.breaks == 1);
}

// 声卡时钟每秒差万分之一。半小时内偏差始终有限，安静处校正。
void FollowsDrift()
{
	for (const double skew : {1e-4, -1e-4}) {
		Player player;
		player.skew = skew;
		player.Start();
		int64_t worst = 0;
		for (int i = 0; i < 180000; ++i) {
			player.quiet = i % 12000 < 100; // 每两分钟安静一秒
			player.Packet();
			worst = std::max(worst, std::int64_t(std::llabs(player.error)));
		}
		CHECK(worst < 25 * kMs);
		CHECK(player.breaks == 1);

		Player loud;
		loud.skew = skew;
		loud.Start();
		worst = 0;
		for (int i = 0; i < 180000; ++i) {
			loud.Packet();
			worst = std::max(worst, std::int64_t(std::llabs(loud.error)));
		}
		CHECK(worst < Timeline::kAudibleError + kMs);
	}
}

// 换流时时间线只向后走，短间隔用静音填满，来不及播的部分丢掉。
void RestartsForward()
{
	for (const int64_t gap : {-50, 0, 40, 150, 250, 350, 2000}) {
		Player player;
		player.Start();
		player.Run(3000 * kMs);
		player.Forget();
		player.begin = player.end + gap * kMs;
		player.frame = 0;
		player.Start();
		player.Run(100 * kMs);
		CHECK(player.ordered);
		CHECK(player.breaks == (gap >= 300));
		CHECK(player.dropped == (gap < 0 ? kRate * 50 / 1000 : 0));
		CHECK(std::llabs(player.error) < kMs);
	}
}

// 重开游戏后，OBS 里的声音仍要落在交出的时刻，不论隔了多久。
void StaysAlignedInObs()
{
	for (const int64_t gap : {0, 40, 150, 350, 1500, 1900, 2100, 2500, 15000, 600000}) {
		Player player;
		player.Start();
		player.Run(3000 * kMs);
		CHECK(player.heard < kMs);
		player.begin = player.end + gap * kMs;
		player.frame = 0;
		if (gap >= 1000)
			player.obs.Stopped();
		player.Start();
		player.Run(3000 * kMs);
		CHECK(player.heard < kMs);

		player.begin += 5000 * kMs; // 中途停很久也一样
		player.obs.Stopped();
		player.Run(3000 * kMs);
		CHECK(player.heard < kMs);
	}
}

} // namespace

int main()
{
	ReservesBuffer();
	AbsorbsStalls();
	ReanchorsAfterLongStall();
	FollowsLastingDelay();
	SettlesAfterPrefill();
	FollowsDrift();
	RestartsForward();
	StaysAlignedInObs();
	return Finish();
}
