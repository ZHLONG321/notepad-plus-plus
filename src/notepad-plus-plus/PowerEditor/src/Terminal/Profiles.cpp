// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "Profiles.h"
#include "ProfileIds.h"
#include "Pty.h"
#include "../TinyXml/tinyxml.h"

#include <commdlg.h>
#include <objbase.h>
#include <algorithm>
#include <climits>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <new>
#include <sstream>
#include <string_view>
#include <tuple>
#include <utility>

namespace terminal
{
	namespace
	{
		namespace fs = std::filesystem;

		enum class Auth { config, password, keyFile };
		enum class Proxy { config, direct, http, socks5 };

		struct SshSettings
		{
			std::wstring id, name, host, user, port, key;
			Auth auth = Auth::config;
			Proxy proxy = Proxy::config;
			std::wstring proxyHost, proxyPort, proxyUser, keepAlive, timeout;
		};

		struct LocalSettings
		{
			std::wstring shell, executable, arguments, directory;
			std::vector<std::wstring> environment;
			bool closeOnExit = true;
			bool copyOnSelect = false;
			bool middlePaste = false;
		};

		constexpr int minSpacing100 = 60;
		constexpr int maxSpacing100 = 300;

		struct FontPreferences
		{
			std::optional<std::wstring> font;
			std::optional<std::wstring> fallback;
			std::optional<std::wstring> fallback2;
			int size100 = TerminalFontSettings{}.size100;
			bool ligatures = true;
			int lineSpacing100 = TerminalFontSettings{}.lineSpacing100;
			int columnSpacing100 = TerminalFontSettings{}.columnSpacing100;
		};

		struct Settings
		{
			LocalSettings local;
			std::vector<SshSettings> ssh;
			FontPreferences fonts;
			TerminalTypeaheadSettings typeahead;
		};

		struct Shell
		{
			std::wstring id, name, executable, arguments;
		};

		std::wstring trim(std::wstring_view text)
		{
			const auto first = text.find_first_not_of(L" \r\n\t");
			if (first == text.npos)
				return {};
			return std::wstring(text.substr(first, text.find_last_not_of(L" \r\n\t") - first + 1));
		}

		bool equalName(std::wstring_view a, std::wstring_view b)
		{
			return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
				static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
		}

		struct FontMatch
		{
			const wchar_t* requested;
			const wchar_t* alias;
			wchar_t face[LF_FACESIZE]{};
		};

		int CALLBACK matchFont(const LOGFONTW* font, const TEXTMETRICW*, DWORD, LPARAM data)
		{
			auto& match = *reinterpret_cast<FontMatch*>(data);
			if (!equalName(font->lfFaceName, match.requested) &&
				(!match.alias || !equalName(font->lfFaceName, match.alias)))
				return 1;
			lstrcpynW(match.face, font->lfFaceName, LF_FACESIZE);
			return 0;
		}

		constexpr auto yaHei = L"Microsoft YaHei UI";
		constexpr auto localizedYaHei = L"\u5fae\u8f6f\u96c5\u9ed1 UI";

		void findFont(HDC dc, FontMatch& match)
		{
			const auto enumerate = [&](const wchar_t* name)
			{
				LOGFONTW query{};
				query.lfCharSet = DEFAULT_CHARSET;
				lstrcpynW(query.lfFaceName, name, LF_FACESIZE);
				EnumFontFamiliesExW(dc, &query, matchFont, reinterpret_cast<LPARAM>(&match), 0);
			};
			enumerate(match.requested);
			if (!match.face[0] && match.alias)
				enumerate(match.alias);
		}

		TerminalFontSettings automaticFonts(bool independentSecondFallback = false)
		{
			const auto dc = GetDC(nullptr);
			if (!dc)
				return {};

			FontMatch primary{L"JetBrains Mono", nullptr};
			FontMatch fallback{yaHei, localizedYaHei};
			findFont(dc, primary);
			if (primary.face[0] || independentSecondFallback)
				findFont(dc, fallback);
			ReleaseDC(nullptr, dc);

			TerminalFontSettings result;
			if (primary.face[0] && fallback.face[0])
			{
				result.font = primary.face;
				result.fallback = fallback.face;
			}
			if (primary.face[0] || independentSecondFallback)
				result.fallback2 = fallback.face;
			return result;
		}

		std::wstring installedFallback2(const std::wstring& face)
		{
			if (face.empty())
				return {};
			FontMatch match{face.c_str(), nullptr};
			if (equalName(face, yaHei))
				match.alias = localizedYaHei;
			else if (equalName(face, localizedYaHei))
				match.alias = yaHei;
			if (const auto dc = GetDC(nullptr))
			{
				findFont(dc, match);
				ReleaseDC(nullptr, dc);
			}
			return match.face;
		}

		int CALLBACK collectFont(const LOGFONTW* font, const TEXTMETRICW*, DWORD, LPARAM data)
		{
			if (font->lfFaceName[0] && font->lfFaceName[0] != L'@')
			{
				try
				{
					reinterpret_cast<std::vector<std::wstring>*>(data)->emplace_back(font->lfFaceName);
				}
				catch (const std::bad_alloc&)
				{
					return 0;
				}
			}
			return 1;
		}

		std::vector<std::wstring> installedFonts(HWND window)
		{
			std::vector<std::wstring> fonts;
			if (const auto dc = GetDC(window))
			{
				LOGFONTW query{};
				query.lfCharSet = DEFAULT_CHARSET;
				EnumFontFamiliesExW(dc, &query, collectFont, reinterpret_cast<LPARAM>(&fonts), 0);
				ReleaseDC(window, dc);
			}
			std::sort(fonts.begin(), fonts.end(), [](const auto& a, const auto& b)
			{
				return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
			});
			fonts.erase(std::unique(fonts.begin(), fonts.end(), equalName), fonts.end());
			return fonts;
		}

		std::wstring variable(const wchar_t* name)
		{
			const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
			if (!size)
				return {};
			std::wstring value(size, L'\0');
			const DWORD written = GetEnvironmentVariableW(name, value.data(), size);
			if (!written || written >= size)
				return {};
			value.resize(written);
			return value;
		}

		std::wstring expand(const std::wstring& value)
		{
			const DWORD size = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
			if (!size)
				return value;
			std::wstring result(size, L'\0');
			const DWORD written = ExpandEnvironmentStringsW(value.c_str(), result.data(), size);
			if (!written || written > size)
				return value;
			result.resize(written - 1);
			return result;
		}

		std::wstring systemPath(const wchar_t* suffix)
		{
			wchar_t directory[MAX_PATH]{};
			const UINT size = GetSystemDirectoryW(directory, MAX_PATH);
			return size && size < MAX_PATH ? (fs::path(directory) / suffix).wstring() : std::wstring{};
		}

		bool isFile(const std::wstring& path)
		{
			const DWORD attributes = GetFileAttributesW(path.c_str());
			return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
		}

		bool isDirectory(const std::wstring& path)
		{
			const DWORD attributes = GetFileAttributesW(path.c_str());
			return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
		}

		std::wstring installedAt(const wchar_t* base, const wchar_t* relative)
		{
			const auto directory = variable(base);
			if (directory.empty())
				return {};
			const auto path = (fs::path(directory) / relative).wstring();
			return isFile(path) ? path : std::wstring{};
		}

		std::wstring executableOnPath(const wchar_t* executable, const wchar_t* relativeToGit = nullptr)
		{
			std::wistringstream directories(variable(L"PATH"));
			std::wstring entry;
			while (std::getline(directories, entry, L';'))
			{
				entry = trim(entry);
				if (entry.size() > 1 && entry.front() == L'"' && entry.back() == L'"')
					entry = entry.substr(1, entry.size() - 2);
				const fs::path directory(expand(entry));
				if (!directory.is_absolute())
					continue;
				const auto path = (directory / executable).wstring();
				if (!isFile(path))
					continue;
				if (!relativeToGit)
					return path;
				const auto gitBash = (directory.parent_path() / relativeToGit).wstring();
				if (isFile(gitBash))
					return gitBash;
			}
			return {};
		}

		std::vector<Shell> detectedShells()
		{
			std::vector<Shell> shells;
			auto add = [&](const wchar_t* id, const wchar_t* name, std::wstring path, const wchar_t* args = L"")
			{
				if (isFile(path))
					shells.push_back({id, name, std::move(path), args});
			};
			add(L"local.cmd", L"Command Prompt", systemPath(L"cmd.exe"));
			add(L"local.powershell", L"Windows PowerShell", systemPath(L"WindowsPowerShell\\v1.0\\powershell.exe"), L"-NoLogo");
			auto pwsh = installedAt(L"ProgramFiles", L"PowerShell\\7\\pwsh.exe");
			if (pwsh.empty())
				pwsh = executableOnPath(L"pwsh.exe");
			add(L"local.pwsh", L"PowerShell 7", std::move(pwsh), L"-NoLogo");

			auto bash = installedAt(L"ProgramFiles", L"Git\\bin\\bash.exe");
			if (bash.empty())
				bash = installedAt(L"LOCALAPPDATA", L"Programs\\Git\\bin\\bash.exe");
			if (bash.empty())
				bash = installedAt(L"ProgramFiles(x86)", L"Git\\bin\\bash.exe");
			if (bash.empty())
				bash = executableOnPath(L"git.exe", L"bin\\bash.exe");
			add(L"local.git-bash", L"Git Bash", std::move(bash), L"--login -i");
			return shells;
		}

