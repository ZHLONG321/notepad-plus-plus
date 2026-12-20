// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "TerminalScreen.h"

namespace terminal
{
// Temporary visual echo only. No predicted cell goes into scrollback,
// selection, the input stream, or the diagnostic record.
class TerminalPrediction
{
    unsigned long long _marker = 0;
    bool _prompt = false;
    bool _slow = false;
    POINT _cursor{};
    ULONGLONG _since = 0;
    std::wstring _pending;

public:
    void stop()
    {
        _prompt = _slow = false;
        _pending.clear();
    }

    bool pending() const { return !_pending.empty(); }
    std::wstring_view text() const
    {
        return _slow ? std::wstring_view(_pending) : std::wstring_view();
    }

    void input(const TerminalScreen& screen, std::string_view bytes)
    {
        if (!_prompt) return;
        const auto pos = screen.cursor();
        if (screen.alternate() || !screen.cursorVisible() || bytes.size() != 1 ||
            bytes[0] < ' ' || bytes[0] > '~' ||
            pos.x + static_cast<int>(_pending.size()) + 1 >= screen.cols() ||
            (pending() && (pos.x != _cursor.x || pos.y != _cursor.y))) {
            stop();
            return;
        }
        if (!pending()) {
            _since = GetTickCount64();
            _cursor = pos;
        }
        _pending.push_back(static_cast<wchar_t>(bytes[0]));
    }

    void output(const TerminalScreen& screen)
    {
        // Only the prompt-end marker permits a new trial. Suppress the trial
        // itself until this prompt has actually echoed printable input.
        const auto marker = screen.promptMarker();
        if (marker != _marker) {
            stop();
            _marker = marker;
            _prompt = (marker & 1) && !screen.alternate();
            return;
        }
        if (!_prompt) return;
        if (screen.alternate() || !screen.cursorVisible()) {
            stop();
            return;
        }
        if (!pending()) {
            // After confirmation, unsolicited output could be a password
            // prompt or a new application. Require fresh shell integration.
            if (_slow) stop();
            return;
        }
        const auto pos = screen.cursor();
        const int advanced = pos.x - _cursor.x;
        if (pos.y != _cursor.y || advanced <= 0 || advanced > static_cast<int>(_pending.size())) {
            stop();
            return;
        }
        for (int i = 0; i < advanced; ++i) {
            const auto cell = screen.cell(screen.history() + pos.y, _cursor.x + i);
            if (cell.width != 1 || cell.chars[0] != static_cast<unsigned>(_pending[i])) {
                stop();
                return;
            }
        }
        if (GetTickCount64() - _since >= 50) _slow = true;
        _pending.erase(0, static_cast<size_t>(advanced));
        _cursor = pos;
    }
};
}
