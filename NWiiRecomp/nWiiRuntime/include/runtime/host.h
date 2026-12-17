// What differs between the systems the runtime runs on (Linux, Windows): the player's folders, running
// other programs, restarting itself. (Local addition for Harvest Moon: Animal Parade, RBIEE9.)
//
// Folders: the XDG variables when set (on any system: the tests set them), else
//   Linux:   ~/.local/share, ~/.cache, ~/.config, ~/Pictures
//   Windows: %APPDATA% (data and settings), %LOCALAPPDATA% (cache), the Pictures folder
// each with the program's own folder inside added by the caller (nwii-animal-parade).
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace nwii::runtime::host {

// a path as UTF-8 text (what the rest of the runtime keeps paths in), and back
std::string Utf8(const std::filesystem::path &p);
std::filesystem::path FromUtf8(const std::string &s);

std::filesystem::path HomeDir();
std::filesystem::path DataHome();
std::filesystem::path CacheHome();
std::filesystem::path ConfigHome();
std::filesystem::path PicturesDir();
// "~/x" -> the home folder's x (other paths as they are)
std::string ExpandHome(const std::string &p);

// a program's file name on this system ("wit" -> "wit.exe" on Windows)
std::string ExeName(const std::string &name);
// whether p is a program that can be run
bool Runnable(const std::filesystem::path &p);
// the folders in PATH
std::vector<std::filesystem::path> PathDirs();
// this program's own file
std::filesystem::path SelfExe();
// the Python to run the mod builder with: NWII_PYTHON (a release's launcher sets its own), else
// python3 (python on Windows)
std::string Python();

// a running program, for stopping it from another thread
struct Process {
  std::atomic<intptr_t> id{0};  // (the process id; 0 when none runs)
  void Stop();                  // asks it to end (Linux: SIGTERM; Windows: ends it)
};
// Runs a program (args[0]: its file; no shell), its output (stdout and stderr together) to on_output
// as it comes; returns its exit status (-1: it couldn't start). env: extra NAME=value settings for it.
int Run(const std::vector<std::string> &args, const std::function<void(const std::string &)> &on_output,
        Process *proc = nullptr, const std::vector<std::string> &env = {});
// Runs a program and returns its output; *status: its exit status (-1: it couldn't start)
std::string Capture(const std::vector<std::string> &args, int *status = nullptr,
                    const std::vector<std::string> &env = {});

// replaces this program with a new run of itself with these arguments (args[0] included); returns
// only if that failed
void Restart(const std::vector<std::string> &args);

// Sleeps about this many microseconds: for the short waits of threads that poll for work. (Windows'
// own sleeps last a millisecond at best, 15.6 at worst: there a high-resolution timer is used, and
// every minute the log tells how long these sleeps really took.)
void SleepUs(int64_t us);

// Windows: waits until the desktop compositor has put its next picture together (false: it can't, or
// this isn't Windows). refresh: the compositor's count of the display's refreshes so far.
bool WaitForCompositor();
bool CompositorRefresh(uint64_t &refresh);

// The calling thread's CPU time in ms. (Windows' own per-thread clock moves in steps of 15.6 ms, far
// too coarse to time a part of a frame: there it's counted in processor cycles.)
double ThreadCpuMs();

// Puts the calling thread behind the game's own threads (for work in the background)
void BackgroundThread();

// Windows can take 3-5 ms to open even a tiny file, every time (a virus scanner looks at each), and
// entering an area opens hundreds. There the game's files and the texture cache's are opened once, by
// threads in the background from the start on, and kept open. (NWII_NOKEEPOPEN=1: not, to compare.)
bool KeepsFilesOpen();  // whether this is such a system
// Reads from a file kept open (opened now if it isn't yet); returns the bytes read, -1: can't open it.
// Any thread. Elsewhere it opens, reads and closes.
int64_t ReadKept(const std::string &path, uint64_t offset, void *dst, size_t len);
// the whole file, the same way
bool ReadKeptWhole(const std::string &path, std::vector<uint8_t> &out);
// Work for those threads: `first` goes before what is already waiting
void InBackground(std::vector<std::function<void()>> work, bool first = false);
// For a file read a little at a time as it plays (music, films): has the part after `offset` read in
// the background, so the system has it in memory when the game asks. Does nothing elsewhere.
void ReadAhead(const std::string &path, uint64_t offset);

// Windows: the log (standard output, when it goes to a file) is written by a thread of its own, so
// that a disk which takes its time never holds up the game. DrainLog: writes what is left, at the end.
void LogInBackground();
void DrainLog();

}  // namespace nwii::runtime::host
