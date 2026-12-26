# FHI

**FHI** (*ForceDev's Hybrid Interface*) is a zsh terminal with a file list beside it. The list shows
the folder you're in and highlights the files the command you're typing would affect, before you
press Enter.

> **Beta (0.1.11):** usable, but little tested outside the author's machine.

## Features

- **Command preview** – files light up by what the command would do: mentioned (yellow), created
  (green), `mv`/`cp`/`ln` destination (blue), deleted (red). Understands globs, `{a,b}` braces,
  quoting, `sudo`, redirections and pipes. Files a command would create appear as faint ghost rows.
- **Overwrite warning** – files that would lose what is in them turn orange, and a line under the list names them
  (also in other folders: `cp a.txt docs/`). It warns, it does not stop you.
- **Rename and sed previews** – `mv`, `rename`, `zmv` and `mmv` show each file's new name behind the old one; `sed`
  shows how many lines it changes in each file and what the first one becomes.
- **git preview** – `git commit` lights up the files it would commit (staged ones, or all tracked changes with `-a`)
  and `git push` the files in the commits it would send. Needs `git`; a change inside a subfolder
  lights up that folder.
- **Build and packaging previews** – commands that read a file without naming it light that file
  up: `make` (Makefile), `cmake` (CMakeLists.txt), `makepkg` (PKGBUILD, plus the package file it
  will produce and the `src/` and `pkg/` folders it creates), `dpkg-buildpackage` (`debian/`),
  `docker build` / `docker compose`, `cargo`, `go`, `npm`, `mvn`, `gradle` and more, and the
  `./script` you are about to run. `cargo clean` shows `target/` as deleted. Building another
  folder (`make -C x`, `cmake ..`) lights nothing up.
- **Keyboard-driven list** – `Shift+←/→` switch between list and terminal, `Enter` opens a file or
  `cd`s into a folder, `Shift+Enter` pastes the path into whatever runs in the terminal (shell-quoted at the prompt, plain text in editors, a quoted string in python), `Backspace` is `cd ..`.
  `Ctrl+Shift+C` / `Ctrl+Shift+V` copy and paste in the terminal.
- **Editor integration** – with a text editor open, `Enter` on a text or source file opens it there: vim and nano
  save what you were editing first, micro opens a new tab, helix, kakoune and emacs a new buffer. Nothing is lost if
  the save fails. FHI recognises practically any terminal editor; how to open files in yours can be added in
  `~/.config/fhi/editors.ini` (see [`editors.ini`](editors.ini)).
- **Links** – `Ctrl+click` opens an address in the terminal, or a link made by a program (`ls --hyperlink`).
- **Multi-select** – `Space` marks the highlighted file (marked rows get a bar and bold text, a
  counter shows how many) and steps to the next one; `Ctrl+A` marks everything shown, `Esc` clears.
  `Shift+Enter` then pastes **all** marked files (several quoted paths in the shell, several
  `@mentions` in an AI assistant, one per line in vim / nano), and dragging any marked file drags the
  whole selection into another app (grabbing the highlighted row works too, like in a file manager). Marks survive `cd`, so you can collect files from several folders, and they clear by themselves once pasted or dropped.
 – `→` opens the highlighted folder inside the list (indented, nesting works,
  no `cd`); `←` closes it, or jumps from an entry back to its folder. `Enter` still `cd`s, and keeps
  whatever you were typing on the command line.
- **Image and video previews** – highlight one, or hover over it, and its row grows to show a small picture at the side
  (three lines at most). Videos need `ffmpeg` or `ffmpegthumbnailer`. Turn it off under *File info bar* in the menu.
- **Archives** – `→` on a zip, tar, 7z, rar (or jar, apk...) shows what is in it, `Enter` types the command that
  extracts it, such as `mkdir -p ▮ && tar -xf x.tar.gz -C $_`: fill in the destination and press Enter. Uses the
  programs you have (`tar`, `unzip`, `7z`, `unrar`). `Open with…` in the right-click menu still opens another app.
- **Tabs** – `Ctrl+Shift+T` opens a tab (in the folder the list shows), `Ctrl+Shift+W` closes it,
  `Ctrl+PageUp/PageDown` or `Ctrl+Tab` switch. The tab bar only appears with two or more tabs, tabs
  are named after their folder, and the file list, preview and assistant / ssh panels follow the tab
  in front. `exit` closes a tab; the last one closes the window.
- **tmux** – with tmux in front, the file list follows the pane that has focus: its folder, and the
  program in it (an assistant or ssh in one pane lights up the matching panel). Moving between panes
  updates the list within half a second. Needs the `tmux` program in your PATH. `Enter` on a folder
  and `Backspace` (`cd`) only work in panes whose shell FHI started (a tmux server launched from an
  FHI terminal); other panes still get `Shift+Enter` pasting.
- **AI coding assistants** – FHI recognises Claude Code, Codex, Gemini CLI, GitHub Copilot CLI, Cursor
  Agent, Amp, Droid and the open source ones: opencode, Qwen Code, Kimi CLI, Kilo Code, Mistral Vibe,
  Continue, Crush, aider, goose, Cline, OpenHands, Plandex, Open Interpreter, gptme, RA.Aid, plus
  plain chat clients (Ollama, `llm`, aichat, sgpt). A small label under the list shows which one is
  running. `Shift+Enter` on a file pastes it the way that tool wants: `@src/main.c` for tools with
  @-mentions (relative to the folder the assistant runs in, quoted if the name has spaces), the plain
  path for the others. While it works, files it creates (green) or edits (yellow) light up in the
  list, folders above them too, and an opened (`→`) folder shows new files inside it. The glow fades
  after 12 seconds. `.git`, `node_modules`, `build`, `target` and similar folders are not watched.
- **SSH session panel** – while `ssh` is running, the file list (which is about *this* machine) dims
  and a card shows the connection: host, port, how long you have been connected, jump host and
  forwarding, and what the server says about your account: user and uid, groups, home directory
  permissions, umask, shell, OS, kernel and uptime. It fits narrow panels and scrolls. The account
  details come from one extra silent `ssh` with the same options and `BatchMode` (keys, agent or
  ControlMaster; it never asks for a password and shows "unavailable" if it cannot log in). Set
  `FHI_SSH_NO_QUERY=1` to never make that connection.
- **Drag and drop** – drag a file or folder out of the list into a browser, Discord, a file manager
  or any app that accepts files, and drop files from those on the list (a folder row: into that folder) or
  on the terminal (types the path). Between folders it moves; hold Ctrl, or drop on another drive, to copy.
- **File management** – `Ctrl+C/X/V` copy, cut and paste files (also with other programs), `Delete` moves to the
  trash, `Ctrl+Z` undoes, `F2` renames, `Ctrl+Shift+N` makes a folder; right click for a menu. Nothing is ever
  overwritten. **Places** in the menu has the trash, `/` and `/boot`, USB drives, phones and network
  shares (needs `gvfs`), and shows how much space drives have left.
- **File-type icons** – a colored Nerd Font icon per file: languages (C, C++, Python, JS/TS, Rust,
  Go, GDScript, ...), config and data files, media, archives, and special names such as `Makefile`
  or `.gitignore`. A Symbols Nerd Font is bundled, nothing to install.
- **Nicer terminal** – a banner-style prompt (used only if you haven't set up your own; turn it off
  with `FHI_PRETTY_PROMPT=0` in your `~/.zshrc`), terminal font choice in the Theme page, and the
  bundled Nerd Font as a fallback so prompt icons always show. Other shells (bash, fish, ...)
  dim the list and say they are not supported.
- **Search by typing** – type in the list to filter with shell patterns (`*.png`, `{a,b}*`, `!*.o`).
  `Enter` keeps the filter, `Esc` clears it.
- **Sorting** – name, size, modified, created or type; `Shift+↑/↓` changes the mode, `Ctrl+R` reverses.
- **File info bar** – type detected from the file header (not the extension), size (the total for a folder), created and
  last-accessed dates.
- **System files** – the hidden files that are always in your home folder (`.config`, `.cache`, `.ssh`...) are one row,
  *System files*, at the end of the list: `→` or `Enter` opens it, `←` closes it. Other hidden files stay visible, so you
  notice when a program leaves a new one. While closed it takes the color of what your command does to a file in it.
  Under *Hidden files* in the menu: show them all, group, or hide them. What belongs in it is in
  [`system-files`](system-files); add or remove names in `~/.config/fhi/system-files`.
- **Hamburger menu** (button, or `Tab` in the list) – themes and colors, cheat sheet, hidden files,
  sorting and info settings. See [Theming](#theming).

## As your file manager and terminal

| Call | What FHI does |
|---|---|
| `FHI <folder>`, `xdg-open <folder>` | opens it in a tab of the last used window (`--new-window`: in a new one) |
| `FHI --select <file>` | opens its folder with the file highlighted |
| `FHI --service` | answers "Show in folder" (`org.freedesktop.FileManager1`) |
| `FHI --pick [folder]` | asks for a file: `Enter` selects it, FHI prints its path and closes (exit status 1: none selected). `--multiple` allows several (`Space` marks them), one path per line |
| `FHI --pick --directory` | asks for a folder: `Enter` selects the highlighted one, `Ctrl+Enter` the one you are in; double click goes into it |
| `FHI --pick --save <name>` | asks where to save a file, and before replacing one; it only prints the path |
| `FHI -e <command>` | runs the command in a new window, like any `x-terminal-emulator` |

`--pick` also takes `--filter 'Pictures|*.png image/jpeg'` (only these files; several `--filter`s can be switched
with `Ctrl+F`), `--title <text>` and `--print0` (paths end in a NUL byte, safe for any file name).

To make it the default for folders: `xdg-mime default dev.forcedev.myterm.desktop inode/directory`.
A desktop or distro that ships FHI as *the* file manager and terminal builds it with
`-DFHI_SYSTEM_DEFAULT=ON`, which also installs the D-Bus service, the defaults and `xdg-terminal-exec`.

## Terminal programs as default apps

The desktop can open files with a terminal program or a script, in a tab of FHI. For micro as the text editor:

```sh
FHI --app-default text-editor           # text files now open in micro, in FHI
FHI --app-set text-editor nano          # another editor: that is all, no need to repeat the first line
FHI --app-reset text-editor             # back to what it was before
FHI --apps                              # what there is
```

Anything else works the same way: `FHI --app-set viewer --types='image/png image/jpeg' ~/bin/view.sh`, then
`FHI --app-default viewer`. Every app is a small file in `~/.config/fhi/apps/`;
[`apps/text-editor.ini`](apps/text-editor.ini) explains what can be in it.

## Theming

FHI follows your GTK theme by default. Everything below is optional, and anything a theme leaves
out keeps following the system, so a desktop that is already pink gives you a pink FHI with no
setup. Pick a theme or tweak any color in the menu (**Theme**), or write it down:

- **Theme files** – small INI files in `~/.config/fhi/themes/` (yours win) and the install folder
  (`/usr/share/fhi/themes`). They show up in the Theme page, and *Save these colors as…* writes
  one for you. Every key is optional:

  ```ini
  [theme]
  name       = Pastel Pink
  scheme     = light            # light | dark | system
  window_bg  = #fff0f5          # window, title bar, menus
  window_fg  = #5b3a4a          # text
  panel_bg   = #fff8fb          # the file list
  accent     = #f28cb1          # selection, switches, focus
  term_bg    = #fff5f8          # terminal background / text / cursor
  term_fg    = #6b4457
  cursor     = #e75a8f
  palette    = #6b4457;#e0607e;...   # the terminal's 16 ANSI colors
  touch = #f5d08a   create = #a3d9b9   dest = #a3c0ee   remove = #f28ba2   overwrite = #ffb37a   # command preview
  radius     = 12               # corner radius in px
  opacity    = 90               # window transparency, 20..100
  ```

  A few examples (Pastel Pink, Dracula, Nord, Gruvbox, Solarized, Catppuccin) are in
  [`themes/`](themes/). Copy one and edit it.
- **`~/.config/fhi/user.css`** – your own GTK CSS, loaded last and reloaded the moment you save
  it (the menu's *Edit user.css* creates it with a cheat sheet of the class names and colors).
  Mistakes are reported with their line number on the terminal FHI was started from.
- **Transparency** – the *Opacity* slider needs a compositor (any Wayland session, or a
  compositing X11 window manager). At 100 % (the default) nothing extra is set up at all: no
  extra style rules, no blending. Only a window you actually made see-through pays for it.

## Install

Needs **zsh**, GTK 4, VTE for GTK 4 (`libvte-2.91-gtk4`: Debian 13+ / Ubuntu 24.04+, Fedora, Arch)
and fontconfig. `git` is optional (for the git commit / push preview).

- Debian/Ubuntu: download the `.deb` from the Releases page and `sudo apt install ./fhi_*.deb`.
- Arch: download the `.pkg.tar.zst` and `sudo pacman -U fhi-*.pkg.tar.zst` (or build it with
  `packaging/PKGBUILD`).
- From source: see [`packaging/INSTALL.txt`](packaging/INSTALL.txt).

## License

Free to use, change and share. Two conditions: keep the author's copyright notice in the source
code, and if you rename a modified version, the new name must still contain **FHI** (FHIR, SFHI, ...).
See [`LICENSE`](LICENSE).

*Built by an undergrad learning and making a tool he enjoys himself.*
