# The first time uv downloads the two packages, about 6 MB.
command -v uv > /dev/null || { echo "error: 3D Modeling needs uv. Tell the user to install it: https://docs.astral.sh/uv/"; exit 1; }
packages=(--no-project --no-config --quiet --python '>=3.10' --with 'numpy>=2,<3' --with 'manifold3d==4.0.0')
uv run --offline "${packages[@]}" python -I -c '' 2> /dev/null && offline=--offline # quicker, and works without a network
exec uv run $offline "${packages[@]}" python -I -B "$HARNESS/build.py" "$path" "$formats"
