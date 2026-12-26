# Changelog

## 0.1.11 - 2026-12-26

### Changed
- **Watching an AI assistant's files costs next to nothing.** Instead of going through the project every second, FHI
  lets the kernel say what changed: 0.02% of a processor core instead of 3.6% in a big folder, and files light up
  within half a second instead of one.

## 0.1.10 - 2026-12-24

### Added
- **System files as one row.** The hidden files that are always in your home folder are grouped at the end of the list.
  *Hidden files* in the menu now has three choices: show, group system files, hide. New setups start with the group;
  if you used FHI before, your choice stays until you change it. Your own list: `~/.config/fhi/system-files`.

### Fixed
- Hiding hidden files left the contents of an opened hidden folder in the list.

## 0.1.9 - 2026-12-11

### Added
- **Terminal programs and scripts as default apps.** `FHI --app-default text-editor` makes micro the desktop's text
  editor, in a tab of FHI; `FHI --app-set text-editor hx` swaps it for any other program. Apps are small files in
  `~/.config/fhi/apps`, so a new one needs no new FHI. `FHI --app-reset` puts back what was there before.
- **micro**: Enter on a text file opens it in a new tab of the running micro.
- **Any terminal text editor is recognised**: the ones in `editors.ini` (add yours in `~/.config/fhi/editors.ini`),
  `$EDITOR`, installed apps, Debian's alternatives, and programs that were started with a text file. Also inside
  `sudo` or `git commit`.
- **Overwrite warning.** Files that would lose what is in them are orange, and a line under the list names them, also
  those in other folders (`cp a.txt docs/`). Says so too when a command empties a file before reading it
  (`sort a > a`) or throws away uncommitted changes (`git restore`).
- **Rename preview.** `mv`, `git mv`, `rename` (both kinds), `zmv` and `mmv` show the new name behind the old one.
- **sed preview.** How many lines a `sed` changes in each file, and the first of them, before and after. It runs as
  `sed --sandbox` without `-i`, which cannot write anything.
- **Links.** Ctrl+click opens addresses in the terminal, and links that programs make (`ls --hyperlink`).
- The command preview knows many more commands that write files: `dd`, `tar c`, `curl`, `wget`, `gcc -o`, `gzip`, `tee`,
  `truncate`, `install`, `rsync`, `ffmpeg`, `git clone`, `zip`...

### Fixed
- Command preview: `>>` counted as overwriting; `cd x && rm y` lit up the `y` of this folder; the text of a `<<END`
  block was read as commands; `sudo -u bob rm x` and `if ...; then rm x` were not understood.

## 0.1.8 - 2026-12-10

Everything a desktop needs to use FHI for its file dialogs.

### Added
- **Image and video previews.** The highlighted file, or the one under the mouse, shows a small picture at the side
  of its row, at most three lines high. Videos need `ffmpeg` (or `ffmpegthumbnailer`). Can be turned off in the
  menu under *File info bar*.
- **Places** shows the system (`/`) and `/boot` too, and the free and total space of drives.
- **More for `FHI --pick`:** `--directory` selects a folder, `--save NAME` chooses where to save (asking before it
  replaces a file), `--filter 'Pictures|*.png image/jpeg'` shows only some files (`Ctrl+F` switches between several),
  `--title TEXT` names the window, `--print0` ends paths with a NUL byte.

### Fixed
- Closing the window could print GTK errors.

## 0.1.7 - 2026-12-10

FHI can now be a desktop's file manager and terminal.

### Added
- **File select mode.** `FHI --pick [folder]` lets other programs ask for a file: Enter on a file selects it,
  prints its path and closes FHI. The terminal stays there to `cd` around. Marking several files is off
  unless `--multiple` is given too.
- **Other programs can open folders in FHI.** `FHI <folder>`, `FHI --select <file>` and `FHI -e <command>`;
  `FHI --service` answers "Show in folder" from browsers (`org.freedesktop.FileManager1`). Folders open as a
  tab in the window used last, or in the tab that shows them already; `--new-window` opens a new one.
