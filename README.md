# Archive

Archives for FreeBSD-X: look through the folders in one, take out all of it or
only what's picked, open zip files with a password, and pack files or folders.

The app never reads an archive itself. The desktop does the work, with a helper
(`xarchive`) that can only read the archive and write to a pipe; a name that's
taken is asked about, and extracting can be stopped or undone.

## Keys

| Key | |
| --- | --- |
| Enter | open the folder that's picked |
| Backspace | up one folder |
| Esc | drop what's picked, or the card |

Part of **FreeBSD-X**, a GUI platform for FreeBSD. The full workspace is a
multi-repo project assembled with the [`repo`](https://gerrit.googlesource.com/git-repo)
tool:

```sh
repo init -u https://github.com/freebsd-x/manifest.git
repo sync
```

## License

Released under the MIT License — see [LICENSE](LICENSE).
