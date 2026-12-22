// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "TerminalView.h"
#include "Diagnostics.h"
#include "TerminalAppearance.h"
#include "TerminalInteraction.h"
#include "TerminalFontFallback.h"
#include "TerminalPrediction.h"
#include "TerminalScreen.h"

#include <dwrite.h>
#include <wrl/client.h>
#include <imm.h>
#include <usp10.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

#pragma comment(lib, "dwrite.lib")

namespace terminal
{
namespace
{
constexpr wchar_t windowClass[] = L"NppTerminalView";
constexpr UINT initializeMessage = WM_APP + 1;
constexpr UINT outputMessage = WM_APP + 2;
constexpr UINT_PTR predictionTimer = 1;
constexpr UINT_PTR outputTimer = 2;
constexpr UINT predictionTimeout = 1500;
constexpr ULONGLONG paintInterval = 16;

void fill(HDC dc, const RECT& bounds, COLORREF color)
{
    SetDCBrushColor(dc, color);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

size_t appendGlyph(uint32_t codepoint, wchar_t* text)
{
    if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
        codepoint = 0xfffd;
    if (codepoint <= 0xffff)
    {
        text[0] = static_cast<wchar_t>(codepoint);
        return 1;
    }
    codepoint -= 0x10000;
    text[0] = static_cast<wchar_t>(0xd800 + (codepoint >> 10));
    text[1] = static_cast<wchar_t>(0xdc00 + (codepoint & 0x3ff));
    return 2;
}

struct PaintStyle
{
    COLORREF fg;
    COLORREF bg;
    unsigned font;
    unsigned underline;
    bool strike;

    bool operator==(const PaintStyle& other) const
    {
        return fg == other.fg && bg == other.bg && font == other.font &&
            underline == other.underline && strike == other.strike;
    }
};


constexpr int textRunCapacity = 256;
constexpr OPENTYPE_TAG openTypeTag(char a, char b, char c, char d)
{
    return static_cast<OPENTYPE_TAG>(a) | (static_cast<OPENTYPE_TAG>(b) << 8) |
        (static_cast<OPENTYPE_TAG>(c) << 16) | (static_cast<OPENTYPE_TAG>(d) << 24);
}

constexpr OPENTYPE_TAG latinTag = openTypeTag('l', 'a', 't', 'n');
constexpr OPENTYPE_TAG defaultTag = openTypeTag('D', 'F', 'L', 'T');
constexpr OPENTYPE_TAG contextualAlternates = openTypeTag('c', 'a', 'l', 't');
constexpr OPENTYPE_TAG standardLigatures = openTypeTag('l', 'i', 'g', 'a');

struct TerminalFont
{
    HFONT handle = nullptr;
    std::vector<DWRITE_UNICODE_RANGE> ranges;
    mutable SCRIPT_CACHE scriptCache = nullptr;
    SCRIPT_ANALYSIS analysis{};
    OPENTYPE_TAG scriptTag = 0;
    WORD missingGlyph = 0;
    bool printableAscii = true;

    ~TerminalFont() { reset(); }

    void reset()
    {
        if (scriptCache) ScriptFreeCache(&scriptCache);
        if (handle) DeleteObject(handle);
        handle = nullptr;
        scriptCache = nullptr;
        ranges.clear();
        printableAscii = true;
        scriptTag = 0;
    }

    void readCoverage(HDC dc, IDWriteGdiInterop* interop)
    {
        Microsoft::WRL::ComPtr<IDWriteFontFace> selected;
        Microsoft::WRL::ComPtr<IDWriteFontFace1> face;
        UINT32 count = 0;
        if (interop && SUCCEEDED(interop->CreateFontFaceFromHdc(dc, &selected)) && SUCCEEDED(selected.As(&face)))
        {
            face->GetUnicodeRanges(0, nullptr, &count);
            if (count)
            {
                ranges.resize(count);
                if (SUCCEEDED(face->GetUnicodeRanges(count, ranges.data(), &count))) return;
                ranges.clear();
            }
        }
        const DWORD bytes = GetFontUnicodeRanges(dc, nullptr);
        if (!bytes) return;
        std::vector<DWORD> storage((bytes + sizeof(DWORD) - 1) / sizeof(DWORD));
        const auto set = reinterpret_cast<GLYPHSET*>(storage.data());
        if (GetFontUnicodeRanges(dc, set))
            for (DWORD i = 0; i < set->cRanges; ++i)
            {
                const auto& range = set->ranges[i];
                ranges.push_back({range.wcLow, range.wcLow + range.cGlyphs - 1u});
            }
    }

    bool covers(uint32_t cp) const
    {
        const auto next = std::upper_bound(ranges.begin(), ranges.end(), cp,
            [](uint32_t ch, const DWRITE_UNICODE_RANGE& range) { return ch < range.first; });
        return next != ranges.begin() && cp <= (next - 1)->last;
    }

    bool covers(TerminalGlyph cell) const
    {
        if (!handle) return false;
        for (auto cp : cell)
        {
            if (!cp) break;
            if (!glyphModifier(cp) && !covers(cp)) return false;
        }
        return true;
    }

    void enableLigatures(HDC dc)
    {
        // Printable terminal ASCII is left-to-right. Give punctuation-only runs
        // the same Latin shaping engine as mixed runs such as a->b.
        SCRIPT_ITEM items[3]{};
        OPENTYPE_TAG tags[2]{};
        int count = 0;
        if (FAILED(ScriptItemizeOpenType(L"a", 1, 2, nullptr, nullptr, items, tags, &count)) || count != 1)
            return;
        analysis = items[0].a;
        SCRIPT_FONTPROPERTIES properties{};
        properties.cBytes = static_cast<int>(sizeof(properties));
        if (FAILED(ScriptGetFontProperties(dc, &scriptCache, &properties))) return;
        missingGlyph = properties.wgDefault;

        for (const auto tag : {tags[0] ? tags[0] : latinTag, defaultTag})
        {
            OPENTYPE_TAG features[128];
            int featureCount = 0;
            const auto result = ScriptGetFontFeatureTags(dc, &scriptCache, &analysis, tag, 0,
                static_cast<int>(std::size(features)), features, &featureCount);
            if (result == E_OUTOFMEMORY || (SUCCEEDED(result) &&
                std::any_of(features, features + std::clamp(featureCount, 0, static_cast<int>(std::size(features))), [](OPENTYPE_TAG feature) {
                    return feature == contextualAlternates || feature == standardLigatures;
                })))
            {
                scriptTag = tag;
                return;
            }
        }
    }

    bool drawLigatures(HDC dc, const RECT& bounds, int baseline, const wchar_t* text, int count,
        const int* cellAdvances) const
    {
        if (!scriptTag || count < 2 || count > textRunCapacity ||
            std::all_of(text, text + count, [](wchar_t ch) { return ch == L' '; }))
            return false;

        constexpr int maxGlyphs = textRunCapacity * 3 / 2 + 16;
        WORD clusters[textRunCapacity];
        SCRIPT_CHARPROP characters[textRunCapacity];
        WORD glyphs[maxGlyphs];
        SCRIPT_GLYPHPROP props[maxGlyphs];
        int countGlyphs = 0;
        auto script = analysis;
        int rangeLength = count;
        OPENTYPE_FEATURE_RECORD features[]{{contextualAlternates, 1}, {standardLigatures, 1}};
        TEXTRANGE_PROPERTIES range{features, static_cast<int>(std::size(features))};
        TEXTRANGE_PROPERTIES* rangesToShape[]{&range};
        if (FAILED(ScriptShapeOpenType(dc, &scriptCache, &script, scriptTag, 0, &rangeLength, rangesToShape, 1,
            text, count, maxGlyphs, clusters, characters, glyphs, props, &countGlyphs)) ||
            script.fNoGlyphIndex || countGlyphs <= 0 ||
            std::find(glyphs, glyphs + countGlyphs, missingGlyph) != glyphs + countGlyphs)
            return false;

        int naturalAdvances[maxGlyphs];
        GOFFSET offsets[maxGlyphs];
        ABC boundsABC{};
        if (FAILED(ScriptPlaceOpenType(dc, &scriptCache, &script, scriptTag, 0, &rangeLength, rangesToShape, 1,
            text, clusters, characters, count, glyphs, props, countGlyphs, naturalAdvances, offsets, &boundsABC)))
            return false;

        // Apply the grid advances to the clusters produced by shaping. A single
        // ligature glyph can still occupy several independently selectable cells.
        SCRIPT_VISATTR attributes[maxGlyphs];
        int gridAdvances[maxGlyphs];
        for (int i = 0; i < countGlyphs; ++i) attributes[i] = props[i].sva;
        if (FAILED(ScriptApplyLogicalWidth(cellAdvances, count, countGlyphs, clusters, attributes,
            naturalAdvances, &script, nullptr, gridAdvances)))
            return false;

        return SUCCEEDED(ScriptTextOut(dc, &scriptCache, bounds.left, baseline, ETO_CLIPPED | ETO_OPAQUE,
            &bounds, &script, nullptr, 0, glyphs, countGlyphs, naturalAdvances, gridAdvances, offsets));
    }
};

struct BackBuffer
{
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    int width = 0;
    int height = 0;

    ~BackBuffer() { reset(); }

    void reset()
    {
        if (dc && previous && previous != HGDI_ERROR) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        dc = nullptr;
        bitmap = nullptr;
        previous = nullptr;
        width = height = 0;
    }

    bool prepare(HDC target, int cx, int cy)
    {
        if (dc && width == cx && height == cy) return true;
        reset();
        dc = CreateCompatibleDC(target);
        if (dc) bitmap = CreateCompatibleBitmap(target, cx, cy);
        if (bitmap) previous = SelectObject(dc, bitmap);
        if (!previous || previous == HGDI_ERROR)
        {
            reset();
            return false;
        }
        width = cx;
        height = cy;
        return true;
    }
};

struct ScreenReply
{
    explicit ScreenReply(bool& active) : flag(active), previous(std::exchange(flag, true)) {}
    ~ScreenReply() { flag = previous; }

    bool& flag;
    bool previous;
};
}

struct TerminalView::State : std::enable_shared_from_this<State>
{
    State(const TerminalAppearance& settings, bool copy, bool paste, ViewEvents callbacks,
        std::shared_ptr<PaneDiagnosticCounters> counters) :
        events(std::move(callbacks)), diagnostics(std::move(counters)), appearance(settings),
        copyOnSelect(copy), middlePaste(paste) {}

