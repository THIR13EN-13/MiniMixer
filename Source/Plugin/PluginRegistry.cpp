/*
  ==============================================================================

    PluginRegistry.cpp

  ==============================================================================
*/

#include "PluginRegistry.h"
#include "PluginBlacklist.h"
#include "PluginScanner/VST3Scanner.h"
#include "PluginScanner/VST3PluginDescriptionMapper.h"
#include "../Settings/AppSettings.h"

#if JUCE_WINDOWS
 #if JUCE_MSVC
  #include <windows.h>
  #include <winternl.h>
 #endif
 #include <excpt.h>
 #include <bcrypt.h>
 #pragma comment(lib, "bcrypt.lib")
#endif

namespace minimixer
{

namespace
{

//==============================================================================
/** 扫描空闲超时阈值（秒）。

    当没有文件正在扫描且超过该时间未收到新扫描活动时，认为本次扫描已结束。
    现代 DAW 的插件扫描通常允许单个插件耗时数秒，
    因此阈值需足够宽松，避免把慢速文件误判为扫描结束。
*/
constexpr double pluginScanIdleTimeoutSeconds = 5.0;

//==============================================================================
/** 清理插件元数据字符串中的控制字符，避免 PluginListComponent 渲染时触发
    juce_SimpleShapedText.cpp:310 的断言。

    仅保留常规可打印字符（>= 0x20）并移除 DEL（0x7F）。多字节 Unicode
    字符（如中文）在 juce::String 内部以 codepoint 形式处理，不会被误截断。
*/
static juce::String sanitizePluginString (const juce::String& input)
{
    if (input.isEmpty())
        return {};

    juce::String output;
    output.preallocateBytes (static_cast<size_t> (input.getNumBytesAsUTF8()) + 1);

    for (auto c = input.getCharPointer(); ! c.isEmpty(); ++c)
    {
        const auto codepoint = static_cast<juce::juce_wchar> (*c);

        if (codepoint >= 0x20 && codepoint != 0x7F)
            output += codepoint;
    }

    return output.trim();
}

static void sanitizePluginDescription (juce::PluginDescription& desc)
{
    desc.name            = sanitizePluginString (desc.name);
    desc.descriptiveName = sanitizePluginString (desc.descriptiveName);
    desc.manufacturerName= sanitizePluginString (desc.manufacturerName);
    desc.category        = sanitizePluginString (desc.category);
    desc.version         = sanitizePluginString (desc.version);
}

//==============================================================================
// —— 自主 VST3 扫描器（替换 JUCE 自带 VST3PluginFormat 扫描）——
//
// 背景：JUCE 内建 VST3 扫描/加载在 setHostContext 之前解析类索引，外壳插件
// （WaveShell / IKM 等）在设置宿主上下文后重排/追加工厂类表，导致索引失效而
// “点 A 出 B”。本工程改用自主扫描器：先 setHostContext 再按完整 128 位 CID
// 枚举；JUCE 加载侧也已按相同顺序设置宿主上下文。
//
// 扫描结果 → PluginDescription 的转换（含 JUCE 哈希复刻）位于
// VST3PluginDescriptionMapper.h。

/** 全局共享的扫描器实例；单个模块仅在扫描该文件期间保持加载。 */
static vst3scan::VST3Scanner& getCustomScanner()
{
    static vst3scan::VST3Scanner scanner ([] (const juce::String& line)
    {
        juce::Logger::writeToLog ("[VST3Scan] " + line);
    });
    return scanner;
}

#if JUCE_WINDOWS
namespace
{

//==============================================================================
// SEH 桥：MSVC 禁止 __try 与 C++ 对象位于同一函数（C2712），
// 采用“纯指针桥”模式——__try 内只做一次普通函数调用。
struct CustomScanJob
{
    vst3scan::VST3Scanner*   scanner;
    const juce::File*        file;
    vst3scan::PluginModuleRecord* out;
};

int runCustomScanJob (CustomScanJob* job)
{
    if (job == nullptr || job->scanner == nullptr || job->file == nullptr || job->out == nullptr)
        return 0;

    *job->out = job->scanner->scanModule (*job->file, nullptr);
    return 1;
}

int customScanShim (CustomScanJob* job)
{
    __try
    {
        return runCustomScanJob (job);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

} // namespace

#endif

/** 自主扫描单个 .vst3 文件并转成 PluginDescription。 */
static void scanFileWithCustomScanner (const juce::File& file,
                                       juce::OwnedArray<juce::PluginDescription>& result,
                                       juce::String& errorMessage)
{
    errorMessage.clear();

    vst3scan::PluginModuleRecord rec;

   #if JUCE_WINDOWS
    CustomScanJob job { &getCustomScanner(), &file, &rec };

    try
    {
        if (customScanShim (&job) == 0)
        {
            result.clear();
            errorMessage = TRANS ("插件扫描引发结构化异常");
            return;
        }
    }
    catch (...)
    {
        result.clear();
        errorMessage = TRANS ("插件扫描抛出 C++ 异常");
        return;
    }
   #else
    try
    {
        rec = getCustomScanner().scanModule (file, nullptr);
    }
    catch (...)
    {
        result.clear();
        errorMessage = TRANS ("插件扫描抛出 C++ 异常");
        return;
    }
   #endif

    if (! rec.loaded)
    {
        result.clear();
        errorMessage = rec.loadError.isNotEmpty() ? rec.loadError
                                                  : TRANS ("加载模块失败");
        return;
    }

    vst3scan::addDescriptionsFromModule (rec, result);

    if (result.isEmpty())
        errorMessage = TRANS ("未找到插件描述");
}

//==============================================================================
#if JUCE_WINDOWS
/** 使用 Windows BCrypt API 计算文件 SHA-256 哈希。

    参考：Microsoft Learn - CNG Cryptographic Primitive Functions
    https://learn.microsoft.com/windows/win32/seccng/cng-cryptographic-primitive-functions
*/
static juce::String computeFileHashSha256WithBCrypt (const juce::File& file)
{
    juce::FileInputStream stream (file);

    if (! stream.openedOk())
        return {};

    BCRYPT_ALG_HANDLE algHandle = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider (&algHandle, BCRYPT_SHA256_ALGORITHM, nullptr, 0);

    if (! NT_SUCCESS (status) || algHandle == nullptr)
        return {};

    DWORD hashObjectSize = 0;
    DWORD hashSize       = 0;
    DWORD resultSize     = 0;

    BCryptGetProperty (algHandle, BCRYPT_OBJECT_LENGTH,
                       reinterpret_cast<PUCHAR> (&hashObjectSize),
                       sizeof (hashObjectSize), &resultSize, 0);
    BCryptGetProperty (algHandle, BCRYPT_HASH_LENGTH,
                       reinterpret_cast<PUCHAR> (&hashSize),
                       sizeof (hashSize), &resultSize, 0);

    if (hashObjectSize == 0 || hashSize == 0)
    {
        BCryptCloseAlgorithmProvider (algHandle, 0);
        return {};
    }

    std::vector<UCHAR> hashObject (hashObjectSize);
    std::vector<UCHAR> hash (hashSize);

    BCRYPT_HASH_HANDLE hashHandle = nullptr;
    status = BCryptCreateHash (algHandle, &hashHandle,
                               hashObject.data(), static_cast<ULONG> (hashObject.size()),
                               nullptr, 0, 0);

    if (! NT_SUCCESS (status) || hashHandle == nullptr)
    {
        BCryptCloseAlgorithmProvider (algHandle, 0);
        return {};
    }

    juce::MemoryBlock buffer (64 * 1024);

    while (! stream.isExhausted())
    {
        const auto bytesRead = stream.read (buffer.getData(), buffer.getSize());

        if (bytesRead <= 0)
            break;

        BCryptHashData (hashHandle, reinterpret_cast<PUCHAR> (buffer.getData()),
                        static_cast<ULONG> (bytesRead), 0);
    }

    status = BCryptFinishHash (hashHandle, hash.data(), static_cast<ULONG> (hash.size()), 0);

    BCryptDestroyHash (hashHandle);
    BCryptCloseAlgorithmProvider (algHandle, 0);

    if (! NT_SUCCESS (status))
        return {};

    // 转换为小写十六进制字符串
    juce::String hex;
    hex.preallocateBytes (hash.size() * 2 + 1);

    for (auto b : hash)
        hex += juce::String::toHexString (static_cast<int> (b)).paddedLeft ('0', 2);

    return hex.toLowerCase();
}
#endif

} // anonymous namespace

//==============================================================================
class PluginRegistry::ScanMetadataStore
{
public:
    struct Entry
    {
        juce::String filePath;
        juce::int64  lastModifiedTimeMs = 0;
        juce::int64  fileSize = 0;
        juce::String fileHash;
        bool         lastScanSuccess = false;
        juce::String lastError;
        juce::Time   lastScanTime;
        juce::StringArray pluginIdentifiers;
    };