		// Escape one argv value according to Windows backslash-before-quote rules.
		std::wstring quote(std::wstring_view value)
		{
			std::wstring result(1, L'"');
			size_t backslashes = 0;
			for (wchar_t ch : value)
			{
				if (ch == L'\\')
				{
					++backslashes;
					continue;
				}
				result.append(backslashes * (ch == L'"' ? 2 : 1), L'\\');
				if (ch == L'"')
					result += L'\\';
				result += ch;
				backslashes = 0;
			}
			result.append(backslashes * 2, L'\\');
			result += L'"';
			return result;
		}

		void appendArgument(std::wstring& command, std::wstring_view argument)
		{
			command += L' ';
			command += quote(argument);
		}

		bool isAsciiAlnum(wchar_t ch)
		{
			return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9');
		}

		std::wstring normalizedHost(std::wstring host)
		{
			if (host.size() > 2 && host.front() == L'[' && host.back() == L']' && host.find(L':') != host.npos)
				host = host.substr(1, host.size() - 2);
			return host;
		}

		bool validHost(const std::wstring& host)
		{
			const auto scope = host.find(L'%');
			const auto address = std::wstring_view(host).substr(0, scope);
			const bool ipv6 = address.find(L':') != address.npos;
			if (scope != host.npos && (!ipv6 || scope + 1 == host.size() ||
				!std::all_of(host.begin() + scope + 1, host.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; })))
				return false;
			return !address.empty() && address.front() != L'-' &&
				std::all_of(address.begin(), address.end(), [ipv6](wchar_t ch)
				{
					return isAsciiAlnum(ch) || ch == L'.' || ch == L'_' || ch == L'-' || (ipv6 && ch == L':');
				});
		}

		bool validUser(const std::wstring& user)
		{
			return std::all_of(user.begin(), user.end(), [](wchar_t ch)
			{
				return isAsciiAlnum(ch) || ch == L'.' || ch == L'_' || ch == L'-' ||
					ch == L'@' || ch == L'+' || ch == L'\\';
			});
		}

		bool validDecimal(const std::wstring& text, unsigned maximum, bool allowZero)
		{
			if (text.empty())
				return true;
			unsigned number = 0;
			for (const auto ch : text)
			{
				if (ch < L'0' || ch > L'9')
					return false;
				const auto digit = static_cast<unsigned>(ch - L'0');
				if (number > (maximum - digit) / 10)
					return false;
				number = number * 10 + digit;
			}
			return allowZero || number > 0;
		}

		bool validPort(const std::wstring& port)
		{
			return validDecimal(port, 65535, false);
		}

		// Keep the seconds-to-milliseconds conversion in range for the OpenSSH client.
		constexpr unsigned maximumSshSeconds = INT_MAX / 1000;

		bool manualProxy(Proxy proxy)
		{
			return proxy == Proxy::http || proxy == Proxy::socks5;
		}

		bool validProxy(const SshSettings& entry)
		{
			// connect.exe accepts a DNS name or IPv4 here. Its relay endpoint parser splits
			// on the first colon, so an IPv6 address cannot be given as the proxy server.
			return validHost(entry.proxyHost) && entry.proxyHost.find(L':') == std::wstring::npos
				&& validPort(entry.proxyPort) && validUser(entry.proxyUser);
		}

		std::wstring proxyRelay()
		{
			auto relay = installedAt(L"ProgramFiles", L"Git\\mingw64\\bin\\connect.exe");
			if (relay.empty())
				relay = installedAt(L"LOCALAPPDATA", L"Programs\\Git\\mingw64\\bin\\connect.exe");
			if (relay.empty())
				relay = executableOnPath(L"git.exe", L"mingw64\\bin\\connect.exe");

			const fs::path path(relay);
			auto commandPath = path.generic_wstring();
			if (!path.is_absolute() || commandPath.find_first_of(L"\"\r\n") != commandPath.npos)
				return {};
			for (size_t i = 0; (i = commandPath.find(L'%', i)) != commandPath.npos; i += 2)
				commandPath.insert(i, 1, L'%');
			return commandPath;
		}

		std::optional<Profile> sshProfile(const SshSettings& entry, const LocalSettings& local, bool test = false)
		{
			const auto executable = systemPath(L"OpenSSH\\ssh.exe");
			const auto host = normalizedHost(entry.host);
			if (executable.empty() || !validHost(host) || !validUser(entry.user) || !validPort(entry.port)
				|| !validDecimal(entry.keepAlive, maximumSshSeconds, true)
				|| !validDecimal(entry.timeout, maximumSshSeconds, true))
				return std::nullopt;

			std::wstring command = quote(executable) + (test ? L" -T" : L" -tt") + L" -o BatchMode=no";
			if (test)
			{
				// Require a trusted host and avoid forwarding or reusing a connection.
				// OpenSSH 8.1 has no config settings for the last three options.
				command += L" -o StrictHostKeyChecking=yes -o NoHostAuthenticationForLocalhost=no"
					L" -o UpdateHostKeys=no -o AddKeysToAgent=no"
					L" -o ClearAllForwardings=yes -o Tunnel=no -o ForwardAgent=no -o ForwardX11=no"
					L" -o PermitLocalCommand=no -o RemoteCommand=none -o ControlMaster=no -o ControlPath=none"
					L" -o IgnoreUnknown=forkafterauthentication,sessiontype,stdinnull"
					L" -o ForkAfterAuthentication=no -o SessionType=default -o StdinNull=no";
			}
			if (!entry.port.empty())
			{
				command += L" -p";
				appendArgument(command, entry.port);
			}
			if (!entry.user.empty())
			{
				command += L" -l";
				appendArgument(command, entry.user);
			}
			if (entry.auth == Auth::password)
			{
				command += L" -o PreferredAuthentications=keyboard-interactive,password";
				command += L" -o KbdInteractiveAuthentication=yes -o PasswordAuthentication=yes";
			}
			else if (entry.auth == Auth::keyFile)
			{
				const auto key = expand(entry.key);
				if (!fs::path(key).is_absolute() || key.find_first_of(L"\"\r\n") != key.npos)
					return std::nullopt;
				command += L" -o IdentitiesOnly=yes -i";
				appendArgument(command, key);
			}
			if (!entry.keepAlive.empty())
				command += L" -o ServerAliveInterval=" + entry.keepAlive;
			if (!entry.timeout.empty())
				command += L" -o ConnectTimeout=" + entry.timeout;
			if (entry.proxy == Proxy::direct)
				command += L" -o ProxyCommand=none";
			else if (manualProxy(entry.proxy))
			{
				const auto relay = proxyRelay();
				if (relay.empty() || !validProxy(entry))
					return std::nullopt;
				auto endpoint = entry.proxyUser.empty() ? entry.proxyHost : entry.proxyUser + L"@" + entry.proxyHost;
				if (!entry.proxyPort.empty())
					endpoint += L":" + entry.proxyPort;
				const auto mode = entry.proxy == Proxy::http ? L" -H " : L" -5 -S ";
				command += L" -o ProxyUseFdpass=no -o";
				// The first quoting layer is the relay's executable path, the second is
				// the complete ProxyCommand option passed as one argument to ssh.exe.
				appendArgument(command, L"ProxyCommand=" + quote(relay) + mode + endpoint + L" \"%h\" \"%p\"");
			}
			appendArgument(command, host);
			if (test)
				command += L" exit";
			if (command.size() >= 32767)
				return std::nullopt;
			return Profile{entry.id, entry.name, std::move(command), {}, {}, true,
				local.closeOnExit, local.copyOnSelect, local.middlePaste};
		}

		std::vector<Profile> localProfiles(const LocalSettings& settings)
		{
			auto shells = detectedShells();
			const auto custom = expand(settings.executable);
			if (fs::path(custom).is_absolute() && isFile(custom))
				shells.push_back({L"local.custom", L"Custom Shell", custom, {}});
			std::vector<Profile> result;
			for (const auto& shell : shells)
			{
				std::wstring command = quote(shell.executable);
				const auto& args = shell.id == settings.shell ? settings.arguments : shell.arguments;
				if (!args.empty())
					command += L" " + args;
				if (command.size() < 32767)
					result.push_back({shell.id, shell.name, std::move(command), expand(settings.directory), settings.environment, false,
						settings.closeOnExit, settings.copyOnSelect, settings.middlePaste});
			}
			return result;
		}

