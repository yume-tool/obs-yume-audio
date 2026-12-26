// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdio>

inline int failures = 0;
#define CHECK(condition)                                                          \
	do {                                                                      \
		if (!(condition)) {                                               \
			std::printf("FAIL %s:%d %s\n", __func__, __LINE__, #condition); \
			++failures;                                               \
		}                                                                 \
	} while (0)

inline int Finish()
{
	if (failures)
		std::printf("%d failed\n", failures);
	else
		std::printf("ok\n");
	return failures != 0;
}
