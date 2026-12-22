#pragma once

#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace terminal
{
struct PaneDiagnosticCounters;
class TerminalView;
struct TerminalAppearance;

enum class TabCommand { New, Close };

struct ViewEvents
{
    std::function<void(std::string)> input;
    std::function<void(std::string)> reply;
    std::function<void(int, int)> resize;
    std::function<void()> ready;
    std::function<TerminalView*()> cloneSource;
    std::function<void(const std::wstring&, int, int)> openFile;
    std::wstring directory;
    bool remote = false;
    std::function<void()> drained;
    std::function<void()> focused;
    std::function<void()> failed;
    std::function<void(int)> zoom;
    std::function<std::wstring(TabCommand)> tabShortcut;
    std::function<void(TabCommand)> tabCommand;
};

class TerminalView
{
public:
    TerminalView(HWND parent, const TerminalAppearance& appearance, bool copyOnSelect, bool middlePaste,
        ViewEvents events, std::shared_ptr<PaneDiagnosticCounters> diagnostics);
    ~TerminalView();

    TerminalView(const TerminalView&) = delete;
    TerminalView& operator=(const TerminalView&) = delete;

    HWND window() const;
    std::wstring directory() const;
    void focus();
    void visible(bool show);
    void theme(const TerminalAppearance& appearance);
    void setTypeahead(bool enabled, int latencyThresholdMs);
    void write(std::string_view utf8);
    bool translate(MSG& message);

private:
    struct State;
    std::shared_ptr<State> _state;
};
}