    void loadFromXml (const juce::XmlElement& xml)
    {
        entries.clear();

        for (auto* child = xml.getFirstChildElement(); child != nullptr; child = child->getNextElement())
        {
            if (child->getTagName() != "Entry")
                continue;

            Entry entry;
            entry.filePath            = child->getStringAttribute ("filePath");
            entry.lastModifiedTimeMs  = child->getStringAttribute ("lastModifiedTimeMs").getLargeIntValue();
            entry.fileSize            = child->getStringAttribute ("fileSize").getLargeIntValue();
            entry.fileHash            = child->getStringAttribute ("fileHash");
            entry.lastScanSuccess     = child->getBoolAttribute ("lastScanSuccess", false);
            entry.lastError           = child->getStringAttribute ("lastError");
            entry.lastScanTime        = juce::Time (child->getStringAttribute ("lastScanTimeMs").getLargeIntValue());

            auto* idsXml = child->getChildByName ("Identifiers");

            if (idsXml != nullptr)
            {
                for (auto* idXml = idsXml->getFirstChildElement(); idXml != nullptr; idXml = idXml->getNextElement())
                {
                    if (idXml->getTagName() == "Id")
                        entry.pluginIdentifiers.add (idXml->getAllSubText().trim());
                }
            }

            if (entry.filePath.isNotEmpty())
                entries.add (std::move (entry));
        }
    }

    std::unique_ptr<juce::XmlElement> toXml() const
    {
        auto root = std::make_unique<juce::XmlElement> ("ScanMetadata");

        for (const auto& entry : entries)
        {
            auto* child = root->createNewChildElement ("Entry");
            child->setAttribute ("filePath", entry.filePath);
            child->setAttribute ("lastModifiedTimeMs", juce::String (entry.lastModifiedTimeMs));
            child->setAttribute ("fileSize", juce::String (entry.fileSize));
            child->setAttribute ("fileHash", entry.fileHash);
            child->setAttribute ("lastScanSuccess", entry.lastScanSuccess);
            child->setAttribute ("lastError", entry.lastError);
            child->setAttribute ("lastScanTimeMs", juce::String (entry.lastScanTime.toMilliseconds()));

            auto* idsXml = child->createNewChildElement ("Identifiers");

            for (const auto& id : entry.pluginIdentifiers)
            {
                auto* idXml = idsXml->createNewChildElement ("Id");
                idXml->addTextElement (id);
            }
        }

        return root;
    }

