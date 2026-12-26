// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "yume_audio_share.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace yume {

struct Stream {
	uint32_t generation = 0; // 0 表示当前没有流
	uint32_t writer = 0;
	uint32_t rate = 0;
	uint16_t channels = 0;
	uint16_t bits = 0;
	uint16_t align = 0;
	bool floating = false;
	bool exclusive = false;
	uint64_t start = 0;
	uint64_t stampPosition = 0;
	uint64_t stampQpc = 0;
};

bool Supported(const Stream &stream);

struct Block {
	bool restarted = false;        // 新的流，与上一块不连续
	const uint8_t *data = nullptr; // 下一次 Read 之前有效
	uint32_t frames = 0;
	// 都从流的起点计数。stampFrame 在 stampQpc 时交给声卡。
	uint64_t firstFrame = 0;
	uint64_t stampFrame = 0;
	uint64_t stampQpc = 0;
};

// 按 yume_audio_share.h 的步骤读取环形缓冲，不涉及操作系统与 OBS。
class RingReader {
public:
	enum class Attached { Ok, NotReady, Incompatible };

	Attached Attach(const void *view, size_t bytes);
	void Detach() { header = nullptr; }

	// 写入方换成了不兼容的版本，需要重新 Attach。
	bool Stale() const;
	// 取出上次之后的全部数据。没有新数据、流正在切换或数据已被覆盖时返回 false。
	bool Read(Block &block) { return Copy() && Verify(block); }

	const Stream &Current() const { return stream; }
	uint64_t Skips() const { return skips; }

private:
	friend struct ReaderProbe; // 测试在复制与复查之间插入写入

	bool Snapshot(Stream &out) const;
	bool Copy();
	bool Verify(Block &block);

	const YumeAudioHeader *header = nullptr;
	const uint8_t *ring = nullptr;
	uint32_t ringBytes = 0;
	Stream stream;
	bool joined = false;
	bool restarted = false;
	uint64_t position = 0;
	uint32_t frames = 0;
	uint64_t skips = 0;
	std::vector<uint8_t> buffer;
};

} // namespace yume
