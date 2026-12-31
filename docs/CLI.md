# Command-line options

---

This section lists every core option, then options for commonly used plugins.

The basic form is `lag [options] "file or URL" [:item-options]`.


## Syntax

- `--option=value` applies to the whole session. `-f` is the short form of an option that has one.
- `:option=value` after a file applies to that file only and overrides the global setting.
- An on/off option is turned off with `--no-`, such as `--no-audio`.
- `lag -p NAME --advanced` prints the options of one plugin. `lag -l` lists all plugins.


## Supported URIs

| Address | Opens |
| :--- | :--- |
| `file:///path/file` | A local file; a plain path also works |
| `http://host:port/file`, `ftp://host:port/file`, `mms://host:port/file` | A network file or stream |
| `udp://@:port` | A UDP stream arriving on a port |
| `screen://` | Screen capture |
| `dvd://device`, `vcd://device`, `cdda://device` | A DVD, video CD or audio CD |
| `lag://pause:seconds` | A pause in the playlist |
| `lag://quit` | Closes LAG when reached |

Add `#title:chapter` to an address to start at a title or chapter.


## Most Commonly Used Options

| Option | Effect |
| :--- | :--- |


## Help and Settings

| Option | Effect |
| :--- | :--- |
| `-h`, `--help` | Short help |
| `--longhelp` | Help for LAG and all plugins |
| `-H`, `--full-help` | Exhaustive help |
| `--advanced` | Include advanced options |
| `--help-verbose` | Add longer descriptions |
| `-l`, `--list`, `--list-verbose` | List plugins |
| `-p`, `--module` | Help for one plugin |
| `--version` | Show the version |
| `--config` | Use another settings file |
| `--ignore-config` | Neither load nor save settings |
| `--reset-config` | Restore default settings |
| `--reset-plugins-cache` | Rebuild the plugin cache |
| `-v`, `--verbose` | Message detail, 0 to 2 |
| `--color` | Colored console messages |
| `--stats` | Collect local playback statistics |
| `--interact` | Allow dialogs that ask for input |


## Playback

| Option | Effect |
| :--- | :--- |


## Playlist and Startup

| Option | Effect |
| :--- | :--- |


## Audio

| Option | Effect |
| :--- | :--- |


## Video

| Option | Effect |
| :--- | :--- |


## Subtitles

| Option | Effect |
| :--- | :--- |


## Network, Caching and Sync

| Option | Effect |
| :--- | :--- |


## Stream Output

| Option | Effect |
| :--- | :--- |


## Plugin Choice, Metadata and System

| Option | Effect |
| :--- | :--- |


## Jump Sizes and Mouse Wheel

| Option | Effect |
| :--- | :--- |


## Commonly Used Plugin Options

| Option | Effect |
| :--- | :--- |
