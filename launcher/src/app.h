// The launcher: one SDL window, RmlUi screens on SDL's GPU API (ui/launcher.rml), the build (BuildRunner) and the start
// of the game (game_host). Screens: title menu, first run (the dump), building, mods, settings.
#pragma once
#include "build_runner.h"
#include "config.h"
#include "RmlUi_Platform_SDL.h"
#include "ui_render.h"
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

/* test aid: LAUNCHER_SLOWMO=<n> slows every animation n times (RmlUi's clock), so frames of a 0.3 s motion can be grabbed */
struct SlowSystem : SystemInterface_SDL
{
	double slow = 1;
	std::FILE* log_file = nullptr;
	std::string last_error;
	explicit SlowSystem(SDL_Window* w, std::FILE* log = nullptr) : SystemInterface_SDL(w), log_file(log)
	{
		if (const char* e = std::getenv("LAUNCHER_SLOWMO"))
			slow = std::max(1.0, std::atof(e));
	}
	double GetElapsedTime() override { return SystemInterface_SDL::GetElapsedTime() / slow; }
	bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
	{
		if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT || type == Rml::Log::LT_WARNING)
		{
			if (log_file)
			{
				const char* tag = type == Rml::Log::LT_WARNING ? "warn" : "error";
				std::fprintf(log_file, "rmlui [%s]: %s\n", tag, message.c_str());
				std::fflush(log_file);
			}
			if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT)
				last_error = message;
		}
		return SystemInterface_SDL::LogMessage(type, message);
	}
	// RmlUi's own drops a query (it rebuilds the path from the URL's parts); ui_render.cpp reads a picture's "?a=" alpha
	void JoinPath(Rml::String& out, const Rml::String& document, const Rml::String& path) override
	{
		const size_t q = path.find('?');
		SystemInterface_SDL::JoinPath(out, document, path.substr(0, q));
		if (q != Rml::String::npos)
			out += path.substr(q);
	}
};

struct CheckRow { Rml::String text, right, state; };
struct StepRow { Rml::String num, name, note, right, state; };
struct ModRow { Rml::String name, note, kind; bool on = true; };
struct SettingRow { Rml::String name, note, value; int index = 0; Rml::String bump = "none"; bool off = false; };   // index: the row in setting_defs(); bump: the value's nudge animation after a change
struct MenuRow { Rml::String label, tag; std::string action; bool dim = false; };   // a bar of the title's staircase

// --prepare [dump2native setup's arguments]: the build without a window. Prints
// "progress <0..1> <text>" lines; ends with the build's exit code, and leaves build/built_version as the build screen does.
int prepare_build(const char* argv0, const std::vector<std::string>& args);

class App {
public:
	~App();
	bool init(int argc, char** argv);
	int run();

private:
	Paths paths;
	std::FILE* log_file = nullptr;
	std::string log_path;
	bool gpu_claimed = false;
	bool rml_inited = false;
	bool draw_err_logged = false;
	SDL_Window* window = nullptr;
	SDL_GPUDevice* gpu = nullptr;
	std::unique_ptr<UiRender> render;
	std::unique_ptr<SlowSystem> system;
	TextInputMethodEditor_SDL ime;
	Rml::Context* ctx = nullptr;
	Rml::DataModelHandle model;
	std::vector<SDL_Gamepad*> pads;
	Rml::Input::KeyIdentifier last_nav_key = Rml::Input::KI_UNKNOWN;
	Uint64 last_nav_ms = 0;
	SDL_JoystickID last_nav_pad = 0;
	bool last_nav_from_pad = false;
	int prompts = 4;                // footer hints: 1 Switch, 2 PlayStation, 3 Xbox, 4 keyboard
	bool prompts_fixed = false;     // [general] button_prompts names one; else they follow what was used last
	void prompts_read();
	void prompts_use(int family);
	void prompts_use(SDL_Gamepad* pad);
	std::vector<std::vector<Rml::byte>> font_data;

