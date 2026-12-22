"""Read live Notepad++ Terminal counters from the current Windows desktop."""
import argparse
import ctypes
from ctypes import wintypes
import json
import struct
import sys


FILE_MAP_READ = 0x0004
HWND_MESSAGE = wintypes.HWND(-3)
ERROR_FILE_NOT_FOUND = 2
ERROR_ACCESS_DENIED = 5
ERROR_INVALID_WINDOW_HANDLE = 1400

VERSION = 3
PTY_FIELDS = (
    "childPid", "phase", "phaseTick", "exited", "exitCode", "cancelled",
    "inputAcceptedBytes", "inputQueuedBytes", "writePendingTick", "writtenBytes",
    "lastWriteTick", "writeError", "readBytes", "lastReadTick", "readError",
    "outputQueuedBytes", "outputBlocked", "takenBytes", "lastTakenTick", "posts",
    "lastPostTick", "postFailures", "postError", "postErrorTick", "startError",
)
PANE_FIELDS = (
    "present", "group", "visible", "ready", "focused", "focusTick", "lastInputTick",
    "inputBytes", "sentBatches", "sentBytes", "lastSendTick", "ackedBatches",
    "lastAckTick", "outstanding", "failed", "paintCount",
    "lastPaintTick", "resizeCount", "lastResizeTick", "postError",
)
SESSION_RECORD = struct.Struct(f"<{7 + len(PTY_FIELDS)}q")
PANE_RECORD = struct.Struct(f"<{3 + len(PANE_FIELDS)}q")
PHASES = (
    "not started", "starting", "running", "closing console",
    "joining reader", "joining writer", "completed",
)


def api(dll, name, result, *arguments):
    function = getattr(dll, name)
    function.restype = result
    function.argtypes = arguments
    return function


def age(now, tick):
    return max(0, now - tick) if tick else None


def counters(names, values, now, flags):
    result = {}
    for name, value in zip(names, values):
        if name.endswith("Tick"):
            result[name[:-4] + "AgeMs"] = age(now, value)
        else:
            result[name] = bool(value) if name in flags else value
    return result


def decode_session(data, now, pid, receiver):
    version, size, started, owner, ssh, dispatches, last_dispatch, *values = SESSION_RECORD.unpack(data)
    if not version:
        return None
    if (version, size) != (VERSION, SESSION_RECORD.size):
        raise ValueError(f"Unexpected Terminal session record version {version} and size {size}.")

    pty = counters(PTY_FIELDS, values, now, ("exited", "cancelled", "outputBlocked"))
    phase = pty["phase"]
    pty["phase"] = PHASES[phase] if 0 <= phase < len(PHASES) else f"unknown ({phase})"
    if not pty["exited"]:
        pty.pop("exitCode")

    return owner, {
        "pid": pid,
        "sessionId": f"{started}:{receiver}",
        "ssh": bool(ssh),
        "startedAgeMs": age(now, started),
        "dispatches": dispatches,
        "lastDispatchAgeMs": age(now, last_dispatch),
        "pty": pty,
        "panes": [],
    }


def decode_pane(data, now, pane_id):
    version, size, receiver, present, *values = PANE_RECORD.unpack(data)
    if not version or not present:
        return None
    if (version, size) != (VERSION, PANE_RECORD.size):
        raise ValueError(f"Unexpected Terminal pane record version {version} and size {size}.")

    pane = counters(PANE_FIELDS[1:], values, now, ("visible", "ready", "focused", "failed"))
    group = pane.pop("group")
    side = {-1: "bottom", 0: "main", 1: "secondary"}.get(group, "nested" if group >= 2 else "unknown")
    return receiver, {"paneId": pane_id, "side": side, "groupId": group if group >= 0 else None, **pane}


