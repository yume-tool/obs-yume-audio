// SPDX-License-Identifier: GPL-2.0-or-later
// 模拟游戏向共享内存写入声音，供没有游戏时在 OBS 里检查插件。
// 左声道每秒响一声，窗口同时闪白，用来核对录像的音画偏差。右声道是固定的轻微噪声，用来核对有没有缺口。
// 用法：fake_game [秒数] [声道数] [每 5 秒停顿的毫秒数]，停顿后一次补交，模拟游戏偶尔卡顿。
#include "yume_audio_share.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kPacket = 480;
constexpr size_t kBytes = sizeof(YumeAudioHeader) + YUME_AUDIO_RING_BYTES;

YumeAudioHeader *header;
bool lit;

template<typename F> void Edit(F change)
{
	InterlockedExchange(reinterpret_cast<volatile LONG *>(&header->sequence), header->sequence | 1);
	change();
	InterlockedIncrement(reinterpret_cast<volatile LONG *>(&header->sequence));
}

// 只由帧号决定，录像里任意一段都能认出是第几帧。
double Noise(uint64_t frame)
{
	uint32_t x = static_cast<uint32_t>(frame) * 2654435761u;
	x ^= x >> 15;
	x *= 2246822519u;
	x ^= x >> 13;
	return 0.02 * (x / 2147483648.0 - 1);
}

uint64_t Now()
{
	LARGE_INTEGER value;
	QueryPerformanceCounter(&value);
	return value.QuadPart;
}

LRESULT CALLBACK Paint(HWND window, UINT message, WPARAM w, LPARAM l)
{
	if (message == WM_PAINT) {
		PAINTSTRUCT paint;
		BeginPaint(window, &paint);
		FillRect(paint.hdc, &paint.rcPaint,
			 static_cast<HBRUSH>(GetStockObject(lit ? WHITE_BRUSH : BLACK_BRUSH)));
		EndPaint(window, &paint);
		return 0;
	}
	if (message == WM_DESTROY)
		PostQuitMessage(0);
	return DefWindowProcW(window, message, w, l);
}

} // namespace

int main(int argc, char **argv)
{
	const uint64_t seconds = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 60;
	const auto channels = static_cast<uint16_t>(argc > 2 ? std::atoi(argv[2]) : 6);
	const uint64_t stall = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 0;
	if (channels != 2 && channels != 6)
		return 2;

	const HANDLE mapping =
		CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, kBytes, YUME_AUDIO_MAPPING);
	header = mapping ? static_cast<YumeAudioHeader *>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, kBytes))
			 : nullptr;
	if (!header) {
		std::printf("cannot create the mapping, error %lu\n", GetLastError());
		return 1;
	}
	auto *ring = reinterpret_cast<uint8_t *>(header) + sizeof(YumeAudioHeader);
	const uint16_t align = channels * 4;
	header->version = YUME_AUDIO_VERSION;
	header->header_bytes = sizeof(YumeAudioHeader);
	header->ring_bytes = YUME_AUDIO_RING_BYTES;
	Edit([&] {
		++header->format_gen;
		header->sample_rate = kRate;
		header->channels = channels;
		header->container_bits = 32;
		header->valid_bits = 24;
		header->block_align = align;
		header->is_float = 0;
		header->is_exclusive = 1;
		header->start_pos = header->stamp_pos = header->write_pos;
		header->stamp_qpc = 0;
	});
	header->writer_pid = GetCurrentProcessId();
	header->magic = YUME_AUDIO_MAGIC;

	WNDCLASSW type{};
	type.lpfnWndProc = Paint;
	type.hInstance = GetModuleHandleW(nullptr);
	type.lpszClassName = L"YumeFakeGame";
	RegisterClassW(&type);
	const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, type.lpszClassName, L"fake game",
					    WS_POPUP | WS_VISIBLE, 0, 0, 320, 180, nullptr, nullptr, type.hInstance,
					    nullptr);

	// 耳机声道一直有另一个音高，用来分辨录到的是哪些声道。
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	const auto tone = [](uint64_t frame, double hz) {
		return std::sin(6.283185307179586 * hz * (frame % kRate) / kRate);
	};
	std::vector<int32_t> packet(size_t(kPacket) * channels);
	const uint64_t begin = Now();
	for (uint64_t frame = 0; frame < seconds * kRate;) {
		MSG message;
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
			if (message.message == WM_QUIT)
				return 0;
			DispatchMessageW(&message);
		}
		if ((Now() - begin) * kRate / frequency.QuadPart < frame) {
			Sleep(1);
			continue;
		}
		if (stall && frame && frame % (5 * kRate) == 0)
			Sleep(static_cast<DWORD>(stall));
		for (uint32_t i = 0; i < kPacket; ++i) {
			const uint64_t at = frame + i;
			const bool beep = at % kRate < kRate / 20;
			int32_t *sample = &packet[size_t(i) * channels];
			for (uint16_t c = 0; c < channels; ++c) {
				double value = 0;
				if (c == 0)
					value = beep ? 0.5 * tone(at, 1000) : 0;
				else if (c == 1)
					value = Noise(at);
				else if (c >= 4)
					value = 0.1 * tone(at, 300);
				sample[c] = static_cast<int32_t>(value * 8388607) * 256;
			}
		}
		Edit([&] {
			header->stamp_pos = header->write_pos;
			header->stamp_qpc = Now();
		});
		const uint32_t bytes = kPacket * align;
		const auto offset = static_cast<uint32_t>(header->write_pos & (YUME_AUDIO_RING_BYTES - 1));
		const uint32_t first = min(bytes, YUME_AUDIO_RING_BYTES - offset);
		std::memcpy(ring + offset, packet.data(), first);
		std::memcpy(ring, reinterpret_cast<uint8_t *>(packet.data()) + first, bytes - first);
		InterlockedExchangeAdd64(reinterpret_cast<volatile LONG64 *>(&header->write_pos), bytes);
		const bool light = frame % kRate < kRate / 10;
		if (light != lit) {
			lit = light;
			InvalidateRect(window, nullptr, FALSE);
			UpdateWindow(window);
		}
		frame += kPacket;
	}
	Edit([] { header->format_gen = 0; });
	header->writer_pid = 0;
	return 0;
}
