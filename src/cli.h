#pragma once

#include <QStringList>
#include <QTextStream>

namespace Cli {

// True when argv asks for a headless subcommand (`list`, `add`, `status`,
// `skill`, etc.) that runs in the terminal without opening a GUI window.
bool isHeadlessCommand(int argc, char *argv[]);

// Runs a headless subcommand. Returns 0 on success and 1 on error, writing
// structured JSON when `--json` is passed and errors to `err`.
int run(const QStringList &args, QTextStream *out = nullptr, QTextStream *err = nullptr);

// Bundled SKILL.md text printed by `gsd skill` and installed by `gsd skill install`.
QString skillMarkdown();

} // namespace Cli
