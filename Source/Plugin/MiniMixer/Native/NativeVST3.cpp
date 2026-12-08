#include "NativeVST3.h"

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/smartpointer.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>

namespace minimixer
{
namespace nativevst3
{

namespace
{
namespace fs = std::filesystem;
using Steinberg::kResultOk;
using Steinberg::kResultFalse;

std::wstring utf8ToWide (const std::string& text)
{
    if (text.empty())
        return {};
    const auto size = MultiByteToWideChar (CP_UTF8, 0, text.data(),
                                           static_cast<int> (text.size()), nullptr, 0);
    if (size <= 0)
        return {};
    std::wstring result (static_cast<std::size_t> (size), L'\0');
    MultiByteToWideChar (CP_UTF8, 0, text.data(), static_cast<int> (text.size()),
                         result.data(), size);
    return result;
}

std::string wideToUtf8 (const std::wstring& text)
{
    if (text.empty())
        return {};
    const auto size = WideCharToMultiByte (CP_UTF8, 0, text.data(),
                                           static_cast<int> (text.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string result (static_cast<std::size_t> (size), '\0');
    WideCharToMultiByte (CP_UTF8, 0, text.data(), static_cast<int> (text.size()),
                         result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring lowerCase (std::wstring text)
{
    std::transform (text.begin(), text.end(), text.begin(), [] (wchar_t value)
    {
        return static_cast<wchar_t> (std::towlower (value));
    });
    return text;
}

class HostContext final : public Steinberg::Vst::HostApplication
{
public:
    Steinberg::tresult PLUGIN_API getName (Steinberg::Vst::String128 name) override
    {
        const char* hostName = "MiniMixer";
        int index = 0;
        for (; index < 127 && hostName[index] != 0; ++index)
            name[index] = static_cast<Steinberg::Vst::TChar> (hostName[index]);
        name[index] = 0;
        return kResultOk;
    }
};

class ScopedWorkingDirectory
{
public:
    explicit ScopedWorkingDirectory (const std::wstring& modulePath)
    {
        wchar_t current[MAX_PATH] {};
        const auto length = GetCurrentDirectoryW (MAX_PATH, current);
        if (length == 0 || length >= MAX_PATH)
            return;
        original = std::wstring (current, length);

        std::error_code error;
        fs::path path (modulePath);
        if (! fs::is_directory (path, error))
            path = path.parent_path();
        else
        {
            const auto architecturePath = path / L"Contents" / L"x86_64-win";
            if (fs::is_directory (architecturePath, error))
                path = architecturePath;
        }
        active = SetCurrentDirectoryW (path.wstring().c_str()) != 0;
    }

    ~ScopedWorkingDirectory()
    {
        if (active)
            SetCurrentDirectoryW (original.c_str());
    }

private:
    std::wstring original;
    bool active = false;
};

bool isVst3Path (const fs::path& path)
{
    return lowerCase (path.extension().wstring()) == L".vst3";
}

bool isResidue (const fs::path& path)
{
    const auto name = path.filename().wstring();
    if (name.rfind (L"._", 0) == 0)
        return true;
    for (const auto& part : path)
    {
        const auto value = part.wstring();
        if (value == L"__MACOSX" || value == L".DS_Store" || value == L".Spotlight-V100"
            || value == L".Trashes")
            return true;
    }
    return false;
}

struct LoadedModule
{
    VST3::Hosting::Module::Ptr module;
    std::wstring resolvedPath;
    std::string error;
};

LoadedModule loadModule (const std::wstring& path)
{
    LoadedModule result;
    result.resolvedPath = path;
    {
        ScopedWorkingDirectory workingDirectory (path);
        result.module = VST3::Hosting::Module::create (wideToUtf8 (path), result.error);
    }
    if (result.module != nullptr)
        return result;

    std::error_code filesystemError;
    if (! fs::is_directory (fs::path (path), filesystemError))
        return result;

    std::vector<fs::path> candidates;
    for (fs::recursive_directory_iterator iterator (fs::path (path), filesystemError), end;
         iterator != end && ! filesystemError; iterator.increment (filesystemError))
    {
        if (iterator->is_regular_file (filesystemError) && isVst3Path (iterator->path())
            && ! isResidue (iterator->path()))
            candidates.push_back (iterator->path());
    }
    std::stable_sort (candidates.begin(), candidates.end(), [] (const fs::path& a, const fs::path& b)
    {
        auto rank = [] (const fs::path& value)
        {
            const auto text = lowerCase (value.wstring());
            if (text.find (L"x86_64-win") != std::wstring::npos) return 0;
            if (text.find (L"win64") != std::wstring::npos) return 1;
            return 2;
        };
        return rank (a) < rank (b);
    });

    for (const auto& candidate : candidates)
    {
        std::string error;
        VST3::Hosting::Module::Ptr module;
        {
            ScopedWorkingDirectory workingDirectory (candidate.wstring());
            module = VST3::Hosting::Module::create (wideToUtf8 (candidate.wstring()), error);
        }
        if (module != nullptr)
        {
            result.module = std::move (module);
            result.resolvedPath = candidate.wstring();
            result.error.clear();
            return result;
        }
        if (! error.empty())
            result.error = error;
    }
    return result;
}

void appendUint32 (std::vector<std::uint8_t>& bytes, std::uint32_t value)
{
    const auto offset = bytes.size();
    bytes.resize (offset + sizeof (value));
    std::memcpy (bytes.data() + offset, &value, sizeof (value));
}

bool readUint32 (const std::vector<std::uint8_t>& bytes, std::size_t& offset, std::uint32_t& value)
{
    if (offset > bytes.size() || bytes.size() - offset < sizeof (value))
        return false;
    std::memcpy (&value, bytes.data() + offset, sizeof (value));
    offset += sizeof (value);
    return true;
}

class ParameterQueue final : public Steinberg::Vst::IParamValueQueue
{
public:
    void set (Steinberg::Vst::ParamID parameterId, Steinberg::Vst::ParamValue parameterValue)
    {
        id = parameterId;
        value = parameterValue;
    }

    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** obj) override
    {
        if (obj == nullptr) return Steinberg::kInvalidArgument;
        const auto requested = Steinberg::FUID::fromTUID (iid);
        if (requested == Steinberg::FUnknown::iid || requested == Steinberg::Vst::IParamValueQueue::iid)
        {
            *obj = static_cast<Steinberg::Vst::IParamValueQueue*> (this);
            return kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    Steinberg::Vst::ParamID PLUGIN_API getParameterId() override { return id; }
    Steinberg::int32 PLUGIN_API getPointCount() override { return 1; }
    Steinberg::tresult PLUGIN_API getPoint (Steinberg::int32 index, Steinberg::int32& sampleOffset,
                                             Steinberg::Vst::ParamValue& pointValue) override
    {
        if (index != 0) return kResultFalse;
        sampleOffset = 0;
        pointValue = value;
        return kResultOk;
    }
    Steinberg::tresult PLUGIN_API addPoint (Steinberg::int32 sampleOffset,
                                             Steinberg::Vst::ParamValue pointValue,
                                             Steinberg::int32& index) override
    {
        if (sampleOffset != 0) return kResultFalse;
        value = pointValue;
        index = 0;
        return kResultOk;
    }

private:
    Steinberg::Vst::ParamID id = 0;
    Steinberg::Vst::ParamValue value = 0.0;
};

class ParameterChanges final : public Steinberg::Vst::IParameterChanges
{
public:
    void clear() { count = 0; }

    void addValue (Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
    {
        for (int index = 0; index < count; ++index)
            if (queues[static_cast<std::size_t> (index)].getParameterId() == id)
            {
                queues[static_cast<std::size_t> (index)].set (id, value);
                return;
            }
        if (count < static_cast<int> (queues.size()))
            queues[static_cast<std::size_t> (count++)].set (id, value);
    }

    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** obj) override
    {
        if (obj == nullptr) return Steinberg::kInvalidArgument;
        const auto requested = Steinberg::FUID::fromTUID (iid);
        if (requested == Steinberg::FUnknown::iid || requested == Steinberg::Vst::IParameterChanges::iid)
        {
            *obj = static_cast<Steinberg::Vst::IParameterChanges*> (this);
            return kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    Steinberg::int32 PLUGIN_API getParameterCount() override { return count; }
    Steinberg::Vst::IParamValueQueue* PLUGIN_API getParameterData (Steinberg::int32 index) override
    {
        return index >= 0 && index < count ? &queues[static_cast<std::size_t> (index)] : nullptr;
    }
    Steinberg::Vst::IParamValueQueue* PLUGIN_API addParameterData (const Steinberg::Vst::ParamID& id,
                                                                    Steinberg::int32& index) override
    {
        if (count >= static_cast<int> (queues.size())) return nullptr;
        index = count;
        auto& queue = queues[static_cast<std::size_t> (count++)];
        queue.set (id, 0.0);
        return &queue;
    }

private:
    std::array<ParameterQueue, 128> queues {};
    int count = 0;
};

class ComponentHandler final : public Steinberg::Vst::IComponentHandler,
                               public Steinberg::Vst::IComponentHandler2
{
public:
    /** 编辑控制器指针。UI 交互需要同步写回控制器：相当一部分插件在 process
        中读取控制器侧的参数值，只靠 inputParameterChanges 它们不会生效。 */
    Steinberg::Vst::IEditController* controller = nullptr;

    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** obj) override
    {
        if (obj == nullptr) return Steinberg::kInvalidArgument;
        const auto requested = Steinberg::FUID::fromTUID (iid);
        if (requested == Steinberg::FUnknown::iid || requested == Steinberg::Vst::IComponentHandler::iid)
        {
            *obj = static_cast<Steinberg::Vst::IComponentHandler*> (this);
            return kResultOk;
        }
        if (requested == Steinberg::Vst::IComponentHandler2::iid)
        {
            *obj = static_cast<Steinberg::Vst::IComponentHandler2*> (this);
            return kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    Steinberg::tresult PLUGIN_API beginEdit (Steinberg::Vst::ParamID) override { return kResultOk; }
    Steinberg::tresult PLUGIN_API endEdit (Steinberg::Vst::ParamID) override { return kResultOk; }
    Steinberg::tresult PLUGIN_API restartComponent (Steinberg::int32) override { return kResultOk; }

    // IComponentHandler2：部分插件（iZotope 等）在初始化/处理时会查询该接口。
    Steinberg::tresult PLUGIN_API setDirty (Steinberg::TBool) override { return kResultOk; }
    Steinberg::tresult PLUGIN_API requestOpenEditor (Steinberg::FIDString) override { return kResultOk; }
    Steinberg::tresult PLUGIN_API startGroupEdit () override { return kResultOk; }
    Steinberg::tresult PLUGIN_API finishGroupEdit () override { return kResultOk; }

    Steinberg::tresult PLUGIN_API performEdit (Steinberg::Vst::ParamID id,
                                                Steinberg::Vst::ParamValue value) override
    {
        // 与常规宿主一致：把 UI 交互写回编辑控制器。
        // 部分插件（老式 VST3、WaveShell 等）在 process 里直接读控制器侧的参数值，
        // 只通过 inputParameterChanges 传递会表现为"调参数没有反应"。
        // syncingController 防止个别插件在 setParamNormalized 内回调 performEdit 造成递归。
        if (controller != nullptr && ! syncingController.exchange (true))
        {
            controller->setParamNormalized (id, value);
            syncingController.store (false);
        }

        std::lock_guard<std::mutex> lock (mutex);
        for (int index = 0; index < count; ++index)
            if (pending[static_cast<std::size_t> (index)].id == id)
            {
                pending[static_cast<std::size_t> (index)].value = value;
                return kResultOk;
            }
        if (count >= static_cast<int> (pending.size()))
            return kResultFalse;
        pending[static_cast<std::size_t> (count++)] = { id, value };
        return kResultOk;
    }

    void drainInto (ParameterChanges& changes)
    {
        std::lock_guard<std::mutex> lock (mutex);
        for (int index = 0; index < count; ++index)
            changes.addValue (pending[static_cast<std::size_t> (index)].id,
                              pending[static_cast<std::size_t> (index)].value);
        count = 0;
    }

private:
    struct PendingValue
    {
        Steinberg::Vst::ParamID id = 0;
        Steinberg::Vst::ParamValue value = 0.0;
    };
    std::mutex mutex;
    std::atomic<bool> syncingController { false };
    std::array<PendingValue, 128> pending {};
    int count = 0;
};
} // namespace

std::wstring PluginDescription::identifier() const
{
    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    std::wstring cidText;
    cidText.reserve (32);
    for (const auto byte : classId)
    {
        cidText.push_back (digits[(byte >> 4) & 0x0F]);
        cidText.push_back (digits[byte & 0x0F]);
    }
    return filePath + L"|" + cidText;
}

std::vector<std::wstring> getDefaultScanDirectories()
{
    std::vector<std::wstring> result;
    auto addDirectory = [&result] (const std::wstring& directory)
    {
        if (directory.empty())
            return;
        std::error_code error;
        if (! fs::is_directory (fs::path (directory), error))
            return;
        const auto key = lowerCase (directory);
        for (const auto& existing : result)
            if (lowerCase (existing) == key)
                return;
        result.push_back (directory);
    };

    wchar_t executable[MAX_PATH] {};
    const auto length = GetModuleFileNameW (nullptr, executable, MAX_PATH);
    if (length > 0 && length < MAX_PATH)
        addDirectory (fs::path (std::wstring (executable, length)).parent_path().wstring() + L"\\Plugins");

    wchar_t commonFiles[MAX_PATH] {};
    if (SUCCEEDED (SHGetFolderPathW (nullptr, CSIDL_PROGRAM_FILES_COMMON, nullptr,
                                     SHGFP_TYPE_CURRENT, commonFiles)))
        addDirectory (std::wstring (commonFiles) + L"\\VST3");
    return result;
}

std::vector<PluginDescription> scanPlugins (const std::vector<std::wstring>& directories,
                                            const std::atomic<bool>* cancelled)
{
    std::vector<fs::path> files;
    for (const auto& directory : directories)
    {
        if (cancelled != nullptr && cancelled->load())
            break;
        std::error_code error;
        const fs::path input (directory);
        // 允许直接传入单个 .vst3 文件：沙箱宿主只解析目标插件，
        // 避免为了加载一个插件去扫描并加载整个父目录下的所有插件。
        if (fs::is_regular_file (input, error))
        {
            if (isVst3Path (input) && ! isResidue (input))
                files.push_back (input);
            continue;
        }
        if (! fs::is_directory (input, error))
            continue;
        for (fs::recursive_directory_iterator iterator (input, error), end;
             iterator != end && ! error; iterator.increment (error))
        {
            if (cancelled != nullptr && cancelled->load())
                break;
            const auto path = iterator->path();
            if (! isVst3Path (path) || isResidue (path))
                continue;
            if (iterator->is_directory (error))
            {
                files.push_back (path);
                iterator.disable_recursion_pending();
            }
            else if (iterator->is_regular_file (error))
                files.push_back (path);
        }
    }

    std::vector<PluginDescription> result;
    std::set<std::wstring> identifiers;
    for (const auto& file : files)
    {
        if (cancelled != nullptr && cancelled->load())
            break;
        try
        {
            auto loaded = loadModule (file.wstring());
            if (loaded.module == nullptr)
                continue;
            Steinberg::IPtr<HostContext> host = Steinberg::owned (new HostContext());
            const auto& factory = loaded.module->getFactory();
            factory.setHostContext (host.get());
            const auto classes = factory.classInfos();
            const auto factoryVendor = factory.info().vendor();
            for (const auto& classInfo : classes)
            {
                if (classInfo.category() != "Audio Module Class")
                    continue;
                PluginDescription description;
                description.filePath = loaded.resolvedPath;
                description.name = utf8ToWide (classInfo.name());
                description.vendor = utf8ToWide (classInfo.vendor().empty()
                    ? factoryVendor : classInfo.vendor());
                std::memcpy (description.classId.data(), classInfo.ID().data(), description.classId.size());
                if (identifiers.insert (lowerCase (description.identifier())).second)
                    result.push_back (std::move (description));
            }
        }
        catch (...)
        {
            // 单个损坏模块不中止其余目录的扫描。
        }
    }
    std::sort (result.begin(), result.end(), [] (const PluginDescription& a, const PluginDescription& b)
    {
        if (const auto vendorCompare = lowerCase (a.vendor).compare (lowerCase (b.vendor)); vendorCompare != 0)
            return vendorCompare < 0;
        return lowerCase (a.name) < lowerCase (b.name);
    });
    return result;
}

struct PluginInstance::Impl
{
    PluginDescription desc;
    VST3::Hosting::Module::Ptr module;
    Steinberg::IPtr<HostContext> host;
    Steinberg::IPtr<Steinberg::Vst::IComponent> component;
    Steinberg::IPtr<Steinberg::Vst::IAudioProcessor> processor;
    Steinberg::IPtr<Steinberg::Vst::IEditController> controller;
    Steinberg::IPtr<Steinberg::Vst::IConnectionPoint> componentConnection;
    Steinberg::IPtr<Steinberg::Vst::IConnectionPoint> controllerConnection;
    ComponentHandler handler;
    ParameterChanges parameterChanges;
    // 输出参数队列：规范要求宿主提供有效对象，部分插件会无条件写入（电平表、
    // 只读参数等），传入 nullptr 时它们可能直接返回失败或崩溃。
    ParameterChanges outputParameterChanges;
    std::vector<Steinberg::Vst::AudioBusBuffers> inputBuses;
    std::vector<Steinberg::Vst::AudioBusBuffers> outputBuses;
    int inputChannelCount = 2;    // 主输入总线实际使用的声道数（0/1/2）
    int outputChannelCount = 2;   // 主输出总线实际使用的声道数（1/2）
    int sidechainBusIndex = -1;   // 侧链（辅助）输入总线索引；-1 表示插件不支持
    std::vector<float> monoInput; // 单声道插件的降混输入缓冲
    // 多数插件会读取 processContext（iZotope 等会直接解引用），必须提供有效对象。
    Steinberg::Vst::ProcessContext processContext {};
    Steinberg::int64 projectTimeSamples = 0;
    bool componentInitialized = false;
    bool controllerInitialized = false;
    bool controllerSeparate = false;
    bool connected = false;
    bool active = false;
    bool processing = false;

    Impl (const PluginDescription& description, VST3::Hosting::Module::Ptr loadedModule)
        : desc (description), module (std::move (loadedModule)),
          host (Steinberg::owned (new HostContext()))
    {
    }

    ~Impl()
    {
        if (processor != nullptr && processing)
            processor->setProcessing (false);
        if (component != nullptr && active)
        {
            for (Steinberg::int32 bus = 0; bus < component->getBusCount (Steinberg::Vst::kAudio, Steinberg::Vst::kInput); ++bus)
                component->activateBus (Steinberg::Vst::kAudio, Steinberg::Vst::kInput, bus, false);
            for (Steinberg::int32 bus = 0; bus < component->getBusCount (Steinberg::Vst::kAudio, Steinberg::Vst::kOutput); ++bus)
                component->activateBus (Steinberg::Vst::kAudio, Steinberg::Vst::kOutput, bus, false);
            component->setActive (false);
        }
        if (connected)
        {
            if (controllerConnection != nullptr && componentConnection != nullptr)
                controllerConnection->disconnect (componentConnection.get());
            if (componentConnection != nullptr && controllerConnection != nullptr)
                componentConnection->disconnect (controllerConnection.get());
        }
        if (controller != nullptr)
            controller->setComponentHandler (nullptr);
        if (controller != nullptr && controllerInitialized && controllerSeparate)
            controller->terminate();
        if (component != nullptr && componentInitialized)
            component->terminate();
        controllerConnection = nullptr;
        componentConnection = nullptr;
        controller = nullptr;
        processor = nullptr;
        component = nullptr;
        module.reset();
        host = nullptr;
    }

    bool initialize (double sampleRate, int maximumBlockSize, std::wstring& error)
    {
        ScopedWorkingDirectory workingDirectory (desc.filePath);
        const auto& factory = module->getFactory();
        factory.setHostContext (host.get());
        Steinberg::TUID classId {};
        std::memcpy (classId, desc.classId.data(), desc.classId.size());
        if (desc.name.empty() || desc.vendor.empty())
        {
            for (const auto& classInfo : factory.classInfos())
            {
                if (std::memcmp (classInfo.ID().data(), classId, sizeof (classId)) != 0)
                    continue;
                if (desc.name.empty())
                    desc.name = utf8ToWide (classInfo.name());
                if (desc.vendor.empty())
                    desc.vendor = utf8ToWide (classInfo.vendor());
                break;
            }
            if (desc.vendor.empty())
                desc.vendor = utf8ToWide (factory.info().vendor());
        }
        component = factory.createInstance<Steinberg::Vst::IComponent> (VST3::UID (classId));
        if (component == nullptr)
        {
            error = L"工厂无法创建指定的插件类";
            return false;
        }
        if (component->initialize (host.get()) != kResultOk)
        {
            error = L"插件组件初始化失败";
            return false;
        }
        componentInitialized = true;
        Steinberg::FUnknownPtr<Steinberg::Vst::IAudioProcessor> audioProcessor (component.get());
        if (audioProcessor == nullptr)
        {
            error = L"插件不支持 IAudioProcessor";
            return false;
        }
        processor = audioProcessor.get();

        Steinberg::FUnknownPtr<Steinberg::Vst::IEditController> editController (component.get());
        if (editController != nullptr)
            controller = editController.get();
        else
        {
            Steinberg::TUID controllerClassId {};
            if (component->getControllerClassId (controllerClassId) == kResultOk)
            {
                controller = factory.createInstance<Steinberg::Vst::IEditController> (
                    VST3::UID (controllerClassId));
                controllerSeparate = controller != nullptr;
            }
        }
        if (controller == nullptr)
        {
            error = L"无法创建插件编辑控制器";
            return false;
        }
        if (! editController && controller->initialize (host.get()) != kResultOk)
        {
            error = L"插件控制器初始化失败";
            return false;
        }
        controllerInitialized = true;
        handler.controller = controller.get();

        Steinberg::FUnknownPtr<Steinberg::Vst::IConnectionPoint> componentPoint (component.get());
        Steinberg::FUnknownPtr<Steinberg::Vst::IConnectionPoint> controllerPoint (controller.get());
        if (componentPoint != nullptr && controllerPoint != nullptr
            && componentPoint.get() != controllerPoint.get())
        {
            componentConnection = componentPoint.get();
            controllerConnection = controllerPoint.get();
            componentConnection->connect (controllerConnection.get());
            controllerConnection->connect (componentConnection.get());
            connected = true;
        }
        controller->setComponentHandler (&handler);

        const auto inputCount = component->getBusCount (Steinberg::Vst::kAudio, Steinberg::Vst::kInput);
        const auto outputCount = component->getBusCount (Steinberg::Vst::kAudio, Steinberg::Vst::kOutput);
        if (outputCount < 1)
        {
            error = L"插件没有音频输出总线";
            return false;
        }
        std::vector<Steinberg::Vst::SpeakerArrangement> inputs (static_cast<std::size_t> (inputCount),
                                                                 Steinberg::Vst::SpeakerArr::kEmpty);
        std::vector<Steinberg::Vst::SpeakerArrangement> outputs (static_cast<std::size_t> (outputCount),
                                                                  Steinberg::Vst::SpeakerArr::kEmpty);

        // 侧链：识别第 2 条及之后的辅助输入总线（压缩器 / 门限的 Sidechain 输入）。
        for (Steinberg::int32 bus = 1; bus < inputCount; ++bus)
        {
            Steinberg::Vst::BusInfo info {};
            if (component->getBusInfo (Steinberg::Vst::kAudio, Steinberg::Vst::kInput, bus, info) != kResultOk)
                continue;

            std::wstring busName;

            if (info.name != nullptr)
            {
                for (int i = 0; i < 128 && info.name[i] != 0; ++i)
                    busName.push_back (static_cast<wchar_t> (info.name[i]));
            }

            const auto lower = lowerCase (busName);

            if (info.busType == Steinberg::Vst::kAux
                || lower.find (L"side") != std::wstring::npos
                || lower.find (L"aux") != std::wstring::npos
                || lower.find (L"key") != std::wstring::npos)
            {
                sidechainBusIndex = bus;
                break;
            }
        }

        // 依次尝试 立体声/立体声 → 单声道/立体声 → 立体声/单声道 → 单声道/单声道。
        // setBusArrangements 的返回值不可靠（WaveShell 等外壳会返回 kResultFalse
        // 但仍然应用布局），因此以 getBusArrangement 读回结果 + setActive 是否成功为准，
        // 与 JUCE 自带 VST3 宿主的处理方式一致。
        struct LayoutCandidate { int input; int output; };
        static constexpr LayoutCandidate candidates[] { { 2, 2 }, { 1, 2 }, { 2, 1 }, { 1, 1 } };

        Steinberg::Vst::ProcessSetup setup {};
        setup.processMode = Steinberg::Vst::kRealtime;
        setup.symbolicSampleSize = Steinberg::Vst::kSample32;
        setup.maxSamplesPerBlock = std::max (1, maximumBlockSize);
        setup.sampleRate = sampleRate > 1.0 ? sampleRate : 44100.0;

        if (processor->canProcessSampleSize (Steinberg::Vst::kSample32) != kResultOk)
        {
            error = L"插件不接受 32 位浮点处理";
            return false;
        }

        bool layoutResolved = false;
        Steinberg::Vst::SpeakerArrangement nullArrangement {};
        for (const auto& candidate : candidates)
        {
            if (inputCount > 0)
                inputs[0] = candidate.input == 1 ? Steinberg::Vst::SpeakerArr::kMono
                                                 : Steinberg::Vst::SpeakerArr::kStereo;
            outputs[0] = candidate.output == 1 ? Steinberg::Vst::SpeakerArr::kMono
                                               : Steinberg::Vst::SpeakerArr::kStereo;

            if (sidechainBusIndex > 0)
                inputs[static_cast<std::size_t> (sidechainBusIndex)] = Steinberg::Vst::SpeakerArr::kStereo;

            // 部分插件在收到 nullptr 时会崩溃，空数组时传哑元指针。
            // 与 JUCE 的顺序保持一致：先 setupProcessing，再设置总线布局、激活总线。
            if (processor->setupProcessing (setup) != kResultOk)
                continue;

            processor->setBusArrangements (inputCount > 0 ? inputs.data() : &nullArrangement, inputCount,
                                           outputs.data(), outputCount);

            Steinberg::Vst::SpeakerArrangement actualOutput = Steinberg::Vst::SpeakerArr::kEmpty;
            if (processor->getBusArrangement (Steinberg::Vst::kOutput, 0, actualOutput) == kResultOk
                && actualOutput != Steinberg::Vst::SpeakerArr::kEmpty
                && actualOutput != outputs[0])
                continue;

            if (inputCount > 0)
            {
                Steinberg::Vst::SpeakerArrangement actualInput = Steinberg::Vst::SpeakerArr::kEmpty;
                if (processor->getBusArrangement (Steinberg::Vst::kInput, 0, actualInput) == kResultOk
                    && actualInput != Steinberg::Vst::SpeakerArr::kEmpty
                    && actualInput != inputs[0])
                    continue;
            }

            for (Steinberg::int32 bus = 0; bus < inputCount; ++bus)
                component->activateBus (Steinberg::Vst::kAudio, Steinberg::Vst::kInput, bus,
                                        bus == 0 || bus == sidechainBusIndex);
            for (Steinberg::int32 bus = 0; bus < outputCount; ++bus)
                component->activateBus (Steinberg::Vst::kAudio, Steinberg::Vst::kOutput, bus, bus == 0);

            bool activated = component->setActive (true) == kResultOk;

            // 部分插件不接受侧链总线：激活失败时退回只有主输入总线再试一次。
            if (! activated && sidechainBusIndex > 0)
            {
                component->activateBus (Steinberg::Vst::kAudio, Steinberg::Vst::kInput,
                                        sidechainBusIndex, false);
                inputs[static_cast<std::size_t> (sidechainBusIndex)] = Steinberg::Vst::SpeakerArr::kEmpty;
                sidechainBusIndex = -1;
                activated = component->setActive (true) == kResultOk;
            }

            if (! activated)
            {
                component->setActive (false);
                continue;
            }

            inputChannelCount = inputCount > 0 ? candidate.input : 0;
            outputChannelCount = candidate.output;

            // 以插件最终读回的布局为准，避免请求与实际不一致时传错声道数。
            auto applyActual = [] (Steinberg::Vst::SpeakerArrangement actual, int& channels)
            {
                if (actual == Steinberg::Vst::SpeakerArr::kMono)
                    channels = 1;
                else if (actual == Steinberg::Vst::SpeakerArr::kStereo)
                    channels = 2;
            };

            Steinberg::Vst::SpeakerArrangement finalOutput = Steinberg::Vst::SpeakerArr::kEmpty;
            if (processor->getBusArrangement (Steinberg::Vst::kOutput, 0, finalOutput) == kResultOk)
                applyActual (finalOutput, outputChannelCount);

            if (inputCount > 0)
            {
                Steinberg::Vst::SpeakerArrangement finalInput = Steinberg::Vst::SpeakerArr::kEmpty;
                if (processor->getBusArrangement (Steinberg::Vst::kInput, 0, finalInput) == kResultOk)
                    applyActual (finalInput, inputChannelCount);
            }

            layoutResolved = true;
            break;
        }

        if (! layoutResolved)
        {
            error = L"插件不支持立体声或单声道总线布局（输入 "
                    + std::to_wstring (inputCount) + L" 组 / 输出 "
                    + std::to_wstring (outputCount) + L" 组总线）";
            return false;
        }

        active = true;

        processContext.sampleRate = setup.sampleRate;
        processContext.tempo = 120.0;
        processContext.timeSigNumerator = 4;
        processContext.timeSigDenominator = 4;
        processContext.state = Steinberg::Vst::ProcessContext::kPlaying
                             | Steinberg::Vst::ProcessContext::kTempoValid
                             | Steinberg::Vst::ProcessContext::kTimeSigValid
                             | Steinberg::Vst::ProcessContext::kContTimeValid;
        projectTimeSamples = 0;

        if (inputChannelCount == 1)
            monoInput.assign (static_cast<std::size_t> (std::max (1, maximumBlockSize)), 0.0f);

        inputBuses.resize (static_cast<std::size_t> (inputCount));
        outputBuses.resize (static_cast<std::size_t> (outputCount));
        // 部分插件（iZotope 等）会返回非 OK，但仍然可以正常处理。
        // JUCE 自带 VST3 宿主同样只告警不失败，这里保持一致。
        processor->setProcessing (true);
        processing = true;
        return true;
    }
};

PluginInstance::PluginInstance (std::unique_ptr<Impl> implementation) : impl (std::move (implementation)) {}
PluginInstance::~PluginInstance() = default;

std::unique_ptr<PluginInstance> PluginInstance::create (const PluginDescription& description,
                                                        double sampleRate, int maximumBlockSize,
                                                        std::wstring& error)
{
    error.clear();
    try
    {
        auto loaded = loadModule (description.filePath);
        if (loaded.module == nullptr)
        {
            error = L"加载 VST3 模块失败：" + utf8ToWide (loaded.error);
            return nullptr;
        }
        auto actualDescription = description;
        actualDescription.filePath = loaded.resolvedPath;
        auto implementation = std::make_unique<Impl> (actualDescription, std::move (loaded.module));
        if (! implementation->initialize (sampleRate, maximumBlockSize, error))
            return nullptr;
        return std::unique_ptr<PluginInstance> (new PluginInstance (std::move (implementation)));
    }
    catch (const std::exception& exception)
    {
        error = L"创建插件实例异常：" + utf8ToWide (exception.what());
    }
    catch (...)
    {
        error = L"创建插件实例时发生未知异常";
    }
    return nullptr;
}

std::unique_ptr<PluginInstance> PluginInstance::create (const std::wstring& identifier,
                                                        double sampleRate, int maximumBlockSize,
                                                        std::wstring& error)
{
    PluginDescription description;
    const auto separator = identifier.find_last_of (L'|');
    if (separator == std::wstring::npos || separator == 0
        || identifier.size() - separator != 33)
    {
        error = L"无效的插件标识";
        return nullptr;
    }
    description.filePath = identifier.substr (0, separator);
    const auto cid = identifier.substr (separator + 1);
    auto hexValue = [] (wchar_t value) -> int
    {
        if (value >= L'0' && value <= L'9') return value - L'0';
        if (value >= L'A' && value <= L'F') return value - L'A' + 10;
        if (value >= L'a' && value <= L'f') return value - L'a' + 10;
        return -1;
    };
    for (std::size_t index = 0; index < description.classId.size(); ++index)
    {
        const auto high = hexValue (cid[index * 2]);
        const auto low = hexValue (cid[index * 2 + 1]);
        if (high < 0 || low < 0)
        {
            error = L"无效的插件类 ID";
            return nullptr;
        }
        description.classId[index] = static_cast<std::uint8_t> ((high << 4) | low);
    }
    return create (description, sampleRate, maximumBlockSize, error);
}

const PluginDescription& PluginInstance::description() const { return impl->desc; }

bool PluginInstance::process (const float* const* inputs, float* const* outputs,
                              Steinberg::int32 numSamples)
{
    return process (inputs, nullptr, outputs, numSamples);
}

bool PluginInstance::hasSidechainBus() const
{
    return impl != nullptr && impl->sidechainBusIndex > 0;
}

bool PluginInstance::process (const float* const* inputs, const float* const* sidechainInputs,
                              float* const* outputs, Steinberg::int32 numSamples)
{
    if (impl == nullptr || ! impl->processing || outputs == nullptr || numSamples <= 0)
        return false;
    std::fill (outputs[0], outputs[0] + numSamples, 0.0f);
    std::fill (outputs[1], outputs[1] + numSamples, 0.0f);

    float* inputChannels[2] = { nullptr, nullptr };

    if (inputs != nullptr && impl->inputChannelCount > 0)
    {
        if (impl->inputChannelCount == 1)
        {
            // 单声道插件：把立体声输入降混为单声道（右声道缺失时直接用左声道）。
            if (impl->monoInput.size() >= static_cast<std::size_t> (numSamples))
            {
                for (int index = 0; index < numSamples; ++index)
                    impl->monoInput[static_cast<std::size_t> (index)] =
                        inputs[1] != nullptr ? 0.5f * (inputs[0][index] + inputs[1][index])
                                             : inputs[0][index];
                inputChannels[0] = impl->monoInput.data();
            }
            else
            {
                inputChannels[0] = const_cast<float*> (inputs[0]);
            }
        }
        else
        {
            inputChannels[0] = const_cast<float*> (inputs[0]);
            inputChannels[1] = const_cast<float*> (inputs[1]);
        }
    }

    float* sidechainChannels[2] = { nullptr, nullptr };

    if (impl->sidechainBusIndex > 0 && sidechainInputs != nullptr && sidechainInputs[0] != nullptr)
    {
        sidechainChannels[0] = const_cast<float*> (sidechainInputs[0]);
        sidechainChannels[1] = sidechainInputs[1] != nullptr
                                   ? const_cast<float*> (sidechainInputs[1])
                                   : const_cast<float*> (sidechainInputs[0]);
    }

    for (std::size_t index = 0; index < impl->inputBuses.size(); ++index)
    {
        auto& bus = impl->inputBuses[index];
        bus.silenceFlags = 0;
        bus.channelBuffers32 = nullptr;
        bus.numChannels = 0;

        if (index == 0 && inputs != nullptr)
        {
            bus.numChannels = impl->inputChannelCount;
            bus.channelBuffers32 = inputChannels;
        }
        else if (static_cast<int> (index) == impl->sidechainBusIndex && sidechainChannels[0] != nullptr)
        {
            bus.numChannels = 2;
            bus.channelBuffers32 = sidechainChannels;
        }
    }
    float* outputChannels[2] = { outputs[0], outputs[1] };
    for (std::size_t index = 0; index < impl->outputBuses.size(); ++index)
    {
        auto& bus = impl->outputBuses[index];
        bus.numChannels = index == 0 ? impl->outputChannelCount : 0;
        bus.silenceFlags = 0;
        bus.channelBuffers32 = index == 0 ? outputChannels : nullptr;
    }

    impl->parameterChanges.clear();
    impl->handler.drainInto (impl->parameterChanges);
    impl->outputParameterChanges.clear();
    impl->processContext.projectTimeSamples = impl->projectTimeSamples;
    // continousTimeSamples 的单位是采样而非秒：此前按秒写入会让依赖该字段的
    // 时基类插件（调制、延迟同步、包络等）计算结果错误。
    impl->processContext.continousTimeSamples = impl->projectTimeSamples;

    Steinberg::Vst::ProcessData data {};
    data.processMode = Steinberg::Vst::kRealtime;
    data.symbolicSampleSize = Steinberg::Vst::kSample32;
    data.numSamples = numSamples;
    data.numInputs = static_cast<Steinberg::int32> (impl->inputBuses.size());
    data.numOutputs = static_cast<Steinberg::int32> (impl->outputBuses.size());
    data.inputs = impl->inputBuses.data();
    data.outputs = impl->outputBuses.data();
    data.inputParameterChanges = &impl->parameterChanges;
    data.outputParameterChanges = &impl->outputParameterChanges;
    data.processContext = &impl->processContext;
    impl->processor->process (data);

    // 返回非 kResultOk 不视为致命失败：不少插件在旁通 / 静音 / 无输入时返回
    // kResultFalse，但输出缓冲依然有效（JUCE 等宿主同样不会丢弃这些输出）。
    // 输出缓冲在函数开头已清零，插件确实没有写入时自然得到静音。
    impl->projectTimeSamples += numSamples;

    // 单声道输出插件：复制到右声道，避免沙箱立体声通道只剩左声道有声。
    if (impl->outputChannelCount == 1 && outputs[1] != nullptr)
        std::copy (outputs[0], outputs[0] + numSamples, outputs[1]);

    return true;
}

int PluginInstance::parameterCount() const
{
    return impl == nullptr || impl->controller == nullptr
        ? 0 : static_cast<int> (impl->controller->getParameterCount());
}

int PluginInstance::latencySamples() const
{
    return impl == nullptr || impl->processor == nullptr
        ? 0 : static_cast<int> (impl->processor->getLatencySamples());
}

bool PluginInstance::setParameter (Steinberg::Vst::ParamID parameterId, double normalizedValue)
{
    if (impl == nullptr || impl->controller == nullptr)
        return false;
    const auto value = std::clamp (normalizedValue, 0.0, 1.0);
    impl->controller->setParamNormalized (parameterId, value);
    // 与常规宿主一致：通知处理器，下一次 process 时经 inputParameterChanges 生效。
    impl->handler.performEdit (parameterId, value);
    return true;
}

std::vector<std::uint8_t> PluginInstance::getState()
{
    std::vector<std::uint8_t> result;
    if (impl == nullptr || impl->component == nullptr)
        return result;
    Steinberg::MemoryStream componentState;
    Steinberg::MemoryStream controllerState;
    const bool hasComponentState = impl->component->getState (&componentState) == kResultOk;
    const bool hasControllerState = impl->controller != nullptr
        && impl->controller->getState (&controllerState) == kResultOk;
    constexpr std::uint32_t magic = 0x33545356u;
    constexpr std::uint32_t version = 1;
    appendUint32 (result, magic);
    appendUint32 (result, version);
    appendUint32 (result, hasComponentState ? static_cast<std::uint32_t> (componentState.getSize()) : 0);
    appendUint32 (result, hasControllerState ? static_cast<std::uint32_t> (controllerState.getSize()) : 0);
    if (hasComponentState && componentState.getSize() > 0)
    {
        const auto* data = reinterpret_cast<const std::uint8_t*> (componentState.getData());
        result.insert (result.end(), data, data + componentState.getSize());
    }
    if (hasControllerState && controllerState.getSize() > 0)
    {
        const auto* data = reinterpret_cast<const std::uint8_t*> (controllerState.getData());
        result.insert (result.end(), data, data + controllerState.getSize());
    }
    return result;
}

bool PluginInstance::setState (const std::vector<std::uint8_t>& state)
{
    if (impl == nullptr || impl->component == nullptr)
        return false;
    constexpr std::uint32_t magic = 0x33545356u;
    constexpr std::uint32_t version = 1;
    std::size_t offset = 0;
    std::uint32_t storedMagic = 0, storedVersion = 0, componentSize = 0, controllerSize = 0;
    if (! readUint32 (state, offset, storedMagic) || ! readUint32 (state, offset, storedVersion)
        || ! readUint32 (state, offset, componentSize) || ! readUint32 (state, offset, controllerSize)
        || storedMagic != magic || storedVersion != version || offset > state.size()
        || state.size() - offset != static_cast<std::size_t> (componentSize) + controllerSize)
        return false;

    bool result = true;
    if (componentSize > 0)
    {
        Steinberg::MemoryStream stream (const_cast<std::uint8_t*> (state.data() + offset), componentSize);
        result = impl->component->setState (&stream) == kResultOk;
        Steinberg::MemoryStream controllerStream (const_cast<std::uint8_t*> (state.data() + offset), componentSize);
        if (impl->controller != nullptr)
            impl->controller->setComponentState (&controllerStream);
    }
    offset += componentSize;
    if (controllerSize > 0 && impl->controller != nullptr)
    {
        Steinberg::MemoryStream stream (const_cast<std::uint8_t*> (state.data() + offset), controllerSize);
        impl->controller->setState (&stream);
    }
    return result;
}

Steinberg::IPlugView* PluginInstance::createEditor()
{
    if (impl == nullptr || impl->controller == nullptr)
        return nullptr;
    return impl->controller->createView (Steinberg::Vst::ViewType::kEditor);
}

} // namespace nativevst3
} // namespace minimixer