    Entry* findEntry (const juce::String& filePath)
    {
        for (auto& entry : entries)
            if (entry.filePath == filePath)
                return &entry;

        return nullptr;
    }

    const Entry* findEntry (const juce::String& filePath) const
    {
        return const_cast<ScanMetadataStore*> (this)->findEntry (filePath);
    }

    void updateEntry (const Entry& entry)
    {
        if (auto* existing = findEntry (entry.filePath))
        {
            *existing = entry;
        }
        else
        {
            entries.add (entry);
        }
    }

private:
    juce::Array<Entry> entries;
};

//==============================================================================
class PluginRegistry::ArchFilterScanner final : public juce::KnownPluginList::CustomScanner
{
public:
    explicit ArchFilterScanner (PluginRegistry& owner)
        : registry (owner)
    {
    }

    bool findPluginTypesFor (juce::AudioPluginFormat& format,
                             juce::OwnedArray<juce::PluginDescription>& result,
                             const juce::String& fileOrIdentifier) override
    {
        // 扫描已完全交给自主扫描器，不再依赖 JUCE 的格式实现。
        juce::ignoreUnused (format);
        // 维护当前正在扫描的文件计数。即使在同步消息线程扫描模式下，JUCE 的进度
        // 对话框仍可能在单个文件扫描期间泵送消息循环；该计数器可防止在此时把
        // 扫描误判为空闲并提前结束报告。
        struct ActiveScanGuard
        {
            explicit ActiveScanGuard (int& counter) : c (counter) { ++c; }
            ~ActiveScanGuard() { --c; }
            int& c;
        };

        // 记录当前正在扫描的文件路径，供 UI 状态标签显示。
        struct CurrentFileGuard
        {
            CurrentFileGuard (juce::String& target, const juce::String& value)
                : target (target) { target = value; }
            ~CurrentFileGuard() { target.clear(); }
            juce::String& target;
        };

        const ActiveScanGuard guard (registry.activeScanCount);
        const CurrentFileGuard fileGuard (registry.currentScanningFile, fileOrIdentifier);
        const auto file = juce::File (fileOrIdentifier);
        const auto now  = juce::Time::getCurrentTime();

        // OS/解压残留文件（__MACOSX / ._* / .DS_Store / .Trashes 等）直接跳过：
        // 返回 false 令其进入 JUCE 黑名单——PluginDirectoryScanner 只把
        // “未黑名单且零类型”的文件列为 failed，进黑名单后既不会重复扫描，
        // 也不会出现在 “failed to load” 列表里（枚举路径已提前过滤，这里是兜底）。
        if (vst3scan::VST3Scanner::isOsResidueFile (file))
        {
            juce::Logger::writeToLog ("Skipping OS residue file: " + fileOrIdentifier);
            registry.lastScanActivityTime = now;
            return false;
        }

        // PluginListComponent 触发的扫描没有显式的开始回调；当第一个文件进入扫描
        // 且当前没有进行中的报告时，自动开启一次新的扫描会话。
        if (! registry.scanInProgress)
            registry.beginScanReport();

        ++registry.lastReport.totalFiles;

        // bundle 目录（*.vst3 目录）→ 解析到实际 DLL 文件再扫描（普通文件原样返回）。
        // 无法解析（如只含 macOS 二进制的跨平台直达包）则记为失败，原因清晰可见。
        const auto libFile = vst3scan::VST3Scanner::resolveLibraryFile (file);

        if (! libFile.existsAsFile())
        {
            juce::Logger::writeToLog ("No loadable .vst3 library inside: " + fileOrIdentifier);
            updateResult (file, result, TRANS ("在包中未找到可加载的 .vst3 库"));
            registry.lastScanActivityTime = now;
            return true;
        }

        // 黑名单跳过：同步扫描路径没有“重试失败插件”入口，黑名单一律跳过。
        if (PluginBlacklist::getInstance().isBlacklisted (libFile.getFullPathName()))
        {
            juce::Logger::writeToLog ("Skipping blacklisted plugin file: " + fileOrIdentifier);
            registry.recordScanBlacklisted (libFile);
            registry.lastScanActivityTime = now;
            return true;
        }

        // 增量扫描：文件未变化且上次扫描成功时直接复用已知描述。
        if (registry.shouldSkipFile (libFile))
        {
            juce::Logger::writeToLog ("Skipping unchanged plugin file: " + fileOrIdentifier);

            for (const auto& desc : registry.knownList.getTypes())
            {
                if (desc.fileOrIdentifier == libFile.getFullPathName())
                    result.add (std::make_unique<juce::PluginDescription> (desc));
            }

            registry.recordScanSuccess (libFile, result, true);
            registry.lastScanActivityTime = now;
            return true;
        }

        // —— 自主 VST3 扫描器（替换 JUCE 自带 VST3PluginFormat 扫描）——
        // 关键差异：先 setHostContext 再枚举，按完整 128 位 CID 记录；
        // 避免外壳插件（WaveShell / IKM 等）类表索引位移导致的“点 A 出 B”。
        juce::String customScanError;
        scanFileWithCustomScanner (libFile, result, customScanError);

        for (auto* desc : result)
        {
            if (desc != nullptr)
                sanitizePluginDescription (*desc);
        }

        updateResult (libFile, result, customScanError);
        registry.lastScanActivityTime = now;
        return true;
    }

private:
    void updateResult (const juce::File& file,
                       const juce::OwnedArray<juce::PluginDescription>& result,
                       const juce::String& errorMessage)
    {
        const bool success = ! result.isEmpty();
        registry.updateScanMetadataForFile (file, success, result, errorMessage);

        if (success)
            registry.recordScanSuccess (file, result, false);
        else
            registry.recordScanFailure (file, errorMessage.isEmpty() ? TRANS ("未找到插件描述")
                                                                     : errorMessage);
    }

