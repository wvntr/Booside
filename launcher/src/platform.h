// What differs between Linux, Windows and macOS for the launcher: file names, folders, the environment, and (Windows) starting
// programs with their output read through a pipe. Paths are UTF-8 with '/' on both; on Windows the program runs with
// UTF-8 as its code page (runtime/win32/utf8.manifest), so the C library's file functions take them as they are.
#pragma once
#include <string>
#include <vector>

// The project as the player sees it: the name in the window title, the screens, the shortcut and messages; the id of
// its windows and desktop entry; the GitHub repository whose releases the launcher updates itself from ("owner/name";
// empty: it never looks). A project made from the template sets these three.
#define APP_NAME "Booside"
#define APP_ID "recomp"
#define UPDATE_REPO "wvntr/Booside"
// this program's file name, in build/ and (a release) at the top of the folder
#define LAUNCHER_NAME "booside"

#ifdef _WIN32
#define HL_EXE ".exe"
#else
#define HL_EXE ""
#endif
// the files the build makes in build/ (tools/hlbuild/src/target.rs)
#define BUILT_VERSION "built_version"    // in build/: the launcher release that last finished a build
inline const char* const GAME_EXE = "hotel-luigi-runtime" HL_EXE;
#ifdef _WIN32
inline const char* const GAME_LIB = "game.dll";
#elif defined(__APPLE__)
inline const char* const GAME_LIB = "game.dylib";
#else
inline const char* const GAME_LIB = "game.so";
#endif

bool make_dir(const std::string& path);
// setenv(name, value, overwrite)
void set_env(const char* name, const std::string& value, bool overwrite);
void unset_env(const char* name);
bool change_dir(const std::string& path);
// a program file that can be started (on Windows: that exists)
bool is_program(const std::string& path);
// A shortcut that starts `program --play` (#143): on Windows "<APP_NAME>.lnk" in `desktop`; on Linux <APP_ID>.desktop
// in the application menu and, when there is one, in `desktop` (a folder ending in a separator, or empty); on macOS
// "<APP_NAME>.command" in `desktop`, a script Finder starts with a double click. `icon` is
// the Linux entry's picture; the Windows one shows the program's own. Made again, it replaces the old one. *said: where
// it is now, or why not.
bool create_shortcut(const std::string& desktop, const std::string& program, const std::string& icon, std::string* said);

#ifdef _WIN32
std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);

// A program started with its standard output and error going into one pipe (or a file), without a console window, in
// a job of its own so that stop() also ends what it started (the compilers of a build).
class ChildProcess {
public:
	ChildProcess() = default;
	ChildProcess(const ChildProcess&) = delete;
	ChildProcess& operator=(const ChildProcess&) = delete;
	~ChildProcess();
	// argv[0] is the program; cwd may be empty. log_file: write the output there instead of the pipe.
	bool start(const std::vector<std::string>& argv, const std::string& cwd, const std::string& log_file = "");
	// what the pipe holds now, without waiting
	std::string read_available();
	// true once it has ended; its exit code in *code
	bool finished(int* code);
	bool wait(int* code, unsigned ms);
	void stop();
	bool running() const { return process != nullptr; }
	void reset();                        // lets go of it (its handles), running or not

private:
	void* process = nullptr;
	void* job = nullptr;
	void* pipe = nullptr;
};
#endif