    ~State()
    {
        interaction.reset();
        screen.reset();
    }

    ViewEvents events;
    std::shared_ptr<PaneDiagnosticCounters> diagnostics;
    TerminalAppearance appearance;
    HWND hwnd = nullptr;
    std::unique_ptr<TerminalScreen> screen;
    std::unique_ptr<TerminalInteraction> interaction;
    TerminalPrediction prediction;
    BackBuffer buffer;
    std::array<TerminalFont, 4> fonts;
    std::array<std::array<TerminalFont, 4>, 2> fallbackFonts;
    std::unique_ptr<TerminalFontFallback> systemFonts;
    std::array<int, textRunCapacity> advances{};
    std::string queued;
    ULONGLONG lastPaint = 0;
    UINT dpi = 0;
    int cellWidth = 1;
    int cellHeight = 1;
    int baseline = 1;
    RECT grid{};
    bool ligatureRuns = false;
    int reportedCols = 0;
    int reportedRows = 0;
    int zoomWheelDelta = 0;
    bool typeaheadEnabled = true;
    bool copyOnSelect;
    bool middlePaste;
    bool shown = true;
    bool focused = false;
    bool ready = false;
    bool failed = false;
    bool initializing = false;
    bool terminating = false;
    bool replying = false;
    bool processing = false;
    int caretWidth = 0;
    bool caretShown = false;

    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        if (message == WM_NCCREATE)
        {
            const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lp);
            auto* state = static_cast<State*>(creation->lpCreateParams);
            state->hwnd = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            return TRUE;
        }