    PluginRegistry& registry;
};

//==============================================================================
// —— 异步扫描：后台线程逐文件扫描 ——
//
// 线程安全模型：
//   - 后台线程（ScanWorkerThread）只做三件事：目录枚举、逐文件调用自主扫描器、
//     把每个文件的结果压入 pendingResults 队列。
//     它不直接触碰 KnownPluginList / 扫描报告。
//   - 消息线程定期调用 pumpScanResults()，从队列取出结果，在消息线程上更新
//     KnownPluginList、增量元数据与扫描报告，从而避免与被扫描插件执行相关的
//     JUCE 消息线程断言，也避免整个软件在扫描期间卡死。
//   - 进度（total / completed / detail）由 worker 写、UI 定时读取，用 progressLock 保护。

//==============================================================================
struct PluginRegistry::ScanFileResult
{
    enum class Type
    {
        Success,       // 扫描成功，descriptions 有效
        Skipped,       // 增量未变化，消息线程从已知列表复用描述
        Failed,        // 扫描失败，errorMessage 有效
        Blacklisted    // 因黑名单跳过（仅 incremental 模式产生）
    };

    Type type = Type::Failed;
    juce::String                             filePath;
    juce::String                             errorMessage;
    juce::OwnedArray<juce::PluginDescription> descriptions;

    /** 扫描前该文件是否在黑名单中（成功后据此移除记录）。 */
    bool wasBlacklisted = false;

    /** 是否来自 retryFailed 模式（失败后需将计数重置为 1）。 */
    bool retryMode = false;
};

//==============================================================================
class PluginRegistry::ScanWorkerThread final : public juce::Thread
{
public:
    ScanWorkerThread (PluginRegistry& owner,
                      const juce::FileSearchPath& paths,
                      bool recursive,
                      PluginRegistry::ScanMode scanMode)
        : juce::Thread ("PluginScanThread"),
          registry (owner),
          extraPaths (paths),
          recursiveMode (recursive),
          mode (scanMode) {}

    std::atomic<bool> cancelled { false };

    void run() override
    {
        // —— 枚举所有待扫描 .vst3（文件系统遍历，可能较慢，放在后台线程）——
        // extraPaths 已包含“内置默认目录 + 用户自定义目录”（在消息线程解析）。 
        juce::StringArray files;

        for (int i = 0; i < extraPaths.getNumPaths(); ++i)
        {
            const juce::File dir (extraPaths[i]);

            if (! dir.isDirectory())
                continue;

            for (const auto& f : vst3scan::VST3Scanner::findVST3Files (dir, recursiveMode))
            {
                const auto lib = vst3scan::VST3Scanner::resolveLibraryFile (f);

                if (! lib.existsAsFile())
                    continue;

                const auto libPath = lib.getFullPathName();

                // retryFailed：只保留黑名单中记录过的文件（含永久跳过与冷静期
                // 已过的条目），已成功/已存在的插件不进入本次扫描。
                if (mode == PluginRegistry::ScanMode::retryFailed
                    && ! PluginBlacklist::getInstance().contains (libPath))
                    continue;

                files.addIfNotAlreadyThere (libPath);
            }
        }

        {
            juce::ScopedLock lock (registry.progressLock);
            registry.progressTotal = files.size();
            registry.progressCompleted = 0;
        }

        for (const auto& file : files)
        {
            if (threadShouldExit() || cancelled.load (std::memory_order_relaxed))
                break;

            scanSingleFile (file);
        }

        registry.scanThreadComplete = true;
        juce::Logger::writeToLog ("Plugin scan worker finished");
    }

private:
    void scanSingleFile (const juce::String& file)
    {
        registry.setScanProgressDetail (juce::File (file).getFileName());

        auto result = std::make_unique<PluginRegistry::ScanFileResult>();
        result->filePath = file;

        auto done = [&]
        {
            registry.pushScanResult (std::move (result));
        };

        const juce::File lib (file);

        // OS / 解压残留（__MACOSX / ._* 等）：直接忽略，不计入报告。
        if (vst3scan::VST3Scanner::isOsResidueFile (lib))
        {
            registry.onScanFileProgressed();
            return;
        }

        // bundle 目录无法解析出可加载 DLL。
        if (! lib.existsAsFile())
        {
            result->type = PluginRegistry::ScanFileResult::Type::Failed;
            result->errorMessage = TRANS ("在包中未找到可加载的 .vst3 库");
            done();
            return;
        }

        const auto& blacklist = PluginBlacklist::getInstance();
        const auto  libPath   = lib.getFullPathName();

        const bool hasBlacklistEntry = blacklist.contains (libPath);
        const bool skippedByBlacklist = blacklist.isBlacklisted (libPath);
        result->wasBlacklisted = hasBlacklistEntry;
        result->retryMode      = (mode == PluginRegistry::ScanMode::retryFailed);

        // 增量扫描：黑名单（永久跳过或冷静期内）一律跳过；
        // retryFailed 的文件已在枚举阶段筛出。
        if (mode == PluginRegistry::ScanMode::incremental && skippedByBlacklist)
        {
            result->type = PluginRegistry::ScanFileResult::Type::Blacklisted;
            done();
            return;
        }

        // fullRescan 与 retryFailed 都不使用增量缓存，真正重新加载。
        const bool forceScan = (mode != PluginRegistry::ScanMode::incremental)
                               || skippedByBlacklist;

        if (! forceScan)
        {
            std::lock_guard<std::mutex> metaLock (registry.metadataMutex);

            if (registry.shouldSkipFile (lib))
            {
                result->type = PluginRegistry::ScanFileResult::Type::Skipped;
                done();
                return;
            }
        }

        // 自主扫描器先设置宿主上下文，再按完整 CID 枚举，避免外壳插件类表错位。
        juce::String error;
        scanFileWithCustomScanner (lib, result->descriptions, error);
        const bool ok = ! result->descriptions.isEmpty();

        if (ok)
        {
            result->type = PluginRegistry::ScanFileResult::Type::Success;
        }
        else
        {
            result->type = PluginRegistry::ScanFileResult::Type::Failed;
            result->errorMessage = error.isNotEmpty() ? error
                                                       : TRANS ("未找到插件描述");
        }

        done();
    }

