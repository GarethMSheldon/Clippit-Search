# Clippit Search

> *"It looks like you're trying to find a file. Would you like help?"*

An instant, Everything-style filename search for the terminal, with an
XP-era Clippy as your assistant. It implements a large subset of the
[voidtools Everything](https://www.voidtools.com/support/everything/) search syntax.

## Features

- **Fast in-memory index** of a folder tree, searched as you type
- **Everything-style search syntax**:
  - AND by space, OR with `|`, NOT with `!`, grouping with `<...>`
  - Quoted literal text: `"C:\Program Files"`
  - Wildcards `*` and `?`, matching the whole file name
  - Modifiers: `case:`, `nocase:`, `path:`, `wholeword:`, `regex:`
  - Functions: `ext:`, `stem:`, `size:`, `dm:`/`date-modified:`, `folder:`, `file:`
  - Macros: `audio:`, `video:`, `image:`, `doc:`, `exe:`, `zip:`
- **Sorting**: name, path, size, or date, ascending or descending
- **Details and open**: type a result number for details, or `open 3` to launch it
- **Clippy**: speech bubbles, status messages, and tips

## Build

Requires a C++17 compiler. CMake 3.16+ is optional.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Or build directly:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -o clippy_everything src/main.cpp
```

## Usage

```bash
./build/clippy_everything [folder]
```

If no folder is given, the program indexes your home directory.

### Search examples

| Query                         | Matches                                              |
| ----------------------------- | ---------------------------------------------------- |
| `report budget`               | names containing both words                          |
| `report \| notes`             | names containing either word                         |
| `!draft`                      | names not containing "draft"                         |
| `<report \| notes> !draft`    | (report OR notes) AND NOT draft                      |
| `*.pdf`                       | PDF files                                            |
| `ext:jpg;png`                 | JPG or PNG files                                     |
| `path:projects\src`           | anything whose full path contains that text          |
| `case:Photo`                  | names containing "Photo" with exact case             |
| `regex:^report_\d+`           | names matching the regular expression                |
| `size:>10mb`                  | files over 10 MB                                     |
| `size:1kb..50kb`              | files between 1 KB and 50 KB                         |
| `dm:thisweek`                 | modified in the current week (Monday start)          |
| `dm:2024-01-01..2024-06-30`   | modified in that date range                          |
| `folder:docs`                 | folders whose name contains "docs"                   |
| `audio:`                      | music files                                          |

Type `:syntax` in the program for the full reference.

### Commands

| Command          | Action                                     |
| ---------------- | ------------------------------------------ |
| `<query>`        | search                                     |
| `N`              | show details for result N                  |
| `open N`         | open result N with the default app         |
| `:sort KEY[-desc]` | sort by `name`, `path`, `size`, or `date` |
| `:limit N`       | show up to N results (default 50)          |
| `:reindex [dir]` | rebuild the index                          |
| `:syntax`        | search syntax reference                    |
| `:help`          | list commands                              |
| `:quit`          | exit                                       |

## Differences from Everything

- Everything reads the NTFS master file table and USN journal, so it indexes
  huge drives in seconds and updates in real time. Clippit walks the directory
  tree and needs `:reindex` to see new files. First-time indexing of very large
  drives is much slower.
- Clippit runs on Windows, macOS, and Linux. Everything is Windows only.
- Not implemented: content search, duplicate finder, HTTP/ETP servers, file
  lists, the SDK and plugins, `dc:`/`da:` date functions, `attrib:`, and
  custom macros.
- Clippy is ASCII art in a terminal, not the animated paperclip.

## Contributing

Issues and pull requests are welcome. Ideas that would be fun:

- Real-time updates via filesystem watching
- Content search and duplicate detection
- Accurate NTFS indexing on Windows
- An animated Clippy (on Windows, via the Office Assistant UI)

## License

MIT. See [LICENSE](LICENSE).
