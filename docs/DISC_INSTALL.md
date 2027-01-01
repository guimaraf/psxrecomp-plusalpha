# Installed discs

A title can ask players to install their own discs once. The launcher copies the
files of each image into a folder beside the executable, and the runtime, the
launcher and every mod read from there.

```toml
[[install_disc]]
folder = "ex1"            # folder name, and the id mods use (installed = "ex1")
name = "Game title"
note = "Uses 500 MB of disk space."
raw_sha256 = "..."        # whole image, 2352-byte sectors: the only dump accepted
boot = true               # the disc the game runs from (at most one)
required = true           # Play waits for it
```

When the title has no bundled BIOS (`[runtime] openbios = false`), the same window
also asks for it: the accepted `SCPH1001.BIN` is copied to `bios/SCPH1001.BIN`
beside the executable and wins over any remembered path. Installed files are found
where they are, so no `disc.cfg`, `bios.cfg` or `rom.cfg` is written for them.

With `--launcher --disc <image>` (RecompLauncher), the image is the suggested
source of the boot disc; a disc already installed is used as is. Without
`--launcher`, `--disc` runs the given image directly.

## Folder

| File | Content |
|---|---|
| `disc.map` | Text index: which file backs each run of disc sectors, plus the image's CRC-32 and SHA-256 |
| `disc.sys` | Raw sectors no file owns: license, volume descriptor, directories, padding |
| `disc.ok` | Size and write time of every file at the last full verification |
| everything else | The disc's files. Ordinary files hold plain user data; a file with any sector that cannot be rebuilt from its user data (XA audio, movies) keeps raw 2352-byte sectors |

`disc.map` is a disc image path like a `.cue`: `ISOReader`, `resolve_disc_path`
and `identify_disc` accept it, and it counts as the complete layout for the
online policy.

## Guarantees

- The installer accepts only the declared SHA-256, then rebuilds the whole image
  from the extracted files and compares it before publishing the folder. A failed
  or cancelled attempt leaves the previous state.
- Raw sectors are rebuilt byte for byte (header, subheader, EDC, ECC), so game
  timing, TOC and online identity are those of the original image.
- At launch the recorded identity is trusted while no file changed size or write
  time. Otherwise the whole image is verified again; a mismatch is refused.
- The folder can be moved or copied to a new version of the game.

Only single-track Mode 2 discs are supported. An image selected with `--disc` or
`--mod-resource` keeps working without an installation, except that an installed
disc wins over a mod's selected image.

`disc_install_test <image> <empty dir> <sha256>` installs a real disc and compares
every sector with the original.
