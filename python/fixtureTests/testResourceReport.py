"""Runs resource-report in the fixture game acting as a Direct3D 9 game, which presents ten frames through its device,
ten through its swap chain and one after its login screens, then goes on pumping messages."""
from ankhPlugins.gameProcess import waitFor
from direct3DFixture import Direct3DFixtureTest

windowed = ["windowed", "500", "400"]
presentsMade = 21
sampleWaitSeconds = 5


class ResourceReportTest(Direct3DFixtureTest):
  def seconds(self):
    return self.logged("resource-report", "second")

  def framesCounted(self):
    return sum(int(second["frames"]) for second in self.seconds())

  def testEveryPresentIsCountedOnceAcrossTheSecondLines(self):
    self.launch(windowed, {})
    waitFor(lambda: self.framesCounted() > 0 and self.seconds()[-1]["frames"] == "0", sampleWaitSeconds,
      "counted frames and a quiet second after them")
    self.assertEqual(self.framesCounted(), presentsMade)

  def testTheDeviceIsHookedOnceAndCountsCreationsAsUploads(self):
    self.launch(windowed, {})
    self.assertEqual(self.logged("resource-report", "direct3D9Hooked"), [{"creationsCountAsUploads": "1", "liveCounts": "none"}])

  def testEachSecondLineCarriesTheProcessMemory(self):
    self.launch(windowed, {})
    waitFor(lambda: len(self.seconds()) >= 1, sampleWaitSeconds, "a second line")
    second = self.seconds()[0]
    self.assertGreater(float(second["privateMB"]), 1.0)
    self.assertGreater(float(second["workingSetMB"]), 1.0)
    self.assertEqual(second["liveTextures"], "0")
