// SPDX-License-Identifier: GPL-2.0-or-later
// 用模拟写入方核对协议读取与换算，不需要 OBS 和游戏。
#include "check.h"
#include "pcm.h"
#include "ring_reader.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace yume {
struct ReaderProbe {
	static bool Copy(RingReader &reader) { return reader.Copy(); }
	static bool Verify(RingReader &reader, Block &block) { return reader.Verify(block); }
};
} // namespace yume

using namespace yume;

namespace {

template<typename T> void Store(T &field, T value)
{
	std::atomic_thread_fence(std::memory_order_seq_cst);
	*const_cast<volatile T *>(&field) = value;
	std::atomic_thread_fence(std::memory_order_seq_cst);
}

// 6 声道流的起始编号，须是 6 的倍数。
constexpr uint32_t kSixChannelBase = 6u * 0x16000000u;

// 与宿主相同的写入顺序：先写数据，再发布位置。改写格式字段时 sequence 为奇数。
struct Writer {
	std::vector<uint64_t> memory;
	YumeAudioHeader &header;
	uint8_t *ring;
	uint32_t generation = 0;

	explicit Writer(uint32_t ringBytes = YUME_AUDIO_RING_BYTES)
		: memory((sizeof(YumeAudioHeader) + ringBytes) / 8),
		  header(*reinterpret_cast<YumeAudioHeader *>(memory.data())),
		  ring(reinterpret_cast<uint8_t *>(memory.data()) + sizeof(YumeAudioHeader))
	{
		header.version = YUME_AUDIO_VERSION;
		header.header_bytes = sizeof(YumeAudioHeader);
		header.ring_bytes = ringBytes;
		header.writer_pid = 100;
		header.magic = YUME_AUDIO_MAGIC;
	}
	const void *View() const { return memory.data(); }
	size_t Bytes() const { return memory.size() * 8; }

