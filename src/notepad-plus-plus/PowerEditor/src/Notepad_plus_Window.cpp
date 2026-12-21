// This file is part of Notepad++ project
// Copyright (C)2021 Don HO <don.h@free.fr>

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// at your option any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.


#include <time.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include "Notepad_plus_Window.h"
#include "NppDarkMode.h"
#include "StartupNoActivate.h"
#include "StartupInputProfileProbe.h"
#include <algorithm>

const TCHAR Notepad_plus_Window::_className[32] = TEXT("Notepad++");
HWND Notepad_plus_Window::gNppHWND = NULL;



#include "StartupTrace.h"

void Notepad_plus_Window::init(HINSTANCE hInst, HWND parent, const TCHAR *cmdLine, CmdLineParams *cmdLineParams)
{
	startupTrace("window.init.begin");
	startupTrace("begin", L"window.noActivateSetup");
	StartupNoActivate::setBackgroundMode(cmdLineParams->_noActivate);
	bool guardInitialWindow = true;
#if defined(NPP_STARTUP_GUARD_PROBE)
	// Diagnostic foreground comparison only; background launches keep protection.
	wchar_t skipGuard[2] = {};
	if (!cmdLineParams->_noActivate &&
		::GetEnvironmentVariableW(L"NPP_STARTUP_SKIP_INITIAL_GUARD", skipGuard, 2) == 1 && skipGuard[0] == L'1')
		guardInitialWindow = false;
#endif
	StartupNoActivate noActivate(guardInitialWindow);
	startupTrace("end", L"window.noActivateSetup");
	recordRejectedStartupTextServicesExperiment();
	_startupNoActivate = cmdLineParams->_noActivate;
	time_t timestampBegin = 0;
	if (cmdLineParams->_showLoadingTime)
		timestampBegin = time(NULL);

	startupTrace("begin", L"window.registerClass");
	Window::init(hInst, parent);
	WNDCLASS nppClass;

	nppClass.style = CS_BYTEALIGNWINDOW | CS_DBLCLKS;
	nppClass.lpfnWndProc = Notepad_plus_Proc;
	nppClass.cbClsExtra = 0;
	nppClass.cbWndExtra = 0;
	nppClass.hInstance = _hInst;
	nppClass.hIcon = ::LoadIcon(hInst, MAKEINTRESOURCE(IDI_M30ICON));
	nppClass.hCursor = ::LoadCursor(NULL, IDC_ARROW);
	// Theme brushes can be recreated when custom colors change. Keep a stable
	// class brush; WM_ERASEBKGND obtains the current dark brush when painting.
	nppClass.hbrBackground = ::GetSysColorBrush(COLOR_MENU);
	nppClass.lpszMenuName = MAKEINTRESOURCE(IDR_M30_MENU);
	nppClass.lpszClassName = _className;

	_isPrelaunch = cmdLineParams->_isPreLaunch;

	if (!::RegisterClass(&nppClass))
	{
		throw std::runtime_error("Notepad_plus_Window::init : RegisterClass() function failed");
	}

	startupTrace("end", L"window.registerClass");
	NppParameters& nppParams = NppParameters::getInstance();
	NppGUI & nppGUI = nppParams.getNppGUI();
	if (cmdLineParams->_simpleMode)
		nppGUI._simpleMode = true;
	_startupParams = *cmdLineParams;
	_notepad_plus_plus_core._startupNoTab = cmdLineParams->_isNoTab;
	_startupCommandLine = cmdLine ? cmdLine : TEXT("");
	_startupTimestamp = timestampBegin;
	_editorFirstStartup = nppGUI._simpleMode && !_isPrelaunch &&
		!nppParams.doFunctionListExport() && !nppParams.doPrintAndExit();

	if (cmdLineParams->_isNoPlugin)
		_notepad_plus_plus_core._pluginsManager.disable();

	nppGUI._isCmdlineNosessionActivated = cmdLineParams->_isNoSession;

	_hIconAbsent = ::LoadIcon(hInst, MAKEINTRESOURCE(IDI_ICONABSENT));

	startupTrace("begin", L"window.createWindow");
	_hSelf = ::CreateWindowEx(
		WS_EX_ACCEPTFILES | (_notepad_plus_plus_core._nativeLangSpeaker.isRTL()?WS_EX_LAYOUTRTL:0),
		_className,
		TEXT("Notepad++"),
		(WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN |
			(nppGUI._isMaximized && (cmdLineParams->_noActivate || !cmdLineParams->isPointValid()) ? WS_MAXIMIZE : 0)),
		// CreateWindowEx bug : set all 0 to walk around the pb
		0, 0, 0, 0,
		_hParent, nullptr, _hInst,
		(LPVOID) this); // pass the ptr of this instantiated object
        // for retrieve it in Notepad_plus_Proc from
        // the CREATESTRUCT.lpCreateParams afterward.

	if (NULL == _hSelf)
		throw std::runtime_error("Notepad_plus_Window::init : CreateWindowEx() function return null");


	startupTrace("end", L"window.createWindow");
	startupTrace("window.created");

	gNppHWND = _hSelf;

	startupTrace("begin", L"window.initialPlacement");
	if (cmdLineParams->isPointValid())
	{
		::MoveWindow(_hSelf, cmdLineParams->_point.x, cmdLineParams->_point.y, nppGUI._appPos.right, nppGUI._appPos.bottom, TRUE);
	}
	else
	{
		WINDOWPLACEMENT posInfo;
	    posInfo.length = sizeof(WINDOWPLACEMENT);
		posInfo.flags = 0;
		if (_isPrelaunch)
			posInfo.showCmd = SW_HIDE;
		else
			posInfo.showCmd = SW_HIDE; // Size the hidden window before restoring its contents.

		posInfo.ptMinPosition.x = (LONG)-1;
		posInfo.ptMinPosition.y = (LONG)-1;
		posInfo.ptMaxPosition.x = (LONG)-1;
		posInfo.ptMaxPosition.y = (LONG)-1;
		posInfo.rcNormalPosition.left   = nppGUI._appPos.left;
		posInfo.rcNormalPosition.top    = nppGUI._appPos.top;
		posInfo.rcNormalPosition.bottom = nppGUI._appPos.top + nppGUI._appPos.bottom;
		posInfo.rcNormalPosition.right  = nppGUI._appPos.left + nppGUI._appPos.right;

		//SetWindowPlacement will take care of situations, where saved position was in no longer available monitor
		::SetWindowPlacement(_hSelf,&posInfo);
	}

	startupTrace("end", L"window.initialPlacement");
	if (_editorFirstStartup && _notepad_plus_plus_core.prepareStartupDocument(cmdLine, *cmdLineParams))
	{
		if (!cmdLineParams->_noActivate)
		{
			StartupTraceScope trace(L"window.noActivateFinish");
			noActivate.finish();
		}
		presentStartupWindow(true);
		_lastInputTick = ::GetTickCount();
		_startupTimer = reinterpret_cast<UINT_PTR>(this) + 1;
		if (::SetTimer(_hSelf, _startupTimer, 25, nullptr))
			return;
		_startupTimer = 0;
	}
	// The full UI already exists after WM_CREATE. Publish saved tab labels
	// before reading files, creating plugin views or running READY handlers.
	const auto& session = nppParams.getSession();
	if (!_editorFirstStartup && !_isPrelaunch && !nppParams.doFunctionListExport() &&
		!nppParams.doPrintAndExit() && nppGUI._rememberLastSession &&
		!cmdLineParams->_isNoSession && (session.nbMainFiles() || session.nbSubFiles()))
	{
		finishStartup(true); // apply the normal menu, toolbar and tab settings
		if (_notepad_plus_plus_core.prepareSessionTabs())
		{
			if (!cmdLineParams->_noActivate) noActivate.finish();
			_sessionTabsPresented = true;
			presentStartupWindow(false);
			_startupEditorPainted = true;
			_startupTimer = reinterpret_cast<UINT_PTR>(this) + 1;
			if (::SetTimer(_hSelf, _startupTimer, USER_TIMER_MINIMUM, nullptr))
				return;
			_startupTimer = 0;
		}
	}
	// finishStartup owns its activation guard. Release the creation guard so
	// a normal full-window launch can activate when that inner guard finishes.
	noActivate.finish();
	finishStartup();
}

