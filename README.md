Level Preview
A Geometry Dash mod that shows a level being played before you play it. Made with Geode.
Building
Push to GitHub and the Build Geode Mod action builds it. The `.geode` file is in the run's artifacts.
To build it on your own computer, with the Geode SDK set up:
```
geode build
```
How it works
File	What it does
`src/main.cpp`	Adds the button to `LevelInfoLayer`
`src/PreviewPopup`	The popup and its controls
`src/SeekBar`	The progress bar
`src/GameView`	Loads a copy of the level into a real `PlayLayer`, runs it, and shows it in the popup
`src/GameCapture`	Draws the `PlayLayer` into a texture
`src/PreviewHooks.cpp`	Stops the previewed level from counting attempts, dying, pausing or completing
`src/LevelScan`	Turns the loaded objects into a simple description for the autoplayer
`src/Autoplay`	Finds a run. Plain C++ without any game code
The autoplayer has its own small copy of the game's physics. It keeps a few hundred possible runs alive at once, moves all of them forward one step with the button up and one with it down, throws away the ones that die or that are nearly the same, and repeats. If all of them die it goes back and tries again with more, and if that fails too it takes the route that passes through the fewest obstacles. Move, toggle and spawn triggers are applied beforehand, so obstacles are where they will be when the player gets there.
Playing the run: before every physics step, `GameView::onTick` presses or releases the button and puts the player at the height from the run. The game still does everything else itself.
Jumping around uses the game's own live start positions, with the player's state taken from the run.
