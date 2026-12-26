// SPDX-License-Identifier: GPL-2.0-or-later
#include "ring_reader.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace yume {
namespace {

// 写入方是另一个进程。每次都从内存重新读取，之后的读取不会提前到它前面。
template<typename T> T Load(const T &field)
{
	const T value = *const_cast<const volatile T *>(&field);
	std::atomic_thread_fence(std::memory_order_acquire);
	return value;
}

} // namespace

bool Supported(const Stream &stream)
{
	const bool sample = stream.floating ? stream.bits == 32
					    : stream.bits == 16 || stream.bits == 24 || stream.bits == 32;
	return sample && stream.channels >= 1 && stream.channels <= 32 && stream.rate >= 8000 &&
	       stream.rate <= 384000 && stream.align == stream.channels * stream.bits / 8;
}

RingReader::Attached RingReader::Attach(const void *view, size_t bytes)
{
	Detach();
	const auto *candidate = static_cast<const YumeAudioHeader *>(view);
	if (bytes < sizeof(YumeAudioHeader) || Load(candidate->magic) != YUME_AUDIO_MAGIC)
		return Attached::NotReady;

	const uint32_t size = candidate->ring_bytes;
	const uint32_t offset = candidate->header_bytes;
	if (candidate->version != YUME_AUDIO_VERSION || offset < sizeof(YumeAudioHeader) ||
	    size < 2 * YUME_AUDIO_MAX_CHUNK || (size & (size - 1)) || bytes < size_t(offset) + size)
		return Attached::Incompatible;

	header = candidate;
	ring = static_cast<const uint8_t *>(view) + offset;
	ringBytes = size;
	stream = {};
	joined = false;
	return Attached::Ok;
}

bool RingReader::Stale() const
{
	return !header || Load(header->magic) != YUME_AUDIO_MAGIC || Load(header->version) != YUME_AUDIO_VERSION;
}

bool RingReader::Snapshot(Stream &out) const
{
	for (int attempt = 0; attempt < 16; ++attempt) {
		const uint32_t before = Load(header->sequence);
		if (before & 1)
			continue;
		out.generation = Load(header->format_gen);
		out.writer = Load(header->writer_pid);
		out.rate = Load(header->sample_rate);
		out.channels = Load(header->channels);
		out.bits = Load(header->container_bits);
		out.align = Load(header->block_align);
		out.floating = Load(header->is_float) != 0;
		out.exclusive = Load(header->is_exclusive) != 0;
		out.start = Load(header->start_pos);
		out.stampPosition = Load(header->stamp_pos);
		out.stampQpc = Load(header->stamp_qpc);
		if (Load(header->sequence) == before)
			return true;
	}
	return false;
}

bool RingReader::Copy()
{
	Stream now;
	if (!header || !Snapshot(now))
		return false;

	const bool changed = !joined || now.generation != stream.generation || now.writer != stream.writer;
	const bool late = !joined;
	stream = now;
	joined = true;
	const uint64_t written = Load(header->write_pos);
	if (changed) {
		// 中途接入时从最新位置开始，否则会把过去的声音当成现在的送出。
		position = late ? written : stream.start;
		restarted = true;
	}
	// 时间戳先于数据发布，没有时间戳就还没有数据。
	if (!stream.generation || !stream.stampQpc || !Supported(stream) || written <= position)
		return false;

	// OBS 最多缓冲约一秒，更早的数据送进去也会被丢弃。
	const uint64_t limit = std::min<uint64_t>(ringBytes / 2, uint64_t(stream.rate) * stream.align);
	if (written - position > limit) {
		position = written;
		++skips;
		return false;
	}

	frames = static_cast<uint32_t>((written - position) / stream.align);
	const uint32_t bytes = frames * stream.align;
	buffer.resize(bytes);
	const auto offset = static_cast<uint32_t>(position & (ringBytes - 1));
	const uint32_t first = std::min(bytes, ringBytes - offset);
	std::memcpy(buffer.data(), ring + offset, first);
	std::memcpy(buffer.data() + first, ring, bytes - first);
	std::atomic_thread_fence(std::memory_order_acquire);
	return frames != 0;
}

bool RingReader::Verify(Block &block)
{
	const uint64_t written = Load(header->write_pos);
	if (Load(header->format_gen) != stream.generation)
		return false;
	if (written + YUME_AUDIO_MAX_CHUNK - position > ringBytes) {
		position = written;
		++skips;
		return false;
	}

	block.restarted = restarted;
	restarted = false;
	block.data = buffer.data();
	block.frames = frames;
	block.firstFrame = (position - stream.start) / stream.align;
	block.stampFrame = (stream.stampPosition - stream.start) / stream.align;
	block.stampQpc = stream.stampQpc;
	position += uint64_t(frames) * stream.align;
	return true;
}

} // namespace yume
