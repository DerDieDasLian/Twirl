# Contributing to Twirl

Thanks for wanting to help! Twirl is a side project, so issues are only read now and then, and replies can take a long time.

- **Small fixes:** send a pull request right away. One topic per pull request, please.
- **Bigger changes:** they may stay open for a long time or not fit. A fork is a perfectly good way to go.

## Working on the code

    make
    ./tests/run.sh
    ./twirl on

The tests never touch your settings or your running pointer, and GitHub runs them for every pull request.

| File | What is in it |
| --- | --- |
| `main.c` | pointer data from niri, motion, drawing, click effects |
| `model.c` | 3D models (glTF) with bones and animations |
| `twirl` | starts and stops the service |
| `twirl-settings` | the settings window (Python, GTK 4) |
| `tools/` | hidden theme, setup, updates, mouse access |

`TWIRL_DEBUG=1 ./twirl on` writes a log to `$XDG_RUNTIME_DIR/twirl.log`.

- **The normal pointer must always come back**, whatever happens to Twirl. Test your change with `kill -9` too.
- Twirl never opens keyboards. Please keep it that way.
- No new dependencies without a good reason.
- Texts in the settings window have both languages: `T("Deutsch", "English")`.
- Pointers and effects have to be your own work or free to use. Name the source in the pull request.

## License of your contribution

What you send in is published under the same terms as Twirl: the GPL-3.0 with the attribution term in [NOTICE](NOTICE).

## Releases

Raise `VERSION`, add it to `CHANGELOG.md`, then push a tag such as `v0.2.0`. GitHub tests and builds on Debian 12 with `pack.sh`, so the program runs on newer systems too. Installed copies find the release within a day.
