PumpkinLoader @VER@ - mod loader for Pumpkin Days (Steam)
==========================================================
Fan-made. Not made by or affiliated with the Pumpkin Days developers.

EASY WAY: PumpkinLoader.exe
  Close Pumpkin Days, run PumpkinLoader.exe and press INSTALL.
  INSTALL / REINSTALL downloads the latest PumpkinLoader from GitHub first (offline, or with
  Shift held, it installs the files inside this exe).
  It finds the game through Steam by itself. If it can't, press CHANGE FOLDER.
  INSTALL also sets Pumpkin Days' Steam launch option (Steam closes for a moment to save it),
  so pressing Play in Steam starts the game with mods.
  PumpkinLoader.exe also has:
    LAUNCH GAME   starts Steam if needed, then Pumpkin Days
    MANAGE MODS   add a mod (.zip or its mod.json), remove (moved to the Recycle Bin),
                  change a mod's settings in a form (checkboxes, hotkeys, values;
                  + adds a setting/item to a .json, x removes one)
    CONSOLE       the loader's log and commands (type help) while the game runs

HOW IT WORKS
  Steam launch option:  "<game>\PumpkinOnline\Binaries\Win64\PumpkinLoader.exe" %command%
  When you press Play, Steam starts PumpkinLoader.exe. It starts the game, loads
  PumpkinLoader.dll into it and shows the game's log in its CONSOLE window. It closes
  by itself when you quit the game. No game files are changed.

BY HAND
  1. Copy the "PumpkinOnline" folder from this zip into your game folder
     (usually C:\Program Files (x86)\Steam\steamapps\common\Pumpkin Online), merge folders.
  2. In Steam: Pumpkin Days > Properties > Launch Options, enter
       "<your game folder>\PumpkinOnline\Binaries\Win64\PumpkinLoader.exe" %command%

WHAT THE FILES ARE
  PumpkinOnline\Binaries\Win64\PumpkinLoader.exe
      Installer, launcher, mod manager and console. Steam starts it (launch option).
  PumpkinOnline\Binaries\Win64\PumpkinLoader\PumpkinLoader.dll
      The loader itself (C++ mod API, content patcher, console commands, footsteps system).
  PumpkinOnline\Binaries\Win64\PumpkinLoader\PumpkinLoader.Lua.dll
      Runs Lua mods (main.lua).
  PumpkinOnline\Binaries\Win64\PumpkinLoader\Mods\
      Put mods here, one folder per mod (each has a mod.json).
  Created on the first start: PumpkinLoader.ini (settings) and PumpkinLoader.log (log).

EXTRA LAUNCH OPTIONS (after %command%)
  -nomods      start the plain game: no loader, no mods
  -noconsole   (the console is in PumpkinLoader.exe anyway)

REMOVE
  Run PumpkinLoader.exe and press UNINSTALL (it also clears the Steam launch option),
  or delete PumpkinLoader.exe + the PumpkinLoader folder and clear the launch option in Steam.
