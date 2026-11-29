# The engine is a static library; the command line and the tests are thin
# programs that link it. The window (src/app) is a library too, linked into
# the same tavern program: `tavern` or `tavern open` opens it.
TEMPLATE = subdirs

SUBDIRS = engine net fetch unity game launch install app cli tests

engine.subdir = src/engine
net.subdir = src/net
fetch.subdir = src/fetch
fetch.depends = engine net
unity.subdir = src/unity
unity.depends = engine net
game.subdir = src/game
# Starting the game: the launch check, the stand-in installer, the game
# directory's lock, the game process and the self-test.
launch.subdir = src/launch
launch.depends = engine net unity game
install.subdir = src/install
install.depends = engine net fetch unity game launch
app.subdir = src/app
app.depends = engine net fetch unity game launch install
cli.subdir = src/cli
cli.depends = engine install launch app
tests.subdir = tests
tests.depends = engine net fetch unity game launch install app cli