        auto* pointer = reinterpret_cast<State*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        const auto state = pointer ? pointer->weak_from_this().lock() : nullptr;
        if (!state) return DefWindowProcW(window, message, wp, lp);
        try
        {
            return state->dispatch(window, message, wp, lp);
        }
        catch (...)
        {
            state->fail();
            return 0;
        }
    }

    LRESULT dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        switch (message)
        {
        case initializeMessage:
            initializing = false;
            initialize();
            return 0;
        case outputMessage:
            if (HIWORD(GetQueueStatus(QS_INPUT)) && SetTimer(window, outputTimer, USER_TIMER_MINIMUM, nullptr))
                return 0;
            processOutput();
            return 0;
        case WM_TIMER:
            if (wp == predictionTimer)
            {
                stopPrediction();
                return 0;
            }
            if (wp == outputTimer)
            {
                KillTimer(window, outputTimer);
                processOutput();
                return 0;
            }
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            paint(window);
            return 0;
        case WM_SIZE:
            if (wp == SIZE_MINIMIZED)
                buffer.reset();
            arrange();
            return 0;
        case WM_DPICHANGED:
        case WM_DPICHANGED_AFTERPARENT:
            arrange();
            return 0;
        case WM_IME_SETCONTEXT:
            // Focus can arrive before the asynchronous terminal initialization.
            lp &= ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
            break;
        case WM_SETFOCUS:
            changeFocus(true);
            break;
        case WM_KILLFOCUS:
            zoomWheelDelta = 0;
            changeFocus(false);
            break;
        case WM_DESTROY:
            teardown();
            return 0;
        case WM_NCDESTROY:
            hwnd = nullptr;
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            return DefWindowProcW(window, message, wp, lp);
        case WM_MOUSEWHEEL:
            if (!terminating && !failed && events.zoom && showing() &&
                ((GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) || GetAsyncKeyState(VK_CONTROL) < 0))
            {
                zoomWheelDelta += GET_WHEEL_DELTA_WPARAM(wp);
                const int steps = zoomWheelDelta / WHEEL_DELTA;
                zoomWheelDelta %= WHEEL_DELTA;
                if (steps)
                {
                    const auto callback = events.zoom;
                    callback(steps);
                }
                return 0;
            }
            [[fallthrough]];
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_MOUSEHWHEEL:
        case WM_VSCROLL:
        case WM_IME_STARTCOMPOSITION:
        case WM_IME_COMPOSITION:
            stopPrediction();
            break;
        }