- **`-DFHI_SYSTEM_DEFAULT=ON`** (for distros) installs the D-Bus service, the default-app entry and
  `xdg-terminal-exec`, so all of that works without setup.
- **File operations in the list:** copy / cut / paste (`Ctrl+C/X/V`, also with other programs), trash (`Delete`),
  undo (`Ctrl+Z`), rename (`F2`), new folder (`Ctrl+Shift+N`) and a right-click menu. Nothing is ever overwritten.
- **Drop files into FHI**: on the list (moves, or copies from another drive or with Ctrl; on a folder: into it) or
  on the terminal (types the path).
- **Archives.** `→` opens one in the list to show what is in it (folders inside too). `Enter` types the
  command that extracts it and leaves the cursor where the destination goes; nothing runs until you press Enter.
- **Places** in the menu: your folders, the trash, USB drives, phones and network shares. Needs `gvfs`.

### Changed
- Dragging files out of the list now also offers "move", so dropping them in a file manager moves them.

### Fixed
- Dragging called `g_object_unref()` on something that is not an object.
- Enter could open another row than the highlighted one after marking files with Space or jumping with `←`.
- Closing a window with several tabs touched tabs that were gone already.

## 0.1.6 - 2026-11-11

### Added
- **Folder sizes.** Selecting a folder shows its total size and file count in the info bar
  (`Size: 48.2 MB (1,234 files)`). It is summed in a background thread, shows "calculating…"
  meanwhile, and is cancelled when the selection moves on. Symlinks are counted as themselves, never followed.

### Fixed
- **tmux: the side list could not drive the shell.** In a tmux pane, Enter on a folder (`cd`),
  Backspace (`cd ..`), `Shift+Enter` paste and the program detection (vim, assistants...) never
  worked, because the focused pane's foreground program was looked up with `tcgetpgrp()` on the
  pane's tty, which Linux refuses for a terminal that is not ours. It is now read from `/proc/<pid>/stat`.
- **Security: a folder name with control characters could run commands.** Enter on a folder typed
  `cd -- '<name>'`; a name containing Ctrl-C and a newline ended the line early and ran the rest as a new
  command. Such names are now typed in zsh's `$'...'` form with every control byte escaped.

### Changed
- **git no longer freezes the window.** The `git commit` / `git push` previews run git in a worker
  thread. Lists are cached per kind (so `git commit && git push` no longer re-runs git on every
  keystroke), an expired list is shown while it refreshes in the background, and a finished command
  drops stale answers.
- **The once-a-second folder check (while an assistant runs) reads the folder in a thread**, so a big or
  slow (network) folder cannot stall the list.
- **Typing in big folders is faster.** The list of file names the preview matches against is kept until
  the folder changes, instead of being rebuilt on every keystroke.

## 0.1.5 - 2026-11-03

### Added
- **Multi-select.** `Space` marks / unmarks the highlighted file, `Ctrl+A` marks all shown files,
  `Esc` clears. `Shift+Enter` pastes every marked file (shell-quoted paths, `@mentions` for AI
  assistants, a list of strings in python, one per line in vim / nano), and dragging a marked file
  drags all marked files (the highlighted row joins them). A counter under the list shows how many
  are marked. The marks clear by themselves after a paste or a successful drop; a cancelled drag keeps them.
- **Tabs.** `Ctrl+Shift+T` new tab (starts in the folder the list shows), `Ctrl+Shift+W` close,
  `Ctrl+PageUp/PageDown` and `Ctrl+Tab` / `Ctrl+Shift+Tab` switch, tabs can be dragged to reorder,
  and there is a "+" button. The bar is hidden with a single tab. Each tab has its own shell; the
  file list, command preview, ssh card and assistant watcher follow the tab in front. Themes and the
  terminal font apply to every tab. A tab closes when its shell exits; the last one closes the window.
