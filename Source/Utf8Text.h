#pragma once

#include <JuceHeader.h>

//==============================================================================
// JUCE 的 TRANS 宏会把字符串字面量按 ASCII 解析（juce::String 的 const char*
// 构造函数假定 ASCII），中文字面量因此显示为乱码。
// 本工程源码统一以 /utf-8 编译，这里把 TRANS 改为按 UTF-8 解析。
// 该头文件通过 CMake 的 /FI 选项强制包含进所有 C++ 编译单元。
#undef TRANS
#define TRANS(stringLiteral) juce::translate (juce::CharPointer_UTF8 (stringLiteral))
