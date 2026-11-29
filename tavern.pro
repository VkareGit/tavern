# The engine is a static library; the command line and the tests are thin
# programs that link it, and the window will be one more such program later.
TEMPLATE = subdirs

SUBDIRS = engine net fetch unity game cli tests

engine.subdir = src/engine
net.subdir = src/net
fetch.subdir = src/fetch
fetch.depends = engine net
unity.subdir = src/unity
unity.depends = engine net
game.subdir = src/game
cli.subdir = src/cli
cli.depends = engine
tests.subdir = tests
tests.depends = engine net fetch unity game