def snapshot(pid_filter):
    user32 = ctypes.WinDLL("user32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    find_window = api(user32, "FindWindowExW", wintypes.HWND,
                      wintypes.HWND, wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR)
    window_pid = api(user32, "GetWindowThreadProcessId", wintypes.DWORD,
                     wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    enum_children = api(user32, "EnumChildWindows", wintypes.BOOL,
                        wintypes.HWND, callback_type, wintypes.LPARAM)
    class_name = api(user32, "GetClassNameW", ctypes.c_int, wintypes.HWND, wintypes.LPWSTR, ctypes.c_int)
    open_mapping = api(kernel32, "OpenFileMappingW", wintypes.HANDLE,
                       wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR)
    map_view = api(kernel32, "MapViewOfFile", ctypes.c_void_p, wintypes.HANDLE,
                   wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, ctypes.c_size_t)
    unmap = api(kernel32, "UnmapViewOfFile", wintypes.BOOL, ctypes.c_void_p)
    close = api(kernel32, "CloseHandle", wintypes.BOOL, wintypes.HANDLE)
    tick_count = api(kernel32, "GetTickCount64", ctypes.c_uint64)

    errors = []

    def read_record(name, layout, identity):
        mapping = open_mapping(FILE_MAP_READ, False, name)
        if not mapping:
            error = ctypes.get_last_error()
            if error != ERROR_FILE_NOT_FOUND:
                result = {**identity, "operation": "OpenFileMappingW", "winError": error}
                if error == ERROR_ACCESS_DENIED:
                    result["message"] = "Access denied while opening Terminal counters."
                errors.append(result)
            return None
        try:
            view = map_view(mapping, FILE_MAP_READ, 0, 0, layout.size)
            if not view:
                errors.append({**identity, "operation": "MapViewOfFile", "winError": ctypes.get_last_error()})
                return None
            try:
                return ctypes.string_at(view, layout.size)
            finally:
                if not unmap(view):
                    errors.append({**identity, "operation": "UnmapViewOfFile", "winError": ctypes.get_last_error()})
        finally:
            if not close(mapping):
                errors.append({**identity, "operation": "CloseHandle", "winError": ctypes.get_last_error()})

    sessions = {}
    owners = set()
    seen = set()
    now = tick_count()
    previous = None
    while True:
        ctypes.set_last_error(0)
        hwnd = find_window(HWND_MESSAGE, previous, "Static", None)
        if not hwnd:
            error = ctypes.get_last_error()
            if error and error != ERROR_INVALID_WINDOW_HANDLE:
                errors.append({"operation": "FindWindowExW", "winError": error})
            break
        if hwnd in seen:
            break
        seen.add(hwnd)
        previous = hwnd

        pid = wintypes.DWORD()
        if not window_pid(hwnd, ctypes.byref(pid)) or (pid_filter is not None and pid.value != pid_filter):
            continue
        receiver = hwnd & 0xffffffff
        identity = {"pid": pid.value, "receiver": receiver}
        name = f"Local\\Npp.Terminal.v{VERSION}.{pid.value}.{receiver}"
        data = read_record(name, SESSION_RECORD, identity)
        if data is None:
            continue
        try:
            decoded = decode_session(data, now, pid.value, receiver)
        except ValueError as error:
            errors.append({**identity, "operation": "decode", "message": str(error)})
            continue
        if decoded is not None:
            owner, session = decoded
            sessions[pid.value, receiver] = owner, session
            owners.add((pid.value, owner))

    for pid, owner in owners:
        actual_pid = wintypes.DWORD()
        if not window_pid(owner, ctypes.byref(actual_pid)) or actual_pid.value != pid:
            continue
        children = []

        @callback_type
        def collect_child(hwnd, _):
            children.append(hwnd)
            return True

        enum_children(owner, collect_child, 0)
        name_buffer = ctypes.create_unicode_buffer(16)
        for hwnd in children:
            if not class_name(hwnd, name_buffer, len(name_buffer)) or name_buffer.value.casefold() != "static":
                continue
            pane_id = hwnd & 0xffffffff
            identity = {"pid": pid, "paneId": pane_id}
            name = f"Local\\Npp.Terminal.Pane.v{VERSION}.{pid}.{pane_id}"
            data = read_record(name, PANE_RECORD, identity)
            if data is None:
                continue
            try:
                decoded = decode_pane(data, now, pane_id)
            except ValueError as error:
                errors.append({**identity, "operation": "decode", "message": str(error)})
                continue
            if decoded is not None:
                receiver, pane = decoded
                session = sessions.get((pid, receiver))
                if session is not None and session[0] == owner:
                    session[1]["panes"].append(pane)

    result = []
    for _, session in sessions.values():
        session["panes"].sort(key=lambda pane: (pane["groupId"] is None, pane["groupId"], pane["paneId"]))
        result.append(session)
    return result, errors


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--pid", type=int, help="Only show sessions in this Notepad++ process.")
    args = parser.parse_args()
    if args.pid is not None and not 0 < args.pid <= 0xffffffff:
        parser.error("--pid must be a positive Windows process ID")

    if sys.platform != "win32":
        print(json.dumps({"version": VERSION, "sessions": [], "errors": [], "message": "This reader requires Windows."}))
        return 1

    sessions, errors = snapshot(args.pid)
    result = {"version": VERSION, "sessions": sessions, "errors": errors}
    if not sessions:
        scope = "on this desktop" if args.pid is None else f"for PID {args.pid} on this desktop"
        result["message"] = f"No readable Terminal sessions {scope}. See errors." if errors else f"No active Terminal sessions {scope}."
    print(json.dumps(result, indent=2))
    return 1 if errors else 0


if __name__ == "__main__":
    raise SystemExit(main())
