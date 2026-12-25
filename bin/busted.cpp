/**
 * @file busted.cpp
 * @brief Standalone executable launcher for the busted unit testing tool.
 * 
 * This launcher embeds the main 'bin/busted' script as a hex-encoded byte array 
 * (generated via CMake) to eliminate the need for an external script file in the 
 * binary directory. 
 * 
 * Key Features:
 * - Portable Execution: Resolves the installation prefix dynamically relative
 *   to the EXE location.
 * - Environment Setup: Automatically configures Lua's 'package.path' and
 *   'package.cpath' using a custom C++/Lua bridge to find shared libraries and
 *   modules in the system-independent 'share' and 'lib' directories.
 * - Runtime Environment: Sets up the process like OneLuaPro's lua.exe does
 *   (lua.dll from 'lib/lua/<M.m>', CURL_CA_INFO pointing to the shipped CA
 *   bundle 'etc/ssl/cert.pem' if unset, 'lib/3rdparty' prepended to PATH).
 * - Interpreter in arg[-1]: Names the lua.exe next to this EXE, as if the
 *   script had been started with 'lua busted'. Specs use it to start a second
 *   Lua, e.g. with Penlight's app.lua().
 * - Exit Code: 0 if all tests passed, non-zero if tests failed or if busted
 *   itself stopped with a Lua error.
 * - Encoding Safety: Uses UTF-8 conversion for Windows WideChar paths to ensure 
 *   compatibility with the Lua interpreter.
 *
 * -----------------------------------------------------------------------------
 * MIT License
 * 
 * Copyright (c) 2026 The OneLuaPro project authors
 * 
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 * 
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 * 
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 * -----------------------------------------------------------------------------
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string>
#include <vector>

#ifdef USE_PATHCCH
// newer, but incompatible with Win7 due to missing api-ms-win-core-path-l1-1-0.dll
#include <pathcch.h>
#define MAX_PATH_BUFFER PATHCCH_MAX_CCH
#else
// older, but compatible with Win7
#include <shlwapi.h>
#define MAX_PATH_BUFFER 32768 // same as PATHCCH_MAX_CCH
#endif

#include <lua.hpp>
#include "busted_source.h"

#define appName "busted.exe"

static std::string WideCharToUTF8(LPCWSTR text) {
  if (!text) return std::string();
  int size_needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
  if (size_needed <= 0) return std::string();
  std::vector<char> buffer(size_needed);
  WideCharToMultiByte(CP_UTF8, 0, text, -1, buffer.data(), size_needed, NULL, NULL);
  return std::string(buffer.data());
}

static const char *setPaths = R"(
function setPaths(basePath, paths, cpaths)
   local cleanBase = basePath:gsub("\\+$", "")
   local function process(list)
      local result = {}
      local isRelative = false
      for _, v in ipairs(list) do
	 if v == "<RELATIVE>" then
	    isRelative = true
	 else
	    local entry = v:gsub("^\\+", ""):gsub("\\+$", "")
	    if isRelative then
	       table.insert(result, entry)
	    else
	       table.insert(result, cleanBase .. "\\" .. entry)
	    end
	 end
      end
      return table.concat(result, ";")
   end
   package.path = process(paths)
   package.cpath = process(cpaths)
end
)";

static const char* LUA_PATHS[] = {
  R"(bin\lua\?.lua)",
  R"(bin\lua\?\init.lua)",
  R"(bin\?.lua)",
  R"(bin\?\init.lua)",
  "share\\lua\\" LUA_VERSION_MAJOR "." LUA_VERSION_MINOR "\\?.lua",
  "share\\lua\\" LUA_VERSION_MAJOR "." LUA_VERSION_MINOR "\\?\\init.lua",
  "<RELATIVE>",		// Sentinel, relative paths from here
  R"(.\?.lua)",
  R"(.\?\init.lua)",
  NULL			// End of List
};

static const char* LUA_CPATHS[] = {
  R"(bin\?.dll)",
  "lib\\lua\\" LUA_VERSION_MAJOR "." LUA_VERSION_MINOR "\\?.dll",
  R"(bin\loadall.dll)",
  "<RELATIVE>",		// Sentinel, relative paths from here
  R"(.\?.dll)",
  NULL			// End of List
};

/* Sets the environment variable 'name' to the absolute path of 'file', but
 * only if the user has not set it already and the file really exists.
 * Same logic as setPathVarIfUnset() in OneLuaPro's lua.c. */
static void SetPathVarIfUnset(const wchar_t *name, const wchar_t *file) {
  wchar_t full[MAX_PATH_BUFFER];
  if (GetEnvironmentVariableW(name, NULL, 0) != 0)
    return;  /* respect the user's own setting */
  if (_wfullpath(full, file, MAX_PATH_BUFFER) == NULL)
    return;  /* resolves '..' and fails if the buffer is too small */
  DWORD attr = GetFileAttributesW(full);
  if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
    return;  /* no bundle shipped: leave the variable alone */
  _wputenv_s(name, full);
}

