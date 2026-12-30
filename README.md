# ds4-gui

Native app for Mac and Linux that turns a model running on your own computer into an agent that works on a project folder.

It is a separate project, not a fork of [ds4](https://github.com/antirez/ds4) by antirez and not
affiliated with it: ds4-server runs the model, this app is the client, with the agent loop, the tools and the window. You download
ds4 on its own and it is never changed; this repository holds none of its source, only the small patches in `patch/`.

- `core/`: all the logic, in C (network, agent loop, tools, permissions, attachments, starting ds4-server).
- `ui/`: only the window. `ui/main.m` is the one for the Mac, in Objective-C; `ui/linux/` the one for Linux, in C with GTK 4. Both
  call the same functions of `core/`.
- `patch/`: three small changes to ds4-server: `inject` (we begin the reasoning), `GET /v1/status` (what it is doing) and
  clearer errors for tool calls it cannot read.
- `test/`: tests with a fake ds4-server, no model needed.
- `harnesses/`: what the agent is for: Files, Code, Python, 3D Modeling, Blender, Documents, Vector Drawing, Web Page. `docs/harnesses.md` explains how to change them and make your own.

## Install on a Mac

For Linux, see [below](#install-on-linux).

You need a Mac with Apple Silicon, macOS 14 or later, and Apple's command line tools (`xcode-select --install`).

1. Put this project and [ds4](https://github.com/antirez/ds4), which runs the model, in the same folder. The ds4 folder must be
   called `ds4`:

       git clone https://github.com/antirez/ds4.git
       git clone https://github.com/antoniogiordano/ds4-gui.git

2. Download a model with the script of ds4. It also makes the link `ds4flash.gguf`, the model the app loads at first:

       cd ds4
       ./download_model.sh mistral5-nano-tq2

   | Memory of the Mac | Mistral 5 Nano | Download |
   |---|---|---|
   | 32 GB | `mistral5-nano-tq2` | 34 GB |
   | 64 GB | `mistral5-nano-balanced` | 45 GB |
   | 128 GB | `mistral5-nano-best` | 54 GB |

   The first is the one this app was developed with, on a 32 GB MacBook Pro M5: it does not fit in memory, so part of it is read
   from the SSD while it works. The other two are the advice of ds4 and were not tried here. They all see pictures.
   `./download_model.sh` alone lists the other models.

3. Build and open the app:

       cd ../ds4-gui
       make
       open ds4-gui.app

`make` builds everything: there is no need to build ds4 first, and its folder is never changed. It copies the ds4 source to
`build/ds4`, applies `patch/`, builds ds4-server and puts it inside `ds4-gui.app` with the interface. If ds4 is elsewhere:
`make DS4=/path/to/ds4`.

The first time, the app asks for the project folder the model will work in, and macOS may ask to let it read your folders.
The app is signed only for the Mac that built it: on another Mac, build it there.

Some harnesses need more. The others work as they are:

- **Python**, **3D Modeling**, **Vector Drawing**, **Documents** and **Web Page** need [uv](https://docs.astral.sh/uv/). The first time, all but
  Python download the Python packages they use.
- **Documents** and **Web Page** also need Chrome or Chromium in Applications, to make the pictures. Documents works only on macOS for now.
- **Blender** needs uv, [Blender](https://www.blender.org) in Applications (tried with 5.2), and once:

      uvx mcp-for-blender install-addon

To update: `git pull` in both folders, then `make` here. If `make` stops at `patch`, ds4 changed the lines we modify: go back to
a ds4 that works (the last one tried is `f2593ef`) and open an issue.

## Install on Linux

**What was tried**: on Ubuntu 24.04 (ARM, in a container) the app and ds4-server build, all the tests pass and the window works with a
stand-in for the model. **What was not**: a real model, an NVIDIA or AMD card, x86, Wayland, other distributions, dropping or
pasting files into the window. If you try one, open an issue and say how it went.

ds4 needs a supported graphics card: NVIDIA with CUDA, or AMD Strix Halo with ROCm. Its own README says what to install for them.
The app needs GTK 4.10 or later and glibc 2.34 or later. On Ubuntu or Debian:

    sudo apt install clang make pkg-config libgtk-4-dev librsvg2-common rsync patch bubblewrap

Put the two projects side by side and download a model, as in steps 1 and 2 for the Mac. Then:

    cd ../ds4-gui
    make
    ./ds4-gui-linux/ds4-gui

`make` builds ds4 with its `cuda-generic` target. For another card: `make GPU=cuda-spark` or `make GPU=strix-halo`.
`make install` adds the app to the menu of your desktop, for your user only; the app stays in this folder, so do not move it.

What differs from the Mac:

- **3D Modeling** runs the scripts of the model in a sandbox made by bubblewrap. Some distributions, like Ubuntu 24.04, may
  stop programs from making one: then the tool says so and builds nothing.
- **Blender** works only on the Mac for now.
- The load of the graphics card is shown for NVIDIA and AMD, when their driver reports it.
- Files: chats and your harnesses in `~/.local/share/ds4-gui`, settings in `~/.config/ds4-gui`, the log of ds4-server in
  `~/.local/state/ds4-gui`. Everywhere below, read these for the folders in `~/Library`, and Ctrl for ⌘. F9 hides the list of chats.

## The model server

You do not have to configure it. The app talks to ds4-server over HTTP, only inside your Mac. When it opens:

1. if a ds4-server already answers on port 8000, it uses that one and leaves it running on quit;
2. otherwise it starts its own, inside the ds4 folder, and stops it on quit.

It looks for the ds4 folder in `DS4_DIR`, then the one chosen in the Model menu, then `ds4` next to this project, then
`~/Documents/ds4`. It starts the server with:

| Option | Value | Change it with |
|---|---|---|
| `--port` | 8000 | `DS4_PORT` |
| `--ctx` | 32768, how many tokens the model can keep in mind | `DS4_CTX` |
| `-m` | `ds4flash.gguf` | the Model menu |
| `--ssd-streaming` | always on: reads from the SSD what does not fit in memory | your own server, below |

The variables are read when the app starts:

    open --env DS4_CTX=65536 ds4-gui.app

For any other option, start the server yourself, from the ds4 folder, before the app. Use the one inside the app: a plain
ds4-server works too, but without the live speeds and the text that opens the reasoning. For example, without SSD streaming, when
the model fits in memory:

    cd ../ds4
    ../ds4-gui/ds4-gui.app/Contents/MacOS/ds4-server --ctx 65536 --port 8000

`ds4-server --help` lists the options. The log of the server started by the app is `~/Library/Logs/ds4-gui/ds4-server.log`.

## Chats

Every chat is saved from its first message and listed on the left, by project folder, the most recent first. Click one to go
on with it; the + next to a folder starts a new one there; right click to move one to the Trash. The model reads a reopened
chat again with the next message. ⌃⌘S, or the button at the top, hides the list; in a narrow window it folds away by itself.

The model works on one chat at a time, but you can open the others meanwhile. The dot next to a chat: green working, orange
waiting for you, blue finished while you were elsewhere. Files: `~/Library/Application Support/ds4-gui/chats`, readable only
by your user, with the pictures inside; nothing is sent anywhere.

## Harnesses

A harness turns the model into an agent for one job: instructions, tools and MCP servers. Choose it on the empty screen. Once the
chat has started the choice is fixed: New Chat to change it.

A harness can **extend** another one: it gets all its instructions and tools, then adds or removes some. When the first one
changes, those that extend it follow.

Chat > Harnesses… (⇧⌘H) shows them as a tree. There you make a new one from any of them, write its instructions, switch tools
on and off, choose how much the model reasons, and add shell commands and MCP servers as tools. The ones of the app can be customized, and restored later. No code
and no rebuild: [docs/harnesses.md](docs/harnesses.md).

The ones of the app, each made from the one above it:

    Files                 look at files and change them
    ├─ Code               + shell
    │  ├─ Python          + tests
    │  └─ 3D Modeling     + solids from a script, no Blender needed
    │     └─ Blender      + Blender: pictures, .blend files
    ├─ Documents          + PowerPoint, Word and Excel files, and sees them
    ├─ Vector Drawing     + sees the SVG files it draws
    └─ Web Page           + sees the page and tries it

- **Files**: `list`, `read`, `write` and `edit`, only inside the project folder, and `ask`, a question for you with options to pick, one or
  more, and always room for your own answer. "You Decide" leaves the choice to the model. It cannot run anything. Pictures and
  files dropped in the chat are read by the app, so they work in every harness.
- **Code**: adds `bash`.
- **Vector Drawing**: logos, icons, diagrams, posters and scenes as `.svg` files. The model writes the file and corrects it from what it
  sees. Adds `look`: the drawing as a picture, whole or a part enlarged, with what is wrong in the file, like a color that is used
  but not defined. With `reference` it puts the last picture you attached, or an image of the project, next to the drawing.
  Drawings cannot load other files or addresses. It needs a model that sees pictures.
- **Documents**: `.pptx`, `.docx` and `.xlsx` files. The model writes a Python script with python-pptx, python-docx or openpyxl. Adds:
  - `make`: runs the script and saves the documents next to it, with what looks wrong, like a shape past the edge, a text too long
    for its box or a figure written as text. A document that you made or changed is never replaced;
  - `look`: slides, pages or sheets as a picture. It comes from Quick Look, which is not Office: it does not calculate formulas,
    does not show the charts of a sheet, and may break pages elsewhere. Open the file before sending it.
- **Web Page**: pages and small tools in one `.html` file, with nothing loaded from the network. Adds `look`: the page as a picture, wide
  or as on a phone, with the errors of the console. It can run JavaScript first, to press a button and see what happens.
- **Python**: uses `uv`, and adds `test`, which runs pytest.
- **3D Modeling**: the model is described by a Python script (millimeters). If you do not say what it is for, it asks, because that
  decides the files and how it is built: `.stl` to print (one closed solid, no colors), `.glb` for web, games and renders, `.obj` (with its
  `.mtl`) for other programs. Adds `build`: it runs the script, measures the solid, says what is wrong and saves the chosen formats
  next to it. It works from the measures: it cannot see the result, so open the file to check the look.
- **Blender**: the same scripts, built in Blender. Instead of `build` it has:
  - `model`: like `build`, and saves `.blend` too;
  - `look`: a picture from any angle, shown in the chat and given to the model if it can see. With `reference` it puts the
    last picture you attached, or an image of the project, next to the model to compare them;
  - `execute_blender_code`: Python in the open scene, to inspect or try things.

In both, a `.blend`, `.glb` or `.obj` that you made or changed is never replaced.

Blender is only an MCP server, like any you can add yourself: `harnesses/blender/server.py`. It drives Blender through
[mcp-for-blender](https://pypi.org/project/mcp-for-blender/), offers the tools of that server, and adds `model` and `look` to them. The
pictures come back through MCP too, so the model sees them. The other tools of mcp-for-blender can be switched on in Chat > Harnesses…

It opens a window that you can watch, apart from a Blender of yours, which can stay open. Every `model` and `look` rebuilds the scene
from the script: changes made by hand in that window are lost. To work by hand, open the saved `.blend` in your own Blender.

The scripts of `build` and of Documents, Blender and mcp-for-blender run in a macOS sandbox. Scripts and Blender can read the project but no other
personal file in your home, write only to a temporary folder, and cannot use the network or start programs. mcp-for-blender can only
reach that Blender: its telemetry, downloads and paid cloud tools are cut off. On Linux the sandbox of `build` hides your home and
`/tmp`, except the project, has no network, and what a script starts stays inside it. The ready-made functions (`box`, `lathe`, `tube`,
`cut`, `join`, `color`...) are in `harnesses/blender/inside.py` for Blender, and in `harnesses/3d-modeling/build.py` without it.

## Permissions

`list` and `read` run by themselves and stay inside the project. `write` and `edit` change project files without asking
(can be turned off in the settings), except those in `.git`. The 3D tools never ask, because they run in a sandbox and write only
the model files next to the script. `bash` always asks, and so do
the commands and MCP tools of a harness, unless it says otherwise. `bash` runs with the permissions of your
user and can leave the project: read the command before allowing it.

Settings (⌘,): reasoning off, low or high, for the harnesses that do not choose their own, and a text the model starts its reasoning with (or its reply, when off).
Full screen: ⌃⌘F or the green button.

No token or step limits: it works until it is done or you press Stop. When the context is 70% full the model summarizes
and goes on. If the reasoning repeats itself, the app cuts it back to the first copy, adds "I'm looping, I stop it here"
and lets it go on; after two attempts it answers without reasoning. Ten identical calls in a row stop the work.

Bottom bar: state (idle, reading, thinking, writing, running, waiting for you), output and prefill speed, GPU, context,
RAM and disk reads. When idle, the speeds are the last measured. ⌘D or the arrow at the right: details and ds4-server log.

Under the title is the file of the loaded model. To change it: Model menu, which lists the files in the ds4 folder and in
its `gguf/`; the server restarts and the chat stays. At first the link `ds4flash.gguf` decides, which `download_model.sh`
points to the downloaded model; the app never changes it.

## Tests

    make -j4 -k test

On Linux without a screen: `xvfb-run -a make -k test`.

They use a fake ds4-server, so no model is needed. The ones for 3D Modeling need uv, those for Blender also Blender and its MCP server,
those for Documents and Web Page uv and Chrome.

To compare real models, `bench/` gives them 24 tasks, three for each harness: [bench/README.md](bench/README.md).

## Proposals

Nothing in this section exists yet. Ideas and pull requests are welcome.

**More harnesses in this repository.** One folder each in `harnesses/`, ready to use. Ideas:

| Harness | Extends | Would add |
|---|---|---|
| Next.js | Code | build and type check; a browser through MCP, to see the page and its errors |
| Database | Code | PostgreSQL or MongoDB through MCP, read-only unless you allow more |
| Data analysis | Python | tables and charts shown in the chat |
| Printable parts | 3D Modeling | checks for overhangs and thin walls, screw and thread sizes |
| Writing | Files | instructions on style |

What we ask of a new one:

- **Few tools.** The model reads every tool in each chat, and a local model gets slower and picks worse with many.
- **Safe by default.** Commands and MCP tools ask before running. `"approval": "never"` only for what cannot send anything or change
  your files, such as `build`, which locks the script in a sandbox.
- **Proof that it helps.** A few tasks that a program can check without an AI, such as tests that must pass, to compare it with
  the one it extends.

**Harnesses of a project.** A folder in the project itself, shared with those who work on it. Since a harness can start
programs, the app would first show what it runs and wait for a yes.

**A sandbox for MCP servers.** Today only the one of Blender is locked in, by its own script.

## License

MIT, see [LICENSE](LICENSE). The patches in `patch/` contain lines of ds4, also MIT.
