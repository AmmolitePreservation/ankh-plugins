"""A game a root has plugins for: <root>\\games\\<name>\\game.cfg names its executable relative to its install folder,
its architecture (x64 or x86), the system DLL its loader stands in for, the companions that also get the plugins and,
for a game whose handlers need one build of the executable, that build's timeDateStamp. A root is this repository or
another folder that holds games (build.ps1 -root). An install carries the game's game.cfg and plugins.txt in the game
folder of its ankh-plugins folder, where the loader reads which game it is in."""
import re
from pathlib import Path

repositoryFolder = Path(__file__).resolve().parents[2]
pluginsFolderName = "ankh-plugins"


class Game:
  def __init__(self, root, name, installFolder):
    self.root = Path(root)
    self.folder = self.root / "games" / name
    configPath = self.folder / "game.cfg"
    if not configPath.is_file():
      gamesFolder = self.root / "games"
      known = sorted(path.parent.name for path in gamesFolder.glob("*/game.cfg"))
      raise ValueError(f"no game named {name!r} in {gamesFolder}; the games are {', '.join(known)}")
    settings = {"executable": [], "architecture": [], "loader": [], "companion": [], "launcher": [], "timeDateStamp": [],
      "exclusiveFullscreen": []}
    for line in configPath.read_text(encoding="ascii").splitlines():
      line = line.strip()
      if line and not line.startswith("#"):
        key, separator, value = line.partition("=")
        if not separator or key.strip() not in settings:
          raise ValueError(f"{configPath}: unknown line {line!r}")
        settings[key.strip()].append(value.strip())
    for key in ("executable", "architecture", "loader"):
      values = settings[key]
      if len(values) != 1:
        raise ValueError(f"{configPath} must set {key} exactly once")
    executables = settings["executable"]
    if settings["architecture"][0] not in ("x64", "x86"):
      raise ValueError(f"{configPath}: architecture must be x64 or x86, not {settings['architecture'][0]!r}")
    stamps = settings["timeDateStamp"]
    if len(stamps) > 1:
      raise ValueError(f"{configPath} sets timeDateStamp more than once")
    if stamps and not re.fullmatch(r"0x[0-9A-F]{8}", stamps[0]):
      raise ValueError(f"{configPath}: timeDateStamp must be 0x and eight hexadecimal digits in capitals, not {stamps[0]!r}")
    self.architecture = settings["architecture"][0]
    self.loader = settings["loader"][0]
    self.name = name
    self.installFolder = Path(installFolder).resolve()
    self.executablePath = self.installFolder / executables[0]
    self.executableName = self.executablePath.name
    self.companionPaths = [self.executablePath.parent / companion for companion in settings["companion"]]
    if settings["exclusiveFullscreen"] not in ([], ["refused"]):
      raise ValueError(f"{configPath}: exclusiveFullscreen can only be refused, once")
    if len(settings["launcher"]) > 1:
      raise ValueError(f"{configPath} sets launcher more than once")
    self.launcherPath = self.executablePath.parent / settings["launcher"][0] if settings["launcher"] else None
    self.timeDateStamp = int(stamps[0], 16) if stamps else None
    self.pluginsFolder = self.executablePath.parent / pluginsFolderName
    self.definitionFolder = self.pluginsFolder / "game"
