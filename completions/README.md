# fcimg shell completions

Completions for `fcimg` in bash and zsh. The command lists match
`fcimg --help` from `tools/fcimg.c` as read on 2026-12-28
(`tools/fcimg.c` mtime 2026-12-28 00:52:02 +0530). That `--help`
includes the video commands `frame` and `transcode`, so both
completion files cover them. If a later `--help` adds or drops
commands, the lists here are stale until they are updated as
described under "Keeping the command list in sync" below.

Commands covered: `info`, `convert`, `resize`, `flip-h`, `flip-v`,
`rotate90`, `rotate-90`, `rotate180`, `grayscale`, `blur`,
`gaussian`, `edge`, `resample`, `gain`, `frame`, `transcode`,
`version`, `--help`, `-h`, and `help`. The `resize` filter names
(`nearest`, `bilinear`, `bicubic`, `lanczos`) and the `resample`
method names (`linear`, `sinc`) are completed at their argument
positions. File arguments complete filenames.

## Install for bash

Source the file from your shell startup file, using the path to
this repository checkout:

```sh
source "/path/to/PixelForge/completions/fcimg.bash"
```

Or copy or symlink the file into a bash-completion directory for
your user, for example `~/.local/share/bash-completion/completions/fcimg`
(note the name has no `.bash` suffix in that directory), then start
a new shell. If you manage a system-wide completions directory, an
administrator can place the file there instead. The user directory
above needs no administrator rights.

## Install for zsh

Copy or symlink the file into a directory that is on your `fpath`
under the name `_fcimg`, and make sure `compinit` runs after the
`fpath` entry is set:

```sh
mkdir -p ~/.zsh/completions
ln -s "$PWD/completions/fcimg.zsh" ~/.zsh/completions/_fcimg
```

Then add these lines to `~/.zshrc`, with the `fpath` line before
the `compinit` line if both are not already present:

```zsh
fpath=(~/.zsh/completions $fpath)
autoload -Uz compinit && compinit
```

Alternatively, source `completions/fcimg.zsh` directly after
`compinit` has run:

```zsh
source "/path/to/PixelForge/completions/fcimg.zsh"
```

## Keeping the command list in sync

The lists are maintained by hand from `fcimg --help`. When the
command set changes:

1. Run `fcimg --help` and copy the Commands block.
2. In `completions/fcimg.bash`, update the `commands` word list in
   `_fcimg` and add or remove the matching `case` branch. Update
   the resize filter word list (argument 6) and the resample
   method word list (argument 5) if those change.
3. In `completions/fcimg.zsh`, update the `commands` array in
   `_fcimg_commands` and the matching `case` branch with its
   `_arguments` specs. The resize filter is spec 6 and the resample
   method is spec 5 there.
4. In `docs/fcimg.1`, update the SYNOPSIS block and the COMMANDS
   section to match.
5. Re-run the syntax checks:

   ```sh
   bash -n completions/fcimg.bash
   zsh -n completions/fcimg.zsh
   groff -man -Tascii -z docs/fcimg.1
   ```

Video commands are included if and only if they appear in the
`--help` text used for the update. At the baseline above they do
appear, as `frame` and `transcode`.
