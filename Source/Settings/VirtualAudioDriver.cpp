#include "VirtualAudioDriver.h"

#if JUCE_WINDOWS

#ifndef NOMINMAX
 #define NOMINMAX
#endif
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <cfgmgr32.h>
#include <shellapi.h>

#include <vector>

namespace minimixer
{
namespace
{
constexpr auto hardwareId = L"*ASIOVADPRO";
constexpr auto installArgument = "--virtual-driver-install";
constexpr auto uninstallArgument = "--virtual-driver-uninstall";

struct OperationResult
{
    bool succeeded = false;
    bool rebootRequired = false;
    juce::String message;
};

juce::String getWindowsErrorMessage (DWORD error)
{
    wchar_t* buffer = nullptr;
    const auto length = FormatMessageW (FORMAT_MESSAGE_ALLOCATE_BUFFER
                                        | FORMAT_MESSAGE_FROM_SYSTEM
                                        | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr, error, 0,
                                        reinterpret_cast<wchar_t*> (&buffer), 0, nullptr);

    auto text = length > 0 ? juce::String (buffer).trim() : TRANS ("未知 Windows 错误");
    if (buffer != nullptr)
        LocalFree (buffer);

    return text + " (0x" + juce::String::toHexString (static_cast<int> (error)).toUpperCase() + ")";
}

OperationResult failure (const juce::String& action, DWORD error)
{
    return { false, false, action + "\n\n" + getWindowsErrorMessage (error) };
}

juce::File getPackageDirectory()
{
    return juce::File::getSpecialLocation (juce::File::currentExecutableFile)
        .getSiblingFile ("ASIOVADPRO")
        .getChildFile ("Driver");
}

juce::File getPackageFile (const juce::String& name)
{
    return getPackageDirectory().getChildFile (name);
}

bool isAsioVadProHardwareId (HDEVINFO deviceSet, SP_DEVINFO_DATA& deviceData)
{
    DWORD requiredSize = 0;
    SetupDiGetDeviceRegistryPropertyW (deviceSet, &deviceData, SPDRP_HARDWAREID,
                                      nullptr, nullptr, 0, &requiredSize);
    if (requiredSize == 0)
        return false;

    std::vector<BYTE> value (requiredSize);
    if (! SetupDiGetDeviceRegistryPropertyW (deviceSet, &deviceData, SPDRP_HARDWAREID,
                                            nullptr, value.data(), requiredSize, nullptr))
        return false;

    auto* current = reinterpret_cast<const wchar_t*> (value.data());
    while (*current != L'\0')
    {
        if (_wcsicmp (current, hardwareId) == 0)
            return true;

        current += wcslen (current) + 1;
    }

    return false;
}

juce::String getOemInfPath (HDEVINFO deviceSet, SP_DEVINFO_DATA& deviceData)
{
    juce::String result;

    if (! SetupDiBuildDriverInfoList (deviceSet, &deviceData, SPDIT_COMPATDRIVER))
        return result;

    SP_DRVINFO_DATA_W driverData {};
    driverData.cbSize = sizeof (driverData);

    if (SetupDiEnumDriverInfoW (deviceSet, &deviceData, SPDIT_COMPATDRIVER, 0, &driverData))
    {
        std::vector<BYTE> buffer (sizeof (SP_DRVINFO_DETAIL_DATA_W) + 2048);
        auto* details = reinterpret_cast<SP_DRVINFO_DETAIL_DATA_W*> (buffer.data());
        details->cbSize = sizeof (SP_DRVINFO_DETAIL_DATA_W);
        DWORD requiredSize = 0;

        if (SetupDiGetDriverInfoDetailW (deviceSet, &deviceData, &driverData, details,
                                         static_cast<DWORD> (buffer.size()), &requiredSize))
            result = details->InfFileName;
    }

    SetupDiDestroyDriverInfoList (deviceSet, &deviceData, SPDIT_COMPATDRIVER);
    return result;
}

OperationResult installDriver()
{
    if (isVirtualDriverInstalled())
        return { true, false, TRANS ("ASIOVADPRO 已经安装。") };

    const auto infFile = getPackageFile ("asiovadpro.inf");
    GUID classGuid {};
    wchar_t className[64] {};

    if (! SetupDiGetINFClassW (infFile.getFullPathName().toWideCharPointer(), &classGuid,
                               className, 64, nullptr))
        return failure (TRANS ("无法读取 ASIOVADPRO INF 的设备类别。"), GetLastError());

    auto* deviceSet = SetupDiCreateDeviceInfoList (&classGuid, nullptr);
    if (deviceSet == INVALID_HANDLE_VALUE)
        return failure (TRANS ("无法创建设备信息集合。"), GetLastError());

    SP_DEVINFO_DATA deviceData {};
    deviceData.cbSize = sizeof (deviceData);
    OperationResult result;
    bool registered = false;

    if (! SetupDiCreateDeviceInfoW (deviceSet, className, &classGuid, nullptr, nullptr,
                                    DICD_GENERATE_ID, &deviceData))
    {
        result = failure (TRANS ("无法创建 ASIOVADPRO 根枚举设备。"), GetLastError());
    }
    else
    {
        wchar_t multiSzHardwareId[] = L"*ASIOVADPRO\0";
        if (! SetupDiSetDeviceRegistryPropertyW (deviceSet, &deviceData, SPDRP_HARDWAREID,
                reinterpret_cast<const BYTE*> (multiSzHardwareId), sizeof (multiSzHardwareId)))
        {
            result = failure (TRANS ("无法设置 ASIOVADPRO 硬件 ID。"), GetLastError());
        }
        else if (! SetupDiCallClassInstaller (DIF_REGISTERDEVICE, deviceSet, &deviceData))
        {
            result = failure (TRANS ("无法注册 ASIOVADPRO 根枚举设备。"), GetLastError());
        }
        else
        {
            registered = true;
            BOOL rebootRequired = FALSE;
            if (! UpdateDriverForPlugAndPlayDevicesW (nullptr, hardwareId,
                    infFile.getFullPathName().toWideCharPointer(), INSTALLFLAG_FORCE,
                    &rebootRequired))
            {
                result = failure (TRANS ("ASIOVADPRO 驱动安装失败。"), GetLastError());
            }
            else
            {
                ULONG deviceStatus = 0;
                ULONG problemCode = 0;
                const auto configResult = CM_Get_DevNode_Status (&deviceStatus, &problemCode,
                                                                 deviceData.DevInst, 0);
                if (configResult == CR_SUCCESS && (deviceStatus & DN_HAS_PROBLEM) != 0)
                {
                    result = { false, rebootRequired != FALSE,
                               TRANS ("驱动已安装，但设备报告问题代码：")
                                   + juce::String (static_cast<int> (problemCode)) };
                }
                else
                {
                    result = { true, rebootRequired != FALSE, TRANS ("ASIOVADPRO 安装成功。") };
                }
            }
        }
    }

    if (! result.succeeded && registered)
        SetupDiCallClassInstaller (DIF_REMOVE, deviceSet, &deviceData);

    SetupDiDestroyDeviceInfoList (deviceSet);
    return result;
}

OperationResult uninstallDriver()
{
    bool removedAny = false;
    bool rebootRequired = false;
    juce::String oemInfPath;
    OperationResult result { true, false, TRANS ("ASIOVADPRO 卸载成功。") };

    for (;;)
    {
        auto* deviceSet = SetupDiGetClassDevsW (nullptr, nullptr, nullptr,
                                                DIGCF_ALLCLASSES | DIGCF_PRESENT);
        if (deviceSet == INVALID_HANDLE_VALUE)
            return failure (TRANS ("无法枚举 Windows 设备。"), GetLastError());

        bool removedInThisPass = false;
        SP_DEVINFO_DATA deviceData {};
        deviceData.cbSize = sizeof (deviceData);

        for (DWORD index = 0; SetupDiEnumDeviceInfo (deviceSet, index, &deviceData); ++index)
        {
            if (! isAsioVadProHardwareId (deviceSet, deviceData))
                continue;

            if (oemInfPath.isEmpty())
                oemInfPath = getOemInfPath (deviceSet, deviceData);

            if (! SetupDiCallClassInstaller (DIF_REMOVE, deviceSet, &deviceData))
            {
                result = failure (TRANS ("无法移除 ASIOVADPRO。请关闭正在使用它的音频应用。"),
                                  GetLastError());
                SetupDiDestroyDeviceInfoList (deviceSet);
                return result;
            }

            SP_DEVINSTALL_PARAMS_W params {};
            params.cbSize = sizeof (params);
            if (SetupDiGetDeviceInstallParamsW (deviceSet, &deviceData, &params))
                rebootRequired = rebootRequired
                                 || (params.Flags & (DI_NEEDRESTART | DI_NEEDREBOOT)) != 0;

            removedAny = true;
            removedInThisPass = true;
            break;
        }

        SetupDiDestroyDeviceInfoList (deviceSet);
        if (! removedInThisPass)
            break;
    }

    if (! removedAny)
        return { true, false, TRANS ("ASIOVADPRO 未安装。") };

    result.rebootRequired = rebootRequired;
    if (isVirtualDriverInstalled() && ! rebootRequired)
        return { false, false, TRANS ("卸载未完成：ASIOVADPRO 设备仍然存在，请关闭使用它的程序后重试。") };

    if (oemInfPath.isNotEmpty())
    {
        const auto oemInfName = juce::File (oemInfPath).getFileName();
        if (! SetupUninstallOEMInfW (oemInfName.toWideCharPointer(), SUOI_FORCEDELETE, nullptr))
        {
            const auto error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && ! rebootRequired)
                return failure (TRANS ("设备已移除，但无法从驱动存储区删除 ASIOVADPRO 驱动包。"), error);
        }
    }

