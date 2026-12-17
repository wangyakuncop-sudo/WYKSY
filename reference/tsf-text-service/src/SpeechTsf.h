#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <msctf.h>

// 本 TIP 固定使用的身份（一旦发布就不要改，注册表里认这两个 GUID）
extern const GUID    CLSID_WISpeechTsf;        // {7A0F2C11-3B7D-4E52-9A61-1D2E4F8C7B90}
extern const GUID    GUID_WISpeechProfile;     // {6B1E9A74-2C58-4F03-8D6B-3A9F5E7C1D42}
extern const LANGID  WISpeechLangId;           // 0x0804 简体中文
extern const wchar_t* const kWISpeechName;     // 输入法列表里显示的名字
extern const wchar_t* const kWISpeechPipeName; // 服务端 → TIP 的命名管道

// 管道线程 → TSF 线程（UI 线程）的投递消息
#define WM_WI_INSERT (WM_APP + 0x51)

extern HINSTANCE g_wiInstance;

// 供 DllGetClassObject 使用：创建一个 TIP 实例（返回 ITfTextInputProcessorEx）
IUnknown* WICreateSpeechTsf();
