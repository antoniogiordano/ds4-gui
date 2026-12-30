[ "$(uname -s)" = Darwin ] || { echo "Documents works only on macOS for now" >&2; exec cat > /dev/null; }
command -v uv > /dev/null || { echo "Documents needs uv: https://docs.astral.sh/uv/" >&2; exec cat > /dev/null; }
packages=(--no-project --no-config --quiet --python '>=3.10' --with 'python-pptx==1.0.2' --with 'python-docx==1.2.0' --with 'openpyxl==3.1.5' --with 'pillow>=11,<13')
uv run --offline "${packages[@]}" python -I -c '' 2> /dev/null && offline=--offline # quicker, and works without a network
exec uv run $offline "${packages[@]}" python -I -B "$HARNESS/server.py"
