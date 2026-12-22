// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "TerminalScreen.h"
#include <dwrite_2.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <string_view>
#include <vector>

namespace terminal
{
// Joiners and variation selectors modify their neighbours. They don't need a
// standalone glyph, but must stay in the UTF-16 text passed to the shaper.
inline bool glyphModifier(uint32_t cp)
{
    return cp == 0x200c || cp == 0x200d || (cp >= 0xfe00 && cp <= 0xfe0f) ||
        (cp >= 0xe0100 && cp <= 0xe01ef);
}

class TerminalFontFallback
{
    template<typename T> using Ptr = Microsoft::WRL::ComPtr<T>;

    class TextSource final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDWriteTextAnalysisSource>
    {
        std::wstring_view text;
        wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};

    public:
        explicit TextSource(std::wstring_view input) : text(input)
        {
            GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH);
        }

        HRESULT STDMETHODCALLTYPE GetTextAtPosition(UINT32 pos, const WCHAR** str, UINT32* length) override
        {
            *str = pos < text.size() ? text.data() + pos : nullptr;
            *length = pos < text.size() ? static_cast<UINT32>(text.size()) - pos : 0;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetTextBeforePosition(UINT32 pos, const WCHAR** str, UINT32* length) override
        {
            *str = pos && pos <= text.size() ? text.data() : nullptr;
            *length = *str ? pos : 0;
            return S_OK;
        }
        DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() override
        {
            return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
        }
        HRESULT STDMETHODCALLTYPE GetLocaleName(UINT32 pos, UINT32* length, const WCHAR** name) override
        {
            *length = pos < text.size() ? static_cast<UINT32>(text.size()) - pos : 0;
            *name = locale;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetNumberSubstitution(UINT32 pos, UINT32* length, IDWriteNumberSubstitution** sub) override
        {
            *length = pos < text.size() ? static_cast<UINT32>(text.size()) - pos : 0;
            *sub = nullptr;
            return S_OK;
        }
    };

    using Cell = std::array<uint32_t, VTERM_MAX_CHARS_PER_CELL>;
    struct Face
    {
        Ptr<IDWriteFont> font;
        LOGFONTW description{};
        HFONT handle = nullptr;
        ~Face() { if (handle) DeleteObject(handle); }
    };

    Ptr<IDWriteFactory> factory;
    Ptr<IDWriteGdiInterop> interop;
    Ptr<IDWriteFontFallback> system;
    Ptr<IDWriteFontCollection> collection;
    std::vector<std::unique_ptr<Face>> faces;
    // The same code point can occur in different styles and cell widths.
    using Key = std::pair<unsigned, Cell>;
    std::map<Key, HFONT> matches;
    int height;
    BYTE quality;

    static bool covers(IDWriteFont* font, const Cell& cell)
    {
        for (auto cp : cell)
        {
            if (!cp) break;
            if (glyphModifier(cp)) continue;
            BOOL exists = FALSE;
            if (FAILED(font->HasCharacter(cp, &exists)) || !exists) return false;
        }
        return true;
    }

    HFONT realize(HDC dc, IDWriteFont* font, float scale, int pixels, std::wstring_view text)
    {
        LOGFONTW lf{};
        BOOL systemFont = FALSE;
        if (FAILED(interop->ConvertFontToLOGFONT(font, &lf, &systemFont))) return nullptr;
        lf.lfHeight = -(std::max)(1, static_cast<int>(-height * scale + 0.5f));
        lf.lfWidth = 0;
        lf.lfQuality = quality;
        // A proportional fallback glyph must not overlap the next terminal
        // column. Adjust just this face, never the grid or the PTY dimensions.
        auto acquire = [&]() -> HFONT {
            for (const auto& face : faces)
            {
                const auto& old = face->description;
                if (old.lfHeight == lf.lfHeight && old.lfWidth == lf.lfWidth &&
                    old.lfItalic == lf.lfItalic && old.lfWeight == lf.lfWeight &&
                    !_wcsicmp(old.lfFaceName, lf.lfFaceName))
                    return face->handle;
            }
            auto entry = std::make_unique<Face>();
            entry->font = font;
            entry->description = lf;
            const auto handle = entry->handle = CreateFontIndirectW(&lf);
            if (handle) faces.push_back(std::move(entry));
            return handle;
        };
        const auto handle = acquire();
        if (!handle) return nullptr;
        const auto old = SelectObject(dc, handle);
        if (!old || old == HGDI_ERROR) return nullptr;
        SIZE extent{};
        TEXTMETRICW metrics{};
        if (GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent) &&
            extent.cx > pixels && GetTextMetricsW(dc, &metrics))
            lf.lfWidth = (std::max)(1, MulDiv(metrics.tmAveCharWidth, pixels, extent.cx));
        SelectObject(dc, old);
        if (lf.lfWidth)
            if (const auto fitted = acquire()) return fitted;
        return handle;
    }

