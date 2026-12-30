"""test_folder.py FOLDER : a folder with one file to click for each place of the short test by a person.

Each file starts the game at its place, with its own save, so the save of the player stays as it is. It needs "Play Sly 4.cmd" from the setup.
"""
import pathlib
import shutil
import sys

PLACES = [
    ("1 Beginning of the game", "", "Play for about five minutes. Do the picture, the sound and the voices fit together?"),
    ("2 Open world", "1:hub", "Run, jump, climb and fight. Does the controller do what you want, and does it vibrate? Press F1 for the settings."),
    ("3 Hideout", "1:hideout", "Go through all the pages and the shop, and come back out."),
    ("4 A job", "2", "Play until you get stuck or bored. Fail once on purpose and try again."),
    ("5 Minigame with tilting", "51", "Tilt with the right stick. The left stick jumps. Does the ball go where you want it to?"),
    ("6 Minigame with shooting", "42", "Is it smooth, and is it as fast as you would expect?"),
    ("7 Minigame with hacking", "48", "The same questions."),
]


def main() -> None:
    repo = pathlib.Path(__file__).resolve().parents[2]
    play = repo / "Play Sly 4.cmd"
    if not play.exists():
        sys.exit(f"{play} does not exist, run the setup first")
    folder = pathlib.Path(sys.argv[1])
    folder.mkdir(parents=True, exist_ok=True)
    shutil.copytree(repo / "data" / "shaders", repo / "out" / "test_data" / "shaders", dirs_exist_ok=True)
    text = ["Click the files in order and stop whenever you like. Alt+F4 ends the game. It does not touch your own save.", ""]
    for name, place, question in PLACES:
        options = f' --warp {place}@title --press start@8,start@10' if place else ""
        (folder / f"{name}.cmd").write_text(f'@echo off\r\ncall "{play}" --data out/test_data{options}\r\n', newline="")
        text += [f"{name}: {question}"]
    text += ["", "Anything that looks, sounds or feels wrong is worth a note. The number of the place and one sentence are enough."]
    (folder / "Read me first.txt").write_text("\r\n".join(text) + "\r\n", newline="")


main()
