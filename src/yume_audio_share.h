/* SPDX-License-Identifier: MIT
 *
 * Yume 与 OBS 插件之间的共享内存协议，版本 1。宿主是唯一写入方，插件只读打开。
 * 小端，自然对齐，32 位与 64 位进程看到的布局一致。环形缓冲从 header_bytes 处开始。
 *
 * 写入方从不等待读取方，环写满后覆盖旧数据。位置是累计字节数，只增不减，取模后即环内偏移。
 *
 * 读取一块数据的顺序：
 *   1. 读 sequence。奇数表示正在改写，稍后再试。读出 format_gen 至 stamp_qpc 后再读一次 sequence，
 *      两次相同才采用。
 *   2. 读 write_pos。落后超过半个环时跳到最新位置。每次从 start_pos 起按 block_align 的整数倍前进。
 *   3. 复制数据，然后重读 write_pos 与 format_gen。format_gen 已变，或
 *      write_pos + YUME_AUDIO_MAX_CHUNK - 读取起点 > ring_bytes 时，这一块可能已被覆盖，丢弃。
 *      第 2 步读到的 write_pos 可能已包含下一条流的数据，通过这次复查后才能按原格式解释。
 *
 * 读取期间一直保留映射句柄。只留视图时系统会收回对象名称，下一局游戏将另建一块内存，旧视图不再更新。
 * format_gen 或 writer_pid 变化后从新的 start_pos 重新开始。切换一次输出设备可能连续变化两次。
 * 游戏被强制结束时头部停留在最后状态，读取方以 write_pos 停止增长和 writer_pid 对应的进程退出判断断流。
 */
#ifndef YUME_AUDIO_SHARE_H
#define YUME_AUDIO_SHARE_H

#include <stdint.h>

#define YUME_AUDIO_MAPPING L"Local\\YumeAudio.v1"
#define YUME_AUDIO_MAGIC UINT32_C(0x44554159) /* 内存中依次为 Y A U D，其余字段就绪后才写入 */
#define YUME_AUDIO_VERSION 1
#define YUME_AUDIO_RING_BYTES UINT32_C(0x100000)
/* 写入方发布 write_pos 之前，最多已改写其后这么多字节。 */
#define YUME_AUDIO_MAX_CHUNK UINT32_C(0x10000)

typedef struct YumeAudioHeader {
    uint32_t magic;
    uint16_t version, header_bytes;
    uint32_t ring_bytes; /* 2 的幂 */
    uint32_t writer_pid; /* 0 表示宿主已停止写入 */
    uint32_t sequence;   /* 奇数表示 format_gen 至 stamp_qpc 正在改写 */
    uint32_t format_gen; /* 每次流重建加一，0 表示当前没有流 */
    uint32_t sample_rate, channel_mask;
    uint16_t channels, container_bits, valid_bits, block_align;
    uint16_t is_float, is_exclusive;
    uint32_t reserved;
    uint64_t start_pos;            /* 当前流的起点 */
    uint64_t stamp_pos, stamp_qpc; /* stamp_pos 处的数据交给声卡时的 QPC，约 10 ms 更新一次，0 表示尚无 */
    uint64_t write_pos;            /* 数据写完后才发布，总在整帧边界 */
} YumeAudioHeader;

#endif
