# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

"""Checks the texts of the app: every English text has a German one with the same placeholders, and none is
left over."""

import glob
import os
import re
import sys

APP = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "app")
TEXT = r'L"((?:[^"\\\n]|\\.)*)"'
PLACEHOLDER = r"%[-0-9.]*(?:ls|hs|zu|llu|lld|lx|u|d|s|X|f|g)"


def joined(source):
    """clang-format splits long texts over several lines: put them together again."""
    return re.sub(r'(?<!\\)"\s*\n\s*L"', "", source)


def read(path):
    with open(path, encoding="utf-8") as file:
        return joined(file.read())


def main():
    used = set()
    for path in glob.glob(os.path.join(APP, "*.cpp")):
        if not path.endswith("german.cpp"):
            used |= set(re.findall(r"\btr\(\s*" + TEXT, read(path)))
    table = re.findall(r"\{\s*" + TEXT + r",\s*" + TEXT + r"\s*\}", read(os.path.join(APP, "german.cpp")))
    german = dict(table)
    problems = [f"no German text: {text}" for text in sorted(used - set(german))]
    problems += [f"not used any more: {text}" for text in sorted(set(german) - used)]
    problems += [f"twice in the table: {text}" for text in german if sum(text == row[0] for row in table) > 1]
    for english, text in german.items():
        if re.findall(PLACEHOLDER, english) != re.findall(PLACEHOLDER, text):
            problems.append(f"other placeholders: {english}")
        if "ß" in text:
            problems.append(f"Swiss spelling has no ß: {text}")
    print("\n".join(problems) or f"PASS {len(used)} texts")
    return 1 if problems or not used else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