    return result;
}

OperationResult executeOperation (VirtualDriverOperation operation)
{
    return operation == VirtualDriverOperation::install ? installDriver() : uninstallDriver();
}

} // namespace

bool isVirtualDriverInstalled()
{
    auto* deviceSet = SetupDiGetClassDevsW (nullptr, nullptr, nullptr,
                                            DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (deviceSet == INVALID_HANDLE_VALUE)
        return false;

    bool found = false;
    SP_DEVINFO_DATA deviceData {};
    deviceData.cbSize = sizeof (deviceData);

    for (DWORD index = 0; SetupDiEnumDeviceInfo (deviceSet, index, &deviceData); ++index)
    {
        if (isAsioVadProHardwareId (deviceSet, deviceData))
        {
            found = true;
            break;
        }
    }

    SetupDiDestroyDeviceInfoList (deviceSet);
    return found;
}

bool hasVirtualDriverPackage()
{
    return getPackageFile ("asiovadpro.inf").existsAsFile()
        && getPackageFile ("asiovadpro.sys").existsAsFile()
        && getPackageFile ("asiovadpro.cat").existsAsFile();
}

bool isVirtualDriverMaintenanceCommandLine (const juce::String& commandLine)
{
    return commandLine.contains (installArgument) || commandLine.contains (uninstallArgument);
}

int runVirtualDriverMaintenanceCommand (const juce::String& commandLine)
{
    const auto operation = commandLine.contains (installArgument)
        ? VirtualDriverOperation::install : VirtualDriverOperation::uninstall;
    auto result = executeOperation (operation);

    if (result.rebootRequired)
        result.message += "\n\n" + TRANS ("Windows 要求重启后才能完成操作，请稍后手动重启。");

    MessageBoxW (nullptr, result.message.toWideCharPointer(), L"ASIOVADPRO",
                 MB_OK | MB_SETFOREGROUND | (result.succeeded ? MB_ICONINFORMATION : MB_ICONERROR));
    return result.succeeded ? (result.rebootRequired ? 2 : 0) : 1;
}

void* launchVirtualDriverOperation (VirtualDriverOperation operation, juce::String& errorMessage)
{
    if (operation == VirtualDriverOperation::install && ! hasVirtualDriverPackage())
    {
        errorMessage = TRANS ("找不到完整 ASIOVADPRO 驱动包。请确认 MiniMixer.exe 同级的 ASIOVADPRO/Driver 目录中存在 INF、SYS 和 CAT 文件。");
        return nullptr;
    }

    const auto executable = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    const auto arguments = operation == VirtualDriverOperation::install
        ? juce::String (installArgument) : juce::String (uninstallArgument);
    SHELLEXECUTEINFOW executeInfo {};
    executeInfo.cbSize = sizeof (executeInfo);
    executeInfo.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    executeInfo.lpVerb = L"runas";
    executeInfo.lpFile = executable.getFullPathName().toWideCharPointer();
    executeInfo.lpParameters = arguments.toWideCharPointer();
    executeInfo.lpDirectory = executable.getParentDirectory().getFullPathName().toWideCharPointer();
    executeInfo.nShow = SW_HIDE;

    if (! ShellExecuteExW (&executeInfo))
    {
        const auto error = GetLastError();
        errorMessage = error == ERROR_CANCELLED ? TRANS ("已取消管理员授权。")
                                                : getWindowsErrorMessage (error);
        return nullptr;
    }

    return executeInfo.hProcess;
}

int waitForVirtualDriverOperation (void* processHandle)
{
    if (processHandle == nullptr)
        return -1;

    auto* handle = static_cast<HANDLE> (processHandle);
    if (WaitForSingleObject (handle, INFINITE) != WAIT_OBJECT_0)
    {
        CloseHandle (handle);
        return -1;
    }

    DWORD exitCode = 0;
    const auto succeeded = GetExitCodeProcess (handle, &exitCode);
    CloseHandle (handle);
    return succeeded ? static_cast<int> (exitCode) : -1;
}

} // namespace minimixer

#else

namespace minimixer
{

bool isVirtualDriverInstalled() { return false; }
bool hasVirtualDriverPackage() { return false; }

bool isVirtualDriverMaintenanceCommandLine (const juce::String& commandLine)
{
    juce::ignoreUnused (commandLine);
    return false;
}

int runVirtualDriverMaintenanceCommand (const juce::String& commandLine)
{
    juce::ignoreUnused (commandLine);
    return -1;
}

void* launchVirtualDriverOperation (VirtualDriverOperation operation, juce::String& errorMessage)
{
    juce::ignoreUnused (operation);
    errorMessage = TRANS ("ASIOVADPRO 安装仅支持 Windows。");
    return nullptr;
}

int waitForVirtualDriverOperation (void* processHandle)
{
    juce::ignoreUnused (processHandle);
    return -1;
}

} // namespace minimixer

#endif