/* Returns true if 'dir' (already normalized by _wfullpath) is an entry of
 * the semicolon-separated 'pathList'. Entries are normalized as well, so
 * e.g. 'C:\Apps\OneLuaPro\bin\..\lib\3rdparty' (as set by lua.exe for its
 * child processes) matches 'C:\Apps\OneLuaPro\lib\3rdparty'. */
static bool PathListContains(const std::wstring &pathList, const wchar_t *dir) {
  size_t start = 0;
  while (start <= pathList.size()) {
    size_t end = pathList.find(L';', start);
    if (end == std::wstring::npos) end = pathList.size();
    std::wstring entry = pathList.substr(start, end - start);
    while (!entry.empty() && (entry.back() == L'\\' || entry.back() == L'/'))
      entry.pop_back();
    if (!entry.empty()) {
      wchar_t full[MAX_PATH_BUFFER];
      const wchar_t *cmp = _wfullpath(full, entry.c_str(), MAX_PATH_BUFFER)
	? full : entry.c_str();
      if (_wcsicmp(cmp, dir) == 0) return true;
    }
    start = end + 1;
  }
  return false;
}

static void SetupRuntimeEnvironment(const wchar_t *binDir) {
  /* PORTABLE CA BUNDLE RESOLUTION FOR OneLuaPro:
   * Same as in OneLuaPro's lua.exe. The bundle is resolved relative to the
   * executable: '/bin/../etc/ssl/cert.pem'. CURL_CA_INFO is read e.g. by
   * Lua-cURLv3; without it every HTTPS request fails certificate checks.
   * Values set by the user win. _wputenv_s keeps the change local to
   * this process and its children. It must happen before any module is
   * loaded, as DLLs with a static CRT copy the environment at load time. */
  wchar_t certPath[MAX_PATH_BUFFER];
  int certLen = _snwprintf(certPath, MAX_PATH_BUFFER,
			   L"%s\\..\\etc\\ssl\\cert.pem", binDir);
  if (certLen > 0 && certLen < MAX_PATH_BUFFER) {
    SetPathVarIfUnset(L"CURL_CA_INFO", certPath);
  }

  /* THIRD-PARTY DLL FOLDER FOR OneLuaPro:
   * Same as in OneLuaPro's lua.exe. User-supplied runtime DLLs (e.g. Oracle
   * Instant Client) go to '/lib/3rdparty'. The folder is put in FRONT of PATH
   * of this process only, so that specs loading modules like luasql.oci8
   * find their dependencies. Unlike lua.exe, the entry is normalized and not
   * added twice (e.g. when busted.exe is started from lua.exe via os.execute). */
  wchar_t extDir[MAX_PATH_BUFFER];
  int extLen = _snwprintf(extDir, MAX_PATH_BUFFER, L"%s\\..\\lib\\3rdparty", binDir);
  if (extLen > 0 && extLen < MAX_PATH_BUFFER) {
    wchar_t fullExtDir[MAX_PATH_BUFFER];
    if (_wfullpath(fullExtDir, extDir, MAX_PATH_BUFFER) == NULL)
      return;
    wchar_t *oldPath = NULL;
    size_t oldLen = 0;
    _wdupenv_s(&oldPath, &oldLen, L"PATH");
    std::wstring current = oldPath ? oldPath : L"";
    free(oldPath);
    if (PathListContains(current, fullExtDir))
      return;
    std::wstring newPath = fullExtDir;
    if (!current.empty()) {
      newPath += L";";
      newPath += current;
    }
    _wputenv_s(L"PATH", newPath.c_str());
  }
}

static void SetupDeterministicDllResolution(){
  /* DETERMINISTIC DLL RESOLUTION FOR ONELUAPRO:
   * To keep the '/bin' directory clean, we do not load 'lua.dll' from there.
   * Instead, we redirect the search to 'lib/lua/<MAJOR>.<MINOR>/'.
   *
   * IMPORTANT ARCHITECTURAL NOTE:
   * This requires the executable to be linked with the '/DELAYLOAD:lua.dll'
   * linker option and against 'delayimp.lib'.
   * Delay-loading ensures that the process starts FIRST, allowing this
   * code to set the custom search path BEFORE the OS tries to find the DLL.
   *
   * This guarantees that the interpreter and all DLL-plugins share the exact
   * same DLL instance, which is e.g. critical for thread-pool stability. */
  wchar_t exePath[MAX_PATH];
  if (GetModuleFileNameW(NULL, exePath, MAX_PATH) > 0) {
    wchar_t *lastSlash = wcsrchr(exePath, L'\\');
    if (lastSlash) {
      /* Strip executable name (e.g., 'lua.exe') to get the base '/bin' folder */
      *lastSlash = L'\0';
      /* Construct the relative path to the versioned library folder.
       * The LUAI_TOWSTR macros inject the version numbers from 'lua.h' at
       * compile time. */
      wchar_t dllDir[MAX_PATH];
      _snwprintf(dllDir, MAX_PATH,
		 L"%s\\..\\lib\\lua\\"
		 LUAI_TOWSTR(LUA_VERSION_MAJOR_N)
		 L"."
		 LUAI_TOWSTR(LUA_VERSION_MINOR_N),exePath);
      /* Inject custom search path at the top of the DLL search order.
       * Since lua.dll is delay-loaded, it will be successfully
       * found in the version-specific sub-directory. */
      SetDllDirectoryW(dllDir);

      /* Same environment as lua.exe: CA bundle and lib\3rdparty in PATH */
      SetupRuntimeEnvironment(exePath);
    }
  }
}

