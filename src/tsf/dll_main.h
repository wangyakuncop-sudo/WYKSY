// DLL 入口：COM 类工厂与注册函数。
#pragma once

#include <windows.h>

namespace mo::tsf {

// 实例计数：0 时可以卸载 DLL
void DllAddRef();
void DllRelease();
HINSTANCE DllInstance();
void SetDllInstance(HINSTANCE inst);

// 标准 COM 导出
HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, void ** ppv);
HRESULT STDAPICALLTYPE DllCanUnloadNow();
HRESULT STDAPICALLTYPE DllRegisterServer();
HRESULT STDAPICALLTYPE DllUnregisterServer();

}  // namespace mo::tsf