void Notepad_plus_Window::finishStartup(bool incremental)
{
	if (_startupInProgress || _notepad_plus_plus_core._restoringTab || _startupStage == StartupStage::done)
		return;
	_startupInProgress = true;
	struct ResetBusy { bool& busy; ~ResetBusy() { busy = false; } } resetBusy{_startupInProgress};
	if (_startupStage == StartupStage::core)
		startupTrace("startup.completion.begin");
	// A visible, focused session must be able to hand focus from its
	// loading surface to the real editor. Never activate a background owner.
	const bool interactiveStep = _sessionTabsPresented && _startupStage == StartupStage::session &&
		!_startupNoActivate && ::GetActiveWindow() == _hSelf && ::GetForegroundWindow() == _hSelf;
	StartupNoActivate noActivate(!interactiveStep);
	CmdLineParams* cmdLineParams = &_startupParams;
	const TCHAR* cmdLine = _startupCommandLine.c_str();
	time_t timestampBegin = _startupTimestamp;
	auto& nppParams = NppParameters::getInstance();
	auto& nppGUI = nppParams.getNppGUI();
	if (_startupStage == StartupStage::core)
	{
	if (_editorFirstStartup)
	{
		_notepad_plus_plus_core._pEditView->saveCurrentPos();
		// WM_CREATE already made the real editors. Complete their existing owner.
		if (!_notepad_plus_plus_core.init(_hSelf, incremental))
			return;
	}
	_notepad_plus_plus_core.staticCheckMenuAndTB();

	if ((nppGUI._tabStatus & TAB_MULTILINE) != 0)
		::SendMessage(_hSelf, WM_COMMAND, IDM_VIEW_DRAWTABBAR_MULTILINE, 0);

	if (nppGUI._simpleMode || !nppGUI._menuBarShow)
		::SetMenu(_hSelf, NULL);

	if (cmdLineParams->_isNoTab || (nppGUI._tabStatus & TAB_HIDE))
	{
		const int tabStatusOld = nppGUI._tabStatus;
		::SendMessage(_hSelf, NPPM_HIDETABBAR, 0, TRUE);
		if (cmdLineParams->_isNoTab)
		{
			// Restore old settings when tab bar has been hidden from tab bar.
			nppGUI._tabStatus = tabStatusOld;
		}
	}

	if (cmdLineParams->_alwaysOnTop)
		::SendMessage(_hSelf, WM_COMMAND, IDM_VIEW_ALWAYSONTOP, 0);
	_notepad_plus_plus_core.applySimpleMode();
		if (_editorFirstStartup && ::IsWindowVisible(_hSelf))
		{
			_notepad_plus_plus_core.commitStartupLayout();
			::RedrawWindow(_hSelf, nullptr, nullptr,
				RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
		}
		_startupStage = StartupStage::session;
		if (incremental)
			return;
	}

	if (_startupStage == StartupStage::session)
	{
		if (nppGUI._rememberLastSession && !nppGUI._isCmdlineNosessionActivated)
		{
			if (_sessionTabsPresented)
			{
				while (!_notepad_plus_plus_core.restoreNextTab(!incremental))
					if (incremental) return;
			}
			else if (_notepad_plus_plus_core._startupDocument != BUFFER_INVALID)
			{
				bool complete;
				do
				{
					_notepad_plus_plus_core._pEditView->saveCurrentPos();
					complete = _notepad_plus_plus_core.restoreStartupSession();
				} while (!complete && !incremental);
				if (!complete)
					return;
			}
			else
				_notepad_plus_plus_core.loadLastSession();
		}
		_startupStage = StartupStage::catalogs;
		if (incremental)
			return;
	}

	if (_startupStage == StartupStage::catalogs)
	{
	startupTrace("window.positioned");
	{
	StartupTraceScope trace(L"startup.configurationCatalogs");
	std::vector<generic_string> fileNames;
	std::vector<generic_string> patterns;
	patterns.push_back(TEXT("*.xml"));

	generic_string nppDir = nppParams.getNppPath();

	LocalizationSwitcher & localizationSwitcher = nppParams.getLocalizationSwitcher();
	std::wstring localizationDir = nppDir;
	PathAppend(localizationDir, TEXT("localization\\"));

	_notepad_plus_plus_core.getMatchedFileNames(localizationDir.c_str(), patterns, fileNames, false, false);
	for (size_t i = 0, len = fileNames.size(); i < len; ++i)
		localizationSwitcher.addLanguageFromXml(fileNames[i]);

	fileNames.clear();
	ThemeSwitcher & themeSwitcher = nppParams.getThemeSwitcher();

	//  Get themes from both npp install themes dir and app data themes dir with the per user
	//  overriding default themes of the same name.

	generic_string appDataThemeDir;
    if (nppParams.getAppDataNppDir() && nppParams.getAppDataNppDir()[0])
    {
		appDataThemeDir = nppParams.getAppDataNppDir();
	    PathAppend(appDataThemeDir, TEXT("themes\\"));
	    _notepad_plus_plus_core.getMatchedFileNames(appDataThemeDir.c_str(), patterns, fileNames, false, false);
	    for (size_t i = 0, len = fileNames.size() ; i < len ; ++i)
	    {
		    themeSwitcher.addThemeFromXml(fileNames[i]);
	    }
    }

	fileNames.clear();

	generic_string nppThemeDir;
	nppThemeDir = nppDir.c_str(); // <- should use the pointer to avoid the constructor of copy
	PathAppend(nppThemeDir, TEXT("themes\\"));

	// Set theme directory to their installation directory
	themeSwitcher.setThemeDirPath(nppThemeDir);

	_notepad_plus_plus_core.getMatchedFileNames(nppThemeDir.c_str(), patterns, fileNames, false, false);
	for (size_t i = 0, len = fileNames.size(); i < len ; ++i)
	{
		generic_string themeName( themeSwitcher.getThemeFromXmlFileName(fileNames[i].c_str()) );
		if (!themeSwitcher.themeNameExists(themeName.c_str()) )
		{
			themeSwitcher.addThemeFromXml(fileNames[i]);
			
			if (!appDataThemeDir.empty())
			{
				generic_string appDataThemePath = appDataThemeDir;

				if (!::PathFileExists(appDataThemePath.c_str()))
				{
					::CreateDirectory(appDataThemePath.c_str(), NULL);
				}

				TCHAR* fn = PathFindFileName(fileNames[i].c_str());
				PathAppend(appDataThemePath, fn);
				themeSwitcher.addThemeStylerSavePath(fileNames[i], appDataThemePath);
			}
		}
	}

	}
		_startupStage = StartupStage::panels;
	}
	// Restore each saved panel between message-loop turns.
	if (_startupStage == StartupStage::panels)
	{
	StartupTraceScope trace(L"startup.savedPanels");
	while (_startupPanelIndex < _notepad_plus_plus_core._internalFuncIDs.size())
	{
		::SendMessage(_hSelf, WM_COMMAND, _notepad_plus_plus_core._internalFuncIDs[_startupPanelIndex++], 0);
		if (incremental)
			return;
	}
		_startupStage = StartupStage::finalize;
	}
	if (_startupTimer)
	{
		::KillTimer(_hSelf, _startupTimer);
		_startupTimer = 0;
	}

	std::vector<generic_string> fns;
	{
	StartupTraceScope trace(L"startup.commandLineFiles");
	if (cmdLine)
		fns = _notepad_plus_plus_core.loadCommandlineParams(cmdLine, cmdLineParams);

	// Launch folder as workspace after all this dockable panel being restored from the last session
	// To avoid dockable panel toggle problem.
	if (cmdLineParams->_openFoldersAsWorkspace)
	{
		generic_string emptyStr;
		_notepad_plus_plus_core.launchFileBrowser(fns, emptyStr, true);
	}
	}
	// Saved dialogs can request focus from WM_INITDIALOG even while their owner
	// is hidden. Finish constructing the window tree before allowing a normal
	// launch to activate it and initialize the input method once.
	// The editor-first window has already been presented. Completing its
	// session must not reactivate it after the user switched applications.
	DWORD foregroundProcess = 0;
	::GetWindowThreadProcessId(::GetForegroundWindow(), &foregroundProcess);
	const bool activateAtCompletion = !cmdLineParams->_noActivate &&
		((!_editorFirstStartup && !_sessionTabsPresented) ||
			foregroundProcess == ::GetCurrentProcessId());
	startupTrace(activateAtCompletion ? "startup.completion.activation.allowed" :
		"startup.completion.activation.suppressed");
	if (activateAtCompletion)
		noActivate.finish();
	// Finish the available normal plugins before drawing the full interface.
	// Delayed plugins use the painted-window idle queue in both UI modes.
	const bool publishComplete = !_editorFirstStartup && !_isPrelaunch &&
		!nppParams.doFunctionListExport() && !nppParams.doPrintAndExit();
	if (publishComplete)
	{
		SCNotification ready = {};
		ready.nmhdr.code = NPPN_READY;
		ready.nmhdr.hwndFrom = _hSelf;
		_notepad_plus_plus_core._pluginsManager.notify(&ready);
		_notepad_plus_plus_core._pluginsManager.runStartupCommands();
		_notepad_plus_plus_core.applySimpleMode();
	}
	if (nppParams.doFunctionListExport() || nppParams.doPrintAndExit())
	{
		_notepad_plus_plus_core.commitStartupLayout();
		::ShowWindow(_hSelf, SW_HIDE);
	}
	else if (!cmdLineParams->_isPreLaunch)
	{
		if (_sessionTabsPresented || (_editorFirstStartup && ::IsWindowVisible(_hSelf)))
		{
			if (::IsWindowVisible(_hSelf) && !::IsIconic(_hSelf))
			{
				_notepad_plus_plus_core.commitStartupLayout();
				::RedrawWindow(_hSelf, nullptr, nullptr,
					RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
			}
		}
		else
			presentStartupWindow(false);
	}
	else
	{
		_notepad_plus_plus_core.commitStartupLayout();
		_notepad_plus_plus_core._pTrayIco = new trayIconControler(_hSelf, IDI_M30ICON, NPPM_INTERNAL_MINIMIZED_TRAY, ::LoadIcon(_hInst, MAKEINTRESOURCE(IDI_M30ICON)), TEXT(""));
		_notepad_plus_plus_core._pTrayIco->doTrayIcon(ADD);
	}
	startupTrace("window.shown");
	if (activateAtCompletion && (!_sessionTabsPresented ||
		(::GetForegroundWindow() == _hSelf && (!::GetFocus() || ::GetFocus() == _hSelf))))
		::SendMessage(_hSelf, WM_ACTIVATE, WA_ACTIVE, 0);

	// Notify plugins that Notepad++ is ready
	SCNotification scnN;
	scnN.nmhdr.code = NPPN_READY;
	scnN.nmhdr.hwndFrom = _hSelf;
	scnN.nmhdr.idFrom = 0;
	if (!publishComplete)
	{
		_notepad_plus_plus_core._pluginsManager.notify(&scnN);
		_notepad_plus_plus_core._pluginsManager.runStartupCommands();
	}
	startupTrace("plugins.ready");
	if (_notepad_plus_plus_core._pluginsManager.hasDelayedPlugins())
	{
		// The first painted frame starts the same quiet period as an input.
		// Otherwise the 25 ms timer can enter a plugin before the first key
		// reaches the newly shown editor.
		_lastInputTick = ::GetTickCount();
		// With a window, WM_TIMER carries nIDEvent, not SetTimer's return value.
		_delayedPluginTimer = reinterpret_cast<UINT_PTR>(this);
		if (!::SetTimer(_hSelf, _delayedPluginTimer, 25, nullptr))
			_delayedPluginTimer = 0;
		startupTrace(_delayedPluginTimer ? "plugins.timer.armed" : "plugins.timer.failed");
	}

	if (!cmdLineParams->_easterEggName.empty())
	{
		if (cmdLineParams->_quoteType == 0) // Easter Egg Name
		{
			int iQuote = _notepad_plus_plus_core.getQuoteIndexFrom(cmdLineParams->_easterEggName.c_str());
			if (iQuote != -1)
			{
				_notepad_plus_plus_core.showQuoteFromIndex(iQuote);
			}
		}
		else if (cmdLineParams->_quoteType == 1) // command line quote
		{
			_userQuote = cmdLineParams->_easterEggName;
			_quoteParams.reset();
			_quoteParams._quote = _userQuote.c_str();
			_quoteParams._quoter = TEXT("Anonymous #999");
			_quoteParams._shouldBeTrolling = false;
			_quoteParams._lang = cmdLineParams->_langType;
			if (cmdLineParams->_ghostTypingSpeed == 1)
				_quoteParams._speed = QuoteParams::slow;
			else if (cmdLineParams->_ghostTypingSpeed == 2)
				_quoteParams._speed = QuoteParams::rapid;
			else if (cmdLineParams->_ghostTypingSpeed == 3)
				_quoteParams._speed = QuoteParams::speedOfLight;

			_notepad_plus_plus_core.showQuote(&_quoteParams);
		}
		else if (cmdLineParams->_quoteType == 2) // content drom file
		{
			if (::PathFileExists(cmdLineParams->_easterEggName.c_str()))
			{
				std::string content = getFileContent(cmdLineParams->_easterEggName.c_str());
				WcharMbcsConvertor& wmc = WcharMbcsConvertor::getInstance();
				_userQuote = wmc.char2wchar(content.c_str(), SC_CP_UTF8);
				if (!_userQuote.empty())
				{
					_quoteParams.reset();
					_quoteParams._quote = _userQuote.c_str();
					_quoteParams._quoter = TEXT("Anonymous #999");
					_quoteParams._shouldBeTrolling = false;
					_quoteParams._lang = cmdLineParams->_langType;
					if (cmdLineParams->_ghostTypingSpeed == 1)
						_quoteParams._speed = QuoteParams::slow;
					else if (cmdLineParams->_ghostTypingSpeed == 2)
						_quoteParams._speed = QuoteParams::rapid;
					else if (cmdLineParams->_ghostTypingSpeed == 3)
						_quoteParams._speed = QuoteParams::speedOfLight;

					_notepad_plus_plus_core.showQuote(&_quoteParams);
				}
			}
		}
	}

	if (cmdLineParams->_showLoadingTime)
	{
		time_t timestampEnd = time(NULL);
		double loadTime = difftime(timestampEnd, timestampBegin);

		char dest[256];
		sprintf(dest, "Loading time : %.0lf seconds", loadTime);
		::MessageBoxA(NULL, dest, "", MB_OK);
	}

	bool isSnapshotMode = nppGUI.isSnapshotMode();
	if (isSnapshotMode)
	{
		_notepad_plus_plus_core.checkModifiedDocument(false);
		// Lauch backup task
		_notepad_plus_plus_core.launchDocumentBackupTask();
	}

	// Make this call later to take effect
	::SendMessage(_hSelf, NPPM_INTERNAL_SETWORDCHARS, 0, 0);
	_notepad_plus_plus_core._startupDocument = BUFFER_INVALID;
	_startupStage = StartupStage::done;
	startupTrace("startup.completion.end");

	if (nppParams.doFunctionListExport())
		::SendMessage(_hSelf, NPPM_INTERNAL_EXPORTFUNCLISTANDQUIT, 0, 0);

	if (nppParams.doPrintAndExit())
		::SendMessage(_hSelf, NPPM_INTERNAL_PRNTANDQUIT, 0, 0);
}


bool Notepad_plus_Window::isSimpleModeKey(const MSG& msg) const
{
	for (const auto& shortcut : NppParameters::getInstance().getUserShortcuts())
	{
		if (shortcut.getID() != IDM_VIEW_SIMPLEMODE || !shortcut.isEnabled())
			continue;
		const auto& key = shortcut.getKeyCombo();
		return msg.wParam == key._key &&
			((::GetKeyState(VK_CONTROL) & 0x8000) != 0) == key._isCtrl &&
			((::GetKeyState(VK_MENU) & 0x8000) != 0) == key._isAlt &&
			((::GetKeyState(VK_SHIFT) & 0x8000) != 0) == key._isShift;
	}
	return false;
}

bool Notepad_plus_Window::translateStartupModeKey(const MSG& msg)
{
	if (!_startupTimer || (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN) ||
		!isSimpleModeKey(msg))
		return false;
	toggleSimpleMode();
	return true;
}

void Notepad_plus_Window::toggleSimpleMode()
{
	StartupNoActivate noActivate(_startupNoActivate);
	auto& params = NppParameters::getInstance();
	params.getNppGUI()._simpleMode = !params.getNppGUI()._simpleMode;
	// A very early toggle needs the controls, not the remaining session files.
	while (_startupTimer && !_startupInProgress && _startupStage == StartupStage::core)
		finishStartup(true);
	_notepad_plus_plus_core.applySimpleMode();
	if (!_notepad_plus_plus_core._startupEditorOnly)
		_notepad_plus_plus_core.commitStartupLayout();
	::RedrawWindow(_hSelf, nullptr, nullptr,
		RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
	params.createXmlTreeFromGUIParams();
	params.saveConfig_xml();
}

void Notepad_plus_Window::presentStartupWindow(bool editorOnly)
{
	StartupInputProfileProbe inputProfileProbe(editorOnly);
	const auto* cmdLineParams = &_startupParams;
	const auto& nppGUI = NppParameters::getInstance().getNppGUI();
	// Avoid exposing an animated, only partly composed startup surface.
	// Resolve optionally so systems without DWM keep the original path.
	startupTrace("begin", L"window.dwmPreparation");
	HMODULE dwm = ::LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	using SetAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
	using FlushComposition = HRESULT(WINAPI*)();
	auto setAttribute = dwm ? reinterpret_cast<SetAttribute>(::GetProcAddress(dwm, "DwmSetWindowAttribute")) : nullptr;
	BOOL disableTransition = TRUE;
	bool transitionDisabled = setAttribute && SUCCEEDED(setAttribute(_hSelf,
		DWMWA_TRANSITIONS_FORCEDISABLED, &disableTransition, sizeof(disableTransition)));
	// Keep the initial surface composed but off screen while visible child
	// layout and painting run. Otherwise DWM may publish a partial redraw
	// between two child windows even though RedrawWindow is synchronous.
	BOOL cloak = TRUE;
	bool startupCloaked = setAttribute && SUCCEEDED(setAttribute(_hSelf,
		DWMWA_CLOAK, &cloak, sizeof(cloak)));
	startupTrace("end", L"window.dwmPreparation");
	// Activating the editor can synchronously initialize Windows text services
	// and the input method. Paint the real themed surface before that work.
	startupTrace("begin", L"window.showWithoutActivation");
	::SetWindowPos(_hSelf, HWND_BOTTOM, 0, 0, 0, 0,
		SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
	startupTrace("end", L"window.showWithoutActivation");
	// Show-only SetWindowPos need not send WM_SIZE. Child layout uses
	// effective visibility, so run it after showing and before painting.
	startupTrace("begin", L"window.initialLayout");
	if (editorOnly)
		::SendMessage(_hSelf, WM_SIZE, SIZE_RESTORED, 0);
	else
		_notepad_plus_plus_core.commitStartupLayout();
	startupTrace("end", L"window.initialLayout");
	// Paint the themed client and children before READY handlers can block
	// the UI thread. Otherwise DWM can expose their unpainted white surfaces.
	startupTrace("begin", L"window.initialRedraw");
	::RedrawWindow(_hSelf, nullptr, nullptr,
		RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
	startupTrace("end", L"window.initialRedraw");
	if (startupCloaked)
	{
		startupTrace("begin", L"window.flushGDI");
		::GdiFlush();
		startupTrace("end", L"window.flushGDI");
		cloak = FALSE;
		startupTrace("begin", L"window.uncloak");
		setAttribute(_hSelf, DWMWA_CLOAK, &cloak, sizeof(cloak));
		startupTrace("end", L"window.uncloak");
		startupTrace("window.surface.uncloaked");
	}
	if (!cmdLineParams->_noActivate)
	{
		StartupTraceScope trace(L"window.showWithActivation");
		// The themed window is already visible at its final size. Request normal
		// foreground activation explicitly, including an already-maximized window.
		::SetForegroundWindow(_hSelf);
	}
	if (transitionDisabled)
	{
		auto flush = reinterpret_cast<FlushComposition>(::GetProcAddress(dwm, "DwmFlush"));
		if (flush)
		{
			StartupTraceScope trace(L"window.dwmFlush");
			flush();
		}
		// Later minimize, restore and maximize animations retain their default.
		disableTransition = FALSE;
		setAttribute(_hSelf, DWMWA_TRANSITIONS_FORCEDISABLED, &disableTransition, sizeof(disableTransition));
	}
	if (dwm)
		::FreeLibrary(dwm);
	startupTrace("window.present.committed");
}


bool Notepad_plus_Window::isDlgsMsg(MSG *msg) const
{
	if (msg->message == WM_KEYDOWN && msg->wParam == VK_ESCAPE && TabBarPlus::cancelTabDrag())
		return true;
	if (_notepad_plus_plus_core.translatePageMessage(*msg)) return true;
	for (size_t i = 0, len = _notepad_plus_plus_core._hModelessDlgs.size(); i < len; ++i)
	{
		if (_notepad_plus_plus_core.processIncrFindAccel(msg))
			return true;

		if (_notepad_plus_plus_core.processFindAccel(msg))
			return true;

		if (::IsDialogMessageW(_notepad_plus_plus_core._hModelessDlgs[i], msg))
			return true;
	}
	return false;
}

void Notepad_plus_Window::loadOneDelayedPlugin()
{
	static bool firstTick = true;
	if (firstTick)
	{
		startupTrace(_startupEditorPainted ? "plugins.idle.painted" : "plugins.idle.wait_paint");
		firstTick = false;
	}
	auto& core = _notepad_plus_plus_core;
	auto& manager = core._pluginsManager;
	if (!manager.hasDelayedPlugins())
	{
		::KillTimer(_hSelf, _delayedPluginTimer);
		_delayedPluginTimer = 0;
		return;
	}
	if (_delayedLoadInProgress || isEditorComposing() || !_startupEditorPainted || !::IsWindowVisible(_hSelf) ||
		HIWORD(::GetQueueStatus(QS_INPUT | QS_PAINT)))
		return;
	// An empty queue immediately after a keystroke is not an input pause.
	if (_lastInputTick && ::GetTickCount() - _lastInputTick < 250)
		return;
	// Input in another application must not indefinitely postpone our plugins.
	// Keep the quiet period while any window of this process is foreground.
	DWORD foregroundProcess = 0;
	::GetWindowThreadProcessId(::GetForegroundWindow(), &foregroundProcess);
	if (foregroundProcess == ::GetCurrentProcessId())
	{
		LASTINPUTINFO input = {sizeof(input)};
		if (::GetLastInputInfo(&input) && ::GetTickCount() - input.dwTime < 100)
			return;
	}

	_delayedLoadInProgress = true;
	struct ResetBusy { bool& busy; ~ResetBusy() { busy = false; } } resetBusy{_delayedLoadInProgress};
	// Automatic initialization must preserve the active editor even when this
	// process is foreground. Hidden plugin dialogs can otherwise take focus
	// from the already usable editor while their READY callback runs.
	StartupNoActivate noActivate(true);
	const int index = prepareNextDelayedPlugin();
	if (index < 0)
		return;
	startupTrace("begin", L"plugin.host.accelerators");
	// The notifications below can also change the menu. Paint it once after
	// both shortcut labels and plugin initialization have been applied.
	core._accelerator.updateShortcuts(false);
	startupTrace("end", L"plugin.host.accelerators");
	startupTrace("begin", L"plugin.host.contextMenu");
	NppParameters::getInstance().reloadContextMenuFromXmlTree(core._mainMenuHandle, manager.getMenuHandle());
	startupTrace("end", L"plugin.host.contextMenu");
	notifyDelayedPluginReady(index);
	startupTrace("begin", L"plugin.host.drawMenuBar");
	if (::GetMenu(_hSelf))
		::DrawMenuBar(_hSelf);
	startupTrace("end", L"plugin.host.drawMenuBar");
	startupTrace("plugin.delayed.ready");
}

int Notepad_plus_Window::prepareNextDelayedPlugin()
{
	auto& manager = _notepad_plus_plus_core._pluginsManager;
	auto& params = NppParameters::getInstance();
	startupTrace("begin", L"plugin.host.shortcutSnapshot");
	const auto priorShortcuts = params.getPluginCommandList();
	startupTrace("end", L"plugin.host.shortcutSnapshot");
	startupTrace("begin", L"plugin.host.loadAndMenu");
	const int index = manager.loadNextDelayedPlugin();
	startupTrace("end", L"plugin.host.loadAndMenu");
	if (index < 0)
		return index;
	startupTrace("begin", L"plugin.host.shortcutSettings");
	params.reloadPluginCmds();
	// Preserve any shortcut edited while this plugin was waiting for idle.
	auto& shortcuts = params.getPluginCommandList();
	for (size_t i = 0; i < priorShortcuts.size(); ++i)
		shortcuts[i] = priorShortcuts[i];
	manager.restoreShortcutOrder();
	startupTrace("end", L"plugin.host.shortcutSettings");
	return index;
}

void Notepad_plus_Window::notifyDelayedPluginReady(int index)
{
	auto& core = _notepad_plus_plus_core;
	auto& manager = core._pluginsManager;
	SCNotification notification = {};
	notification.nmhdr.hwndFrom = _hSelf;
	notification.nmhdr.code = NPPN_TBMODIFICATION;
	startupTrace("begin", L"plugin.host.toolbarNotification");
	manager.notify(index, &notification);
	startupTrace("end", L"plugin.host.toolbarNotification");
	startupTrace("begin", L"plugin.host.replayDocuments");
	std::vector<BufferID> buffers;
	for (auto* tabs : {&core._mainDocTab, &core._subDocTab})
		for (size_t i = 0; i < tabs->nbItem(); ++i)
		{
			const BufferID buffer = tabs->getBufferByIndex(i);
			if (std::find(buffers.begin(), buffers.end(), buffer) == buffers.end() &&
				(!buffer->isUntitled() || buffer->isLoadedDirty()))
				buffers.push_back(buffer);
		}
	for (const auto buffer : buffers)
	{
		if (MainFileManager.getBufferIndexByID(buffer) < 0)
			continue;
		const bool restoredSnapshot = buffer->isLoadedDirty();
		// Match NppIO's startup load lifecycle, including unnamed snapshots.
		// A plugin may close a document from a callback, so recheck its lifetime.
		auto send = [&](UINT code, HWND from, uptr_t id) {
			if (MainFileManager.getBufferIndexByID(buffer) < 0)
				return false;
			notification.nmhdr.code = code;
			notification.nmhdr.hwndFrom = from;
			notification.nmhdr.idFrom = id;
			manager.notify(index, &notification);
			return MainFileManager.getBufferIndexByID(buffer) >= 0;
		};
		const uptr_t bufferID = reinterpret_cast<uptr_t>(buffer);
		if (!send(NPPN_FILEBEFORELOAD, _hSelf, 0))
			continue;
		if (restoredSnapshot && !send(NPPN_SNAPSHOTDIRTYFILELOADED, nullptr, bufferID))
			continue;
		if (send(NPPN_FILEBEFOREOPEN, _hSelf, bufferID))
			send(NPPN_FILEOPENED, _hSelf, bufferID);
	}
	startupTrace("end", L"plugin.host.replayDocuments");
	notification.nmhdr.hwndFrom = _hSelf;
	notification.nmhdr.code = NPPN_READY;
	notification.nmhdr.idFrom = 0;
	startupTrace("begin", L"plugin.host.readyNotification");
	manager.notify(index, &notification);
	startupTrace("end", L"plugin.host.readyNotification");
	notification.nmhdr.code = NPPN_BUFFERACTIVATED;
	notification.nmhdr.idFrom = reinterpret_cast<uptr_t>(core._pEditView->getCurrentBufferID());
	startupTrace("begin", L"plugin.host.bufferNotification");
	manager.notify(index, &notification);
	startupTrace("end", L"plugin.host.bufferNotification");
	startupTrace("begin", L"plugin.host.savedCommands");
	manager.runStartupCommands(index);
	startupTrace("end", L"plugin.host.savedCommands");
	startupTrace("begin", L"plugin.host.dynamicToolbar");
	core._toolBar.commitDynamicButtons();
	startupTrace("end", L"plugin.host.dynamicToolbar");
}
