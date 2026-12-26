THUG PC Port @VERSION@ for Windows (x64)
==========================================

An unofficial native port of Tony Hawk's Underground (Xbox, USA, 2003),
made by statically recompiling the original game's code: nothing is
emulated. The port is at an early stage. You need your own copy of the
game; this package contains none of it.

Source code, issues and updates: https://github.com/cdleveille/thug-pc-port


What you need
-------------
- Windows 10 or 11, 64-bit.
- A graphics driver with OpenGL 3.3: the current one from NVIDIA, AMD or
  Intel.
- Your disc image of Tony Hawk's Underground for the Xbox, USA release,
  and about 3.5 GB of free space for the unpacked game.


Setting up
----------
1. Extract the whole .zip to a folder you can write to (not Program
   Files). Keep the .dll files beside thug.exe.
2. Put your disc image in the game folder. A full Redump dump or a trimmed
   XISO both work; the file name must end in .iso or .xiso.
3. Run thug.exe.

The program is not signed, so Windows may say it "protected your PC" the
first time: choose More info, then Run anyway.

The first launch unpacks the image into game (with a progress window),
checks that it is the supported USA release, and starts the game. After
that the image is not needed and can be deleted. Other releases of the
game are refused with a message saying so.


Controls
--------
A controller is player one; plug it in before or during play. It has to be
one Windows sees as an Xbox (XInput) controller; Steam Input can present
others that way. The keyboard drives the menus too:

  Enter or Space      A (accept)
  Backspace or Tab    B (back)
  Escape              Start (pause) while skating; back in menus
  W A S D             left stick
  Arrow keys          D-pad
  F1                  settings (on a pad: click both sticks, L3 + R3)
  F11 or Alt+Enter    fullscreen
  F10                 capture a graphics glitch, for a bug report
  Shift+F10           record two seconds of one (about 1.4 GB)

The settings cover the display (aspect ratio, resolution, antialiasing,
frame rate limit, vsync, brightness), sound and vibration.


Where things are
----------------
Paste these into Explorer's address bar:

Settings  %APPDATA%\thug-pc-port\settings.ini
Log       %LOCALAPPDATA%\thug-pc-port\thug.log (the previous run's is
          thug.prev.log). Attach it to a bug report.
Captures  %LOCALAPPDATA%\thug-pc-port\captures\ (F10)


If something goes wrong
-----------------------
- Nothing happens, or the game exits: read the log above.
- A .dll was not found: extract the whole .zip again, not only thug.exe.
- MFPlat.DLL or MFReadWrite.dll was not found: this is an "N" edition of
  Windows; add the Media Feature Pack in Settings, under optional features.
- Game files kept somewhere else: set the environment variable
  THUG_GAME_DIR to their folder.


Licences
--------
The third-party components, with their licences, are listed in licenses\.
Built into the game: Dear ImGui (MIT), the glad OpenGL loader, the
xboxrecomp toolkit (MIT, with parts from xemu under the LGPL 2.1) and the
mingw-w64 runtime. Their source code, and the port's, is at the address
above. The .dll files (SDL and others) are MSYS2's: licenses\DLLs.txt says
which package each is from and where its source code is.

Tony Hawk's Underground is property of Activision and Neversoft. This is an
unofficial fan project, not affiliated with or endorsed by either.
