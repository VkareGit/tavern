# The engine is a static library; the command line and the tests are thin
# programs that link it, and the window will be one more such program later.
TEMPLATE = subdirs

SUBDIRS = engine cli tests

engine.subdir = src/engine
cli.subdir = src/cli
cli.depends = engine
tests.subdir = tests
tests.depends = engine
