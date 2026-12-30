# Harnesses

A harness is a folder with two files: `harness.json` (name, tools, MCP servers) and `prompt.md` (instructions). The easy way to
make one is the window in Chat > Harnesses… (⇧⌘H). This page is for those who prefer the files, or want to add one to this repository.

- Those of the app are in `harnesses/` here. `make` copies them into the app.
- Yours are in `~/Library/Application Support/ds4-gui/harnesses`, on Linux in `~/.local/share/ds4-gui/harnesses`. Updating the app does not touch them.

The name of the folder is the id: small letters, digits and `-`. Do not change it later: chats are saved with it, and one whose
harness is gone can be read but not go on. The name on screen can change at any time.

## Example

`harnesses/python/harness.json`:

```json
{
  "name": "Python",
  "extends": "code",
  "commands": [
    { "name": "test", "description": "Run the tests of the project with pytest.",
      "command": "uv run --with pytest pytest -q ${path:+\"$path\"}",
      "parameters": { "path": "One test file or folder. Leave it out to run them all." }, "approval": "ask" }
  ]
}
```

| Key | Meaning |
|---|---|
| `name` | what you see; the only one that is required |
| `extends` | id of the harness it starts from |
| `tools` | built-in tools to add: `ask` `list` `read` `write` `edit` `bash` |
| `without` | inherited tools to take away, of any kind |
| `commands` | shell commands to offer as tools |
| `mcp` | MCP servers |
| `icon` | an [SF Symbol](https://developer.apple.com/sf-symbols/), or the bundle id of an installed app to use its icon, like `org.blenderfoundation.blender`; on Linux, the name of an icon of the system, like `folder-symbolic`; inherited when missing |
| `welcome` | text of the empty screen, inherited when missing |
| `reasoning` | `off`, `low` or `high`: how much the model thinks before it acts. Inherited when missing; when none of them says it, the app's settings decide |

## Instructions

`prompt.md` is the start of the system prompt. `{folder}` becomes the project folder. When a harness extends another, the
instructions of the first come before its own, so write only what is new. The app adds two sentences at the end: when to ask
the user, and to answer in their language.

Keep it short: the model reads it in every chat, and it takes room from the context.

A chat keeps the instructions it started with. Tools are read again each time a chat is opened.

## Extending

- Up to 8 levels. A circle is refused.
- A command or MCP tool with the name of an inherited one takes its place. The names of the built-in tools cannot be reused.
- One of yours with the same id as one of the app takes its place, also for those that extend it. That is what Customize does: it
  makes `code` that extends `code`, which means the original.

## Commands

`command` runs in bash, in the project folder, for 10 minutes at most. The model sees its output and whether it failed.
`parameters` are texts the model can give, name and meaning. They reach the command as shell variables, so what the model writes is
never read as code, as long as you **put them in double quotes**: `"$path"`. A missing one is empty.

Nothing keeps a parameter inside the project: that is up to your command.

A harness can bring its own scripts, in its folder: `$HARNESS` is the path of the folder. `harnesses/3d-modeling` does it: its command is
`bash "$HARNESS/build.sh"`, and the script reads the parameters from the variables.

## MCP servers

```json
"mcp": [
  { "command": "npx -y @playwright/mcp@latest --headless", "tools": ["browser_navigate", "browser_snapshot"], "approval": "ask" }
]
```

`$HARNESS` works here too, so a harness can bring its own server. `harnesses/blender` does it, and shows how to add tools to an
existing server: `server.py` passes its tools on and adds two.

A tool can answer with a picture: it is shown in the chat, and the model sees it if it can. With `"pictures": true` the server also gets
the last picture the user attached, in `params._meta["ds4-gui/picture"]` of every call (`mimeType` and `data` in base64). Without
it, the server never gets the pictures.

Only servers that speak over stdin and stdout. `tools` is the list of the ones to take, never all by itself: each tool slows a local
model down. To see what a server offers, use List Its Tools in the window. The server starts with the first message of a chat, in
the project folder, and stops when the chat is closed.

An MCP server is a program with your permissions: it can read your files and use the network. Add only those you trust. If the
command needs a password, write it in your own harness, never in one you share.

## Approval

Commands and MCP tools ask you before each use, showing what will run. `"approval": "never"` lets them run by themselves: only
for what cannot change your files or send anything out.

## A new built-in tool

Only this needs C, in `core/tools.c`: describe it in `natives[]`, where `true` means that it asks first, and do the work in `tool_run`.
Return the text for the model and set `*ok`; for an error, `return failed(ok, "why")`. A path that comes from the model must go
through `resolve`, which keeps it inside the project. Then any harness can list it in `tools`.

## Check

`make -j4 -k test`. A harness that cannot work shows a warning sign in the window, with the reason.
