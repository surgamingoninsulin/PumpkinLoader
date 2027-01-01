# PumpkinLoader

A mod loader for **Pumpkin Days** (Pumpkin Online on Steam, game version 1.0.6).
Mods can be written in **C++** (DLL) or **Lua**, or be plain **content mods** (JSON + files).

Fan-made. Not made by or affiliated with the Pumpkin Days developers.

## Install (players)

1. Download the latest zip from [Releases](../../releases) and unpack it.
2. Close Pumpkin Days, run `PumpkinLoader.exe` and press **INSTALL**.
   It downloads the latest PumpkinLoader from GitHub, finds the game through Steam and sets the Steam launch option for you.
   (Offline, or with **Shift** held, it installs the files inside the exe instead.)
3. Press Play in Steam as usual. The game now starts with mods.

`PumpkinLoader.exe` also has:

| Button | What it does |
|---|---|
| **LAUNCH GAME** | Starts Steam if needed, then Pumpkin Days |
| **GET MODS** | Lists mods from GitHub and installs them with one click |
| **MANAGE MODS** | Add a mod (.zip or its `mod.json`), remove it (it goes to the Recycle Bin) or change its settings |
| **CONSOLE** | The loader's log and console commands (type `help`) while the game runs |
| **UNINSTALL** | Removes the loader and clears the Steam launch option |

**Settings** on a mod opens its `.ini` / `.json` files as a form: checkboxes for on/off values, click-and-press buttons for hotkeys, and fields for numbers and text. In `.json` settings files every group and list ends with a **+ Add setting** / **+ Add item** button: type a name, pick a type (text, number, on/off, list, group, or a copy of the entry above) and it is added; **✕** removes a setting, group or item. Comments in the file show as help text, and saving keeps the file's comments and layout.

Mods go in `<game>\PumpkinOnline\Binaries\Win64\PumpkinLoader\Mods\`, with one folder per mod.
Add `-nomods` after `%command%` in the launch options to start the plain game.

## Mods

| Mod | What it does |
|---|---|
| [PumpkinCamera](https://github.com/surgamingoninsulin/PumpkinCamera) | First-person camera (V) |
| [PumpkinCheats](https://github.com/surgamingoninsulin/PumpkinCheats) | God mode, fly, noclip, speed |
| [PumpkinExpanded](https://github.com/surgamingoninsulin/PumpkinExpanded) | Year-round farming, cheaper travel, more quests and dates, faster animals, bigger bags |
| [PumpkinSkills](https://github.com/surgamingoninsulin/PumpkinSkills) | Skill tree: earn XP, unlock crops and recipes |
| [PumpkinSteps](https://github.com/surgamingoninsulin/PumpkinSteps) | Footstep sounds that match the ground |

[See every mod with the `pumpkinloader-mod` topic →](https://github.com/topics/pumpkinloader-mod)

### Game data tables (`GameData`)

Pumpkin Days has its own data-table modding (`PumpkinOnline\Content\Modding`), but it runs only one profile at a time. With PumpkinLoader, any mod can include a `GameData` folder that is laid out like a profile, for example `GameData\Blueprints\Data_Tables\Farming_Crops_Data.json`:

```json
{ "Rows": [ { "RowName": "Potato", "CanRegrow": true } ] }
```

Each time the game starts, PumpkinLoader.exe merges your own selected profile and then the `GameData` of every enabled mod, in `LoadOrder`, into the profile `PumpkinLoader` and selects that profile. Rows with the same `RowName` are combined field by field, so a later mod wins on the fields it sets, and new rows are added. `Mod_Profiles\PumpkinLoader\_made_by_PumpkinLoader.txt` lists what was merged, and the game writes its logs to `Mod_Profiles\PumpkinLoader\Logs`. Starting with `-nomods` selects your own profile again.

---

## For mod makers: getting your mod into GET MODS

**GET MODS** searches GitHub for repositories with the topic **`pumpkinloader-mod`**.
Without that topic, your mod will not show up in PumpkinLoader.

### 1. Add the topic `pumpkinloader-mod` (required)

On GitHub, open your mod's repository:

1. On the repository's main page, find the **About** box on the right.
2. Click the **⚙️ gear icon** next to **About**.
3. In the **Topics** field, type `pumpkinloader-mod` exactly as written: lowercase, with a dash.
4. Click **Save changes**.

Or from the command line, with the [GitHub CLI](https://cli.github.com/):

```bash
gh repo edit <owner>/<repo> --add-topic pumpkinloader-mod
```

### 2. Make the repository public

GitHub search only finds public repositories.

### 3. Put a `mod.json` at the repository root

PumpkinLoader reads `mod.json` from the root of your **default branch**. If it isn't there, your mod shows up red as *"no mod.json in the repository"*.

```json
{
  "Name": "MyMod",
  "Version": "1.0.0",
  "LoaderVersion": "0.7.0",
  "GameVersion": "1.0.6",
  "Author": "YourName",
  "Description": "One line about what the mod does.",
  "Dll": "MyMod.dll",
  "Enabled": true
}
```

| Field | Needed | Meaning |
|---|---|---|
| `Name` | yes | Name shown in the mod list |
| `Version` | yes | Your mod's version |
| `LoaderVersion` | **yes** | Lowest PumpkinLoader version the mod works with. If it's missing, the mod shows up red. |
| `GameVersion` | recommended | Pumpkin Days version the mod is made for (`1.0.6`) |
| `Author`, `Description` | recommended | Shown in GET MODS. If they are missing, the GitHub owner and repository description are used. |
| `Dll` | C++ mods | The mod's DLL file |
| `Lua` | Lua mods | The Lua entry file, e.g. `main.lua` |
| `Enabled` | no | `false` = installed but not loaded (default `true`) |

A mod shows up **green** when `LoaderVersion` is not newer than the player's PumpkinLoader and `GameVersion` matches the game. Otherwise it shows up red, with the reason.

### 4. Publish a release with a .zip (strongly recommended)

When a player installs your mod, PumpkinLoader downloads the first `.zip` asset of your **latest release**.
If there is no release, it downloads the source of the repository instead. That doesn't work for C++ mods, because the source has no built DLL.

Put the mod's files at the root of the zip (`MyMod.dll`, `mod.json`, config files), not inside a subfolder.
The mods above use a GitHub Actions workflow (`.github/workflows/release.yml`) that builds the zip and publishes a release whenever `Version` in `mod.json` changes. Copy one of those workflows to start.

### Checklist

- [ ] Topic `pumpkinloader-mod` added
- [ ] Repository is public
- [ ] `mod.json` at the root of the default branch, with `LoaderVersion`
- [ ] Release with a `.zip` holding the mod's files at its root

Only install mods you trust: a C++ mod runs as native code inside the game.

---

## Building PumpkinLoader

You need Windows, Visual Studio (MSVC x64), CMake and Ninja. `build.bat` expects Visual Studio in its default folder; change the `VS` path at the top of the file if yours is somewhere else.

```bat
build.bat     :: builds the loader, the Lua module and PumpkinLoader.exe into build\
package.bat   :: makes dist\PumpkinLoader-<version>.zip
```

The C++ mod API is in [`include/PumpkinLoader/`](include/PumpkinLoader/). To make your own mod, start with [PumpkinModExamples](https://github.com/surgamingoninsulin/PumpkinModExamples): one example of each mod type, explained step by step.
