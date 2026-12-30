<img width="3000" height="1000" alt="Ardvark Banner Image" src="https://github.com/user-attachments/assets/8397ccd0-b4c5-43b0-b83d-edee1cada9ee" />

<div align="center">
  <h1>Ardvark</h1>
  <p>
    <strong>Roblox MacOS External</strong><br>
    ARM64 & X86_64 - version-946bb971ab374656
    https://discord.gg/urJGFzdA3s
  </p>
</div>

> [!CAUTION]
> This project is intended strictly for educational and research purposes only.
> It is not designed, intended, or endorsed for use in any form of cheating, hacking, or violation of a game's Terms of Service.
>
> The author assumes no responsibility for how this code is used by others. Any misuse is solely the responsibility of the end user.
>
> By using or modifying this code, you agree that you understand and accept these terms.

> [!NOTE]
> This is a **WORK IN PROGRESS PROJECT!!!** Expect things to be unfinished or buggy. You can feel free to contribute however you like.


<div align="center">
    <br><br><a href="https://github.com/yeenrux/Noxium-Site">Website Repo</a>
</div>

<br>

## Installation

Run the following command in your terminal:

```bash
curl -fsSL https://noxium.yeenrux.dev/other/install.sh | bash
```

Or you can, [download the source code](https://github.com/yeenrux/Noxium-Revival/archive/refs/heads/main.zip) and install manually via building.

## Roblox signing

Ardvark needs Roblox to allow debugging. Close Roblox, then run `./codesign.sh` in this folder. It signs normal Roblox (`/Applications/Roblox.app`) and every Roblox copy that Froststrap uses (`~/Library/Application Support/Froststrap/Versions/*/RobloxPlayer.app`). Run it again after Roblox or Froststrap updates Roblox.

## Launcher

`Ardvark Launcher.app` is the easy way to sign Roblox and launch Ardvark. It sits next to `Ardvark.app` and is built by `./bundle.sh`. The launcher UI follows Roblox's dark theme and uses the Builder Sans and Builder Extended fonts from the installed Roblox app.

- **Sign Roblox** closes Roblox, signs every Roblox installation (normal Roblox, the `~/Applications` copy, and Froststrap version copies), checks each signature, then opens Roblox back up. Froststrap copies are only shown and signed when Froststrap is installed (`/Applications/Froststrap.app` or `~/Applications/Froststrap.app`).
- **Launch Ardvark** opens `Ardvark.app` (the overlay). It does not sign Roblox and works even when Roblox is not installed. If Ardvark is already running, it brings it forward.

### Permissions

The launcher lists the two permissions Ardvark needs and has an **Open Settings** button for each one that opens the right macOS System Settings page:

- **Accessibility**: lets Ardvark control the mouse and keyboard (move the mouse, click, and send keys).
- **Input Monitoring**: lets Ardvark read keyboard and mouse input (keybinds and the Alt menu).

When every permission is enabled, the list hides and a small **Permissions accepted** tick appears in the top right of the launcher. While a permission is missing, the launcher checks again every 2 seconds, so it updates as soon as you flip a switch in System Settings.

Signing Roblox does not need App Management because the Roblox apps are ad-hoc signed. If macOS ever blocks a sign (for example right after a Roblox update), allow Ardvark Launcher under **App Management** in System Settings and press **Sign Roblox** again. After the rename from Noxium to Ardvark the app has a new identity, so macOS asks for these two permissions again one time.

You can still use `./codesign.sh` in a terminal if you prefer.


## Dumping offsets

1. Download the 2.2.4 place file from [Theo's Rbx Dumper V2](https://git.imtheo.lol/theo/RbxDumperV2/releases/download/2.2.4/release.zip).
2. Extract the zip and open `place.rbxl` in [Roblox Studio](https://create.roblox.com/docs/studio/setup).
3. Publish the place to Roblox.
4. Open Terminal in this repo's root folder and run `./codesign.sh`.
5. Join the published dumper game in Roblox.
6. Run `./dumper/build.sh`.
7. Run `./dumper/build/dumper` to dump offsets for the running client.

Offsets go to `backend/src/update`. If that folder isn't there, they go to `dumper/build`.

## Todo

- [ ] example
- [x] example

<br>

This project uses my [POC Mac External](https://github.com/yeenrux/Roblox-POC-Mac-External) as a modified base.<br>
This project's dumper is inspired by [Theo's Rbx Dumper V2](https://git.imtheo.lol/theo/RbxDumperV2/releases/tag/2.2.4). Much love to Theo <33<br>

<div align="center">
  <strong>REPORT CRASHES TO @yeenrux ON DISCORD OR OPEN AN ISSUE IN THIS REPO!</strong><br>
  https://discord.gg/urJGFzdA3s
</div>
