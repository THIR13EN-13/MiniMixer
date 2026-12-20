#pragma once

// SUB Harmonic 的 Win32 + GDI+ 原生编辑器，不依赖 JUCE。
// 四个分页覆盖全部 DSP 参数；滑杆、滚轮和精确文本输入均可调整。

#include "SubHarmonicNative.h"
#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>

#include <array>
#include <vector>

namespace minimixer
{
namespace subharmonic
{

class SubHarmonicView final : public Steinberg::CPluginView
{
public:
    explicit SubHarmonicView (SubHarmonicPlugin& plugin);
    ~SubHarmonicView() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported (
        Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached (
        void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize() SMTG_OVERRIDE
    {
        return Steinberg::kResultFalse;
    }

private:
    struct Rect
    {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;

        bool contains (int px, int py) const
        {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    enum class HitType
    {
        none,
        tab,
        slider,
        value
    };

    struct Hit
    {
        HitType type = HitType::none;
        int index = -1;
        int page = -1;
    };

    SubHarmonicPlugin& owner;
    HWND window = nullptr;
    void* systemWindow = nullptr;
    HWND valueEdit = nullptr;
    WNDPROC originalEditProc = nullptr;
    HFONT editFont = nullptr;

    int activePage = 0;
    std::array<Rect, 4> tabRects {};
    std::array<Rect, paramCount> rowRects {};
    std::array<Rect, paramCount> sliderRects {};
    std::array<Rect, paramCount> valueRects {};
    std::array<float, paramCount> displayedValues {};

    bool dragging = false;
    bool gestureActive = false;
    int dragIndex = -1;
    int dragStartX = 0;
    float dragStartValue = 0.0f;

    /** 创建并挂载到宿主提供的父窗口。 */
    void createWindow (HWND parent);
    /** 销毁编辑器、子输入框和定时器。 */
    void destroyWindow();
    /** 根据当前分页计算标签、行、滑杆和数值框位置。 */
    void layout();
    /** 命中测试：分页、滑杆或数值区域。 */
    Hit hitTest (int x, int y) const;
    /** 判断参数是否属于当前页。 */
    bool isVisibleOnActivePage (int index) const;

    /** 处理鼠标按下；数值区双击进入精确输入。 */
    void handleMouseDown (int x, int y, bool doubleClick);
    /** 处理滑杆拖动，Shift 使用相对精细调节。 */
    void handleMouseMove (int x, int y, bool shiftDown);
    /** 结束拖动并向宿主提交 endEdit。 */
    void handleMouseUp();
    /** 滚轮按归一化步长微调。 */
    void handleWheel (int delta, int x, int y, bool shiftDown);
    /** 设置普通参数值并通知宿主。 */
    void applyParameter (int index, float value);
    /** 通过归一化值设置参数，对数滑杆也使用同一入口。 */
    void applyNormalized (int index, double normalized);
    /** 双击恢复参数默认值。 */
    void resetParameter (int index);
    /** 只让当前参数所在行失效，避免拖动时整页重绘。 */
    void invalidateParameterRow (int index);

    /** 在数值区域上方创建原生文本编辑框。 */
    void beginTextEdit (int index);
    /** 提交或取消文本编辑；commit 为 false 时恢复原值。 */
    void finishTextEdit (bool commit);
    /** 读取编辑框文本并转换为参数值。 */
    void commitTextEdit();

    /** 绘制窗口、分页和当前页的全部参数行。 */
    void paint (HDC dc);
    /** 绘制一行参数。 */
    void drawParameterRow (Gdiplus::Graphics& graphics, int index) const;
    /** 绘制滑杆或开关。 */
    void drawSlider (Gdiplus::Graphics& graphics, int index, Rect area) const;
    /** 绘制分页标签。 */
    void drawTabs (Gdiplus::Graphics& graphics) const;
    /** 绘制文本。 */
    void drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area,
                   float pixelSize, Gdiplus::ARGB colour, bool bold,
                   bool centred) const;

    /** 处理主窗口消息。 */
    LRESULT handleMessage (UINT message, WPARAM wParam, LPARAM lParam);
    /** 主窗口类静态消息入口。 */
    static LRESULT CALLBACK windowProc (HWND hwnd, UINT message,
                                        WPARAM wParam, LPARAM lParam);
    /** 数值编辑框的 Enter、Esc 和焦点处理。 */
    static LRESULT CALLBACK editProc (HWND hwnd, UINT message,
                                      WPARAM wParam, LPARAM lParam);

    SubHarmonicView (const SubHarmonicView&) = delete;
    SubHarmonicView& operator= (const SubHarmonicView&) = delete;
};

} // namespace subharmonic
} // namespace minimixer
