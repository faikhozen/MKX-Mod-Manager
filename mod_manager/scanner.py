"""Pack scanning, swap.ini I/O, and conflict detection for MKX Mod Manager."""
import json
import re
from dataclasses import dataclass, field
from pathlib import Path


@dataclass
class PackInfo:
    name: str
    path: Path
    files: list          # .xxx filenames in Asset/
    total_size: int      # bytes
    enabled: bool
    target_slots: list   # human-readable character names derived from filenames


def get_game_root(config_path: Path) -> Path | None:
    """Derive game root from config.local.json asset_dir (…/MK10/Asset → parent)."""
    try:
        with open(config_path, encoding="utf-8") as f:
            cfg = json.load(f)
        asset_dir = Path(cfg["asset_dir"])
        return asset_dir.parent
    except (OSError, KeyError, json.JSONDecodeError):
        return None


def scan_packs(mods_dir: Path, ini_path: Path) -> list[PackInfo]:
    """Scan _mods/ for pack directories, read enabled state from swap.ini."""
    if not mods_dir.is_dir():
        return []
    enabled_map = read_ini_enabled(ini_path)
    packs: list[PackInfo] = []
    for entry in sorted(mods_dir.iterdir()):
        if not entry.is_dir():
            continue
        asset_dir = entry / "Asset"
        if not asset_dir.is_dir():
            continue
        files = sorted(
            f.name for f in asset_dir.iterdir()
            if f.is_file() and f.suffix.lower() == ".xxx"
        )
        total_size = 0
        for fname in files:
            try:
                total_size += (asset_dir / fname).stat().st_size
            except OSError:
                pass
        packs.append(PackInfo(
            name=entry.name,
            path=entry,
            files=files,
            total_size=total_size,
            enabled=enabled_map.get(entry.name, True),
            target_slots=[filename_to_slot(f) for f in files],
        ))
    return packs


def read_ini_enabled(ini_path: Path) -> dict[str, bool]:
    """Parse [Pack_<name>] Enabled= from swap.ini. Default True if absent."""
    result: dict[str, bool] = {}
    if not ini_path.exists():
        return result
    current_section: str | None = None
    try:
        with open(ini_path, encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line.startswith("[") and line.endswith("]"):
                    current_section = line[1:-1]
                elif "=" in line and current_section:
                    key, _, val = line.partition("=")
                    if current_section.startswith("Pack_") and key.strip().lower() == "enabled":
                        pack_name = current_section[5:]
                        result[pack_name] = val.strip() == "1"
    except OSError:
        pass
    return result


def write_ini_enabled(ini_path: Path, pack_name: str, enabled: bool):
    """Set (or create) [Pack_<name>] Enabled= in swap.ini, preserving comments."""
    section = f"[Pack_{pack_name}]"
    val = "1" if enabled else "0"
    lines: list[str] = []
    if ini_path.exists():
        with open(ini_path, encoding="utf-8") as f:
            lines = f.readlines()

    in_section = False
    found_key = False
    section_start = -1

    for i, line in enumerate(lines):
        stripped = line.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            if in_section:
                break  # reached next section
            if stripped == section:
                in_section = True
                section_start = i
            continue
        if in_section and stripped.lower().startswith("enabled"):
            lines[i] = f"Enabled={val}\n"
            found_key = True
            break

    if not in_section:
        # Section doesn't exist — append at end
        if lines and not lines[-1].endswith("\n"):
            lines.append("\n")
        lines.append(f"\n{section}\n")
        lines.append(f"Enabled={val}\n")
    elif not found_key:
        # Section exists but no Enabled key — insert after header
        lines.insert(section_start + 1, f"Enabled={val}\n")

    with open(ini_path, "w", encoding="utf-8") as f:
        f.writelines(lines)


def detect_conflicts(packs: list[PackInfo]) -> dict[str, list[str]]:
    """Return {filename: [pack_names]} for files targeted by 2+ enabled packs."""
    file_to_packs: dict[str, list[str]] = {}
    for pack in packs:
        if not pack.enabled:
            continue
        for f in pack.files:
            file_to_packs.setdefault(f.lower(), []).append(pack.name)
    return {f: names for f, names in file_to_packs.items() if len(names) > 1}


def filename_to_slot(filename: str) -> str:
    """Derive a human-readable character name from a .xxx filename.

    CHAR_Jax_C.xxx  -> Jax
    CHAR_Kenshi_B.xxx -> Kenshi
    Char_Triborg_A.xxx -> Triborg
    char_scorpion_a.xxx -> Scorpion
    """
    name = filename.rsplit(".", 1)[0]
    # Strip CHAR_ / Char_ / char_ prefix (case-insensitive)
    if name.upper().startswith("CHAR_"):
        name = name[5:]
    # Strip trailing _A, _B, _C, _M, _DLC_A, _Jr_A etc. (case-insensitive)
    name = re.sub(r"(_[A-Za-z]{1,2}|_DLC_[A-Za-z]|_Jr_[A-Za-z])$", "", name)
    # Replace underscores with spaces, title-case
    name = name.replace("_", " ").strip()
    return name.title() if name else filename


def format_size(nbytes: int) -> str:
    """Human-readable file size."""
    if nbytes < 1024:
        return f"{nbytes} B"
    elif nbytes < 1024 * 1024:
        return f"{nbytes / 1024:.1f} KB"
    else:
        return f"{nbytes / (1024 * 1024):.1f} MB"