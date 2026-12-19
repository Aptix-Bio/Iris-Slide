# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""The decode goldens' recipe (ARCHITECTURE D27): from a lossless whole-slide image to the files and
pins of tests/decode_goldens.cmake. README.md gives the steps; recipe.py is the command line.

DecodeGoldens_30 (GoldenRecipe_30.8). Every failure the recipe expects is a RecipeError naming the offending value, so
the command line turns it into one message and exit status 1.
"""


class RecipeError(Exception):
    """A failure of a recipe step, its message naming the file or value at fault."""
