# Sessions: changing one, adding one

A session type (Code, 3D Modeling) is three things: a name, the instructions given to the model (the start of the system prompt)
and the list of its tools. They are all in the `modes[]` table at the top of `core/tools.c`. After any change: `make`, then quit
and reopen the app. A chat keeps the instructions it started with, so try changes in a new chat.

## Change the instructions

Edit the text of the mode in `modes[]`. Keep exactly one `%s`: it becomes the project folder. The app adds two sentences after the
text, for every mode: when to ask the user, and to answer in their language. They are in `start_history` in `core/agent.c`.

Keep it short: the model reads it in every chat, and it takes room from the context.

## Change the tools of a mode

The tools of a mode are the ones in its list. Take a line out and the model neither sees that tool nor can call it. `COMMON_TOOLS`
(`ask`, `list`, `read`, `write`, `edit`) is in both.

A tool is described with a macro: name, description for the model, parameters, required parameters. `S` is a text parameter,
`I` a whole number:

```c
FN("bash", "Run a shell command in the project directory.", S("command") "," I("timeout_sec"), "\"command\"")
```

## Add a tool

1. Describe it with `FN` in the list of the modes that need it. Separate the tools with `","`.
2. Do the work in `tool_run`, in the same file. Return the text for the model and set `*ok`; for an error,
   `return failed(ok, "why")`. A path that comes from the model must go through `resolve`, which keeps it inside the project.
3. Permission: a new tool asks the user before every run. To let it run by itself, add it to `tool_needs_approval`. Do that only if
   it cannot change files, start programs of the project or use the network.

## Add a mode

This example is a Python session: Code plus a tool that runs the tests.

1. In `core/tools.h`, add it before `MODE_COUNT`:

   ```c
   typedef enum { MODE_CODE, MODE_3D, MODE_PYTHON, MODE_COUNT } agent_mode;
   ```

2. In `core/tools.c`, add it at the end of `modes[]`:

   ```c
   [MODE_PYTHON] = {"Python",
   "You are a Python agent working in %s. Use the tools to inspect and change the project; prefer edit for small changes. "
   "Paths are relative to the project. Use uv for packages. After a change run test, and finish only when it passes. Be concise.",
   "[" COMMON_TOOLS
   FN("bash", "Run a shell command in the project directory. Default timeout 120 seconds.", S("command") "," I("timeout_sec"), "\"command\"") ","
   FN("test", "Run the tests of the project with pytest. path: one file or folder, all when missing.", S("path"), "")
   "]"},
   ```

3. In `tool_run`, before the last `return`:

   ```c
   if (!strcmp(name, "test")) {
       if (path && !resolve(root, path, false, file, err)) return failed(ok, err);
       char *argv[] = {"/usr/bin/env", "uv", "run", "--with", "pytest", "pytest", "-q", path ? file : NULL, NULL};
       return run_program(root, argv, 300, stop, ok);
   }
   ```

The button on the empty screen appears by itself. Two optional touches in `ui/main.m`: the icon in the list of chats and the text
of the empty screen (search for `MODE_3D`; without them the new mode gets those of Code).

Do not rename a mode later: chats are saved with its name, and old ones would open as Code.

## Use an MCP server

There is no list of MCP servers to fill in yet: each one needs some C. `core/mcp.c` starts a server that speaks over stdin and
stdout and calls its tools:

```c
mcp *m = mcp_open(folder, argv, env, log_file, 30000, stop, err);
bool ok = mcp_call(m, "tool_name", "{\"key\":\"value\"}", 60000, stop, &text, err);
mcp_close(m);
```

Do not hand all the tools of a server to the model. Describe the few it needs with `FN` and call the server from `tool_run`: that is
what 3D Modeling does, in `core/blender.c`, which also keeps the server open between calls and locks it in a macOS sandbox. An MCP
server is a program with your permissions: without a sandbox it can read your files and use the network.

Making all this possible without C is the first of the [proposals](../README.md#proposals).

## Check

`make -j4 -k test`. `tool("name", "{...}", &ok)` in `test/test.c` calls a tool without a model.
