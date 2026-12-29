command -v uv > /dev/null || { echo "Blender needs uv: https://docs.astral.sh/uv/" >&2; exec cat > /dev/null; }
exec uv run --no-project --no-config --quiet --python '>=3.10' python -I -B "$HARNESS/server.py"
