// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
// RPC headers define "small" as a macro. libvterm uses it as a cell attribute.
#ifdef small
#undef small
#endif
#include <vterm.h>

namespace terminal
{
struct TerminalAppearance;

// Borrowed until the screen changes or the supplied cell goes out of scope.
struct TerminalGlyph
{
    const uint32_t* data;
    size_t size;
    const uint32_t* begin() const { return data; }
    const uint32_t* end() const { return data + size; }
};

// Rows are absolute within the retained buffer. The live screen starts at
// history(). A width of zero denotes the second half of a wide glyph.
class TerminalScreen
{
public:
    using Output = std::function<void(std::string)>;
    TerminalScreen(int cols, int rows, const TerminalAppearance& appearance, Output output);
    ~TerminalScreen();
    void copyState(const TerminalScreen& source);
    void resize(int cols, int rows);
    std::wstring hyperlink(int row, int col) const;
    const std::wstring& directory() const;
    void theme(const TerminalAppearance& appearance);
    // Only live, focused output can request a clipboard write. Snapshots
    // and replay never carry clipboard requests into another view.
    std::wstring write(std::string_view bytes, bool allowClipboard = false);
    int cols() const;
    int rows() const;
    int history() const;
    long long discarded() const;
    bool wrapped(int row) const;
    bool alternate() const;
    bool mouseEnabled() const;
    bool cursorVisible() const;
    bool concealed() const;
    // Incrementing generation and low bit indicating OSC 133/633 prompt end.
    unsigned long long promptMarker() const;
    POINT cursor() const; // x column and y live row, zero-based
    VTermScreenCell cell(int row, int col) const;
    TerminalGlyph glyph(const VTermScreenCell& value) const;
    COLORREF color(VTermColor value) const;
    // Row text in UTF-16. Optional map associates each UTF-16 code unit
    // with its display column and includes an end-of-line sentinel.
    std::wstring text(int row, std::vector<int>* columns = nullptr) const;
    void key(VTermKey key, VTermModifier mods);
    void character(unsigned codepoint, VTermModifier mods);
    void paste(std::string_view utf8);
    void mouse(int row, int col, VTermModifier mods); // live coordinates
    void button(int button, bool down, VTermModifier mods);
    void focus(bool active);
private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
}
