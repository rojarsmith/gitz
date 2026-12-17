// gitz - terminal output: colors, and short explanations of git's errors.
//
// What gitz prints to a terminal is meant to be read at a glance:
//   - the status tag of each row is colored (OK green, FAILED red, the
//     warnings yellow), with plain ANSI escape codes;
//   - a FAILED row puts its reason on indented lines below it, cut down to
//     the line or two of git's message that matter, plus a short hint.
// Everything stays ASCII: legacy Windows console code pages (cp950, cp437)
// show box-drawing characters and emoji as garbage. Report files never get
// colors and keep git's whole message.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace gitz {

// --color auto|always|never
enum class ColorMode { Auto, Always, Never };
std::optional<ColorMode> parseColorMode(const std::string& text);

// True when gitz's stdout is a terminal that shows ANSI colors. On Windows
// this also switches the console to virtual-terminal mode (Windows 10 and
// later); when that fails (an old console), the answer is false. A pipe to
// an MSYS / Cygwin terminal (Git Bash's mintty) counts as a terminal.
// Output redirected to a file or another program is never a terminal.
bool prepareColorTerminal();

// Whether to color the output. auto: only on a terminal, never when the
// NO_COLOR variable is set to anything but "" (https://no-color.org) or
// TERM is "dumb". always and never win over both.
bool useColor(ColorMode mode, bool terminal, const std::optional<std::string>& noColor,
              const std::optional<std::string>& term);

enum class Tone { None, Green, Red, Yellow };
// The color of a status tag: OK and CLONED green, FAILED red, statuses that
// need a look (SKIPPED, MISSING, NOT_A_GIT_REPO, NO_REMOTE, REMOTE_MISMATCH,
// EXTRA) yellow, the rest (EXISTS, WOULD_CLONE, ...) uncolored.
Tone toneFor(const std::string& status);
// `text` wrapped in the escape codes for `tone` (unchanged when !color).
std::string paint(const std::string& text, Tone tone, bool color);

// What a failed git command printed, cut down for a terminal: the key
// line(s) of the message and, when gitz recognises the problem, a hint.
struct FailureText {
    std::vector<std::string> lines;  // at least one line when there was any output
    std::string hint;                // "" when gitz has no advice
};
FailureText explainGitFailure(const std::string& output);

// A successful pull's message in one short line: "Already up to date." or
// "Fast-forward, 1 file changed, 2 insertions(+)". "" when there is nothing
// to say.
std::string summarizeGitSuccess(const std::string& output);

// git's output as lines for a report file: trimmed, empty lines dropped,
// a leading tab (git's file lists) kept as four spaces, at most maxLines
// lines of at most maxLength characters each.
std::vector<std::string> outputLines(const std::string& output, std::size_t maxLines = 40,
                                     std::size_t maxLength = 300);

}  // namespace gitz