    HFONT lookup(HDC dc, const Cell& cell, std::wstring_view text, unsigned style, int pixels)
    {
        const auto weight = (style & 1) ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        const auto slant = (style & 2) ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
        const auto suitable = [&](IDWriteFont* font) {
            return font && !(font->GetSimulations() & DWRITE_FONT_SIMULATIONS_BOLD) &&
                (!(style & 1) || font->GetWeight() >= DWRITE_FONT_WEIGHT_SEMI_BOLD) && covers(font, cell);
        };

        if (system)
        {
            const auto source = Microsoft::WRL::Make<TextSource>(text);
            Ptr<IDWriteFont> mapped;
            UINT32 length = 0;
            FLOAT scale = 1;
            if (source && SUCCEEDED(system->MapCharacters(source.Get(), 0, static_cast<UINT32>(text.size()),
                nullptr, nullptr, weight, slant, DWRITE_FONT_STRETCH_NORMAL, &length, &mapped, &scale)) &&
                length == text.size() && suitable(mapped.Get()))
                if (auto h = realize(dc, mapped.Get(), scale, pixels, text)) return h;
        }

        // DirectWrite's standard mappings can omit private-use terminal icons.
        for (const auto& entry : faces)
        {
            auto* font = entry->font.Get();
            if (entry->description.lfWidth || font->GetStyle() != slant ||
                ((font->GetWeight() >= DWRITE_FONT_WEIGHT_SEMI_BOLD) != ((style & 1) != 0))) continue;
            if (suitable(font)) return realize(dc, font, 1, pixels, text);
        }
        if (!collection && FAILED(factory->GetSystemFontCollection(&collection, FALSE))) return nullptr;
        const UINT32 count = collection->GetFontFamilyCount();
        for (UINT32 i = 0; i < count; ++i)
        {
            Ptr<IDWriteFontFamily> family;
            Ptr<IDWriteFont> candidate;
            if (SUCCEEDED(collection->GetFontFamily(i, &family)) &&
                SUCCEEDED(family->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, slant, &candidate)) &&
                suitable(candidate.Get()))
                if (auto h = realize(dc, candidate.Get(), 1, pixels, text)) return h;
        }
        return nullptr;
    }

public:
    TerminalFontFallback(IDWriteFactory* shared, IDWriteGdiInterop* bridge, int fontHeight, BYTE fontQuality) :
        factory(shared), interop(bridge), height(fontHeight), quality(fontQuality)
    {
        Ptr<IDWriteFactory2> modern;
        if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&modern))))
            modern->GetSystemFontFallback(&system);
    }

    void beginFrame(size_t screenCells)
    {
        // Limit retained keys for long streams of unrelated Unicode text.
        if (matches.size() > screenCells) matches.clear();
    }

    HFONT find(HDC dc, const uint32_t (&chars)[VTERM_MAX_CHARS_PER_CELL], std::wstring_view text,
        unsigned style, int pixels)
    {
        Key key{};
        key.first = static_cast<unsigned>(pixels) * 4u + style;
        for (size_t i = 0; i < key.second.size() && chars[i]; ++i) key.second[i] = chars[i];
        const auto [it, inserted] = matches.try_emplace(key, nullptr);
        if (inserted)
        {
            it->second = lookup(dc, key.second, text, style, pixels);
            if (!it->second && (style & 1))
                it->second = lookup(dc, key.second, text, style & ~1u, pixels);
        }
        return it->second;
    }
};
}