    PluginRegistry&      registry;
    juce::FileSearchPath extraPaths;
    bool                 recursiveMode;
    PluginRegistry::ScanMode mode;
};

//==============================================================================
PluginRegistry& PluginRegistry::getInstance()
{
    static PluginRegistry instance;
    return instance;
}

//==============================================================================
PluginRegistry::PluginRegistry()
{
    metadataStore = std::make_unique<ScanMetadataStore>();
    loadScanMetadata();

    juce::addDefaultFormatsToManager (formatManager);
    knownList.setCustomScanner (std::make_unique<ArchFilterScanner> (*this));
    loadList();
   #if ! MINIMIXER_STANDALONE_PLUGIN
    registerBundledPlugins();
   #endif
    loadCustomScanPaths();
}

//==============================================================================
void PluginRegistry::registerBundledPlugins()
{
    juce::AudioPluginFormat* vst3 = nullptr;

    for (int i = 0; i < formatManager.getNumFormats(); ++i)
        if (auto* candidate = formatManager.getFormat (i);
            candidate != nullptr && candidate->getName() == "VST3")
            vst3 = candidate;

    if (vst3 == nullptr)
        return;

    const auto pluginDirectory = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                                     .getParentDirectory().getChildFile ("Plugins");
    const auto pluginFiles = vst3scan::VST3Scanner::findVST3Files (pluginDirectory, false);

    bool changed = false;

    for (const auto& pluginFile : pluginFiles)
    {
        juce::OwnedArray<juce::PluginDescription> descriptions;
        vst3->findAllTypesForFile (descriptions, pluginFile.getFullPathName());

        if (descriptions.isEmpty())
        {
            juce::Logger::writeToLog ("No VST3 description in local plugin: "
                                      + pluginFile.getFullPathName());
            continue;
        }

        if (pluginFile.getFileName().equalsIgnoreCase ("Tone Generator.vst3"))
            bundledToneGenerator = *descriptions.getFirst();
        else if (pluginFile.getFileName().equalsIgnoreCase ("LimiterCompressor.vst3"))
            bundledLimiter = *descriptions.getFirst();

        // 同一模块可能更换 CID；先按实际库路径清除旧缓存，避免残留同名但不可加载的条目。
        const auto existingTypes = knownList.getTypes();
        const auto modulePath = descriptions.getFirst()->fileOrIdentifier;
        for (const auto& existing : existingTypes)
            if (existing.fileOrIdentifier == modulePath)
                knownList.removeType (existing);

        for (int i = 0; i < descriptions.size(); ++i)
        {
            const auto& description = *descriptions[i];

            if (auto existing = knownList.getTypeForIdentifierString (description.createIdentifierString()))
                knownList.removeType (*existing);

            knownList.addType (description);
        }

        changed = true;
    }

    if (changed)
        knownList.sendChangeMessage();
}

//==============================================================================
// 定义在 .cpp 中，以便在 ScanWorkerThread 完整定义之后实例化其析构。
PluginRegistry::~PluginRegistry()
{
    if (scanWorker != nullptr)
    {
        scanWorker->signalThreadShouldExit();
        scanWorker->stopThread (2000);
    }
}

//==============================================================================
void PluginRegistry::setScanProgressDetail (const juce::String& detail)
{
    juce::ScopedLock lock (progressLock);
    progressDetail = detail;
    currentScanningFile = juce::File (detail).getFullPathName();
}

//==============================================================================
void PluginRegistry::pushScanResult (std::unique_ptr<ScanFileResult> result)
{
    {
        std::lock_guard<std::mutex> lock (resultQueueMutex);
        pendingResults.emplace_back (std::move (result));
    }

    {
        juce::ScopedLock plock (progressLock);
        ++progressCompleted;
    }
}

//==============================================================================
void PluginRegistry::onScanFileProgressed()
{
    juce::ScopedLock plock (progressLock);
    ++progressCompleted;
}

//==============================================================================
void PluginRegistry::startAsyncScan (bool recursive, ScanMode mode)
{
    if (scanWorker != nullptr && scanWorker->isThreadRunning())
    {
        juce::Logger::writeToLog ("Async scan already running; ignoring start request.");
        return;
    }

    // 消息线程：开启报告，预记录当前已知标识符以区分新增/更新。
    beginScanReport();

    scanThreadComplete = false;

    {
        juce::ScopedLock plock (progressLock);
        progressTotal = 0;
        progressCompleted = 0;
        progressDetail = TRANS ("正在枚举插件目录");
        currentScanningFile.clear();
    }

    // 在消息线程解析本次要扫描的目录集合（默认目录 + 自定义目录），避免后台线程
    // 与消息线程在读取 customScanPaths 上产生数据竞争。
    const juce::FileSearchPath pathsToScan = getScanSearchPaths();

    scanWorker = std::make_unique<ScanWorkerThread> (*this, pathsToScan, recursive, mode);
    scanWorker->startThread();
    juce::Logger::writeToLog ("Async plugin scan started");
}

//==============================================================================
void PluginRegistry::cancelAsyncScan()
{
    if (scanWorker == nullptr)
        return;

    scanWorker->cancelled.store (true, std::memory_order_relaxed);
    scanWorker->signalThreadShouldExit();
}

//==============================================================================
bool PluginRegistry::isScanThreadRunning() const noexcept
{
    return scanWorker != nullptr && scanWorker->isThreadRunning();
}

//==============================================================================
void PluginRegistry::pumpScanResults()
{
    std::deque<std::unique_ptr<ScanFileResult>> batch;

    {
        std::lock_guard<std::mutex> lock (resultQueueMutex);

        if (pendingResults.empty() && ! scanThreadComplete)
            return; // 仍在扫描且暂无新结果

        batch.swap (pendingResults);
    }

    for (auto& r : batch)
        applyScannedFile (*r);

    // 全部结果已应用且后台线程已结束 → 结束扫描报告。
    if (scanThreadComplete && scanInProgress)
    {
        finishScanReport();

        {
            juce::ScopedLock plock (progressLock);
            progressDetail = TRANS ("就绪");
        }
    }
}

//==============================================================================
void PluginRegistry::applyScannedFile (const ScanFileResult& result)
{
    ++lastReport.totalFiles;

    const juce::File file (result.filePath);

    switch (result.type)
    {
        case ScanFileResult::Type::Skipped:
        {
            // 复用已知列表中的描述，记录为“未变化而跳过”。
            juce::OwnedArray<juce::PluginDescription> existing;

            for (auto& d : knownList.getTypes())
                if (d.fileOrIdentifier == result.filePath)
                    existing.add (std::make_unique<juce::PluginDescription> (d));

            {
                std::lock_guard<std::mutex> metaLock (metadataMutex);
                updateScanMetadataForFile (file, true, existing, {});
            }

            recordScanSuccess (file, existing, true);
            break;
        }

        case ScanFileResult::Type::Blacklisted:
            recordScanBlacklisted (file);
            break;

        case ScanFileResult::Type::Failed:
            // retryFailed：先清除旧记录再记失败，使 crashCount 从 1 重新计数。
            if (result.retryMode)
                PluginBlacklist::getInstance().clearEntry (result.filePath);

            recordScanFailure (file, result.errorMessage);
            {
                juce::OwnedArray<juce::PluginDescription> none;
                std::lock_guard<std::mutex> metaLock (metadataMutex);
                updateScanMetadataForFile (file, false, none, result.errorMessage);
            }
            break;

        case ScanFileResult::Type::Success:
        default:
        {
            {
                std::lock_guard<std::mutex> metaLock (metadataMutex);
                updateScanMetadataForFile (file, true, result.descriptions, {});
            }

            // 原黑名单文件本次真正加载成功 → 统一在此移除黑名单记录。
            if (result.wasBlacklisted)
                PluginBlacklist::getInstance().clearEntry (result.filePath);

            recordScanSuccess (file, result.descriptions, false);
            commitDescriptionsForFile (result.filePath, result.descriptions);
            break;
        }
    }
}

//==============================================================================
void PluginRegistry::commitDescriptionsForFile (const juce::String& file,
                                                const juce::OwnedArray<juce::PluginDescription>& descriptions)
{
    // 先移除该文件原有的已知条目（避免重复），再写入最新描述。
    for (auto& d : knownList.getTypes())
    {
        if (d.fileOrIdentifier == file)
            knownList.removeType (d);
    }

    for (auto* d : descriptions)
        if (d != nullptr)
            knownList.addType (*d);

    knownList.sendChangeMessage();
}

//==============================================================================
int PluginRegistry::getScanProgressTotal() const noexcept
{
    juce::ScopedLock plock (progressLock);
    return progressTotal;
}

//==============================================================================
int PluginRegistry::getScanProgressCompleted() const noexcept
{
    juce::ScopedLock plock (progressLock);
    return progressCompleted;
}

//==============================================================================
juce::String PluginRegistry::getScanProgressDetail() const
{
    juce::ScopedLock plock (progressLock);
    return progressDetail;
}

//==============================================================================
void PluginRegistry::loadList()
{
    auto file = AppSettings::getInstance().getPluginListFile();

    if (! file.existsAsFile())
        return;

    auto xml = juce::XmlDocument::parse (file);

    if (xml != nullptr)
        knownList.recreateFromXml (*xml);
}

//==============================================================================
void PluginRegistry::saveList() const
{
    auto xml = knownList.createXml();

    if (xml != nullptr)
    {
        auto file = AppSettings::getInstance().getPluginListFile();
        xml->writeTo (file);
    }
}

//==============================================================================
juce::File PluginRegistry::getScanMetadataFile() const
{
    return AppSettings::getInstance().getAppDataDirectory().getChildFile ("PluginScanMetadata.xml");
}

//==============================================================================
void PluginRegistry::loadScanMetadata()
{
    if (metadataStore == nullptr)
        return;

    auto file = getScanMetadataFile();

    if (! file.existsAsFile())
        return;

    auto xml = juce::XmlDocument::parse (file);

    if (xml != nullptr)
        metadataStore->loadFromXml (*xml);
}

//==============================================================================
void PluginRegistry::saveScanMetadata() const
{
    if (metadataStore == nullptr)
        return;

    auto xml = metadataStore->toXml();

    if (xml != nullptr)
        getScanMetadataFile().replaceWithText (xml->toString());
}

//==============================================================================
juce::String PluginRegistry::computeFileHashSha256 (const juce::File& file) const
{
   #if JUCE_WINDOWS
    return computeFileHashSha256WithBCrypt (file);
   #else
    juce::ignoreUnused (file);
    return {};
   #endif
}

//==============================================================================
bool PluginRegistry::shouldSkipFile (const juce::File& file, juce::String* reasonIfFailed) const
{
    if (metadataStore == nullptr)
        return false;

    if (! file.existsAsFile())
    {
        if (reasonIfFailed != nullptr)
            *reasonIfFailed = TRANS ("文件不存在");

        return false;
    }

    const auto* entry = metadataStore->findEntry (file.getFullPathName());

    if (entry == nullptr)
    {
        if (reasonIfFailed != nullptr)
            *reasonIfFailed = TRANS ("没有先前的扫描元数据");

        return false;
    }

    if (! entry->lastScanSuccess)
    {
        if (reasonIfFailed != nullptr)
            *reasonIfFailed = TRANS ("上次扫描失败") + (entry->lastError.isEmpty() ? juce::String()
                                                                                       : ": " + entry->lastError);

        return false;
    }

    const auto modTime = file.getLastModificationTime();
    const auto size    = file.getSize();

    if (modTime.toMilliseconds() != entry->lastModifiedTimeMs || size != entry->fileSize)
    {
        if (reasonIfFailed != nullptr)
            *reasonIfFailed = TRANS ("文件修改时间或大小已变化");

        return false;
    }

    if (! entry->fileHash.isEmpty())
    {
        const auto currentHash = computeFileHashSha256 (file);

        if (currentHash.isEmpty())
        {
            if (reasonIfFailed != nullptr)
                *reasonIfFailed = TRANS ("无法计算文件哈希");

            return false;
        }

        if (currentHash != entry->fileHash)
        {
            if (reasonIfFailed != nullptr)
                *reasonIfFailed = TRANS ("文件哈希已变化");

            return false;
        }
    }

    return true;
}

//==============================================================================
void PluginRegistry::updateScanMetadataForFile (const juce::File& file,
                                                bool success,
                                                const juce::OwnedArray<juce::PluginDescription>& descriptions,
                                                const juce::String& errorMessage)
{
    if (metadataStore == nullptr)
        return;

    ScanMetadataStore::Entry entry;
    entry.filePath           = file.getFullPathName();
    entry.lastModifiedTimeMs = file.getLastModificationTime().toMilliseconds();
    entry.fileSize           = file.getSize();
    entry.fileHash           = computeFileHashSha256 (file);
    entry.lastScanSuccess    = success;
    entry.lastError          = errorMessage;
    entry.lastScanTime       = juce::Time::getCurrentTime();

    for (const auto* desc : descriptions)
    {
        if (desc != nullptr)
            entry.pluginIdentifiers.add (desc->createIdentifierString());
    }

    metadataStore->updateEntry (entry);
}

//==============================================================================
void PluginRegistry::beginScanReport()
{
    // 防止嵌套扫描导致当前报告被静默覆盖。若调用方确实需要开启新会话，
    // 应先结束旧会话或等待旧报告展示完毕。
    if (scanInProgress)
    {
        juce::Logger::writeToLog ("Warning: beginning a new scan report while another is in progress; finishing the previous one.");
        finishScanReport();
    }

    lastReport = PluginScanReport();
    lastReport.scanStartTime = juce::Time::getCurrentTime();
    lastReport.hasUnshownReport = true;
    scanInProgress = true;
    lastScanActivityTime = juce::Time::getCurrentTime();

    preScanIdentifiers.clear();

    for (const auto& desc : knownList.getTypes())
        preScanIdentifiers.add (desc.createIdentifierString());
}

//==============================================================================
void PluginRegistry::finishScanReport()
{
    if (! scanInProgress)
        return;

    lastReport.scanEndTime = juce::Time::getCurrentTime();
    scanInProgress = false;

    saveScanMetadata();
    saveList();
}

//==============================================================================
void PluginRegistry::checkAndFinishIdleScan()
{
    if (! scanInProgress)
        return;

    // 只要有文件仍在扫描中，就不应结束报告；这能避免把慢速文件误判为扫描结束。
    if (activeScanCount > 0)
        return;

    if ((juce::Time::getCurrentTime() - lastScanActivityTime) > juce::RelativeTime::seconds (pluginScanIdleTimeoutSeconds))
        finishScanReport();
}

//==============================================================================
juce::String PluginRegistry::getCurrentScanningFile() const noexcept
{
    return currentScanningFile;
}

//==============================================================================
void PluginRegistry::recordScanSuccess (const juce::File& file,
                                        const juce::OwnedArray<juce::PluginDescription>& descriptions,
                                        bool wasSkipped)
{
    // 未变化而被跳过的文件只计 Skipped；其复用描述不参与 New / Updated 统计。
    if (wasSkipped)
    {
        ++lastReport.skippedCount;
        return;
    }

    ++lastReport.successCount;

    for (const auto* desc : descriptions)
    {
        if (desc == nullptr)
            continue;

        const auto id = desc->createIdentifierString();

        if (preScanIdentifiers.contains (id))
            ++lastReport.updatedCount;
        else
            ++lastReport.newCount;
    }

    juce::ignoreUnused (file);
}

//==============================================================================
void PluginRegistry::recordScanFailure (const juce::File& file, const juce::String& reason)
{
    ++lastReport.failedCount;

    PluginScanReport::FailedEntry entry;
    entry.filePath = file.getFullPathName();
    entry.reason   = reason.isEmpty() ? TRANS ("未知错误") : reason;
    lastReport.failedEntries.add (std::move (entry));

    PluginBlacklist::getInstance().recordScanFailure (file.getFullPathName(), reason);
}

//==============================================================================
void PluginRegistry::recordScanBlacklisted (const juce::File& file)
{
    ++lastReport.blacklistedCount;
    lastReport.blacklistedFilePaths.add (file.getFullPathName());
}

//==============================================================================
PluginScanReport PluginRegistry::getLastScanReport() const
{
    return lastReport;
}

//==============================================================================
void PluginRegistry::markLastScanReportAsShown()
{
    lastReport.hasUnshownReport = false;
}

//==============================================================================
juce::FileSearchPath PluginRegistry::getVST3DefaultSearchPath() const
{
    for (int i = 0; i < formatManager.getNumFormats(); ++i)
    {
        auto* format = formatManager.getFormat (i);

        if (format != nullptr && format->getName() == juce::VST3PluginFormat::getFormatName())
            return format->getDefaultLocationsToSearch();
    }

    return {};
}

//==============================================================================
juce::FileSearchPath PluginRegistry::getScanSearchPaths() const
{
    // 扫描目录完全由用户列表决定（首次启动时该列表已用默认目录初始化），
    // 不再强制混入内置默认目录，因此用户可以删除任意目录。
    return customScanPaths;
}

//==============================================================================
juce::FileSearchPath PluginRegistry::getCustomScanPaths() const
{
    return customScanPaths;
}

//==============================================================================
void PluginRegistry::addScanPath (const juce::File& dir)
{
    if (! dir.isDirectory())
        return;

    const juce::String path = dir.getFullPathName();

    for (int i = 0; i < customScanPaths.getNumPaths(); ++i)
        if (customScanPaths[i].getFullPathName() == path)
            return; // 已存在，避免重复

    customScanPaths.add (dir);
    saveCustomScanPaths();
}

//==============================================================================
void PluginRegistry::removeScanPath (const juce::File& dir)
{
    const juce::String path = dir.getFullPathName();

    for (int i = 0; i < customScanPaths.getNumPaths(); ++i)
    {
        if (customScanPaths[i].getFullPathName() == path)
        {
            customScanPaths.remove (i);
            break;
        }
    }

    saveCustomScanPaths();
}

//==============================================================================
void PluginRegistry::setCustomScanPaths (const juce::FileSearchPath& paths)
{
    customScanPaths = juce::FileSearchPath();

    for (int i = 0; i < paths.getNumPaths(); ++i)
    {
        const juce::File dir = paths[i];

        if (dir.isDirectory())
            customScanPaths.add (dir);
    }

    saveCustomScanPaths();
}

//==============================================================================
void PluginRegistry::loadCustomScanPaths()
{
    customScanPaths = juce::FileSearchPath();

    auto* props = AppSettings::getInstance().getPropertiesFile();

    if (props == nullptr)
        return;

    const auto appendExistingDirs = [this] (const juce::FileSearchPath& paths)
    {
        for (int i = 0; i < paths.getNumPaths(); ++i)
        {
            const juce::File dir = paths[i];

            if (dir.isDirectory())
                customScanPaths.addIfNotAlreadyThere (dir);
        }
    };

    // 旧版本只保存“用户自定义目录”，默认目录始终参与扫描；首次以新逻辑加载时
    // 把默认目录并入列表，此后再不做强制合并，因此默认目录也能被用户删除，
    // 空列表同样会被持久化（不会被重新填充）。
    if (! props->getBoolValue ("vst3ScanPathsUserManaged", false))
    {
        appendExistingDirs (getVST3DefaultSearchPath());
        appendExistingDirs (juce::FileSearchPath (props->getValue ("customVst3ScanPaths")));

        saveCustomScanPaths();
        props->setValue ("vst3ScanPathsUserManaged", true);
        return;
    }

    appendExistingDirs (juce::FileSearchPath (props->getValue ("customVst3ScanPaths")));
}

//==============================================================================
void PluginRegistry::saveCustomScanPaths() const
{
    if (auto* props = AppSettings::getInstance().getPropertiesFile())
        props->setValue ("customVst3ScanPaths", customScanPaths.toString());
}

//==============================================================================
std::unique_ptr<juce::PluginDescription> PluginRegistry::findDescriptionForIdentifier (const juce::String& identifier) const
{
    if (identifier == "minixer.tonegenerator" && bundledToneGenerator.name.isNotEmpty())
        return std::make_unique<juce::PluginDescription> (bundledToneGenerator);

    if (identifier == "minixer.limiter" && bundledLimiter.name.isNotEmpty())
        return std::make_unique<juce::PluginDescription> (bundledLimiter);

    return knownList.getTypeForIdentifierString (identifier);
}

//==============================================================================
bool PluginRegistry::isPluginEnabled (const juce::String& identifier) const
{
    if (identifier.isEmpty())
        return true;

    if (auto* props = AppSettings::getInstance().getPropertiesFile())
        return props->getBoolValue ("minixer_pluginEnabled_" + identifier, true);

    return true;
}

//==============================================================================
void PluginRegistry::setPluginEnabled (const juce::String& identifier, bool enabled)
{
    if (identifier.isEmpty())
        return;

    if (auto* props = AppSettings::getInstance().getPropertiesFile())
        props->setValue ("minixer_pluginEnabled_" + identifier, enabled);
}

} // namespace minimixer
