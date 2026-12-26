// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "ring_reader.h"

namespace yume {

// 游戏输出 6 声道时，0/1 是主声道，2/3 是副声道，4/5 是音量单独可调的耳机声道。
enum class Mix { Main, All };

// 转成两路浮点。单声道复制到左右两路。
void ToStereo(const Stream &stream, const Block &block, Mix mix, float *left, float *right);

} // namespace yume