	template<typename F> void Edit(F change)
	{
		Store(header.sequence, header.sequence + 1);
		change();
		Store(header.sequence, header.sequence + 1);
	}
	void Open(uint16_t channels, uint16_t bits, bool floating = false, uint32_t rate = 48000)
	{
		Edit([&] {
			header.format_gen = ++generation;
			header.sample_rate = rate;
			header.channels = channels;
			header.container_bits = header.valid_bits = bits;
			header.block_align = static_cast<uint16_t>(channels * bits / 8);
			header.is_float = floating;
			header.start_pos = header.stamp_pos = header.write_pos;
			header.stamp_qpc = 1;
		});
	}
	void Close()
	{
		Edit([&] { header.format_gen = 0; });
	}
	void Stamp(uint64_t qpc)
	{
		Edit([&] {
			header.stamp_pos = header.write_pos;
			header.stamp_qpc = qpc;
		});
	}
	void Write(const void *data, uint32_t bytes)
	{
		for (uint32_t i = 0; i < bytes; ++i)
			ring[(header.write_pos + i) & (header.ring_bytes - 1)] = static_cast<const uint8_t *>(data)[i];
		Store(header.write_pos, header.write_pos + bytes);
	}
	uint64_t Written() const { return *const_cast<const volatile uint64_t *>(&header.write_pos); }
	// 每个采样写入递增的编号，读取端据此发现缺口和混入的旧数据。
	uint32_t counter = 0;
	void Count(uint32_t frames)
	{
		std::vector<uint32_t> data(size_t(frames) * header.channels);
		for (auto &value : data)
			value = counter++;
		Write(data.data(), static_cast<uint32_t>(data.size() * 4));
	}
};

bool Consecutive(const Block &block, uint16_t channels, uint32_t &first, uint32_t &next)
{
	const size_t count = size_t(block.frames) * channels;
	std::vector<uint32_t> data(count);
	std::memcpy(data.data(), block.data, count * 4);
	for (size_t i = 1; i < count; ++i)
		if (data[i] != data[0] + i)
			return false;
	first = data[0];
	next = data[0] + static_cast<uint32_t>(count);
	return first % channels == 0;
}

void Attach()
{
	RingReader reader;
	Block block;
	CHECK(!reader.Read(block));
	CHECK(reader.Stale());

	Writer writer;
	CHECK(reader.Attach(writer.View(), writer.Bytes()) == RingReader::Attached::Ok);
	CHECK(!reader.Stale());
	CHECK(!reader.Read(block));
	CHECK(reader.Attach(writer.View(), writer.Bytes() - 8) == RingReader::Attached::Incompatible);
	CHECK(reader.Attach(writer.View(), 8) == RingReader::Attached::NotReady);
	CHECK(reader.Stale());

	const auto broken = [&](auto change) {
		Writer other;
		change(other.header);
		return reader.Attach(other.View(), other.Bytes());
	};
	using A = RingReader::Attached;
	CHECK(broken([](auto &h) { h.magic = 0; }) == A::NotReady);
	CHECK(broken([](auto &h) { h.version = 2; }) == A::Incompatible);
	CHECK(broken([](auto &h) { h.header_bytes = 40; }) == A::Incompatible);
	CHECK(broken([](auto &h) { h.ring_bytes -= 8; }) == A::Incompatible);
	CHECK(broken([](auto &h) { h.ring_bytes = 4096; }) == A::Incompatible);
	CHECK(broken([](auto &h) { h.ring_bytes *= 2; }) == A::Incompatible);

	CHECK(reader.Attach(writer.View(), writer.Bytes()) == A::Ok);
	writer.header.version = 2;
	CHECK(reader.Stale());
}

void JoinsAtNewest()
{
	Writer writer;
	writer.Open(6, 32);
	writer.Count(1000);
	RingReader reader;
	Block block;
	reader.Attach(writer.View(), writer.Bytes());
	CHECK(!reader.Read(block));
	writer.Count(10);
	uint32_t first = 0, next = 0;
	CHECK(reader.Read(block) && block.frames == 10);
	CHECK(Consecutive(block, 6, first, next) && first == 6000);
	CHECK(!reader.Read(block));
	CHECK(reader.Skips() == 0);
}

void FollowsStreams()
{
	Writer writer;
	RingReader reader;
	Block block;
	uint32_t first = 0, next = 0;
	reader.Attach(writer.View(), writer.Bytes());
	CHECK(!reader.Read(block));

	// 已经在等待时，新流从起点开始，一帧不少。
	writer.Open(2, 32);
	writer.Count(7);
	CHECK(reader.Read(block) && block.frames == 7 && Consecutive(block, 2, first, next) && first == 0);

	// 换流后旧流没读完的部分不会按新格式解释。
	writer.Count(5);
	writer.Open(6, 32, false, 44100);
	writer.counter = 600;
	writer.Count(3);
	CHECK(reader.Read(block) && block.frames == 3 && Consecutive(block, 6, first, next) && first == 600);
	CHECK(reader.Current().rate == 44100 && reader.Current().channels == 6);

	writer.Close();
	CHECK(!reader.Read(block) && reader.Current().generation == 0);

	// 换了进程但编号相同，也算新的流。
	writer.Open(2, 32);
	writer.Count(4);
	CHECK(reader.Read(block) && block.frames == 4);
	writer.Count(4);
	writer.header.writer_pid = 200;
	writer.header.start_pos = writer.header.write_pos;
	writer.Count(2);
	CHECK(reader.Read(block) && block.frames == 2);

	// 不支持的格式只等待，换回支持的格式后继续。
	writer.Open(2, 64, true);
	writer.Write("0123456789abcdef", 16);
	CHECK(!reader.Read(block));
	writer.Open(2, 16);
	writer.Write("01234567", 8);
	CHECK(reader.Read(block) && block.frames == 2);

	// 正在改写时不采用。
	writer.Write("0123", 4);
	++writer.header.sequence;
	CHECK(!reader.Read(block));
	++writer.header.sequence;
	CHECK(reader.Read(block) && block.frames == 1);
}

void WrapsAndSkips()
{
	Writer writer;
	RingReader reader;
	Block block;
	reader.Attach(writer.View(), writer.Bytes());
	reader.Read(block);
	writer.Open(6, 32); // 24 字节一帧，不整除环长，绕回时会拆开一帧
	uint32_t expected = 0;
	bool intact = true;
	for (int i = 0; i < 400; ++i) {
		writer.Count(441);
		uint32_t first = 0, next = 0;
		intact = intact && reader.Read(block) && block.frames == 441 && Consecutive(block, 6, first, next) &&
			 first == expected;
		expected = next;
	}
	CHECK(intact);
	CHECK(reader.Skips() == 0);

	// 落后超过半个环时跳到最新的整帧。
	for (int i = 0; i < 60; ++i)
		writer.Count(441);
	CHECK(!reader.Read(block) && reader.Skips() == 1);
	const uint32_t resume = writer.counter;
	writer.Count(3);
	uint32_t first = 0, next = 0;
	CHECK(reader.Read(block) && block.frames == 3 && Consecutive(block, 6, first, next) && first == resume);

	// 数据率低时环能放下数秒，仍以一秒为限。
	writer.Open(2, 16);
	const std::vector<uint8_t> second(48000 * 4);
	writer.Write(second.data(), 48000 * 4);
	CHECK(reader.Read(block) && block.frames == 48000);
	writer.Write(second.data(), 48000 * 4);
	writer.Write(second.data(), 4);
	CHECK(!reader.Read(block) && reader.Skips() == 2);
}

void OverwrittenWhileCopying()
{
	Writer writer;
	RingReader reader;
	Block block;
	uint32_t first = 0, next = 0;
	reader.Attach(writer.View(), writer.Bytes());
	reader.Read(block);
	writer.Open(2, 32);
	const auto fill = [&](uint32_t bytes) {
		for (; bytes; bytes -= std::min(bytes, 65536u))
			writer.Count(std::min(bytes, 65536u) / 8);
	};

	// 写入方在发布位置之前，已经可能改写其后一个分块。刚好留出这个余量时仍可用，再多一帧就不能用。
	const uint32_t margin = YUME_AUDIO_RING_BYTES - YUME_AUDIO_MAX_CHUNK;
	fill(800);
	CHECK(ReaderProbe::Copy(reader));
	fill(margin - 800);
	CHECK(ReaderProbe::Verify(reader, block) && block.frames == 100 && Consecutive(block, 2, first, next));
	CHECK(reader.Skips() == 0);

	writer.Open(2, 32);
	fill(800);
	CHECK(ReaderProbe::Copy(reader));
	fill(margin - 800 + 8);
	CHECK(!ReaderProbe::Verify(reader, block) && reader.Skips() == 1);
	const uint32_t resume = writer.counter;
	fill(80);
	CHECK(reader.Read(block) && block.frames == 10 && Consecutive(block, 2, first, next) && first == resume);

	// 复制期间换流，按旧格式取出的数据作废，新流从起点开始。
	fill(80);
	CHECK(ReaderProbe::Copy(reader));
	writer.Open(6, 32);
	writer.counter = 6000;
	writer.Count(9);
	CHECK(!ReaderProbe::Verify(reader, block));
	CHECK(reader.Read(block) && block.frames == 9 && Consecutive(block, 6, first, next) && first == 6000);
}

void Stamps()
{
	Writer writer;
	RingReader reader;
	Block block;
	reader.Attach(writer.View(), writer.Bytes());
	reader.Read(block);
	writer.Count(7); // 流的起点不在环的开头
	writer.Open(6, 32);
	writer.header.stamp_qpc = 0;
	writer.Count(100);
	CHECK(!reader.Read(block));
	writer.Stamp(5000);
	CHECK(reader.Read(block) && block.restarted && block.frames == 100);
	CHECK(block.firstFrame == 0 && block.stampFrame == 100 && block.stampQpc == 5000);
	writer.Count(30);
	writer.Stamp(9000);
	writer.Count(100);
	CHECK(reader.Read(block) && !block.restarted && block.frames == 130);
	CHECK(block.firstFrame == 100 && block.stampFrame == 130 && block.stampQpc == 9000);
	writer.Open(6, 32);
	writer.Count(1);
	CHECK(reader.Read(block) && block.restarted && block.firstFrame == 0);
}

void Concurrent()
{
	// 用最小的环边写边读。读取端每隔一段时间停下，等写入端绕过一整圈，不依赖机器快慢。
	// 读出的每一块都必须连续，且只属于一条流。
	Writer writer(2 * YUME_AUDIO_MAX_CHUNK);
	RingReader reader;
	Block block;
	reader.Attach(writer.View(), writer.Bytes());
	reader.Read(block);
	std::atomic<bool> stop{false};
	std::thread thread([&] {
		uint32_t seed = 1;
		for (int i = 0; !stop; ++i) {
			if (i % 500 == 0) {
				writer.counter = writer.generation % 2 ? 0 : kSixChannelBase;
				writer.Open(writer.generation % 2 ? 2 : 6, 32);
			}
			seed = seed * 1103515245 + 12345;
			writer.Count(1 + (seed >> 16) % 2000);
			if (seed & 0x700000)
				std::this_thread::yield();
			else
				std::this_thread::sleep_for(std::chrono::microseconds(200));
		}
	});
	const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(4);
	uint64_t blocks = 0, broken = 0;
	while (std::chrono::steady_clock::now() < end) {
		if (!reader.Read(block))
			continue;
		++blocks;
		uint32_t first = 0, next = 0;
		const uint16_t channels = reader.Current().channels;
		if (!Consecutive(block, channels, first, next) || (first >= kSixChannelBase) != (channels == 6))
			++broken;
		if (blocks % 50 == 0) {
			const uint64_t lapped = writer.Written() + 2 * writer.header.ring_bytes;
			while (writer.Written() < lapped && std::chrono::steady_clock::now() < end)
				std::this_thread::yield();
		}
	}
	stop = true;
	thread.join();
	std::printf("concurrent blocks=%llu skips=%llu broken=%llu\n", static_cast<unsigned long long>(blocks),
		    static_cast<unsigned long long>(reader.Skips()), static_cast<unsigned long long>(broken));
	CHECK(blocks > 100);
	CHECK(reader.Skips() > 0);
	CHECK(broken == 0);
}

bool Near(float actual, double expected)
{
	return std::fabs(actual - expected) < 1e-6;
}

void Conversion()
{
	Stream stream;
	stream.rate = 48000;
	Block block;
	float left[2], right[2];
	const auto run = [&](uint16_t channels, uint16_t bits, bool floating, const void *data, uint32_t frames,
			     Mix mix = Mix::Main) {
		stream.channels = channels;
		stream.bits = bits;
		stream.align = static_cast<uint16_t>(channels * bits / 8);
		stream.floating = floating;
		block.data = static_cast<const uint8_t *>(data);
		block.frames = frames;
		CHECK(Supported(stream));
		ToStereo(stream, block, mix, left, right);
	};

	const int16_t s16[] = {-32768, 16384, 0, 32767};
	run(2, 16, false, s16, 2);
	CHECK(left[0] == -1.0f && right[0] == 0.5f && left[1] == 0.0f && Near(right[1], 32767 / 32768.0));

	const uint8_t s24[] = {0x00, 0x00, 0x80, 0x00, 0x00, 0x40, 0xff, 0xff, 0xff, 0x01, 0x00, 0x00};
	run(2, 24, false, s24, 2);
	CHECK(left[0] == -1.0f && right[0] == 0.5f && left[1] == -1 / 8388608.0f && right[1] == 1 / 8388608.0f);

	const int32_t s32[] = {INT32_MIN, 0x40000000, 0x100, -0x100};
	run(2, 32, false, s32, 2);
	CHECK(left[0] == -1.0f && right[0] == 0.5f && left[1] == 1 / 8388608.0f && right[1] == -1 / 8388608.0f);

	const float f32[] = {1.5f, -0.25f, 0.1f, 0.9f, 0.2f, 0.3f};
	run(1, 32, true, f32, 2);
	CHECK(left[0] == 1.5f && right[0] == 1.5f && left[1] == -0.25f && right[1] == -0.25f);
	run(6, 32, true, f32, 1);
	CHECK(left[0] == 1.5f && right[0] == -0.25f);
	run(6, 32, true, f32, 1, Mix::All);
	CHECK(Near(left[0], 1.5 + 0.707 * 0.1 + 0.707 * 0.2) && Near(right[0], -0.25 + 0.707 * 0.1 + 0.707 * 0.3));
	run(2, 32, true, f32, 1, Mix::All);
	CHECK(left[0] == 1.5f && right[0] == -0.25f);

	stream.align = 7;
	CHECK(!Supported(stream));
}

} // namespace

int main()
{
	Attach();
	JoinsAtNewest();
	FollowsStreams();
	WrapsAndSkips();
	OverwrittenWhileCopying();
	Stamps();
	Concurrent();
	Conversion();
	return Finish();
}
