# The first time uv downloads the two packages, about 6 MB.
command -v uv > /dev/null || { echo "Vector Drawing needs uv: https://docs.astral.sh/uv/" >&2; exec cat > /dev/null; }
packages=(--no-project --no-config --quiet --python '>=3.10' --with 'resvg-py==0.6.0' --with 'pillow>=11,<13')
uv run --offline "${packages[@]}" python -I -c '' 2> /dev/null && offline=--offline # quicker, and works without a network
exec uv run $offline "${packages[@]}" python -I -B "$HARNESS/server.py"