        LRESULT result = 0;
        if (!terminating && !failed && interaction && interaction->message(message, wp, lp, result))
        {
            if (message == WM_VSCROLL || message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL ||
                message == WM_IME_STARTCOMPOSITION || message == WM_IME_COMPOSITION || message == WM_IME_ENDCOMPOSITION)
                updateCaret();
            return result;
        }
        return DefWindowProcW(window, message, wp, lp);
    }

    void create(HWND parent)
    {
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, windowClass, &module))
            throw std::runtime_error("Could not locate the native terminal window module.");

        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = windowProc;
        wc.hInstance = module;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = windowClass;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Could not register the native terminal window.");

        if (!CreateWindowExW(0, windowClass, L"", WS_CHILD | WS_TABSTOP | WS_VSCROLL |
            WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent, nullptr, module, this))
            throw std::runtime_error("Could not create the native terminal window.");

        scheduleInitialize();
    }

    void scheduleInitialize()
    {
        if (initializing || ready || failed || terminating || !hwnd) return;
        initializing = PostMessageW(hwnd, initializeMessage, 0, 0) != FALSE;
        if (!initializing) fail(GetLastError());
    }

    bool showing() const { return shown && hwnd && IsWindowVisible(hwnd); }

    bool canWriteClipboard() const { return focused && showing() && GetFocus() == hwnd; }

    const TerminalFont& primaryFont(unsigned style) const
    {
        if (fonts[style].handle) return fonts[style];
        return fonts[style & 2u].handle ? fonts[style & 2u] : fonts[0];
    }

    // Bold slots only contain real bold faces. Prefer the requested weight
    // across all three families before retrying in regular weight.
    HFONT glyphFont(HDC dc, unsigned style, TerminalGlyph cell, std::wstring_view text, int pixels) const
    {
        for (unsigned current = style; ; current &= ~1u)
        {
            if (fonts[current].covers(cell)) return fonts[current].handle;
            for (const auto& family : fallbackFonts)
                if (family[current].covers(cell)) return family[current].handle;
            if (!(current & 1u)) break;
        }
        return systemFonts ? systemFonts->find(dc, cell, text, style | (appearance.italic ? 2u : 0u), pixels) : nullptr;
    }

    HFONT font() const { return font(appearance.bold ? 1u : 0u); }

    HFONT font(unsigned style) const
    {
        const auto handle = primaryFont(style).handle;
        return handle ? handle : static_cast<HFONT>(GetStockObject(SYSTEM_FIXED_FONT));
    }

    bool updateFonts()
    {
        UINT newDpi = GetDpiForWindow(hwnd);
        if (!newDpi) newDpi = USER_DEFAULT_SCREEN_DPI;
        if (dpi == newDpi) return false;

        const HDC dc = GetDC(hwnd);
        if (!dc) return false;
        struct ReleaseWindowDC
        {
            HWND window;
            HDC context;
            ~ReleaseWindowDC() { ReleaseDC(window, context); }
        } release{hwnd, dc};

        dpi = newDpi;
        destroyCaret();
        const auto face = appearance.font.c_str();
        // Convert the font size in hundredths of a Windows point to device pixels.
        const int height = -(std::max)(1, MulDiv(appearance.size100, static_cast<int>(dpi), 7200));
        // GDI can report weight 700 even for a synthesized face. Inspect the
        // actual selection once at font setup, never while painting cells.
        using Microsoft::WRL::ComPtr;
        ComPtr<IDWriteFactory> factory;
        ComPtr<IDWriteGdiInterop> interop;
        if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(factory.GetAddressOf()))))
            factory->GetGdiInterop(interop.GetAddressOf());

        systemFonts.reset();
        if (interop)
            systemFonts = std::make_unique<TerminalFontFallback>(factory.Get(), interop.Get(), height, appearance.quality);

        const auto create = [&](const wchar_t* name, unsigned style, int width = 0) -> HFONT {
            const bool bold = (style & 1) != 0;
            const bool italic = appearance.italic || (style & 2) != 0;
            const auto handle = CreateFontW(height, width, 0, 0, bold ? FW_BOLD : FW_NORMAL, italic, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, appearance.quality,
                *name ? DEFAULT_PITCH | FF_DONTCARE : FIXED_PITCH | FF_MODERN, name);
            if (!handle || !bold) return handle;
            const auto previous = SelectObject(dc, handle);
            if (previous && previous != HGDI_ERROR)
            {
                ComPtr<IDWriteFontFace> selected;
                TEXTMETRICW metrics{};
                const bool realBold = interop && GetTextMetricsW(dc, &metrics) && metrics.tmWeight >= FW_SEMIBOLD &&
                    SUCCEEDED(interop->CreateFontFaceFromHdc(dc, selected.GetAddressOf())) &&
                    !(selected->GetSimulations() & DWRITE_FONT_SIMULATIONS_BOLD);
                SelectObject(dc, previous);
                if (realBold) return handle;
            }
            DeleteObject(handle);
            return nullptr;
        };

        int intrinsicWidth = 1;
        int ascent = 1;
        int belowBaseline = 0;
        bool anyLigatures = false;
        const auto includeHeight = [&](const TEXTMETRICW& fontMetrics) {
            ascent = (std::max)(ascent, static_cast<int>(fontMetrics.tmAscent));
            belowBaseline = (std::max)(belowBaseline,
                static_cast<int>(fontMetrics.tmDescent + fontMetrics.tmExternalLeading));
        };
        constexpr UINT first = 0x20;
        constexpr UINT last = 0x7e;
        for (unsigned style = 0; style < fonts.size(); ++style)
        {
            auto& primary = fonts[style];
            primary.reset();
            primary.handle = create(face, style);
            if (style && !primary.handle) continue;
            const auto previous = SelectObject(dc, font(style));
            primary.readCoverage(dc, interop.Get());
            if (!primary.ranges.empty())
            {
                for (UINT cp = first; cp <= last; ++cp)
                    primary.printableAscii &= primary.covers(cp);
            }
            if (appearance.ligatures) primary.enableLigatures(dc);
            anyLigatures |= primary.scriptTag != 0;
            TEXTMETRICW fontMetrics{};
            if (GetTextMetricsW(dc, &fontMetrics))
            {
                intrinsicWidth = (std::max)(intrinsicWidth, static_cast<int>(fontMetrics.tmAveCharWidth));
                includeHeight(fontMetrics);
            }
            std::array<ABCFLOAT, last - first + 1> widths{};
            if (GetCharABCWidthsFloatW(dc, first, last, widths.data()))
            {
                for (const auto& width : widths)
                    intrinsicWidth = (std::max)(intrinsicWidth,
                        static_cast<int>(std::ceil(width.abcfA + width.abcfB + width.abcfC)));
            }
            if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
        }

        cellWidth = (std::max)(1, MulDiv(intrinsicWidth, appearance.columnSpacing100, 100));
        const auto loadFallback = [&](auto& family, const wchar_t* name) {
            for (unsigned style = 0; style < family.size(); ++style)
            {
                auto& fallback = family[style];
                fallback.reset();
                if (!name) continue;
                fallback.handle = create(name, style);
                if (!fallback.handle) continue;
                const auto previous = SelectObject(dc, fallback.handle);
                fallback.readCoverage(dc, interop.Get());

                // Keep the primary grid. Fit CJK fallback ink into a wide cell when
                // the chosen primary face is narrower than the CJK face expects.
                TEXTMETRICW fontMetrics{};
                constexpr wchar_t sample = L'\u754c';
                SIZE sampleSize{};
                if (GetTextMetricsW(dc, &fontMetrics) && fallback.covers(sample) &&
                    GetTextExtentPoint32W(dc, &sample, 1, &sampleSize) && sampleSize.cx > 2LL * cellWidth)
                {
                    const int width = (std::max)(1, MulDiv(static_cast<int>(fontMetrics.tmAveCharWidth),
                        2 * cellWidth, static_cast<int>(sampleSize.cx)));
                    if (const auto fitted = create(name, style, width))
                    {
                        const auto original = SelectObject(dc, fitted);
                        if (original && original != HGDI_ERROR)
                        {
                            DeleteObject(fallback.handle);
                            fallback.handle = fitted;
                            fallback.ranges.clear();
                            fallback.readCoverage(dc, interop.Get());
                        }
                        else
                        {
                            DeleteObject(fitted);
                        }
                    }
                }
                if (GetTextMetricsW(dc, &fontMetrics)) includeHeight(fontMetrics);
                if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
            }
        };
        const auto& firstFace = appearance.fallback;
        const auto& secondFace = appearance.fallback2;
        loadFallback(fallbackFonts[0], firstFace.empty() || !_wcsicmp(firstFace.c_str(), face)
            ? nullptr : firstFace.c_str());
        loadFallback(fallbackFonts[1], secondFace.empty() || !_wcsicmp(secondFace.c_str(), face) ||
            !_wcsicmp(secondFace.c_str(), firstFace.c_str()) ? nullptr : secondFace.c_str());
        const int intrinsicHeight = ascent + belowBaseline;
        cellHeight = (std::max)(1, MulDiv(intrinsicHeight, appearance.lineSpacing100, 100));
        baseline = ascent + (cellHeight - intrinsicHeight) / 2;
        ligatureRuns = anyLigatures;
        advances.fill(cellWidth);
        return true;
    }

    RECT contentBounds(RECT client) const
    {
        const auto windowDpi = static_cast<int>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI);
        const LONG padding = MulDiv(6, windowDpi, USER_DEFAULT_SCREEN_DPI);
        const LONG horizontal = (std::min)(padding, (client.right - client.left) / 2);
        const LONG vertical = (std::min)(padding, (client.bottom - client.top) / 2);
        InflateRect(&client, -horizontal, -vertical);
        return client;
    }

    std::pair<int, int> dimensions() const
    {
        constexpr int maxSize = (std::numeric_limits<SHORT>::max)();
        return { std::clamp(static_cast<int>(grid.right - grid.left) / cellWidth, 2, maxSize),
            std::clamp(static_cast<int>(grid.bottom - grid.top) / cellHeight, 1, maxSize) };
    }

    void initialize()
    {
        if (ready || failed || terminating || !hwnd) return;
        RECT rc{};
        if (!GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) return;
        updateFonts();
        grid = contentBounds(rc);

        const auto [cols, rows] = dimensions();
        const auto* other = events.cloneSource ? events.cloneSource() : nullptr;
        const auto original = other ? other->_state : nullptr;
        const auto* source = original && original->ready && !original->failed ? original->screen.get() : nullptr;
        screen = std::make_unique<TerminalScreen>(source ? source->cols() : cols, source ? source->rows() : rows,
            appearance, [this](std::string bytes) { send(std::move(bytes)); });
        if (source)
        {
            // A new clone missed any batch the host has already dispatched.
            // Before ready, send() discards parser replies so only the original responds.
            screen->copyState(*source);
            if (!original->queued.empty()) screen->write(original->queued);
            if (cols != source->cols() || rows != source->rows()) screen->resize(cols, rows);
            screen->theme(appearance);
        }
        interaction = std::make_unique<TerminalInteraction>(hwnd, *screen, copyOnSelect, middlePaste, events);
        interaction->layout(cellWidth, cellHeight, static_cast<int>(grid.left), static_cast<int>(grid.top),
            font(), appearance.dark);
        interaction->output();
        reportSize();
        if (terminating || failed) return;

        ready = true;
        if (diagnostics) diagnostics->ready.set(1);
        if (const auto callback = events.ready) callback();
        if (focused && hwnd && screen && !failed)
        {
            ScreenReply replyScope(replying);
            screen->focus(true);
        }
        updateCaret();
        invalidate();
    }

    void arrange()
    {
        if (!hwnd || failed || terminating) return;
        RECT rc{};
        if (!GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) return;
        if (!ready)
        {
            scheduleInitialize();
            return;
        }
        const bool fontsChanged = updateFonts();
        const auto bounds = contentBounds(rc);
        const bool boundsChanged = !EqualRect(&grid, &bounds);
        const bool originChanged = grid.left != bounds.left || grid.top != bounds.top;
        grid = bounds;
        const auto [cols, rows] = dimensions();
        if (!fontsChanged && !originChanged && cols == screen->cols() && rows == screen->rows())
        {
            if (boundsChanged)
            {
                updateCaret();
                invalidate();
            }
            return;
        }
        stopPrediction();
        interaction->layout(cellWidth, cellHeight, static_cast<int>(grid.left), static_cast<int>(grid.top),
            font(), appearance.dark);
        {
            ScreenReply replyScope(replying);
            if (cols != screen->cols() || rows != screen->rows()) screen->resize(cols, rows);
        }
        interaction->output();
        reportSize();
        updateCaret();
        invalidate();
    }

    void reportSize()
    {
        const int cols = screen->cols();
        const int rows = screen->rows();
        if (cols == reportedCols && rows == reportedRows) return;
        reportedCols = cols;
        reportedRows = rows;
        if (diagnostics)
        {
            diagnostics->resizeCount.add(1);
            diagnostics->lastResizeTick.tick();
        }
        if (const auto callback = events.resize) callback(cols, rows);
    }

    void changeFocus(bool active)
    {
        if (focused == active || terminating || failed) return;
        focused = active;
        if (diagnostics)
        {
            diagnostics->focused.set(focused);
            diagnostics->focusTick.tick();
        }
        if (!focused)
        {
            stopPrediction();
            destroyCaret();
        }
        if (focused)
            if (const auto callback = events.focused) callback();

        if (screen && ready && hwnd && !failed && !terminating)
        {
            ScreenReply replyScope(replying);
            screen->focus(focused);
        }
        updateCaret();
        invalidate();
    }

    void destroyCaret()
    {
        if (caretWidth) DestroyCaret();
        caretWidth = 0;
        caretShown = false;
    }

    int firstRow() const
    {
        return std::clamp(interaction->firstRow(), 0, screen->history());
    }

    void updateCaret()
    {
        const auto* preedit = interaction ? interaction->preedit() : nullptr;
        if (terminating || !focused || !showing() || !ready || !screen || !interaction || failed ||
            (!preedit && !screen->cursorVisible()) ||
            firstRow() != screen->history())
        {
            if (caretShown && hwnd) HideCaret(hwnd);
            caretShown = false;
            return;
        }
        const auto cursor = screen->cursor();
        const int inputCol = preedit ? preedit->caretColumn :
            (prediction.visible() ? prediction.cursorColumn() : static_cast<int>(cursor.x));
        const int col = std::clamp(inputCol, 0, screen->cols() - 1);
        const int row = std::clamp(preedit ? preedit->row : static_cast<int>(cursor.y), 0, screen->rows() - 1);
        const int x = static_cast<int>(grid.left) + col * cellWidth;
        const int y = static_cast<int>(grid.top) + row * cellHeight;
        if (x > grid.right - cellWidth || y > grid.bottom - cellHeight)
        {
            destroyCaret();
            return;
        }
        const int width = preedit ? 1 : cellWidth;
        if (width != caretWidth)
        {
            destroyCaret();
            if (!CreateCaret(hwnd, nullptr, width, cellHeight)) return;
            caretWidth = width;
        }
        SetCaretPos(x, y);
        if (!caretShown) caretShown = ShowCaret(hwnd) != FALSE;
    }

    void show(bool visible)
    {
        shown = visible;
        if (!shown)
        {
            zoomWheelDelta = 0;
            stopPrediction();
            buffer.reset();
        }
        updateCaret();
        invalidate();
    }

    void changeTheme(const TerminalAppearance& settings)
    {
        const bool fontChanged = appearance.font != settings.font || appearance.size100 != settings.size100 ||
            appearance.lineSpacing100 != settings.lineSpacing100 ||
            appearance.columnSpacing100 != settings.columnSpacing100 ||
            appearance.fallback != settings.fallback || appearance.fallback2 != settings.fallback2 ||
            appearance.ligatures != settings.ligatures ||
            appearance.bold != settings.bold || appearance.italic != settings.italic ||
            appearance.quality != settings.quality;
        const bool colorsChanged = appearance.foreground != settings.foreground ||
            appearance.background != settings.background;
        const bool darkChanged = appearance.dark != settings.dark;
        if (!fontChanged && !colorsChanged && !darkChanged) return;

        appearance = settings;
        if (colorsChanged && screen) screen->theme(appearance);
        if (fontChanged)
        {
            dpi = 0;
            arrange();
        }
        else if (darkChanged && interaction)
        {
            interaction->layout(cellWidth, cellHeight, static_cast<int>(grid.left), static_cast<int>(grid.top),
                font(), appearance.dark);
        }
        invalidate();
    }

    void invalidate()
    {
        if (showing()) InvalidateRect(hwnd, nullptr, FALSE);
    }

    void repaintInputLine()
    {
        updateCaret();
        if (!hwnd || !screen || !showing()) return;
        const LONG top = grid.top + screen->cursor().y * cellHeight;
        const RECT row{grid.left, top, grid.right, top + cellHeight};
        InvalidateRect(hwnd, &row, FALSE);
    }

    void stopPrediction()
    {
        if (hwnd && prediction.pending()) KillTimer(hwnd, predictionTimer);
        const bool changed = prediction.visible();
        prediction.stop();
        if (changed) repaintInputLine();
    }

    // The timeout is measured from the first outstanding key or the last
    // received output. More keystrokes alone must not prolong a stale preview.
    void syncPredictionTimer(bool wasPending, bool receivedOutput)
    {
        if (!prediction.pending())
        {
            if (wasPending) KillTimer(hwnd, predictionTimer);
        }
        else if ((!wasPending || receivedOutput) &&
            !SetTimer(hwnd, predictionTimer, predictionTimeout, nullptr))
            prediction.stop();
    }

    void send(std::string bytes)
    {
        if (bytes.empty() || !ready || failed || terminating) return;
        if (replying)
        {
            if (const auto callback = events.reply) callback(std::move(bytes));
            return;
        }

        if (diagnostics)
        {
            diagnostics->inputBytes.add(static_cast<LONG64>(bytes.size()));
            diagnostics->lastInputTick.tick();
        }
        if (typeaheadEnabled && showing() && focused && !processing && queued.empty() &&
            interaction && !screen->alternate() && firstRow() == screen->history())
        {
            const bool wasVisible = prediction.visible();
            const bool wasPending = prediction.pending();
            try
            {
                prediction.input(*screen, bytes);
            }
            catch (...)
            {
                // A speculative display failure must never consume a keystroke.
                prediction.stop();
            }
            syncPredictionTimer(wasPending, false);
            if (wasVisible || prediction.visible()) repaintInputLine();
        }
        else if (typeaheadEnabled)
            stopPrediction();

        if (const auto callback = events.input) callback(std::move(bytes));
    }

    void queue(std::string_view bytes)
    {
        if (bytes.empty() || terminating || failed) return;
        if (!ready || !hwnd || processing || !queued.empty())
        {
            fail();
            return;
        }
        queued.assign(bytes);
        if (!PostMessageW(hwnd, outputMessage, 0, 0))
        {
            fail(GetLastError());
            return;
        }
        if (diagnostics)
        {
            diagnostics->sentBatches.add(1);
            diagnostics->sentBytes.add(static_cast<LONG64>(bytes.size()));
            diagnostics->lastSendTick.tick();
            diagnostics->outstanding.set(1);
        }
    }

    void processOutput()
    {
        if (!ready || !screen || !interaction || queued.empty() || failed || terminating) return;

        processing = true;
        const auto bytes = std::exchange(queued, {});
        std::wstring clipboard;
        {
            ScreenReply replyScope(replying);
            clipboard = screen->write(bytes, canWriteClipboard());
        }
        if (terminating || failed || !hwnd) return;
        if (!clipboard.empty() && canWriteClipboard())
        {
            TerminalInteraction::copyToClipboard(hwnd, clipboard);
            if (terminating || failed || !hwnd) return;
        }
        if (typeaheadEnabled)
        {
            const bool wasPending = prediction.pending();
            try
            {
                prediction.output(*screen);
            }
            catch (...)
            {
                prediction.stop();
            }
            syncPredictionTimer(wasPending, true);
        }

        interaction->output();
        updateCaret();
        invalidate();
        if (showing() && GetTickCount64() - lastPaint >= paintInterval &&
            !HIWORD(GetQueueStatus(QS_INPUT)))
            UpdateWindow(hwnd);
        if (terminating || failed || !hwnd) return;

        processing = false;
        if (diagnostics)
        {
            diagnostics->ackedBatches.add(1);
            diagnostics->lastAckTick.tick();
            diagnostics->outstanding.set(0);
        }
        if (const auto callback = events.drained) callback();
    }

    bool translate(MSG& message)
    {
        if (!interaction || failed || terminating) return false;
        if (message.hwnd == hwnd && message.wParam == 'F' && GetKeyState(VK_CONTROL) < 0 &&
            GetKeyState(VK_MENU) >= 0 && GetKeyState(VK_SHIFT) >= 0)
            stopPrediction();
        try
        {
            const bool handled = interaction->translate(message);
            updateCaret();
            return handled;
        }
        catch (...)
        {
            fail();
            return true;
        }
    }

    PaintStyle style(const VTermScreenCell& cell, bool selected) const
    {
        COLORREF fg = screen->color(cell.fg);
        COLORREF bg = screen->color(cell.bg);
        if (cell.attrs.reverse) std::swap(fg, bg);
        if (selected)
        {
            fg = appearance.dark ? RGB(255, 255, 255) : GetSysColor(COLOR_HIGHLIGHTTEXT);
            bg = appearance.dark ? RGB(42, 72, 111) : GetSysColor(COLOR_HIGHLIGHT);
        }
        if (cell.attrs.conceal) fg = bg;
        return {fg, bg, (appearance.bold || cell.attrs.bold ? 1u : 0u) | (cell.attrs.italic ? 2u : 0u),
            cell.attrs.underline, cell.attrs.strike != 0};
    }

    void drawText(HDC dc, RECT rect, const PaintStyle& paint, const wchar_t* text,
        UINT count, const int* spacing = nullptr, HFONT fallback = nullptr) const
    {
        SelectObject(dc, fallback ? fallback : font(paint.font));
        SetTextColor(dc, paint.fg);
        SetBkColor(dc, paint.bg);
        const int y = rect.top + baseline;
        if (!spacing || !primaryFont(paint.font).drawLigatures(dc, rect, y, text, static_cast<int>(count), spacing))
            ExtTextOutW(dc, rect.left, y, ETO_CLIPPED | ETO_OPAQUE, &rect, text, count, spacing);
        if (paint.underline)
        {
            fill(dc, {rect.left, rect.bottom - 2, rect.right, rect.bottom - 1}, paint.fg);
            if (paint.underline == 2)
                fill(dc, {rect.left, rect.bottom - 4, rect.right, rect.bottom - 3}, paint.fg);
        }
        if (paint.strike)
        {
            const LONG middle = (rect.top + rect.bottom) / 2;
            fill(dc, {rect.left, middle, rect.right, middle + 1}, paint.fg);
        }
    }

    void paintRow(HDC dc, int row, int y, const RECT& dirty, bool preview, const TerminalPreedit* preedit) const
    {
        const auto x = [this](int col) { return grid.left + col * cellWidth; };
        std::array<wchar_t, textRunCapacity> run{};
        UINT count = 0;
        int runStart = 0;
        PaintStyle runStyle{};
        const auto flush = [&] {
            if (!count) return;
            drawText(dc, {x(runStart), y, x(runStart + static_cast<int>(count)),
                y + cellHeight}, runStyle, run.data(), count, advances.data());
            count = 0;
        };

        const int cols = screen->cols();
        int col = (std::max)(0, static_cast<int>(dirty.left - grid.left) / cellWidth - 1);
        int end = (std::min)(cols, static_cast<int>(dirty.right - grid.left) / cellWidth + 1);
        if (ligatureRuns)
        {
            // Start/end at the same columns on partial and full repaints so
            // contextual substitutions do not flicker at a dirty rectangle.
            col = col / textRunCapacity * textRunCapacity;
            end = (std::min)(cols, (end + textRunCapacity - 1) / textRunCapacity * textRunCapacity);
        }
        while (col < end)
        {
            if (ligatureRuns && col % textRunCapacity == 0) flush();
            const bool composing = preedit && col >= preedit->column &&
                static_cast<size_t>(col - preedit->column) < preedit->cells.size();
            auto cell = composing ? preedit->cells[col - preedit->column] : screen->cell(row, col);
            if (preview) prediction.apply(col, cell);
            if (preedit && cell.width == 2 && col + 1 == preedit->column)
            {
                // A wide glyph underneath must not consume the first preedit column.
                cell.width = 1;
                cell.chars[0] = L' ';
                cell.chars[1] = 0;
            }
            if (!cell.width)
            {
                flush();
                ++col;
                continue;
            }
            const int width = std::clamp(static_cast<int>(cell.width), 1, cols - col);
            const bool selected = !composing && (interaction->selected(row, col) ||
                (width > 1 && interaction->selected(row, col + 1)));
            auto paint = style(cell, selected);
            if (!selected && !composing && interaction->searchHit(row, col))
            {
                paint.bg = appearance.dark ? RGB(113, 80, 18) : RGB(255, 226, 123);
                paint.fg = appearance.dark ? RGB(255, 255, 255) : RGB(0, 0, 0);
                if (cell.attrs.conceal) paint.fg = paint.bg;
            }
            if (!composing && interaction->linkHovered(row, col)) paint.underline = 1;
            const uint32_t base = cell.chars[0];
            const auto& primary = fonts[paint.font];
            if (width == 1 && base < 0x7f && cell.chars[1] == 0 &&
                (base < 0x20 || (primary.handle && (primary.printableAscii || primary.covers(base)))))
            {
                if (count && (!(paint == runStyle) || count == run.size())) flush();
                if (!count)
                {
                    runStart = col;
                    runStyle = paint;
                }
                run[count++] = cell.chars[0] < 0x20 ? L' ' : static_cast<wchar_t>(cell.chars[0]);
            }
            else
            {
                flush();
                const auto glyph = screen->glyph(cell);
                wchar_t local[VTERM_MAX_CHARS_PER_CELL * 2]{};
                std::wstring expanded;
                if (glyph.size > VTERM_MAX_CHARS_PER_CELL) expanded.resize(glyph.size * 2);
                auto* text = expanded.empty() ? local : expanded.data();
                size_t length = 0;
                for (auto cp : glyph)
                    length += appendGlyph(cp, text + length);
                drawText(dc, {x(col), y, x(col + width), y + cellHeight},
                    paint, text, static_cast<UINT>(length), nullptr,
                    glyphFont(dc, paint.font, glyph, {text, length}, width * cellWidth));
            }
            col += width;
        }
        flush();
    }

    void paintScreen(HDC dc, const RECT& dirty, const RECT& client)
    {
        if (!ready || !screen || !interaction || failed)
        {
            fill(dc, dirty, appearance.background);
            if (failed)
            {
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, appearance.foreground);
                SelectObject(dc, font());
                RECT status = client;
                InflateRect(&status, -12, -12);
                DrawTextW(dc, L"Could not display this terminal. Close the tab and open a new one.",
                    -1, &status, DT_NOPREFIX | DT_WORDBREAK);
            }
            return;
        }

        if (systemFonts) systemFonts->beginFrame(static_cast<size_t>(screen->rows()) * screen->cols());
        SetTextAlign(dc, TA_LEFT | TA_BASELINE | TA_NOUPDATECP);
        VTermColor defaultBackground{};
        defaultBackground.type = VTERM_COLOR_DEFAULT_BG;
        fill(dc, dirty, screen->color(defaultBackground));
        RECT gridDirty{};
        if (!IntersectRect(&gridDirty, &dirty, &grid)) return;
        if (IntersectClipRect(dc, gridDirty.left, gridDirty.top, gridDirty.right, gridDirty.bottom) == ERROR)
            return;
        const int topRow = firstRow();
        const int first = static_cast<int>(gridDirty.top - grid.top) / cellHeight;
        const int last = (std::min)(screen->rows(), static_cast<int>(gridDirty.bottom - grid.top - 1) / cellHeight + 1);
        // Both previews use normal fonts and colors without changing copy or scrollback.
        const bool live = focused && topRow == screen->history();
        const auto* preedit = live ? interaction->preedit() : nullptr;
        const int previewRow = live && !preedit && prediction.visible() ? static_cast<int>(screen->cursor().y) : -1;
        for (int row = first; row < last; ++row)
            paintRow(dc, topRow + row, static_cast<int>(grid.top) + row * cellHeight, gridDirty,
                row == previewRow, preedit && row == preedit->row ? preedit : nullptr);

        if (!focused && topRow == screen->history() && screen->cursorVisible())
        {
            const auto cursor = screen->cursor();
            if (cursor.x >= 0 && cursor.x < screen->cols() && cursor.y >= 0 && cursor.y < screen->rows())
            {
                const LONG x = grid.left + cursor.x * cellWidth;
                const LONG y = grid.top + cursor.y * cellHeight;
                RECT outline{x, y, x + cellWidth, y + cellHeight};
                VTermColor foreground{};
                foreground.type = VTERM_COLOR_DEFAULT_FG;
                SetDCBrushColor(dc, screen->color(foreground));
                FrameRect(dc, &outline, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
    }

    void paint(HWND window)
    {
        PAINTSTRUCT ps{};
        const HDC target = BeginPaint(window, &ps);
        if (!target) return;
        struct End
        {
            HWND window;
            PAINTSTRUCT& ps;
            ~End() { EndPaint(window, &ps); }
        } end{window, ps};
        RECT client{};
        if (!showing() || IsRectEmpty(&ps.rcPaint) || !GetClientRect(window, &client)) return;

        bool buffered = buffer.prepare(target, static_cast<int>(client.right), static_cast<int>(client.bottom));
        HDC render = buffered ? buffer.dc : target;
        int saved = SaveDC(render);
        if (buffered && !saved)
        {
            // Never leave the inset clip selected in the reusable back buffer.
            buffered = false;
            render = target;
            saved = SaveDC(render);
        }
        {
            struct Restore
            {
                HDC dc;
                int saved;
                ~Restore() { if (saved) RestoreDC(dc, saved); }
            } restore{render, saved};
            if (saved) IntersectClipRect(render, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right, ps.rcPaint.bottom);
            paintScreen(render, ps.rcPaint, client);
        }
        if (buffered && !BitBlt(target, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left,
            ps.rcPaint.bottom - ps.rcPaint.top, render, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY))
            return;

        lastPaint = GetTickCount64();
        if (diagnostics && ready && !failed)
        {
            diagnostics->paintCount.add(1);
            diagnostics->lastPaintTick.tick();
        }
    }

    void fail(DWORD error = 0) noexcept
    {
        if (std::exchange(failed, true) || terminating) return;
        ready = false;
        processing = false;
        queued.clear();
        stopPrediction();
        destroyCaret();
        if (hwnd) KillTimer(hwnd, outputTimer);
        if (diagnostics)
        {
            if (error) diagnostics->postError.set(error);
            diagnostics->ready.set(0);
            diagnostics->focused.set(0);
            diagnostics->outstanding.set(0);
            diagnostics->failed.set(1);
        }
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
        try
        {
            if (auto callback = std::move(events.failed)) callback();
        }
        catch (...) {}
    }

    void teardown()
    {
        terminating = true;
        events = {};
        diagnostics.reset();
        stopPrediction();
        if (hwnd) KillTimer(hwnd, outputTimer);
        destroyCaret();
        queued.clear();
        buffer.reset();
    }

    void shutdown()
    {
        teardown();
        if (hwnd) DestroyWindow(hwnd);
    }
};

TerminalView::TerminalView(HWND parent, const TerminalAppearance& appearance, bool copyOnSelect,
    bool middlePaste, ViewEvents events, std::shared_ptr<PaneDiagnosticCounters> diagnostics) :
    _state(std::make_shared<State>(appearance, copyOnSelect, middlePaste,
        std::move(events), std::move(diagnostics)))
{
    _state->create(parent);
}

TerminalView::~TerminalView()
{
    _state->shutdown();
}

HWND TerminalView::window() const
{
    return _state->hwnd;
}

std::wstring TerminalView::directory() const
{
    return _state->screen ? _state->screen->directory() : std::wstring{};
}

void TerminalView::focus()
{
    const auto state = _state;
    if (state->showing()) SetFocus(state->hwnd);
}

void TerminalView::visible(bool show)
{
    const auto state = _state;
    state->show(show);
}

void TerminalView::theme(const TerminalAppearance& appearance)
{
    const auto state = _state;
    try
    {
        state->changeTheme(appearance);
    }
    catch (...)
    {
        state->fail();
    }
}

void TerminalView::setTypeahead(bool enabled, int latencyThresholdMs)
{
    const auto state = _state;
    if (!enabled) state->stopPrediction();
    state->typeaheadEnabled = enabled;
    const bool wasVisible = state->prediction.visible();
    state->prediction.configure(latencyThresholdMs);
    if (wasVisible || state->prediction.visible()) state->repaintInputLine();
}

void TerminalView::write(std::string_view utf8)
{
    const auto state = _state;
    try
    {
        state->queue(utf8);
    }
    catch (...)
    {
        state->fail();
    }
}

bool TerminalView::translate(MSG& message)
{
    const auto state = _state;
    return state->translate(message);
}
}
