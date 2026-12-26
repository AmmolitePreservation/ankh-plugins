"""Runs several copies of the fixture game at once, from two install folders, with coordination in each. A fixture game
with a handler for the plugin has a chat: fixture-identity says who is signed in, fixture-enter enters a line, and what
the game would run or show is in coordination's log. The others show that copies of any game find each other."""
import json
import os
import shutil
import threading
import time
import unittest

from ankhPlugins import windowsApi
from ankhPlugins.gameProcess import GameProcess, waitFor
from ankhPlugins.games import Game
from ankhPlugins.linePipe import LoaderSession, PipeCommandError
from ankhPlugins.pluginLogs import sessionErrors, sessionLog
from ankhPlugins.session import waitForLoader

copyFolderNames = ("fixtureInstallCopies", "fixtureInstallOtherCopies")
waitSeconds = 10
exitSeconds = 10
hangMilliseconds = 3000


class Copy:
  """One running copy and its control pipe."""

  def __init__(self, game):
    handle, self.processID = windowsApi.startProcess(game.executablePath, [], game.executablePath.parent, False)
    self.process = GameProcess(game, self.processID, None)
    windowsApi.closeHandle(handle)
    self.game = game

  def connect(self):
    waitForLoader(self.process)
    self.session = LoaderSession(self.processID)

  def end(self):
    self.process.terminate(exitSeconds)
    self.session.close()

  def listed(self):
    reply = self.session.sendLine("copies")
    if not reply.startswith("ok "):
      raise PipeCommandError(reply)
    return json.loads(reply[len("ok "):])

  def listedProcessIDs(self):
    return [entry["processID"] for entry in self.listed()]

  def signIn(self, character, state="inWorld", server="Fixture World", account="fixtureAccount"):
    if self.session.sendLine(f"fixture-identity {state}|{server}|{account}|{character}") != "ok":
      raise PipeCommandError("fixture-identity failed")

  def enter(self, line):
    if self.session.sendLine(f"fixture-enter {line}") != "ok":
      raise PipeCommandError("fixture-enter failed")

  def logged(self, event):
    prefix = event + " "
    return [line.message[len(prefix):] for line in sessionLog(self.game.pluginsFolder, "coordination", self.processID,
      self.process.startedAt) if line.message.startswith(prefix)]

  def linesRun(self):
    return [text[len('text="'):-1] for text in self.logged("fixtureLineRun")]

  def linesShown(self):
    return [text[len('text="'):-1] for text in self.logged("fixtureLineShown")]


