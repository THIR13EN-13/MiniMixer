#pragma once

#include <JuceHeader.h>

namespace minimixer
{

enum class VirtualDriverOperation
{
    install,
    uninstall
};

/** 返回系统是否已存在 ASIOVADPRO 根枚举虚拟音频设备。 */
bool isVirtualDriverInstalled();

/** 当前可执行文件旁是否存在可安装的驱动包。 */
bool hasVirtualDriverPackage();

/** 识别由设置页启动的隐藏维护进程参数。 */
bool isVirtualDriverMaintenanceCommandLine (const juce::String& commandLine);

/** 在提权维护进程中执行操作并显示原生结果对话框。 */
int runVirtualDriverMaintenanceCommand (const juce::String& commandLine);

/** 请求 UAC 提权并启动维护进程。返回的句柄由 waitForVirtualDriverOperation 关闭。 */
void* launchVirtualDriverOperation (VirtualDriverOperation operation, juce::String& errorMessage);

/** 等待维护进程结束并关闭句柄。0/2 表示成功（2 需要重启），负值表示等待失败。 */
int waitForVirtualDriverOperation (void* processHandle);

} // namespace minimixer