		std::wstring attribute(const TiXmlElement& element, const wchar_t* key)
		{
			const wchar_t* value = element.Attribute(key);
			return value ? value : L"";
		}

		bool load(const std::wstring& path, Settings& result)
		{
			const DWORD attributes = GetFileAttributesW(path.c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES)
			{
				const DWORD error = GetLastError();
				return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
			}

			std::ifstream file{fs::path(path), std::ios::binary};
			if (!file)
				return false;
			std::string bytes((std::istreambuf_iterator<char>(file)), {});
			if (file.bad() || bytes.empty() || bytes.size() > INT_MAX)
				return false;
			const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
				static_cast<int>(bytes.size()), nullptr, 0);
			if (!size)
				return false;
			std::wstring xml(size, L'\0');
			if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
				static_cast<int>(bytes.size()), xml.data(), size))
				return false;
			TiXmlDocument doc;
			doc.Parse(xml.c_str() + (xml.front() == 0xFEFF ? 1 : 0));
			const auto* root = doc.RootElement();
			if (doc.Error() || !root || std::wstring_view(root->Value()) != L"TerminalProfiles")
				return false;

			if (const auto* local = root->FirstChildElement(L"Local"))
			{
				result.local.shell = attribute(*local, L"shell");
				result.local.executable = attribute(*local, L"executable");
				result.local.arguments = attribute(*local, L"arguments");
				result.local.directory = attribute(*local, L"directory");
				result.local.closeOnExit = attribute(*local, L"closeOnExit") != L"no";
				result.local.copyOnSelect = attribute(*local, L"copyOnSelect") == L"yes";
				result.local.middlePaste = attribute(*local, L"middlePaste") == L"yes";
				for (auto* env = local->FirstChildElement(L"Environment"); env; env = env->NextSiblingElement(L"Environment"))
					result.local.environment.push_back(attribute(*env, L"entry"));
			}
			if (const auto* appearance = root->FirstChildElement(L"Appearance"))
			{
				// A missing name uses the automatic default. An empty name is an explicit choice.
				if (const auto* face = appearance->Attribute(L"font"))
					result.fonts.font = face;
				if (const auto* face = appearance->Attribute(L"fallback"))
					result.fonts.fallback = face;
				if (const auto* face = appearance->Attribute(L"fallback2"))
					result.fonts.fallback2 = face;
				const auto size = attribute(*appearance, L"size100");
				if (!size.empty() && validDecimal(size, INT_MAX, false))
				{
					const auto size100 = std::stoi(size);
					if (size100 >= 100)
						result.fonts.size100 = size100;
				}
				result.fonts.ligatures = attribute(*appearance, L"ligatures") != L"no";
				const auto spacing = [&](const wchar_t* name, int fallback)
				{
					const auto text = attribute(*appearance, name);
					if (!text.empty() && validDecimal(text, maxSpacing100, false))
					{
						const int value = std::stoi(text);
						if (value >= minSpacing100)
							return value;
					}
					return fallback;
				};
				result.fonts.lineSpacing100 = spacing(L"lineSpacing100", result.fonts.lineSpacing100);
				result.fonts.columnSpacing100 = spacing(L"columnSpacing100", result.fonts.columnSpacing100);
			}
			if (const auto* typeahead = root->FirstChildElement(L"Typeahead"))
			{
				result.typeahead.enabled = attribute(*typeahead, L"enabled") != L"no";
				const auto latency = attribute(*typeahead, L"latencyThresholdMs");
				if (!latency.empty() && validDecimal(latency, INT_MAX, true))
					result.typeahead.latencyThresholdMs = std::stoi(latency);
			}
			for (auto* node = root->FirstChildElement(L"SSH"); node; node = node->NextSiblingElement(L"SSH"))
			{
				const auto auth = attribute(*node, L"authentication");
				const auto proxy = attribute(*node, L"proxy");
				result.ssh.push_back({attribute(*node, L"id"), attribute(*node, L"name"), attribute(*node, L"host"),
					attribute(*node, L"user"), attribute(*node, L"port"), attribute(*node, L"keyFile"),
					auth == L"password" ? Auth::password : auth == L"keyFile" ? Auth::keyFile : Auth::config,
					proxy == L"direct" ? Proxy::direct : proxy == L"http" ? Proxy::http :
						proxy == L"socks5" ? Proxy::socks5 : Proxy::config,
					attribute(*node, L"proxyHost"), attribute(*node, L"proxyPort"), attribute(*node, L"proxyUser"),
					attribute(*node, L"keepAlive"), attribute(*node, L"timeout")});
			}
			return true;
		}

		std::wstring newId()
		{
			GUID guid{};
			wchar_t text[39]{};
			if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, text, static_cast<int>(std::size(text))))
				return {};
			return text;
		}

		bool save(const std::wstring& path, const Settings& settings)
		{
			TiXmlDocument doc;
			doc.LinkEndChild(new TiXmlDeclaration(L"1.0", L"UTF-8", L""));
			auto* root = new TiXmlElement(L"TerminalProfiles");
			doc.LinkEndChild(root);

			auto* local = new TiXmlElement(L"Local");
			root->LinkEndChild(local);
			local->SetAttribute(L"shell", settings.local.shell.c_str());
			local->SetAttribute(L"executable", settings.local.executable.c_str());
			local->SetAttribute(L"arguments", settings.local.arguments.c_str());
			local->SetAttribute(L"directory", settings.local.directory.c_str());
			local->SetAttribute(L"closeOnExit", settings.local.closeOnExit ? L"yes" : L"no");
			local->SetAttribute(L"copyOnSelect", settings.local.copyOnSelect ? L"yes" : L"no");
			local->SetAttribute(L"middlePaste", settings.local.middlePaste ? L"yes" : L"no");
			for (const auto& entry : settings.local.environment)
			{
				auto* env = new TiXmlElement(L"Environment");
				local->LinkEndChild(env);
				env->SetAttribute(L"entry", entry.c_str());
			}
			const auto& fonts = settings.fonts;
			const TerminalFontSettings defaults;
			if (fonts.font || fonts.fallback || fonts.fallback2 || fonts.size100 != defaults.size100 ||
				!fonts.ligatures || fonts.lineSpacing100 != defaults.lineSpacing100 ||
				fonts.columnSpacing100 != defaults.columnSpacing100)
			{
				auto* appearance = new TiXmlElement(L"Appearance");
				root->LinkEndChild(appearance);
				if (fonts.font)
					appearance->SetAttribute(L"font", fonts.font->c_str());
				if (fonts.fallback)
					appearance->SetAttribute(L"fallback", fonts.fallback->c_str());
				if (fonts.fallback2)
					appearance->SetAttribute(L"fallback2", fonts.fallback2->c_str());
				if (fonts.size100 != defaults.size100)
					appearance->SetAttribute(L"size100", fonts.size100);
				if (!fonts.ligatures)
					appearance->SetAttribute(L"ligatures", L"no");
				if (fonts.lineSpacing100 != defaults.lineSpacing100)
					appearance->SetAttribute(L"lineSpacing100", fonts.lineSpacing100);
				if (fonts.columnSpacing100 != defaults.columnSpacing100)
					appearance->SetAttribute(L"columnSpacing100", fonts.columnSpacing100);
			}
			const TerminalTypeaheadSettings defaultTypeahead;
			if (!settings.typeahead.enabled || settings.typeahead.latencyThresholdMs != defaultTypeahead.latencyThresholdMs)
			{
				auto* typeahead = new TiXmlElement(L"Typeahead");
				root->LinkEndChild(typeahead);
				if (!settings.typeahead.enabled)
					typeahead->SetAttribute(L"enabled", L"no");
				if (settings.typeahead.latencyThresholdMs != defaultTypeahead.latencyThresholdMs)
					typeahead->SetAttribute(L"latencyThresholdMs", settings.typeahead.latencyThresholdMs);
			}
			for (const auto& entry : settings.ssh)
			{
				auto* ssh = new TiXmlElement(L"SSH");
				root->LinkEndChild(ssh);
				ssh->SetAttribute(L"id", entry.id.c_str());
				ssh->SetAttribute(L"name", entry.name.c_str());
				ssh->SetAttribute(L"host", entry.host.c_str());
				ssh->SetAttribute(L"user", entry.user.c_str());
				ssh->SetAttribute(L"port", entry.port.c_str());
				ssh->SetAttribute(L"authentication", entry.auth == Auth::password ? L"password" :
					entry.auth == Auth::keyFile ? L"keyFile" : L"config");
				if (entry.auth == Auth::keyFile)
					ssh->SetAttribute(L"keyFile", entry.key.c_str());
				ssh->SetAttribute(L"proxy", entry.proxy == Proxy::direct ? L"direct" :
					entry.proxy == Proxy::http ? L"http" : entry.proxy == Proxy::socks5 ? L"socks5" : L"config");
				if (manualProxy(entry.proxy))
				{
					ssh->SetAttribute(L"proxyHost", entry.proxyHost.c_str());
					ssh->SetAttribute(L"proxyPort", entry.proxyPort.c_str());
					ssh->SetAttribute(L"proxyUser", entry.proxyUser.c_str());
				}
				ssh->SetAttribute(L"keepAlive", entry.keepAlive.c_str());
				ssh->SetAttribute(L"timeout", entry.timeout.c_str());
			}

			std::wostringstream stream;
			stream << doc;
			const auto xml = stream.str();
			if (xml.empty() || xml.size() > INT_MAX)
				return false;
			const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, xml.data(),
				static_cast<int>(xml.size()), nullptr, 0, nullptr, nullptr);
			if (!size)
				return false;
			std::string bytes(size, '\0');
			if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, xml.data(),
				static_cast<int>(xml.size()), bytes.data(), size, nullptr, nullptr))
				return false;

			std::error_code error;
			const auto directory = fs::path(path).parent_path();
			if (!directory.empty())
				fs::create_directories(directory, error);
			const auto id = newId();
			if (error || id.empty())
				return false;
			const auto pending = path + L"." + id + L".tmp";
			HANDLE file = CreateFileW(pending.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE)
				return false;
			DWORD written = 0;
			const DWORD length = static_cast<DWORD>(bytes.size());
			const bool wrote = WriteFile(file, bytes.data(), length, &written, nullptr) && written == length && FlushFileBuffers(file);
			CloseHandle(file);
			if (wrote && MoveFileExW(pending.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				return true;
			DeleteFileW(pending.c_str());
			return false;
		}

		template <typename Change>
		bool update(const std::wstring& path, Change change)
		{
			const auto lockName = L"Local\\NotepadPP.TerminalProfiles." + std::to_wstring(std::hash<std::wstring>{}(path));
			HANDLE mutex = CreateMutexW(nullptr, FALSE, lockName.c_str());
			if (!mutex)
				return false;
			const DWORD wait = WaitForSingleObject(mutex, 0);
			const bool locked = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
			bool success = false;
			if (locked)
			{
				Settings data;
				success = load(path, data) && change(data) && save(path, data);
				ReleaseMutex(mutex);
			}
			CloseHandle(mutex);
			return success;
		}

		void message(HWND owner, const wchar_t* text)
		{
			MessageBoxW(owner, text, L"Terminal", MB_OK | MB_ICONWARNING);
		}

		std::wstring controlText(HWND window, int id)
		{
			const auto control = GetDlgItem(window, id);
			const int length = GetWindowTextLengthW(control);
			std::wstring result(static_cast<size_t>(length) + 1, L'\0');
			const int used = GetWindowTextW(control, result.data(), length + 1);
			result.resize(used);
			return result;
		}

		void browseFile(HWND owner, int control, const wchar_t* filter)
		{
			std::vector<wchar_t> file(32768, L'\0');
			OPENFILENAMEW picker{};
			picker.lStructSize = sizeof(picker);
			picker.hwndOwner = owner;
			picker.lpstrFile = file.data();
			picker.nMaxFile = static_cast<DWORD>(file.size());
			picker.lpstrFilter = filter;
			picker.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
			if (GetOpenFileNameW(&picker))
				SetDlgItemTextW(owner, control, file.data());
		}

		std::optional<std::vector<std::wstring>> parseEnvironment(const std::wstring& text)
		{
			std::wistringstream stream(text);
			std::vector<std::wstring> entries;
			std::wstring line;
			while (std::getline(stream, line))
			{
				if (!line.empty() && line.back() == L'\r')
					line.pop_back();
				if (trim(line).empty())
					continue;
				const auto equals = line.find(L'=');
				if (equals == line.npos)
					return std::nullopt;
				auto name = trim(std::wstring_view(line).substr(0, equals));
				if (name.empty() || name.find_first_of(L"\r\n\t") != name.npos)
					return std::nullopt;
				const auto duplicate = std::find_if(entries.begin(), entries.end(), [&](const auto& entry)
				{
					return equalName(name, std::wstring_view(entry).substr(0, entry.find(L'=')));
				});
				if (duplicate != entries.end())
					return std::nullopt;
				entries.emplace_back(name + line.substr(equals));
			}
			return entries;
		}

		std::wstring hundredthsText(int value)
		{
			auto text = std::to_wstring(value / 100);
			const int fraction = value % 100;
			if (fraction)
			{
				text += L'.';
				text += static_cast<wchar_t>(L'0' + fraction / 10);
				if (fraction % 10)
					text += static_cast<wchar_t>(L'0' + fraction % 10);
			}
			return text;
		}

		std::optional<int> parseHundredths(const std::wstring& text, int minimum, int maximum)
		{
			const auto separator = text.find_first_of(L".,");
			const auto whole = text.substr(0, separator);
			if (!validDecimal(whole, INT_MAX / 100, true))
				return std::nullopt;

			int value = whole.empty() ? 0 : std::stoi(whole) * 100;
			if (separator != text.npos)
			{
				const auto fraction = text.substr(separator + 1);
				if (fraction.empty() || fraction.size() > 2 || !validDecimal(fraction, 99, true))
					return std::nullopt;
				const int hundredths = std::stoi(fraction) * (fraction.size() == 1 ? 10 : 1);
				if (value > INT_MAX - hundredths)
					return std::nullopt;
				value += hundredths;
			}
			if (value < minimum || value > maximum)
				return std::nullopt;
			return value;
		}

		void showFontChoices(HWND window, int id, const std::vector<std::wstring>& fonts,
			const std::optional<std::wstring>& chosen, const std::wstring& automatic, const wchar_t* empty)
		{
			const auto add = [=](const wchar_t* name)
			{
				return SendDlgItemMessageW(window, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
			};
			const auto autoLabel = automatic.empty() ? std::wstring(L"Automatic") : L"Automatic (" + automatic + L")";
			add(autoLabel.c_str());
			add(empty);
			LRESULT selection = !chosen ? 0 : chosen->empty() ? 1 : CB_ERR;
			for (const auto& font : fonts)
			{
				const auto index = add(font.c_str());
				if (chosen && equalName(*chosen, font))
					selection = index;
			}
			if (selection == CB_ERR && chosen)
				selection = add(chosen->c_str()); // Keep a saved face if that font is now unavailable.
			SendDlgItemMessageW(window, id, CB_SETCURSEL, selection, 0);
		}

		bool readFontChoice(HWND window, int id, std::optional<std::wstring>& choice)
		{
			const auto selected = SendDlgItemMessageW(window, id, CB_GETCURSEL, 0, 0);
			if (selected == CB_ERR)
				return false;
			if (selected == 0)
			{
				choice.reset();
				return true;
			}
			if (selected == 1)
			{
				choice.emplace();
				return true;
			}
			const auto length = SendDlgItemMessageW(window, id, CB_GETLBTEXTLEN, selected, 0);
			if (length == CB_ERR)
				return false;
			std::wstring name(static_cast<size_t>(length) + 1, L'\0');
			const auto read = SendDlgItemMessageW(window, id, CB_GETLBTEXT, selected,
				reinterpret_cast<LPARAM>(name.data()));
			if (read == CB_ERR)
				return false;
			name.resize(static_cast<size_t>(read));
			choice = std::move(name);
			return true;
		}

		struct LocalDialog
		{
			std::wstring file;
			LocalSettings values;
			FontPreferences fonts;
			TerminalTypeaheadSettings typeahead;
			std::vector<Shell> shells;
			std::vector<std::wstring> arguments;
			int selected = -1;
		};

		void showShell(HWND window, LocalDialog& dialog, int index, std::wstring arguments)
		{
			if (index < 0 || static_cast<size_t>(index) >= dialog.shells.size())
				return;
			dialog.selected = index;
			const auto& shell = dialog.shells[index];
			const bool custom = shell.id == L"local.custom";
			SetDlgItemTextW(window, IDC_TERM_EXECUTABLE, custom ? dialog.values.executable.c_str() : shell.executable.c_str());
			SetDlgItemTextW(window, IDC_TERM_ARGUMENTS, arguments.c_str());
			SendDlgItemMessageW(window, IDC_TERM_EXECUTABLE, EM_SETREADONLY, !custom, 0);
			EnableWindow(GetDlgItem(window, IDC_TERM_EXECUTABLE_BROWSE), custom);
		}

		INT_PTR CALLBACK localProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
		{
			if (msg == WM_INITDIALOG)
			{
				auto& dialog = *reinterpret_cast<LocalDialog*>(lp);
				SetWindowLongPtrW(window, DWLP_USER, lp);
				int selected = 0;
				for (size_t i = 0; i < dialog.shells.size(); ++i)
				{
					const auto& shell = dialog.shells[i];
					SendDlgItemMessageW(window, IDC_TERM_SHELL, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(shell.name.c_str()));
					if (shell.id == dialog.values.shell)
						selected = static_cast<int>(i);
					dialog.arguments.push_back(shell.id == dialog.values.shell ? dialog.values.arguments : shell.arguments);
				}
				SendDlgItemMessageW(window, IDC_TERM_SHELL, CB_SETCURSEL, selected, 0);
				showShell(window, dialog, selected, dialog.arguments[selected]);
				SetDlgItemTextW(window, IDC_TERM_DIRECTORY, dialog.values.directory.c_str());
				std::wstring environment;
				for (const auto& entry : dialog.values.environment)
					environment += entry + L"\r\n";
				SetDlgItemTextW(window, IDC_TERM_ENVIRONMENT, environment.c_str());
				CheckDlgButton(window, IDC_TERM_CLOSE_ON_EXIT, dialog.values.closeOnExit ? BST_CHECKED : BST_UNCHECKED);
				CheckDlgButton(window, IDC_TERM_COPY_ON_SELECT, dialog.values.copyOnSelect ? BST_CHECKED : BST_UNCHECKED);
				CheckDlgButton(window, IDC_TERM_MIDDLE_PASTE, dialog.values.middlePaste ? BST_CHECKED : BST_UNCHECKED);
				const auto faces = installedFonts(window);
				const auto automatic = automaticFonts();
				showFontChoices(window, IDC_TERM_FONT, faces, dialog.fonts.font,
					automatic.font.empty() ? L"Notepad++ font" : automatic.font, L"Use Notepad++ font");
				showFontChoices(window, IDC_TERM_FALLBACK_FONT, faces, dialog.fonts.fallback,
					automatic.fallback.empty() ? L"none" : automatic.fallback, L"None");
				showFontChoices(window, IDC_TERM_FALLBACK_FONT_2, faces, dialog.fonts.fallback2, {}, L"None");
				SetDlgItemTextW(window, IDC_TERM_FONT_SIZE, hundredthsText(dialog.fonts.size100).c_str());
				CheckDlgButton(window, IDC_TERM_LIGATURES, dialog.fonts.ligatures ? BST_CHECKED : BST_UNCHECKED);
				SetDlgItemTextW(window, IDC_TERM_LINE_SPACING, hundredthsText(dialog.fonts.lineSpacing100).c_str());
				SetDlgItemTextW(window, IDC_TERM_COLUMN_SPACING, hundredthsText(dialog.fonts.columnSpacing100).c_str());
				CheckDlgButton(window, IDC_TERM_TYPEAHEAD_ENABLED, dialog.typeahead.enabled ? BST_CHECKED : BST_UNCHECKED);
				SetDlgItemInt(window, IDC_TERM_TYPEAHEAD_LATENCY, dialog.typeahead.latencyThresholdMs, FALSE);
				return TRUE;
			}
			if (msg != WM_COMMAND)
				return FALSE;
			auto* dialog = reinterpret_cast<LocalDialog*>(GetWindowLongPtrW(window, DWLP_USER));
			if (!dialog)
				return FALSE;
			const int id = LOWORD(wp);
			if (id == IDCANCEL)
			{
				EndDialog(window, IDCANCEL);
				return TRUE;
			}
			if (id == IDC_TERM_SHELL && HIWORD(wp) == CBN_SELCHANGE)
			{
				if (dialog->shells[dialog->selected].id == L"local.custom")
					dialog->values.executable = trim(controlText(window, IDC_TERM_EXECUTABLE));
				dialog->arguments[dialog->selected] = controlText(window, IDC_TERM_ARGUMENTS);
				const auto index = static_cast<int>(SendDlgItemMessageW(window, IDC_TERM_SHELL, CB_GETCURSEL, 0, 0));
				if (index != CB_ERR)
					showShell(window, *dialog, index, dialog->arguments[index]);
				return TRUE;
			}
			if (id == IDC_TERM_EXECUTABLE_BROWSE)
			{
				browseFile(window, IDC_TERM_EXECUTABLE, L"Executables (*.exe)\0*.exe\0All files (*.*)\0*.*\0");
				return TRUE;
			}
			if (id != IDOK)
				return FALSE;

			const auto& selected = dialog->shells[dialog->selected];
			auto edited = dialog->values;
			edited.shell = selected.id;
			edited.arguments = controlText(window, IDC_TERM_ARGUMENTS);
			edited.directory = trim(controlText(window, IDC_TERM_DIRECTORY));
			auto executable = selected.executable;
			if (selected.id == L"local.custom")
			{
				edited.executable = trim(controlText(window, IDC_TERM_EXECUTABLE));
				executable = expand(edited.executable);
			}
			if (!fs::path(executable).is_absolute() || !isFile(executable) ||
				!equalName(fs::path(executable).extension().wstring(), L".exe"))
			{
				message(window, L"Choose the full path to an existing shell executable (.exe).");
				return TRUE;
			}
			if (quote(executable).size() + edited.arguments.size() + 1 >= 32767)
			{
				message(window, L"The shell command line is too long for Windows.");
				return TRUE;
			}
			const auto directory = expand(edited.directory);
			if (!directory.empty() && (!fs::path(directory).is_absolute() || !isDirectory(directory)))
			{
				message(window, L"Choose an existing absolute start directory, or leave it blank.");
				return TRUE;
			}
			const auto environment = parseEnvironment(controlText(window, IDC_TERM_ENVIRONMENT));
			if (!environment)
			{
				message(window, L"Enter each environment override once, in the form NAME=value.");
				return TRUE;
			}
			edited.environment = *environment;
			edited.closeOnExit = IsDlgButtonChecked(window, IDC_TERM_CLOSE_ON_EXIT) == BST_CHECKED;
			edited.copyOnSelect = IsDlgButtonChecked(window, IDC_TERM_COPY_ON_SELECT) == BST_CHECKED;
			edited.middlePaste = IsDlgButtonChecked(window, IDC_TERM_MIDDLE_PASTE) == BST_CHECKED;
			FontPreferences fonts;
			if (!readFontChoice(window, IDC_TERM_FONT, fonts.font) ||
				!readFontChoice(window, IDC_TERM_FALLBACK_FONT, fonts.fallback) ||
				!readFontChoice(window, IDC_TERM_FALLBACK_FONT_2, fonts.fallback2))
			{
				message(window, L"Choose a font and fallback settings from the lists.");
				return TRUE;
			}
			const auto size100 = parseHundredths(trim(controlText(window, IDC_TERM_FONT_SIZE)), 100, INT_MAX);
			if (!size100)
			{
				message(window, L"Enter a font size of at least 1 with up to two decimal places.");
				SetFocus(GetDlgItem(window, IDC_TERM_FONT_SIZE));
				return TRUE;
			}
			fonts.size100 = *size100;
			fonts.ligatures = IsDlgButtonChecked(window, IDC_TERM_LIGATURES) == BST_CHECKED;
			const auto readSpacing = [&](int id)
			{
				return parseHundredths(trim(controlText(window, id)), minSpacing100, maxSpacing100);
			};
			const auto lineSpacing = readSpacing(IDC_TERM_LINE_SPACING);
			const auto columnSpacing = readSpacing(IDC_TERM_COLUMN_SPACING);
			if (!lineSpacing || !columnSpacing)
			{
				message(window, !lineSpacing
					? L"Enter line spacing from 0.6 to 3 with up to two decimal places."
					: L"Enter column spacing from 0.6 to 3 with up to two decimal places.");
				SetFocus(GetDlgItem(window, !lineSpacing ? IDC_TERM_LINE_SPACING : IDC_TERM_COLUMN_SPACING));
				return TRUE;
			}
			fonts.lineSpacing100 = *lineSpacing;
			fonts.columnSpacing100 = *columnSpacing;
			const auto latency = trim(controlText(window, IDC_TERM_TYPEAHEAD_LATENCY));
			if (latency.empty() || !validDecimal(latency, INT_MAX, true))
			{
				message(window, L"Enter the Typeahead latency threshold as a nonnegative whole number of milliseconds.");
				SetFocus(GetDlgItem(window, IDC_TERM_TYPEAHEAD_LATENCY));
				return TRUE;
			}
			const TerminalTypeaheadSettings typeahead{
				IsDlgButtonChecked(window, IDC_TERM_TYPEAHEAD_ENABLED) == BST_CHECKED, std::stoi(latency)};
			const auto& previous = dialog->values;
			const bool localChanged = std::tie(edited.shell, edited.executable, edited.arguments, edited.directory,
				edited.environment, edited.closeOnExit, edited.copyOnSelect, edited.middlePaste) !=
				std::tie(previous.shell, previous.executable, previous.arguments, previous.directory,
					previous.environment, previous.closeOnExit, previous.copyOnSelect, previous.middlePaste);
			const bool fontChanged = fonts.font != dialog->fonts.font;
			const bool fallbackChanged = fonts.fallback != dialog->fonts.fallback;
			const bool fallback2Changed = fonts.fallback2 != dialog->fonts.fallback2;
			const bool sizeChanged = fonts.size100 != dialog->fonts.size100;
			const bool ligaturesChanged = fonts.ligatures != dialog->fonts.ligatures;
			const bool lineSpacingChanged = fonts.lineSpacing100 != dialog->fonts.lineSpacing100;
			const bool columnSpacingChanged = fonts.columnSpacing100 != dialog->fonts.columnSpacing100;
			const bool typeaheadEnabledChanged = typeahead.enabled != dialog->typeahead.enabled;
			const bool typeaheadLatencyChanged = typeahead.latencyThresholdMs != dialog->typeahead.latencyThresholdMs;
			if (!localChanged && !fontChanged && !fallbackChanged && !fallback2Changed && !sizeChanged &&
				!ligaturesChanged && !lineSpacingChanged && !columnSpacingChanged && !typeaheadEnabledChanged &&
				!typeaheadLatencyChanged)
			{
				EndDialog(window, IDCANCEL);
				return TRUE;
			}
			if (!update(dialog->file, [&](auto& settings)
			{
				if (localChanged) settings.local = edited;
				if (fontChanged) settings.fonts.font = fonts.font;
				if (fallbackChanged) settings.fonts.fallback = fonts.fallback;
				if (fallback2Changed) settings.fonts.fallback2 = fonts.fallback2;
				if (sizeChanged) settings.fonts.size100 = fonts.size100;
				if (ligaturesChanged) settings.fonts.ligatures = fonts.ligatures;
				if (lineSpacingChanged) settings.fonts.lineSpacing100 = fonts.lineSpacing100;
				if (columnSpacingChanged) settings.fonts.columnSpacing100 = fonts.columnSpacing100;
				if (typeaheadEnabledChanged) settings.typeahead.enabled = typeahead.enabled;
				if (typeaheadLatencyChanged) settings.typeahead.latencyThresholdMs = typeahead.latencyThresholdMs;
				return true;
			}))
			{
				message(window, L"Terminal settings could not be saved. Check that the configuration directory is writable and try again.");
				return TRUE;
			}
			EndDialog(window, IDOK);
			return TRUE;
		}

		void showAuth(HWND window)
		{
			const auto index = SendDlgItemMessageW(window, IDC_TERM_SSH_AUTH, CB_GETCURSEL, 0, 0);
			const bool key = index == static_cast<int>(Auth::keyFile);
			EnableWindow(GetDlgItem(window, IDC_TERM_SSH_KEY), key);
			EnableWindow(GetDlgItem(window, IDC_TERM_SSH_KEY_BROWSE), key);
		}

		void showProxy(HWND window)
		{
			const auto index = SendDlgItemMessageW(window, IDC_TERM_SSH_PROXY_MODE, CB_GETCURSEL, 0, 0);
			for (const int id : {IDC_TERM_SSH_PROXY_HOST, IDC_TERM_SSH_PROXY_PORT, IDC_TERM_SSH_PROXY_USER})
				EnableWindow(GetDlgItem(window, id), manualProxy(static_cast<Proxy>(index)));
		}

		constexpr UINT_PTR sshTestTimer = 1;
		constexpr UINT sshTestOutput = WM_APP + 12;
		constexpr int sshTestTranscriptLimit = 48 * 1024;

		struct SshTest
		{
			const std::wstring& command;
			std::optional<Pty> pty;
			std::string utf8;
			enum class Escape { none, start, sequence, string, stringEnd };
			Escape escape = Escape::none;
			bool cancelling = false;
		};

		void appendTestOutput(HWND window, SshTest& test, std::string_view bytes, bool finished)
		{
			// This is a plain-text transcript for OpenSSH prompts and diagnostics.
			// Discard terminal control sequences while keeping split UTF-8 characters.
			for (unsigned char ch : bytes)
			{
				switch (test.escape)
				{
				case SshTest::Escape::none:
					if (ch == 0x1b)
						test.escape = SshTest::Escape::start;
					else if (ch == '\n')
						test.utf8 += "\r\n";
					else if (ch == '\t' || (ch >= 0x20 && ch != 0x7f))
						test.utf8 += static_cast<char>(ch);
					break;
				case SshTest::Escape::start:
					if (ch == '[' || (ch >= 0x20 && ch <= 0x2f))
						test.escape = SshTest::Escape::sequence;
					else if (ch == ']' || ch == 'P' || ch == 'X' || ch == '^' || ch == '_')
						test.escape = SshTest::Escape::string;
					else
						test.escape = SshTest::Escape::none;
					break;
				case SshTest::Escape::sequence:
					if (ch >= 0x40 && ch <= 0x7e)
						test.escape = SshTest::Escape::none;
					break;
				case SshTest::Escape::string:
					if (ch == 0x07)
						test.escape = SshTest::Escape::none;
					else if (ch == 0x1b)
						test.escape = SshTest::Escape::stringEnd;
					break;
				case SshTest::Escape::stringEnd:
					test.escape = ch == '\\' ? SshTest::Escape::none : SshTest::Escape::string;
					break;
				}
			}

			size_t length = test.utf8.size();
			if (!finished && length)
			{
				size_t last = length - 1;
				while (last && length - last < 4 && (static_cast<unsigned char>(test.utf8[last]) & 0xc0) == 0x80)
					--last;
				const auto lead = static_cast<unsigned char>(test.utf8[last]);
				const unsigned width = lead >= 0xf0 && lead <= 0xf4 ? 4 :
					lead >= 0xe0 && lead <= 0xef ? 3 : lead >= 0xc2 && lead <= 0xdf ? 2 : 1;
				if (length - last < width)
					length = last;
			}
			if (!length)
				return;

			const int count = MultiByteToWideChar(CP_UTF8, 0, test.utf8.data(), static_cast<int>(length), nullptr, 0);
			if (count)
			{
				std::wstring text(count, L'\0');
				MultiByteToWideChar(CP_UTF8, 0, test.utf8.data(), static_cast<int>(length), text.data(), count);
				const auto output = GetDlgItem(window, IDC_TERM_TEST_OUTPUT);
				const int previous = GetWindowTextLengthW(output);
				const int excess = previous + count - sshTestTranscriptLimit;
				if (excess > 0)
				{
					SendMessageW(output, EM_SETSEL, 0, excess);
					SendMessageW(output, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
				}
				const int end = previous - (std::max)(0, excess);
				SendMessageW(output, EM_SETSEL, end, end);
				SendMessageW(output, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
				SendMessageW(output, EM_SCROLLCARET, 0, 0);
			}
			test.utf8.erase(0, length);
		}

		void enableTestReply(HWND window, bool enable)
		{
			if (!enable)
				SetDlgItemTextW(window, IDC_TERM_TEST_REPLY, L"");
			EnableWindow(GetDlgItem(window, IDC_TERM_TEST_REPLY), enable);
			EnableWindow(GetDlgItem(window, IDC_TERM_TEST_SEND), enable);
			SendMessageW(window, DM_SETDEFID, enable ? IDC_TERM_TEST_SEND : IDCANCEL, 0);
		}

		void sendTestReply(HWND window, Pty& pty)
		{
			auto reply = controlText(window, IDC_TERM_TEST_REPLY);
			SetDlgItemTextW(window, IDC_TERM_TEST_REPLY, L"");
			SendDlgItemMessageW(window, IDC_TERM_TEST_REPLY, EM_EMPTYUNDOBUFFER, 0, 0);
			const int length = static_cast<int>(reply.size());
			const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, reply.data(), length,
				nullptr, 0, nullptr, nullptr);
			std::string bytes(static_cast<size_t>(size) + 1, '\r');
			if (size)
				WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, reply.data(), length, bytes.data(), size, nullptr, nullptr);
			SecureZeroMemory(reply.data(), reply.size() * sizeof(wchar_t));
			if (!length || size)
				pty.input(std::move(bytes));
			SetFocus(GetDlgItem(window, IDC_TERM_TEST_REPLY));
		}

		INT_PTR CALLBACK sshTestProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
		{
			if (msg == WM_INITDIALOG)
			{
				auto& test = *reinterpret_cast<SshTest*>(lp);
				SetWindowLongPtrW(window, DWLP_USER, lp);
				SendDlgItemMessageW(window, IDC_TERM_TEST_OUTPUT, EM_LIMITTEXT, sshTestTranscriptLimit, 0);
				SendDlgItemMessageW(window, IDC_TERM_TEST_REPLY, EM_LIMITTEXT, 4096, 0);
				if (!SetTimer(window, sshTestTimer, 75, nullptr))
				{
					enableTestReply(window, false);
					SetDlgItemTextW(window, IDC_TERM_TEST_STATUS, L"The connection test could not start.");
					SetDlgItemTextW(window, IDCANCEL, L"Close");
					return TRUE;
				}
				test.pty.emplace();
				test.pty->start(window, sshTestOutput, test.command, {}, {}, 100, 25);
				SetFocus(GetDlgItem(window, IDC_TERM_TEST_REPLY));
				return FALSE;
			}

			auto* test = reinterpret_cast<SshTest*>(GetWindowLongPtrW(window, DWLP_USER));
			if (!test)
				return FALSE;
			if (msg == WM_DESTROY)
			{
				KillTimer(window, sshTestTimer);
				test->pty.reset();
				return FALSE;
			}
			if (msg == WM_TIMER && wp == sshTestTimer && test->pty)
			{
				const bool finished = test->pty->finished();
				const auto output = test->pty->takeOutput();
				appendTestOutput(window, *test, output, finished && output.empty());
				if (finished && output.empty())
				{
					const auto code = test->pty->exitCode();
					test->pty.reset();
					KillTimer(window, sshTestTimer);
					if (test->cancelling)
					{
						EndDialog(window, IDCANCEL);
						return TRUE;
					}
					enableTestReply(window, false);
					const auto result = !code ? L"OpenSSH could not be started or reported no exit status." :
						*code == 0 ? L"Connection succeeded. OpenSSH authenticated and the remote command exited." :
						L"Connection test failed (OpenSSH exit code " + std::to_wstring(*code) + L").";
					SetDlgItemTextW(window, IDC_TERM_TEST_STATUS, result.c_str());
					SetDlgItemTextW(window, IDCANCEL, L"Close");
					SetFocus(GetDlgItem(window, IDCANCEL));
				}
				return TRUE;
			}
			if (msg == WM_COMMAND && LOWORD(wp) == IDC_TERM_TEST_SEND && test->pty && !test->cancelling)
			{
				sendTestReply(window, *test->pty);
				return TRUE;
			}
			if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL))
			{
				if (!test->pty)
					EndDialog(window, IDCANCEL);
				else if (!test->cancelling)
				{
					test->cancelling = true;
					test->pty->cancel();
					enableTestReply(window, false);
					EnableWindow(GetDlgItem(window, IDCANCEL), FALSE);
					SetDlgItemTextW(window, IDC_TERM_TEST_STATUS, L"Cancelling...");
				}
				return TRUE;
			}
			return FALSE;
		}

		struct SshEditor
		{
			HINSTANCE module;
			SshSettings& value;
			bool connect;
		};

		std::optional<SshSettings> readSshForm(HWND window, const SshSettings& value)
		{
			SshSettings edited = value;
			edited.name = trim(controlText(window, IDC_TERM_SSH_NAME));
			edited.host = normalizedHost(trim(controlText(window, IDC_TERM_SSH_HOST)));
			edited.user = trim(controlText(window, IDC_TERM_SSH_USER));
			edited.port = trim(controlText(window, IDC_TERM_SSH_PORT));
			edited.auth = static_cast<Auth>(SendDlgItemMessageW(window, IDC_TERM_SSH_AUTH, CB_GETCURSEL, 0, 0));
			edited.key = edited.auth == Auth::keyFile ? trim(controlText(window, IDC_TERM_SSH_KEY)) : L"";
			edited.proxy = static_cast<Proxy>(SendDlgItemMessageW(window, IDC_TERM_SSH_PROXY_MODE, CB_GETCURSEL, 0, 0));
			edited.proxyHost = trim(controlText(window, IDC_TERM_SSH_PROXY_HOST));
			edited.proxyPort = trim(controlText(window, IDC_TERM_SSH_PROXY_PORT));
			edited.proxyUser = trim(controlText(window, IDC_TERM_SSH_PROXY_USER));
			edited.keepAlive = trim(controlText(window, IDC_TERM_SSH_KEEP_ALIVE));
			edited.timeout = trim(controlText(window, IDC_TERM_SSH_TIMEOUT));

			if (!validHost(edited.host) || !validUser(edited.user) || !validPort(edited.port))
			{
				message(window, L"Enter a host name, address, or SSH alias, an optional user, and an optional port from 1 to 65535.");
				return std::nullopt;
			}
			if (edited.auth == Auth::keyFile)
			{
				const auto key = expand(edited.key);
				if (!fs::path(key).is_absolute() || !isFile(key))
				{
					message(window, L"Choose the full path to an existing private key file.");
					return std::nullopt;
				}
			}
			if (!validDecimal(edited.keepAlive, maximumSshSeconds, true) ||
				!validDecimal(edited.timeout, maximumSshSeconds, true))
			{
				message(window, L"Enter keepalive and timeout as whole seconds from 0 to 2147483, or leave them blank.");
				return std::nullopt;
			}
			if (manualProxy(edited.proxy))
			{
				if (!validProxy(edited))
				{
					message(window, L"Enter a proxy host name or IPv4 address, a port from 1 to 65535 or blank, and an optional proxy user.");
					return std::nullopt;
				}
				if (proxyRelay().empty())
				{
					message(window, L"HTTP and SOCKS5 proxy modes require connect.exe from Git for Windows.");
					return std::nullopt;
				}
			}
			if (edited.name.empty())
				edited.name = edited.host;
			return edited;
		}

		INT_PTR CALLBACK sshProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
		{
			if (msg == WM_INITDIALOG)
			{
				auto& editor = *reinterpret_cast<SshEditor*>(lp);
				const auto& value = editor.value;
				SetWindowLongPtrW(window, DWLP_USER, lp);
				SetWindowTextW(window, editor.connect ? L"New SSH Session" :
					value.id.empty() ? L"New SSH Configuration" : L"Edit SSH Configuration");
				SetDlgItemTextW(window, IDOK, editor.connect ? L"Connect" : L"Save");
				SetDlgItemTextW(window, IDC_TERM_SSH_NAME, value.name.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_HOST, value.host.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_USER, value.user.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_PORT, value.port.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_KEY, value.key.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_PROXY_HOST, value.proxyHost.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_PROXY_PORT, value.proxyPort.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_PROXY_USER, value.proxyUser.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_KEEP_ALIVE, value.keepAlive.c_str());
				SetDlgItemTextW(window, IDC_TERM_SSH_TIMEOUT, value.timeout.c_str());
				for (const wchar_t* label : {L"OpenSSH configuration and agent", L"Password or keyboard-interactive", L"Private key file"})
					SendDlgItemMessageW(window, IDC_TERM_SSH_AUTH, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
				for (const wchar_t* label : {L"Use OpenSSH configuration", L"Direct (no proxy)", L"HTTP", L"SOCKS5"})
					SendDlgItemMessageW(window, IDC_TERM_SSH_PROXY_MODE, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
				SendDlgItemMessageW(window, IDC_TERM_SSH_AUTH, CB_SETCURSEL, static_cast<int>(value.auth), 0);
				SendDlgItemMessageW(window, IDC_TERM_SSH_PROXY_MODE, CB_SETCURSEL, static_cast<int>(value.proxy), 0);
				showAuth(window);
				showProxy(window);
				return TRUE;
			}
			if (msg != WM_COMMAND)
				return FALSE;
			const int id = LOWORD(wp);
			if (id == IDCANCEL)
			{
				EndDialog(window, IDCANCEL);
				return TRUE;
			}
			if (id == IDC_TERM_SSH_AUTH && HIWORD(wp) == CBN_SELCHANGE)
			{
				showAuth(window);
				return TRUE;
			}
			if (id == IDC_TERM_SSH_PROXY_MODE && HIWORD(wp) == CBN_SELCHANGE)
			{
				showProxy(window);
				return TRUE;
			}
			if (id == IDC_TERM_SSH_KEY_BROWSE)
			{
				browseFile(window, IDC_TERM_SSH_KEY, L"All files (*.*)\0*.*\0");
				return TRUE;
			}
			const bool test = id == IDC_TERM_SSH_TEST;
			if (id != IDOK && !test)
				return FALSE;

			auto& editor = *reinterpret_cast<SshEditor*>(GetWindowLongPtrW(window, DWLP_USER));
			auto edited = readSshForm(window, editor.value);
			if (!edited)
				return TRUE;
			const auto profile = sshProfile(*edited, {}, test);
			if (!profile || (test && !isFile(systemPath(L"OpenSSH\\ssh.exe"))))
			{
				message(window, L"The SSH command could not be prepared. Check that Windows OpenSSH Client is installed and the settings are valid.");
				return TRUE;
			}
			if (test)
			{
				SshTest state{profile->command};
				if (DialogBoxParamW(editor.module, MAKEINTRESOURCEW(IDD_TERMINAL_SSH_TEST), window,
					sshTestProc, reinterpret_cast<LPARAM>(&state)) == -1)
					message(window, L"The connection test dialog could not be opened.");
				return TRUE;
			}
			editor.value = std::move(*edited);
			EndDialog(window, IDOK);
			return TRUE;
		}

		struct SshDialog
		{
			HINSTANCE module;
			std::wstring file;
			std::vector<SshSettings> profiles;
		};

		void refreshSshList(HWND window, const SshDialog& dialog, int selection)
		{
			SendDlgItemMessageW(window, IDC_TERM_SSH_PROFILES, LB_RESETCONTENT, 0, 0);
			for (const auto& entry : dialog.profiles)
			{
				const auto label = entry.name == entry.host ? entry.name : entry.name + L" (" + entry.host + L")";
				SendDlgItemMessageW(window, IDC_TERM_SSH_PROFILES, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
			}
			if (!dialog.profiles.empty())
			{
				selection = (std::min)(selection, static_cast<int>(dialog.profiles.size()) - 1);
				SendDlgItemMessageW(window, IDC_TERM_SSH_PROFILES, LB_SETCURSEL, selection, 0);
			}
			EnableWindow(GetDlgItem(window, IDC_TERM_SSH_EDIT), !dialog.profiles.empty());
			EnableWindow(GetDlgItem(window, IDC_TERM_SSH_COPY), !dialog.profiles.empty());
			EnableWindow(GetDlgItem(window, IDC_TERM_SSH_REMOVE), !dialog.profiles.empty());
		}

		bool editSsh(HWND owner, HINSTANCE module, SshSettings& profile, bool connect = false)
		{
			SshEditor editor{module, profile, connect};
			const auto result = DialogBoxParamW(module, MAKEINTRESOURCEW(IDD_TERMINAL_SSH_PROFILE),
				owner, sshProc, reinterpret_cast<LPARAM>(&editor));
			if (result == -1)
				message(owner, L"The SSH configuration dialog could not be opened.");
			return result == IDOK;
		}

		bool storeSsh(const std::wstring& file, const SshSettings& profile, bool add, bool remove)
		{
			return update(file, [&](auto& data)
			{
				const auto it = std::find_if(data.ssh.begin(), data.ssh.end(), [&](const auto& entry) { return entry.id == profile.id; });
				if (add)
				{
					if (it != data.ssh.end())
						return false;
					data.ssh.push_back(profile);
				}
				else if (it == data.ssh.end())
					return false;
				else if (remove)
					data.ssh.erase(it);
				else
					*it = profile;
				return true;
			});
		}

		INT_PTR CALLBACK sshSettingsProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
		{
			if (msg == WM_INITDIALOG)
			{
				SetWindowLongPtrW(window, DWLP_USER, lp);
				refreshSshList(window, *reinterpret_cast<SshDialog*>(lp), 0);
				return TRUE;
			}
			if (msg != WM_COMMAND)
				return FALSE;

			const int id = LOWORD(wp);
			if (id == IDCANCEL)
			{
				EndDialog(window, IDCANCEL);
				return TRUE;
			}
			const bool add = id == IDC_TERM_SSH_ADD;
			const bool remove = id == IDC_TERM_SSH_REMOVE;
			const bool edit = id == IDC_TERM_SSH_EDIT ||
				(id == IDC_TERM_SSH_PROFILES && HIWORD(wp) == LBN_DBLCLK);
			const bool copy = id == IDC_TERM_SSH_COPY;
			if (!add && !remove && !edit && !copy)
				return FALSE;
			auto& dialog = *reinterpret_cast<SshDialog*>(GetWindowLongPtrW(window, DWLP_USER));
			const int selected = static_cast<int>(SendDlgItemMessageW(window, IDC_TERM_SSH_PROFILES, LB_GETCURSEL, 0, 0));
			if (!add && (selected < 0 || static_cast<size_t>(selected) >= dialog.profiles.size()))
				return TRUE;

			auto profile = add ? SshSettings{} : dialog.profiles[selected];
			if (copy)
			{
				profile.id.clear();
				profile.name += L" Copy";
			}
			if (remove)
			{
				const auto text = L"Remove the SSH configuration \"" + profile.name + L"\"?";
				if (MessageBoxW(window, text.c_str(), L"SSH Configurations",
					MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES)
					return TRUE;
			}
			else if (!editSsh(window, dialog.module, profile))
				return TRUE;
			if (add || copy)
				profile.id = newId();
			if (profile.id.empty() || !storeSsh(dialog.file, profile, add || copy, remove))
			{
				message(window, L"The SSH configuration could not be saved. Close and reopen this dialog if the settings changed elsewhere.");
				return TRUE;
			}
			Settings data;
			if (load(dialog.file, data))
			{
				dialog.profiles = std::move(data.ssh);
				const auto it = std::find_if(dialog.profiles.begin(), dialog.profiles.end(),
					[&](const auto& entry) { return entry.id == profile.id; });
				refreshSshList(window, dialog, it == dialog.profiles.end() ? selected : static_cast<int>(it - dialog.profiles.begin()));
			}
			return TRUE;
		}
	}

	Profiles::Profiles(HINSTANCE module, const std::wstring& configDir)
		: _module(module), _file((fs::path(configDir) / L"terminal-profiles.xml").wstring())
	{
	}

	std::vector<Profile> Profiles::list() const
	{
		Settings data;
		load(_file, data);
		auto result = localProfiles(data.local);
		for (const auto& ssh : data.ssh)
		{
			if (auto profile = sshProfile(ssh, data.local))
				result.push_back(std::move(*profile));
		}
		return result;
	}

	Profile Profiles::defaultLocal() const
	{
		Settings data;
		load(_file, data);
		auto locals = localProfiles(data.local);
		const auto it = std::find_if(locals.begin(), locals.end(), [&](const auto& profile) { return profile.id == data.local.shell; });
		return it != locals.end() ? *it : locals.empty() ? Profile{} : locals.front();
	}

	std::optional<Profile> Profiles::newSsh(HWND owner)
	{
		if (!isFile(systemPath(L"OpenSSH\\ssh.exe")))
		{
			message(owner, L"The Windows OpenSSH Client is required to start an SSH session.");
			return std::nullopt;
		}
		SshSettings value;
		if (!editSsh(owner, _module, value, true))
			return std::nullopt;
		value.id = newId();
		if (value.id.empty() || !storeSsh(_file, value, true, false))
		{
			message(owner, L"The SSH configuration could not be saved. Check that the configuration directory is writable and try again.");
			return std::nullopt;
		}
		Settings data;
		load(_file, data);
		return sshProfile(value, data.local);
	}

	TerminalViewSettings Profiles::viewSettings() const
	{
		Settings data;
		load(_file, data);
		const auto& fonts = data.fonts;
		TerminalFontSettings appearance;
		const bool automaticSecondFallback = !fonts.fallback2 && (!fonts.fallback || !fonts.fallback->empty());
		if (!fonts.font || !fonts.fallback || automaticSecondFallback)
			appearance = automaticFonts(automaticSecondFallback && fonts.font && !fonts.font->empty());
		if (fonts.font)
			appearance.font = *fonts.font;
		if (fonts.fallback)
			appearance.fallback = *fonts.fallback;
		if (fonts.fallback2)
			appearance.fallback2 = installedFallback2(*fonts.fallback2);
		else if (!automaticSecondFallback)
			appearance.fallback2.clear();
		appearance.size100 = fonts.size100;
		appearance.ligatures = fonts.ligatures;
		appearance.lineSpacing100 = fonts.lineSpacing100;
		appearance.columnSpacing100 = fonts.columnSpacing100;
		return {std::move(appearance), data.typeahead};
	}

	bool Profiles::saveFontSize(int size100) const
	{
		if (size100 < 100)
			return false;
		return update(_file, [size100](Settings& settings)
		{
			settings.fonts.size100 = size100;
			return true;
		});
	}

	bool Profiles::settings(HWND owner, bool ssh)
	{
		Settings data;
		if (!load(_file, data))
		{
			message(owner, L"The terminal settings file could not be read.");
			return false;
		}
		INT_PTR result;
		if (ssh)
		{
			SshDialog dialog{_module, _file, std::move(data.ssh)};
			result = DialogBoxParamW(_module, MAKEINTRESOURCEW(IDD_TERMINAL_SSH_SETTINGS),
				owner, sshSettingsProc, reinterpret_cast<LPARAM>(&dialog));
		}
		else
		{
			auto shells = detectedShells();
			shells.push_back({L"local.custom", L"Custom Shell", {}, {}});
			LocalDialog dialog{_file, std::move(data.local), std::move(data.fonts), data.typeahead, std::move(shells), {}};
			result = DialogBoxParamW(_module, MAKEINTRESOURCEW(IDD_TERMINAL_LOCAL_SETTINGS),
				owner, localProc, reinterpret_cast<LPARAM>(&dialog));
		}
		if (result == -1)
			message(owner, L"The terminal settings dialog could not be opened.");
		return !ssh && result == IDOK;
	}
}