class CoordinationTest(unittest.TestCase):
  def setUp(self):
    installed = Game(os.environ["ankhPluginsFixtureRoot"], os.environ["ankhPluginsFixtureGame"],
      os.environ["ankhPluginsFixtureFolder"])
    self.hasChat = (installed.root / "games" / installed.name / "handlers" / "coordination").is_dir()
    self.games = []
    for folderName in copyFolderNames:
      folder = installed.installFolder.with_name(folderName)
      if folder.exists():
        shutil.rmtree(folder)
      shutil.copytree(installed.installFolder, folder, ignore=shutil.ignore_patterns("logs"))
      self.games.append(Game(installed.root, installed.name, folder))

  def start(self, count):
    """Starts copies one after another, in the two folders by turns, and returns once each runs its plugins."""
    copies = []
    for index in range(count):
      copy = Copy(self.games[index % len(self.games)])
      self.addCleanup(copy.process.terminate, exitSeconds)
      copies.append(copy)
    for copy in copies:
      copy.connect()
      self.addCleanup(copy.session.close)
    waitFor(lambda: all(len(copy.listedProcessIDs()) >= count for copy in copies), waitSeconds, "every copy's list")
    return copies

  def startInWorld(self, *characters):
    if not self.hasChat:
      self.skipTest("the fixture game has no chat")
    copies = self.start(len(characters))
    for copy, character in zip(copies, characters):
      copy.signIn(character)
    waitFor(lambda: sorted(entry["character"] for entry in copies[0].listed()) == sorted(characters), waitSeconds, "every copy's character")
    return copies

  def assertNoErrors(self, copies):
    for copy in copies:
      self.assertEqual(sessionErrors(copy.game.pluginsFolder, copy.processID, copy.process.startedAt), [])

  def testCopiesFromAnyFolderListEachOther(self):
    copies = self.start(3)
    started = [copy.processID for copy in sorted(copies, key=lambda copy: copy.process.startedAt)]
    for copy in copies:
      with self.subTest(processID=copy.processID):
        listed = copy.listed()
        self.assertEqual([entry["processID"] for entry in listed], started)
        self.assertEqual([entry["processID"] for entry in listed if entry["isThisCopy"]], [copy.processID])
    self.assertNoErrors(copies)

  def testACopyThatIsKilledIsGoneAndANewOneTakesItsPlace(self):
    copies = self.start(3)
    copies[1].end()
    remaining = {copies[0].processID, copies[2].processID}
    self.assertEqual(set(copies[0].listedProcessIDs()), remaining)
    (new,) = self.start(1)
    for copy in (copies[0], copies[2], new):
      self.assertEqual(set(copy.listedProcessIDs()), remaining | {new.processID})

  def testWhatACopySaysOfItselfReachesTheOthers(self):
    first, second = self.startInWorld("Tom Fixture", "Ann Fixture")
    second.signIn("", state="characterSelect", server='The "Other" World', account="annsAccount")
    second.session.sendLine("fixture-fact health=71/100")
    waitFor(lambda: first.listed()[-1]["facts"], waitSeconds, "the second copy's fact")
    (entry,) = [entry for entry in first.listed() if entry["processID"] == second.processID]
    self.assertLess(entry.pop("millisecondsSinceFrame"), 5000)
    self.assertEqual(entry, {"processID": second.processID, "isThisCopy": False, "state": "characterSelect", "server": 'The "Other" World',
      "account": "annsAccount", "character": "", "teams": [], "facts": {"health": "71/100"}})

  def testALineReachesTheCopiesNamedAndNoOthers(self):
    tom, tim, ann, signedOut = self.startInWorld("Tom Fixture", "Tim Fixture", "Ann Other", "Gone")
    signedOut.signIn("", state="signedOut")
    waitFor(lambda: [entry["state"] for entry in tom.listed()].count("signedOut") == 1, waitSeconds, "the signed-out copy")
    ann.enter("/copies join Healers")
    self.assertEqual(ann.linesShown(), ["Teams: Healers"])
    for argument, reply in (
        ("all /to all", "ok sent=3 notInWorld=1 notSent=0"),
        ("others /to others", "ok sent=2 notInWorld=1 notSent=0"),
        ("t?m* /to a pattern", "ok sent=2 notInWorld=0 notSent=0"),
        ('"tom fixture" /to one', "ok sent=1 notInWorld=0 notSent=0"),
        ("team:healers /to a team", "ok sent=1 notInWorld=0 notSent=0"),
        ('"Tim Fixture, team:Healers,ann*" /to several', "ok sent=2 notInWorld=0 notSent=0"),
        ("Nobody /to nobody", "ok sent=0 notInWorld=0 notSent=0")):
      with self.subTest(argument=argument):
        self.assertEqual(tom.session.sendLine(f"copies-send {argument}"), reply)
    expected = {tom: ["/to all", "/to a pattern", "/to one"], tim: ["/to all", "/to others", "/to a pattern", "/to several"],
      ann: ["/to all", "/to others", "/to a team", "/to several"], signedOut: []}
    for copy, lines in expected.items():
      waitFor(lambda: len(copy.linesRun()) >= len(lines), waitSeconds, "the lines")
      self.assertEqual(copy.linesRun(), lines)
    ann.enter("/copies leave Healers")
    self.assertEqual(tom.session.sendLine("copies-send team:Healers /to a team"), "ok sent=0 notInWorld=0 notSent=0")
    self.assertNoErrors((tom, tim, ann, signedOut))

  def testThePlayersCommandsAnswerInChat(self):
    tom, ann = self.startInWorld("Tom Fixture", "Ann Fixture")
    ann.signIn("Ann Fixture", state="characterSelect")
    waitFor(lambda: tom.listed()[-1]["state"] == "characterSelect", waitSeconds, "the second copy's state")
    tom.enter("/copies join red")
    tom.enter("@copies")
    tom.enter("/copies send all /wave")
    tom.enter("/copies send all")
    tom.enter("/copiesfoo")
    self.assertEqual(tom.linesShown(), ["Teams: red",
      "Tom Fixture on Fixture World, in the world, teams red (this one)",
      "Ann Fixture on Fixture World, choosing a character",
      "Sent to Tom Fixture.", "Not in the world: Ann Fixture.",
      "Say who to send it to and the line: /copies send <who> <line>"])
    waitFor(lambda: len(tom.linesRun()) == 2, waitSeconds, "the line it sent itself")
    self.assertEqual(sorted(tom.linesRun()), ["/copiesfoo", "/wave"])

  def testALineForACopyThatLeftTheWorldIsNotRun(self):
    tom, ann = self.startInWorld("Tom Fixture", "Ann Fixture")
    ann.session.sendLine(f"fixture-hang {hangMilliseconds}")
    self.assertEqual(tom.session.sendLine("copies-send others /late"), "ok sent=1 notInWorld=0 notSent=0")
    ann.signIn("", state="signedOut")
    waitFor(lambda: ann.logged("receivedLineRefusedOutsideWorld") or ann.linesRun(), waitSeconds, "the line's end")
    ran = ann.linesRun()
    refused = len(ann.logged("receivedLineRefusedOutsideWorld"))
    self.assertEqual((ran, refused), ([], 1))

  def testACopyThatHangsHoldsUpNobodyAndGetsItsLinesInOrder(self):
    tom, ann = self.startInWorld("Tom Fixture", "Ann Fixture")
    ann.session.sendLine(f"fixture-hang {hangMilliseconds}")
    time.sleep(1.5)
    (entry,) = [entry for entry in tom.listed() if entry["character"] == "Ann Fixture"]
    self.assertGreater(entry["millisecondsSinceFrame"], 1000)
    # More than its place in the shared memory holds at once, which its listening thread empties while it hangs.
    lines = [f"/line {number} " + "x" * 900 for number in range(100)]
    startedAt = time.monotonic()
    for line in lines:
      deadline = time.monotonic() + waitSeconds
      while tom.session.sendLine(f"copies-send others {line}") != "ok sent=1 notInWorld=0 notSent=0":
        self.assertLess(time.monotonic(), deadline)
    self.assertLess(time.monotonic() - startedAt, hangMilliseconds / 1000 - 1.5)
    self.assertEqual(ann.linesRun(), [])
    waitFor(lambda: len(ann.linesRun()) >= len(lines), waitSeconds, "the lines")
    self.assertEqual(ann.linesRun(), lines)

  def testACopyIsEndedEvenWhileItHangs(self):
    tom, ann, tim = self.startInWorld("Tom Fixture", "Ann Fixture", "Tim Fixture")
    ann.session.sendLine("fixture-hang 60000")
    self.assertEqual(tom.session.sendLine("fixture-end Ann*"), "ok sent=1")
    waitFor(lambda: ann.process.exitCode is not None, waitSeconds, "the ended copy's exit")
    self.assertEqual(set(tom.listedProcessIDs()), {tom.processID, tim.processID})
    self.assertIsNone(tim.process.exitCode)

  def testCopiesKilledInTheMiddleOfSendingLeaveTheOthersWorking(self):
    copies = self.startInWorld(*(f"Copy {number}" for number in range(6)))
    isDone = threading.Event()

    def keepSending(copy):
      try:
        while not isDone.is_set():
          copy.session.sendLine("copies-send others /flood " + "y" * 700)
          copy.session.sendLine("fixture-enter /copies join flood")
          copy.session.sendLine("fixture-enter /copies leave flood")
      except (PipeCommandError, OSError):
        if copy.process.exitCode is None:
          raise

    senders = [threading.Thread(target=keepSending, args=(copy,)) for copy in copies[1:]]
    for sender in senders:
      sender.start()
    for copy in copies[2:]:
      time.sleep(0.4)
      copy.process.terminate(exitSeconds)
    isDone.set()
    for sender in senders:
      sender.join(waitSeconds)
      self.assertFalse(sender.is_alive())
    survivors = copies[:2]
    self.assertEqual({entry["processID"] for entry in copies[0].listed()}, {copy.processID for copy in survivors})
    (new,) = self.start(1)
    new.signIn("Newcomer")
    waitFor(lambda: "Newcomer" in [entry["character"] for entry in copies[0].listed()], waitSeconds, "the new copy")
    self.assertEqual(copies[0].session.sendLine("copies-send all /after"), "ok sent=3 notInWorld=0 notSent=0")
    for copy in (*survivors, new):
      waitFor(lambda: "/after" in copy.linesRun(), waitSeconds, "the line after the kills")
    self.assertNoErrors((*survivors, new))