- **tmux support.** While tmux is in front, the file list follows the focused pane: its folder
  and the program running in it (an assistant, ssh, an unsupported shell...). It asks the tmux
  server (`tmux list-clients`, also with `-L` / `-S`) twice a second. Folder navigation by
  typing `cd` only happens in panes whose shell was started by FHI.
- **AI coding assistant support.** FHI recognises Claude Code, Codex, Gemini CLI, Copilot CLI,
  Cursor Agent, Amp, Droid and open source ones (opencode, Qwen Code, Kimi CLI, Kilo Code, Mistral
  Vibe, Continue, Crush, aider, goose, Cline, OpenHands, Plandex, Open Interpreter, gptme, RA.Aid)
  and chat clients (Ollama, llm, aichat, sgpt). `Shift+Enter` pastes the highlighted file as
  `@relative/path`, or the plain path for tools without @-mentions. Files the assistant creates
  (green) or edits (yellow) light up in the list, with the folders above them, and opened folders
  show new files inside; deleted files are noticed too. A label under the list names the assistant.
  The folder is also compared with the disk once a second while one runs, as a fallback.

### Fixed
- A stray `,` after a comment made `main.c` fail to compile.
- Starting FHI from inside an FHI terminal no longer makes zsh load FHI's own `.zshrc` as the
  user's.

## 0.1.4 - 2026-11-02

### Added
- **SSH session panel.** While `ssh` is in front of the terminal the file list dims and a card shows
  the session: host, port, time connected, jump host, forwarding (agent, X11, tunnels, compression),
  and the account on the server: user and uid, primary group, other groups, home directory with its
  permissions, umask, shell, OS, kernel and uptime. The account details come from one extra silent
  `ssh` run with your options plus `BatchMode`; it never prompts, so it works with keys, the agent
  or a ControlMaster connection and shows "unavailable" otherwise. `FHI_SSH_NO_QUERY=1` turns it off.
  The card fills the panel, wraps long values, switches to a stacked layout when narrow and scrolls
  when tall.
- **Themes.** Theme files (INI, every key optional, whatever is left out follows the system GTK
  theme) in `~/.config/fhi/themes/` and the install folder; six are bundled: Pastel Pink, Dracula,
  Nord, Gruvbox Dark, Solarized Light, Catppuccin Mocha. The Theme page of the menu picks a theme,
  sets window / text / file list / accent / terminal / cursor colors, the 16 ANSI colors and the
  corner radius, can hand any color back to the system, and can save your colors as a new theme.
- **`~/.config/fhi/user.css`**, your own GTK CSS applied last, reloaded as soon as you save it.
  Errors are printed with their line number.
- **Window transparency** (Opacity slider). Needs a compositor. At 100 % nothing is set up for it at
  all, so it costs nothing unless used.
- **Build and packaging previews.** Commands that read a file without naming it light it up:
  `make`, `cmake`, `ninja`, `meson`, `just`, `makepkg` (also the package file it will produce and
  the `src/` / `pkg/` folders), `dpkg-buildpackage`, `debuild`, `docker build` / `compose`, `cargo`,
  `go`, `npm`, `pnpm`, `yarn`, `mvn`, `gradle`. `cargo clean` shows `target/` as deleted. A
  `./script` you are about to run is highlighted too, and `fakeroot` is treated like `sudo`.
- **Editor integration.** With vim or nano open, `Enter` on a text or source file saves the current
  file and opens the chosen one in the same editor.
- **Copy and paste** in the terminal with `Ctrl+Shift+C` / `Ctrl+Shift+V`.

### Changed
- The Theme page was rebuilt. The old "custom terminal colors" switch is gone: a terminal color is
  now either set or follows the system. Existing settings are read as before.
- The color scheme is stored as `system` / `light` / `dark` in `settings.ini` (it was 0 / 1 / 2).
  Going back to 0.1.3 resets the scheme to System; nothing else is affected.

### Requirements
GTK 4.8 or newer, VTE for GTK 4 0.70 or newer, zsh. `git` and an `ssh` client are optional.

## 0.1.3 and earlier
See the git history.