/* Returns the full path of the 'lua.exe' in 'binDir' as UTF-8, or an empty
 * string if there is no such file. */
static std::string FindLuaExe(const wchar_t *binDir) {
  std::wstring luaExe = std::wstring(binDir) + L"\\lua.exe";
  DWORD attr = GetFileAttributesW(luaExe.c_str());
  if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
    return std::string();
  return WideCharToUTF8(luaExe.c_str());
}

int main(int argc, char** argv) {

  // Modity DLL search path
  SetupDeterministicDllResolution();

  // Determine path, where appName is currently located
  WCHAR installPrefix[MAX_PATH_BUFFER];
  if (!GetModuleFileNameW(NULL, installPrefix, MAX_PATH_BUFFER)) {
    fprintf(stderr, "%s: Could not find executable path.\n", appName);
    return 1;
  }

  // Navigate two levels up from <INSTALL_PREFIX>/bin/busted.exe to <INSTALL_PREFIX>
  // and look for lua.exe in <INSTALL_PREFIX>/bin on the way
#ifdef USE_PATHCCH
  PathCchRemoveFileSpec(installPrefix, PATHCCH_MAX_CCH);
  std::string luaExe = FindLuaExe(installPrefix);
  PathCchRemoveFileSpec(installPrefix, PATHCCH_MAX_CCH);
#else
  PathRemoveFileSpecW(installPrefix);
  std::string luaExe = FindLuaExe(installPrefix);
  PathRemoveFileSpecW(installPrefix);
#endif
  std::string utf8Prefix = WideCharToUTF8(installPrefix);

  // Create new Lua state
  lua_State *L = luaL_newstate();
  if (!L) {
    fprintf(stderr, "%s: Failed to create Lua state.\n", appName);
    return 1;
  }

  // Open standard libs
  luaL_openlibs(L);

  // hand-over command-line args to lua by setting global table arg
  lua_newtable(L);
  for (int i = 0; i < argc; i++) {
    lua_pushstring(L, argv[i]);
    lua_rawseti(L, -2, i);
  }
  // arg[-1] is the interpreter, like in 'lua busted'; stays nil without lua.exe
  if (!luaExe.empty()) {
    lua_pushstring(L, luaExe.c_str());
    lua_rawseti(L, -2, -1);
  }
  lua_setglobal(L, "arg");

  // Globally register function setPaths()
  luaL_dostring(L, setPaths);

  // Putsh function on stack
  lua_getglobal(L, "setPaths");

  // Push 1st arg (the INSTALL_PREFIX)
  lua_pushstring(L, utf8Prefix.c_str());

  // Push 2nd arg (table of paths for package.path)
  lua_newtable(L);
  for (int i = 0; LUA_PATHS[i] != NULL; ++i) {
    lua_pushstring(L, LUA_PATHS[i]);
    lua_rawseti(L, -2, i + 1);
  }

  // Push 3rd arg (table of paths for package.cpath)
  lua_newtable(L);
  for (int i = 0; LUA_CPATHS[i] != NULL; ++i) {
    lua_pushstring(L, LUA_CPATHS[i]);
    lua_rawseti(L, -2, i + 1);
  }

  // Run function
  if (lua_pcall(L, 3, 0, 0) != 0) {
    fprintf(stderr, "%s: Error setting paths: %s\n", appName, lua_tostring(L, -1));
  }
  // Lua state now fully initialized with all standard search paths

  // Failed tests do not get past lua_pcall(), busted calls os.exit(1) for them.
  // This is for Lua errors that nobody caught.
  int exitCode = EXIT_FAILURE;

  // Use loadbuffer, because it works with byte-arrays ans sizes
  if (luaL_loadbuffer(L, (const char*)busted_source_bytes,
		      busted_source_size, "@bin/busted") == LUA_OK) {
    // Execute the chunk
    if (lua_pcall(L, 0, LUA_MULTRET, 0) == LUA_OK) {
      exitCode = EXIT_SUCCESS;
    }
    else {
      fprintf(stderr, "%s: Runtime error: %s\n", appName, lua_tostring(L, -1));
    }
  }
  else {
    fprintf(stderr, "%s: Syntax error in embedded code: %s\n", appName, lua_tostring(L, -1));
  }

  lua_close(L);
  return exitCode;
}
