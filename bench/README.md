# Which model for which harness

24 tasks, three for each harness of the app, given to one or more models. The model works alone, with the same core, instructions
and tools as in the app. Then a program checks what it made: figures, sizes, formulas, pages that work. The model never sees the checks.

Only for macOS. It needs what the harnesses need (uv, Blender with its addon, Chrome), and also clang and Node.js.

    make && make build/bench-run
    python3 bench/bench.py OUT mistral=/path/to/one.gguf qwen4=/path/to/another.gguf --seconds 1200

- `OUT` is a folder outside this one. For each task it keeps the files made, everything that happened (`events.jsonl`) and the score
  (`result.json`). Running a task again replaces its folder.
- `--only code-cart,web-todo` runs some tasks, `--seconds` is the limit for each, `--think` how much the model reasons (0, 1 or 2).
- `python3 bench/bench.py OUT --check` repeats the checks on the files already made, without a model.

One model at a time is loaded, on port 8010. It takes hours and most of the memory and graphics card: leave the computer to it.

A high score does not mean a good-looking result: a box that covers a text passes. To judge by eye, put two models side by side, as
A and B in random order, and open `OUT/sheets/key.json`, which says who is who, only after choosing:

    uv run --no-project --with pillow python bench/sheets.py OUT mistral qwen4

**Permissions.** Nobody is there to approve. In Code and Python the model can use `bash`, so all of it runs in a macOS sandbox: no
network but the model, nothing read from your home except what the tools need, nothing written outside the folder of the task and the
temporary ones. In the other harnesses `bash` is refused.

**Limits.** Each task runs once, and models answer differently each time: small differences mean nothing. The tasks are few and ours.

To add a task: an entry in `TASKS`, at the end of `tasks.py`, with the harness, the files to start from, the request and a check.