	// what the screens show (the data model "hl")
	Rml::String screen = "title";
	bool built = false, status_bad = false;
	Rml::String status_title, status_line, footer_info, version;
	std::vector<MenuRow> menu;
	Rml::String update_tag;            // a newer release to install, or empty
	bool stale = false;                // built by another release than this launcher
	Rml::String dump;
	Rml::String update_file, keys_file;   // with a package (.nup/.xci/.nsp) as the dump: its update's .nup/.nsp and the prod.keys
	bool is_package = false;              // the dump is a package, not a folder (kept in step with the box by tick)
	bool is_nup = false;                  // and that package is a .nup: no keys
	bool checking = false, verified = false;
	bool move_dump = false;   // setup moves the dump's game data into the build folder instead of copying it
	bool dump_modified = false;    // the last check found files that differ from the supported version
	bool accept_modified = false;  // setup runs with --accept-modified: such a dump is used anyway
	std::vector<CheckRow> checks;
	bool building = false, converting = false;   // converting: the textures (building is true then too)
	float progress = 0;
	int percent = 0;
	Rml::String phase, build_aside, build_line, build_error;
	bool show_log = false;             // the build screen's log box
	std::vector<StepRow> steps;
	std::vector<Rml::String> log;
	std::vector<ModRow> mods;
	std::vector<ModEntry> mod_entries;
	Rml::String mods_summary, mods_error;
	bool mods_rebuild = false;
	std::vector<SettingRow> settings;  // the rows of the tab shown
	int tab = 0;
	bool leaving = false;                  // a screen is on its way out (its leaving animations play); next_screen then opens
	Rml::String next_screen; double leave_at = 0;
	int bump_row = -1, bump_n = 0;         // the setting row changed last, and how many times in a row, signed by the last way
	Rml::String app_name = APP_NAME;
	Rml::String tex_note, tex_action, tex_switch;  // settings: the converted textures (#54); tex_switch: "Turn off"/"Turn on" (#136)
	bool tex_remove = false;
	Rml::String shortcut_note = "Starts the game without the launcher";   // settings: the desktop shortcut (#143), then where it is
	Rml::String vendor_note;               // settings, Upscaling: the vendors' upscaler files (dump2native runtimes), or the download's state
	Rml::String vendor_why;                // why the last download failed, whole
	bool get_dlss = false, get_fsr4 = false, get_xess = false, vendor_row = false;   // their Get buttons; vendor_row: this system uses one of them
	int vendor_seen = 0;                   // the download's state as the row last showed it

	// work for the main loop
	BuildRunner runner;
	enum class Job { none, verify, build, textures } job = Job::none;
	bool running = true, want_play = false, want_focus = true, dirty = true;
	int program = 0;                   // the program the next Play starts (game_host.h; a program switch sets it)
	bool after_switch = false;
	bool play_only = false;            // --play: the game starts at once, and the launcher ends with it
	bool update_offered = false;       // --play held for a newer release once; Play then starts the game and still ends with it
	bool play_after_stop = false;      // Play during the texture conversion: it is stopped, and the game starts when it has
	bool typed = false;                // the dump folder's box was typed or clicked in since the screen opened
	int returned_code = -1;            // --returned <code>: the game just ended
	std::mutex picked_mutex;
	std::string picked_folder;         // from the folder or file dialog (another thread)
	std::string picked_what;           // which box it is for: "" the dump, "update", "keys"
	bool picked = false;
	SDL_AudioStream* sound_stream = nullptr;   // navigation sounds (issue 141): open from the first one until Play
	bool sound_failed = false;
	Rml::Element* last_focus = nullptr;        // the control the focus was in at the last frame
	int update_seen = 0;               // the update's state and line as the title last showed them
	Rml::String update_message;

	void open_log();
	void close_log();
	void log_line(const char* fmt, ...);
	void fail(const std::string& message);
	bool create_window();
	bool create_ui();
	void bind_model();
	void handle(SDL_Event& ev);
	bool key(Rml::Input::KeyIdentifier k);
	void hover_focus();
	bool hint_click(float x);
	void back();
	void tick();
	void draw();
	void rescale();
	void focus_first();

	void go(const Rml::String& to);
	void go_now(const Rml::String& to);
	void refresh_title();
	void refresh_build();
	void refresh_mods();
	void refresh_settings();
	void set_tab(int t);
	void step_setting(int index, int dir);
	void convert_textures();
	void remove_textures();
	void switch_textures();
	void get_runtimes(const char* vendor);
	void toggle_mod(int index);
	void check_dump();
	void start_build();
	void browse(const std::string& what);
	std::vector<std::string> dump_args() const;
	void play();
	void release_window();
	void sound(int which);
	void close_sound();
};
